// The AY device's step gate (SoundChip_TurboSound::handleStep, settleSteps) against every step taken the full way: two
// machines with the plain AY (one chip, or the two-AY TurboSound) run the same program - random register writes at random
// places in the frame, dense and sparse (long silences between bursts) - one with the gate closed, and the sound each
// sends to the host must be the same sample for sample, and the device state (the TTD blob) the same at the end; HQ, LQ
// and a 2x host speed (the gate holds only at 1x).

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testtier.h"
#include "base/featuremanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/mainloop.h"
#include "emulator/memory/memory.h"
#include "emulator/sound/chips/soundchip_turbosound.h"
#include "emulator/sound/soundmanager.h"

namespace
{
void Capture(void* obj, int16_t* samples, size_t numSamples)
{
    auto* sink = static_cast<std::vector<int16_t>*>(obj);
    sink->insert(sink->end(), samples, samples + numSamples);
}

/// A loop writing a random register of a random chip with a random value, then waiting a random while (sparse: up to a
/// third of a frame and more), with a write above the SSG registers (#28, ignored) now and then. Interrupts off
std::vector<uint8_t> Program(bool sparse)
{
    std::vector<uint8_t> code = {
        0xF3,              // di
        0x31, 0xF0, 0xBF,  // ld sp,#BFF0
    };
    const size_t loop = code.size();
    code.insert(code.end(), {
                                0xED, 0x5F, 0xE6, 0x01, 0xF6, 0xFE,  // ld a,r : and 1 : or #FE (chip 1 / 0 on the TurboSound)
                                0x01, 0xFD, 0xFF, 0xED, 0x79,        // ld bc,#FFFD : out (c),a
                                0xED, 0x5F, 0xE6, 0x0F,              // ld a,r : and #0F (an SSG register)
                                0xED, 0x79,                          // out (c),a
                                0xED, 0x5F, 0x06, 0xBF, 0xED, 0x79,  // ld a,r : ld b,#BF : out (c),a (its value)
                                0xED, 0x5F, 0xE6, 0x07, 0x20, 0x0C,  // ld a,r : and 7 : jr nz,+12 (1 in 8)
                                0x3E, 0x28, 0x06, 0xFF, 0xED, 0x79,  // ld a,#28 : ld b,#FF : out (c),a
                                0xED, 0x5F, 0x06, 0xBF, 0xED, 0x79,  // ld a,r : ld b,#BF : out (c),a
                            });
    if (sparse)
        code.insert(code.end(), {
                                    0xED, 0x5F, 0x67, 0x2E, 0x00,  // ld a,r : ld h,a : ld l,0 (up to 255 x 256 turns)
                                    0x2B, 0x7C, 0xB5, 0x20, 0xFB,  // dec hl : ld a,h : or l : jr nz,-5
                                });
    else
        code.insert(code.end(), {
                                    0xED, 0x5F, 0xE6, 0x3F, 0x3C, 0x47,  // ld a,r : and #3F : inc a : ld b,a
                                    0x10, 0xFE,                          // djnz $
                                });
    code.push_back(0x18);  // jr loop
    code.push_back(static_cast<uint8_t>(loop - (code.size() + 1)));
    return code;
}

/// Beeps after silences: a tone on A, then volume 15 for a moment and 0 for some three seconds (the output filters settle
/// and the device sleeps) with a random extra wait, again and again - the writes land mid-frame while the device sleeps
std::vector<uint8_t> BeepsAfterSilence()
{
    std::vector<uint8_t> code = {
        0xF3,              // di
        0x31, 0xF0, 0xBF,  // ld sp,#BFF0
        0x01, 0xFD, 0xFF, 0x3E, 0x00, 0xED, 0x79, 0x06, 0xBF, 0x3E, 0x40, 0xED, 0x79,  // R0 = #40
        0x06, 0xFF, 0x3E, 0x01, 0xED, 0x79, 0x06, 0xBF, 0x3E, 0x01, 0xED, 0x79,        // R1 = #01
        0x06, 0xFF, 0x3E, 0x07, 0xED, 0x79, 0x06, 0xBF, 0x3E, 0x3E, 0xED, 0x79,        // R7 = #3E
    };
    const size_t loop = code.size();
    code.insert(code.end(), {
                                0x06, 0xFF, 0x3E, 0x08, 0xED, 0x79, 0x06, 0xBF, 0x3E, 0x0F, 0xED, 0x79,  // R8 = 15
                                0x21, 0x00, 0x08, 0x2B, 0x7C, 0xB5, 0x20, 0xFB,                          // ~53 000 T
                                0x06, 0xFF, 0x3E, 0x08, 0xED, 0x79, 0x06, 0xBF, 0x3E, 0x00, 0xED, 0x79,  // R8 = 0
                                0x16, 0x07,                                                              // ld d,7
                                0x21, 0x00, 0x00, 0x2B, 0x7C, 0xB5, 0x20, 0xFB,  // ld hl,0 : 65536 turns (1.7 M T)
                                0x15, 0x20, 0xF5,                                // dec d : jr nz (3.4 s in all)
                                0xED, 0x5F, 0x67, 0x2E, 0x00, 0x2B, 0x7C, 0xB5, 0x20, 0xFB,  // ld a,r : ld h,a : a random wait
                                0x01, 0xFD, 0xFF,                                // ld bc,#FFFD
                            });
    code.push_back(0x18);  // jr loop
    code.push_back(static_cast<uint8_t>(loop - (code.size() + 1)));
    return code;
}

class Twin
{
public:
    Twin(TurboSoundKind kind, bool gate, bool hq, uint8_t speed, bool sparse, bool beeps = false)
    {
        _emulator = EmulatorTestHelper::CreateEmulatorWithTurboSoundKind("PENTAGON", kind, LoggerLevel::LogError);
        EXPECT_NE(_emulator, nullptr);
        if (!_emulator)
            return;
        _context = _emulator->GetContext();
        _context->pFeatureManager->setFeature(Features::kSoundGeneration, true);
        _context->pFeatureManager->setFeature(Features::kSoundHQ, hq);
        _tsfm = dynamic_cast<SoundChip_TurboSound*>(_context->pSoundManager->getTurboSound());
        EXPECT_NE(_tsfm, nullptr);
        if (_tsfm)
        {
            _tsfm->setStepGate(gate);
            _tsfm->setQuietTicksEnabled(gate);  // the full way renders every tick: no quiet runs either
        }
        if (speed != 1)
        {
            EXPECT_TRUE(_emulator->SetSpeedMultiplier(speed));
        }
        _context->pAudioCallback.store(&Capture, std::memory_order_release);
        _context->pAudioManagerObj.store(&_sound, std::memory_order_release);

        const std::vector<uint8_t> code = beeps ? BeepsAfterSilence() : Program(sparse);
        for (size_t i = 0; i < code.size(); i++)
            _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), code[i]);
        Z80& z80 = *_context->pCore->GetZ80();
        z80.pc = 0x8000;
        z80.iff1 = z80.iff2 = 0;
        z80.halted = 0;
    }

    ~Twin()
    {
        if (!_emulator)
            return;
        _context->pAudioCallback.store(nullptr, std::memory_order_release);
        _context->pAudioManagerObj.store(nullptr, std::memory_order_release);
        EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    bool Ready() const { return _emulator && _tsfm; }
    void Frame() { reinterpret_cast<MainLoop_CUT*>(_context->pMainLoop)->RunFrame(); }
    /// The CPU runs `tStates` more (frames end inside as they come); on the timeline, so the last instruction's
    /// overshoot comes off the next run and many short runs end where one long run does
    void RunT(uint64_t tStates) { _emulator->RunTStates(tStates, true, /*onTimeline=*/true); }
    uint64_t T() const { return _context->pCore->GetZ80()->t; }
    uint32_t FrameT() const { return _context->config.frame; }
    /// An entry other than handleStep, at the place the CPU stopped at: what a TTD capture does to the device
    void Entry() { (void)State(); }
    const std::vector<int16_t>& Sound() const { return _sound; }
    uint64_t QuietTicks() const { return _tsfm->quietTicks(); }
    ttd::TTDStateFieldList Fields() const
    {
        ttd::TTDStateFieldList out;
        _tsfm->TTDDescribeFields(out);
        return out;
    }
    std::vector<uint8_t> State() const
    {
        std::vector<uint8_t> blob(_tsfm->TTDStateSize());
        _tsfm->TTDSaveState(blob.data());
        return blob;
    }

private:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    SoundChip_TurboSound* _tsfm = nullptr;
    std::vector<int16_t> _sound;
};

