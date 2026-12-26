#include "soundchip_ay8910_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "common/stringhelper.h"
#include "emulator/emulatorcontext.h"
#include "emulator/sound/chips/soundchip_ay8910.h"

/// region <SetUp / TearDown>

void SoundChip_AY8910_Test::SetUp()
{
    // Instantiate emulator with all peripherals, but no configuration loaded
    _context = new EmulatorContext(LoggerLevel::LogError);
    _soundChip = new SoundChip_AY8910CUT(_context);
}

void SoundChip_AY8910_Test::TearDown()
{
    if (_soundChip != nullptr)
    {
        delete _soundChip;
        _soundChip = nullptr;
    }

    delete _context;
    _context = nullptr;
}

/// endregion </Setup / TearDown>


TEST_F(SoundChip_AY8910_Test, writeRegister)
{
    SoundChip_AY8910& soundChip = *_soundChip;

    std::vector<std::tuple<uint16_t, uint8_t>> inputData =
    {

    };

    //_soundChip->writeRegister();
}

TEST_F(SoundChip_AY8910_Test, ToneGenerator)
{
    ToneGeneratorCUT toneGenerator;
}

// Every R13 shape follows the datasheet (GI AY-3-8910 p. 5-22) for three ramps, stepping both ways: tick by tick and
// with advance(). R13 bits: 3 continue, 2 attack, 1 alternate, 0 hold. A hold-high shape (B, D) once read 0 instead of
// 31 on Windows: MSVC's /OPT:ICF folded the two empty hold handlers that the generator told apart by address
TEST_F(SoundChip_AY8910_Test, EveryEnvelopeShapeFollowsTheDatasheet)
{
    for (uint8_t shape = 0; shape < 16; shape++)
    {
        const bool cont = shape & 0b1000, attack = shape & 0b0100, alternate = shape & 0b0010, hold = shape & 0b0001;
        const auto expected = [&](uint32_t step) -> int
        {
            const uint32_t ramp = step / 32, position = step % 32;
            if (ramp > 0 && !cont)
                return 0;
            if (ramp > 0 && hold)
                return (attack != alternate) ? 31 : 0;
            const bool up = attack != (alternate && (ramp & 1));
            return up ? static_cast<int>(position) : 31 - static_cast<int>(position);
        };

        EnvelopeGeneratorCUT ticked;
        EnvelopeGeneratorCUT advanced;
        for (EnvelopeGeneratorCUT* g : {&ticked, &advanced})
        {
            g->setPeriod(1, 0);
            g->setShape(shape);
            g->updateState();  // the first tick only counts; each later one steps (period 1)
        }
        for (uint32_t step = 0; step < 96; step++)
        {
            ASSERT_EQ(expected(step), ticked.out()) << "shape " << int(shape) << " step " << step << " (ticked)";
            ASSERT_EQ(expected(step), advanced.out()) << "shape " << int(shape) << " step " << step << " (advance)";
            ticked.updateState();
            advanced.advance(1);
        }
    }
}

/// region <Reset state and I/O ports>

// The /RESET (power-on, machine reset) state is the datasheets' one: every register is 0
// (GI AY-3-8910: "applying logic 0 to the Reset pin will reset all registers to 0"; Yamaha
// YM2149: "the contents of all registers in the array are reset to 0"; YM2203 /IC: "All the
// content of register array become 0"). R7 = 0 makes both I/O ports inputs, whose pins read
// #FF through the on-chip pull-ups ("when in the input mode, all pins will read normally
// high"). The emulator used to reset R7 to #FF (both ports outputs with latch 0, tone and noise
// off), which a reader of R14 / R15 saw as 0. Sources: docs/inprogress/2026-10-04-ay-reset/TODO.md

