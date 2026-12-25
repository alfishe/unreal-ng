#include "stdafx.h"
#include "debugger/pchistory/pchistory.h"
#include "debugger/asm/sync/asmsyncservice.h"
#include "debugger/callbacks/scriptcallbacks.h"
#include "3rdparty/message-center/messagecenter.h"
#include "debugger/targets/gscardtarget.h"
#include "emulator/emulator.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "emulator/slots/card.h"
#include "emulator/slots/slotmanager.h"

#include "debugmanager.h"
#include "debugger/disassembler/z80disasm.h"
#include "debugger/analyzers/analyzermanager.h"
#include "debugger/analyzers/audiocapture/audiocaptureanalyzer.h"
#include "debugger/analyzers/basic-lang/commandtyper.h"
#include "debugger/analyzers/basic-lang/editormonitor.h"
#include "debugger/analyzers/aylog/ayloganalyzer.h"
#include "debugger/analyzers/coverage/coverageanalyzer.h"
#include "debugger/analyzers/peephole/peepholeanalyzer.h"
#include "debugger/analyzers/profile/profileanalyzer.h"
#include "debugger/analyzers/dss/dssanalyzer.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "debugger/analyzers/nedoos/nedoosanalyzer.h"
#include "debugger/analyzers/trdos/trdosanalyzer.h"
#include "debugger/joystick/debugjoystickmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "debugger/mouse/debugmousemanager.h"
#include "debugger/timeline/twintimeline.h"
#include "debugger/watch/framewatch.h"
#include "debugger/markup/memorymarkup.h"
#include "debugger/interrupts/intdiagnostics.h"
#include "debugger/waits/pollmonitor.h"
#include "debugger/invariants/invariants.h"
#include "emulator/sound/chips/gs/generalsoundcard.h"

/// region <Constructors / Destructors>

DebugManager::DebugManager(EmulatorContext* context)
{
    _context = context;
    _logger = _context->pModuleLogger;

    // Create all child components first
    _breakpoints = new BreakpointManager(_context);
    _labels = new LabelManager(_context);
    _listing = new ListingParser(_context);
    _analyzerManager = std::make_unique<AnalyzerManager>(_context);
    _pcHistory = std::make_unique<PcHistory>(_context);
    _asmSync = std::make_unique<AsmSyncService>(_context);
    _scriptCallbacks = std::make_unique<ScriptCallbackManager>(_context);
    _frameWatches = std::make_unique<framewatch::Manager>(_context);
    _timeline = std::make_unique<timeline::Timeline>(_context);
    _markup = std::make_unique<markup::MemoryMarkup>(_context);
    _invariants = std::make_unique<invariants::Engine>(_context);
    _intDiagnostics = std::make_unique<interrupts::IntDiagnostics>(_context);
    _pollMonitor = std::make_unique<PollMonitor>();
    _gsTarget = std::make_unique<GSCardTarget>(_context);
    _msTarget = std::make_unique<GSCardTarget>(_context, DebugCpuId::MultiSoundGS, [context]() -> GeneralSoundCard* {
        SlotManager* slots = context->pSlotManager;
        if (slots == nullptr)
            return nullptr;
        for (const std::unique_ptr<ICard>& card : slots->Cards())
            if (GeneralSoundCard* gs = card->DebugGeneralSound())
                return gs;
        return nullptr;
    });
    // The cards built with the machine are its first state, not a change: the slot cards come before this manager
    _targetsMask = TargetsMask();
    
    // Keyboard injection manager for automation
    _keyboardManager = new DebugKeyboardManager(_context);
    _mouseManager = new DebugMouseManager(_context);
    _joystickManager = new DebugJoystickManager(_context);
    _commandTyper = std::make_unique<CommandTyper>(_context);
    
    // Initialize AnalyzerManager after all components are created
    // Pass 'this' because _context->pDebugManager isn't set yet
    _analyzerManager->init(this);
    
    // Register built-in analyzers
    _analyzerManager->registerAnalyzer("trdos", std::make_unique<TRDOSAnalyzer>(_context));
    _analyzerManager->registerAnalyzer("coverage", std::make_unique<CoverageAnalyzer>());
    _analyzerManager->registerAnalyzer(ProfileAnalyzer::kId, std::make_unique<ProfileAnalyzer>(_context));
    _analyzerManager->registerAnalyzer(peephole::PeepholeAnalyzer::kId, std::make_unique<peephole::PeepholeAnalyzer>(_context));
    _analyzerManager->registerAnalyzer("aylog", std::make_unique<AYLogAnalyzer>(_context));
    _analyzerManager->registerAnalyzer("audiocapture", std::make_unique<AudioCaptureAnalyzer>(_context));
    _analyzerManager->registerAnalyzer("nedoos", std::make_unique<NedoOsAnalyzer>(_context));
    _analyzerManager->registerAnalyzer("dss", std::make_unique<DssAnalyzer>(_context));
    _analyzerManager->registerAnalyzer(SectionTimerAnalyzer::kId, std::make_unique<SectionTimerAnalyzer>(_context));

    // Editor control points for verified command input (input-verification.md)
    auto editorMonitor = std::make_unique<EditorMonitor>(_context);
    _editorMonitor = editorMonitor.get();
    _analyzerManager->registerAnalyzer(EditorMonitor::ANALYZER_ID, std::move(editorMonitor));

    _disassembler = std::make_unique<Z80Disassembler>(_context);
    _disassembler->SetLogger(_context->pModuleLogger);
}

