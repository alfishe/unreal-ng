// RZX recording (emulator/rzx/rzxrecorder.h, loaders/rzx/rzxwriter.h; design §12):
// the writer against the reader, the recorder's frame bookkeeping, and the main
// check - a recorded run played back strictly ends with no desync in the state
// the recording stopped in (registers, R, every RAM page, #7FFD). Programs mix
// DI stretches across the INT pulse, EI just before a DI, HALT with and without
// interrupts, keyboard and floating-bus INs; the 128K and Pentagon cases run
// their ROM with keys pressed.

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "_helpers/rzxtestbuilder.h"
#include "_helpers/testpathhelper.h"
#include "base/featuremanager.h"
#include "common/filehelper.h"
#include "debugger/debugmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/memory/memory.h"
#include "emulator/rzx/rzxrecorder.h"
#include "loaders/rzx/rzxreader.h"
#include "loaders/rzx/rzxwriter.h"

using namespace rzx;

namespace
{
    /// The IN values a frame replays (a repeat: the previous stored frame's)
    std::vector<uint8_t> FrameIns(const InputBlock& block, const Frame& frame)
    {
        return {block.inValues.begin() + frame.inOffset, block.inValues.begin() + frame.inOffset + frame.inCount};
    }

    File SampleFile()
    {
        File file;
        file.hasCreator = true;
        file.creator = {"Unreal-NG test", 1, 2};
        Snapshot snapshot;
        snapshot.extension = "z80";
        snapshot.compressed = true;
        snapshot.data = Z80Snapshot48K({0xDB, 0xFE, 0x18, 0xFC}, 0x8000);
        file.snapshots.push_back(snapshot);

        InputBlock block;
        block.tstates = 1234;
        block.compressed = true;
        block.inValues = {0xBF, 0xFE, 0x1F};
        block.frames.push_back({100, 2, 0, false});
        block.frames.push_back({90, 2, 0, true});   // repeat of the first
        block.frames.push_back({0, 0, 2, false});   // empty
        block.frames.push_back({7, 1, 2, false});
        file.inputs.push_back(block);
        file.order = {{BlockType::Snapshot, 0}, {BlockType::Input, 0}};
        return file;
    }
}  // namespace

/// region <Writer>

TEST(RzxWriter_Test, WrittenFileReadsBackToTheSameModel)
{
    for (bool compressed : {true, false})
    {
        File file = SampleFile();
        file.snapshots[0].compressed = compressed;
        file.inputs[0].compressed = compressed;
        std::string error;
        const std::vector<uint8_t> bytes = RzxWriter::Write(file, error);
        ASSERT_FALSE(bytes.empty()) << error;

        File back;
        ASSERT_TRUE(RzxReader::Parse(bytes.data(), bytes.size(), back, error)) << error;
        EXPECT_EQ(back.major, 0);
        EXPECT_EQ(back.minor, 12);
        ASSERT_TRUE(back.hasCreator);
        EXPECT_EQ(back.creator.name, "Unreal-NG test");
        EXPECT_EQ(back.creator.major, 1);
        EXPECT_EQ(back.creator.minor, 2);
        ASSERT_EQ(back.snapshots.size(), 1u);
        EXPECT_EQ(back.snapshots[0].extension, "z80");
        EXPECT_EQ(back.snapshots[0].data, file.snapshots[0].data);
        ASSERT_EQ(back.inputs.size(), 1u);
        const InputBlock& in = file.inputs[0];
        const InputBlock& out = back.inputs[0];
        EXPECT_EQ(out.tstates, 1234u);
        ASSERT_EQ(out.frames.size(), in.frames.size());
        for (size_t i = 0; i < in.frames.size(); i++)
        {
            EXPECT_EQ(out.frames[i].fetchCount, in.frames[i].fetchCount) << i;
            EXPECT_EQ(FrameIns(out, out.frames[i]), FrameIns(in, in.frames[i])) << i;
        }
        EXPECT_TRUE(out.frames[1].repeated);
        ASSERT_EQ(back.order.size(), 2u);
        EXPECT_EQ(back.order[0].type, BlockType::Snapshot);
        EXPECT_EQ(back.order[1].type, BlockType::Input);
    }
}

