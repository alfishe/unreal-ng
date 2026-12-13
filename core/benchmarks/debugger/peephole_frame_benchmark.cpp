#include <benchmark/benchmark.h>

#include <memory>
#include <string>

#include "base/featuremanager.h"
#include "debugger/analyzers/peephole/peepholecontrol.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/mainloop.h"
#include "emulator/memory/memory.h"
#include "loaders/benchmark_path_helper.h"

/// What the peephole analyzer (docs/emulator/analysis/peephole.md) costs a whole frame, one frame per iteration
/// through MainLoop::RunFramePublic(): off (no step subscriber) and on (a diagnostic mode: measured, not gated).
/// BM_PeepholeFrame_48K: a 48K idling in BASIC (the ROM's key scan, an interrupt a frame)
/// BM_PeepholeFrame_Dizzy: a game, Dizzy X on a Pentagon (testdata/loaders/sna), standing in its first room
///   /0  off
///   /1  on
namespace
{
void RunPeepholeFrame(benchmark::State& state, const char* model, const char* snapshot)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator = manager->CreateEmulatorWithModel("bench-peephole", model, LoggerLevel::LogNone);
    if (!emulator)
    {
        state.SkipWithError("emulator creation failed");
        return;
    }
    EmulatorContext* context = emulator->GetContext();
    MainLoopCUT* mainLoop = context ? reinterpret_cast<MainLoopCUT*>(context->pMainLoop) : nullptr;
    if (!mainLoop)
    {
        state.SkipWithError("main loop unavailable");
        manager->RemoveEmulator(emulator->GetUUID());
        return;
    }
    context->pFeatureManager->setFeature(Features::kScreenHQ, false);
    context->pFeatureManager->setFeature(Features::kSoundHQ, false);
    context->pMemory->UpdateFeatureCache();
    for (int i = 0; i < 150; i++)
        mainLoop->RunFramePublic();
    if (snapshot != nullptr && !emulator->LoadSnapshot(BenchmarkPathHelper::RequireTestDataFile(snapshot)))
    {
        state.SkipWithError("snapshot load failed");
        manager->RemoveEmulator(emulator->GetUUID());
        return;
    }

    const int mode = static_cast<int>(state.range(0));
    if (mode > 0)
    {
        const peephole::Reply reply = peephole::Execute(*emulator, "start", {});
        if (!reply.Ok())
        {
            state.SkipWithError(("peephole start failed: " + reply.message).c_str());
            manager->RemoveEmulator(emulator->GetUUID());
            return;
        }
    }
    for (int i = 0; i < 5; i++)
        mainLoop->RunFramePublic();

    for (auto _ : state)
        mainLoop->RunFramePublic();

    state.SetItemsProcessed(state.iterations());
    state.SetLabel(std::string(model) + (mode == 0 ? " peephole off" : " peephole on"));
    if (mode > 0)
        (void)peephole::Execute(*emulator, "stop", {});
    manager->RemoveEmulator(emulator->GetUUID());
}
}  // namespace

static void BM_PeepholeFrame_48K(benchmark::State& state)
{
    RunPeepholeFrame(state, "48K", nullptr);
}

static void BM_PeepholeFrame_Dizzy(benchmark::State& state)
{
    RunPeepholeFrame(state, "PENTAGON", "loaders/sna/Dizzy X.sna");
}

BENCHMARK(BM_PeepholeFrame_48K)->Arg(0)->Arg(1)->Iterations(600)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_PeepholeFrame_Dizzy)->Arg(0)->Arg(1)->Iterations(600)->Unit(benchmark::kMicrosecond);