BreakpointManager* DebugManager::GetBreakpointsManager(DebugCpuId cpu)
{
    if (IsCardCpu(cpu))
    {
        GSCardTarget* target = GetCardTarget(cpu);
        return target ? target->GetBreakpointManager() : nullptr;
    }
    return _breakpoints;
}

LabelManager* DebugManager::GetLabelManager(DebugCpuId cpu)
{
    if (IsCardCpu(cpu))
    {
        GSCardTarget* target = GetCardTarget(cpu);
        return target ? target->GetLabelManager() : nullptr;
    }
    return GetLabelManager();
}

GSCardTarget* DebugManager::GetCardTarget(DebugCpuId cpu)
{
    switch (cpu)
    {
        case DebugCpuId::GS:
            return _gsTarget.get();
        case DebugCpuId::MultiSoundGS:
            return _msTarget.get();
        default:
            return nullptr;
    }
}

bool DebugManager::ParseCpuName(const std::string& name, DebugCpuId& out)
{
    if (name.empty() || name == "main" || name == "z80")
        out = DebugCpuId::Main;
    else if (name == "gs" || name == "neogs")
        out = DebugCpuId::GS;
    else if (name == "ms" || name == "multisound")
        out = DebugCpuId::MultiSoundGS;
    else
        return false;
    return true;
}

void DebugManager::OnGeneralSoundCardCreated()
{
    if (_gsTarget)
        _gsTarget->OnCardCreated();
    PublishTargetsIfChanged();
}

void DebugManager::ApplyCardSymbolBundles()
{
    for (GSCardTarget* target : {_gsTarget.get(), _msTarget.get()})
    {
        if (target)
            target->ApplySymbolBundles();
    }
}

void DebugManager::OnSlotCardsChanged()
{
    if (_msTarget)
        _msTarget->OnCardCreated();
    PublishTargetsIfChanged();
}

std::vector<std::pair<std::string, bool>> DebugManager::DebugTargets() const
{
    return {{DebugCpuName(DebugCpuId::Main), true},
            {DebugCpuName(DebugCpuId::GS), _gsTarget && _gsTarget->Available()},
            {DebugCpuName(DebugCpuId::MultiSoundGS), _msTarget && _msTarget->Available()}};
}

void DebugManager::UpdateCardTight()
{
    if (_shuttingDown || !_context || !_context->pFeatureManager)
        return;
    _context->pFeatureManager->setCardTightHold(CardTight(_gsTarget.get()) || CardTight(_msTarget.get()));
}

bool DebugManager::CardTight(const GSCardTarget* target) const
{
    if (!target)
        return false;
    // Leaving a card's run for a move in time (Emulator::LeaveCardRun): the next main instruction start ends it
    if (_context && _context->pEmulator && _context->pEmulator->LeavingCardRun() && target->Available())
        return true;
    return target->WantsTight() || (_directRun.load(std::memory_order_acquire) && SelectedCpu() == target->Id());
}

void DebugManager::SelectCpu(DebugCpuId cpu)
{
    if (_selectedCpu.exchange(static_cast<uint8_t>(cpu), std::memory_order_acq_rel) != static_cast<uint8_t>(cpu))
        UpdateCardTight();
}

void DebugManager::OnDirectRun(bool running)
{
    // The run's last instruction ended: the analyzers close what they keep pending (the CPU profile books it and a
    // frame end it crossed, instead of at the next run's first instruction)
    if (!running && _analyzerManager)
        _analyzerManager->dispatchRunStop();
    if (SelectedCpu() == DebugCpuId::Main)
    {
        _directRun.store(running, std::memory_order_release);
        return;
    }
    // The run's last instruction start caught the card up to that instruction: up to its end now, where the main CPU
    // stands while paused
    if (!running)
        CatchUpCards();
    _directRun.store(running, std::memory_order_release);
    UpdateCardTight();
}

