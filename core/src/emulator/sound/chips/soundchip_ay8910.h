#pragma once

#include <cstdint>
#include <string>
#include <cmath>
#include "common/sound/aystereomode.h"
#include "common/sound/filters/filterdcblocker.h"
#include "common/sound/filters/filter_decimator.h"
#include "common/sound/filters/filter_interpolate.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/chips/ayioportinput.h"
#include "emulator/sound/chips/ayioport.h"
#include "debugger/ttd/ttdserializable.h"  // TTDSerializable (P1.5 peripheral serializer)

/// Information:
/// See:
///     https://en.wikipedia.org/wiki/General_Instrument_AY-3-8910
///     http://map.grauw.nl/resources/sound/generalinstrument_ay-3-8910.pdf
///     http://cpctech.cpc-live.com/docs/ay38912/psgspec.htm
///     https://www.cpcwiki.eu/index.php/Datasheet_AY-8913
///     http://www.armory.com/~rstevew/Public/SoundSynth/Novelty/AY3-8910/start.html
///     http://openmsx.org/doxygen/AY8910_8cc_source.html
///     https://github.com/mamedev/mame/blob/master/src/devices/sound/ay8910.cpp
///     http://spatula-city.org/~im14u2c/intv/jzintv-1.0-beta3/src/ay8910/ay8910.c
///     https://www.julien-nevo.com/arkostracker/index.php/ay-overview/
///     https://github.com/mamedev/mame/blob/master/src/devices/sound/ay8910.cpp

/// Base clock frequency is: 1.75MHz for Pentagon, 1.7734MHz for genuine ZX-Spectrum models
///


/// region <Types>

/// AY command registers enumeration
enum AYRegisterEnum : uint8_t
{
    AY_A_FINE = 0,              // R0
    AY_A_COARSE,                // R1
    AY_B_FINE,                  // R2
    AY_B_COARSE,                // R3
    AY_C_FINE,                  // R4
    AY_C_COARSE,                // R5
    AY_NOISE_PERIOD,            // R6
    AY_MIXER_CONTROL,           // R7
    AY_A_VOLUME,                // R8
    AY_B_VOLUME,                // R9
    AY_C_VOLUME,                // R10
    AY_ENVELOPE_PERIOD_FINE,    // R11
    AY_ENVELOPE_PERIOD_COARSE,  // R12
    AY_ENVELOPE_SHAPE,          // R13
    AY_PORTA,                   // R14
    AY_PORTB                    // R15
};

/// AY tone generators enumeration
enum AYChannelsEnum : uint8_t
{
    AY_CHANNEL_A = 0,
    AY_CHANNEL_B = 1,
    AY_CHANNEL_C = 2
};

/// Chip model (affects DAC curve)
enum class AYChipModel : uint8_t
{
    AY8910 = 0, // Original GI chip - stepped DAC
    YM2149 = 1  // Yamaha clone - smoother DAC curve
};

/// endregion </Types>

/// One AY port write in the AY history (ayhistory.h), recorded AFTER the write is
/// applied by the device that takes the AY ports (the TurboSound pair, the TSFM,
/// the Next's NextAudio), so `chip` is the chip that received it (the direct
/// chip-level portDeviceOutMethod is bypassed by the forwarding paths):
///   port == #FFFD: register select (reg == value); value > 0x0F = chip switch
///   port == #BFFD: data write (reg == currently selected register, value == data)
struct StateNode;

struct AYLogRecord
{
    uint32_t frame = 0;   // Video frame counter at the write
    uint16_t tacts = 0;   // T-states within the frame (z80.t)
    uint16_t pc = 0;      // PC of the OUT instruction (z80.m1_pc)
    uint16_t port = 0;    // Raw port address (#FFFD / #BFFD)
    uint8_t chip = 0;     // Chip index that received the write (0/1, the Next 0-2)
    uint8_t reg = 0;      // Register number (see above)
    uint8_t value = 0;    // Byte written to the port

    void ToState(StateNode& node) const;
};

namespace history
{
template <typename Record>
class DeviceHistory;
}
/// The AY history (ayhistory.h)
using AYHistory = history::DeviceHistory<AYLogRecord>;

