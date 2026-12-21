// eve-emu - the sound engine (spec §3.3): the sound effect program (eve-audio-synth.cpp)
// and sample playback, mixed one output sample at a time at 48 kHz as the BT8XX reference
// does (observed, bit for bit). Time moves the engine; its register changes (REG_PLAY,
// REG_PLAYBACK_PLAY, REG_PLAYBACK_READPTR) and interrupts land on the sample that makes them.
#include "eve-internal.h"

#include <algorithm>
#include <new>

namespace EveLib
{

namespace
{

constexpr uint32_t kSampleRate = EVE_AUDIO_SAMPLE_RATE;
constexpr uint32_t kIntSound = 0x08;
constexpr uint32_t kIntPlayback = 0x10;

// REG_SOUND values whose ramps (mute, unmute) are not in the mix (observed).
constexpr uint32_t kMuteSound = 0x60, kUnmuteSound = 0x61;

// The ROM's quarter-turn sine table (Q15), shared with the coprocessor.
constexpr uint32_t kSineTableAddress = 0x200268;

// Playback.
constexpr uint8_t kFormatLinear = 0, kFormatUlaw = 1, kFormatAdpcm = 2;
constexpr uint32_t kPlaybackAddressMask = 0x3FFFFF;
// REG_PLAYBACK_FREQ is resampled within 8000 ... 48000 Hz; outside, and at 48000, every
// output sample takes the next data sample (observed).
constexpr uint32_t kResampleLowest = 8000, kResampleSpan = 40000;
constexpr uint32_t kLinearShift = 8;
constexpr uint32_t kVolumeShift = 8; // REG_VOL_PB

// mu-law as the reference decodes it (observed): 0x7F is -1, 0xFF is 0; else the mantissa
// (low nibble) shifted by 8 - exponent (bits 4..6), negative when bit 7 is set, plus a bias
// by the high nibble.
constexpr uint8_t kUlawMinusOne = 0x7F, kUlawZero = 0xFF;
constexpr uint32_t kUlawMantissaMask = 0x0F, kUlawExponentShift = 4, kUlawExponentMask = 7, kUlawTopShift = 8;
constexpr uint8_t kUlawSignBit = 0x80;
constexpr uint16_t kUlawMinusOneValue = 0xFFFF;
constexpr int16_t kUlawBias[16] = {-8159, -4063, -2015, -991, -479, -223, -95, -31,
                                   8158,  4062,  2014,  990,  478,  222,  94,  30};

// IMA ADPCM, low nibble first.
constexpr uint32_t kNibbleShift = 4, kNibbleMask = 0x0F;
constexpr uint8_t kAdpcmSign = 8, kAdpcmFour = 4, kAdpcmTwo = 2, kAdpcmOne = 1;
constexpr int32_t kAdpcmMin = -32768, kAdpcmMax = 32767, kAdpcmLastIndex = 88;
constexpr int8_t kAdpcmIndexStep[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
constexpr int16_t kAdpcmStep[kAdpcmLastIndex + 1] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

// The next end is looked for this many samples ahead (then again).
constexpr uint32_t kLookaheadSamples = 16384;
constexpr uint32_t kRenderChunk = 1024; // samples rendered per pass into the host's ring

// The registers the engine reads, and the two it writes, for a run of samples.
struct AudioInputs
{
    uint32_t start;
    uint32_t length;
    uint16_t sound;
    uint16_t freq;
    uint8_t volSound;
    uint8_t volPb;
    uint8_t play;
    uint8_t playbackPlay;
    uint8_t format;
    uint8_t loop;
};

struct AudioEvents
{
    bool playChanged;
    bool playbackPlayChanged;
    bool effectEnded;
    bool playbackEnded;
};

uint64_t SystemHz(const EveChip& chip)
{
    return chip.state.power.systemClockHz;
}

AudioInputs LoadInputs(const EveChip& chip)
{
    AudioInputs in{};
    in.start = RegGet(chip, Reg::PlaybackStart);
    in.length = RegGet(chip, Reg::PlaybackLength);
    in.sound = static_cast<uint16_t>(RegGet(chip, Reg::Sound));
    in.freq = static_cast<uint16_t>(RegGet(chip, Reg::PlaybackFreq));
    in.volSound = static_cast<uint8_t>(RegGet(chip, Reg::VolSound));
    in.volPb = static_cast<uint8_t>(RegGet(chip, Reg::VolPb));
    in.play = static_cast<uint8_t>(RegGet(chip, Reg::Play));
    in.playbackPlay = static_cast<uint8_t>(RegGet(chip, Reg::PlaybackPlay));
    in.format = static_cast<uint8_t>(RegGet(chip, Reg::PlaybackFormat));
    in.loop = static_cast<uint8_t>(RegGet(chip, Reg::PlaybackLoop));
    return in;
}

SynthTables Tables(const EveChip& chip)
{
    return SynthTables{&chip, chip.synthSine};
}

// --- Playback ---------------------------------------------------------------------------

void NextByte(PlaybackState& p, AudioInputs& in, AudioEvents& ev)
{
    ++p.readptr;
    if (p.readptr < in.start + in.length)
        return;
    if (in.loop & 1)
    {
        p.readptr = in.start;
        return;
    }
    in.playbackPlay = 0;
    ev.playbackPlayChanged = true;
    ev.playbackEnded = true;
}

uint16_t DecodeUlaw(uint8_t d)
{
    if (d == kUlawMinusOne)
        return kUlawMinusOneValue;
    if (d == kUlawZero)
        return 0;
    const uint32_t exponent = (d >> kUlawExponentShift) & kUlawExponentMask;
    const int32_t magnitude = static_cast<int32_t>((d & kUlawMantissaMask) << (kUlawTopShift - exponent));
    const int32_t value = (d & kUlawSignBit) ? -magnitude : magnitude;
    return static_cast<uint16_t>(value + kUlawBias[d >> kNibbleShift]);
}

uint16_t DecodeAdpcm(PlaybackState& p, uint8_t nibble)
{
    const int32_t step = kAdpcmStep[p.stepIndex];
    int32_t diff = step >> 3;
    if (nibble & kAdpcmFour)
        diff += step;
    if (nibble & kAdpcmTwo)
        diff += step >> 1;
    if (nibble & kAdpcmOne)
        diff += step >> 2;
    p.predictor += (nibble & kAdpcmSign) ? -diff : diff;
    p.predictor = std::min(kAdpcmMax, std::max(kAdpcmMin, p.predictor));
    p.stepIndex = std::min(kAdpcmLastIndex, std::max(0, p.stepIndex + kAdpcmIndexStep[nibble]));
    return static_cast<uint16_t>(p.predictor);
}

// The next data sample.
uint16_t Fetch(const EveChip& chip, PlaybackState& p, AudioInputs& in, AudioEvents& ev)
{
    if (p.startPending)
    {
        p.startPending = 0;
        p.highNibble = 0;
        p.readptr = in.start;
        p.predictor = 0;
        p.stepIndex = 0;
        in.playbackPlay = 1;
        ev.playbackPlayChanged = true;
    }
    if (in.playbackPlay == 0)
        return 0;
    switch (in.format)
    {
    case kFormatLinear:
    {
        const uint8_t d = BusPeek(chip, p.readptr & kPlaybackAddressMask);
        NextByte(p, in, ev);
        return static_cast<uint16_t>(static_cast<int8_t>(d) * (1 << kLinearShift));
    }
    case kFormatUlaw:
    {
        const uint8_t d = BusPeek(chip, p.readptr & kPlaybackAddressMask);
        NextByte(p, in, ev);
        return DecodeUlaw(d);
    }
    case kFormatAdpcm:
    {
        const uint8_t d = BusPeek(chip, p.readptr & kPlaybackAddressMask);
        const uint8_t nibble = static_cast<uint8_t>(p.highNibble ? (d >> kNibbleShift) : (d & kNibbleMask));
        const bool high = p.highNibble != 0;
        p.highNibble = high ? 0 : 1;
        if (high)
            NextByte(p, in, ev);
        return DecodeAdpcm(p, nibble);
    }
    default:
        return 0;
    }
}

bool Resampled(uint32_t freq)
{
    return freq != kSampleRate && static_cast<uint16_t>(freq - kResampleLowest) <= kResampleSpan;
}

// The playback's output sample: the data sample, or between two of them by the time.
uint16_t PlaybackSample(const EveChip& chip, PlaybackState& p, AudioInputs& in, AudioEvents& ev)
{
    const uint32_t freq = in.freq;
    if (!Resampled(freq))
        return Fetch(chip, p, in, ev);
    // The reference's arithmetic in doubles, one rounding per operation (no fused
    // multiply-add: EVE_FP_FLAGS).
    const double period = 1.0 / static_cast<double>(freq);
    while (p.time > period)
    {
        p.time -= period;
        p.previous = p.current;
        p.current = static_cast<int16_t>(Fetch(chip, p, in, ev));
    }
    p.time += 1.0 / static_cast<double>(kSampleRate);
    const double before = period - p.time;
    const double fromPrevious = before * static_cast<double>(p.previous);
    const double fromCurrent = static_cast<double>(p.current) * p.time;
    const double sum = fromPrevious + fromCurrent;
    const double value = sum / period;
    return static_cast<uint16_t>(static_cast<int32_t>(value));
}

// --- Engine -----------------------------------------------------------------------------

// Up to `count` samples; with stopAtEnd, up to the first that ends an effect or a playback.
// `out` (optional) gets the mix. Returns the samples made.
uint32_t Render(const EveChip& chip, SoundState& st, AudioInputs& in, uint32_t count, int16_t* out,
                AudioEvents& ev, bool stopAtEnd)
{
    const SynthTables tables = Tables(chip);
    for (uint32_t i = 0; i < count; ++i)
    {
        SynthIo io{in.sound, in.volSound, false, 0, false};
        SynthStep(tables, st.synth, io);
        if (io.playStored)
        {
            in.play = io.play;
            ev.playChanged = true;
        }
        ev.effectEnded |= io.effectEnded;
        const uint16_t playback = PlaybackSample(chip, st.playback, in, ev);
        if (out != nullptr)
        {
            const bool rampOnly = in.sound == kMuteSound || in.sound == kUnmuteSound;
            const int32_t effect = (in.play != 0 && !rampOnly) ? static_cast<int16_t>(st.synth.out) : 0;
            const int32_t sample = (in.volPb * static_cast<int32_t>(static_cast<int16_t>(playback))) >> kVolumeShift;
            out[i] = static_cast<int16_t>(static_cast<uint16_t>(sample + effect));
        }
        if (stopAtEnd && (ev.effectEnded || ev.playbackEnded))
            return i + 1;
    }
    return count;
}

void PushOutput(EveChip& chip, const int16_t* samples, size_t count)
{
    const size_t size = chip.audioRingSize;
    for (size_t i = 0; i < count; ++i)
    {
        if (chip.audioRingCount == size)
        {
            chip.audioRingStart = (chip.audioRingStart + 1) % size; // drop the oldest
            --chip.audioRingCount;
        }
        chip.audioRing[(chip.audioRingStart + chip.audioRingCount) % size] = samples[i];
        ++chip.audioRingCount;
    }
}

bool PlaybackMayEnd(const EveChip& chip, const SoundState& st)
{
    const bool playing = RegGet(chip, Reg::PlaybackPlay) != 0 || st.playback.startPending != 0;
    return playing && !(RegGet(chip, Reg::PlaybackLoop) & 1) && RegGet(chip, Reg::PlaybackFormat) <= kFormatAdpcm;
}

// Nothing plays and nothing is asked: the effect program waits, the playback only moves its
// resampling time (fetching zeros).
bool Quiet(const EveChip& chip, const SoundState& st)
{
    return SynthIdle(st.synth) && !st.playback.startPending && RegGet(chip, Reg::PlaybackPlay) == 0;
}

void AdvanceQuiet(const EveChip& chip, PlaybackState& p, uint64_t samples)
{
    const uint32_t freq = RegGet(chip, Reg::PlaybackFreq);
    if (!Resampled(freq))
        return;
    const double period = 1.0 / static_cast<double>(freq);
    for (uint64_t i = 0; i < samples; ++i)
    {
        while (p.time > period)
        {
            p.time -= period;
            p.previous = p.current;
            p.current = 0;
        }
        p.time += 1.0 / static_cast<double>(kSampleRate);
    }
}

void EventKey(const SoundState& st, const AudioInputs& in, uint64_t key[4])
{
    key[0] = (static_cast<uint64_t>(in.start) << 32) | in.length;
    key[1] = (static_cast<uint64_t>(in.sound) << 48) | (static_cast<uint64_t>(in.freq) << 32) |
             (static_cast<uint64_t>(in.play) << 24) | (static_cast<uint64_t>(in.playbackPlay) << 16) |
             (static_cast<uint64_t>(in.format) << 8) | in.loop;
    key[2] = (static_cast<uint64_t>(st.synth.trigger) << 8) | st.playback.startPending;
    key[3] = st.synth.at;
}

void ResetEngine(EveChip& chip)
{
    SoundState& st = chip.state.sound;
    st = SoundState{};
    SynthReset(Tables(chip), st.synth);
    chip.audioEventValid = false;
}

} // namespace

void AudioInit(EveChip& chip)
{
    for (uint32_t i = 0; i < kSynthSineEntries; ++i)
    {
        const uint32_t address = kSineTableAddress + 2 * i;
        chip.synthSine[i] = static_cast<int16_t>(RomByte(chip, address) | (RomByte(chip, address + 1) << 8));
    }
}

void AudioReset(EveChip& chip)
{
    ResetEngine(chip);
    RegSet(chip, Reg::Play, 0);
    RegSet(chip, Reg::PlaybackPlay, 0);
}

void AudioStateLoaded(EveChip& chip, bool withoutSound)
{
    if (withoutSound)
        ResetEngine(chip); // the registers stay as saved
    chip.audioEventValid = false;
}

void AudioStartEffect(EveChip& chip)
{
    chip.state.sound.synth.trigger = 1;
}

void AudioPlaybackWritten(EveChip& chip, uint32_t value)
{
    if (value & 1)
        chip.state.sound.playback.startPending = 1;
}

void AudioAdvance(EveChip& chip, uint64_t clocks)
{
    const uint64_t hz = SystemHz(chip);
    if (hz == 0)
        return;
    SoundState& st = chip.state.sound;
    // Samples are due at kSampleRate per second of system clock.
    const uint64_t fraction = (st.clockFraction % hz) + (clocks % hz) * kSampleRate;
    uint64_t samples = (clocks / hz) * kSampleRate + fraction / hz;
    st.clockFraction = fraction % hz;
    if (samples == 0)
        return;
    st.samples += samples;
    const bool output = chip.audioRingSize != 0;
    if (!output && Quiet(chip, st))
    {
        AdvanceQuiet(chip, st.playback, samples);
        return;
    }
    AudioInputs in = LoadInputs(chip);
    AudioEvents ev{};
    int16_t buffer[kRenderChunk];
    while (samples > 0)
    {
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(samples, kRenderChunk));
        Render(chip, st, in, n, output ? buffer : nullptr, ev, false);
        if (output)
            PushOutput(chip, buffer, n);
        samples -= n;
    }
    if (ev.playChanged)
        RegSet(chip, Reg::Play, in.play);
    if (ev.playbackPlayChanged)
        RegSet(chip, Reg::PlaybackPlay, in.playbackPlay);
    if (ev.effectEnded)
        RaiseInterrupt(chip, kIntSound);
    if (ev.playbackEnded)
        RaiseInterrupt(chip, kIntPlayback);
}

uint64_t AudioClocksToNextEvent(const EveChip& chip)
{
    const uint64_t hz = SystemHz(chip);
    if (hz == 0)
        return UINT64_MAX;
    const SoundState& st = chip.state.sound;
    if (!SynthMayEnd(st.synth) && !PlaybackMayEnd(chip, st))
        return UINT64_MAX;
    const AudioInputs in = LoadInputs(chip);
    uint64_t key[4];
    EventKey(st, in, key);
    const bool sameKey = std::equal(key, key + 4, chip.audioEventKey);
    if (!chip.audioEventValid || !sameKey || st.samples >= chip.audioEventSample)
    {
        // Run a copy ahead to the first end (or the horizon, to look again from there).
        SoundState copy = st;
        AudioInputs inputs = in;
        AudioEvents ev{};
        const uint32_t ahead = Render(chip, copy, inputs, kLookaheadSamples, nullptr, ev, true);
        chip.audioEventSample = st.samples + ahead;
        std::copy(key, key + 4, chip.audioEventKey);
        chip.audioEventValid = true;
    }
    // The clocks until that sample is due.
    const uint64_t needed = chip.audioEventSample - st.samples;
    const uint64_t fraction = st.clockFraction % hz;
    const uint64_t target = needed * hz - fraction;
    return (target + kSampleRate - 1) / kSampleRate;
}

uint32_t AudioReadPointer(const EveChip& chip)
{
    return chip.state.sound.playback.readptr & kPlaybackAddressMask;
}

} // namespace EveLib

using namespace EveLib;

extern "C" {

int EveSetAudioOutput(EveChip* chip, size_t capacitySamples)
{
    chip->audioRing.reset();
    chip->audioRingSize = 0;
    chip->audioRingStart = 0;
    chip->audioRingCount = 0;
    if (capacitySamples == 0)
        return 0;
    chip->audioRing.reset(new (std::nothrow) int16_t[capacitySamples]);
    if (!chip->audioRing)
    {
        SetLastError("EveSetAudioOutput: out of memory");
        return 1;
    }
    chip->audioRingSize = capacitySamples;
    return 0;
}

size_t EveReadAudio(EveChip* chip, int16_t* samples, size_t maxSamples)
{
    const size_t n = std::min(maxSamples, chip->audioRingCount);
    for (size_t i = 0; i < n; ++i)
        samples[i] = chip->audioRing[(chip->audioRingStart + i) % chip->audioRingSize];
    if (n != 0)
    {
        chip->audioRingStart = (chip->audioRingStart + n) % chip->audioRingSize;
        chip->audioRingCount -= n;
    }
    return n;
}

} // extern "C"
