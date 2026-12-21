// AutomationLua::executeCode: an error the script raises (a nil index, error(), a syntax error) answers an error
// with Lua's message and leaves the interpreter running; an unprotected call used to terminate the process.
// Script callbacks (docs/features/script-callbacks.md): on_tap's function runs on the Lua thread with the hit

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/gsslot.h"
#include "_helpers/soundcardscope.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/testwaithelper.h"
#include "_helpers/ttdcardbench.h"
#include "_helpers/testtier.h"
#include "automation-lua.h"
#include <sol/sol.hpp>
#include "debugger/callbacks/scriptcallbacks.h"
#include "debugger/debugmanager.h"
#include "debugger/history/devicehistory.h"
#include "debugger/targets/gscardtarget.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdcontrol.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/memory/memory.h"
#include "emulator/sound/chips/gs/soundchip_gs.h"
#include "emulator/sound/soundmanager.h"
#include "hooks/luahookhost.h"

namespace
{
class AutomationLua_Test : public ::testing::Test
{
protected:
    AutomationLua _lua;

    void SetUp() override { _lua.start(); }
    void TearDown() override { _lua.stop(); }

    const void* PrintFunction()
    {
        return _lua.dispatchSync([](sol::state& lua) { return lua["print"].get<sol::function>().pointer(); });
    }
};
} // namespace

TEST_F(AutomationLua_Test, AScriptErrorAnswersAnErrorAndTheInterpreterKeepsRunning)
{
    const struct
    {
        const char* code;
        const char* message;
    } errors[] = {
        {"local t = nil; return t.x", "attempt to index"},
        {"error('boom')", "boom"},
        {"print(", "unexpected symbol"},
    };
    const void* print = PrintFunction();
    for (const auto& error : errors)
    {
        std::string message;
        std::string output;
        EXPECT_FALSE(_lua.executeCode(error.code, message, output)) << error.code;
        EXPECT_NE(message.find(error.message), std::string::npos) << error.code << ": " << message;
        EXPECT_EQ(PrintFunction(), print) << error.code << ": print still captures";
    }

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode("print('alive', 1 + 1)", message, output)) << message;
    EXPECT_EQ(output, "alive\t2\n");
    ASSERT_TRUE(_lua.executeCode("print('all', nil, 3, 4, 5, 6, 7)", message, output)) << message;
    EXPECT_EQ(output, "all\tnil\t3\t4\t5\t6\t7\n") << "every argument, nil included, as Lua's print";
}

/// The headless runner's file (unreal-qt --script): the chunk's result is the exit code; an error is 1 with its message
// unreal-qt's close stops the interpreter: a script still looping (a --script waiting with os.time) held it forever
TEST_F(AutomationLua_Test, StopBreaksIntoARunningScriptEvenThroughPcall)
{
    std::atomic<bool> running = false;
    _lua.dispatchSync([&running](sol::state& lua) { lua.set_function("mark_running", [&running] { running = true; }); });

    std::atomic<bool> answered = false;
    bool ok = true;
    std::string message;
    std::thread script([&] {
        std::string output;
        ok = _lua.executeCode("mark_running(); while true do pcall(function() while true do end end) end", message,
                              output);
        answered = true;
    });
    ASSERT_TRUE(TestWait::For([&running] { return running.load(); })) << "the script did not start";
    EXPECT_FALSE(answered.load()) << "the script loops until stopped";

    _lua.stop();
    script.join();
    EXPECT_FALSE(ok);
    EXPECT_NE(message.find("stopped"), std::string::npos) << message;
}

TEST_F(AutomationLua_Test, RunFileAnswersTheScriptsExitCode)
{
    const std::filesystem::path dir = TestPathHelper::GetUniqueTestScratchPath("runfile");
    std::filesystem::create_directories(dir);
    const struct
    {
        const char* code;
        int exitCode;
        const char* message;
    } cases[] = {
        {"return 3", 3, ""},
        {"return true", 0, ""},
        {"return false", 1, ""},
        {"local x = 1", 0, ""},
        {"return 'text'", 1, "not an exit code"},
        {"error('boom')", 1, "boom"},
    };
    int index = 0;
    for (const auto& c : cases)
    {
        const std::filesystem::path file = dir / ("script" + std::to_string(index++) + ".lua");
        std::ofstream(file) << c.code;
        std::string message;
        EXPECT_EQ(_lua.runFile(file.string(), message), c.exitCode) << c.code;
        EXPECT_NE(message.find(c.message), std::string::npos) << c.code << ": " << message;
        if (!*c.message)
        {
            EXPECT_TRUE(message.empty()) << c.code << ": " << message;
        }
    }
    std::string message;
    EXPECT_EQ(_lua.runFile((dir / "absent.lua").string(), message), 1);
    EXPECT_FALSE(message.empty());
    EXPECT_TRUE(_lua.ready());
}

namespace
{
/// The Lua thread's emulator binding, for a test emulator the manager does not know
class BoundLua : public AutomationLua
{
public:
    void Bind(Emulator* emulator)
    {
        dispatchSync([this, emulator](sol::state&) { BindEmulator(emulator); });
    }
};

/// Each frame (the ROM's interrupt wakes the HALT): LD A,(#9000); DEC A; LD (#9000),A; INC A; LD (#9000),A
const uint8_t kWrites[] = {0xFB, 0x76, 0x3A, 0x00, 0x90, 0x3D, 0x32, 0x00, 0x90,
                           0x3C, 0x32, 0x00, 0x90, 0xC3, 0x00, 0x80};
}  // namespace