namespace
{
/// A chip with every register and the selection moved away from the reset state
void ScrambleRegisters(SoundChip_AY8910& chip)
{
    for (uint8_t reg = 0; reg < 16; reg++)
        chip.writeRegister(reg, static_cast<uint8_t>(0xA5 ^ (reg * 0x11)));
    chip.writeRegister(AY_MIXER_CONTROL, 0xFF);
    chip.setRegister(AY_PORTB);
}

/// The datasheet reset state, checked through every view the emulator has of it
void ExpectDatasheetResetState(SoundChip_AY8910& chip)
{
    const uint8_t* regs = chip.getRegisters();
    for (uint8_t reg = 0; reg < 16; reg++)
    {
        EXPECT_EQ(regs[reg], 0) << "register file R" << int(reg);
        EXPECT_EQ(chip.readRegister(reg), 0) << "readRegister R" << int(reg);
    }
    EXPECT_EQ(chip.getCurrentRegister(), 0) << "selected register";

    // The generator start state is unchanged by the register fix (e4c3bbbaf, b852df9f3): tone and
    // noise stay gated off until the program writes R7, fixed amplitude 0. Pinned in
    // GeneratorStartAfterResetIsUnchanged; whether the gates should follow R7 = 0 is an open
    // owner decision (docs/inprogress/2026-10-04-ay-reset/TODO.md)
    for (uint8_t ch = 0; ch < 3; ch++)
    {
        const auto& tone = chip.getToneGenerators()[ch];
        EXPECT_FALSE(tone.toneEnabled()) << "channel " << int(ch) << " tone gate";
        EXPECT_FALSE(tone.noiseEnabled()) << "channel " << int(ch) << " noise gate";
        EXPECT_EQ(tone.volume(), 0) << "channel " << int(ch) << " amplitude";
        EXPECT_FALSE(tone.envelopeEnabled()) << "channel " << int(ch) << " envelope mode";
    }

    // Both ports are inputs: a bus read gives the pulled-up pins, not the zero latch
    chip.setRegister(AY_PORTA);
    EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0xFF) << "IN #FFFD of R14 (port A input)";
    EXPECT_EQ(chip.readCurrentRegister(), 0xFF) << "R14 bus read";
    chip.setRegister(AY_PORTB);
    EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0xFF) << "IN #FFFD of R15 (port B input)";
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTB), 0xFF) << "R15 bus read";
    chip.setRegister(0);
}
}  // namespace

TEST_F(SoundChip_AY8910_Test, PowerOnStateIsTheDatasheetResetState)
{
    // Construction is power-on: the chip runs reset()
    SoundChip_AY8910CUT chip(_context);
    ExpectDatasheetResetState(chip);
}

TEST_F(SoundChip_AY8910_Test, ResetClearsAllRegisters)
{
    SoundChip_AY8910& chip = *_soundChip;
    ScrambleRegisters(chip);
    ASSERT_EQ(chip.getRegisters()[AY_MIXER_CONTROL], 0xFF);

    chip.reset();
    ExpectDatasheetResetState(chip);
}

TEST_F(SoundChip_AY8910_Test, ResetStateIsSilent)
{
    // Every amplitude is 0 after reset: no output at all
    SoundChip_AY8910& chip = *_soundChip;
    ScrambleRegisters(chip);
    chip.reset();
    for (int n = 0; n < 2000; n++)
    {
        chip.updateState(true);
        ASSERT_EQ(chip.mixedLeft(), 0.0) << "tick " << n;
        ASSERT_EQ(chip.mixedRight(), 0.0) << "tick " << n;
    }
}