void DebugManager::CatchUpCards()
{
    if (_catchingUp)
        return;
    _catchingUp = true;
    for (GSCardTarget* target : {_gsTarget.get(), _msTarget.get()})
    {
        if (!target || !CardTight(target) || target->ParkedInside())
            continue;
        if (GeneralSoundCard* card = target->Card())
            card->catchUpToHost();
    }
    _catchingUp = false;
    // Leaving a card's run for a move in time (Emulator::LeaveCardRun): this main instruction start is out of it
    if (Emulator* emulator = _context ? _context->pEmulator : nullptr; emulator && emulator->LeavingCardRun()) [[unlikely]]
        emulator->NoteMainBoundaryAfterCardRun();
}

int DebugManager::TargetsMask() const
{
    return (_gsTarget && _gsTarget->Available() ? 1 : 0) | (_msTarget && _msTarget->Available() ? 2 : 0);
}

void DebugManager::PublishTargetsIfChanged()
{
    const int mask = TargetsMask();
    if (_targetsMask.exchange(mask) == mask || !_context || !_context->pEmulator)
        return;
    auto* payload = new DebugTargetsChangedPayload(_context->pEmulator->GetId());
    payload->targets = DebugTargets();
    MessageCenter::DefaultMessageCenter().Post(NC_DEBUG_TARGETS_CHANGED, payload, true);
}

DebugManager::~DebugManager()
{
    // AnalyzerManager::~AnalyzerManager() deactivates every analyzer, which releases their
    // breakpoints through BreakpointManager - so it must go before _breakpoints is deleted
    // (as a unique_ptr member it would otherwise be destroyed after this body has run).
    _asmSync.reset();   // its worker publishes into _labels: stopped first
    _scriptCallbacks.reset();  // its taps go before the breakpoints
    _invariants.reset();       // so do the invariants' taps
    _intDiagnostics.reset();   // out of the CPU (the core outlives this manager)
    if (_context && _context->pPollMonitor == _pollMonitor.get())
        _context->pPollMonitor = nullptr;  // the sources stop reporting (the core outlives this manager)
    _pollMonitor.reset();
    _frameWatches.reset();
    _timeline.reset();
    _shuttingDown = true;      // the targets' breakpoints going away leave the features as they are
    _msTarget.reset();
    _gsTarget.reset();         // its hooks leave the card (the sound manager outlives this one)
    _commandTyper.reset();
    _analyzerManager.reset();
    _editorMonitor = nullptr;

    if (_keyboardManager)
    {
        delete _keyboardManager;
        _keyboardManager = nullptr;
    }

    if (_mouseManager)
    {
        delete _mouseManager;
        _mouseManager = nullptr;
    }

    if (_joystickManager)
    {
        delete _joystickManager;
        _joystickManager = nullptr;
    }
    
    if (_labels)
    {
        delete _labels;
        _labels = nullptr;
    }

    if (_listing)
    {
        delete _listing;
        _listing = nullptr;
    }

    if (_breakpoints)
    {
        delete _breakpoints;
        _breakpoints = nullptr;
    }

    _context = nullptr;
}

/// endregion </Constructors / Destructors>

/// region <Properties>

BreakpointManager* DebugManager::GetBreakpointsManager()
{
    return _breakpoints;
}

LabelManager* DebugManager::GetLabelManager()
{
    return _labels;
}

ListingParser* DebugManager::GetListingParser()
{
    return _listing;
}

std::unique_ptr<Z80Disassembler>& DebugManager::GetDisassembler()
{
    return _disassembler;
}

DebugKeyboardManager* DebugManager::GetKeyboardManager()
{
    return _keyboardManager;
}

DebugMouseManager* DebugManager::GetMouseManager()
{
    return _mouseManager;
}

DebugJoystickManager* DebugManager::GetJoystickManager()
{
    return _joystickManager;
}

/// endregion </Properties>

/// region <Breakpoint management>

void DebugManager::AddBreakpoint(BreakpointTypeEnum type, uint16_t address)
{
    (void)type;
    (void)address;
}

void DebugManager::RemoveBreakpoint(BreakpointTypeEnum type, uint16_t address)
{
    (void)type;
    (void)address;
}

void DebugManager::RemoveAllBreakpoints()
{

}

void DebugManager::DisableBreakpoint(BreakpointTypeEnum type, uint16_t address)
{
    (void)type;
    (void)address;
}

void DebugManager::EnableBreakpoint(BreakpointTypeEnum type, uint16_t address)
{
    (void)type;
    (void)address;
}

/// endregion </Breakpoint management>

/// region <State management>

/// endregion </State management>

/// region <Peripheral management>

/// endregion </Peripheral management>