TEST(AutomationLuaCallbacks_Test, OnTapRunsTheFunctionOnTheLuaThreadAndGoesWithTheScript)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    for (size_t i = 0; i < sizeof(kWrites); i++)
        context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), kWrites[i]);
    context->pMemory->DirectWriteToZ80Memory(0x9000, 5);
    context->pCore->GetZ80()->pc = 0x8000;
    context->pCore->GetZ80()->sp = 0x7F00;
    context->pCore->GetZ80()->iy = 0x5C3A;  // the ROM's frame interrupt keeps its system variables there
    ScriptCallbackManager* callbacks = context->pDebugManager->GetScriptCallbacks();

    {
        BoundLua lua;
        lua.start();
        lua.Bind(emulator);
        std::string message;
        std::string output;
        ASSERT_TRUE(lua.executeCode(R"(
            values = {}
            tap = on_tap({write = 0x9000, ["if"] = "MDT < 5"}, function(hit) values[#values + 1] = hit.value end,
                         {label = "lives"})
            bad = on_tap({write = 0x9000}, function(hit) error("boom") end)
            refused, why = on_tap({write = 0x9000, ["if"] = "RD == 1"}, function() end)
            print(tap, bad, refused, why ~= nil)
        )", message, output)) << message;
        EXPECT_EQ(output, "1\t2\t-1\ttrue\n");

        emulator->RunNFrames(3, false);
        EXPECT_TRUE(TestWait::For([&lua]() { return lua.dispatchSync([](sol::state& state) {
            return state["values"].get<sol::table>().size() >= 2;
        }); })) << "the wake runs the function without a task";
        ASSERT_TRUE(lua.executeCode("callbacks_run(); for _, v in ipairs(values) do assert(v == 4) end", message, output))
            << message;

        CallbackInfo info;
        ASSERT_TRUE(callbacks->Get(2, info));
        EXPECT_EQ(info.owner, "lua");
        EXPECT_GE(info.stats.errors, 2u);
        EXPECT_NE(info.stats.lastError.find("boom"), std::string::npos) << info.stats.lastError;
        ASSERT_TRUE(callbacks->Get(1, info));
        EXPECT_EQ(info.label, "lives");
        EXPECT_EQ(info.stats.errors, 0u);
        EXPECT_EQ(info.stats.calls, info.stats.hits);

        ASSERT_TRUE(lua.executeCode("local list = callbacks(); assert(#list == 2 and list[1].label == 'lives')"
                                    " assert(callback_remove(2)) assert(not callback_remove(2))",
                                    message, output))
            << message;
        lua.stop();
    }
    EXPECT_TRUE(callbacks->List().empty()) << "the script's callbacks go with its interpreter";
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// The hook state (docs/features/script-callbacks.md "Hook state"): a chunk compiled per callback, run on the
/// emulation thread inside the access (sync) with the machine API and an instruction budget
class LuaHookHost_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    ScriptCallbackManager* _callbacks = nullptr;
    ScriptHookHostFactory _factory = nullptr;
    ttd::TimeTravelController* _controller = nullptr;

    void SetUp() override
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        for (size_t i = 0; i < sizeof(kWrites); i++)
            _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), kWrites[i]);
        _context->pMemory->DirectWriteToZ80Memory(0x9000, 5);
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = 0x8000;
        z80->sp = 0x7F00;
        z80->iy = 0x5C3A;
        z80->hl = 0x1234;
        _callbacks = _context->pDebugManager->GetScriptCallbacks();
        _factory = GetScriptHookHostFactory();
        SetScriptHookHostFactory(&LuaHookHost::Create);
    }

    void TearDown() override
    {
        if (_callbacks)
            _callbacks->RemoveAll();
        if (_controller)
            _controller->StopRecording();
        SetScriptHookHostFactory(_factory);
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    uint32_t SyncTap(const std::string& chunk, uint64_t instructions = 0, CallbackRole role = CallbackRole::View)
    {
        CallbackSpec spec;
        spec.trigger = CallbackTrigger::Tap;
        spec.tap.type = BRK_MEMORY;
        spec.tap.access = BRK_MEM_WRITE;
        spec.tap.address = 0x9000;
        spec.tap.condition = "MDT < 5";
        spec.owner = "test";
        spec.mode = CallbackMode::Sync;
        spec.chunk = chunk;
        spec.instructions = instructions;
        spec.role = role;
        // The calls are timed by the host's clock: on a loaded machine a preempted call can take over 10 ms, 10 x
        // the default budget, and suspend the hook at its first call. These tests count calls, not their time
        spec.budgetUs = 60'000'000;
        std::string error;
        const uint32_t id = _callbacks->Register(spec, error);
        EXPECT_NE(id, 0u) << error;
        return id;
    }

    CallbackInfo Info(uint32_t id)
    {
        CallbackInfo info;
        EXPECT_TRUE(_callbacks->Get(id, info));
        return info;
    }
};

TEST_F(LuaHookHost_Test, AHookReadsAndWritesTheMachineAndSharesValues)
{
    const uint32_t id = SyncTap(R"(
        local count = 0
        return function(hit)
            count = count + 1
            shared_set("count", count)
            shared_set("value", hit.value)
            shared_set("peek", peek(0x9000))
            shared_set("hl", reg("hl"))
            shared_set("same_frame", frame() == hit.frame)
            poke(0x9100, hit.value + 0x10)
        end)");
    _emulator->RunNFrames(3, false);
    const CallbackInfo info = Info(id);
    EXPECT_EQ(info.stats.errors, 0u) << info.stats.lastError;
    ASSERT_GE(info.stats.calls, 2u);
    EXPECT_EQ(_callbacks->SharedGet("count").i, static_cast<int64_t>(info.stats.calls)) << "one state for every call";
    EXPECT_EQ(_callbacks->SharedGet("value").i, 4);
    EXPECT_EQ(_callbacks->SharedGet("peek").i, 4) << "inside the access: the byte just written";
    EXPECT_EQ(_callbacks->SharedGet("hl").i, 0x1234);
    EXPECT_TRUE(_callbacks->SharedGet("same_frame").b);
    EXPECT_EQ(_context->pMemory->DirectReadFromZ80Memory(0x9100), 0x14);

    std::string error;
    CallbackSpec spec;
    spec.trigger = CallbackTrigger::GameEvent;
    spec.event = "x";
    spec.mode = CallbackMode::Frame;
    spec.chunk = "return 5";
    EXPECT_EQ(_callbacks->Register(spec, error), 0u);
    EXPECT_NE(error.find("returns its function"), std::string::npos) << error;
    spec.chunk = "return function(";
    EXPECT_EQ(_callbacks->Register(spec, error), 0u);
    EXPECT_EQ(error.rfind("hook: ", 0), 0u) << error;
}

TEST_F(LuaHookHost_Test, ARunawayHookStopsAtItsBudgetAndCannotCatchIt)
{
    const uint32_t runaway = SyncTap("return function() local n = 0 while true do n = n + 1 end end", 5000);
    const uint32_t catcher = SyncTap("return function() pcall(function() while true do end end) end");
    const uint32_t opener = SyncTap("return function() io.open('x') end");
    const uint64_t frame = _context->emulatorState.frame_counter;
    _emulator->RunNFrames(2, false);
    EXPECT_EQ(_context->emulatorState.frame_counter, frame + 2) << "the machine ran on";

    CallbackInfo info = Info(runaway);
    EXPECT_EQ(info.stats.calls, 1u);
    EXPECT_EQ(info.stats.aborted, 1u);
    EXPECT_EQ(info.state, CallbackState::Suspended);
    EXPECT_NE(info.reason.find("5000 instructions"), std::string::npos) << info.reason;
    EXPECT_NE(info.stats.lastError.find("instruction budget of 5000"), std::string::npos) << info.stats.lastError;
    info = Info(catcher);
    EXPECT_EQ(info.stats.aborted, 0u) << "no pcall in the hook state";
    EXPECT_NE(info.stats.lastError.find("pcall"), std::string::npos) << info.stats.lastError;
    info = Info(opener);
    EXPECT_NE(info.stats.lastError.find("io"), std::string::npos) << "no io library: " << info.stats.lastError;
}

TEST_F(LuaHookHost_Test, AHookDoesNotChangeTheMachineWhileTimeTravelRecords)
{
    _controller = _context->pTimeTravelController;
    ASSERT_TRUE(ttd::TTDControl(_context).Execute({"start", {}}).Ok());

    const uint32_t id = SyncTap(R"(return function(hit)
        shared_set("seen", peek(0x9000))
        poke(0x9100, 1)
    end)");
    _emulator->RunNFrames(2, true);
    const CallbackInfo info = Info(id);
    ASSERT_GE(info.stats.calls, 1u);
    EXPECT_EQ(info.stats.errors, info.stats.calls);
    EXPECT_NE(info.stats.lastError.find("time travel"), std::string::npos) << info.stats.lastError;
    EXPECT_EQ(_callbacks->SharedGet("seen").i, 4) << "reading is fine";
    EXPECT_EQ(_context->pMemory->DirectReadFromZ80Memory(0x9100), 0);
}