/// The generators' start after a reset is pinned bit for bit: the register fix (R7 #FF -> 0) must not
/// move it. Tone counters at 0 with output low, the noise LFSR seeded with 1 (not #FFFFFFFF, see
/// NoiseGenerator::reset), noise period 1 and output low; the first 256 generator ticks of the noise
/// output and of tone A (period 1: toggles every tick) are the same as before the fix. Expected
/// values recorded with the pre-fix reset (R7 = #FF) and re-checked after it
TEST_F(SoundChip_AY8910_Test, GeneratorStartAfterResetIsUnchanged)
{
    SoundChip_AY8910& chip = *_soundChip;
    ScrambleRegisters(chip);
    for (int n = 0; n < 1000; n++)
        chip.updateState(true);  // move every generator away from its start
    chip.reset();

    // TTD blob layout (soundchip_ay8910.cpp): tone n at 17 + 7n (period u16, counter u16, volume,
    // flags, out), noise at 38 (period, counter u16, out, LFSR u32), envelope at 46
    std::vector<uint8_t> blob(chip.TTDStateSize());
    chip.TTDSaveState(blob.data());
    for (size_t ch = 0; ch < 3; ch++)
    {
        const uint8_t* tone = blob.data() + 17 + 7 * ch;
        const uint8_t expectedTone[7] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        EXPECT_EQ(0, std::memcmp(tone, expectedTone, 7)) << "tone " << ch << " start state";
    }
    const uint8_t expectedNoise[8] = {0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00};
    EXPECT_EQ(0, std::memcmp(blob.data() + 38, expectedNoise, 8)) << "noise start state (period 1, LFSR seed 1)";

    // Envelope: shape 0 (R13 = 0 restarts it as a one-shot decay), period 1, counter 0, segment 0, output 31
    const uint8_t expectedEnvelope[11] = {0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F};
    EXPECT_EQ(0, std::memcmp(blob.data() + 46, expectedEnvelope, 11)) << "envelope start state";
    EXPECT_EQ(chip.readRegister(AY_ENVELOPE_SHAPE), 0x00) << "R13 reads 0";

    static const char* const kNoise =
        "0000000000000000000000000000000001100000000000000000000000000110"
        "0001100000000000000000000110000000000110000000000000011000011000"
        "0110000110000000011000000000000000000000011001100001100000000000"
        "0000011001111000000001100000000001100110000111100110000110000110";
    std::string noise;
    std::string toneA;
    for (int n = 0; n < 256; n++)
    {
        chip.updateState(true);
        chip.TTDSaveState(blob.data());
        noise += blob[41] ? '1' : '0';  // noise out
        toneA += blob[23] ? '1' : '0';  // tone A out
        // Envelope output: one decay 31..0, one step per tick, then held at 0
        EXPECT_EQ(static_cast<int8_t>(blob[56]), n < 32 ? 31 - n : 0) << "envelope output at tick " << n;
    }
    EXPECT_EQ(noise, kNoise) << "noise LFSR output after reset";
    std::string expectedTone;
    for (int n = 0; n < 256; n++)
        expectedTone += (n % 2 == 0) ? '1' : '0';
    EXPECT_EQ(toneA, expectedTone) << "tone A output after reset";

    // LFSR after 128 shifts
    chip.TTDSaveState(blob.data());
    uint32_t lfsr = 0;
    std::memcpy(&lfsr, blob.data() + 42, 4);
    EXPECT_EQ(lfsr, 0x8126u);
}

