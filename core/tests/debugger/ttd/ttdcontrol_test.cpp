/// @file ttdcontrol_test.cpp
/// @brief Phase 5, Step 1 (layer 3): TTDControl is the one implementation of the
/// time-travel verbs behind WebAPI, CLI, Lua and Python. These tests pin what
/// every surface now gets from it: verb and option checks, value parsing, the
/// refusals and their texts, the reply envelope and the HTTP status mapping.

#include <gtest/gtest.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "_helpers/heapcounter.h"
#include "_helpers/testpathhelper.h"
#include "common/filehelper.h"
#include "_helpers/testwaithelper.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdcontrol.h"
#include "debugger/ttd/ttdexternalevents.h"
#include "debugger/ttd/ttdrecordingfolders.h"
#include "base/featuremanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/memory/memory.h"
#include "emulator/video/screen.h"
#include "debugger/ttd/ttdcheckpoint.h"

using ttd::TTDControl;
using ttd::TTDControlError;
using ttd::TTDReply;

/// The verbs on the engine's TimeTravelController, the machine's own (hooks, write sink,
/// EmulatorContext::pTimeTravelController)
class TTDControl_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    ttd::ITimeTravelHooks* _ttd = nullptr;
    ttd::TimeTravelController* _controller = nullptr;

    void SetUp() override
    {
        _emulator = new Emulator(LoggerLevel::LogError);
        ASSERT_TRUE(_emulator->Init());
        _context = _emulator->GetContext();
        _controller = _context->pTimeTravelController;
        ASSERT_NE(_controller, nullptr);
        _ttd = _context->pTimeTravelHooks;
        ASSERT_EQ(_ttd, _controller);
    }

    void TearDown() override
    {
        if (_controller)
            _controller->StopRecording();
        if (_emulator)
        {
            _emulator->Stop();
            _emulator->Release();
            delete _emulator;
        }
    }

    ttd::TTDSessionInfo Info() const
    {
        return _controller->GetSessionInfo();
    }

    TTDReply Run(const std::string& verb, std::map<std::string, std::string> options = {})
    {
        return TTDControl(_context).Execute({verb, std::move(options)});
    }

    void Record(int frames)
    {
        ASSERT_TRUE(Run("start").Ok());
        _emulator->RunNFrames(frames, /*skipBreakpoints=*/true);
    }

    static std::string Str(const TTDReply& r, const char* key)
    {
        const StateNode* n = r.body.find(key);
        return n ? n->s : std::string("<missing>");
    }
    static bool Bool(const TTDReply& r, const char* key)
    {
        const StateNode* n = r.body.find(key);
        return n && n->b;
    }
    static int64_t Int(const TTDReply& r, const char* key)
    {
        const StateNode* n = r.body.find(key);
        return n ? n->i : -1;
    }
};

TEST_F(TTDControl_Test, UnknownVerbsAndOptionsFailTheSameWayEverywhere)
{
    TTDReply r = Run("rewind");
    EXPECT_EQ(r.error, TTDControlError::BadRequest);
    EXPECT_NE(r.message.find("verbs: status"), std::string::npos) << r.message;

    r = Run("history-limit", {{"framez", "10"}});
    EXPECT_EQ(r.error, TTDControlError::BadRequest);
    EXPECT_NE(r.message.find("options: frames, bytes"), std::string::npos) << r.message;

    r = Run("stop", {{"now", ""}});
    EXPECT_EQ(r.error, TTDControlError::BadRequest);
    EXPECT_NE(r.message.find("takes none"), std::string::npos) << r.message;

    // Verbs are not case sensitive, as media verbs
    EXPECT_TRUE(Run("STATUS").Ok());
}

TEST_F(TTDControl_Test, WithoutTimeTravelStatusAnswersIdleAndEveryOtherVerbIsNotAvailable)
{
    TTDControl control(nullptr);
    TTDReply status = control.Execute({"status", {}});
    ASSERT_TRUE(status.Ok());
    EXPECT_EQ(Str(status, "state"), "idle");
    EXPECT_FALSE(Bool(status, "ttd_available"));

    TTDReply start = control.Execute({"start", {}});
    EXPECT_EQ(start.error, TTDControlError::NotAvailable);
    EXPECT_EQ(start.HttpStatus(), 501);
    EXPECT_EQ(start.message, "TTD engine not available in this build");
}

/// A start the recorder refuses says why (409 with the reason), not a quiet "started": false - a Sprinter with two
/// UART cards was refused that way, unexplained, until 2026-10-08. Here: a configuration with no RAM page to record
TEST_F(TTDControl_Test, ARefusedStartSaysWhy)
{
    const uint32_t ramsize = _context->config.ramsize;
    _context->config.ramsize = 8;   // under one 16 KB page
    TTDReply r = Run("start");
    _context->config.ramsize = ramsize;
    EXPECT_FALSE(r.Ok());
    EXPECT_EQ(r.HttpStatus(), 409);
    EXPECT_NE(r.message.find("the recording did not start: the machine reports no RAM pages to record"), std::string::npos)
        << r.message;
    EXPECT_FALSE(Bool(r, "started"));

    r = Run("start");   // the next start that succeeds clears the reason
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "started"));
}