class SoundChip_AY8910 : public PortDecoder, public PortDevice, public ttd::TTDSerializable
{
    /// region <Constants>
protected:
    // Audio sampling rate is 44100Hz
    static const int AY_SAMPLING_RATE = 44100;

    // Oversampling factor (we'll be generating at that much higher sampling rate for better resolution)
    static const int AY_OVERSAMPLING_FACTOR = 64;   // For 44100 base sampling rate we'll have 44100 * 64 = 2.822MHz

    // Pentagon 128K/1024K has 1.75MHz AY frequency
    // ZX-Spectrum 128K, +2, +3 has 1.7734MHz AY frequency
    static constexpr int AY_BASE_FREQUENCY = 1'750'000;
    //static constexpr int AY_BASE_FREQUENCY = 1.7734 * 1'000'000;

    static constexpr int CPU_BASE_FREQUENCY = 3'500'000;
    static constexpr int CPU_CYCLES_PER_SAMPLE = CPU_BASE_FREQUENCY / AY_SAMPLING_RATE;

public:
    static const char* AYRegisterNames[16];

    /// Rate of updateMixer(): every render loop ticks the generators once per
    /// 8 AY clocks (updateState(true)), 218.75 kHz
    static constexpr double GENERATOR_RATE = AY_BASE_FREQUENCY / 8.0;

    /// Output DC removal: one-pole high-pass modelling the output coupling
    /// capacitor (FilterDCBlocker). 5 Hz keeps the whole bass band (lower
    /// cutoffs add no 30-150 Hz content on real music) while bounding the slow
    /// DC wander that eats mix headroom (it doubles by 2 Hz)
    static constexpr double OUTPUT_HIGHPASS_HZ = 5.0;

protected:
    // Number of tone generators in AY8910
    static constexpr size_t TONE_CHANNELS = 3;

    // Chip-specific output amplitude (volume) logarithmic conversion table
    static constexpr double AY_DAC_TABLE[] =
    {
        0.0,              0.0,
        0.00999465934234, 0.00999465934234,
        0.01445029373620, 0.01445029373620,
        0.02105745021740, 0.02105745021740,
        0.03070115205620, 0.03070115205620,
        0.04554818036160, 0.04554818036160,
        0.06449988555730, 0.06449988555730,
        0.10736247806500, 0.10736247806500,
        0.12658884565500, 0.12658884565500,
        0.20498970016000, 0.20498970016000,
        0.29221026932200, 0.29221026932200,
        0.37283894102400, 0.37283894102400,
        0.49253070878200, 0.49253070878200,
        0.63532463569100, 0.63532463569100,
        0.80558480201400, 0.80558480201400,
        1.0, 1.0
    };

    static constexpr double YM_DAC_TABLE[] =
    {
        0.0, 0.0,
        0.00465400167849, 0.00772106507973,
        0.01095597772180, 0.01396200503550,
        0.01699855039290, 0.02001983672850,
        0.02436865796900, 0.02969405661100,
        0.03506523231860, 0.04039063096060,
        0.04853894865340, 0.05833524071110,
        0.06805523765930, 0.07777523460750,
        0.09251544975970, 0.11108567940800,
        0.12974746318800, 0.14848554207700,
        0.17666895552000, 0.21155107957600,
        0.24638742656600, 0.28110170138100,
        0.33373006790300, 0.40042725261300,
        0.46738384069600, 0.53443198291000,
        0.63517204547200, 0.75800717174000,
        0.87992675669500, 1.0
    };
    // silentAtRest: amplitude 0 and 1 (volume 0 with the gate open) are the same DAC level, 0
    static_assert(AY_DAC_TABLE[0] == 0.0 && AY_DAC_TABLE[1] == 0.0 && YM_DAC_TABLE[0] == 0.0 && YM_DAC_TABLE[1] == 0.0);

    const double* _volumeDACTablePtr = (double*)&AY_DAC_TABLE;

    /// endregion </Constants>

    /// region <Nested classes>