TEST_F(SoundChip_AY8910_Test, OutputPortReadsItsLatchInputPortReadsPins)
{
    SoundChip_AY8910& chip = *_soundChip;
    chip.reset();

    // Latches written while both ports are inputs: the register file keeps them, the bus shows the pins
    chip.writeRegister(AY_PORTA, 0x5A);
    chip.writeRegister(AY_PORTB, 0x3C);
    EXPECT_EQ(chip.readRegister(AY_PORTA), 0x5A) << "register file keeps the latch";
    EXPECT_EQ(chip.readRegister(AY_PORTB), 0x3C) << "register file keeps the latch";
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTA), 0xFF);
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTB), 0xFF);

    // R7 bit 6: port A output - the latch appears, port B stays an input
    chip.writeRegister(AY_MIXER_CONTROL, 0b0100'0000);
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTA), 0x5A);
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTB), 0xFF);

    // R7 bit 7: port B output too
    chip.writeRegister(AY_MIXER_CONTROL, 0b1100'0000);
    chip.setRegister(AY_PORTA);
    EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0x5A);
    chip.setRegister(AY_PORTB);
    EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0x3C);

    // Only port B output; a later latch write shows at once on the output port
    chip.writeRegister(AY_MIXER_CONTROL, 0b1000'0000);
    chip.writeRegister(AY_PORTB, 0x81);
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTA), 0xFF);
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTB), 0x81);

    // Back to inputs: pins again, the latch survives in the register file
    chip.writeRegister(AY_MIXER_CONTROL, 0x00);
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTA), 0xFF);
    EXPECT_EQ(chip.readRegisterOnBus(AY_PORTB), 0xFF);
    EXPECT_EQ(chip.readRegister(AY_PORTA), 0x5A);
    EXPECT_EQ(chip.readRegister(AY_PORTB), 0x81);

    // Every other register reads back through the bus whatever the port directions (the AY's unused bits as 0: see
    // UnusedRegisterBitsReadZeroOnTheAyAndAsWrittenOnTheYm)
    chip.setChipModel(AYChipModel::YM2149);
    for (uint8_t reg = 0; reg < AY_PORTA; reg++)
    {
        const uint8_t value = static_cast<uint8_t>(0x10 + reg);
        chip.writeRegister(reg, value);
        EXPECT_EQ(chip.readRegisterOnBus(reg), value) << "R" << int(reg);
    }
    EXPECT_EQ(chip.readRegisterOnBus(0x10), 0xFF) << "no register 16";
}

// The AY-3-8910 has no storage for a register's unimplemented bits: they read 0 (AY die model over R0-R15; MAME,
// tested on hardware). The YM2149 keeps all 8 bits and returns them. So the usual detect (R1 = #05) finds both, and
// R1 = #55 tells them apart
TEST_F(SoundChip_AY8910_Test, UnusedRegisterBitsReadZeroOnTheAyAndAsWrittenOnTheYm)
{
    SoundChip_AY8910& chip = *_soundChip;
    chip.reset();
    chip.writeRegister(AY_MIXER_CONTROL, 0xFF);  // both ports outputs: R14 / R15 read their latches

    // What the die model reads after writing #FF to each register
    static constexpr uint8_t kAyReadsAfterFF[16] = {0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF,
                                                    0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F, 0xFF, 0xFF};
    for (AYChipModel model : {AYChipModel::AY8910, AYChipModel::YM2149})
    {
        chip.setChipModel(model);
        const bool ay = model == AYChipModel::AY8910;
        SCOPED_TRACE(ay ? "AY-3-8910" : "YM2149");
        for (uint8_t reg = 0; reg < 16; reg++)
        {
            chip.portDeviceOutMethod(0xFFFD, reg);
            chip.portDeviceOutMethod(0xBFFD, 0xFF);
            chip.portDeviceOutMethod(0xFFFD, reg);
            EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), ay ? kAyReadsAfterFF[reg] : 0xFF) << "R" << int(reg);
        }
        EXPECT_EQ(chip.readRegister(AY_A_COARSE), 0xFF) << "the register file keeps the byte; only the bus read masks";

        chip.portDeviceOutMethod(0xFFFD, AY_A_COARSE);
        chip.portDeviceOutMethod(0xBFFD, 0x05);
        EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0x05) << "the detect routine finds either chip";
        chip.portDeviceOutMethod(0xBFFD, 0x55);
        EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), ay ? 0x05 : 0x55) << "the high nibble of R1 tells AY from YM";
    }
}