/// The header's worked example: a repeat is the IN counter 65535 with no values
TEST(RzxWriter_Test, RepeatFrameIsWrittenAsCounter65535)
{
    File file;
    InputBlock block;
    block.compressed = false;
    block.inValues = {0xBF};
    block.frames.push_back({100, 1, 0, false});
    block.frames.push_back({90, 1, 0, true});
    file.inputs.push_back(block);
    std::string error;
    const std::vector<uint8_t> bytes = RzxWriter::Write(file, error);
    ASSERT_FALSE(bytes.empty()) << error;
    const std::vector<uint8_t> frameData = {0x64, 0x00, 0x01, 0x00, 0xBF, 0x5A, 0x00, 0xFF, 0xFF};
    ASSERT_GE(bytes.size(), frameData.size());
    EXPECT_TRUE(std::equal(frameData.begin(), frameData.end(), bytes.end() - frameData.size()));
    EXPECT_EQ(std::string(bytes.begin(), bytes.begin() + 4), "RZX!");
}

TEST(RzxWriter_Test, RefusesWhatItCannotWrite)
{
    std::string error;
    EXPECT_TRUE(RzxWriter::Write(File{}, error).empty());
    EXPECT_FALSE(error.empty());

    File external = SampleFile();
    external.snapshots[0].external = true;
    error.clear();
    EXPECT_TRUE(RzxWriter::Write(external, error).empty());
    EXPECT_NE(error.find("external"), std::string::npos) << error;

    File overrun = SampleFile();
    overrun.inputs[0].frames.back().inCount = 9;
    error.clear();
    EXPECT_TRUE(RzxWriter::Write(overrun, error).empty());
    EXPECT_NE(error.find("frame 3"), std::string::npos) << error;
}

/// endregion </Writer>

/// region <Recorder>

TEST(RzxRecorder_Test, FramesStoreTheirInsAndRepeats)
{
    RzxRecorder recorder(100);
    recorder.OnIn(0xFE, 0xBF, 0);
    recorder.AddFetches(10);
    recorder.CloseFrame(true);
    recorder.OnIn(0xFE, 0xBF, 0);  // the same INs: a repeat
    recorder.AddFetches(12);
    recorder.CloseFrame(false);
    recorder.AddFetches(3);        // no INs: never a repeat
    recorder.CloseFrame(true);
    EXPECT_EQ(recorder.OnIn(0xFE, 0x1F, 0), 0x1F) << "the CPU gets the device's value";
    recorder.AddFetches(5);
    recorder.Stop();               // the frame in progress is kept

    const RecorderStatus status = recorder.Status();
    EXPECT_FALSE(status.recording);
    EXPECT_EQ(status.frames, 4u);
    EXPECT_EQ(status.interrupts, 2u);
    EXPECT_EQ(status.repeated, 1u);
    EXPECT_EQ(status.inValues, 2u);
    EXPECT_FALSE(recorder.EndPending()) << "a stop by the owner is not an end to report";

    const InputBlock block = recorder.TakeBlock();
    EXPECT_EQ(block.tstates, 100u);
    ASSERT_EQ(block.frames.size(), 4u);
    EXPECT_EQ(block.frames[0].fetchCount, 10);
    EXPECT_TRUE(block.frames[1].repeated);
    EXPECT_EQ(FrameIns(block, block.frames[1]), (std::vector<uint8_t>{0xBF}));
    EXPECT_EQ(block.frames[2].inCount, 0);
    EXPECT_FALSE(block.frames[2].repeated);
    EXPECT_EQ(FrameIns(block, block.frames[3]), (std::vector<uint8_t>{0x1F}));

    recorder.OnIn(0xFE, 0x00, 0);
    EXPECT_EQ(recorder.Status().inValues, 2u) << "nothing is stored after the stop";
}