    /// <b>Information:</b>
    /// Produce the basic square wave tone frequencies for each channel (A, B, C)
    ///
    /// The frequency of each square wave generated by the three Tone Generators
    /// (one each for Channels A, B, and C) is obtained in the PSG by first
    /// counting down the input clock by 16, then by further counting down the
    /// result by the programmed 12-bit Tone Period value. Each 12-bit value
    /// is obtained in the PSG by combining the contents of relative Coarse and
    /// Fine Tune registers. (R1 + R0 for Channel A, R3 + R2 for Channel B,
    /// R5 + R4 for Channel C)
    ///
    /// For 1.75MHz clock that means:
    /// Highest frequency = 109375Hz (1.75MHz / 16)
    /// Lowest frequency = 26.7Hz (1.75MHz / 65536)
    class ToneGenerator
    {
        friend class SoundChip_AY8910;  ///< TTD serialization access (P1.5)

        /// region <Fields>
    protected:
        uint16_t _period;       // Tone Generator channel period (in AY clock cycles)
        uint16_t _counter;      // Current position in the period
        uint8_t _volume;        // Volume amplitude set via registers R10, R11, R12
        bool _envelopeEnabled;  // Is volume driven by envelope? (bit [5] of R10, R11 and R12)
        bool _toneEnabled;      // Is tone enabled? (bits 0, 1, 2 of R7)
        bool _noiseEnabled;     // Is noise enabled? (bits 3, 4, 5 of R7)

        double _panLeft;        // Panning coefficient for left channel (contribution to mixed stereo sample)
        double _panRight;       // Panning coefficient for right channel (contribution to mixed stereo sample)

        bool _out;          // Output bit
        /// endregion </Fields>

        /// region <Constructors / Destructors>
    public:
        ToneGenerator();
        /// endregion </Constructors / Destructors>

        /// region <Methods>
    public:
        void reset();
        void setPeriod(uint8_t fine, uint8_t coarse);
        void setVolume(uint8_t volume);
        void setEnvelopeEnabled(bool value);
        void setToneEnabled(bool value);
        void setNoiseEnabled(bool value);
        void setPanLeft(double value);
        void setPanRight(double value);

        uint8_t volume() const { return _volume; };
        bool envelopeEnabled() const { return _envelopeEnabled; }
        bool toneEnabled() const { return _toneEnabled; }
        bool noiseEnabled() const { return _noiseEnabled; };

        double panLeft() { return _panLeft; }
        double panRight() { return _panRight; }

        bool out() { return _out; };

        // User-controlled mute and volume
        void setMuted(bool muted) { _muted = muted; }
        void setUserVolume(double volume) { _userVolume = std::clamp(volume, 0.0, 1.0); }
        bool isMuted() const { return _muted; }
        double userVolume() const { return _userVolume; }

        bool updateState();

    protected:
        bool _muted = false;        // User mute control
        double _userVolume = 1.0;   // User volume control (0.0 - 1.0)
        /// endregion </Methods>
    };

    /// <b>Information:</b>
    /// Produces a frequency modulated pseudo-random pulse-width square wave output
    ///
    /// The frequency of the noise source is obtained in the PSG by first counting
    /// down the input clock by 16, then by further counting down the result by
    /// the programmed 5-bit Noise Period (R6) value. This 5-bit value consists of
    /// the lower 5-bits (B4-B0) of register R6
    ///
    /// The Random Number Generator of the 8910 is a 17-bit shift register.
    /// The input to the shift register is bit0 XOR bit3, (bit0 is the output)
    class NoiseGenerator
    {
        friend class SoundChip_AY8910;  ///< TTD serialization access (P1.5)

        /// region <Fields>
    protected:
        uint8_t _period;
        uint16_t _counter;  // Current position in the period
        bool _out;          // Output bit

        uint32_t _registerLSFR;
        /// endregion </Fields>

        /// region <Constructors / Destructors>
    public:
        NoiseGenerator();
        virtual ~NoiseGenerator() = default;
        /// endregion </Constructors / Destructors>

