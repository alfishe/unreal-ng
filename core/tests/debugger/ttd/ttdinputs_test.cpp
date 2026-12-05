/// @file ttdinputs_test.cpp
/// @brief The recorded input of a frame range (TTD Studio G1, docs/inprogress/2026-12-02-ttd-studio/README.md §8):
/// events and paired holds from synthetic journals, then a recorded Pentagon session whose holds match explain-frame's
/// held keys frame by frame (the S4 acceptance), and the verb.

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "base/featuremanager.h"
#include "debugger/debugmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdcontrol.h"
#include "debugger/ttd/ttdexplainframe.h"
#include "debugger/ttd/ttdinputs.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/memory/memory.h"

namespace
{
using ttd::TTDInputEvent;
using ttd::TTDInputKind;

TTDInputEvent Key(uint64_t frame, uint32_t t, ZXKeysEnum key, bool pressed)
{
    TTDInputEvent e;
    e.time = {frame, t};
    e.kind = TTDInputKind::Key;
    e.key = key;
    e.pressed = pressed;
    return e;
}

TTDInputEvent State(uint64_t frame, uint32_t t, TTDInputKind kind, uint8_t key, int16_t dx, uint8_t mask = 0)
{
    TTDInputEvent e;
    e.time = {frame, t};
    e.kind = kind;
    e.key = key;
    e.dx = dx;
    e.buttonMask = mask;
    return e;
}

ttd::TTDInputsQuery Range(uint64_t from, uint64_t to)
{
    ttd::TTDInputsQuery q;
    q.fromFrame = from;
    q.toFrame = to;
    return q;
}

std::string Q()
{
    return DebugKeyboardManager::GetKeyDisplayName(ZXKEY_Q);
}
}  // namespace

TEST(TTDInputs_Test, HoldsArePairedOverTheWholeLineage)
{
    // The header's worked example: Q 120:300..131:41000, the Kempston fire from 125:10 to the end
    const std::vector<TTDInputEvent> journal = {Key(120, 300, ZXKEY_Q, true),
                                                State(125, 10, TTDInputKind::Joystick, 0, 0, 0x10),
                                                Key(131, 41000, ZXKEY_Q, false)};
    const ttd::TTDInputsResult all = ttd::TTDCollectInputs(journal, Range(100, 200));
    ASSERT_EQ(all.eventCount, 3u);
    EXPECT_EQ(all.events[0].pressed, std::vector<std::string>{Q()});
    EXPECT_EQ(all.events[1].device, "kempston");
    EXPECT_EQ(all.events[1].pressed, std::vector<std::string>{"fire"});
    EXPECT_EQ(all.events[2].released, std::vector<std::string>{Q()});
    ASSERT_EQ(all.spans.size(), 2u);
    EXPECT_EQ(all.spans[0].control, Q());
    EXPECT_EQ(all.spans[0].from.frame, 120u);
    EXPECT_EQ(all.spans[0].to.frame, 131u);
    EXPECT_EQ(all.spans[0].to.tInFrame, 41000u);
    EXPECT_FALSE(all.spans[0].held);
    EXPECT_EQ(all.spans[1].control, "fire");
    EXPECT_TRUE(all.spans[1].held);
    EXPECT_EQ(all.devices, (std::vector<std::string>{"keyboard", "kempston"}));

    // Inside both holds: no event, both spans with their real presses
    const ttd::TTDInputsResult inside = ttd::TTDCollectInputs(journal, Range(126, 130));
    EXPECT_EQ(inside.eventCount, 0u);
    ASSERT_EQ(inside.spans.size(), 2u);
    EXPECT_EQ(inside.spans[0].from.frame, 120u);
    // After Q's release only the fire; before any press nothing
    EXPECT_EQ(ttd::TTDCollectInputs(journal, Range(132, 140)).spans.size(), 1u);
    EXPECT_TRUE(ttd::TTDCollectInputs(journal, Range(0, 119)).spans.empty());
}

