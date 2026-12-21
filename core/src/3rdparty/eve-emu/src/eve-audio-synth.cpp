// eve-emu - the sound effect engine (REG_SOUND, REG_PLAY): a program that makes one output
// sample at a time at 48 kHz, in 16-bit fixed point. Its data (instruments, percussion
// samples, note and DTMF tables, the sine table) lies in the ROM. The behaviour, down to the
// last bit of every sample, is that of the BT8XX reference (observed): effects dispatch on
// REG_SOUND's class, a new trigger releases the running effect and the dispatcher goes on
// with the classes after it, so the new sound may start in the same sample.
#include "eve-internal.h"

namespace EveLib
{

namespace
{

// Where it stopped (SynthState::at).
enum SynthAt : uint8_t
{
    kAtBoot,       // the first sample after reset
    kAtBooted,     // REG_PLAY cleared, then idle
    kAtIdle,       // waiting for a trigger
    kAtWave,       // 0x00..0x0F
    kAtPips,       // 0x10..0x1F
    kAtDtmf,       // 0x23, 0x2A, 0x30..0x39
    kAtInstrument, // 0x40..0x4F
    kAtPercussion, // 0x50..0x5F
    kAtMute,       // 0x60
    kAtUnmute,     // 0x61..0x6F
    kAtTone        // 0xF0..0xFF
};

// The dispatcher's tests in order (SynthState::nextClass).
enum SoundClass : uint8_t
{
    kClassDtmf,
    kClassWave,
    kClassPips,
    kClassInstrument,
    kClassPercussion,
    kClassMute,
    kClassTone,
    kClassCount
};

constexpr uint32_t kSoundCodeMask = 0xFF, kSoundNoteShift = 8, kClassMask = 0xF0, kIndexMask = 0x0F;
constexpr uint32_t kWaveClass = 0x00, kPipsClass = 0x10, kInstrumentClass = 0x40, kPercussionClass = 0x50,
                   kMuteClass = 0x60, kToneClass = 0xF0;
constexpr uint32_t kDtmfHash = 0x23, kDtmfStar = 0x2A, kDtmfZero = 0x30, kDtmfNine = 0x39;
constexpr uint8_t kPlaying = 0xFF; // REG_PLAY while an effect plays (observed)

// The program's data: 16-bit words of the ROM image from kImageBase. Word addresses.
constexpr uint32_t kImageBase = 0x1EBFE0;
constexpr uint32_t kImageWords = 0x13C14 / 2;
constexpr uint32_t kImageCounter = 497;       // the wave counter's start value
constexpr uint32_t kByteArea = 0x8000;        // byte data: byte address b is in word kByteArea | b / 2
constexpr uint32_t kPercussionTable = 40141;  // 16 sample pointers
constexpr uint32_t kInstrumentTable = 40157;  // 16 instrument pointers
constexpr uint32_t kSemitoneTable = 40173;    // 12 Q15 factors, notes 49..60
constexpr uint32_t kDtmfKeyTable = 40185;     // '0'..'9' to keys (row x 4 + column)
constexpr uint32_t kDtmfRowTable = 40195;     // 4 phase steps
constexpr uint32_t kDtmfColumnTable = 40199;  // 4 phase steps
constexpr uint32_t kPercussionDecode = 40203; // 255 sample values for the bytes 0..254
// Byte 255 reads the word past the image: in the reference the program counter of the read,
// 568 (observed). The percussion data's end marker does this.
constexpr uint16_t kPastImageWord = 568;

// Notes.
constexpr uint32_t kDefaultNote = 60, kLowestNote = 21, kHighestNote = 108;
constexpr int32_t kTableLowNote = 49, kTableHighNote = 60, kOctave = 12;
constexpr uint16_t kMiddleCStep = 356; // phase step of note 60 (261.6 Hz at 48 kHz)

// Q15 arithmetic.
constexpr int32_t kQ15Shift = 15;
constexpr uint32_t kVolumeShift = 7; // REG_VOL_SOUND to Q15
constexpr uint16_t kQ15One = 0x7FFF;

// Sine: 1024 steps a turn from the top 10 bits of the phase.
constexpr uint32_t kSinePhaseShift = 6, kSineHalfBit = 0x200, kSineMirrorBit = 0x100, kSineIndexMask = 0xFF,
                   kSineQuarter = 256;

// Release on a new trigger: the output decays by this Q15 factor until below the threshold.
constexpr uint16_t kReleaseFactor = 32112;
constexpr int32_t kReleaseThreshold = 500;

// Waves.
constexpr uint16_t kBeepingGate = 0x1000, kWarbleGate = 0x4000;
constexpr uint32_t kCarouselShift = 13, kCarouselMask = 3;
constexpr uint16_t kAlarmRate = 2, kKind9Rate = 28;
enum WaveKind : uint8_t
{
    kWaveSilence, kWaveSquare, kWaveSine, kWaveSaw, kWaveTriangle, kWaveBeeping, kWaveAlarm, kWaveWarble,
    kWaveCarousel, kWave9
};

// Pips: samples per unit.
constexpr uint32_t kPipSamples = 1000;

// DTMF.
constexpr uint16_t kDtmfHashKey = 14, kDtmfStarKey = 12, kDtmfLevel = 16055;
constexpr uint32_t kDtmfColumns = 4, kDtmfRowShift = 2;

// Instruments: 16 partial steps, a segment count, 32 starting levels, then one level byte
// per partial and segment of kSegmentSamples.
constexpr uint32_t kLevelBytes = 2 * kSynthPartials;
constexpr uint32_t kLevelShift = 7;
constexpr uint16_t kSegmentSamples = 2048;
constexpr uint16_t kEnvelopeTimeMask = 0x7F0, kEnvelopeTimeShift = 4;

// Percussion: each sample byte lasts this many outputs (12 kHz).
constexpr uint8_t kPercussionRepeat = 4;

// Mute (0x60) and unmute (0x61): a half-sine ramp between the rails.
constexpr uint16_t kRampStep = 32, kRampHigh = 0xC000, kRampLow = 0x4000, kRampOffset = 0xC000,
                   kRampScale = 0x3FFF, kRail = 0x8000;
constexpr uint8_t kRailSamples = 48;

// Tone (0xF0): 1 kHz, the phase steps 1365, 1365, 1366.
constexpr uint16_t kToneSteps[] = {1365, 1365, 1366};
constexpr uint8_t kToneStepCount = 3;

int16_t S16(uint32_t v)
{
    return static_cast<int16_t>(static_cast<uint16_t>(v));
}

uint16_t U16(int32_t v)
{
    return static_cast<uint16_t>(v);
}

// (a x b) >> 15 of two Q15 values.
uint16_t Frac(uint16_t a, uint16_t b)
{
    return U16((static_cast<int32_t>(S16(a)) * S16(b)) >> kQ15Shift);
}

uint16_t Sine(const SynthTables& t, uint16_t phase)
{
    const uint32_t i = phase >> kSinePhaseShift;
    const uint32_t index = (i & kSineMirrorBit) ? kSineQuarter - (i & kSineIndexMask) : (i & kSineIndexMask);
    const int32_t v = t.sine[index];
    return U16((i & kSineHalfBit) ? v : -v);
}

uint16_t Word(const SynthTables& t, uint32_t index)
{
    if (index >= kImageWords)
        return kPastImageWord;
    const uint32_t address = kImageBase + 2 * index;
    return static_cast<uint16_t>(RomByte(*t.chip, address) | (RomByte(*t.chip, address + 1) << 8));
}

uint8_t DataByte(const SynthTables& t, uint16_t byteAddress)
{
    const uint16_t w = Word(t, kByteArea | (byteAddress >> 1));
    return static_cast<uint8_t>((byteAddress & 1) ? (w >> 8) : w);
}

// x scaled by 2^((note - 60) / 12): octaves by shifts, semitones by the table.
uint16_t NoteScale(const SynthTables& t, uint16_t x, int32_t note)
{
    if (note < kTableLowNote)
        return U16(S16(NoteScale(t, x, note + kOctave)) >> 1);
    if (note > kTableHighNote)
    {
        const uint16_t v = U16(NoteScale(t, x, note - kOctave) * 2);
        return S16(v) < 0 ? 0 : v;
    }
    return Frac(Word(t, kSemitoneTable + static_cast<uint32_t>(note - kTableLowNote)), x);
}

int32_t InputNote(const SynthIo& io)
{
    int32_t note = static_cast<int32_t>(io.sound >> kSoundNoteShift);
    if (note == 0)
        note = kDefaultNote;
    return note < static_cast<int32_t>(kLowestNote) ? kLowestNote
           : note > static_cast<int32_t>(kHighestNote) ? kHighestNote
                                                        : note;
}

uint32_t Code(const SynthIo& io)
{
    return io.sound & kSoundCodeMask;
}

bool IsDtmf(uint32_t code)
{
    return code == kDtmfHash || code == kDtmfStar || (code >= kDtmfZero && code <= kDtmfNine);
}

void Emit(SynthState& s, const SynthIo& io, uint16_t x)
{
    s.out = Frac(x, static_cast<uint16_t>(io.volume << kVolumeShift));
}

void Release(SynthState& s)
{
    uint16_t x = s.out;
    for (;;)
    {
        const int16_t v = S16(x);
        const int16_t magnitude = v < 0 ? S16(U16(-v)) : v; // -32768 stays negative
        if (magnitude <= kReleaseThreshold)
            break;
        x = Frac(kReleaseFactor, x);
    }
    s.out = x;
}

// False when a new trigger came: the running effect is released and ends.
bool NoTrigger(SynthState& s)
{
    if (!s.trigger)
        return true;
    Release(s);
    return false;
}

uint16_t AdditiveSum(const SynthTables& t, SynthState& s)
{
    uint16_t sum = 0;
    for (uint32_t i = 0; i < kSynthPartials; ++i)
    {
        s.phase[i] = U16(s.phase[i] + s.increment[i]);
        sum = U16(sum + Frac(Sine(t, s.phase[i]), s.amplitude[i]));
    }
    return sum;
}

void ClearPartials(SynthState& s)
{
    for (uint32_t i = 0; i < kSynthPartials; ++i)
        s.phase[i] = s.levelFrom[i] = s.levelTo[i] = s.amplitude[i] = 0;
}

uint16_t Triangle(uint16_t p)
{
    if (S16(p) < 0)
        p = static_cast<uint16_t>(~p);
    return U16(p * 2) ^ kRail;
}

uint16_t WaveValue(const SynthTables& t, const SynthState& s)
{
    const uint16_t p = s.wavePhase, c = s.counter;
    switch (s.kind)
    {
    case kWaveSquare: return S16(p) < 0 ? kRail : kQ15One;
    case kWaveSine: return Sine(t, p);
    case kWaveSaw: return p;
    case kWaveTriangle: return Triangle(p);
    case kWaveBeeping: return (c & kBeepingGate) ? Sine(t, p) : 0;
    case kWaveAlarm: return Frac(Sine(t, U16(c * kAlarmRate)), Sine(t, p));
    case kWaveWarble: return Triangle((c & kWarbleGate) ? U16(p * 2) : p);
    case kWaveCarousel:
        return Sine(t, U16(p * static_cast<int32_t>(((static_cast<uint32_t>(S16(c) >> kCarouselShift)) & kCarouselMask) + 1)));
    case kWave9: return Frac(Sine(t, U16(c * kKind9Rate)), Sine(t, p));
    default: return 0;
    }
}

// --- Effects: Start runs to the effect's first output, Resume from one output to the next;
// both return false when the effect ended without one.

bool WaveCheck(const SynthTables& t, SynthState& s, const SynthIo& io)
{
    if (!NoTrigger(s))
        return false;
    s.wavePhase = U16(s.wavePhase + s.waveIncrement);
    Emit(s, io, WaveValue(t, s));
    return true;
}

bool PipsLoop(const SynthTables& t, SynthState& s, const SynthIo& io)
{
    --s.count;
    if (s.count == 0 || !s.go)
        return false;
    s.wavePhase = U16(s.wavePhase + s.waveIncrement);
    Emit(s, io, Sine(t, s.wavePhase));
    return true;
}

bool DtmfCheck(const SynthTables& t, SynthState& s, const SynthIo& io)
{
    if (!NoTrigger(s))
        return false;
    Emit(s, io, AdditiveSum(t, s));
    return true;
}

// One envelope step: partial (time & 15)'s level, between its two segment levels; at a
// segment's end the next level byte comes in.
void Envelope(const SynthTables& t, SynthState& s)
{
    const uint32_t i = s.time & kIndexMask;
    const uint16_t x = U16((s.time & kEnvelopeTimeMask) << kEnvelopeTimeShift);
    s.amplitude[i] = U16(Frac(s.levelTo[i], x) + Frac(s.levelFrom[i], x ^ kQ15One));
    if ((s.time & kEnvelopeTimeMask) == kEnvelopeTimeMask)
    {
        const uint16_t next = static_cast<uint16_t>(DataByte(t, s.dataAddress) << kLevelShift);
        s.levelFrom[i] = s.levelTo[i];
        s.levelTo[i] = next;
        s.dataAddress = U16(s.dataAddress + 1);
    }
}

uint16_t PercussionValue(const SynthTables& t, const SynthState& s)
{
    return Word(t, kPercussionDecode + DataByte(t, s.dataAddress));
}

bool RampStep(const SynthTables& t, SynthState& s)
{
    if (s.ramp == s.rampEnd || s.trigger)
        return false;
    s.ramp = U16(s.ramp + kRampStep);
    s.out = U16(Frac(kRampScale, Sine(t, s.ramp)) + kRampOffset);
    return true;
}

bool Start(const SynthTables& t, SynthState& s, const SynthIo& io, uint8_t cls)
{
    const uint32_t code = Code(io);
    s.step = 0;
    switch (cls)
    {
    case kClassDtmf:
    {
        const uint16_t key = code == kDtmfHash   ? kDtmfHashKey
                             : code == kDtmfStar ? kDtmfStarKey
                                                 : Word(t, kDtmfKeyTable + code - kDtmfZero);
        ClearPartials(s);
        s.increment[0] = Word(t, kDtmfRowTable + static_cast<uint32_t>(S16(key) >> kDtmfRowShift));
        s.increment[1] = Word(t, kDtmfColumnTable + (key & (kDtmfColumns - 1)));
        s.amplitude[0] = s.amplitude[1] = kDtmfLevel;
        s.at = kAtDtmf;
        return DtmfCheck(t, s, io);
    }
    case kClassWave:
        s.waveIncrement = NoteScale(t, kMiddleCStep, InputNote(io));
        s.kind = static_cast<uint8_t>(code & kIndexMask);
        s.wavePhase = 0;
        s.at = kAtWave;
        return WaveCheck(t, s, io);
    case kClassPips:
        s.waveIncrement = NoteScale(t, kMiddleCStep, InputNote(io));
        s.count = static_cast<uint16_t>(((code & kIndexMask) + 1) * kPipSamples);
        s.wavePhase = 0;
        s.go = NoTrigger(s);
        s.at = kAtPips;
        return PipsLoop(t, s, io);
    case kClassInstrument:
    {
        const int32_t note = InputNote(io);
        uint32_t pointer = Word(t, kInstrumentTable + (code & kIndexMask));
        ClearPartials(s);
        for (uint32_t i = 0; i < kSynthPartials; ++i)
            s.increment[i] = NoteScale(t, Word(t, pointer + i), note);
        pointer += kSynthPartials;
        s.count = Word(t, pointer);
        s.dataAddress = U16(static_cast<int32_t>((pointer + 1) * 2));
        for (uint32_t i = 0; i < kLevelBytes; ++i)
        {
            const uint16_t level = static_cast<uint16_t>(DataByte(t, s.dataAddress) << kLevelShift);
            if (i < kSynthPartials)
                s.levelFrom[i] = level;
            else
                s.levelTo[i - kSynthPartials] = level;
            s.dataAddress = U16(s.dataAddress + 1);
        }
        s.time = 0;
        s.at = kAtInstrument;
        Emit(s, io, AdditiveSum(t, s));
        return true;
    }
    case kClassPercussion:
    {
        const uint32_t pointer = Word(t, kPercussionTable + (code & kIndexMask));
        s.count = Word(t, pointer);
        s.dataAddress = U16(static_cast<int32_t>((pointer + 1) * 2));
        s.value = PercussionValue(t, s);
        s.repeat = 1;
        s.at = kAtPercussion;
        Emit(s, io, s.value);
        return true;
    }
    case kClassMute:
        if (code & kIndexMask)
        {
            s.at = kAtUnmute;
            s.repeat = 1;
            s.out = kRail;
        }
        else
        {
            s.at = kAtMute;
            s.out = 0;
        }
        return true;
    case kClassTone:
        s.wavePhase = 0;
        s.at = kAtTone;
        if (!NoTrigger(s))
            return false;
        s.repeat = 0;
        Emit(s, io, Sine(t, s.wavePhase));
        return true;
    default:
        return false;
    }
}

bool Resume(const SynthTables& t, SynthState& s, const SynthIo& io)
{
    switch (s.at)
    {
    case kAtWave:
        s.counter = U16(s.counter + 1);
        return WaveCheck(t, s, io);
    case kAtPips:
        s.go = NoTrigger(s);
        return PipsLoop(t, s, io);
    case kAtDtmf:
        return DtmfCheck(t, s, io);
    case kAtInstrument:
    {
        Envelope(t, s);
        const bool segmentDone = s.time == kSegmentSamples - 1;
        s.time = U16(s.time + 1);
        if (!segmentDone)
        {
            Emit(s, io, AdditiveSum(t, s));
            return true;
        }
        --s.count;
        if (s.count == 0 || !NoTrigger(s))
            return false;
        s.time = 0;
        Emit(s, io, AdditiveSum(t, s));
        return true;
    }
    case kAtPercussion:
        if (s.repeat < kPercussionRepeat)
        {
            ++s.repeat;
            Emit(s, io, s.value);
            return true;
        }
        s.dataAddress = U16(s.dataAddress + 1);
        --s.count;
        if (s.count == 0 || !NoTrigger(s))
            return false;
        s.value = PercussionValue(t, s);
        s.repeat = 1;
        Emit(s, io, s.value);
        return true;
    case kAtMute:   // 0, the ramp down, the low rail
    case kAtUnmute: // the low rail kRailSamples times, the ramp up, 0
    {
        const bool mute = s.at == kAtMute;
        if (s.step == 0)
        {
            if (!mute && s.repeat < kRailSamples)
            {
                ++s.repeat;
                s.out = kRail;
                return true;
            }
            s.ramp = mute ? kRampHigh : kRampLow;
            s.rampEnd = mute ? kRampLow : kRampHigh;
            s.step = 1;
        }
        if (s.step == 1)
        {
            if (RampStep(t, s))
                return true;
            s.out = mute ? kRail : 0;
            s.step = 2;
            return true;
        }
        return false;
    }
    case kAtTone:
        s.wavePhase = U16(s.wavePhase + kToneSteps[s.repeat]);
        ++s.repeat;
        if (s.repeat < kToneStepCount)
        {
            Emit(s, io, Sine(t, s.wavePhase));
            return true;
        }
        if (!NoTrigger(s))
            return false;
        s.repeat = 0;
        Emit(s, io, Sine(t, s.wavePhase));
        return true;
    default:
        return false;
    }
}

bool ClassMatches(uint8_t cls, uint32_t code)
{
    switch (cls)
    {
    case kClassDtmf: return IsDtmf(code);
    case kClassWave: return (code & kClassMask) == kWaveClass;
    case kClassPips: return (code & kClassMask) == kPipsClass;
    case kClassInstrument: return (code & kClassMask) == kInstrumentClass;
    case kClassPercussion: return (code & kClassMask) == kPercussionClass;
    case kClassMute: return (code & kClassMask) == kMuteClass;
    case kClassTone: return (code & kClassMask) == kToneClass;
    default: return false;
    }
}

void StorePlay(SynthIo& io, uint8_t value)
{
    io.playStored = true;
    io.play = value;
}

// The dispatcher from s.nextClass on: the first class that matches REG_SOUND starts; when
// it ends at once the tests go on (a DTMF code ends them). With no effect left: REG_PLAY 0.
void Dispatch(const SynthTables& t, SynthState& s, SynthIo& io)
{
    while (s.nextClass < kClassCount)
    {
        const uint8_t cls = s.nextClass++;
        if (!ClassMatches(cls, Code(io)))
            continue;
        if (Start(t, s, io, cls))
            return;
        if (cls == kClassDtmf)
            break;
    }
    s.at = kAtIdle;
    StorePlay(io, 0);
    io.effectEnded = true;
}

} // namespace

void SynthReset(const SynthTables& tables, SynthState& synth)
{
    synth = SynthState{};
    synth.at = kAtBoot;
    synth.counter = Word(tables, kImageCounter);
}

bool SynthIdle(const SynthState& synth)
{
    return synth.at == kAtIdle && !synth.trigger;
}

bool SynthMayEnd(const SynthState& synth)
{
    if (synth.trigger)
        return true;
    switch (synth.at)
    {
    case kAtPips:
    case kAtInstrument:
    case kAtPercussion:
    case kAtMute:
    case kAtUnmute:
        return true;
    default:
        return false; // idle, or a wave, DTMF or tone that plays until the next trigger
    }
}

void SynthStep(const SynthTables& tables, SynthState& s, SynthIo& io)
{
    switch (s.at)
    {
    case kAtBoot:
        Emit(s, io, 0);
        s.at = kAtBooted;
        return;
    case kAtBooted:
        StorePlay(io, 0);
        s.at = kAtIdle;
        return;
    case kAtIdle:
        if (!s.trigger)
            return;
        s.trigger = 0;
        StorePlay(io, kPlaying);
        s.nextClass = kClassDtmf;
        Dispatch(tables, s, io);
        return;
    default:
        if (Resume(tables, s, io))
            return;
        if (s.at == kAtDtmf)
            s.nextClass = kClassCount; // a DTMF effect ends the dispatcher
        Dispatch(tables, s, io);
        return;
    }
}

} // namespace EveLib