        /// region <Methods>
    public:
        void reset();
        void setPeriod(uint8_t period);
        void updateState();
        bool out() { return _out; };
        /// `ticks` x updateState() in one step: the shifts the run contains (one each time the counter reaches
        /// twice the period, the counter then restarting at 0), the register shifted that many times
        void advance(uint32_t ticks)
        {
            if (ticks == 0)
                return;
            // updateState counts first, then tests: a shift at tick i when counter + 1 + i reaches the limit, then
            // one every limit ticks (every tick with a 0 period)
            const uint32_t limit = uint32_t(_period) << 1;
            const uint32_t first = (uint32_t(_counter) + 1 >= limit) ? 0 : limit - uint32_t(_counter) - 1;
            if (first >= ticks)
            {
                _counter = static_cast<uint16_t>(_counter + ticks);
                return;
            }
            const uint32_t stride = limit ? limit : 1;
            const uint32_t shifts = 1 + (ticks - 1 - first) / stride;
            const uint32_t last = first + (shifts - 1) * stride;
            _counter = static_cast<uint16_t>(ticks - 1 - last);
            for (uint32_t i = 0; i < shifts; i++)
                _out = shiftLSFR();
        }

    protected:
        /// Returns LSFR-generated random numbers for noise generator: the output, bit 0. The Random Number Generator of
        /// the 8910 is a 17-bit shift register; the input to the shift register is bit 0 XOR bit 3 (17 stages, 1 tap).
        /// See: https://github.com/mamedev/mame/blob/master/src/devices/sound/ay8910.cpp
        bool shiftLSFR()
        {
            const uint32_t tapBit = (_registerLSFR & 1) ^ ((_registerLSFR >> 3) & 1);
            _registerLSFR = (_registerLSFR >> 1) | (tapBit << 16);
            return _registerLSFR & 1;
        }
        /// endregion </Methods>
    };

    /// <b>Information:</b>
    /// Produces an envelope pattern which can be used to amplitude modulate the
    /// output of each Mixer (for channels A, B, C)
    ///
    /// The frequency of the envelope is obtained in the PSG by first counting down
    /// the input clock by 256, then by further counting down the result by the
    /// programmed 16-bit Envelope Period value. This 16-bit value is obtained in
    /// the PSG by combining the contents of the Envelope Coarse (R12) and
    /// Fine Tune (R11) registers
    ///
    /// For 1.75MHz clock that means:
    /// Highest frequency = 6836Hz (1.75MHz / 256)
    /// Lowest frequency = 0.1045 (1.75MHz / 16777216)
    class EnvelopeGenerator
    {
        friend class SoundChip_AY8910;  ///< TTD serialization access (P1.5)

        /// region <Types>
        enum EnvelopeSegmentTypeEnum : uint8_t
        {
            Envelope_Decay = 0,     // Volume goes down
            Envelope_Attack = 1,    // Volume goes up
            Envelope_StayLow = 2,   // Volume stays low
            Envelope_StayHigh = 3   // Volume stays high
        };

        /// endregion </Types>

        /// region <Constants>
    protected:
        static const uint8_t ENVELOPE_SHAPE_COUNT = 16;
        static const uint8_t ENVELOPE_SEGMENTS = 2;
        static const uint8_t ENVELOPE_COUNTER_BITS = 5;
        static const uint8_t ENVELOPE_COUNTER_MAX = 1 << ENVELOPE_COUNTER_BITS;

        /// What each segment of each shape does. An enum, not a table of handler pointers told apart by address: the
        /// MSVC linker's /OPT:ICF folded the two empty hold handlers into one, so a hold-high segment started at 0
        static const EnvelopeSegmentTypeEnum _segmentTypes[ENVELOPE_SHAPE_COUNT][ENVELOPE_SEGMENTS];
        /// endregion </Constants>

        /// region <Fields>
    protected:
        uint8_t _shape;     // Selected envelope shape
        uint32_t _period;   // Envelope period - 16 bit value. 32 bit variable used to handle overflows
        uint32_t _counter;  // Current position in the period
        uint8_t  _segment;  // Envelope segment
        int8_t _out;        // Envelope generator output (5 bits amplitude value) (Note: it must be signed type to survive decrease below zero)
        /// endregion </Fields>

        /// region <Properties>
    public:
        int16_t period() { return (uint16_t)_period; }
        int8_t shape() { return _shape; }
        int8_t out() const { return _out; };
        /// endregion </Properties>