// DA7-DA4 of a select are a chip select: any of them set deselects the chip, which then floats the bus and drops data
// writes until the next select of #00-#0F. The AY die model shows it for all 240 such values (and the YM2149 data
// sheet says the same): no mirroring, and the register selected before does not take the write
TEST_F(SoundChip_AY8910_Test, ASelectAbove15DeselectsTheChip)
{
    SoundChip_AY8910& chip = *_soundChip;
    chip.reset();

    for (int select = 0x10; select <= 0xFF; select++)
    {
        SCOPED_TRACE(testing::Message() << "select #" << std::hex << select);
        chip.portDeviceOutMethod(0xFFFD, AY_B_COARSE);
        chip.portDeviceOutMethod(0xBFFD, 0x03);
        ASSERT_TRUE(chip.isSelected());

        chip.portDeviceOutMethod(0xFFFD, static_cast<uint8_t>(select));
        EXPECT_FALSE(chip.isSelected());
        EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0xFF) << "nothing drives the bus";
        chip.portDeviceOutMethod(0xBFFD, 0x0A);
        EXPECT_EQ(chip.readRegister(AY_B_COARSE), 0x03) << "the register selected before keeps its value";
        for (uint8_t reg = 0; reg < 16; reg++)
            EXPECT_NE(chip.readRegister(reg), 0x0A) << "R" << int(reg) << " took the write: a mirror";
    }

    // The next select of #00-#0F selects again
    chip.portDeviceOutMethod(0xFFFD, AY_A_FINE);
    EXPECT_TRUE(chip.isSelected());
    chip.portDeviceOutMethod(0xBFFD, 0x5A);
    EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0x5A);
}

// /RESET clears the registers and the address latch but leaves the chip select alone (AY die model)
TEST_F(SoundChip_AY8910_Test, ResetDoesNotReselectADeselectedChip)
{
    SoundChip_AY8910& chip = *_soundChip;
    chip.portDeviceOutMethod(0xFFFD, 0x13);
    chip.reset();

    EXPECT_FALSE(chip.isSelected());
    EXPECT_EQ(chip.portDeviceInMethod(0xFFFD), 0xFF);
    chip.portDeviceOutMethod(0xBFFD, 0x33);
    EXPECT_EQ(chip.readRegister(AY_A_FINE), 0x00) << "the write after the reset is dropped";
}

// The TTD state keeps the chip select in the register byte (bit 4), so a restore lands deselected too
TEST_F(SoundChip_AY8910_Test, TtdStateKeepsTheChipSelect)
{
    SoundChip_AY8910& chip = *_soundChip;
    std::vector<uint8_t> state(chip.TTDStateSize());

    chip.portDeviceOutMethod(0xFFFD, AY_C_FINE);
    chip.portDeviceOutMethod(0xFFFD, 0xFE);
    chip.TTDSaveState(state.data());
    chip.portDeviceOutMethod(0xFFFD, AY_A_FINE);
    ASSERT_TRUE(chip.isSelected());

    chip.TTDLoadState(state.data());
    EXPECT_FALSE(chip.isSelected());
    chip.portDeviceOutMethod(0xBFFD, 0x44);
    EXPECT_EQ(chip.readRegister(AY_A_FINE), 0x00);
    EXPECT_EQ(chip.readRegister(AY_C_FINE), 0x00);

    chip.portDeviceOutMethod(0xFFFD, AY_C_FINE);
    chip.TTDSaveState(state.data());
    chip.portDeviceOutMethod(0xFFFD, 0x20);
    chip.TTDLoadState(state.data());
    EXPECT_TRUE(chip.isSelected());
    EXPECT_EQ(chip.getCurrentRegister(), AY_C_FINE);
}

/// endregion </Reset state and I/O ports>

/// region <Generators period/frequency tests>