/// §6: a logic callback writes while TTD records; its writes land at the boundary and are an edit the replay applies
/// without running the callback again
TEST_F(LuaHookHost_Test, ALogicHookIsRecordedAndReplayedWithoutRunningIt)
{
    _controller = _context->pTimeTravelController;
    ASSERT_TRUE(ttd::TTDControl(_context).Execute({"start", {}}).Ok());

    const uint32_t id = SyncTap(R"(return function(hit)
        local n = peek(0x9100) + 1
        poke(0x9100, n)
        poke(0x9101, math.random(0, 255))
        set_reg("de", 0x4000 + n)
        shared_set("unchanged", peek(0x9100) == n - 1)
    end)", 0, CallbackRole::Logic);
    _emulator->RunNFrames(6, true);
    Z80* z80 = _context->pCore->GetZ80();
    const CallbackInfo info = Info(id);
    ASSERT_GE(info.stats.calls, 4u);
    EXPECT_EQ(info.stats.errors, 0u) << info.stats.lastError;
    EXPECT_TRUE(_callbacks->SharedGet("unchanged").b) << "the writes wait for the boundary";
    const uint8_t count = _context->pMemory->DirectReadFromZ80Memory(0x9100);
    const uint8_t random = _context->pMemory->DirectReadFromZ80Memory(0x9101);
    EXPECT_EQ(count, info.stats.calls);
    EXPECT_EQ(z80->de, 0x4000 + count);
    const ttd::TTDTimePoint end = _controller->CurrentPosition();
    _controller->StopRecording();

    ASSERT_TRUE(_controller->SeekTo({_controller->GetCheckpoint(1)->time.frame, 0}, nullptr));
    const uint8_t early = _context->pMemory->DirectReadFromZ80Memory(0x9100);
    EXPECT_LT(early, count);
    ASSERT_TRUE(_controller->SeekTo(end, nullptr));
    EXPECT_EQ(_context->pMemory->DirectReadFromZ80Memory(0x9100), count) << "the recorded writes, replayed";
    EXPECT_EQ(_context->pMemory->DirectReadFromZ80Memory(0x9101), random);
    EXPECT_EQ(z80->de, 0x4000 + count) << "and the register";
    EXPECT_EQ(Info(id).stats.calls, info.stats.calls) << "the callback does not run on replay";
}

TEST_F(LuaHookHost_Test, AHookHasNoHostRandomness)
{
    const std::string chunk = R"(return function() shared_set("r", math.random(0, 1 << 30)) end)";
    std::vector<int64_t> values;
    for (int run = 0; run < 2; run++)
    {
        LuaHookHost host(_context);
        std::string error;
        ASSERT_TRUE(host.Compile(1, chunk, error)) << error;
        const HookCallResult result = host.Call(1, CallbackHit{}, "", 100000, nullptr);
        ASSERT_TRUE(result.ok) << result.error;
        values.push_back(_callbacks->SharedGet("r").i);
    }
    EXPECT_EQ(values[0], values[1]) << "a fixed seed";
    LuaHookHost host(_context);
    std::string error;
    ASSERT_TRUE(host.Compile(1, "return function() math.randomseed() end", error)) << error;
    const HookCallResult result = host.Call(1, CallbackHit{}, "", 100000, nullptr);
    EXPECT_FALSE(result.ok) << "a reseed names its seed";
}