void Lockstep(TurboSoundKind kind, bool hq, uint8_t speed, bool sparse, int frames, bool beeps = false)
{
    Twin gated(kind, true, hq, speed, sparse, beeps);
    Twin full(kind, false, hq, speed, sparse, beeps);
    ASSERT_TRUE(gated.Ready());
    ASSERT_TRUE(full.Ready());
    for (int frame = 0; frame < frames; frame++)
    {
        gated.Frame();
        full.Frame();
        ASSERT_EQ(gated.Sound().size(), full.Sound().size()) << "frame " << frame;
        if (gated.Sound() != full.Sound())
        {
            size_t first = 0;
            while (gated.Sound()[first] == full.Sound()[first])
                first++;
            FAIL() << (kind == TurboSoundKind::AY ? "TS " : "AY ") << (hq ? "HQ" : "LQ") << " x" << int(speed) << (sparse ? " sparse" : " dense") << ": frame " << frame
                   << " differs first at sample " << first;
        }
    }
    EXPECT_EQ(gated.State(), full.State()) << "the device state at the end";
    if (beeps)
    {
        EXPECT_GT(gated.QuietTicks(), 0u) << "the device never slept";
    }
}
}  // namespace

/// TTD records by capturing the machine's state (the device's TTDSaveState among it) at places the CPU did not choose:
/// an entry other than handleStep, which books the steps the gate held. The sound must not notice: the same program, once
/// run frame after frame and once in pieces of random length with such an entry between them, sends the host the same
/// samples
void Disturbed(TurboSoundKind kind, bool hq, bool sparse, bool beeps, int frames)
{
    Twin quiet(kind, true, hq, 1, sparse, beeps);
    Twin disturbed(kind, true, hq, 1, sparse, beeps);
    ASSERT_TRUE(quiet.Ready());
    ASSERT_TRUE(disturbed.Ready());
    uint32_t rng = 12345;
    auto next = [&rng](uint32_t limit) {
        rng = rng * 1664525u + 1013904223u;
        return 1 + (rng >> 8) % limit;
    };
    for (int frame = 0; frame < frames; frame++)
    {
        const uint32_t frameT = quiet.FrameT();
        quiet.RunT(frameT);
        // the pieces: from a few T-states (inside one instruction's reach) to a third of a frame
        uint32_t left = frameT;
        while (left)
        {
            const uint32_t piece = std::min<uint32_t>(left, next(frame % 3 == 0 ? 40 : frameT / 3));
            disturbed.RunT(piece);
            disturbed.Entry();
            left -= piece;
        }
        ASSERT_EQ(quiet.T(), disturbed.T()) << "frame " << frame << ": the two machines stopped at different places";
        ASSERT_EQ(quiet.Sound().size(), disturbed.Sound().size()) << "frame " << frame;
        if (quiet.Sound() != disturbed.Sound())
        {
            size_t first = 0;
            while (quiet.Sound()[first] == disturbed.Sound()[first])
                first++;
            FAIL() << (hq ? "HQ" : "LQ") << (sparse ? " sparse" : " dense") << (beeps ? " beeps" : "") << ": frame " << frame
                   << " differs first at sample " << first << " of " << quiet.Sound().size();
        }
    }
    const std::vector<uint8_t> a = quiet.State();
    const std::vector<uint8_t> b = disturbed.State();
    if (a != b)
    {
        std::string diff;
        for (const ttd::TTDStateField& f : quiet.Fields())
            if (std::memcmp(a.data() + f.offset, b.data() + f.offset, f.size) != 0)
            {
                diff += " " + f.name + "(";
                for (uint32_t k = 0; k < f.size && k < 8; k++)
                {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "%02x/%02x ", a[f.offset + k], b[f.offset + k]);
                    diff += hex;
                }
                diff += ")";
            }
        ADD_FAILURE() << "the device state at the end differs:" << diff;
    }
    if (beeps)
    {
        EXPECT_GT(disturbed.QuietTicks(), 0u) << "the device never slept: no entry landed in a silence";
    }
}