        /// region <Constructors / Destructors>
    public:
        EnvelopeGenerator();
        virtual ~EnvelopeGenerator() = default;
        /// endregion </Constructors / Destructors>

        /// region <Methods>
    public:
        void reset();
        void setPeriod(uint8_t fine, uint8_t coarse);
        void setShape(uint8_t shape);
        uint8_t updateState();
        /// `ticks` x updateState() in one step: the handler steps the run contains (the first when the counter
        /// reaches the period, then one every period), applied a segment at a time
        void advance(uint32_t ticks);
        /// endregion </Methods>

        /// region <Helper methods>
    protected:
        void resetSegment();
        /// One envelope step: a slide moves the output by one and turns to the other segment when it leaves 0..31
        void step();
        /// endregion </Helper methods>
    };

    /// endregion </Nested classes>

    /// region <Fields>
protected:
    // AY8910 registers
    uint8_t _registers[16] = { 0 };         // CPU-visible register file (reads, state reports)
    uint8_t _appliedRegisters[16] = { 0 };  // generator-side view: what applyRegister() has delivered

    // 3x Tone generators (A,B,C) + 1x Noise Generator + 1x Envelope Generator
    ToneGenerator _toneGenerators[3];
    NoiseGenerator _noiseGenerator;
    EnvelopeGenerator _envelopeGenerator;

    // Register address latch (DA3-DA0 of the last select that matched the chip select)
    uint8_t _currentRegister;

    // Chip select: a select (#FFFD) with any of DA7-DA4 set deselects the chip until the next select of #00-#0F;
    // /RESET does not change it (AY die model, GI and Yamaha data sheets; docs/sound/ay-8910-emulation.md)
    bool _selected = true;

    // Current AY tick
    size_t _tick;

    // Raw 3-channel samples
    double _left[3];
    double _right[3];

    // Mixed stereo samples
    double _mixedLeft;
    double _mixedRight;

    FilterInterpolate _leftFIR;
    FilterInterpolate _rightFIR;

    // Native clock decimation filters (218.75 kHz → 44.1 kHz)
    FilterDecimator _leftDecimator;
    FilterDecimator _rightDecimator;

    // Remove DC offset like the output coupling capacitors (one per side)
    FilterDCBlocker _filterDCLeft{GENERATOR_RATE, OUTPUT_HIGHPASS_HZ};
    FilterDCBlocker _filterDCRight{GENERATOR_RATE, OUTPUT_HIGHPASS_HZ};

    // User-configurable settings
    AYStereoMode _stereoMode = AYStereoMode::ABC;
    AYChipModel _chipModel = AYChipModel::AY8910;

    // Tracks whether this chip has received any register writes (for TurboSound detection)
    bool _hasBeenWritten = false;
    uint8_t _envelopeRestarts = 0;  ///< TakeEnvelopeRestarts

    // Board wiring on the I/O port pins (ayioportinput.h), set by the machine that has some (the 128K family).
    // Null on every other machine: the R14 / R15 read is the chip alone. Board configuration, not chip state:
    // not in the TTD blob, not touched by reset()
    const IAyIoPortInput* _ioPortInput = nullptr;
    // I/O port pins (ayioport.h). The pins are a function of R7 / R14 / R15; the cache only tells a
    // listener's change from a repeat and is refreshed whenever a listener attaches, after reset and
    // after a TTD load, so it carries no state of its own (not in the TTD blob)
    IAyIoPortListener* _ioPortListener = nullptr;
    uint8_t _ioPortPins[AyIoPort::PortCount] = { AyIoPort::InputPins, AyIoPort::InputPins };

    /// endregion </Fields>

    /// region <Interfacing fields>
protected:
    bool _chipAttachedToPortDecoder = false;
    PortDecoder* _portDecoder = nullptr;
    /// endregion </Interfacing fields>

    /// region <Constructors / Destructors>
public:
    SoundChip_AY8910(EmulatorContext* context);
    virtual ~SoundChip_AY8910() = default;
    /// endregion </Constructors / Destructors>

