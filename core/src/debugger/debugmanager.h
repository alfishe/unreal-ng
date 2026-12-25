#pragma once
#include "stdafx.h"

#include "common/modulelogger.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/disassembler/z80disasm.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/listing/listingparser.h"
#include "debugger/targets/debugcpuid.h"
#include "debugger/analyzers/analyzermanager.h"
#include "emulator/emulatorcontext.h"
#include <atomic>
#include <map>
#include <utility>
#include <vector>

namespace framewatch { class Manager; }
namespace timeline { class Timeline; }
namespace markup { class MemoryMarkup; }
namespace invariants { class Engine; }
namespace interrupts { class IntDiagnostics; }

class DebugManager
{
    /// region <ModuleLogger definitions for Module/Submodule>
protected:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_DEBUGGER;
    const uint16_t _SUBMODULE = PlatformDebuggerSubmodulesEnum::SUBMODULE_DEBUG_GENERIC;
    ModuleLogger* _logger = nullptr;
    /// endregion </ModuleLogger definitions for Module/Submodule>

    /// region <Fields>
protected:
    EmulatorContext* _context = nullptr;
    BreakpointManager* _breakpoints = nullptr;
    LabelManager* _labels = nullptr;
    ListingParser* _listing = nullptr;
    std::unique_ptr<Z80Disassembler> _disassembler = nullptr;
    std::unique_ptr<AnalyzerManager> _analyzerManager = nullptr;
    
    // Keyboard injection manager for automation/debugging
    class DebugKeyboardManager* _keyboardManager = nullptr;

    // Kempston Mouse injection funnel (automation, host input, TTD journal)
    class DebugMouseManager* _mouseManager = nullptr;

    // Kempston joystick injection funnel (automation, TTD journal)
    class DebugJoystickManager* _joystickManager = nullptr;

    // ROM editor control points for verified command input (input-verification.md)
    // Registered with (and owned by) the AnalyzerManager
    class EditorMonitor* _editorMonitor = nullptr;
    std::unique_ptr<class CommandTyper> _commandTyper;
    std::unique_ptr<class PcHistory> _pcHistory;
    std::unique_ptr<class AsmSyncService> _asmSync;
    std::unique_ptr<class ScriptCallbackManager> _scriptCallbacks;
    std::unique_ptr<framewatch::Manager> _frameWatches;
    std::unique_ptr<timeline::Timeline> _timeline;
    std::unique_ptr<markup::MemoryMarkup> _markup;
    std::unique_ptr<invariants::Engine> _invariants;  ///< live invariants (invariants.h): taps only while loaded
    std::unique_ptr<interrupts::IntDiagnostics> _intDiagnostics;  ///< frame INT event capture (intdiagnostics.h): in the CPU only while started
    std::unique_ptr<class PollMonitor> _pollMonitor;  ///< wait accounting (pollmonitor.h): in the context only while on
    // The card CPU in the General Sound slot (gs-debugger design §3.2): its breakpoints and hooks
    std::unique_ptr<class GSCardTarget> _gsTarget;
    // The General Sound of a MultiSound slot card (the `ms` CPU)
    std::unique_ptr<class GSCardTarget> _msTarget;
    std::atomic<int> _targetsMask{0};  ///< the card CPUs there at creation or the last NC_DEBUG_TARGETS_CHANGED
    /// Posts NC_DEBUG_TARGETS_CHANGED when the card CPUs there differ from the last post
    int TargetsMask() const;  ///< bit 0: gs, bit 1: ms
    void PublishTargetsIfChanged();
    bool _catchingUp = false;      ///< CatchUpCards is running (the emulation thread only): no nested catch-up
    std::atomic<uint8_t> _selectedCpu{static_cast<uint8_t>(DebugCpuId::Main)};  ///< SelectCpu
    std::atomic<bool> _directRun{false};  ///< OnDirectRun: the paused machine's main CPU runs on a control thread
    /// The card runs tight: debugged with a stop, or selected during a direct run
    bool CardTight(const GSCardTarget* target) const;
    bool _shuttingDown = false;    ///< the destructor: the targets going away do not switch tight mode
    /// endregion </Fields>

    /// region <Constructors / Destructors>
public:
    DebugManager() = delete;        // Disable default constructor. C++ 11 feature
    DebugManager(EmulatorContext* context);
    virtual ~DebugManager();

    /// endregion </Constructors / Destructors>

    /// region <Properties>