/// A frame over the format's 65535 fetches (a CPU too fast for RZX) ends the
/// recording at the last boundary and tells the owner once
TEST(RzxRecorder_Test, FrameOverTheFetchLimitEndsTheRecording)
{
    RzxRecorder recorder(0);
    int ended = 0;
    recorder.onEnded = [&](RzxRecorder&) { ended++; };
    recorder.AddFetches(500);
    recorder.CloseFrame(true);
    recorder.OnIn(0xFE, 0xBF, 0);
    recorder.AddFetches(70000);
    recorder.CloseFrame(true);
    EXPECT_FALSE(recorder.IsRecording());
    ASSERT_TRUE(recorder.EndPending());
    recorder.NotifyEnded();
    recorder.NotifyEnded();
    EXPECT_EQ(ended, 1);
    const RecorderStatus status = recorder.Status();
    EXPECT_NE(status.stopReason.find("65535"), std::string::npos) << status.stopReason;
    EXPECT_EQ(status.frames, 1u);
    EXPECT_EQ(status.inValues, 0u) << "the dropped frame's INs go with it";
}

/// endregion </Recorder>

/// region <Record and play>

namespace
{
    struct MachineState
    {
        uint16_t pc = 0, sp = 0, af = 0, bc = 0, de = 0, hl = 0, ix = 0, iy = 0;
        uint16_t af2 = 0, bc2 = 0, de2 = 0, hl2 = 0;
        uint8_t i = 0, r = 0, iff1 = 0, im = 0, p7FFD = 0;
        bool halted = false;
        std::vector<std::vector<uint8_t>> pages;
    };

    class RzxRecord_Test : public ::testing::Test
    {
    protected:
        std::shared_ptr<Emulator> _emulator;
        EmulatorContext* _context = nullptr;
        Z80* _cpu = nullptr;

        void Create(const char* model)
        {
            _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModel("rzx-record-test", model,
                                                                                LoggerLevel::LogError);
            ASSERT_NE(_emulator, nullptr) << model;
            _context = _emulator->GetContext();
            _cpu = _context->pCore->GetZ80();
        }

        void TearDown() override
        {
            if (_emulator)
                EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetId());
        }

        void Load48K(const std::vector<uint8_t>& code, const Z80TestRegisters& regs = {})
        {
            ASSERT_TRUE(_emulator->LoadSnapshotData(Z80Snapshot48K(code, 0x8000, regs), "z80", "test.z80"));
        }

        /// The main loop's way: steps and frame boundaries, to `frames` more video frames and `extraT` T-states
        /// into the next (the stop then falls inside a frame)
        void RunFrames(uint64_t frames, uint32_t extraT = 0)
        {
            const uint64_t target = _context->emulatorState.frame_counter + frames;
            EmulatorContext* context = _context;
            Z80* cpu = _cpu;
            _emulator->RunUntilCondition(
                [context, cpu, target, extraT](const Z80State&) {
                    return context->emulatorState.frame_counter > target ||
                           (context->emulatorState.frame_counter == target && cpu->t >= extraT);
                },
                0, false);
        }

        MachineState Capture() const
        {
            MachineState s;
            const Z80& z = *_cpu;
            s.pc = z.pc;
            s.sp = z.sp;
            s.af = z.af;
            s.bc = z.bc;
            s.de = z.de;
            s.hl = z.hl;
            s.ix = z.ix;
            s.iy = z.iy;
            s.af2 = z.alt.af;
            s.bc2 = z.alt.bc;
            s.de2 = z.alt.de;
            s.hl2 = z.alt.hl;
            s.i = z.i;
            s.r = static_cast<uint8_t>(z.IR() & 0xFF);
            s.iff1 = z.iff1;
            s.im = z.im;
            s.halted = z.halted;
            s.p7FFD = _context->emulatorState.p7FFD;
            const bool is48K = _context->config.mem_model == MM_SPECTRUM48;
            for (uint16_t page = 0; page < 8; page++)
            {
                if (is48K && page != 0 && page != 2 && page != 5)
                    continue;
                const uint8_t* ram = _context->pMemory->RAMPageAddress(page);
                s.pages.emplace_back(ram, ram + 0x4000);
            }
            return s;
        }