    /// region <Properties>
public:
    FilterInterpolate& firLeft() { return _leftFIR; }
    FilterInterpolate& firRight() { return _rightFIR; }
    FilterDecimator& decimatorLeft() { return _leftDecimator; }
    FilterDecimator& decimatorRight() { return _rightDecimator; }

    double mixedLeft() { return _mixedLeft; }
    double mixedRight() { return _mixedRight; }
    int16_t outLeft() { return (int16_t)(_mixedLeft * (double)INT16_MAX); };
    int16_t outRight() { return (int16_t)(_mixedRight * (double)INT16_MAX); };

    double* left() { return _left; }
    double* right() { return _right; }

    /// endregion </Properties>

    /// region <Methods>
public:
    void reset() override;
    void updateState(bool bypassPrescaler = false);
    void updateMixer();

    /// Every channel at amplitude 0 (volume 0, no envelope: the DAC gives 0 whatever the tone and noise gates do) and
    /// both output filters at rest on 0: updateMixer would leave every output and filter state as it is
    bool silentAtRest() const
    {
        for (const ToneGenerator& tone : _toneGenerators)
        {
            if (tone._envelopeEnabled || tone._volume != 0)
                return false;
        }
        return _filterDCLeft.restsAt(0.0) && _filterDCRight.restsAt(0.0);
    }
    /// The 5-bit amplitude of channel `channel` (0-2) now, 0..31: the tone / noise gate times the volume
    /// (volume x 2 + 1) or the envelope, the index updateMixer gives its DAC table; the user's channel mute and
    /// volume are not applied. For boards that mix the chip's levels themselves (the Pentagon 2.666's linear DAC)
    uint8_t channelAmplitude(uint8_t channel)
    {
        ToneGenerator& tone = _toneGenerators[channel % 3];
        const bool gate = (tone.out() || !tone.toneEnabled()) && (_noiseGenerator.out() || !tone.noiseEnabled());
        if (!gate)
            return 0;
        const int volume = tone.envelopeEnabled() ? _envelopeGenerator.out() : tone.volume() * 2 + 1;
        return static_cast<uint8_t>(volume & 0x1F);
    }
    /// `ticks` x updateState(true) of a chip that is silentAtRest (the mixer would change nothing): the generators
    /// advance, each in one step (the tones and the noise count their turns, the envelope its steps) - the generators do
    /// not depend on each other, so the order within a tick is no matter
    void advanceSilent(uint32_t ticks)
    {
        _tick += ticks;

        _noiseGenerator.advance(ticks);

        _envelopeGenerator.advance(ticks);

        for (ToneGenerator& tone : _toneGenerators)
        {
            if (tone._period == 0)
                continue;  // a 0 period is not played (ToneGenerator::updateState)
            // updateState counts first, then tests: a toggle at tick i when counter + 1 + i reaches the period, then
            // one every period ticks
            const uint32_t period = tone._period;
            const uint32_t first = (uint32_t(tone._counter) + 1 >= period) ? 0 : period - uint32_t(tone._counter) - 1;
            if (first >= ticks)
            {
                tone._counter = static_cast<uint16_t>(tone._counter + ticks);
                continue;
            }
            const uint32_t toggles = 1 + (ticks - 1 - first) / period;
            const uint32_t last = first + (toggles - 1) * period;
            tone._counter = static_cast<uint16_t>(ticks - 1 - last);
            if (toggles & 1)
                tone._out = !tone._out;
        }
    }

    void setMixer(uint8_t mixerValue);
    void setVolume(uint8_t volume, uint8_t channel);

    // Emulate physical interface with ports #BFFD, #FFFD
    /// Register select (#FFFD): #00-#0F selects that register, #10-#FF deselects the chip (isSelected)
    void setRegister(uint8_t regAddr);
    /// What the CPU reads for the selected register (readRegisterOnBus); #FF (nothing drives the bus) while deselected
    uint8_t readCurrentRegister();
    /// Data write (#BFFD) to the selected register; dropped while deselected
    void writeCurrentRegister(uint8_t value);
    /// False after a select of #10-#FF: reads float, data writes are dropped
    bool isSelected() const { return _selected; }