TEST_F(SoundChip_AY8910_Test, GetToneGeneratorDivisor)
{
    uint32_t minDivisor = 0xFFFF'FFFF;
    uint32_t maxDivisor = 0x0000'0000;

    // Only 12 bits used for tone generator. What's exceed should be masked
    for (int i = 0; i < (1 << 16); i++)
    {
        /// Mask everything above 12-bit for reference value
        uint32_t refDivisor = i & ((1 << 12) - 1);
        if (refDivisor == 0)
            refDivisor = 1;
        refDivisor *= 16;

        uint8_t coarse = i >> 8;        // Sending all 8 bits instead of 4 and expect that method under test will mask correctly
        uint8_t fine = i & 0b1111'1111;

        uint32_t divisor = _soundChip->getToneGeneratorDivisor(fine, coarse);

        EXPECT_EQ(divisor, refDivisor);

        if (divisor < minDivisor)
            minDivisor = divisor;
        if (divisor > maxDivisor)
            maxDivisor = divisor;
    }

    double baseFrequency = static_cast<double>(_soundChip->AY_BASE_FREQUENCY) / 16.0;
    std::cout << StringHelper::Format("minDivisor: 0x%08X  maxDivisor: 0x%08X", minDivisor, maxDivisor) << std::endl;
    std::cout << StringHelper::Format("minFreq:    %.2lfHz      maxFreq:    %.02lfHz", baseFrequency / maxDivisor, baseFrequency / (minDivisor + 1));
}

TEST_F(SoundChip_AY8910_Test, GetToneGeneratorFrequency)
{
    double minFrequency = 100'000'000.0;
    double maxFrequency = 0.0;
    double baseFrequency = static_cast<double>(_soundChip->AY_BASE_FREQUENCY);

    // Only 12 bits used for tone generator. What's exceed should be masked
    for (int i = 0; i < (1 << 16); i++)
    {
        // Mask everything above 12-bit for reference value
        uint32_t refDivisor = i & ((1 << 12) - 1);
        if (refDivisor == 0)
            refDivisor = 1;
        double refFrequency = baseFrequency / (16 * refDivisor);

        uint8_t coarse = i >> 8;        // Sending all 8 bits instead of 4 and expect that method under test will mask correctly
        uint8_t fine = i & 0b1111'1111;

        double frequency = _soundChip->getToneGeneratorFrequency(1.75 * 1'000'000, fine, coarse);

        EXPECT_EQ(frequency, refFrequency);

        if (frequency < minFrequency)
            minFrequency = frequency;
        if (frequency > maxFrequency)
            maxFrequency = frequency;
    }

    std::cout << StringHelper::Format("minFreq:    %.2lfHz      maxFreq:    %.02lf    @%s", minFrequency, maxFrequency, _soundChip->printFrequency(_soundChip->AY_BASE_FREQUENCY).c_str());

    if (_soundChip->AY_BASE_FREQUENCY == 1.75 * 1'000'000)
    {
        ASSERT_NEAR(minFrequency, 26.71, 0.01);
        ASSERT_NEAR(maxFrequency, 109375.0, 0.01);
    }
    else if (_soundChip->AY_BASE_FREQUENCY == 1.7734 * 1'000'000)
    {
        ASSERT_NEAR(minFrequency, 27.07, 0.01);
        ASSERT_NEAR(maxFrequency, 110837.5, 0.01);
    }
}

TEST_F(SoundChip_AY8910_Test, GetNoiseGeneratorFrequency)
{
    double minFrequency = 100'000'000.0;
    double maxFrequency = 0.0;
    double baseFrequency = static_cast<double>(_soundChip->AY_BASE_FREQUENCY);

    // Only 5 bits used for noise generator. What's exceed should be masked
    for (int i = 0; i < (1 << 8); i++)
    {
        // Mask everything above 5-bit for reference value
        uint32_t refDivisor = i & ((1 << 5) - 1);
        if (refDivisor == 0)
            refDivisor = 1;
        double refFrequency = baseFrequency / (16 * refDivisor);

        double frequency = _soundChip->getNoiseGeneratorFrequency(1.75 * 1'000'000, i);

        ASSERT_NEAR(frequency, refFrequency, 0.01);

        if (frequency < minFrequency)
            minFrequency = frequency;
        if (frequency > maxFrequency)
            maxFrequency = frequency;
    }

    std::cout << StringHelper::Format("minFreq:    %.2lfHz      maxFreq:    %.02lf    @%s", minFrequency, maxFrequency, _soundChip->printFrequency(_soundChip->AY_BASE_FREQUENCY).c_str());

    if (_soundChip->AY_BASE_FREQUENCY == 1.75 * 1'000'000)
    {
        ASSERT_NEAR(minFrequency, 3528.23, 0.01);
        ASSERT_NEAR(maxFrequency, 109375.0, 0.01);
    }
    else if (_soundChip->AY_BASE_FREQUENCY == 1.7734 * 1'000'000)
    {
        ASSERT_NEAR(minFrequency, 27.067, 0.01);
        ASSERT_NEAR(maxFrequency, 110837.5, 0.01);
    }
}