        static void ExpectSame(const MachineState& actual, const MachineState& expected)
        {
            EXPECT_EQ(actual.pc, expected.pc);
            EXPECT_EQ(actual.sp, expected.sp);
            EXPECT_EQ(actual.af, expected.af);
            EXPECT_EQ(actual.bc, expected.bc);
            EXPECT_EQ(actual.de, expected.de);
            EXPECT_EQ(actual.hl, expected.hl);
            EXPECT_EQ(actual.ix, expected.ix);
            EXPECT_EQ(actual.iy, expected.iy);
            EXPECT_EQ(actual.af2, expected.af2);
            EXPECT_EQ(actual.bc2, expected.bc2);
            EXPECT_EQ(actual.de2, expected.de2);
            EXPECT_EQ(actual.hl2, expected.hl2);
            EXPECT_EQ(actual.i, expected.i);
            EXPECT_EQ(actual.r & 0x7F, expected.r & 0x7F) << "R: the fetch counts";
            EXPECT_EQ(actual.iff1, expected.iff1);
            EXPECT_EQ(actual.im, expected.im);
            EXPECT_EQ(actual.halted, expected.halted);
            EXPECT_EQ(actual.p7FFD, expected.p7FFD);
            ASSERT_EQ(actual.pages.size(), expected.pages.size());
            for (size_t p = 0; p < actual.pages.size(); p++)
            {
                size_t differences = 0, first = 0;
                for (size_t i = 0; i < 0x4000; i++)
                    if (actual.pages[p][i] != expected.pages[p][i] && differences++ == 0)
                        first = i;
                EXPECT_EQ(differences, 0u) << "RAM page index " << p << ", first at #" << std::hex << first;
            }
        }

        /// Play `path` strictly to the boundary where its last frame ends (the state the recording stopped in);
        /// the playback must not desync on the way
        void PlayToLastBoundary(const std::string& path)
        {
            PlayerOptions options;
            options.desyncMode = DesyncMode::Strict;
            const PlayResult played = _emulator->PlayRzx(path, options);
            ASSERT_TRUE(played.Ok()) << played.message;
            RzxPlayer* player = _context->rzxPlayer;
            ASSERT_NE(player, nullptr);
            const uint64_t total = player->Status().totalFrames;
            ASSERT_GT(total, 0u);
            EmulatorContext* context = _context;
            _emulator->RunUntilCondition(
                [context, player, total](const Z80State&) {
                    return context->rzxPlayer == nullptr || (player->FramesDone() + 1 == total && player->FrameDue());
                },
                0, false);
            const SessionStatus status = _emulator->GetRzxStatus();
            ASSERT_NE(_context->rzxPlayer, nullptr) << "the playback ended early: " << status.player.stopReason;
            EXPECT_EQ(status.player.desyncs, 0u) << status.player.stopReason;
        }

        /// Record `frames` frames with `keys` pressed in turn (one per segment), stop inside a frame, then play the
        /// file back and compare. Returns the recorder's status
        RecorderStatus RecordAndReplay(const std::string& name, const std::vector<const char*>& keys,
                                       uint64_t framesPerKey)
        {
            const std::string path = TestPathHelper::GetUniqueTestScratchPath(name + ".rzx");
            // Start inside a frame, the input block's T-state field then counts
            RunFrames(0, 12345);
            const RecordResult started = _emulator->StartRzxRecording(path);
            EXPECT_TRUE(started.ok) << started.message;
            EXPECT_TRUE(_emulator->IsRzxRecording());
            DebugKeyboardManager& keyboard = *_context->pDebugManager->GetKeyboardManager();
            for (const char* key : keys)
            {
                if (key)
                    keyboard.PressKey(key);
                RunFrames(framesPerKey);
                keyboard.ReleaseAllKeys();
            }
            RunFrames(1, 31337);
            const RecorderStatus recorded = _emulator->GetRzxStatus().recorder;
            const MachineState stopped = Capture();
            const RecordResult written = _emulator->StopRzxRecording();
            EXPECT_TRUE(written.ok) << written.message;
            EXPECT_FALSE(_emulator->IsRzxRecording());
            EXPECT_EQ(_context->stepWork.load() & EmulatorContext::kStepWorkRzxRecord, 0u);
            EXPECT_EQ(_context->rzxIn, nullptr);
            EXPECT_GT(written.bytes, 0u);

            PlayToLastBoundary(path);
            ExpectSame(Capture(), stopped);
            _emulator->StopRzx();
            return recorded;
        }
    };

    /// Keyboard and floating-bus INs under DI stretches longer than a frame (frames closed inside the pulse with
    /// IFF1 clear), then EI : HALT (frames closed by the interrupt)
    const std::vector<uint8_t> kDiHaltProgram = {
        0x21, 0x00, 0x90,  // 8000 LD HL,#9000
        0xF3,              // 8003 loop: DI
        0x0E, 0x05,        // 8004 LD C,5
        0x06, 0x00,        // 8006 outer: LD B,0
        0xDB, 0xFE,        // 8008 inner: IN A,(#FE)
        0xAE,              // 800A XOR (HL)
        0x77,              // 800B LD (HL),A
        0x23,              // 800C INC HL
        0xDB, 0xFF,        // 800D IN A,(#FF)     floating bus: the beam's byte
        0x86,              // 800F ADD A,(HL)
        0x77,              // 8010 LD (HL),A
        0x10, 0xF5,        // 8011 DJNZ inner
        0x0D,              // 8013 DEC C
        0x20, 0xF0,        // 8014 JR NZ,outer
        0x7C,              // 8016 LD A,H
        0xFE, 0xF0,        // 8017 CP #F0
        0x38, 0x02,        // 8019 JR C,+2
        0x26, 0x90,        // 801B LD H,#90
        0xFB,              // 801D EI
        0x76,              // 801E HALT
        0x18, 0xE2,        // 801F JR loop
    };

    /// EI : NOP : DI in a tight loop: the interrupt is taken only at the boundary after the NOP; every other pulse
    /// meets IFF1 clear or the EI shadow
    const std::vector<uint8_t> kEiDiProgram = {
        0x21, 0x00, 0x90,  // 8000 LD HL,#9000
        0xFB,              // 8003 loop: EI
        0x00,              // 8004 NOP
        0xF3,              // 8005 DI
        0xDB, 0xFE,        // 8006 IN A,(#FE)
        0x77,              // 8008 LD (HL),A
        0x2C,              // 8009 INC L
        0x18, 0xF7,        // 800A JR loop
    };

    /// A keyboard IN, then DI : HALT: halted for good, every frame closed in the pulse (one fetch per 4 T-states); the