TEST(TTDInputs_Test, WholeStatesGiveTheBitsThatChanged)
{
    const std::vector<TTDInputEvent> journal = {
        State(10, 0, TTDInputKind::Joystick, 0, 0, 0x09),          // right + up
        State(11, 0, TTDInputKind::Joystick, 0, 0, 0x18),          // up + fire: right released, fire pressed
        State(12, 0, TTDInputKind::MouseButtons, 0, 0, 0xFE),      // active low: left down
        State(13, 0, TTDInputKind::NextPad, 1, 0x0880),            // the right pad: START + MODE
        State(14, 0, TTDInputKind::HostKeys, 2, 0x01),             // half-row A10 bit 0: Q
        State(15, 0, TTDInputKind::ConnectorState, 3, 0x0004)};    // connector 3: down
    const ttd::TTDInputsResult r = ttd::TTDCollectInputs(journal, Range(0, 100));
    ASSERT_EQ(r.events.size(), 6u);
    EXPECT_EQ(r.events[0].pressed, (std::vector<std::string>{"right", "up"}));
    EXPECT_EQ(r.events[1].pressed, std::vector<std::string>{"fire"});
    EXPECT_EQ(r.events[1].released, std::vector<std::string>{"right"});
    EXPECT_EQ(r.events[2].device, "mouse");
    EXPECT_EQ(r.events[2].pressed, std::vector<std::string>{"left"});
    EXPECT_EQ(r.events[3].device, "next-pad-right");
    EXPECT_EQ(r.events[3].pressed, (std::vector<std::string>{"start", "mode"}));
    EXPECT_EQ(r.events[4].device, "host-keys");
    EXPECT_EQ(r.events[4].pressed, std::vector<std::string>{Q()});
    EXPECT_EQ(r.events[5].device, "connector-3");
    EXPECT_EQ(r.events[5].pressed, std::vector<std::string>{"down"});
    // right 10..11, up and fire held, left held, start and mode held, Q held, down held
    ASSERT_EQ(r.spans.size(), 8u);
    EXPECT_EQ(r.spans[0].control, "right");
    EXPECT_FALSE(r.spans[0].held);
    EXPECT_EQ(r.spans[0].to.frame, 11u);
}

TEST(TTDInputs_Test, KindsLimitResetAndUnpairedReleases)
{
    TTDInputEvent reset;
    reset.time = {6, 0};
    reset.kind = TTDInputKind::KeyboardReset;
    const std::vector<TTDInputEvent> journal = {
        Key(1, 0, ZXKEY_A, false),                                  // a release without a press: no span
        Key(2, 0, ZXKEY_Q, true), Key(3, 0, ZXKEY_W, true), Key(4, 0, ZXKEY_Q, true),   // a second press: nothing
        State(5, 0, TTDInputKind::Joystick, 0, 0, 0x10), reset};
    const ttd::TTDInputsResult r = ttd::TTDCollectInputs(journal, Range(0, 10));
    ASSERT_EQ(r.spans.size(), 3u);
    EXPECT_EQ(r.spans[0].to.frame, 6u) << "the reset releases every key";
    EXPECT_EQ(r.spans[1].to.frame, 6u);
    EXPECT_TRUE(r.spans[2].held) << "not the joystick";
    EXPECT_EQ(r.events[5].released.size(), 2u);

    ttd::TTDInputsQuery keys = Range(0, 10);
    ttd::TTDInputKind joystick{};
    ASSERT_TRUE(ttd::TTDInputKindByName("joystick", joystick));
    keys.kinds = uint64_t{1} << static_cast<unsigned>(joystick);
    const ttd::TTDInputsResult only = ttd::TTDCollectInputs(journal, keys);
    EXPECT_EQ(only.eventCount, 1u);
    ASSERT_EQ(only.spans.size(), 1u);
    EXPECT_EQ(only.spans[0].control, "fire");

    ttd::TTDInputsQuery few = Range(0, 10);
    few.limit = 2;
    const ttd::TTDInputsResult cut = ttd::TTDCollectInputs(journal, few);
    EXPECT_EQ(cut.eventCount, 6u);
    EXPECT_EQ(cut.events.size(), 2u);
    EXPECT_EQ(cut.spans.size(), 2u);
    EXPECT_TRUE(cut.moreSpans);

    for (unsigned k = 0; k <= static_cast<unsigned>(ttd::kLastTTDInputKind); ++k)
    {
        ttd::TTDInputKind back{};
        const std::string name = ttd::TTDInputKindName(static_cast<TTDInputKind>(k));
        ASSERT_FALSE(name.empty()) << k;
        ASSERT_TRUE(ttd::TTDInputKindByName(name, back)) << name;
        EXPECT_EQ(static_cast<unsigned>(back), k);
    }
}

/// A recorded session: keys pressed and released over frames, then the holds against explain-frame
class TTDInputsSession_Test : public ::testing::Test
{
protected:
    std::shared_ptr<Emulator> _emulator;
    EmulatorContext* _context = nullptr;
    ttd::TimeTravelController* _ttd = nullptr;
    std::vector<uint64_t> _frames;