    BreakpointManager* GetBreakpointsManager();
    LabelManager* GetLabelManager();
    ListingParser* GetListingParser();
    std::unique_ptr<Z80Disassembler>& GetDisassembler();
    /// Inline: Z80::RunInstructionStartHooks asks it at every instruction (the CPU-step subscribers)
    AnalyzerManager* GetAnalyzerManager() { return _analyzerManager.get(); }
    DebugKeyboardManager* GetKeyboardManager();
    DebugMouseManager* GetMouseManager();
    DebugJoystickManager* GetJoystickManager();
    EditorMonitor* GetEditorMonitor() { return _editorMonitor; }
    CommandTyper* GetCommandTyper() { return _commandTyper.get(); }
    /// The PC history ring (pchistory.h): off until a debugger arms it
    PcHistory* GetPcHistory() { return _pcHistory.get(); }
    /// The asm-synchronizer's watch (debugger/asm/sync/asmsyncservice.h): no thread until a watch starts
    AsmSyncService* GetAsmSyncService() { return _asmSync.get(); }
    /// Script callbacks (debugger/callbacks/scriptcallbacks.h)
    ScriptCallbackManager* GetScriptCallbacks() { return _scriptCallbacks.get(); }
    /// Armed frame watches (debugger/watch/framewatch.h): checked at every frame end while any is armed
    framewatch::Manager* GetFrameWatches() { return _frameWatches.get(); }
    /// The twin timeline's leases and density (debugger/timeline/twintimeline.h): sampled at every frame end while
    /// a client holds a lease
    timeline::Timeline* GetTimeline() { return _timeline.get(); }
    /// What the main CPU's memory holds, layered (debugger/markup/memorymarkup.h): regions, entries, comments
    markup::MemoryMarkup* GetMemoryMarkup() { return _markup.get(); }
    invariants::Engine* GetInvariants() { return _invariants.get(); }
    interrupts::IntDiagnostics* GetIntDiagnostics() { return _intDiagnostics.get(); }
    /// The wait accounting (debugger/waits/pollmonitor.h, waits::Execute)
    PollMonitor* GetPollMonitor() { return _pollMonitor.get(); }
    /// The General Sound slot's card CPU (exists for the machine's lifetime; Available() while a card with a CPU is
    /// fitted)
    GSCardTarget* GetGSTarget() { return _gsTarget.get(); }
    /// A card CPU's target (gs, ms); nullptr for the main CPU
    GSCardTarget* GetCardTarget(DebugCpuId cpu);
    /// The breakpoints of a CPU: the main CPU's (GetBreakpointsManager), or a card's
    BreakpointManager* GetBreakpointsManager(DebugCpuId cpu);
    /// The labels of a CPU: the main CPU's (GetLabelManager), or a card's own store
    LabelManager* GetLabelManager(DebugCpuId cpu);
    /// The CPU of a surface name ("main", "gs", "ms"; "neogs" names the GS slot, "multisound" the MultiSound's GS);
    /// false for an unknown name
    static bool ParseCpuName(const std::string& name, DebugCpuId& out);
    /// The General Sound slot's card was created or replaced (SoundManager): the card hooks follow it
    void OnGeneralSoundCardCreated();
    /// The slot cards were built or released (SlotManager): the MultiSound GS's hooks follow its card
    void OnSlotCardsChanged();
    /// The firmware symbols of the cards the machine was built with (Emulator::Init: those cards were made before this
    /// manager, so OnGeneralSoundCardCreated / OnSlotCardsChanged never ran for them)
    void ApplyCardSymbolBundles();
    /// Tight mode on while any card CPU is debugged with a stop (GSCardTarget::WantsTight) or is the selected CPU
    /// during a direct run, off when none is: the main CPU catches the card up at every instruction start
    /// (FeatureManager::setCardTightHold). Called from a target's changes (breakpoint demand, step armed or
    /// cancelled), the selection and the direct run's edges, never from inside the card's run
    void UpdateCardTight();
    /// Tight mode, at a main CPU instruction start: each card in tight mode runs up to the main CPU's time (where a
    /// breakpoint or step of the card parks the machine). Not while a card is parked inside its own run
    void CatchUpCards();
    /// The CPU a front-end shows (gs-debugger design §5.2, the third trigger): a card selected there follows the main
    /// CPU's steps of a paused machine in tight mode, so its state is the one at the main CPU's moment. One per
    /// machine, the last front-end's choice; it costs nothing while the machine runs
    void SelectCpu(DebugCpuId cpu);
    DebugCpuId SelectedCpu() const { return static_cast<DebugCpuId>(_selectedCpu.load(std::memory_order_acquire)); }
    /// A direct run (Emulator::DirectStepScope: a step, steps, a run of T or frames of the paused machine) starts or
    /// ends, on its thread with the CPU held
    void OnDirectRun(bool running);
    /// CatchUpCards is running: the main CPU stands at an instruction start, the previous instruction finished
    bool CatchingUp() const { return _catchingUp; }
    /// Every CPU a debugger can name (main, gs, ms) and whether it is there now
    std::vector<std::pair<std::string, bool>> DebugTargets() const;

    /// endregion </Properties>

    /// region <CPU registers>
    /// endregion <CPU registers>

    /// region <Memory access>
    /// endregion </Memory access>x

    /// region <Breakpoint management>
public:
    void AddBreakpoint(BreakpointTypeEnum type, uint16_t address);
    void RemoveBreakpoint(BreakpointTypeEnum type, uint16_t address);
    void RemoveAllBreakpoints();

    void DisableBreakpoint(BreakpointTypeEnum type, uint16_t address);
    void EnableBreakpoint(BreakpointTypeEnum type, uint16_t address);

    /// endregion </Breakpoint management>
};