/// recording starts after the IN, so it holds none
    const std::vector<uint8_t> kDiHaltForeverProgram = {
        0xDB, 0xFE,        // 8000 IN A,(#FE)
        0x32, 0x00, 0x90,  // 8002 LD (#9000),A
        0xF3,              // 8005 DI
        0x76,              // 8006 HALT
    };
}  // namespace

TEST_F(RzxRecord_Test, DiStretchesAndHaltReplayToTheSameState)
{
    Create("48K");
    Z80TestRegisters regs;
    regs.iff = true;
    Load48K(kDiHaltProgram, regs);
    const RecorderStatus status = RecordAndReplay("di-halt", {nullptr, "SPACE", "Q", nullptr}, 6);
    EXPECT_GT(status.interrupts, 0u) << "EI : HALT frames";
    EXPECT_LT(status.interrupts, status.frames) << "DI frames closed in the pulse";
    EXPECT_GT(status.inValues, 1000u);
}

TEST_F(RzxRecord_Test, EiJustBeforeDiReplaysToTheSameState)
{
    Create("48K");
    Load48K(kEiDiProgram);
    const RecorderStatus status = RecordAndReplay("ei-di", {"A", nullptr, "ENTER"}, 8);
    EXPECT_GT(status.frames, 20u);
    EXPECT_GT(status.interrupts, 0u);
}

TEST_F(RzxRecord_Test, HaltWithInterruptsOffReplaysToTheSameState)
{
    Create("48K");
    Load48K(kDiHaltForeverProgram);
    const RecorderStatus status = RecordAndReplay("di-halt-forever", {"SPACE"}, 10);
    EXPECT_EQ(status.interrupts, 0u);
    EXPECT_GE(status.frames, 10u);
    EXPECT_EQ(status.inValues, 0u);
}

/// The 128K ROM boots to its menu and takes keys: paging (#7FFD), IM 1 with EI : HALT, the keyboard scan
TEST_F(RzxRecord_Test, Rom128KWithKeysReplaysToTheSameState)
{
    Create("128K");
    RunFrames(60);
    const RecorderStatus status = RecordAndReplay("rom-128k", {nullptr, "DOWN", nullptr, "ENTER", nullptr}, 10);
    EXPECT_GT(status.interrupts, 40u);
    EXPECT_GT(status.inValues, 0u);
}