TEST_F(TTDControl_Test, StartStopAndStatusReportTheSession)
{
    TTDReply r = Run("start", {{"journal", "true"}, {"history_limit_frames", "500"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "started"));
    EXPECT_FALSE(Bool(r, "already_active"));
    EXPECT_EQ(Str(r, "state"), "recording");
    EXPECT_TRUE(Bool(r, "write_journal_enabled"));
    EXPECT_EQ(Int(r, "history_limit_frames"), 500);
    // The verbs drove this instance's session
    EXPECT_TRUE(_ttd->IsRecording());

    r = Run("start");
    ASSERT_TRUE(r.Ok());
    EXPECT_FALSE(Bool(r, "started"));
    EXPECT_TRUE(Bool(r, "already_active"));

    _emulator->RunNFrames(3, /*skipBreakpoints=*/true);
    r = Run("status");
    ASSERT_TRUE(r.Ok());
    EXPECT_TRUE(Bool(r, "ttd_available"));
    EXPECT_GT(Int(r, "checkpoint_count"), 0);
    ASSERT_NE(r.body.find("machine"), nullptr);
    EXPECT_TRUE(r.body.find("machine")->isObject());
    ASSERT_NE(r.body.find("write_journal_build"), nullptr);

    r = Run("stop");
    ASSERT_TRUE(r.Ok());
    EXPECT_TRUE(Bool(r, "stopped"));
    EXPECT_EQ(Str(r, "state"), "idle");
    EXPECT_FALSE(Bool(Run("stop"), "stopped"));
    // D12: the earliest position kept, where "jump to start" goes
    const TTDReply status = Run("status");
    const StateNode* earliest = status.body.find("earliest");
    ASSERT_NE(earliest, nullptr);
    if (Int(status, "checkpoint_count") > 0)
    {
        EXPECT_EQ(earliest->find("frame")->i, Int(status, "session_start_frame"));
    }
}

TEST_F(TTDControl_Test, StartWithoutTheJournalOptionKeepsTheChoice)
{
    ASSERT_TRUE(Run("journal", {{"enabled", "true"}}).Ok());
    TTDReply r = Run("start");
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "write_journal_enabled"));
    ASSERT_TRUE(Run("stop").Ok());
    r = Run("start", {{"journal", "false"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_FALSE(Bool(r, "write_journal_enabled"));
}

TEST_F(TTDControl_Test, ValuesThatDoNotParseAreBadRequests)
{
    EXPECT_EQ(Run("start", {{"journal", "maybe"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("start", {{"history_limit_bytes", "-1"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("history-limit", {{"frames", "1.5"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("history-limit", {{"bytes", "99999999999999999999999"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("journal", {{"enabled", "2"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("journal-build", {{"from_frame", "x"}}).error, TTDControlError::BadRequest);
    // A refused request changed nothing
    EXPECT_FALSE(_ttd->IsRecording());

    // Accepted forms: decimal, 0x hex, a flag without a value
    TTDReply r = Run("history-limit", {{"frames", "0x100"}, {"bytes", "4096"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(Int(r, "history_limit_frames"), 256);
    EXPECT_EQ(Int(r, "history_limit_bytes"), 4096);
    r = Run("journal", {{"enabled", ""}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "write_journal_setting"));
    EXPECT_FALSE(Bool(r, "write_journal_enabled"));  // nothing records it without a session
}

TEST_F(TTDControl_Test, InvalidateIsRefusedWhileRecordingAndKeepsItsReasonOtherwise)
{
    Record(2);
    TTDReply r = Run("invalidate", {{"reason", "test"}});
    EXPECT_EQ(r.error, TTDControlError::Conflict);
    EXPECT_EQ(r.HttpStatus(), 409);
    EXPECT_EQ(r.message, _ttd->RecordingGuard(ttd::TTDGuardedAction::Invalidate));
    EXPECT_TRUE(_ttd->IsRecording());

    ASSERT_TRUE(Run("stop").Ok());
    r = Run("invalidate", {{"reason", "test"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(Str(r, "reason"), "test");
    EXPECT_EQ(Info().lastDropReason, "test");
}

TEST_F(TTDControl_Test, JournalBuildIsRefusedWhileRecordingWithTheStateInTheEnvelope)
{
    Record(2);
    const TTDReply r = Run("journal-build");
    ASSERT_EQ(r.error, TTDControlError::Conflict);
    const StateNode value = r.ToValue();
    ASSERT_NE(value.find("error"), nullptr);
    EXPECT_EQ(value.find("error")->s, "Conflict");
    ASSERT_NE(value.find("message"), nullptr);
    EXPECT_EQ(value.find("message")->s, r.message);
    ASSERT_NE(value.find("state"), nullptr);
    EXPECT_EQ(value.find("state")->s, "recording");
}

TEST_F(TTDControl_Test, ABodyThatNamesItsOwnErrorKeepsIt)
{
    TTDReply r;
    r.error = TTDControlError::Conflict;
    r.message = "the build failed";
    r.body["ok"] = false;
    r.body["error"] = "frame 12 is not replayable";
    const StateNode value = r.ToValue();
    EXPECT_EQ(value.find("error")->s, "frame 12 is not replayable");
    EXPECT_EQ(value.find("message")->s, "the build failed");
    EXPECT_FALSE(value.find("ok")->b);
}

// ---------------------------------------------------------------------------
// Group 2: positions, seeks, steps, resume
// ---------------------------------------------------------------------------

/// A move in the timeline while recording pauses the recording (D8): the move happens, the state is detached
/// with recording_paused, and the recording is kept
TEST_F(TTDControl_Test, MovingInTheTimelineWhileRecording)
{
    for (const auto& [verb, options] : std::vector<std::pair<std::string, std::map<std::string, std::string>>>{
             {"seek", {{"frame", "1"}}},
             {"step-back", {}},
             {"step-instruction", {{"dir", "back"}}},
             {"reverse-step", {{"count", "1"}}}})
    {
        SCOPED_TRACE(verb);
        Record(4);
        const TTDReply r = Run(verb, options);
        EXPECT_TRUE(r.Ok()) << r.message;
        EXPECT_FALSE(_ttd->IsRecording());
        const TTDReply status = Run("status");
        EXPECT_EQ(Str(status, "state"), "detached");
        EXPECT_TRUE(Bool(status, "recording_paused"));
        EXPECT_GT(Int(status, "checkpoint_count"), 0);
        ASSERT_TRUE(Run("stop").Ok());
        EXPECT_FALSE(Bool(Run("status"), "recording_paused")) << "a stop ends the paused recording";
        ASSERT_TRUE(Run("invalidate").Ok());
    }
}

TEST_F(TTDControl_Test, SeekTargetsAreCheckedBeforeAnythingMoves)
{
    Record(6);
    ASSERT_TRUE(Run("stop").Ok());
    EXPECT_EQ(Run("seek").error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("seek", {{"frame", "-3"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("seek", {{"frame", "2"}, {"tinframe", "4294967296"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("seek", {{"bookmark", ""}}).error, TTDControlError::BadRequest);
    const TTDReply unknown = Run("seek", {{"bookmark", "nowhere"}});
    EXPECT_EQ(unknown.error, TTDControlError::NotFound);
    EXPECT_EQ(unknown.HttpStatus(), 404);
    EXPECT_EQ(unknown.message, "Unknown bookmark label: nowhere");
    EXPECT_EQ(_ttd->GetState(), ttd::TTDSessionState::Idle);  // nothing moved
}

// A seek past the history's end answers out_of_range naming the end and the position the machine
// still stands on - not arrived_at {0, 0} - and moves nothing
TEST_F(TTDControl_Test, SeekPastTheEndMovesNothing)
{
    Record(6);
    ASSERT_TRUE(Run("stop").Ok());
    const TTDReply before = Run("position");
    ASSERT_TRUE(before.Ok());
    const auto current = before.body.find("current")->find("frame")->i;
    const auto end = before.body.find("session_end")->find("frame")->i;

    const TTDReply r = Run("seek", {{"frame", std::to_string(end + 1000)}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_FALSE(Bool(r, "reached"));
    EXPECT_EQ(Str(r, "halt_reason"), "out_of_range");
    EXPECT_EQ(r.body.find("arrived_at")->find("frame")->i, current) << "where the machine is, not frame 0";
    EXPECT_EQ(r.body.find("session_end")->find("frame")->i, end);
    EXPECT_NE(Str(r, "message").find("past the history"), std::string::npos) << Str(r, "message");
    EXPECT_EQ(_ttd->GetState(), ttd::TTDSessionState::Idle) << "nothing moved";
    const TTDReply after = Run("position");
    EXPECT_EQ(after.body.find("current")->find("frame")->i, current);
}

TEST_F(TTDControl_Test, SeekStepAndResumeReportWhereTheMachineIs)
{
    Record(6);
    ASSERT_TRUE(Run("stop").Ok());
    const TTDReply end = Run("position");
    ASSERT_TRUE(end.Ok());
    const int64_t last = end.body.find("session_end")->find("frame")->i;
    const int64_t first = static_cast<int64_t>(Info().sessionStartFrame);
    ASSERT_GT(last, first + 2);

    // The frame's start (without a T-state the engine lands at its end, D13)
    TTDReply r = Run("seek", {{"frame", std::to_string(first + 2)}, {"tinframe", "0"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "reached"));
    EXPECT_EQ(Str(r, "halt_reason"), "target");
    EXPECT_EQ(r.body.find("arrived_at")->find("frame")->i, first + 2);
    EXPECT_EQ(Str(r, "state"), "detached");

    r = Run("step-forward");
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "stepped"));
    EXPECT_EQ(Int(r, "frame"), first + 3);
    r = Run("step-back");
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(Int(r, "frame"), first + 2);
    EXPECT_EQ(Run("position").body.find("current")->find("frame")->i, first + 2);

    EXPECT_EQ(Run("resume", {{"tinframe", "5"}}).error, TTDControlError::BadRequest);
    r = Run("resume");
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "resumed"));
    EXPECT_EQ(Int(r, "frame"), first + 2);
    EXPECT_EQ(Str(r, "state"), "recording");
}

/// Every verb that moves the machine through the history says how exactly its position came back, and status says
/// it while detached. A replay on other settings is not bit-exact and names them
TEST_F(TTDControl_Test, MovingVerbsAndStatusReportTheCheck)
{
    Record(6);
    ASSERT_TRUE(Run("stop").Ok());
    const uint64_t first = Info().sessionStartFrame;
    auto statusOf = [](const TTDReply& r) {
        const StateNode* check = r.body.find("check");
        return check ? check->find("status")->s : std::string("<missing>");
    };

    TTDReply r = Run("seek", {{"frame", std::to_string(first + 2)}, {"tinframe", "1000"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    ASSERT_NE(r.body.find("check"), nullptr) << "a seek says how exactly its position came back";
    EXPECT_EQ(statusOf(r), "exact");
    EXPECT_TRUE(r.body.find("check")->find("issues")->items.empty());
    for (const auto& [verb, options] : std::vector<std::pair<std::string, std::map<std::string, std::string>>>{
             {"step-forward", {}}, {"step-back", {}}, {"step-instruction", {{"dir", "back"}}},
             {"reverse-step", {{"count", "1"}}}, {"reverse-continue", {{"pcs", "0"}}}})
    {
        r = Run(verb, options);
        ASSERT_TRUE(r.Ok()) << verb << ": " << r.message;
        EXPECT_EQ(statusOf(r), "exact") << verb;
    }
    EXPECT_EQ(statusOf(Run("status")), "exact") << "detached: status says it too";

    {
        // Another decimator: a replay inside a frame runs on other settings
        CONFIG& config = _context->config;
        config.sound.decimatorHighFidelity = !config.sound.decimatorHighFidelity;
        r = Run("seek", {{"frame", std::to_string(first + 3)}, {"tinframe", "1000"}});
        const TTDReply status = Run("status");
        config.sound.decimatorHighFidelity = !config.sound.decimatorHighFidelity;
        ASSERT_TRUE(r.Ok()) << r.message;
        EXPECT_EQ(statusOf(r), "not_bit_exact");
        ASSERT_NE(r.body.find("check"), nullptr);
        const std::vector<StateNode>& issues = r.body.find("check")->find("issues")->items;
        ASSERT_EQ(issues.size(), 1u);
        EXPECT_EQ(issues[0].find("kind")->s, "configuration_differs");
        EXPECT_EQ(issues[0].find("detail")->s.rfind("sound.decimator_high_fidelity", 0), 0u) << issues[0].find("detail")->s;
        EXPECT_EQ(statusOf(status), "not_bit_exact");
    }

    ASSERT_TRUE(Run("resume").Ok());
    EXPECT_EQ(Run("status").body.find("check"), nullptr) << "recording again: no position to judge";
}

/// PD-Q2 (positioning design §7): "the same T-state in the next frame" is one seek with frame + 1 and the T asked
/// for (not the T arrived at, which is the instruction boundary after it): each frame lands at the same boundary,
/// the overshoot never grows as the old frame step's did
TEST_F(TTDControl_Test, TheSameTStateInTheNextFrameIsOneSeek)
{
    Record(6);
    ASSERT_TRUE(Run("stop").Ok());
    const uint64_t first = Info().sessionStartFrame;
    constexpr uint32_t kT = 1000;
    for (uint64_t f = first + 1; f <= first + 4; ++f)
    {
        const TTDReply r = Run("seek", {{"frame", std::to_string(f)}, {"tinframe", std::to_string(kT)}});
        ASSERT_TRUE(r.Ok()) << r.message;
        ASSERT_TRUE(Bool(r, "reached"));
        const StateNode* at = r.body.find("arrived_at");
        ASSERT_NE(at, nullptr);
        EXPECT_EQ(static_cast<uint64_t>(at->find("frame")->i), f);
        EXPECT_GE(at->find("tinframe")->i, kT);
        EXPECT_LT(at->find("tinframe")->i, kT + 24) << "the first instruction boundary at or after T";
    }
}

TEST_F(TTDControl_Test, InstructionStepsCheckTheirArguments)
{
    Record(4);
    ASSERT_TRUE(Run("stop").Ok());
    ASSERT_TRUE(Run("seek", {{"frame", std::to_string(Info().sessionStartFrame + 2)}}).Ok());

    EXPECT_EQ(Run("step-instruction", {{"dir", "sideways"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("reverse-step").error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("reverse-step", {{"count", "1"}, {"tstates", "4"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("reverse-step", {{"count", "4294967296"}}).error, TTDControlError::BadRequest);

    TTDReply r = Run("step-instruction", {{"dir", "back"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "stepped"));
    EXPECT_EQ(Str(r, "dir"), "back");
    r = Run("reverse-step", {{"count", "2"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "reached"));
    EXPECT_EQ(Str(r, "mode"), "count");
}

// ---------------------------------------------------------------------------
// Group 3: markers and bookmarks
// ---------------------------------------------------------------------------

TEST_F(TTDControl_Test, MarkersListTheReplayBarriers)
{
    Record(2);
    _ttd->RecordExternalEvent(ttd::TTDExternalEventKind::TapeControl, "play");
    _emulator->RunNFrames(1, /*skipBreakpoints=*/true);
    const TTDReply r = Run("markers");
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(Int(r, "count"), 1);
    const StateNode& marker = r.body.find("markers")->items.at(0);
    EXPECT_EQ(marker.find("kind")->s, ttd::TTDExternalEventKindToString(ttd::TTDExternalEventKind::TapeControl));
    EXPECT_EQ(marker.find("reason")->s, "play");
}

TEST_F(TTDControl_Test, BookmarksAreAddedListedAndDeletedByLabel)
{
    Record(4);
    ASSERT_TRUE(Run("stop").Ok());
    const uint64_t frame = Info().sessionStartFrame + 1;

    TTDReply r = Run("bookmark-add", {{"label", "entry"}, {"frame", std::to_string(frame)}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(r.HttpStatus(), 201);
    EXPECT_TRUE(Bool(r, "added"));
    EXPECT_EQ(Int(r, "frame"), static_cast<int64_t>(frame));

    EXPECT_EQ(Run("bookmark-add", {{"label", "entry"}}).error, TTDControlError::Conflict);  // duplicate
    EXPECT_EQ(Run("bookmark-add", {{"label", ""}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("bookmark-add", {{"label", std::string(64, 'x')}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("bookmark-add", {{"label", "late"}, {"frame", "99999999"}}).error, TTDControlError::Conflict);

    r = Run("bookmarks");
    ASSERT_TRUE(r.Ok());
    EXPECT_EQ(Int(r, "count"), 1);
    EXPECT_EQ(r.body.find("bookmarks")->items.at(0).find("label")->s, "entry");

    r = Run("seek", {{"bookmark", "entry"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(r.body.find("arrived_at")->find("frame")->i, static_cast<int64_t>(frame));
    EXPECT_EQ(Str(r, "bookmark"), "entry");

    EXPECT_TRUE(Run("bookmark-delete", {{"label", "entry"}}).Ok());
    const TTDReply gone = Run("bookmark-delete", {{"label", "entry"}});
    EXPECT_EQ(gone.error, TTDControlError::NotFound);
    EXPECT_EQ(gone.message, "Unknown bookmark label: entry");
}

// ---------------------------------------------------------------------------
// Group 4a: reverse queries (find-last, reverse-continue) and port events
// ---------------------------------------------------------------------------

TEST_F(TTDControl_Test, ReverseQueriesCheckTheirCriteriaAndAddresses)
{
    Record(4);
    ASSERT_TRUE(Run("stop").Ok());

    EXPECT_EQ(Run("find-last").error, TTDControlError::BadRequest);  // no criteria
    EXPECT_EQ(Run("find-last", {{"addr", "0x10000"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("find-last", {{"addr", "#5C00"}, {"access", "poke"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("find-last", {{"value", "256"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("find-last", {{"addr", "$5C00"}, {"phys_page", "300"}}).error, TTDControlError::BadRequest);
    // space: ram / vram / cache; offsets in another space reach its end (256 KB) and stay inside one 16 KB page
    EXPECT_EQ(Run("find-last", {{"addr", "0"}, {"space", "rom"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("find-last", {{"addr", "0x40000"}, {"space", "vram"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("find-last", {{"addr_from", "0x3FFF"}, {"addr_to", "0x4000"}, {"space", "cache"}}).error,
              TTDControlError::BadRequest);
    EXPECT_EQ(Run("find-last", {{"value", "1"}, {"space", "vram"}}).error, TTDControlError::BadRequest) << "no offset";
    EXPECT_EQ(Run("find-last", {{"addr", "5"}, {"space", "vram"}, {"phys_page", "5"}}).error, TTDControlError::BadRequest);
    for (const auto& [space, addr] : {std::pair{"vram", "0x3FFFF"}, std::pair{"cache", "0x4000"}, std::pair{"ram", "0xFFFF"}})
    {
        const TTDReply r = Run("find-last", {{"addr", addr}, {"space", space}});
        EXPECT_TRUE(r.Ok()) << space << " " << addr << ": " << r.message;
    }
    EXPECT_EQ(Run("reverse-continue").error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("reverse-continue", {{"pcs", "0x38,"}}).error, TTDControlError::BadRequest);

    // Every number form an address field takes
    for (const char* addr : {"23552", "0x5C00", "#5C00", "$5C00"})
    {
        const TTDReply r = Run("find-last", {{"addr", addr}});
        ASSERT_TRUE(r.Ok()) << addr << ": " << r.message;
        ASSERT_NE(r.body.find("found"), nullptr) << addr;
    }
    const TTDReply rc = Run("reverse-continue", {{"pcs", "0x38, #0D6B"}});
    ASSERT_TRUE(rc.Ok()) << rc.message;
    ASSERT_NE(rc.body.find("matched"), nullptr);
}

/// Reverse queries while recording: a pause of the recording (D8)
TEST_F(TTDControl_Test, ReverseQueriesWhileRecording)
{
    Record(2);
    const TTDReply findLast = Run("find-last", {{"addr", "0x5C00"}});
    EXPECT_NE(findLast.error, TTDControlError::Conflict) << findLast.message;
    EXPECT_TRUE(Bool(Run("status"), "recording_paused"));
    EXPECT_NE(Run("reverse-continue", {{"pcs", "0x38"}}).error, TTDControlError::Conflict);
}

TEST_F(TTDControl_Test, PortEventsNeedAnEventAndKnownOptions)
{
    Record(2);
    ASSERT_TRUE(Run("stop").Ok());
    TTDReply r = Run("port-events");
    EXPECT_EQ(r.error, TTDControlError::BadRequest);
    EXPECT_NE(r.message.find("'event' is required"), std::string::npos) << r.message;
    EXPECT_EQ(Run("port-events", {{"event", "teleport"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("port-events", {{"event", "border"}, {"colour", "2"}}).error, TTDControlError::BadRequest);
}

// ---------------------------------------------------------------------------
// Group 4b: coverage queries
// ---------------------------------------------------------------------------

TEST_F(TTDControl_Test, CoverageQueriesCheckEveryValue)
{
    EXPECT_EQ(Run("coverage-probe").error, TTDControlError::BadRequest);  // frame is required
    EXPECT_EQ(Run("coverage-probe", {{"frame", "1"}, {"kind", "jumped"}}).error, TTDControlError::BadRequest);
    const TTDReply range = Run("coverage-scan", {{"addr_from", "0x8000"}, {"addr_to", "0x4000"}});
    EXPECT_EQ(range.error, TTDControlError::BadRequest);
    EXPECT_EQ(range.message, "addr_from (0x8000) must not exceed addr_to (0x4000)");
    EXPECT_EQ(Run("coverage-scan", {{"limit", "0"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("coverage-scan", {{"phys_page", "256"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("coverage-summary", {{"bucket_size", "x"}}).error, TTDControlError::BadRequest);
}

TEST_F(TTDControl_Test, CoverageQueriesAnswerWithoutTimeTravel)
{
    TTDControl control(nullptr);
    const TTDReply probe = control.Execute({"coverage-probe", {{"frame", "5"}}});
    ASSERT_TRUE(probe.Ok()) << probe.message;
    EXPECT_FALSE(Bool(probe, "index_available"));
    EXPECT_FALSE(Bool(probe, "touched"));
    EXPECT_EQ(Str(probe, "addr_to"), "0xFFFF");
    const TTDReply scan = control.Execute({"coverage-scan", {}});
    ASSERT_TRUE(scan.Ok()) << scan.message;
    EXPECT_TRUE(scan.body.find("frames")->isArray());
    const TTDReply summary = control.Execute({"coverage-summary", {}});
    ASSERT_TRUE(summary.Ok()) << summary.message;
    EXPECT_EQ(Int(summary, "bucket_size"), 0);
}

TEST_F(TTDControl_Test, CoverageScanFindsTheFramesThatRanTheRom)
{
    Record(6);
    ASSERT_TRUE(Run("stop").Ok());
    const TTDReply r = Run("coverage-scan", {{"kind", "executed"}, {"addr_from", "0"}, {"addr_to", "0x3FFF"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    if (!Bool(r, "index_available"))
        GTEST_SKIP() << "coverage index off in this configuration";
    EXPECT_GT(Int(r, "matching_frames"), 0);
    EXPECT_EQ(static_cast<int64_t>(r.body.find("frames")->items.size()), Int(r, "matching_frames"));
}

// ---------------------------------------------------------------------------
// Group 5: files
// ---------------------------------------------------------------------------

TEST_F(TTDControl_Test, ASessionDumpedIsDescribedAndLoadedThroughTheVerbs)
{
    Record(3);
    ASSERT_TRUE(Run("stop").Ok());
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("ttdcontrol-dump.ttd");

    TTDReply r = Run("dump", {{"path", path}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_GT(Int(r, "bytes"), 0);

    // file-info needs no instance at all
    r = TTDControl(nullptr).Execute({"file-info", {{"path", path}}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "ok"));
    EXPECT_GT(Int(r, "checkpoint_count"), 0);
    EXPECT_TRUE(r.body.find("machine")->isObject());

    ASSERT_TRUE(Run("invalidate").Ok());
    r = Run("load", {{"path", path}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_GT(Int(r, "checkpoint_count"), 0);
    EXPECT_EQ(Str(r, "state"), "idle");
    std::remove(path.c_str());
}

/// Phase 5: the engine's load reads the file where its loader asks; the file is
/// not copied into memory first. The same file loaded from a stream (read
/// whole) and through the "load" verb: the verb's load holds at least half the file less
TEST_F(TTDControl_Test, LoadingAFileDoesNotHoldItInMemory)
{
    if (!HeapCounter::Available())
        GTEST_SKIP() << "no heap block size query on this platform";
    Record(3);
    ASSERT_TRUE(Run("stop").Ok());
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("ttdcontrol-load-heap.ttd");
    TTDReply r = Run("dump", {{"path", path}});
    ASSERT_TRUE(r.Ok()) << r.message;
    const int64_t fileBytes = Int(r, "bytes");

    auto peakOf = [&](bool fromPath) {
        _controller->InvalidateSession("test: the next load");
        std::string error;
        std::ifstream in(FileHelper::ToFsPath(path), std::ios::binary);
        HeapCounter::Start();
        bool ok = false;
        if (fromPath)
        {
            const TTDReply loaded = Run("load", {{"path", path}});   // the verb every surface uses
            ok = loaded.Ok();
            error = loaded.message;
        }
        else
            ok = _controller->DeserializeSession(in, error);
        HeapCounter::Stop();
        EXPECT_TRUE(ok) << error;
        return HeapCounter::Peak();
    };
    peakOf(true);   // first-use allocations out of the way
    const int64_t whole = peakOf(false);
    const int64_t fromPath = peakOf(true);
    EXPECT_LT(fromPath, whole - fileBytes / 2) << "file " << fileBytes << " bytes, peak read whole " << whole
                                               << ", from the path " << fromPath;
    std::remove(path.c_str());
}

TEST_F(TTDControl_Test, FileVerbsReportMissingAndUnreadableFiles)
{
    const std::string missing = TestPathHelper::GetUniqueTestScratchPath("no-such-session.ttd");
    TTDReply r = TTDControl(nullptr).Execute({"file-info", {{"path", missing}}});
    EXPECT_EQ(r.error, TTDControlError::NotFound);
    EXPECT_FALSE(Bool(r, "ok"));
    EXPECT_EQ(Str(r, "path"), missing);
    EXPECT_EQ(TTDControl(nullptr).Execute({"file-info", {}}).error, TTDControlError::BadRequest);

    EXPECT_EQ(Run("load", {{"path", missing}}).error, TTDControlError::NotFound);
    EXPECT_EQ(Run("dump", {{"path", missing + "/inside/a/file"}}).error, TTDControlError::Conflict);
    EXPECT_EQ(Run("export-clip", {{"from", "0"}, {"to", "2"}}).error, TTDControlError::BadRequest);  // no path
    Record(2);
    EXPECT_EQ(Run("export-clip", {{"from", "0"}, {"to", "1"}, {"path", missing}}).error, TTDControlError::Conflict);
}

/// F3: a dump is written as "<path>.partial" and renamed when whole. A refused file answers 409 with the
/// system's words and reason "io"; a failure after the file was made removes it and says so; a file already
/// under the name stays as it was; a good dump leaves no partial file behind
TEST_F(TTDControl_Test, AFailedDumpSaysWhyAndLeavesNoPartialFile)
{
    namespace fs = std::filesystem;
    const fs::path dir = FileHelper::ToFsPath(TestPathHelper::GetUniqueTestScratchPath("ttdcontrol-dump-fail"));
    fs::create_directories(dir);
    const std::string kept = (dir / "kept.ttd").string();
    std::ofstream(FileHelper::ToFsPath(kept)) << "keep";

    // Nothing to dump: the partial file was made, then removed; the old file is untouched
    TTDReply r = Run("dump", {{"path", kept}});
    EXPECT_EQ(r.error, TTDControlError::Conflict);
    EXPECT_EQ(r.HttpStatus(), 409);
    EXPECT_EQ(Str(r, "reason"), "session");
    EXPECT_TRUE(Bool(r, "partial_removed"));
    EXPECT_NE(r.message.find("no session"), std::string::npos) << r.message;
    EXPECT_NE(r.message.find("was removed"), std::string::npos) << r.message;
    EXPECT_FALSE(fs::exists(FileHelper::ToFsPath(kept + ".partial")));
    {
        // Closed before the dump below: Windows refuses to rename over a file that is open
        std::ifstream in(FileHelper::ToFsPath(kept));
        const std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        EXPECT_EQ(content, "keep");
    }

    // A good dump: the file under the name, no partial file
    Record(2);
    ASSERT_TRUE(Run("stop").Ok());
    r = Run("dump", {{"path", kept}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(static_cast<int64_t>(fs::file_size(FileHelper::ToFsPath(kept))), Int(r, "bytes"));
    EXPECT_FALSE(fs::exists(FileHelper::ToFsPath(kept + ".partial")));

    // A folder that does not exist: the system's reason, never "disk full"
    const std::string nowhere = (dir / "no-such-folder" / "s.ttd").string();
    r = Run("dump", {{"path", nowhere}});
    EXPECT_EQ(r.error, TTDControlError::Conflict);
    EXPECT_EQ(Str(r, "reason"), "io");
    EXPECT_EQ(Str(r, "path"), nowhere);
    EXPECT_FALSE(Bool(r, "partial_removed"));
    EXPECT_NE(r.message.find(nowhere), std::string::npos) << r.message;
    EXPECT_NE(r.message.find("cannot create"), std::string::npos) << r.message;
    EXPECT_EQ(r.message.find("disk full"), std::string::npos) << r.message;

#ifndef _WIN32
    // A folder without write permission (POSIX): "Permission denied" in the answer
    const fs::path locked = dir / "locked";
    fs::create_directories(locked);
    fs::permissions(locked, fs::perms::owner_read | fs::perms::owner_exec);
    r = Run("dump", {{"path", (locked / "s.ttd").string()}});
    fs::permissions(locked, fs::perms::owner_all);
    if (::geteuid() != 0)   // root writes anyway
    {
        EXPECT_EQ(r.error, TTDControlError::Conflict);
        EXPECT_EQ(Str(r, "reason"), "io");
        EXPECT_NE(r.message.find(std::strerror(EACCES)), std::string::npos) << r.message;
    }
#endif
    std::error_code ec;
    fs::remove_all(dir, ec);
}

/// D13: a seek to a frame without a T-state lands at the frame's end - the
/// state of {N+1, 0} and the frame's final picture - and is named
/// {N, length of N}. With a T-state nothing changes
TEST_F(TTDControl_Test, AFrameWithoutATStateIsItsEnd)
{
    // A program that changes the screen all the time: DI; LD A,2; OUT (#FE),A;
    // again: LD HL,#5800; loop: INC (HL); INC L; JR NZ,loop; JR again
    const uint8_t program[] = {0xF3, 0x3E, 0x02, 0xD3, 0xFE, 0x21, 0x00, 0x58, 0x34, 0x2C, 0x20, 0xFC, 0x18, 0xF7};
    for (size_t i = 0; i < sizeof(program); ++i)
        _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), program[i]);
    _context->pCore->GetZ80()->pc = 0x8000;

    auto picture = [&]() {
        uint32_t* buffer = nullptr;
        size_t size = 0;
        _context->pScreen->GetFramebufferData(&buffer, &size);
        return std::vector<uint32_t>(buffer, buffer + size / sizeof(uint32_t));
    };
    auto cpu = [&]() { return ttd::CaptureCpuState(*_context->pCore->GetZ80()); };

    ASSERT_TRUE(Run("start").Ok());
    std::vector<std::vector<uint32_t>> pictureAtEnd;   // the final picture of each recorded frame
    const uint64_t first = _context->emulatorState.frame_counter;
    for (int f = 0; f < 8; ++f)
    {
        _emulator->RunNFrames(1, /*skipBreakpoints=*/true);
        pictureAtEnd.push_back(picture());
    }
    _emulator->RunTStates(30000, /*skipBreakpoints=*/true);
    const uint64_t n = first + 4;

    // The frame's start, asked for explicitly: unchanged on both
    TTDReply r = Run("seek", {{"frame", std::to_string(n + 1)}, {"tinframe", "0"}});
    ASSERT_TRUE(Bool(r, "reached")) << r.message;
    const ttd::TTDCpuState startOfNext = cpu();
    const std::vector<uint32_t> pictureOfNext = picture();

    r = Run("seek", {{"frame", std::to_string(n)}});
    ASSERT_TRUE(Bool(r, "reached")) << r.message;
    const StateNode* at = r.body.find("arrived_at");
    ASSERT_NE(at, nullptr);
    EXPECT_EQ(at->find("frame")->i, int64_t(n)) << "named in frame N";
    EXPECT_GT(at->find("tinframe")->i, 60000) << "at its length";
    const ttd::TTDCpuState end = cpu();
    EXPECT_EQ(std::memcmp(&end, &startOfNext, sizeof(end)), 0) << "{N} is {N+1, 0}";
    EXPECT_TRUE(picture() == pictureOfNext);
    EXPECT_TRUE(picture() == pictureAtEnd[n - first]) << "the frame's final picture";
    EXPECT_FALSE(picture() == pictureAtEnd[n - first - 1]) << "the screen changes every frame";

    // The last frame: the history ends inside it (the recording paused at the present)
    const uint64_t last = first + 8;
    r = Run("seek", {{"frame", std::to_string(last)}});
    ASSERT_TRUE(Bool(r, "reached")) << r.message;
    EXPECT_EQ(r.body.find("arrived_at")->find("frame")->i, int64_t(last));
    EXPECT_GT(r.body.find("arrived_at")->find("tinframe")->i, 0) << "where the history ends";
    // Past the history
    EXPECT_FALSE(Bool(Run("seek", {{"frame", std::to_string(last + 5)}}), "reached"));
}

/// BUGS.md 2026-10-05 #4: the status of a running recording follows it - a
/// snapshot older than the publish interval is refreshed before it is answered
/// Over the 50 ms budget (~300 ms):
/// the machine has to run on its own thread at real speed for some frames
TEST_F(TTDControl_Test, TheStatusOfARunningRecordingFollowsIt)
{
    ASSERT_TRUE(Run("start").Ok());
    const uint64_t first = _context->emulatorState.frame_counter;
    (void)Run("status");   // a first look publishes early in the recording
    _emulator->StartAsync();
    // The frame published at each rollover, not a live read of frame_counter: under TSan a (suppressed) race report
    // on the emulation thread stalls it on the symbolizer for longer than the status waits for a fresh publish
    ASSERT_TRUE(TestWait::For([&] { return _context->pCore->BoundaryFrame() >= first + 15; },
                              std::chrono::milliseconds(5000)));
    // The machine's frame when the status is asked for: the answer is at most a few frames older. Read after the
    // answer, a loaded host that held this thread back let the machine run on (17 answered, 26 read a moment later)
    const int64_t asked = static_cast<int64_t>(_context->pCore->BoundaryFrame());
    const TTDReply status = Run("status");
    EXPECT_GE(Int(status, "current_end_frame"), asked - 5) << "within a few frames of the running machine";
    _emulator->Pause();
}

/// BUGS.md 2026-10-05 #1: a machine whose program never writes #FE shows the
/// border its port latch holds, live and in a TTD-composed picture alike (a
/// reset takes the renderer's border color from the latch)
TEST_F(TTDControl_Test, TheBorderBeforeAnyOutToFEIsTheLatchs)
{
    // DI; loop: INC (HL); INC HL; JR loop - never an OUT
    const uint8_t program[] = {0xF3, 0x34, 0x23, 0x18, 0xFC};
    for (size_t i = 0; i < sizeof(program); ++i)
        _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), program[i]);
    _context->pCore->GetZ80()->pc = 0x8000;
    _context->pCore->GetZ80()->hl = 0xC000;
    auto borderPixel = [&]() {
        uint32_t* buffer = nullptr;
        size_t size = 0;
        _context->pScreen->GetFramebufferData(&buffer, &size);
        return buffer ? buffer[0] : 0u;
    };

    ASSERT_TRUE(Run("start").Ok());
    const uint64_t first = _context->emulatorState.frame_counter;
    _emulator->RunNFrames(4, /*skipBreakpoints=*/true);
    const uint32_t live = borderPixel();
    ASSERT_TRUE(Run("stop").Ok());
    ASSERT_TRUE(Bool(Run("seek", {{"frame", std::to_string(first + 2)}, {"tinframe", "0"}}), "reached"));
    EXPECT_EQ(borderPixel(), live) << "the composed border is the live one";
    EXPECT_EQ(_context->emulatorState.border_attr, _context->emulatorState.pFE & 0x07);
}

/// Step 3 (D29): `start` with black_box arms the black box (the engine): a
/// recording of the last `minutes`, reported in status; an explicit start
/// disarms it
TEST_F(TTDControl_Test, StartArmsTheBlackBox)
{
    TTDReply r = Run("start", {{"black_box", "true"}, {"minutes", "2"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(Bool(r, "black_box"));
    const TTDReply status = Run("status");
    EXPECT_TRUE(Bool(status, "black_box"));
    EXPECT_EQ(Int(status, "history_limit_frames"), int64_t(2 * 60 * 1000000 / _context->config.frame_duration_us));
    EXPECT_EQ(Run("start", {{"minutes", "0"}}).error, TTDControlError::BadRequest);

    ASSERT_TRUE(Run("stop").Ok());
    ASSERT_TRUE(Run("start").Ok());
    EXPECT_FALSE(Bool(Run("status"), "black_box")) << "an explicit recording";
}

/// Step 3c (owner decision 2026-10-06): a black box that restarts - after turbo
/// or a host speed, after a machine change - keeps its previous recording's
/// folder on disk (a new session in memory, no linked sessions). "load" opens
/// such a folder, given the folder or any of its segment files: its segments
/// are joined into one session
TEST_F(TTDControl_Test, ARestartedBlackBoxLeavesItsRecordingToLoad)
{
    const std::string root = TestPathHelper::GetUniqueTestScratchPath("ttd-black-box");
    _controller->SetShadowRecordingRoot(root);
    ASSERT_TRUE(Run("start", {{"black_box", "true"}, {"minutes", "1"}}).Ok());
    _emulator->RunNFrames(6, /*skipBreakpoints=*/true);
    const std::string beforeTurbo = _controller->ShadowRecordingFolder();
    ASSERT_FALSE(beforeTurbo.empty());

    // Turbo stops it; off again, a new session in a new folder, the old one kept
    FeatureManager* features = _emulator->GetFeatureManager();
    ASSERT_TRUE(features->setFeature(Features::kTurboMode, true));
    ASSERT_TRUE(features->setFeature(Features::kTurboMode, false));
    ASSERT_TRUE(_controller->IsRecording());
    _emulator->RunNFrames(3, /*skipBreakpoints=*/true);
    const std::string afterTurbo = _controller->ShadowRecordingFolder();
    EXPECT_NE(afterTurbo, beforeTurbo);
    const auto kept = ttd::TTDRecordingFolder::Open(beforeTurbo);
    ASSERT_NE(kept, nullptr) << "the recording before the turbo stays on disk";
    EXPECT_FALSE(kept->Segments().empty());

    // A machine change the same way: the session ends, its folder stays
    _controller->EndSessionFor(ttd::TTDChange::Machine, "test: ROM reload");
    _emulator->RunNFrames(2, /*skipBreakpoints=*/true);
    ASSERT_TRUE(_controller->IsRecording()) << "the black box records again after the change";
    EXPECT_NE(ttd::TTDRecordingFolder::Open(afterTurbo), nullptr) << "the recording before the change stays";

    // Load the first one by its folder, then by one of its segment files
    ASSERT_TRUE(Run("stop").Ok());
    TTDReply loaded = Run("load", {{"path", beforeTurbo}});
    ASSERT_TRUE(loaded.Ok()) << loaded.message;
    EXPECT_GE(Int(loaded, "checkpoint_count"), 6);
    loaded = Run("load", {{"path", kept->Segments().front()}});
    ASSERT_TRUE(loaded.Ok()) << loaded.message;
    EXPECT_GE(Int(loaded, "checkpoint_count"), 6);

    // An explicit recording started again leaves nothing behind
    ASSERT_TRUE(Run("start").Ok());
    _emulator->RunNFrames(2, /*skipBreakpoints=*/true);
    const std::string explicitFolder = _controller->ShadowRecordingFolder();
    ASSERT_TRUE(Run("stop").Ok());
    // The next folder may take the same name (a second's resolution): a marker tells them apart
    const std::string marker = explicitFolder + "/marker";
    std::ofstream(FileHelper::ToFsPath(marker)) << "explicit";
    ASSERT_TRUE(Run("start").Ok());
    _emulator->RunNFrames(1, /*skipBreakpoints=*/true);
    EXPECT_FALSE(FileHelper::FileExists(marker)) << "an explicit session's folder goes with it";
}

// memory-at / memory-diff: a memory at a past checkpoint and what changed between two, from the engine's store. On
// the 128K ROM's frame interrupt FRAMES (#5C78, RAM page 5 offset #1C78) counts up every frame.
// Boot-bound: the ROM reaches BASIC (interrupts on) in about 100 frames, run before the recording in the turbo mode
TEST_F(TTDControl_Test, MemoryAtAndMemoryDiffReadTheStore)
{
    _emulator->EnableTurboMode();
    _emulator->RunNFrames(120, /*skipBreakpoints=*/true);
    _emulator->DisableTurboMode();
    Record(4);
    ASSERT_TRUE(Run("stop").Ok());
    const std::string first = std::to_string(Info().sessionStartFrame);
    const std::string last = std::to_string(Info().currentEndFrame);
    const TTDReply at = Run("memory-at", {{"space", "ram5"}, {"offset", "0x1C78"}, {"length", "1"}, {"frame", first}});
    ASSERT_TRUE(at.Ok()) << at.message;
    EXPECT_EQ(Str(at, "space"), "ram");
    EXPECT_EQ(at.body.find("offset")->i, 5 * 0x4000 + 0x1C78) << "page 5 of the machine RAM";
    const TTDReply end = Run("memory-at", {{"space", "ram5"}, {"offset", "0x1C78"}, {"length", "1"}, {"frame", last}});
    ASSERT_TRUE(end.Ok()) << end.message;
    EXPECT_NE(Str(at, "hex"), Str(end, "hex")) << "FRAMES counted on";

    const TTDReply diff = Run("memory-diff", {{"space", "ram5"}, {"from_frame", first}, {"to_frame", last}});
    ASSERT_TRUE(diff.Ok()) << diff.message;
    bool frames = false;
    for (const StateNode& r : diff.body.find("ranges")->items)
        frames = frames || (r.find("offset")->i <= 0x1C78 && r.find("offset")->i + r.find("length")->i > 0x1C78);
    EXPECT_TRUE(frames) << "FRAMES is among the changed bytes of page 5";
    EXPECT_EQ(Run("memory-diff", {{"space", "ram5"}, {"from_frame", first}, {"to_frame", first}}).body.find("changed_bytes")->i, 0);

    EXPECT_EQ(Run("memory-at", {{"frame", first}}).error, TTDControlError::BadRequest) << "no space";
    EXPECT_EQ(Run("memory-at", {{"space", "ram5"}, {"frame", first}, {"length", "0"}}).error, TTDControlError::BadRequest);
    EXPECT_EQ(Run("memory-at", {{"space", "ram5"}, {"frame", first}, {"offset", "0x4000000"}}).error, TTDControlError::BadRequest);
}
