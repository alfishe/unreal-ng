#include <benchmark/benchmark.h>

#include <string>

#include "base/featuremanager.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/invariants/invariants.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/mainloop.h"
#include "emulator/memory/memory.h"

/// What live invariants cost a whole frame (docs/emulator/analysis/invariants.md, "Cost"): a 48K idling in BASIC,
/// one frame per iteration through MainLoop::RunFramePublic(), debug mode off (the taps' fast memory paths):
///   off            no rule: nothing armed
///   quiet          readonly $8000-$80FF: a tap the BASIC idle loop never writes (the tapped page's filter only)
///   stack          readonly $FF00-$FFFF (record): the stack, a violation on every push (records up to the default
///                  1000, then counted)
///   stack_watch    the same range as a counting user write watchpoint (stop false, no record): the equal user tool
namespace
{
enum class Mode
{
    Off,
    Quiet,
    Stack,
    StackWatch
};

void RunInvariantsFrame(benchmark::State& state, Mode mode)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator = manager->CreateEmulatorWithModel("bench-invariants", "48K", LoggerLevel::LogNone);
    if (!emulator)
    {
        state.SkipWithError("emulator creation failed");
        return;
    }
    EmulatorContext* context = emulator->GetContext();
    MainLoopCUT* mainLoop = context ? reinterpret_cast<MainLoopCUT*>(context->pMainLoop) : nullptr;
    if (!mainLoop || !context->pDebugManager || !context->pDebugManager->GetInvariants())
    {
        state.SkipWithError("main loop or invariants unavailable");
        manager->RemoveEmulator(emulator->GetUUID());
        return;
    }
    context->pFeatureManager->setFeature(Features::kScreenHQ, false);
    context->pFeatureManager->setFeature(Features::kSoundHQ, false);
    context->pMemory->UpdateFeatureCache();
    for (int i = 0; i < 150; i++)
        mainLoop->RunFramePublic();

    std::string error;
    if (mode == Mode::Quiet || mode == Mode::Stack)
    {
        invariants::RuleSet set;
        const char* text = mode == Mode::Quiet
                               ? R"({"rules": [{"kind": "readonly", "ranges": ["$8000-$80FF"]}]})"
                               : R"({"rules": [{"kind": "readonly", "ranges": ["$FF00-$FFFF"]}]})";
        if (!invariants::ParseRules(text, set, error) || !context->pDebugManager->GetInvariants()->Load(set, error))
        {
            state.SkipWithError(error.c_str());
            manager->RemoveEmulator(emulator->GetUUID());
            return;
        }
    }
    if (mode == Mode::StackWatch)
    {
        BreakpointSpec spec;
        spec.type = BRK_MEMORY;
        spec.access = BRK_MEM_WRITE;
        spec.address = 0xFF00;
        spec.hasEnd = true;
        spec.addressEnd = 0xFFFF;
        spec.stop = false;
        spec.hitLog = 0;
        if (emulator->GetBreakpointManager()->AddBreakpoint(spec, error) == BRK_INVALID)
        {
            state.SkipWithError(error.c_str());
            manager->RemoveEmulator(emulator->GetUUID());
            return;
        }
    }
    for (int i = 0; i < 5; i++)
        mainLoop->RunFramePublic();

    for (auto _ : state)
        mainLoop->RunFramePublic();

    state.SetItemsProcessed(state.iterations());
    manager->RemoveEmulator(emulator->GetUUID());
}
}  // namespace

static void BM_InvariantsFrame_Off(benchmark::State& state) { RunInvariantsFrame(state, Mode::Off); }
static void BM_InvariantsFrame_Quiet(benchmark::State& state) { RunInvariantsFrame(state, Mode::Quiet); }
static void BM_InvariantsFrame_Stack(benchmark::State& state) { RunInvariantsFrame(state, Mode::Stack); }
static void BM_InvariantsFrame_StackWatch(benchmark::State& state) { RunInvariantsFrame(state, Mode::StackWatch); }

BENCHMARK(BM_InvariantsFrame_Off)->Iterations(600)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_InvariantsFrame_Quiet)->Iterations(600)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_InvariantsFrame_Stack)->Iterations(600)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_InvariantsFrame_StackWatch)->Iterations(600)->Unit(benchmark::kMicrosecond);