TEST_F(SoundChip_AY8910_Test, printToneDivisorsFromFrequency)
{
    std::string message = _soundChip->printToneDivisorsFromFrequency(440.0, 1750000);
    std::cout << message;
}

/// endregion </Generators period/frequency tests>

/// region <Timings tests>
TEST_F(SoundChip_AY8910_Test, GetAYClockStateCounter)
{

}
/// endregion </Timings tests>
/// region <Output DC removal>

// The output DC remover is a one-pole high-pass (FilterDCBlocker, the output
// coupling capacitor), not the former 1024-sample moving average. Pinned at
// chip level: a burst leaves no delayed step (BW Demo music start: an R13
// write restarted the envelope for ~0.3 ms and the moving average answered
// with a step 4.7 ms later), and the bass fundamental survives.

TEST_F(SoundChip_AY8910_Test, OutputDcRemovalLeavesNoDelayedStepAfterBurst)
{
    SoundChip_AY8910& chip = *_soundChip;
    chip.writeRegister(AY_MIXER_CONTROL, 0x3F);  // tone and noise off: channel A is a plain DC level
    chip.writeRegister(AY_A_VOLUME, 0x0F);

    const size_t burst = size_t(0.0003 * SoundChip_AY8910::GENERATOR_RATE);
    double height = 0.0;
    for (size_t n = 0; n < burst; n++)
    {
        chip.updateState(true);
        height = std::max(height, chip.mixedLeft());
    }
    ASSERT_GT(height, 0.1) << "the burst did not reach the output";

    chip.writeRegister(AY_A_VOLUME, 0x00);
    chip.updateState(true);  // the falling edge itself

    // 20 ms of tail: four times the old 1024-sample (4.68 ms) window. The
    // moving average gave the burst back as a ramp as long as the burst
    // (0.3 ms, a click), so the change is measured over 0.5 ms spans, not
    // between neighbouring samples
    const size_t span = size_t(0.0005 * SoundChip_AY8910::GENERATOR_RATE);
    std::vector<double> tail;
    for (size_t n = 0; n < size_t(0.02 * SoundChip_AY8910::GENERATOR_RATE); n++)
    {
        chip.updateState(true);
        tail.push_back(chip.mixedLeft());
    }
    double maxChange = 0.0;
    for (size_t n = span; n < tail.size(); n++)
        maxChange = std::max(maxChange, std::fabs(tail[n] - tail[n - span]));
    EXPECT_LT(maxChange, height * 2e-3) << "a step after the burst ended";
}