    /// The value a bus read of register regAddr returns (IN #FFFD, the YM2203 data read).
    /// An I/O port in input mode (R7 bit 6 for R14 / port A, bit 7 for R15 / port B, 0 = input)
    /// reads its pins, not the latch: "when in the input mode, the contents of registers R16
    /// and/or R17 will follow the signals applied to the I/O port(s)" (GI AY-3-8910 datasheet).
    /// With nothing attached they read #FF through the on-chip pull-ups ("all pins will read
    /// normally high"); a port in output mode reads its latch. A board that wires the pins
    /// (setIoPortInput) can hold them low: the read is then the chip's level AND the board's
    /// (a pin held low reads 0 in either direction; TODO.md item 4). Every other register reads
    /// the register file
    uint8_t readRegisterOnBus(uint8_t regAddr) const;

    /// Board wiring on the I/O port pins (ayioportinput.h); null detaches. Set by the machine,
    /// never by shared code; it is configuration, so reset() and a TTD load keep it
    void setIoPortInput(const IAyIoPortInput* input) { _ioPortInput = input; }
    const IAyIoPortInput* ioPortInput() const { return _ioPortInput; }

    /// The pin level an I/O port presents while it is an input: the on-chip pull-ups (#FF)
    static constexpr uint8_t IO_PORT_INPUT_PINS = 0xFF;

    // Logic-level interface: the register file itself (the latch for R14 / R15), for snapshot
    // savers and debuggers
    uint8_t readRegister(uint8_t regAddr);
    /// latchRegister + applyRegister at once. t: the write's time for an I/O port listener
    void writeRegister(uint8_t regAddr, uint8_t value, uint64_t t = 0);

    // Split write for devices that time register writes to their T-state:
    // the CPU sees the value at once (latch), the generators get it when the
    // render loop reaches the write's time (apply). Tone and envelope
    // periods combine the halves as the generators know them.
    // The I/O port pins change at the latch (the board sees them at the OUT),
    // reported to the listener with time t (the owner's axis; 0 when the
    // caller has no time, e.g. a snapshot load)
    void latchRegister(uint8_t regAddr, uint8_t value, uint64_t t = 0);
    void applyRegister(uint8_t regAddr, uint8_t value);
    uint8_t getCurrentRegisterIndex() const { return _currentRegister; }

    // User-configurable audio settings
    /// The generator (updateMixer) rate when the owner runs the AY at another clock than 1.75 MHz
    /// (SoundChip_TurboSound::SetPsgClock): the output DC blocker keeps its cutoff in Hz, its state carries on
    void setGeneratorRate(double rate)
    {
        _filterDCLeft.configure(rate, OUTPUT_HIGHPASS_HZ);
        _filterDCRight.configure(rate, OUTPUT_HIGHPASS_HZ);
    }

    void setStereoMode(AYStereoMode mode);

    /// I/O port pins (tdd-midi-line.md §2.1): a listener hears every change of the pins of port A / B
    /// (R14 / R15 while R7 bit 6 / 7 makes the port an output, #FF while it is an input). Null detaches.
    /// Zero cost without a listener: one pointer test per register latch, nothing on the render path.
    /// reset() is silent: the owner resets its listeners on its own time axis
    void setIoPortListener(IAyIoPortListener* listener);
    IAyIoPortListener* ioPortListener() const { return _ioPortListener; }
    /// The pins of `port` as the board sees them now (computed from the register file)
    uint8_t ioPortPins(int port) const
    {
        return AyIoPort::Pins(_registers[AY_MIXER_CONTROL], port, _registers[AY_PORTA + port]);
    }
    void setChipModel(AYChipModel model);
    void setChannelMuted(uint8_t channel, bool muted);
    void setChannelVolume(uint8_t channel, double volume);

    AYStereoMode getStereoMode() const { return _stereoMode; }
    AYChipModel getChipModel() const { return _chipModel; }
    bool isChannelMuted(uint8_t channel) const;
    bool hasBeenWritten() const { return _hasBeenWritten; }
    void clearWrittenFlag() { _hasBeenWritten = false; }
    double getChannelVolume(uint8_t channel) const;

    /// endregion </Methods>

    /// region <I/O port helpers>
protected:
    void refreshIoPortPins();
    void notifyIoPortPins(uint64_t t);
    /// endregion </I/O port helpers>