// Machine-bound: two machines run whole frames of sound (~1 ms each), longer than 50 ms
TEST(AyStepGate_Test, DenseWritesMatchEveryStepTakenTheFullWay)
{
    Lockstep(TurboSoundKind::AY, true, 1, false, 40);
    Lockstep(TurboSoundKind::Single, true, 1, false, 20);
    Lockstep(TurboSoundKind::AY, false, 1, false, 20);
}

TEST(AyStepGate_Test, SparseWritesAndSilencesMatchEveryStepTakenTheFullWay)
{
    Lockstep(TurboSoundKind::AY, true, 1, true, 80);
    Lockstep(TurboSoundKind::Single, false, 1, true, 30);
}

TEST(AyStepGate_Test, AFasterHostClockMatchesEveryStepTakenTheFullWay)
{
    Lockstep(TurboSoundKind::AY, true, 2, false, 20);
    Lockstep(TurboSoundKind::AY, true, 2, true, 30);
}

// The device sleeps through each silence (the quiet deferral: the gate holds to the next entry) and wakes at the CPU's
// write in the middle of a frame. A beep comes every 167-191 frames (3.4 s of silence and a random wait). The default
// run: 200 frames, the first silence slept through and the next beep's wake (~0.5 s at load); the long tier: 600
// frames, three beeps after silences
TEST(AyStepGate_Test, BeepsAfterSilencesMatchEveryStepTakenTheFullWay)
{
    Lockstep(TurboSoundKind::AY, true, 1, false, TestTier::Pick(200, 600), true);
}

// Long tier only: a TTD capture between instructions books the steps the gate held, and that must not change the
// sound (dense and sparse writes, the single AY, and a capture inside a silence the device sleeps through). No defect is
// known; the case guards the step gate against a regression the lockstep tests above cannot see
TEST(AyStepGate_Test, EntriesBetweenInstructionsDoNotChangeTheSound)
{
    if (!TestTier::Long())
        GTEST_SKIP() << "long tier (UNREAL_LONG_TESTS=1)";
    Disturbed(TurboSoundKind::AY, true, false, false, 30);
    Disturbed(TurboSoundKind::AY, true, true, false, 30);
    Disturbed(TurboSoundKind::Single, false, true, false, 20);
    Disturbed(TurboSoundKind::AY, true, false, true, 400);
}