// A hook that keeps state: with no collection step per call (it walked the kept state each call) the garbage of its
// calls is still collected
TEST_F(LuaHookHost_Test, AStatefulHookKeepsItsStateAndItsGarbageIsCollected)
{
    LuaHookHost host(_context);
    std::string error;
    ASSERT_TRUE(host.Compile(1, R"(
        local kept = {}
        return function()
            kept[#kept + 1] = {1, 2}
            local garbage = {}
            for i = 1, 64 do garbage[i] = {i} end
            shared_set("kept", #kept)
        end)", error)) << error;
    const size_t before = host.HeapBytes();
    constexpr int kCalls = 5000;
    for (int call = 0; call < kCalls; call++)
    {
        const HookCallResult result = host.Call(1, CallbackHit{}, "", 100000, nullptr);
        ASSERT_TRUE(result.ok) << result.error;
    }
    EXPECT_EQ(_callbacks->SharedGet("kept").i, kCalls) << "one state for every call";
    // 64 tables of garbage a call: about 20 MB over the run, kept: well under 1 MB
    EXPECT_LT(host.HeapBytes() - before, size_t{4} << 20) << "the garbage was collected";
}

TEST_F(LuaHookHost_Test, OnTapTakesAChunkFromTheScript)
{
    SetScriptHookHostFactory(nullptr);  // AutomationLua::start installs it
    BoundLua lua;
    lua.start();
    lua.Bind(_emulator);
    std::string message;
    std::string output;
    ASSERT_TRUE(lua.executeCode(R"(
        shared_set("limit", 3)
        sync = on_tap({write = 0x9000, ["if"] = "MDT < 5"},
                      [[return function(hit) shared_set("seen", (shared_get("seen") or 0) + 1) end]],
                      {mode = "sync", instructions = 2000, policy = "unpaced"})
        framed = on_tap({write = 0x9000}, [[return function(hit) shared_set("framed", shared_get("limit")) end]])
        wrong, why = on_tap({write = 0x9000}, function() end, {mode = "sync"})
        print(sync, framed, wrong, why)
    )", message, output)) << message;
    EXPECT_EQ(output, "1\t2\t-1\ta function runs deferred: frame and sync take a chunk (Lua source)\n");
    _emulator->RunNFrames(2, false);
    ASSERT_TRUE(lua.executeCode(R"(
        local list = callbacks()
        assert(list[1].mode == "sync" and list[1].instructions == 2000 and list[1].policy == "unpaced", list[1].mode)
        assert(list[2].mode == "frame" and list[2].aborted == 0)
        assert(shared_get("seen") >= 1 and shared_get("framed") == 3)
        assert(callback_hooks().unpaced == false)
    )", message, output)) << message;
    lua.stop();
    EXPECT_TRUE(_callbacks->List().empty()) << "a script's hooks go with it";
}

/// The sound card CPU's hooks (gs-debugger design §8A.7): a sync hook on the card's port read hands the card the byte
/// it returns, an exec hook reads the card's registers, a card event tap sees the firmware's page switches. The
/// PENTAGON with a classic General Sound: gs105a's POST, then (the host took the reply) its mailbox poll
/// IN A,(4) at #026E, RRCA at #0270
TEST(LuaGSCardHook_Test, ACardReadHookReplacesTheByteTheCardSees)
{
    SoundCardScope sound(TestSound::GeneralSound);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    ASSERT_TRUE(FitGeneralSoundCard(context->pSoundManager, GSTypeKind::Z80));
    auto* card = dynamic_cast<SoundChip_GeneralSound*>(context->pSoundManager->getGeneralSound());
    ASSERT_NE(card, nullptr);
    ScriptCallbackManager* callbacks = context->pDebugManager->GetScriptCallbacks();

    BoundLua lua;
    lua.start();
    lua.Bind(emulator);
    std::string message;
    std::string output;
    ASSERT_TRUE(lua.executeCode(R"(
        pages = on_tap({event = "page"}, [[return function(hit)
            shared_set("pages", (shared_get("pages") or 0) + 1)
            shared_set("page_kind", hit.kind .. " " .. hit.event .. " " .. hit.cpu)
        end]], {mode = "sync"})
        poll = on_tap({port_in = 4, mask = 0xFF, cpu = "gs"}, [[return function(hit)
            shared_set("polled", hit.value)
            return 0x5A
        end]], {mode = "sync", policy = "ignore"})
        rrca = on_tap({exec = 0x0270, cpu = "gs"}, [[return function(hit)
            if shared_get("a") == nil then shared_set("a", reg("a")) end
            shared_set("pc", hit.regs.pc)
            shared_set("code", peek(0x026E))
        end]], {mode = "sync"})
        main, why = on_tap({event = "int", cpu = "main"}, function() end)
        print(pages, poll, rrca, main, why)
    )", message, output)) << message;
    // poll's policy "ignore": on a loaded host one call over the time budget would suspend it before the read at
    // #026E, and IN A,(4) would take the card's own byte
    EXPECT_EQ(output, "1\t2\t3\t-1\ta main CPU tap callback watches the machine's events (cpu_int, fdc_command, ...)\n");

    for (int i = 0; i < 200 && card->getActivityCounters().volumeLatchWrites < 4; i++)
        emulator->RunNFrames(1, false);
    emulator->RunNFrames(1, false);
    if (card->readStatus() & 0x80)
        (void)card->portDeviceInMethod(GeneralSoundCard::PORT_DATA);
    for (int i = 0; i < 10 && callbacks->SharedGet("a").kind == CallbackValue::Kind::Nil; i++)
        emulator->RunNFrames(1, false);

    for (const CallbackInfo& info : callbacks->List())
        EXPECT_EQ(info.stats.errors, 0u) << info.target << ": " << info.stats.lastError;
    EXPECT_GE(callbacks->SharedGet("pages").i, 1) << "POST maps its pages";
    EXPECT_EQ(callbacks->SharedGet("page_kind").s, "card_event page gs");
    EXPECT_EQ(callbacks->SharedGet("polled").kind, CallbackValue::Kind::Integer) << "the card read port 4";
    EXPECT_EQ(callbacks->SharedGet("a").i, 0x5A) << "IN A,(4) took the hook's byte";
    EXPECT_EQ(callbacks->SharedGet("pc").i, 0x0270) << "the card's registers in the hit";
    EXPECT_EQ(callbacks->SharedGet("code").i, 0xDB) << "peek reads the card's memory (IN A,(n))";
    const std::vector<CallbackInfo> list = callbacks->List();
    ASSERT_EQ(list.size(), 3u);
    EXPECT_EQ(list[1].cpu, DebugCpuId::GS);
    EXPECT_EQ(list[1].target, "tap in #0004 (gs CPU)");
    lua.stop();
    EXPECT_TRUE(callbacks->List().empty());
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// The sound card CPU's registers, memory, code and windows from a script (core CpuView): the CPU name last on the
/// main CPU's functions; a card CPU that is not there is a script error, the main CPU's answers stay the machine's
TEST(LuaCardCpu_Test, TheCardCpuIsTheLastArgument)
{
    SoundCardScope sound(TestSound::GeneralSound);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    ASSERT_TRUE(FitGeneralSoundCard(context->pSoundManager, GSTypeKind::Z80));
    emulator->RunNFrames(2, false);
    auto* card = dynamic_cast<SoundChip_GeneralSound*>(context->pSoundManager->getGeneralSound());
    ASSERT_NE(card, nullptr);
    Z80CpuRegisters regs{};
    ASSERT_TRUE(card->cardRegisters(regs));

    BoundLua lua;
    lua.start();
    lua.Bind(emulator);
    std::string message;
    std::string output;
    ASSERT_TRUE(lua.executeCode(R"(
        local r = get_registers("gs")
        assert(r.cpu == "gs" and r.card_time ~= nil and r.t == nil)
        assert(get_register("pc", "gs") == r.pc)
        assert(set_register("a", 0x42, "gs") and get_register("a", "gs") == 0x42)
        assert(set_register("nosuch", 1, "gs") == false)
        mem_write(0x4000, 0xA5, "gs")
        assert(mem_read(0x4000, "gs") == 0xA5)
        local code = disasm(-1, 3, "gs")
        assert(#code == 3 and code[1].address == r.pc)
        local map = memory_map("gs")
        assert(map.cpu == "gs" and #map.windows == 4 and map.windows[1].kind == "rom")
        print(r.pc)
    )", message, output)) << message;
    EXPECT_EQ(output, std::to_string(regs.pc) + "\n");
    ASSERT_TRUE(card->cardRegisters(regs));
    EXPECT_EQ(regs.af >> 8, 0x42) << "the card's A";

    EXPECT_FALSE(lua.executeCode("get_registers('ms')", message, output)) << "no MultiSound card";
    EXPECT_NE(message.find("cpu ms not available"), std::string::npos) << message;
    EXPECT_FALSE(lua.executeCode("mem_read(0, 'z81')", message, output));
    EXPECT_NE(message.find("main, gs or ms"), std::string::npos) << message;
    lua.stop();
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// Phase 3 stage 3 of the debugger model: every debugger function of the scripts that reads or writes a CPU takes
/// `cpu` last (or opts.cpu), the card CPU's own view; what only the main CPU has refuses a card with its error code
TEST(LuaCardCpu_Test, EveryCpuFunctionTakesTheCardCpu)
{
    SoundCardScope sound(TestSound::GeneralSound);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    ASSERT_TRUE(FitGeneralSoundCard(emulator->GetContext()->pSoundManager, GSTypeKind::Z80));
    emulator->RunNFrames(2, false);

    BoundLua lua;
    lua.start();
    lua.Bind(emulator);
    // Each row runs alone after the same setup: #4000.. of the card holds DE AD BE EF
    const char* setup = "mem_write_block(0x4000, {0xDE, 0xAD, 0xBE, 0xEF}, 'gs')\n";
    const struct
    {
        const char* name;
        const char* code;
    } rows[] = {
        {"block read", "local b = mem_read_block(0x4000, 4, 'gs'); assert(#b == 4 and b[1] == 0xDE and b[4] == 0xEF)"},
        {"word read / write", "assert(mem_read_word(0x4000, 'gs') == 0xADDE); mem_write_word(0x4002, 0x1234, 'gs');"
                              "assert(mem_read(0x4002, 'gs') == 0x34 and mem_read(0x4003, 'gs') == 0x12)"},
        {"hexdump", "assert(mem_hexdump(0x4000, 4, 'gs'):find('DE AD BE EF') ~= nil)"},
        {"page read", "local m = memory_map('gs'); local w = m.windows[2];"
                      "assert(page_read(w.kind, w.page, 0, 'gs') == 0xDE);"
                      "local b = page_read_block(w.kind, w.page, 1, 3, 'gs'); assert(#b == 3 and b[3] == 0xEF)"},
        {"page write refused", "local ok, e = pcall(page_write, 'ram', 0, 0, 1, 'gs');"
                               "assert(not ok and tostring(e):find('code: not_supported'), tostring(e))"},
        {"memory info", "local i = memory_info('gs'); assert(i.cpu == 'gs' and #i.windows == 4 and i.pages.ram_count > 0)"},
        {"targets", "local t = debug_targets(); assert(t.selected == 'main' and #t.targets == 3);"
                    "assert(t.targets[2].cpu == 'gs' and t.targets[2].available and t.targets[2].card == 'gs');"
                    "assert(t.targets[3].available == false)"},
        {"snapshot", "local s = debug_snapshot({cpu = 'gs', stack = 1, memory = {'cpu:0x4000:2'}});"
                     "assert(s.cpu == 'z80' and s.debug_cpu == 'gs' and s.regs.cpu == 'gs' and #s.pages == 4);"
                     "assert(s.memory[1].bytes == '\\xDE\\xAD' and s.time.card_time ~= nil)"},
        {"snapshot pchist refused", "local s, e, c = debug_snapshot({cpu = 'gs', pchist = 4});"
                                    "assert(s == nil and e:find('main CPU') and c == 'not_supported', e)"},
        {"find", "local r = mem_find('DEADBEEF', 0, 0xFFFF, 1, 4, nil, nil, 'gs');"
                 "assert(r.cpu == 'gs' and r.count == 1 and r.matches[1].address == 0x4000)"},
        {"find other space refused", "local r = mem_find('DE', 0, 0xFFFF, 1, 4, 'ram', nil, 'gs');"
                                     "assert(r.error ~= nil and r.code == 'not_supported', r.error)"},
        {"assemble", "local r = assemble('ld a,1', 0x4010, true, 'gs');"
                     "assert(r.ok and r.cpu == 'gs' and r.written and mem_read(0x4010, 'gs') == 0x3E)"},
        {"disasm_page refused", "local ok, e = pcall(disasm_page, 'ram', 0, 0, 1, 'gs');"
                                "assert(not ok and tostring(e):find('code: not_supported'), tostring(e))"},
        {"breakpoint note / group / select", "local id = bp(0x0100, {cpu = 'gs'}); assert(id);"
                                             "assert(bp_note(id, 'n', 'gs') and bp_group(id, 'g', 'gs'));"
                                             "local r = bp_select('group:g', 'disable', 'gs'); assert(r.changed == 1, r.error)"},
        {"absent card", "local ok, e = pcall(mem_read_block, 0, 1, 'ms');"
                        "assert(not ok and tostring(e):find('code: cpu_unavailable'), tostring(e))"},
        {"bad name", "local ok, e = pcall(mem_find, '00', 0, 1, 1, 1, nil, nil, 'z81');"
                     "assert(not ok and tostring(e):find('code: invalid_argument'), tostring(e))"},
    };
    for (const auto& row : rows)
    {
        std::string message;
        std::string output;
        EXPECT_TRUE(lua.executeCode(std::string(setup) + row.code, message, output)) << row.name << ": " << message;
    }
    lua.stop();
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// card_run_to (RunControl::CardRunTo) from a script: the reply as a table with ok; refusals are ok = false with the
/// reason (an unknown run, a machine that is not paused), the main CPU is a script error. The runs themselves:
/// GSCardRunTo_Test
TEST(LuaCardCpu_Test, CardRunToAnswersAsATable)
{
    SoundCardScope sound(TestSound::GeneralSound);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    ASSERT_TRUE(FitGeneralSoundCard(emulator->GetContext()->pSoundManager, GSTypeKind::Z80));

    BoundLua lua;
    lua.start();
    lua.Bind(emulator);
    std::string message;
    std::string output;
    ASSERT_TRUE(lua.executeCode(R"(
        local r = card_run_to("sideways")
        assert(r.ok == false and r.error:find("Unknown run") ~= nil, r.error)
        r = card_run_to("cycle", 100, "gs")
        assert(r.ok == false and r.error ~= nil)
        print(r.error)
    )", message, output)) << message;
    EXPECT_NE(output.find("not paused"), std::string::npos) << output;
    EXPECT_FALSE(lua.executeCode("card_run_to('int', 0, 'main')", message, output));
    EXPECT_NE(message.find("a card's"), std::string::npos) << message;
    lua.stop();
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// bp_export / bp_import (BreakpointIO): the document as a table, JSON text or a file, every CPU's breakpoints; a
/// refused entry imports nothing. The document itself: BreakpointIO_Test
TEST(LuaCardCpu_Test, BreakpointImportExportTakesTablesTextAndFiles)
{
    SoundCardScope sound(TestSound::GeneralSound);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    ASSERT_TRUE(FitGeneralSoundCard(emulator->GetContext()->pSoundManager, GSTypeKind::Z80));
    const std::string file = TestPathHelper::GetUniqueTestScratchPath("breakpoints.json");

    BoundLua lua;
    lua.start();
    lua.Bind(emulator);
    // Each row after the same setup: two breakpoints of the main CPU, one of the card's
    const std::string setup = "bp_clear(); bp_clear('gs'); bp(0x8000, {condition = 'A == 7'}); "
                              "bp_group(bp(0x9000), 'loop'); bp(0x0100, {cpu = 'gs'})\n";
    const struct
    {
        const char* name;
        std::string code;
    } rows[] = {
        {"table", "local d = bp_export(); assert(d.format == 'unreal-ng-breakpoints' and #d.breakpoints == 3);"
                  "bp_clear(); bp_clear('gs'); local r = bp_import(d); assert(r.ok and r.imported == 3, r.error);"
                  "assert(#bp_export().breakpoints == 3 and #bp_export({cpu = 'gs'}).breakpoints == 1)"},
        {"file", "local w = bp_export([[" + file + "]]); assert(w.ok and w.count == 3, w.error);"
                 "local r = bp_import([[" + file + "]], {replace = true}); assert(r.ok and r.removed == 3 and r.imported == 3, r.error)"},
        {"text and scope", "local r = bp_import('{\"format\":\"unreal-ng-breakpoints\",\"version\":1,\"breakpoints\":"
                           "[{\"cpu\":\"main\",\"type\":\"port\",\"access\":[\"in\"],\"address\":254,\"group\":\"io\"},"
                           "{\"cpu\":\"gs\",\"type\":\"memory\",\"access\":[\"exec\"],\"address\":16}]}', {cpu = 'main'});"
                           "assert(r.ok and r.imported == 1 and r.skipped == 1, r.error);"
                           "assert(#bp_export({select = 'group:io'}).breakpoints == 1)"},
        {"refused", "local r = bp_import({format = 'unreal-ng-breakpoints', version = 1, breakpoints = {"
                    "{cpu = 'main', type = 'memory', access = {'exec'}, address = 1},"
                    "{cpu = 'ms', type = 'memory', access = {'exec'}, address = 2}}});"
                    "assert(r.ok == false and r.code == 'cpu_unavailable' and r.errors[1].index == 1, r.error);"
                    "assert(#bp_export().breakpoints == 3)"},
        {"bad source", "local r = bp_import(5); assert(r.ok == false and r.code == 'invalid_argument')"},
    };
    for (const auto& row : rows)
    {
        std::string message;
        std::string output;
        EXPECT_TRUE(lua.executeCode(setup + row.code, message, output)) << row.name << ": " << message;
    }
    lua.stop();
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// Q3 (gs-debugger design §8A.7): a logic hook on the card writes the card while TTD records - the byte its read
/// sees, a poke and a register - and the track keeps them; a seek back and forward replays them without the hook, and
/// a fork from a checkpoint records its own
TEST(LuaGSCardHook_Test, ALogicCardHookIsRecordedAndReplayedWithoutRunningIt)
{
    SKIP_UNLESS_LONG();
    SoundCardScope sound(TestSound::GeneralSound);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    ASSERT_TRUE(FitGeneralSoundCard(context->pSoundManager, GSTypeKind::Z80));
    auto* card = dynamic_cast<SoundChip_GeneralSound*>(context->pSoundManager->getGeneralSound());
    ASSERT_NE(card, nullptr);
    ScriptCallbackManager* callbacks = context->pDebugManager->GetScriptCallbacks();
    // POST done and the reply taken: the firmware polls IN A,(4) at #026E
    for (int i = 0; i < 200 && card->getActivityCounters().volumeLatchWrites < 4; i++)
        emulator->RunNFrames(1, false);
    emulator->RunNFrames(1, false);
    if (card->readStatus() & 0x80)
        (void)card->portDeviceInMethod(GeneralSoundCard::PORT_DATA);

    ASSERT_EQ(card->mapCardAddress(0x6000).kind, GeneralSoundCard::CardPage::Ram) << "the hook's poke lands in RAM";

    ttd::TimeTravelController* controller = context->pTimeTravelController;
    ASSERT_NE(controller, nullptr);
    ASSERT_TRUE(ttd::TTDControl(context).Execute({"start", {}}).Ok());

    BoundLua lua;
    lua.start();
    lua.Bind(emulator);
    std::string message;
    std::string output;
    ASSERT_TRUE(lua.executeCode(R"(
        poll = on_tap({port_in = 4, mask = 0xFF, cpu = "gs"}, [[return function(hit)
            local n = (peek(0x6000) + (shared_get("step") or 1)) % 256
            poke(0x6000, n)
            set_reg("i", n)
            shared_set("unchanged", peek(0x6000) ~= n)
            return 0x5A
        end]], {mode = "sync", role = "logic", policy = "ignore"})
        rrca = on_tap({exec = 0x0270, cpu = "gs"}, [[return function(hit)
            if shared_get("a") == nil then shared_set("a", reg("a")) end
        end]], {mode = "sync", policy = "ignore"})
    )", message, output)) << message;
    // policy "ignore": on a loaded host a call over the time budget would suspend the hook within the first
    // frame, every poke would land before checkpoint 1 and the seek there would find the last count
    emulator->RunNFrames(4, true);

    for (const CallbackInfo& info : callbacks->List())
        EXPECT_EQ(info.stats.errors, 0u) << info.target << ": " << info.stats.lastError;
    const CallbackInfo poll = callbacks->List()[0];
    ASSERT_GE(poll.stats.calls, 4u);
    EXPECT_TRUE(callbacks->SharedGet("unchanged").b) << "the writes wait for the card's boundary";
    EXPECT_EQ(callbacks->SharedGet("a").i, 0x5A) << "IN A,(4) took the hook's byte";
    uint8_t count = 0;
    ASSERT_TRUE(card->peekCardMemory(0x6000, count));
    Z80CpuRegisters regs{};
    ASSERT_TRUE(card->cardRegisters(regs));
    EXPECT_EQ(regs.i, count) << "set_reg made at the same boundary";
    const ttd::TTDTimePoint end = controller->CurrentPosition();
    controller->StopRecording();

    callbacks->SharedSet("a", CallbackValue{});
    ASSERT_TRUE(controller->SeekTo({controller->GetCheckpoint(1)->time.frame, 0}, nullptr));
    uint8_t early = 0;
    ASSERT_TRUE(card->peekCardMemory(0x6000, early));
    EXPECT_NE(early, count);
    ASSERT_TRUE(controller->SeekTo(end, nullptr));
    uint8_t replayed = 0;
    ASSERT_TRUE(card->peekCardMemory(0x6000, replayed));
    EXPECT_EQ(replayed, count) << "the recorded pokes, replayed";
    Z80CpuRegisters after{};
    ASSERT_TRUE(card->cardRegisters(after));
    EXPECT_EQ(after.i, regs.i) << "and the register";
    EXPECT_EQ(after.pc, regs.pc) << "the card at the same instruction";
    EXPECT_EQ(after.af, regs.af);
    EXPECT_EQ(callbacks->List()[0].stats.calls, poll.stats.calls) << "the hook does not run on replay";
    EXPECT_EQ(context->pDebugManager->GetGSTarget()->PendingEdits(), 0u);

    // A fork: back to the checkpoint, the recording resumes there with the hook writing other bytes; the fork's track
    // keeps its own edits (the old ones after the point went with the old future)
    const ttd::TTDTimePoint from{controller->GetCheckpoint(1)->time.frame, 0};
    ASSERT_TRUE(controller->ResumeRecordingFrom(from));
    CallbackValue step;
    step.kind = CallbackValue::Kind::Integer;
    step.i = 3;
    callbacks->SharedSet("step", step);
    emulator->RunNFrames(4, true);
    for (const CallbackInfo& info : callbacks->List())
        EXPECT_EQ(info.stats.errors, 0u) << info.target << ": " << info.stats.lastError;
    uint8_t forked = 0;
    ASSERT_TRUE(card->peekCardMemory(0x6000, forked));
    EXPECT_NE(forked, count) << "the fork wrote other bytes";
    ASSERT_TRUE(card->cardRegisters(regs));
    EXPECT_EQ(regs.i, forked);
    const uint64_t forkCalls = callbacks->List()[0].stats.calls;
    EXPECT_GT(forkCalls, poll.stats.calls) << "the hook ran in the fork";
    const ttd::TTDTimePoint forkEnd = controller->CurrentPosition();
    controller->StopRecording();
    ASSERT_TRUE(controller->SeekTo(from, nullptr));
    ASSERT_TRUE(controller->SeekTo(forkEnd, nullptr));
    ASSERT_TRUE(card->peekCardMemory(0x6000, replayed));
    EXPECT_EQ(replayed, forked) << "the fork's pokes, replayed";
    ASSERT_TRUE(card->cardRegisters(after));
    EXPECT_EQ(after.i, regs.i);
    EXPECT_EQ(after.pc, regs.pc);
    EXPECT_EQ(after.af, regs.af);
    EXPECT_EQ(callbacks->List()[0].stats.calls, forkCalls) << "the hook does not run on replay";

    lua.stop();
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// The named card callbacks (gs-debugger requirements X13): gs_on_page and gs_on_dac_fetch are taps on the card's
/// events, gs_on_port_in a tap on its 8-bit port decode; a DAC fetch's hit carries its channel in hit.arg
TEST(LuaGSCardHook_Test, NamedCardCallbacksSeeTheCardsEvents)
{
    SoundCardScope sound(TestSound::GeneralSound);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    ASSERT_TRUE(FitGeneralSoundCard(context->pSoundManager, GSTypeKind::Z80));
    auto* card = dynamic_cast<SoundChip_GeneralSound*>(context->pSoundManager->getGeneralSound());
    ASSERT_NE(card, nullptr);
    ScriptCallbackManager* callbacks = context->pDebugManager->GetScriptCallbacks();

    BoundLua lua;
    lua.start();
    lua.Bind(emulator);
    std::string message;
    std::string output;
    ASSERT_TRUE(lua.executeCode(R"(
        page = gs_on_page([[return function(hit) shared_set("page", hit.event) end]], {mode = "sync"})
        dac = gs_on_dac_fetch([[return function(hit)
            if hit.arg ~= nil then shared_set("channel", hit.arg) end
            shared_set("dac", hit.event)
        end]], {mode = "sync"})
        status = gs_on_port_in(4, [[return function(hit) shared_set("status", hit.cpu) end]], {mode = "sync"})
        main, why = gs_on_int(function() end, {cpu = "main"})
        print(page, dac, status, main, why)
    )", message, output)) << message;
    EXPECT_EQ(output, "1\t2\t3\t-1\tcpu must be a card's: 'gs' or 'ms'\n");

    for (int i = 0; i < 200 && (callbacks->SharedGet("dac").kind == CallbackValue::Kind::Nil ||
                                callbacks->SharedGet("status").kind == CallbackValue::Kind::Nil);
         i++)
        emulator->RunNFrames(1, false);

    for (const CallbackInfo& info : callbacks->List())
        EXPECT_EQ(info.stats.errors, 0u) << info.target << ": " << info.stats.lastError;
    EXPECT_EQ(callbacks->SharedGet("page").s, "page");
    EXPECT_EQ(callbacks->SharedGet("dac").s, "dac_fetch") << "fetches: " << card->getActivityCounters().dacFetches;
    ASSERT_EQ(callbacks->SharedGet("channel").kind, CallbackValue::Kind::Integer) << "a DAC fetch names its channel";
    EXPECT_LT(callbacks->SharedGet("channel").i, 4);
    EXPECT_EQ(callbacks->SharedGet("status").s, "gs");
    for (const CallbackInfo& info : callbacks->List())
        EXPECT_EQ(info.cpu, DebugCpuId::GS);
    lua.stop();
    EmulatorTestHelper::CleanupEmulator(emulator);
}

// snapshot_load(path, {switch_model}) as every surface: a 128K .z80 on a 48K is refused with the machine named unless
// switch_model = true asks for the switch (a new instance: its id comes back)
TEST_F(AutomationLua_Test, SnapshotLoadSwitchesTheModelOnlyWhenAsked)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    // Every instance goes at the end, an assertion's early return included: one left registered breaks the later
    // tests of the process that count instances (WsHub_Test)
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto spectrum48 = manager->CreateEmulatorWithModel("lua-switch", "48K", LoggerLevel::LogError);
    ASSERT_TRUE(spectrum48);
    manager->SetSelectedEmulatorId(spectrum48->GetId());
    // A long-bracket Lua string: a Windows path's backslashes stay as they are
    const std::string path = TestPathHelper::GetTestDataPath("loaders/z80/libspectrum/synth-128.z80");

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode("local ok, reason = snapshot_load([[" + path + "]], {switch_model = false}); print(ok, reason)",
                                 message, output))
        << message;
    EXPECT_EQ(output.rfind("false\t", 0), 0u) << output;
    EXPECT_NE(output.find("128k"), std::string::npos) << "the machine it needs: " << output;

    output.clear();
    ASSERT_TRUE(_lua.executeCode("local ok, reason, id = snapshot_load([[" + path + "]], {switch_model = true}); print(ok, id)",
                                 message, output))
        << message;
    EXPECT_EQ(output.rfind("true\t", 0), 0u) << output;
    const std::string id = output.substr(5, output.size() - 6);
    ASSERT_NE(id, spectrum48->GetId()) << "a new instance";
    auto switched = manager->GetEmulator(id);
    ASSERT_TRUE(switched) << output;
    EXPECT_EQ(switched->GetContext()->config.mem_model, MM_SPECTRUM128);

    output.clear();
    ASSERT_TRUE(_lua.executeCode("print((snapshot_load([[" + path + "]], 'legacy')))", message, output)) << message;
    EXPECT_EQ(output, "true\n") << "a string is still the commit (on the 128K now selected)";
}

/// analysis('trace', ...) reaches analysis::Execute with the path as its positional option: without a path the
/// refusal names it, with one the refusal is the machine's (no recording to replay), with a table the same
TEST_F(AutomationLua_Test, AnalysisTraceTakesThePathAsItsPositionalOption)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto emulator = manager->CreateEmulatorWithModel("lua-trace", "48K", LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    manager->SetSelectedEmulatorId(emulator->GetId());

    // A scratch file, should a recording ever be there by default
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("lua-pass.uatr");
    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode("local r = analysis('trace'); print(r.ok, r.error)", message, output)) << message;
    EXPECT_EQ(output.rfind("false\t", 0), 0u) << output;
    EXPECT_NE(output.find("path"), std::string::npos) << output;

    output.clear();
    ASSERT_TRUE(_lua.executeCode("local r = analysis('trace', [[" + path + "]]); print(r.ok, r.error)", message, output))
        << message;
    EXPECT_EQ(output.rfind("false\t", 0), 0u) << output;
    EXPECT_NE(output.find("no recording"), std::string::npos) << "past the options: " << output;

    output.clear();
    ASSERT_TRUE(_lua.executeCode("local r = analysis('trace', {path = [[" + path + "]], from_frame = 1, to_frame = 2}); "
                                 "print(r.ok, r.error)",
                                 message, output))
        << message;
    EXPECT_NE(output.find("no recording"), std::string::npos) << output;
}

/// transfer_state{...} as every surface (StateTransferControl): the WebAPI's report as a table for a check, a transfer
/// into a new instance and a refusal; nil and the reason when there is no report
TEST_F(AutomationLua_Test, TransferStateAnswersTheReportOfEverySurface)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto source = manager->CreateEmulatorWithModelAndRAM("lua-transfer", "128k", 128, LoggerLevel::LogError);
    auto target = manager->CreateEmulatorWithModelAndRAM("lua-transfer", "PENTAGON", 128, LoggerLevel::LogError);
    ASSERT_TRUE(source && target);
    manager->SetSelectedEmulatorId(source->GetId());

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode("local r = transfer_state{to = '" + target->GetId() + "', check = true}; "
                                 "print(r.ok, r.mode, r.check, r.target_id == '" + target->GetId() + "', r.copied > 0)",
                                 message, output))
        << message;
    EXPECT_EQ(output, "true\tcross-model\ttrue\ttrue\ttrue\n");

    output.clear();
    ASSERT_TRUE(_lua.executeCode("local r = transfer_state{model = 'PENTAGON', ram_size = 512, start = false}; "
                                 "print(r.ok, r.created, r.model, r.ram_kb, r.state, #r.items > 0); print(r.target_id)",
                                 message, output))
        << message;
    EXPECT_EQ(output.rfind("true\ttrue\tPENTAGON\t512\tinitialized\ttrue\n", 0), 0u) << output;
    const std::string created = output.substr(output.find('\n') + 1, output.size() - output.find('\n') - 2);
    EXPECT_TRUE(manager->GetEmulator(created)) << "the new instance: " << created;

    output.clear();
    ASSERT_TRUE(_lua.executeCode("local r, err = transfer_state{to = 'no-such-instance'}; print(r, err)", message, output))
        << message;
    EXPECT_EQ(output, "nil\tNot Found: Target emulator 'no-such-instance' not found\n");
}

/// history(device, last, since): a read after a cursor answers the first `last` records numbered after it with their
/// seq, and next_since / missed / restarted; without since the reply has none of them
TEST_F(AutomationLua_Test, HistoryReadsAfterACursor)
{
    struct TestRecord
    {
        int value = 0;
        void ToState(StateNode& node) const { node["value"] = value; }
    };
    EmulatorManager* manager = EmulatorManager::GetInstance();
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto emulator = manager->CreateEmulatorWithModelAndRAM("lua-history", "PENTAGON", 128, LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    manager->SetSelectedEmulatorId(emulator->GetId());
    history::Registered<TestRecord> records(&emulator->GetContext()->histories, "test.dev", "things");
    std::string error;
    ASSERT_TRUE(records->Configure({ .mode = history::Mode::Ring, .limit = 4 }, error)) << error;
    for (int i = 1; i <= 6; i++)
        records->Push({ i * 10 });

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode("local r = history('test.dev', 2, 1); "
                                 "print(#r.records, r.records[1].seq, r.records[1].value, r.records[2].seq, "
                                 "r.next_since, r.missed, r.restarted)",
                                 message, output))
        << message;
    EXPECT_EQ(output, "2\t3\t30\t4\t4\t1\tfalse\n");

    output.clear();
    ASSERT_TRUE(_lua.executeCode("local r = history('test.dev', 2); print(#r.records, r.records[1].value, "
                                 "r.records[1].seq, r.next_since)",
                                 message, output))
        << message;
    EXPECT_EQ(output, "2\t50\tnil\tnil\n") << "no cursor: the newest, no numbers";
}

/// Reads of the past from Lua (PLAN #122 S1, V2): ttd_memory_series takes a ranges table of strings and of
/// {space, page, offset, length} tables; ttd_screen_at answers the screen's bytes; both as the TTDControl replies
TEST(AutomationLuaPastReads_Test, MemorySeriesAndScreenAtAnswerTheirReplies)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    // DI; loop: LD A,(#5B00); INC A; LD (#5B00),A; JR loop
    const uint8_t program[] = {0xF3, 0x3A, 0x00, 0x5B, 0x3C, 0x32, 0x00, 0x5B, 0x18, 0xF7};
    for (size_t i = 0; i < sizeof(program); i++)
        context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), program[i]);
    context->pCore->GetZ80()->pc = 0x8000;
    ttd::TTDControl control(context);
    ASSERT_TRUE(control.Execute({"start", {}}).Ok());
    emulator->RunNFrames(4, true);
    ASSERT_TRUE(control.Execute({"stop", {}}).Ok());
    {
        BoundLua lua;
        lua.start();
        lua.Bind(emulator);
        std::string message;
        std::string output;
        ASSERT_TRUE(lua.executeCode(
            "local r = ttd_memory_series{ranges = {'0x5B00:1', {space = 'ram', page = 5, offset = 0x1B00, length = 1}},\n"
            "                            format = 'values'}\n"
            "assert(r.rows and #r.rows == r.row_count and #r.rows >= 4, tostring(r.error))\n"
            "for _, row in ipairs(r.rows) do assert(row.data[1][1] == row.data[2][1]) end\n"
            "assert(r.rows[#r.rows].data[1][1] ~= r.rows[1].data[1][1])\n"
            "assert(r.moment == 'frame_start')\n"
            "local s = ttd_screen_at{frame = r.first_frame, which = 'normal', format = 'attributes', encoding = 'hex'}\n"
            "assert(s.length == 768 and #s.data == 1536 and s.shown.at_end.page == 5, tostring(s.error))\n"
            "local bad = ttd_memory_series{ranges = '0x5B00'}\n"
            "assert(bad.ok == false and bad.error:find('Invalid range'), tostring(bad.error))\n"
            "print('ok')",
            message, output))
            << message;
        EXPECT_EQ(output, "ok\n");
        lua.stop();
    }
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// Time travel on a sound card's CPU from Lua (gs-debugger design §8): ttd_card_seek / ttd_card_step /
/// ttd_card_reverse_step_over / ttd_card_step_over / ttd_card_step_out / ttd_card_run_to_cursor / ttd_card_reverse_continue /
/// ttd_card_position answer the TTDControl replies as tables
TEST(AutomationLuaCardPositions_Test, CardMovesAnswerTheirReplies)
{
    ttdtest::Bench b;
    ASSERT_TRUE(ttdtest::Build(b, ttdtest::Card::NeoGS));
    const uint64_t perFrame = ttdtest::PerFrame(b);
    ttdtest::Record(b, 3);
    const uint64_t target = b.Count() - perFrame - 100;
    {
        BoundLua lua;
        lua.start();
        lua.Bind(b.emulator);
        std::string message;
        std::string output;
        const std::string t = std::to_string(target);
        ASSERT_TRUE(lua.executeCode(
            "local r = ttd_card_seek('gs', " + t + ")\n"
            "assert(r.reached and r.status == 'ok', tostring(r.error or r.message))\n"
            "assert(r.card.instruction == " + t + " and r.card.card_position)\n"
            "local back = ttd_card_step('neogs', -5)\n"
            "assert(back.reached and back.from == " + t + " and back.card.instruction == " + t + " - 5)\n"
            "local fwd = ttd_card_step('gs')\n"
            "assert(fwd.reached and fwd.card.instruction == " + t + " - 4)\n"
            "local p = ttd_card_position('gs')\n"
            "assert(p.card_position and p.instruction == " + t + " - 4 and p.main.frame ~= nil)\n"
            "assert(#ttd_card_position() == 1)\n"
            "assert(ttd_card_position('ms') == nil)\n"
            "local over = ttd_card_reverse_step_over('gs')\n"
            "assert(over.reached and over.stepped and over.from == " + t + " - 4, tostring(over.error or over.text))\n"
            "assert(over.card.instruction == over.target and over.target < " + t + " - 4)\n"
            "assert(type(over.over_call) == 'boolean' and type(over.text) == 'string')\n"
            "assert(ttd_card_seek('gs', " + t + " - 4).reached)\n"
            "local so = ttd_card_step_over('gs')\n"
            "assert(so.reached and so.kind == 'over' and so.from == " + t + " - 4 and so.target > so.from, "
            "tostring(so.error or so.message))\n"
            "local st = ttd_card_step_out('neogs')\n"
            "assert(st.reached and st.kind == 'out' and st.from == so.target and st.target > st.from)\n"
            "local cursor = ttd_card_seek('gs', " + t + " - 3).card.pc\n"
            "assert(ttd_card_seek('gs', " + t + " - 4).reached)\n"
            "local to = ttd_card_run_to_cursor('gs', cursor)\n"
            "assert(to.reached and to.hit and to.kind == 'to' and to.cursor == cursor and to.target == " + t + " - 3, "
            "tostring(to.error or to.message))\n"
            "local miss = ttd_card_run_to_cursor('gs', 0x5000, 1)\n"
            "assert(miss.reached == false and miss.status == 'no_hit' and miss.hit == false, tostring(miss.status))\n"
            "assert(ttd_card_seek('gs', " + t + " - 4).reached)\n"
            "local none = ttd_card_reverse_continue('gs', 3)\n"
            "assert(none.ok == false and none.status == 'no_breakpoints', tostring(none.status))\n"
            "local bad = ttd_card_seek('zz', 1)\n"
            "assert(bad.ok == false and bad.error:find('Unknown cpu'))\n"
            "local early = ttd_card_seek('gs', 0)\n"
            "assert(early.reached == false and early.status == 'at_start')\n"
            "print('ok')",
            message, output))
            << message;
        EXPECT_EQ(output, "ok\n");
        lua.stop();
    }
}

/// plan_run / plan_validate (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): a Lua table runs as a
/// plan, the report comes back as a table; an invalid plan answers ok false with the error
TEST_F(AutomationLua_Test, PlanRunTakesATableAndAnswersTheReport)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto emulator = manager->CreateEmulatorWithModelAndRAM("lua-plan", "PENTAGON", 128, LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    manager->SetSelectedEmulatorId(emulator->GetId());

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode(
        "local r = plan_run({version = 1, steps = {"
        "  {op = 'write', addr = '$9000', hex = '2A'},"
        "  {op = 'let', name = 'v', value = {addr = '$9000'}},"
        "  {op = 'expect', left = {saved = 'v'}, right = 42}}}); "
        "print(r.ok, r.completed_steps, r.observations[1].value)",
        message, output))
        << message;
    EXPECT_EQ(output, "true\t3\t42\n");

    output.clear();
    ASSERT_TRUE(_lua.executeCode("local r = plan_validate('{\"steps\": [{\"op\": \"fly\"}]}'); print(r.ok, r.error)",
                                 message, output))
        << message;
    EXPECT_EQ(output.rfind("false\tplan steps[0]: unknown op 'fly'", 0), 0u) << output;
}

/// invariants(op, opts) (docs/emulator/analysis/invariants.md): the rule document as a Lua table, list, violations,
/// and a refusal as ok false with the error
TEST_F(AutomationLua_Test, InvariantsTakeATableDocument)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto emulator = manager->CreateEmulatorWithModelAndRAM("lua-invariants", "PENTAGON", 128, LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    manager->SetSelectedEmulatorId(emulator->GetId());

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode(
        "local r = invariants('load', {version = 1, rules = {{name = 'code', kind = 'readonly', ranges = {'$8000-$80FF'}}}}); "
        "print(r.armed, #r.rules, r.rules[1].name); "
        "local v = invariants('violations', {since = 0}); print(v.next, v.violations.total); "
        "local bad = invariants('load', {rules = '{\"rules\": []}'}); print(bad.ok, bad.error ~= nil); "
        "print(invariants('clear').armed)",
        message, output))
        << message;
    EXPECT_EQ(output, "true\t1\tcode\n0\t0\nfalse\ttrue\nfalse\n");
}

/// peephole(op, opts) (docs/emulator/analysis/peephole.md): start with a table of options, the report as a table, a
/// refusal as ok false with the error
TEST_F(AutomationLua_Test, PeepholeTakesATableOfOptions)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto emulator = manager->CreateEmulatorWithModelAndRAM("lua-peephole", "PENTAGON", 128, LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    manager->SetSelectedEmulatorId(emulator->GetId());

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode(
        "local s = peephole('start', {max_sites = 1024, profile = 'speed'}); print(s.active, s.max_sites, s.profile); "
        "local r = peephole('report', {top = 5}); print(r.total_findings, #r.findings); "
        "local bad = peephole('report', {top = 0}); print(bad.ok, bad.error); "
        "print(peephole('stop').active)",
        message, output))
        << message;
    EXPECT_EQ(output, "true\t1024\tspeed\n0\t0\nfalse\ttop must be 1..1000\nfalse\n");
}

/// irq(op, opts) (docs/emulator/analysis/interrupts.md): start with the configuration as a table, the status as a
/// table, a refusal as ok false with the error
TEST_F(AutomationLua_Test, IrqTakesTheConfigurationAsATable)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    struct RemoveAll
    {
        EmulatorManager* manager;
        ~RemoveAll()
        {
            for (const auto& emulatorId : manager->GetEmulatorIds())
                manager->RemoveEmulator(emulatorId);
        }
    } removeAll{manager};
    auto emulator = manager->CreateEmulatorWithModelAndRAM("lua-irq", "PENTAGON", 128, LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    manager->SetSelectedEmulatorId(emulator->GetId());

    std::string message;
    std::string output;
    ASSERT_TRUE(_lua.executeCode(
        "local s = irq('start', {version = 1, events = {'missed', 'late'}, max_events = 8, "
        "guards = {{name = 'g', at = '$9000'}}}); "
        "print(s.capture.active, s.capture.max_events, s.capture.guards[1].where, s.tracking); "
        "local bad = irq('report', {top = 0}); print(bad.ok, bad.error); "
        "print(irq('stop').capture.active)",
        message, output))
        << message;
    EXPECT_EQ(output, "true\t8\t$9000\tula\nfalse\ttop must be 1..1000\nfalse\n");
}