    /// region <Debug access methods>
public:
    // Access to internal state for debugging
    const uint8_t* getRegisters() const { return _registers; }
    /// R13 writes (each restarts the envelope) since the last call: the haptic feed's ay-envelope (controller manager
    /// haptics.md §4). Host output only, not part of the chip's state
    uint8_t TakeEnvelopeRestarts()
    {
        const uint8_t restarts = _envelopeRestarts;
        _envelopeRestarts = 0;
        return restarts;
    }
    const ToneGenerator* getToneGenerators() const { return _toneGenerators; }
    const NoiseGenerator& getNoiseGenerator() const { return _noiseGenerator; }
    const EnvelopeGenerator& getEnvelopeGenerator() const { return _envelopeGenerator; }
    uint8_t getCurrentRegister() const { return _currentRegister; }
    /// endregion </Debug access methods>

    /// region <PortDevice interface methods>
public:
    uint8_t portDeviceInMethod(uint16_t port) override;
    void portDeviceOutMethod(uint16_t port, uint8_t value) override;
    /// endregion </PortDevice interface methods>

    /// region <Ports interaction>
public:
    bool attachToPorts(PortDecoder* decoder);
    void detachFromPorts();
    /// endregion </Ports interaction>

    /// region <Debug methods>
public:
    uint32_t getToneGeneratorDivisor(uint8_t fine, uint8_t coarse);
    double getToneGeneratorFrequency(size_t baseFrequency, uint8_t fine, uint8_t coarse);
    double getNoiseGeneratorFrequency(size_t baseFrequency, uint8_t divisor);

    std::string printFrequency(double frequency);
    std::string printToneDivisorsFromFrequency(double targetFrequency, double audioChipClockRate);

    std::string dumpAY8910State();
    std::string dumpAY8910MixerState();
    std::string dumpAY8910ToneGeneratorState(uint8_t channel);
    std::string dumpAY8910NoiseGeneratorState();
    std::string dumpAY8910EnvelopeGeneratorState();
    std::string dumpAY8910VolumeState(uint8_t channel);
    /// endregion <Debug methods>

public:
    /// region <TTDSerializable interface (P1.5 - parent TDD 6.4)>
    size_t TTDStateSize() const override;
    void   TTDSaveState(uint8_t* dst) const override;
    void   TTDLoadState(const uint8_t* src) override;
    /// The 73-byte layout as named fields (the table in soundchip_ay8910.cpp); the generators' counters, outputs,
    /// the noise LFSR and the envelope's position are counters. A board appends them under its prefix ("ay0.")
    static void TTDFields(ttd::TTDStateFieldList& out, const std::string& prefix, uint32_t base);
    void TTDDescribeFields(ttd::TTDStateFieldList& out) const override { TTDFields(out, "", 0); }
    /// endregion </TTDSerializable interface>
};

//
// Code Under Test (CUT) wrappers to allow access protected and private properties and methods for unit testing / benchmark purposes
//
#ifdef _CODE_UNDER_TEST

// Expose all internal classes to public
class SoundChip_AY8910CUT : public SoundChip_AY8910
{
public:
    SoundChip_AY8910CUT(EmulatorContext* context) : SoundChip_AY8910(context) {};

    using SoundChip_AY8910::AY_BASE_FREQUENCY;
    using SoundChip_AY8910::CPU_BASE_FREQUENCY;

    using SoundChip_AY8910::ToneGenerator;
    using SoundChip_AY8910::NoiseGenerator;
    using SoundChip_AY8910::EnvelopeGenerator;
};

// Derive CUT class from publicized inner class and make all required fields public as well
class ToneGeneratorCUT : public SoundChip_AY8910CUT::ToneGenerator
{

};

// Derive CUT class from publicized inner class and make all required fields public as well
class NoiseGeneratorCUT: public SoundChip_AY8910CUT::NoiseGenerator
{

};

// Derive CUT class from publicized inner class and make all required fields public as well
class EnvelopeGeneratorCUT : public SoundChip_AY8910CUT::EnvelopeGenerator
{
public:

};

#endif // _CODE_UNDER_TEST