TEST_F(RzxRecord_Test, PentagonRomWithKeysReplaysToTheSameState)
{
    Create("PENTAGON");
    RunFrames(60);
    RecordAndReplay("rom-pentagon", {nullptr, "ENTER", nullptr, "1", nullptr}, 10);
}

/// endregion </Record and play>

/// region <Session rules>

/// A reset ends the recording with the file written up to the boundary before it
TEST_F(RzxRecord_Test, ResetEndsTheRecordingAndWritesTheFile)
{
    Create("48K");
    Load48K(kEiDiProgram);
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("reset-ends.rzx");
    ASSERT_TRUE(_emulator->StartRzxRecording(path).ok);
    RunFrames(5, 1000);
    _emulator->Reset();
    EXPECT_FALSE(_emulator->IsRzxRecording());
    const SessionStatus status = _emulator->GetRzxStatus();
    EXPECT_FALSE(status.recording);
    EXPECT_GE(status.recorder.frames, 5u);
    ASSERT_GT(FileHelper::GetFileSize(path), 0u);

    File file;
    std::string error;
    ASSERT_TRUE(RzxReader::ParseFile(path, file, error)) << error;
    ASSERT_EQ(file.snapshots.size(), 1u);
    EXPECT_EQ(file.snapshots[0].extension, "szx");
    ASSERT_EQ(file.inputs.size(), 1u);
    EXPECT_EQ(file.inputs[0].frames.size(), status.recorder.frames);
}

TEST_F(RzxRecord_Test, SnapshotLoadEndsTheRecording)
{
    Create("48K");
    Load48K(kEiDiProgram);
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("load-ends.rzx");
    ASSERT_TRUE(_emulator->StartRzxRecording(path).ok);
    RunFrames(2, 500);
    Load48K(kDiHaltForeverProgram);
    EXPECT_FALSE(_emulator->IsRzxRecording());
    EXPECT_GT(FileHelper::GetFileSize(path), 0u);
}

/// Playback and recording exclude each other; one recording at a time; the folder must exist
TEST_F(RzxRecord_Test, RefusalsAndShortcutLocks)
{
    Create("48K");
    Load48K(kEiDiProgram);
    FeatureManager& features = *_context->pFeatureManager;
    features.setFeature(Features::kFastTape, true);
    ASSERT_TRUE(features.isEnabled(Features::kFastTape));

    EXPECT_FALSE(_emulator->StartRzxRecording("").ok);
    EXPECT_FALSE(_emulator->StartRzxRecording(TestPathHelper::GetUniqueTestScratchPath("no-such-dir/x/y.rzx") +
                                              "/missing/z.rzx")
                     .ok);
    EXPECT_FALSE(_emulator->StopRzxRecording().ok) << "nothing records";

    const std::string path = TestPathHelper::GetUniqueTestScratchPath("rules.rzx");
    ASSERT_TRUE(_emulator->StartRzxRecording(path).ok);
    EXPECT_FALSE(features.isEnabled(Features::kFastTape)) << "the shortcut reads as off while recording";
    EXPECT_FALSE(features.refusalReason(Features::kTurboTape, true).empty());
    EXPECT_FALSE(_emulator->StartRzxRecording(path).ok) << "one recording at a time";
    EXPECT_FALSE(_emulator->PlayRzx(path).Ok()) << "no playback while recording";
    EXPECT_TRUE(_emulator->IsRzxRecording());

    RunFrames(3, 100);
    ASSERT_TRUE(_emulator->StopRzxRecording().ok);
    EXPECT_TRUE(features.isEnabled(Features::kFastTape));

    // While a recording plays, no recording starts
    ASSERT_TRUE(_emulator->PlayRzx(path).Ok());
    EXPECT_FALSE(_emulator->StartRzxRecording(TestPathHelper::GetUniqueTestScratchPath("second.rzx")).ok);
    _emulator->StopRzx();
}

/// The emulator's end writes what was recorded
TEST_F(RzxRecord_Test, EmulatorRemovalWritesTheFile)
{
    Create("48K");
    Load48K(kEiDiProgram);
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("removal.rzx");
    ASSERT_TRUE(_emulator->StartRzxRecording(path).ok);
    RunFrames(2, 700);
    EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetId());
    _emulator.reset();
    _context = nullptr;
    EXPECT_GT(FileHelper::GetFileSize(path), 0u);
}

/// endregion </Session rules>