TEST_F(SoundChip_AY8910_Test, OutputDcRemovalKeepsBassFundamental)
{
    // Square tone on channel A at volume 15; fundamental amplitude by
    // correlation over whole periods after 0.5 s of settling. The moving
    // average cut 50 Hz by ~21 dB; the 5 Hz high-pass by ~0.04 dB
    auto fundamental = [this](uint16_t tonePeriod) -> double
    {
        SoundChip_AY8910CUT chip(_context);
        chip.writeRegister(AY_A_FINE, uint8_t(tonePeriod & 0xFF));
        chip.writeRegister(AY_A_COARSE, uint8_t(tonePeriod >> 8));
        chip.writeRegister(AY_MIXER_CONTROL, 0x3E);  // tone A only
        chip.writeRegister(AY_A_VOLUME, 0x0F);

        const double ticksPerPeriod = 2.0 * tonePeriod;  // 16 AY clocks per step, 8 per tick
        const double w = 2.0 * 3.14159265358979323846 / ticksPerPeriod;
        const size_t settle = size_t(0.5 * SoundChip_AY8910::GENERATOR_RATE);
        const size_t measure = size_t(ticksPerPeriod) * 10;
        double sc = 0, cc = 0;
        for (size_t n = 0; n < settle + measure; n++)
        {
            chip.updateState(true);
            if (n >= settle)
            {
                sc += chip.mixedLeft() * std::sin(w * double(n));
                cc += chip.mixedLeft() * std::cos(w * double(n));
            }
        }
        return 2.0 * std::sqrt(sc * sc + cc * cc) / double(measure);
    };

    const double at1k = fundamental(109);    // 1003 Hz
    const double at50 = fundamental(2188);   // 49.99 Hz
    ASSERT_GT(at1k, 0.05) << "the tone did not reach the output";
    EXPECT_GT(20.0 * std::log10(at50 / at1k), -0.1) << "bass fundamental attenuated";
}

/// endregion </Output DC removal>

/// region <Silent advance>

// advanceSilent(k) (the quiet ticks of the AY devices) moves the generators as k updateState(true) do: every envelope
// shape, short and long periods of the envelope, tones (0 included) and noise (periods 0-31), runs of 1-40 ticks; the whole generator
// state (the TTD blob: tone, noise, envelope) compared after every run
TEST_F(SoundChip_AY8910_Test, SilentAdvanceMovesTheGeneratorsAsTickByTick)
{
    uint32_t seed = 0xA51E7u;
    auto next = [&seed]() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    };
    for (uint8_t shape = 0; shape < 16; shape++)
    {
        for (uint16_t envelopePeriod : {0, 1, 2, 3, 5, 31, 300})
        {
            const uint8_t noisePeriod = std::array<uint8_t, 5>{0, 1, 2, 5, 31}[(shape + envelopePeriod) % 5];
            SoundChip_AY8910CUT batch(_context);
            SoundChip_AY8910CUT ticks(_context);
            for (SoundChip_AY8910CUT* chip : {&batch, &ticks})
            {
                chip->writeRegister(AY_A_FINE, 3);   // tone A: period 3
                chip->writeRegister(AY_B_FINE, 0);   // tone B: period 0, not played
                chip->writeRegister(AY_C_FINE, 0x34);
                chip->writeRegister(AY_C_COARSE, 0x01);
                chip->writeRegister(AY_NOISE_PERIOD, noisePeriod);
                chip->writeRegister(AY_MIXER_CONTROL, 0x00);
                chip->writeRegister(AY_ENVELOPE_PERIOD_FINE, static_cast<uint8_t>(envelopePeriod));
                chip->writeRegister(AY_ENVELOPE_PERIOD_COARSE, static_cast<uint8_t>(envelopePeriod >> 8));
                chip->writeRegister(AY_ENVELOPE_SHAPE, shape);
            }
            std::vector<uint8_t> a(batch.TTDStateSize()), b(ticks.TTDStateSize());
            for (int run = 0; run < 400; run++)
            {
                const uint32_t length = 1 + next() % 40;
                batch.advanceSilent(length);
                for (uint32_t i = 0; i < length; i++)
                    ticks.updateState(true);
                batch.TTDSaveState(a.data());
                ticks.TTDSaveState(b.data());
                ASSERT_EQ(a, b) << "shape " << int(shape) << " envelope period " << envelopePeriod << " run " << run;
            }
        }
    }
}

/// endregion </Silent advance>