    void TearDown() override
    {
        if (_emulator)
            EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetUUID());
    }

    void Start()
    {
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModel("ttd-inputs", "PENTAGON",
                                                                            LoggerLevel::LogNone);
        ASSERT_TRUE(_emulator);
        _context = _emulator->GetContext();
        _context->pFeatureManager->setFeature(Features::kDebugMode, true);
        _context->pFeatureManager->setFeature(Features::kTimeTravel, true);
        _context->pMemory->UpdateFeatureCache();
        _emulator->EnableTurboMode();
        _ttd = _context->pTimeTravelController;
        ASSERT_NE(_ttd, nullptr);
        // di; ld a,#FE; ld i,a; im 2; ei; loop: halt; jr loop - the IM 2 table at #FE00 all #FD, the ISR ei; reti
        const std::vector<uint8_t> code = {0xF3, 0x3E, 0xFE, 0xED, 0x47, 0xED, 0x5E, 0xFB, 0x76, 0x18, 0xFD};
        Memory* memory = _context->pMemory;
        for (size_t i = 0; i < code.size(); ++i)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), code[i]);
        for (uint16_t i = 0; i <= 0x100; ++i)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0xFE00 + i), 0xFD);
        const uint8_t isr[] = {0xFB, 0xED, 0x4D};
        for (size_t i = 0; i < sizeof(isr); ++i)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0xFDFD + i), isr[i]);
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = 0x8000;
        z80->sp = 0xBF00;
        z80->iff1 = z80->iff2 = 0;
        z80->halted = 0;
        ASSERT_TRUE(_ttd->StartRecording());
    }

    /// Records @p frames frames; the keys of each step pressed / released before it runs
    void Run(unsigned frames)
    {
        DebugKeyboardManager* keys = _context->pDebugManager->GetKeyboardManager();
        for (unsigned n = 0; n < frames; ++n)
        {
            if (n == 1)
                keys->PressKey(ZXKEY_SPACE);
            if (n == 3)
                keys->PressKey(ZXKEY_Q);
            if (n == 5)
                keys->ReleaseKey(ZXKEY_SPACE);
            if (n == 7)
                keys->ReleaseKey(ZXKEY_Q);
            if (n == 8)
                keys->PressKey(ZXKEY_O);
            _frames.push_back(_ttd->CurrentPosition().frame);
            _emulator->RunNFrames(1, /*skipBreakpoints=*/true);
        }
    }
};

TEST_F(TTDInputsSession_Test, HoldsMatchExplainFrameAndTheVerbReadsWhileRecording)
{
    Start();
    Run(10);

    // While the recording runs: the verb answers and the recording goes on
    const ttd::TTDReply live = ttd::TTDControl(_context).Execute({"inputs", {{"text", "true"}}});
    ASSERT_TRUE(live.Ok()) << live.message;
    EXPECT_TRUE(_ttd->IsRecording());
    EXPECT_FALSE(_ttd->IsRecordingPaused());
    const StateNode* spans = live.body.find("spans");
    ASSERT_NE(spans, nullptr);
    ASSERT_EQ(spans->size(), 3u);   // SPACE, Q, O (held)
    const StateNode* text = live.body.find("text");
    ASSERT_NE(text, nullptr);
    EXPECT_NE(text->s.find("(held)"), std::string::npos) << text->s;
    EXPECT_EQ(live.body.find("count")->i, 5);

    _ttd->StopRecording();
    _ttd->SeekTo(_ttd->SessionEndPosition());
    const ttd::TTDInputsResult all = _ttd->QueryInputs({});
    ASSERT_TRUE(all.error.empty()) << all.error;
    // Each recorded frame: the keys held at its start as explain-frame names them
    for (size_t step = 0; step < _frames.size(); ++step)
    {
        const uint64_t frame = _frames[step];
        std::vector<std::string> held;
        for (const ttd::TTDInputsSpan& s : all.spans)
            if (s.from.frame < frame && (s.held || s.to.frame >= frame))
                held.push_back(s.control);
        ttd::TTDExplainFrameQuery q;
        q.hasFrame = true;
        q.frame = frame;
        q.sections = ttd::kExplainInput;
        const ttd::TTDExplainFrameResult x = _ttd->QueryExplainFrame(q);
        if (!x.error.empty())
            continue;   // the session's last boundary: nothing ran there
        std::vector<std::string> expected = x.keysHeld;
        std::sort(expected.begin(), expected.end());
        std::sort(held.begin(), held.end());
        EXPECT_EQ(held, expected) << "step " << step << " frame " << frame;
    }

    // The verb: a range, a kind, the trunk by name; bad options refused
    const ttd::TTDReply mid = ttd::TTDControl(_context).Execute(
        {"inputs", {{"from_frame", std::to_string(_frames[4])}, {"to_frame", std::to_string(_frames[4])},
                    {"branch", "trunk"}, {"kinds", "key"}}});
    ASSERT_TRUE(mid.Ok()) << mid.message;
    EXPECT_EQ(mid.body.find("count")->i, 0);
    EXPECT_EQ(mid.body.find("spans")->size(), 2u);   // SPACE and Q held there
    EXPECT_FALSE(ttd::TTDControl(_context).Execute({"inputs", {{"kinds", "keys"}}}).Ok());
    EXPECT_FALSE(ttd::TTDControl(_context).Execute({"inputs", {{"limit", "0"}}}).Ok());
    EXPECT_FALSE(ttd::TTDControl(_context).Execute({"inputs", {{"from_frame", "9"}, {"to_frame", "3"}}}).Ok());
    EXPECT_EQ(ttd::TTDControl(_context).Execute({"inputs", {{"branch", "7"}}}).HttpStatus(), 404);
}
