#include <benchmark/benchmark.h>

#include <memory>
#include <string>

#include "base/featuremanager.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/mainloop.h"
#include "emulator/memory/memory.h"

/// What the section timer (docs/emulator/design/debugger/breakpoints-and-traces.md §10) costs a whole frame, one frame
/// per iteration through MainLoop::RunFramePublic(), on a Pentagon running a tight loop: LD B,64 / DJNZ / NOP / JR
/// (850 T a turn, about 84 turns a frame) under an IM 2 interrupt a frame.
///   /0  the feature off (nothing armed)
///   /1  on, one address section Work=#8001:#8005 (84 passes a frame: the worst case of a section inside an inner loop)
///   /2  on, Work and a period section Turn=#8001: (two passes per turn)
///   /3  as /1, but each frame a direct run that skips breakpoints (Emulator::RunNFrames): the taps-only walk
///       (BreakpointManager::HandlePCTaps), the path a test plan's tap stops
namespace
{
void RunSectionTimerFrame(benchmark::State& state)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator = manager->CreateEmulatorWithModel("bench-sectiontimer", "PENTAGON",
                                                                          LoggerLevel::LogNone);
    if (!emulator)
    {
        state.SkipWithError("emulator creation failed");
        return;
    }
    EmulatorContext* context = emulator->GetContext();
    MainLoopCUT* mainLoop = context ? reinterpret_cast<MainLoopCUT*>(context->pMainLoop) : nullptr;
    SectionTimerAnalyzer* timer = context ? SectionTimerAnalyzer::Find(context) : nullptr;
    if (!mainLoop || !timer)
    {
        state.SkipWithError("main loop or section timer unavailable");
        manager->RemoveEmulator(emulator->GetUUID());
        return;
    }
    context->pFeatureManager->setFeature(Features::kScreenHQ, false);
    context->pFeatureManager->setFeature(Features::kSoundHQ, false);
    context->pMemory->UpdateFeatureCache();
    for (int i = 0; i < 150; i++)
        mainLoop->RunFramePublic();

    Memory* memory = context->pMemory;
    const uint8_t loop[] = {0xFB, 0x06, 0x40, 0x10, 0xFE, 0x00, 0x18, 0xF9};
    for (size_t i = 0; i < sizeof(loop); i++)
        memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), loop[i]);
    const uint8_t handler[] = {0xFB, 0xED, 0x4D};  // EI : RETI at #A0A0
    for (size_t i = 0; i < sizeof(handler); i++)
        memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0xA0A0 + i), handler[i]);
    for (uint32_t a = 0x9000; a <= 0x9100; a++)
        memory->DirectWriteToZ80Memory(static_cast<uint16_t>(a), 0xA0);
    Z80* z80 = context->pCore->GetZ80();
    z80->pc = 0x8000;
    z80->sp = 0xBF00;
    z80->i = 0x90;
    z80->im = 2;
    z80->halted = 0;

    const int mode = static_cast<int>(state.range(0));
    if (mode > 0)
    {
        context->pFeatureManager->setFeature(Features::kSectionTimer, true);
        SectionTimerAnalyzer::Spec spec;
        spec.sections = {"Work=#8001:#8005"};
        if (mode == 2)
            spec.sections.push_back("Turn=#8001:");
        spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
        std::string error;
        if (!timer->Start(spec, error))
        {
            state.SkipWithError(error.c_str());
            manager->RemoveEmulator(emulator->GetUUID());
            return;
        }
    }

    if (mode == 3)
        for (auto _ : state)
            emulator->RunNFrames(1);
    else
        for (auto _ : state)
            mainLoop->RunFramePublic();

    // No read of the results here: an instruction count of the process (perf stat) would include the read
    if (mode > 0)
        timer->Stop();
    state.SetLabel(mode == 0   ? "timer off"
                   : mode == 1 ? "Work section"
                   : mode == 2 ? "Work + period Turn"
                               : "Work section, direct run");
    state.SetItemsProcessed(state.iterations());
    manager->RemoveEmulator(emulator->GetUUID());
}
}  // namespace

static void BM_SectionTimerFrame_Pentagon(benchmark::State& state) { RunSectionTimerFrame(state); }
BENCHMARK(BM_SectionTimerFrame_Pentagon)->Arg(0)->Arg(1)->Arg(2)->Arg(3)->Iterations(1000)->Unit(benchmark::kMicrosecond);
