#include "portdecoder.h"

#include <algorithm>
#include <cassert>

#include "base/featuremanager.h"
#include "common/collectionhelper.h"
#include "common/modulelogger.h"
#include "common/stringhelper.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/targets/gscardtarget.h"  // GSReportHostEvent (border_change)
#include "debugger/waits/pollmonitor.h"
#include "debugger/ttd/timetravelcontroller.h"  // Phase 4 — RecordIoWrite hot-path call
#include "emulator/cpu/core.h"
#include "emulator/emulator.h"
#include "emulator/io/joystick/joystick.h"
#include "emulator/io/mouse/mouse.h"
#include "emulator/io/rtc/ds12887.h"
#include "emulator/memory/memoryaccesstracker.h"
#include "emulator/notifications.h"
#include "emulator/ports/models/portdecoder_atm3.h"
#include "emulator/ports/models/portdecoder_atm450.h"
#include "emulator/ports/models/portdecoder_atm710.h"
#include "emulator/ports/models/portdecoder_p2666.h"
#include "emulator/ports/models/portdecoder_pentagon128.h"
#include "emulator/ports/models/portdecoder_pentagon512.h"
#include "emulator/ports/models/portdecoder_pentagon1024.h"
#include "emulator/ports/models/portdecoder_profi.h"
#include "emulator/ports/models/portdecoder_scorpion256.h"
#include "emulator/ports/models/portdecoder_scorpiongmx.h"
#include "emulator/ports/models/portdecoder_spectrum128.h"
#include "emulator/ports/models/portdecoder_spectrum3.h"
#include "emulator/ports/models/portdecoder_spectrum48.h"
#include "emulator/ports/models/portdecoder_sprinter.h"
#include "emulator/sound/chips/iturbosounddevice.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/ports/models/portdecoder_next.h"
#include "emulator/ports/models/portdecoder_tsconf.h"
#include "emulator/sound/beeper.h"
#include "emulator/sound/covox.h"
#include "stdafx.h"
#include "emulator/io/tape/tape.h"

const char* FrontPanelSwitchName(FrontPanelSwitch sw)
{
    switch (sw)
    {
        case FrontPanelSwitch::Turbo: return "turbo";
        case FrontPanelSwitch::Cpm: return "cpm";
    }
    return nullptr;
}

bool ParseFrontPanelSwitch(const std::string& name, FrontPanelSwitch& out)
{
    if (name == "turbo")
    {
        out = FrontPanelSwitch::Turbo;
        return true;
    }
    if (name == "cpm")
    {
        out = FrontPanelSwitch::Cpm;
        return true;
    }
    return false;
}

/// region <Constructors / Destructors>
PortDecoder::PortDecoder(EmulatorContext* context) : _ide(context)
{
    _context = context;

    _state = &context->emulatorState;
    _keyboard = context->pKeyboard;
    _mouse = context->pMouse;
    _memory = context->pMemory;
    _screen = context->pScreen;
    _tape = context->pTape;
    _soundManager = context->pSoundManager;
    _logger = context->pModuleLogger;
}

/// region <IDE board>

IdeAdapter::Gate PortDecoder::IdeGate()
{
    IdeAdapter::Gate gate;
    gate.dosPorts = _state && (_state->flags & CF_TRDOS);
    return gate;
}

bool PortDecoder::TryIdePortIn(uint16_t port, uint16_t pc, uint8_t& result)
{
    if (!_ide.Active() || !_ide.In(port, IdeGate(), result))
        return false;
    _lastPortDecoded = true;
    PortDecodeDisposition disp;
    disp.decodedPort = port;
    disp.wasDecoded = true;
    disp.wasHandledInline = true;
    disp.device = PortDeviceId::Ide;
    OnPortInComplete(port, result, pc, disp);
    return true;
}

bool PortDecoder::TryIdePortOut(uint16_t port, uint8_t value, uint16_t pc)
{
    if (!_ide.Active() || !_ide.Out(port, IdeGate(), value))
        return false;
    PortDecodeDisposition disp;
    disp.decodedPort = port;
    disp.wasDecoded = true;
    disp.wasHandledInline = true;
    disp.device = PortDeviceId::Ide;
    OnPortOutComplete(port, value, pc, disp);
    return true;
}

/// endregion </IDE board>

PortDecoder::~PortDecoder()
{
    _peripheralClaims.Clear();
    _peripheralClaims.Build();
    _fullDecodeClaims.Clear();
    _fullDecodeClaims.Build();
}
/// endregion </Constructors / Destructors>

/// region <Static methods>

bool PortDecoder::IsModelSupported(MEM_MODEL model)
{
    // Mirrors the switch in GetPortDecoderForModel: true == factory returns
    // a decoder, false == factory throws std::logic_error. Keep both in sync
    // (see the note in portdecoder.h).
    switch (model)
    {
        case MM_SPECTRUM48:
        case MM_PENTAGON:
        case MM_SPECTRUM128:
        case MM_PLUS2:
        case MM_PLUS2A:
        case MM_PLUS3:
        case MM_PROFI:
        case MM_PROFI3:
        case MM_SCORP:
        case MM_PROFSCORP:
        case MM_GMX:
        case MM_ATM450:
        case MM_ATM710:
        case MM_ATM3:
        case MM_TSL:
        case MM_SPRINTER:
        case MM_NEXT:
        case MM_P2666:
            return true;
        default:
            return false;
    }
}

PortDecoder* PortDecoder::GetPortDecoderForModel(MEM_MODEL model, EmulatorContext* context)
{
    PortDecoder* result = nullptr;
    CONFIG& config = context->config;
    uint32_t ramSize = config.ramsize;

    switch (model)
    {
        case MM_SPECTRUM48:
            result = new PortDecoder_Spectrum48(context);
            break;
        case MM_PENTAGON:
            if (ramSize >= 1024)
            {
                // Pentagon 1024K: port #EFF7 for 6-bit bank selection (64 pages)
                result = new PortDecoder_Pentagon1024(context);
            }
            else if (ramSize >= 512)
            {
                // Pentagon 512K: extended bank bits [6:7] of 7FFD (32 pages)
                result = new PortDecoder_Pentagon512(context);
            }
            else
            {
                // Pentagon 128K: standard 3-bit bank selection (8 pages)
                result = new PortDecoder_Pentagon128(context);
            }
            break;
        case MM_SPECTRUM128:
        case MM_PLUS2:
            result = new PortDecoder_Spectrum128(context);
            break;
        case MM_PLUS3:
        case MM_PLUS2A:
            // The +2A is the +3 without the floppy controller (Core creates the uPD765 for MM_PLUS3 only)
            result = new PortDecoder_Spectrum3(context);
            break;
        case MM_PROFI:
        case MM_PROFI3:
            // One decoder for both boards; what differs is ProfiBoard::For(model)
            result = new PortDecoder_Profi(context);
            break;
        case MM_SCORP:
        case MM_PROFSCORP:
            // ProfROM variant shares the decoder: it branches on
            // mem_model == MM_PROFSCORP for the #7EFD window latch arm
            result = new PortDecoder_Scorpion256(context);
            break;
        case MM_GMX:
            // The GMX card's register file on top of the host Scorpion decode
            result = new PortDecoder_ScorpionGMX(context);
            break;
        case MM_ATM450:
            result = new PortDecoder_ATM450(context);
            break;
        case MM_ATM710:
            result = new PortDecoder_ATM710(context);
            break;
        case MM_ATM3:
            result = new PortDecoder_ATM3(context);
            break;
        case MM_TSL:
            result = new PortDecoder_TSConf(context);
            break;
        case MM_SPRINTER:
            result = new PortDecoder_Sprinter(context);
            break;
        case MM_NEXT:
            result = new PortDecoder_Next(context);
            break;
        case MM_P2666:
            result = new PortDecoderP2666(context);
            break;
        default:
            // Static method - no _logger member, so MLOGERROR is not available here.
            // Route through the context's module logger with the same gating.
            if (context && context->pModuleLogger)
                context->pModuleLogger->Error(PlatformModulesEnum::MODULE_IO,
                                              PlatformIOSubmodulesEnum::SUBMODULE_IO_GENERIC,
                                              "PortDecoder::GetPortDecoderForModel - Unknown model: %d", model);
            throw std::logic_error(
                StringHelper::Format("PortDecoder::GetPortDecoderForModel - unknown model %d", model));
            break;
    }

    return result;
}

/// endregion </Static methods>

uint16_t PortDecoder::IoPc() const
{
    Z80* z80 = (_context && _context->pCore) ? _context->pCore->GetZ80() : nullptr;
    return z80 ? z80->m1_pc : 0;
}

void PortDecoder::BindRtc(Ds12887& chip)
{
    chip.SetEmulatedClock([this]() { return EmulatedMicroseconds(); });
    chip.SetSessionWall([this]() { return SessionWallMicros(); });
    _rtcChip = &chip;
}

int64_t PortDecoder::SessionWallMicros() const
{
    const int64_t wall = _context->ttdSessionWallMicros;
    if (wall == INT64_MIN)
        return wall;
    return wall + static_cast<int64_t>(EmulatedMicroseconds() - _context->ttdSessionEmulatedMicros);
}

uint64_t PortDecoder::EmulatedMicroseconds() const
{
    if (!_context)
        return 0;

    // The base T-states run since power-on (t_states: every closed frame,
    // restored with the chipset) plus the position in this frame, at the
    // CPU's rate - the frame's duration over its length. A frame's length
    // may change (the Sprinter's 320 / 312 lines) but not the rate, so the
    // time never goes back; frame x the current duration did (Phase 3, Step 5)
    const CONFIG& config = _context->config;
    const EmulatorState& state = _context->emulatorState;
    const uint64_t units = state.ttd_clock_units ? state.ttd_clock_units : 1;
    const uint64_t frameSpan = static_cast<uint64_t>(config.frame) * units;
    if (!frameSpan)
        return 0;
    const Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    const uint64_t now = state.t_states * units + (z80 ? state.TtdTInFrame(z80->t) : 0);
    // now x duration / span, exactly and without overflow: whole spans, then the rest
    const uint64_t duration = config.frame_duration_us;
    return (now / frameSpan) * duration + (now % frameSpan) * duration / frameSpan;
}

/// region <Interface methods>

uint8_t PortDecoder::DecodePortIn(uint16_t addr, [[maybe_unused]] uint16_t pc)
{
    uint8_t result = 0xFF;

    /// region <Port In breakpoint logic>

    if (_context->pDebugManager != nullptr)
    {
        Emulator& emulator = *_context->pEmulator;
        BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();

        uint16_t breakpointID = brk.HandlePortIn(addr);
        if (breakpointID != BRK_INVALID)
        {
            // Pause and park, or during a direct run end it after this instruction
            emulator.OnBreakpointHit(breakpointID, addr, BreakpointHitKind::PortIn);
        }
    }

    /// endregion </Port In breakpoint logic>

    // NOTE: Hardware I/O is handled by subclass via PeripheralPortIn().
    // This base implementation is for legacy compatibility only.
    // Subclasses should call OnPortInComplete() after performing I/O.
    result = PeripheralPortIn(addr);

    // Track port read access
    if (_memory && _memory->_memoryAccessTracker && _context->pCore && _context->pCore->GetZ80())
    {
        uint16_t callerAddress = _context->pCore->GetZ80()->m1_pc;
        _memory->_memoryAccessTracker->TrackPortRead(addr, result, callerAddress);
    }

    // Port trace: this legacy path bypasses OnPortInComplete, so a Ghost-Byte double
    // read through it would otherwise be invisible. Record with viaLegacyBasePath
    // so both reads of a ghost pair are visible and distinguishable (use case 4.1)
    if (_portTraceFeatureCache.load(std::memory_order_relaxed)) [[unlikely]]
    {
        PortDecodeDisposition disp;
        disp.decodedPort = addr;  // Legacy path performs no decoding: identity
        disp.decodeRuleIndex = PortTraceRule::kNoTable;
        disp.wasDecoded = _lastPortDecoded;
        disp.viaLegacyBasePath = true;
        RecordPortTrace(/*isOut=*/false, addr, result, pc, disp);
    }

    return result;
}

/// Called by subclasses AFTER hardware read completes.
/// Handles breakpoints, tracking, port trace capture, and future analyzer notifications.
void PortDecoder::OnPortInComplete(uint16_t port, uint8_t result, [[maybe_unused]] uint16_t pc,
                                   const PortDecodeDisposition& disp)
{
    // 1. Breakpoint handling
    if (_context->pDebugManager != nullptr)
    {
        Emulator& emulator = *_context->pEmulator;
        BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();

        uint16_t breakpointID = brk.HandlePortIn(port);
        if (breakpointID != BRK_INVALID)
        {
            // Pause and park, or during a direct run end it after this instruction
            emulator.OnBreakpointHit(breakpointID, port, BreakpointHitKind::PortIn);
        }
    }

    // 2. Port access tracking (caller PC is provided by the CPU: m1_pc of the IN instruction)
    if (_memory && _memory->_memoryAccessTracker)
    {
        _memory->_memoryAccessTracker->TrackPortRead(port, result, pc);
    }

    // 3. Port trace capture (runtime feature "porttrace"; single cached-bool test when off)
    if (_portTraceFeatureCache.load(std::memory_order_relaxed)) [[unlikely]]
    {
        RecordPortTrace(/*isOut=*/false, port, result, pc, disp);
    }

    // 4. The port histories of the registry's devices (one count test while they are off) and the device access watch
    if (_portHistories.AnyOn()) [[unlikely]]
        _portHistories.Record(port, result, false, _state && (_state->flags & CF_TRDOS), pc);
    if (_accessWatch.On()) [[unlikely]]
        _accessWatch.Record(port, result, false, _state && (_state->flags & CF_TRDOS), pc);

    // 5. The wait accounting's user ports (one pointer test while it is off)
    if (PollMonitor* polls = _context->pPollMonitor) [[unlikely]]
        if (polls->WatchesPort(port))
            ReportPollRead(*_context, PollSource::Port, port, result, pc);
}

void PortDecoder::DecodePortOut(uint16_t addr, [[maybe_unused]] uint8_t value, [[maybe_unused]] uint16_t pc)
{
    /// region <Port Out breakpoint logic>

    if (_context->pDebugManager != nullptr)
    {
        Emulator& emulator = *_context->pEmulator;
        BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();

        uint16_t breakpointID = brk.HandlePortOut(addr, value);
        if (breakpointID != BRK_INVALID)
        {
            // Pause and park, or during a direct run end it after this instruction
            emulator.OnBreakpointHit(breakpointID, addr, BreakpointHitKind::PortOut);
        }
    }

    /// endregion </Port Out breakpoint logic>

    // NOTE: Hardware I/O is handled by subclass via PeripheralPortOut().
    // This base implementation is for legacy compatibility only.
    // Subclasses should call OnPortOutComplete() after performing I/O.
    PeripheralPortOut(addr, value);

    // Track port write access
    if (_memory && _memory->_memoryAccessTracker && _context->pCore && _context->pCore->GetZ80())
    {
        uint16_t callerAddress = _context->pCore->GetZ80()->m1_pc;
        _memory->_memoryAccessTracker->TrackPortWrite(addr, value, callerAddress);
    }

    // Port trace: legacy path bypasses OnPortOutComplete — see DecodePortIn note
    if (_portTraceFeatureCache.load(std::memory_order_relaxed)) [[unlikely]]
    {
        PortDecodeDisposition disp;
        disp.decodedPort = addr;  // Legacy path performs no decoding: identity
        disp.decodeRuleIndex = PortTraceRule::kNoTable;
        disp.viaLegacyBasePath = true;
        RecordPortTrace(/*isOut=*/true, addr, value, pc, disp);
    }
}

/// Called by subclasses AFTER hardware write completes.
/// Handles breakpoints, tracking, port trace capture, and future analyzer notifications.
void PortDecoder::OnPortOutComplete(uint16_t port, uint8_t value, [[maybe_unused]] uint16_t pc,
                                    const PortDecodeDisposition& disp)
{
    if (_portHistories.AnyOn()) [[unlikely]]
        _portHistories.Record(port, value, true, _state && (_state->flags & CF_TRDOS), pc);
    if (_accessWatch.On()) [[unlikely]]
        _accessWatch.Record(port, value, true, _state && (_state->flags & CF_TRDOS), pc);

    // 1. Breakpoint handling
    if (_context->pDebugManager != nullptr)
    {
        Emulator& emulator = *_context->pEmulator;
        BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();

        uint16_t breakpointID = brk.HandlePortOut(port, value);
        if (breakpointID != BRK_INVALID)
        {
            // Pause and park, or during a direct run end it after this instruction
            emulator.OnBreakpointHit(breakpointID, port, BreakpointHitKind::PortOut);
        }
    }

    // 2. Port access tracking (caller PC is provided by the CPU: m1_pc of the OUT instruction)
    if (_memory && _memory->_memoryAccessTracker)
    {
        _memory->_memoryAccessTracker->TrackPortWrite(port, value, pc);
    }

    // 3. Phase 4 — IO write journal (TDD §9.3) + access probe (§9.2).
    // OnPortOutComplete is the single common path called by ALL subclass
    // DecodePortOut overrides after the hardware write completes.
    if (_context->ttdWriteSink != nullptr)
    {
        _context->ttdWriteSink->RecordIoWrite(port, value, pc);
    }
    if (_context->ttdProbe.IsArmed())
    {
        if (_context->ttdProbe.Matches(port, ttd::TTDAccessType::Io, value, pc))
        {
            const auto& st = _context->emulatorState;
            // TTD time units (B4); 32-bit - a frame is longer than 65535 T-states
            const uint32_t tin = _context->pCore ? st.TtdTInFrame(_context->pCore->GetZ80()->t) : 0;
            const ttd::TTDTimePoint tp{st.frame_counter, tin};
            // A port has no RAM page; the journal path reports the same.
            _context->ttdProbe.RecordHit(tp, port, pc, value, ttd::kPhysPageNone,
                                          ttd::TTDAccessType::Io);
        }
    }

    // 4. Port trace capture (runtime feature "porttrace"; single cached-bool test when off)
    if (_portTraceFeatureCache.load(std::memory_order_relaxed)) [[unlikely]]
    {
        RecordPortTrace(/*isOut=*/true, port, value, pc, disp);
    }
}

void PortDecoder::OnPortWriteWithoutBusCycle(uint16_t port, uint8_t value, uint16_t pc)
{
    if (_context->pDebugManager != nullptr)
    {
        BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();
        uint16_t breakpointID = brk.HandlePortOut(port, value);
        if (breakpointID != BRK_INVALID)
            _context->pEmulator->OnBreakpointHit(breakpointID, port, BreakpointHitKind::PortOut);
    }

    if (_memory && _memory->_memoryAccessTracker)
        _memory->_memoryAccessTracker->TrackPortWrite(port, value, pc);

    if (_portTraceFeatureCache.load(std::memory_order_relaxed)) [[unlikely]]
    {
        PortDecodeDisposition disp;
        disp.decodedPort = port;
        disp.decodeRuleIndex = PortTraceRule::kNoBusCycle;
        disp.wasDecoded = true;
        RecordPortTrace(/*isOut=*/true, port, value, pc, disp);
    }
}

void PortDecoder::BuildAccessObservers()
{
    const bool watching = _accessWatch.On();
    _claimIndex.Build(_context);
    _portHistories.Build(_context, _claimIndex);
    _accessWatch.Build(_context, _claimIndex);
    if (watching)
        _accessWatch.Start();
}

/// region <Port trace (runtime feature "porttrace")>

/// Re-read the porttrace feature flag and instantiate/release the recorder.
/// Called from FeatureManager::onFeatureChanged (control path, never the hot path).
void PortDecoder::UpdateFeatureCache()
{
    FeatureManager* fm = _context ? _context->pFeatureManager : nullptr;
    bool enabled = fm && fm->isEnabled(Features::kPortTrace);

    // Feature changes arrive on several threads (UI, WebAPI, CLI, scripts), and
    // every change of any feature lands here: serialize the lifecycle
    std::lock_guard<std::mutex> lock(_portTraceLifecycleMutex);

    if (enabled && !_portTrace)
    {
        // First switch-on: instantiate the recorder lazily (buffer memory is
        // allocated only now, never while the feature has never been on)
        _portTrace = std::make_unique<PortDiagnosticRecorder>();
    }
    if (enabled && !_portTraceFeatureCache.load(std::memory_order_relaxed))
    {
        _activitySummaryResetPending.store(true, std::memory_order_relaxed);
    }
    else if (!enabled && _portTrace && _portTraceFeatureCache.load(std::memory_order_relaxed))
    {
        // Switch-off: stop capture and free the buffer memory. The recorder
        // object stays - other threads may hold a pointer to it
        _portTrace->releaseBuffer();
    }

    // Release: a thread that sees the flag set also sees the recorder
    _portTraceFeatureCache.store(enabled, std::memory_order_release);

    // The continuous device access watch: applied by the watch at the next frame boundary
    _accessWatch.SetContinuous(fm && fm->isEnabled(Features::kDeviceAccess));

    UpdateModelFeatureCache();
}

/// Build and push exactly one PortTraceEvent per Z80 I/O operation.
/// Only reached when the porttrace feature is on (_portTraceFeatureCache).
void PortDecoder::RecordPortTrace(bool isOut, uint16_t rawPort, uint8_t value, uint16_t pc,
                                  const PortDecodeDisposition& disp)
{
    uint32_t frame = static_cast<uint32_t>(_state->frame_counter);

    // Frame-scoped counters update even without an active capture session
    if (_activitySummaryResetPending.load(std::memory_order_relaxed) &&
        _activitySummaryResetPending.exchange(false, std::memory_order_relaxed))
        _activitySummary.reset(frame);
    _activitySummary.onEvent(frame, isOut, disp);

    if (!_portTraceFeatureCache.load(std::memory_order_acquire) || !_portTrace || !_portTrace->isCapturing())
        return;

    PortTraceEvent event;

    // Absolute T-state: frame_counter * tStatesPerFrame + t-in-frame.
    // pCore may be absent in unit-test contexts — degrade to frame-start timestamp.
    uint32_t tInFrame = (_context->pCore != nullptr) ? _context->pCore->GetZ80()->t : 0;
    event.timestamp = _state->frame_counter * static_cast<uint64_t>(_context->config.frame) + tInFrame;
    event.frameNumber = frame;
    event.rawPort = rawPort;
    event.decodedPort = disp.decodedPort;
    event.pc = pc;
    event.value = value;
    event.decodeRuleIndex = disp.decodeRuleIndex;
    event.internalCode = disp.internalCode;
    event.deviceId = disp.device != PortDeviceId::None ? disp.device
                                                        : PortDiagnosticRecorder::ResolveDeviceId(disp.decodedPort);

    // Scorpion border latch: an OUT the gating arm steered away from the
    // (off-bus) FDC system port drives the border color — reattribute so
    // traces do not blame the FDC for border writes
    if (isOut && disp.wasHandledInline && disp.wasBeta128Gated)
        event.deviceId = PortDeviceId::Border_FF;

    // Full-decode claim override cycles belong to the claiming card, not to
    // "unmapped" - without this the MoonSound traffic the low-byte observer
    // serviced is invisible in traces (attribution pitfall from the
    // moonsound_2.trd diagnosis)
    if (disp.wasFullDecodeClaimed)
        event.deviceId = PortDeviceId::FullDecodeClaim;

    bool hadHandler = (disp.decodedPort != 0x0000) && _peripheralClaims.IsClaimed(disp.decodedPort);

    uint8_t flags = 0;
    if (isOut)
        flags |= PortTraceFlags::kDirectionOut;
    if (disp.wasDecoded)
        flags |= PortTraceFlags::kWasDecoded;
    if (hadHandler)
        flags |= PortTraceFlags::kHadHandler;
    if (disp.wasBeta128Gated)
        flags |= PortTraceFlags::kBeta128Gated;
    if (disp.wasHandledInline)
        flags |= PortTraceFlags::kHandledInline;
    if (_state->flags & CF_TRDOS)
        flags |= PortTraceFlags::kCfTrdosActive;
    if (disp.viaLegacyBasePath)
        flags |= PortTraceFlags::kViaLegacyBasePath;
    if (disp.wasFullDecodeClaimed)
        flags |= PortTraceFlags::kFullDecodeClaimed;
    event.flags = flags;

    _portTrace->record(event);
}

bool PortDecoder::IsDosLeavingBank(uint8_t bank) const
{
    return _memory != nullptr && _memory->GetMemoryBankMode(bank) == MemoryBankModeEnum::BANK_RAM;
}

PortTraceSessionInfo PortDecoder::getPortTraceSessionInfo() const
{
    PortTraceSessionInfo info;

    if (_context)
    {
        info.emulatorId = _context->emulatorId.toString();
        info.tStatesPerFrame = _context->config.frame;

        switch (_context->config.mem_model)
        {
            case MM_PENTAGON:
                // One model id for every Pentagon RAM size; the extended ones decode more ports (#EFF7)
                info.modelName = _context->config.ramsize >= 1024 ? "Pentagon1024"
                                 : _context->config.ramsize >= 512 ? "Pentagon512"
                                                                   : "Pentagon";
                break;
            case MM_SPECTRUM48:  info.modelName = "Spectrum48"; break;
            case MM_SPECTRUM128: info.modelName = "Spectrum128"; break;
            case MM_NEXT:        info.modelName = "Next"; break;
            case MM_PLUS3:       info.modelName = "SpectrumPlus3"; break;
            case MM_PLUS2:       info.modelName = "SpectrumPlus2"; break;
            case MM_PLUS2A:      info.modelName = "SpectrumPlus2A"; break;
            case MM_PROFI:       info.modelName = "Profi"; break;
            case MM_PROFI3:      info.modelName = "Profi3"; break;
            case MM_SCORP:       info.modelName = "Scorpion256"; break;
            case MM_PROFSCORP:   info.modelName = "Scorpion256Prof"; break;
            case MM_GMX:         info.modelName = "ScorpionGMX"; break;
            case MM_ATM450:      info.modelName = "ATM450"; break;
            case MM_ATM710:      info.modelName = "ATM710"; break;
            case MM_ATM3:        info.modelName = "ZXEvoBaseConf"; break;
            case MM_P2666:       info.modelName = "Pentagon2666LE"; break;
            default:             info.modelName = "Unknown"; break;
        }
    }

    info.decodeRules = getPortTraceDecodeRules();
    info.codes = GetPortTraceCodeTable();

    return info;
}

/// endregion </Port trace>

/// region <Port map introspection (GET /ports, P1-5)>

std::vector<PortMapEntry> PortDecoder::getPortMapEntries() const
{
    std::vector<PortMapEntry> entries;

    if (!_context)
        return entries;

    const MEM_MODEL model = _context->config.mem_model;
    const bool scorpion = IsScorpionModel(model);
    // ZX-Evo BaseConf decodes every mainboard port on the full low byte
    // (PortDecoder_ATM3::ClassifyPort, BaseConf zports.v porthit list)
    const bool evo = (model == MM_ATM3);

    // ---- Universal rows: every decoder on master answers these ----

    // #FE: keyboard / beeper / border / MIC+EAR. The Scorpion decoder qualifies
    // two extra address bits (PortDecoder_Scorpion256::IsPort_FE) - mirrored here.
    if (scorpion)
        entries.push_back({0x00FE, 0x0023, 0x0022, "Keyboard / Beeper / Border / MIC+EAR", nullptr,
                           Tags(PortTag::Keyboard), PagingLatch::PFE});
    else if (evo)
    {
        entries.push_back({0x00FE, 0x00FF, 0x00FE, "Keyboard / Beeper / Border 0-7 / MIC+EAR", nullptr,
                           Tags(PortTag::Keyboard), PagingLatch::PFE});
        entries.push_back({0x00F6, 0x00FF, 0x00F6, "Keyboard / Border 8-15 (no beeper)", nullptr,
                           Tags(PortTag::Keyboard) | PortTag::Screen});
    }
    else
        entries.push_back({0x00FE, 0x0001, 0x0000, "Keyboard / Beeper / Border / MIC+EAR", nullptr,
                           Tags(PortTag::Keyboard), PagingLatch::PFE});

    // AY register select / data: A15/A14/A1 qualification, mirrors resolve to the
    // canonical ports (PortDecoder_Spectrum48::DecodePortIn and every other model)
    if (evo)
    {
        entries.push_back({0xFFFD, 0xC0FF, 0xC0FD, "AY register select / read", nullptr, Tags(PortTag::SoundAy)});
        entries.push_back({0xBFFD, 0xC0FF, 0x80FD, "AY data", nullptr, Tags(PortTag::SoundAy)});
    }
    else
    {
        entries.push_back({0xFFFD, 0xC002, 0xC000, "AY / TurboSound register select (chip select)", nullptr,
                           Tags(PortTag::SoundAy)});
        entries.push_back({0xBFFD, 0xC002, 0x8000, "AY / TurboSound data", nullptr,
                           Tags(PortTag::SoundAy)});
    }

    // ---- Model-specific paging / system latches ----
    switch (model)
    {
        case MM_SPECTRUM128:
        case MM_PLUS2:
            // IsPort_7FFD: A15=0, A1=0 (the HAL10H8; a fitted SounDrive takes its #F1/#F9)
            entries.push_back({0x7FFD, 0x8002, 0x0000, "Memory paging (RAM bank, shadow screen, ROM)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            break;
        case MM_PLUS3:
        case MM_PLUS2A:
            // IsPort_7FFD / IsPort_1FFD (PortDecoder_Spectrum3)
            entries.push_back({0x7FFD, 0xC002, 0x4000, "Memory paging (RAM bank, shadow screen, ROM)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            entries.push_back({0x1FFD, 0xF002, 0x1000, "Disk motor/strobe + special paging", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom, PagingLatch::P1FFD});
            // uPD765A (IsPort_2FFD / IsPort_3FFD): the +3 only, the +2A has no disk controller
            if (model == MM_PLUS3)
            {
                entries.push_back({0x2FFD, 0xF002, 0x2000, "uPD765A main status register", nullptr,
                                   Tags(PortTag::StorageFdc)});
                entries.push_back({0x3FFD, 0xF002, 0x3000, "uPD765A data register", nullptr,
                                   Tags(PortTag::StorageFdc)});
            }
            break;
        case MM_NEXT:
            // PortDecoder_Next: the 128K decode widened, each write rewrites the MMU slot table
            entries.push_back({0x7FFD, 0xC002, 0x4000, "Memory paging (RAM bank, shadow screen, ROM)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            entries.push_back({0x1FFD, 0xF002, 0x1000, "Special paging, ROM select bit 2", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom, PagingLatch::P1FFD});
            entries.push_back({0xDFFD, 0xF002, 0xD000, "Extended RAM bank (bits 0-3 above #7FFD's three)", nullptr,
                               Tags(PortTag::Memory)});
            entries.push_back({0x243B, 0xFFFF, 0x243B, "NEXTREG select", nullptr, Tags(PortTag::System)});
            entries.push_back({0x253B, 0xFFFF, 0x253B, "NEXTREG data", nullptr, Tags(PortTag::System)});
            break;
        case MM_PROFI:
        case MM_PROFI3:
            // IsPort_7FFD / IsPort_DFFD (PortDecoder_Profi): #7FFD = A15=0 & A1=0,
            // #DFFD = A15=1 & A13=0 & A1=0; #DFFD bit 7 selects the 512x240 hi-res
            // mode (Screen::InitVideoMode mode detection)
            entries.push_back({0x7FFD, 0x8002, 0x0000, "Memory paging (RAM bank, shadow screen, ROM14, lock)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            entries.push_back({0xDFFD, 0xA002, 0x8000,
                               "Profi extended paging (RAM high bits, SCO, WOROM, CP/M, SCR) + video mode (bit 7)",
                               nullptr, Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::PDFFD});
            // Palette write OUT #xx7E (A7=0, A0=0, only while DFFD bit 7 is set); data is in A15:A8. The v5 board only
            if (model == MM_PROFI)
                entries.push_back({0x007E, 0x0081, 0x0000, "Profi palette write (OUT #xx7E, hi-res only)", nullptr,
                                   Tags(PortTag::Screen)});
            break;
        case MM_SCORP:
        case MM_PROFSCORP:
            // IsPort_7FFD / IsPort_1FFD / IsPort_7EFD (PortDecoder_Scorpion256)
            entries.push_back({0x7FFD, 0xC027, 0x4025, "Memory paging (incl. extended RAM bits)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            entries.push_back({0x1FFD, 0xC027, 0x0025, "Window latch / Shadow Monitor (bit 1)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P1FFD});
            entries.push_back({0xFF1F, 0xFFFF, 0xFF1F, "Kempston joystick interface",
                               "gives #1F up while TR-DOS selected / Shadow Monitor paged",
                               Tags(PortTag::Joystick)});
            if (_context->config.sound.covoxDD)
            {
                const PortMaskMatch printer = Covox::PrinterDecodeOf(model);
                entries.push_back({0x00DD, printer.mask, printer.match, "Scorpion Covox (8-bit DAC on the printer data latch, write only)",
                                   nullptr, Tags(PortTag::SoundCovox)});
            }
            if (model == MM_PROFSCORP)
            {
                entries.push_back({0x7EFD, 0xC127, 0x4025, "ProfROM service-window latch", nullptr,
                                   Tags(PortTag::Memory) | PortTag::Rom | PortTag::System, PagingLatch::P7EFD});
                entries.push_back({0x00BA, 0x00FE, 0x00BA, "SMUC board (EEPROM / RTC / PIC / IDE window)", nullptr,
                                   Tags(PortTag::System)});
            }
            break;
        case MM_GMX:
            // PortDecoder_ScorpionGMX: #xx00 on the full low byte, the card's #xxFD file on the Scorpion low-byte rule
            // plus the exact high byte (GmxRegisterOf), decoded before the host's #7FFD and AY masks
            entries.push_back({0x0000, 0x00FF, 0x0000, "GMX configuration: scheme, RECONF, FIXROM, BLKEXT, INT type",
                               "kept by RESET", Tags(PortTag::Memory) | PortTag::Rom | PortTag::System,
                               PagingLatch::PGmx00});
            entries.push_back({0x78FD, 0xFF27, 0x7825, "GMX #8000 RAM page (stored XOR 2); IN: page, BRD1, magic bit",
                               nullptr, Tags(PortTag::Memory), PagingLatch::P78FD});
            entries.push_back({0x7AFD, 0xFF27, 0x7A25, "GMX scroll start low (bits 7-4); IN: paging status, BRD0",
                               nullptr, Tags(PortTag::Screen) | PortTag::Memory, PagingLatch::P7AFD});
            entries.push_back({0x7CFD, 0xFF27, 0x7C25, "GMX scroll start high (bits 13-8)", nullptr,
                               Tags(PortTag::Screen), PagingLatch::P7CFD});
            entries.push_back({0x7EFD, 0xFF27, 0x7E25, "GMX turbo, ROM plane, 640x200, MagEnable; IN: status", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen | PortTag::System,
                               PagingLatch::P7EFD});
            entries.push_back({0xDFFD, 0xFF27, 0xDF25, "GMX RAM page bits 4-6 at #C000", nullptr, Tags(PortTag::Memory),
                               PagingLatch::PDFFD});
            entries.push_back({0x7FFD, 0xC027, 0x4025, "Memory paging (host Scorpion, after the GMX file)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            entries.push_back({0x1FFD, 0xD027, 0x1025, "RAM 0 at #0000, Shadow Monitor, RAM page bit 3, TR-DOS page",
                               nullptr, Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P1FFD});
            entries.push_back({0xFF1F, 0xFFFF, 0xFF1F, "Kempston joystick interface",
                               "gives #1F up while TR-DOS selected / Shadow Monitor paged",
                               Tags(PortTag::Joystick)});
            entries.push_back({0x0077, 0x00FF, 0x0077, "Z-Controller SD chip select (reads #00)", nullptr,
                               Tags(PortTag::StorageSd)});
            entries.push_back({0x0057, 0x00FF, 0x0057, "Z-Controller SD data", nullptr, Tags(PortTag::StorageSd)});
            if (_context->config.sound.covoxDD)
            {
                const PortMaskMatch printer = Covox::PrinterDecodeOf(model);
                entries.push_back({0x00DD, printer.mask, printer.match, "Scorpion Covox (8-bit DAC on the printer data latch, write only)",
                                   nullptr, Tags(PortTag::SoundCovox)});
            }
            break;
        case MM_PENTAGON:
            // pentagonPortMasksMatches (PortDecoder_Pentagon128/512/1024): #7FFD = A15=0 & A1=0 (a fitted
            // Soundrive takes its #F1/#F9); 512K uses bits [6:7] for 5-bit bank; 1024K adds #EFF7
            if (_context->config.ramsize >= 1024)
            {
                entries.push_back({0x7FFD, 0x8002, 0x0000, "Memory paging (5-bit bank via bits [0:2]+[6:7])", nullptr,
                                   Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
                // #EFF7: bit 2 gates extended memory, bits 0-1,4 control video modes
                entries.push_back({0xEFF7, 0x00FF, 0x00F7, "Pentagon 1024K features (bit2=extmem gate, video modes)", nullptr,
                                   Tags(PortTag::Memory) | PortTag::Screen | PortTag::System, PagingLatch::PEFF7});
            }
            else if (_context->config.ramsize >= 512)
            {
                entries.push_back({0x7FFD, 0x8002, 0x0000, "Memory paging (incl. extended RAM bits [6:7])", nullptr,
                                   Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            }
            else
            {
                entries.push_back({0x7FFD, 0x8002, 0x0000, "Memory paging (RAM bank, shadow screen, ROM)", nullptr,
                                   Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            }
            // Advertise only what dispatch actually wires (SoundManager::
            // attachToPorts): SD=1 registers the full mode-2 quad plus the
            // mode-1 primary quad, CovoxFB=1 alone registers #FB only; with
            // neither flag no device exists
            // The SounDrive card's mode (ZX-bus slots option, sound.sdMode): 0 both sets, 1 / 2 one set
            if (_context->config.sound.sd)
            {
                const uint8_t sdMode = _context->config.sound.sdMode;
                if (sdMode != 1)
                    entries.push_back({0x00FB, 0x00F5, 0x00F1, "SoundDrive quad DAC mode 2 (#F1 L-A, #F3 L-B, #F9 R-A, #FB R-B; #FB doubles as mono Covox)", nullptr,
                                       Tags(PortTag::SoundCovox) | PortTag::SoundSoundDrive});
                else if (_context->config.sound.covoxFB)
                    entries.push_back({0x00FB, 0xFFFF, 0x00FB, "Covox (mono #FB)", nullptr, Tags(PortTag::SoundCovox)});
                // Mode 1 (#0F/#1F/#4F/#5F) aliases the Beta128 FDC's wide
                // mirror decode (bits 0,1=1, bit7=0) - PortDecoder_Pentagon128
                // only routes these to SoundDrive once TR-DOS has released
                // them, so the advertised row states that precedence
                if (sdMode != 2)
                    entries.push_back({0x001F, 0x00AF, 0x000F, "SoundDrive quad DAC mode 1 (#0F L-A, #1F L-B, #4F R-A, #5F R-B)",
                                       "!CF_TRDOS (Beta128 FDC not paged in claims these addresses first)",
                                       Tags(PortTag::SoundCovox) | PortTag::SoundSoundDrive});
            }
            else if (_context->config.sound.covoxFB)
            {
                entries.push_back({0x00FB, 0xFFFF, 0x00FB, "Covox (mono #FB)", nullptr,
                                   Tags(PortTag::SoundCovox)});
            }
            break;
        case MM_ATM3:
        {
            const char* shadow = "shadow: TR-DOS active or #BF bit 0";
            const char* noShadow = "outside shadow";
            entries.push_back({0x7FFD, 0x80FE, 0x00FC, "Memory paging (#FD/#FC, A15=0; 1 MB mode uses bits 7-5)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            entries.push_back({0x00FC, 0x00FF, 0x00FC, "Border 0-7 (+ #7FFD when A15=0)", nullptr,
                               Tags(PortTag::Screen) | PortTag::Memory});
            entries.push_back({0xEFF7, 0x11FF, 0x01F7, "#EFF7: 16c / 128K lock / RAM0 / turbo off / multicolor / clock enable",
                               noShadow, Tags(PortTag::Memory) | PortTag::Screen | PortTag::System, PagingLatch::PEFF7});
            entries.push_back({0xDFF7, 0x21FF, 0x01F7, "Gluk clock address (#DFF7; #DEF7 in shadow)", "#EFF7 bit 7 or shadow",
                               Tags(PortTag::System)});
            entries.push_back({0xBFF7, 0x41FF, 0x01F7, "Gluk clock data (#BFF7; #BEF7 in shadow)", "#EFF7 bit 7 or shadow",
                               Tags(PortTag::System)});
            entries.push_back({0x3FF7, 0x0DFF, 0x0DF7, "ATM window register (A15:A14 = window)", shadow,
                               Tags(PortTag::Memory) | PortTag::Rom, PagingLatch::PFFF7Window0});
            entries.push_back({0x37F7, 0x0DFF, 0x05F7, "4 MB RAM page register (A15:A14 = window)", shadow,
                               Tags(PortTag::Memory)});
            entries.push_back({0xFF77, 0x00FF, 0x0077, "ATM system port (video mode, turbo, pager, CP/M, palette write)", shadow,
                               Tags(PortTag::Memory) | PortTag::Screen | PortTag::System});
            entries.push_back({0x0077, 0x00FF, 0x0077, "Z-Controller SD chip select (reads #00)", noShadow,
                               Tags(PortTag::StorageSd)});
            entries.push_back({0x0057, 0x00FF, 0x0057, "Z-Controller SD data", nullptr, Tags(PortTag::StorageSd)});
            entries.push_back({0x001F, 0x00FF, 0x001F, "Kempston joystick", noShadow, Tags(PortTag::Joystick)});
            entries.push_back({0x00BF, 0x00FF, 0x00BF, "Evo config (shadow, flash write, font write, NMI, breakpoint)", nullptr,
                               Tags(PortTag::System)});
            const bool legacyFpga = _context->config.atm.evo_legacy_fpga != 0;
            entries.push_back({0x00BE, 0x00FF, 0x00BE,
                               legacyFpga ? "Evo NMI exit (write) / register readback (read, A12..A8 index)"
                                          : "Evo NMI / virtual-drive exit (write only)",
                               nullptr, Tags(PortTag::System)});
            entries.push_back({0x00BD, 0x00FF, 0x00BD,
                               legacyFpga ? "Evo breakpoint address (write, A8 = high byte)"
                                          : "Evo register readback (A12..A8 index); #10BD/#11BD breakpoint, #13BD virtual-drive mask",
                               nullptr, Tags(PortTag::System)});
            entries.push_back({0x00FB, 0x00FF, 0x00FB, "Covox (mono #FB)", nullptr, Tags(PortTag::SoundCovox)});
            break;
        }
        case MM_P2666:
        {
            // PortDecoderP2666 (hardware-reference.md §4 of docs/inprogress/2026-11-11-pentagon-2666-le)
            const char* dos = "DOS on (TR-DOS ROM, CP/M or #BF bit 0)";
            const char* noDos = "DOS off";
            entries.push_back({0x7FFD, 0x8002, 0x0000, "Memory paging (64 pages via bits 7..5, shadow screen, ROM, lock)",
                               "lock only in 128 mode (#EFF7 bit 2) out of DOS",
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen, PagingLatch::P7FFD});
            entries.push_back({0xEFF7, 0xF029, 0xE021, "#EFF7: 16c / 128 mode / RAM0 / 3.5 MHz / CMOS enable", nullptr,
                               Tags(PortTag::Memory) | PortTag::Screen | PortTag::System, PagingLatch::PEFF7});
            entries.push_back({0xDFF7, 0xFFFF, 0xDFF7, "Gluk CMOS address", "#EFF7 bit 7", Tags(PortTag::System)});
            entries.push_back({0xBFF7, 0xFFFF, 0xBFF7, "Gluk CMOS data", "#EFF7 bit 7", Tags(PortTag::System)});
            entries.push_back({0x3FF7, 0x3FFF, 0x3FF7, "Dispatcher window register (A15:A14 = window)", dos,
                               Tags(PortTag::Memory) | PortTag::Rom});
            entries.push_back({0x37F7, 0x3FFF, 0x37F7, "Dispatcher RAM page register, x7F7 (A15:A14 = window)", dos,
                               Tags(PortTag::Memory)});
            entries.push_back({0xFF77, 0x00FF, 0x0077, "ATM register (video mode, 28 MHz, CP/M = A9, pen2 = A14)", dos,
                               Tags(PortTag::Memory) | PortTag::Screen | PortTag::System});
            entries.push_back({0x0077, 0x00FF, 0x0077, "Z-Controller SD config", noDos, Tags(PortTag::StorageSd)});
            entries.push_back({0x0057, 0x00FF, 0x0057, "Z-Controller SD data (config with A15 = 1 in DOS)", nullptr,
                               Tags(PortTag::StorageSd)});
            entries.push_back({0x00FF, 0x00FF, 0x00FF, "Palette write (entry = border colour, data D7..0 + A15..8)",
                               "out of 128 mode; in DOS only with pen2 = 0", Tags(PortTag::Screen)});
            entries.push_back({0x00BF, 0x00FF, 0x00BF, "#BF bit 0: DOS stays on in RAM", nullptr, Tags(PortTag::System)});
            entries.push_back({0x001F, 0x00FF, 0x001F, "Kempston joystick", noDos, Tags(PortTag::Joystick)});
            entries.push_back({0x00FB, 0x00FF, 0x00FB, "Covox (mono #FB)", nullptr, Tags(PortTag::SoundCovox)});
            entries.push_back({0x0000, 0x0006, 0x0000, "Nemo IDE (A2 = A1 = 0; even registers read as #FE)", nullptr,
                               Tags(PortTag::StorageIde)});
            entries.push_back({0xF8EF, 0xF8FF, 0xF8EF, "UART (16550-like, register = A10..8)",
                               "reads: the Beta Disk row wins in DOS", Tags(PortTag::System)});
            break;
        }
        case MM_SPRINTER:
        {
            // Sprinter Sp2000: the PLD decodes every port through the table the BIOS writes to RAM page
            // #40 (PortDecoder_Sprinter::LookupCode); the rows below are BIOS 3.04's map 0 with DOS off
            // (tools/machines/sprinter/dcp-table). No live latch binding: #7FFD / #1FFD live in the PLD
            // state (GET /state/sprinter, the `sprinter` block of /state/paging)
            const char* table = "port table (RAM page #40): map, DOS and PN5 decide; BIOS 3.04 map 0 shown";
            entries.push_back({0x7FFD, 0xC0E7, 0x40E5, "#7FFD Spectrum paging (code #C1)", table,
                               Tags(PortTag::Memory) | PortTag::Rom | PortTag::Screen});
            entries.push_back({0x1FFD, 0xE0E7, 0x00E5, "#1FFD Scorpion paging (code #C0)", table,
                               Tags(PortTag::Memory) | PortTag::Rom});
            entries.push_back({0x0082, 0x00E7, 0x0082, "Window 0 page (code #E8)", table, Tags(PortTag::Memory)});
            entries.push_back({0x00A2, 0x00E7, 0x00A2, "Window 1 page (code #E9)", table, Tags(PortTag::Memory)});
            entries.push_back({0x00C2, 0x00E7, 0x00C2, "Window 2 page (code #EA)", table, Tags(PortTag::Memory)});
            entries.push_back({0x00E2, 0x00E7, 0x00E2, "Window 3 page (code #F0)", table, Tags(PortTag::Memory)});
            entries.push_back({0x0024, 0x00A7, 0x0024, "CNF / SYS: port map, clean rules, turbo, system RAM (code #C6)", table,
                               Tags(PortTag::Memory) | PortTag::System});
            entries.push_back({0x0089, 0x00E7, 0x0081, "PORT_Y / RGADR: graphics row (code #C4)", table, Tags(PortTag::Screen)});
            entries.push_back({0x00C1, 0x00E7, 0x00C1, "RGMOD: mode table page (code #C5)", table, Tags(PortTag::Screen)});
            entries.push_back({0x204E, 0xE0E7, 0x2046, "ALL_MODE (code #C3)", table, Tags(PortTag::Screen) | PortTag::System});
            entries.push_back({0x00BD, 0x00E7, 0x00A5, "#xxBD group: density #01BD / #21BD, CMOS #DFBD / #BFBD / #FFBD, ISA #9FBD, "
                               "frame #40BD / #60BD (codes #16-#1E, #2C, #2D)", table, Tags(PortTag::System) | PortTag::StorageFdc});
            entries.push_back({0x001F, 0x0087, 0x0007, "WD1793 #1F / #3F / #5F / #7F, Beta #FF (codes #10-#15)", "TR-DOS on (/DOS)",
                               Tags(PortTag::StorageFdc)});
            entries.push_back({0x0050, 0x00E0, 0x0040, "IDE task file (codes #20-#29)", "IDE adapter: phase S3b",
                               Tags(PortTag::StorageIde)});
            entries.push_back({0x007B, 0x007F, 0x007B, "IN #FB / #7B: fast RAM in window 0 on / off (fixed decode)", nullptr,
                               Tags(PortTag::Memory)});
            entries.push_back({0x003C, 0x00BF, 0x003C, "OUT #3C / #7C: system ROM out of / into window 0 (fixed decode)", nullptr,
                               Tags(PortTag::Memory) | PortTag::Rom});
            entries.push_back({0x005C, 0x00FF, 0x005C, "OUT #5C: ROM_RG while the system ROM is in (fixed decode)", nullptr,
                               Tags(PortTag::Rom)});
            entries.push_back({0x0010, 0x00FC, 0x0010, "Z84C15 CTC channels 0-3 (on-chip)", nullptr, Tags(PortTag::System)});
            entries.push_back({0x0018, 0x00FC, 0x0018, "Z84C15 SIO A / B data and control: AT keyboard, serial mouse (on-chip)",
                               nullptr, Tags(PortTag::Keyboard) | PortTag::Mouse | PortTag::Serial});
            entries.push_back({0x001C, 0x00FC, 0x001C, "Z84C15 PIO A / B (on-chip)", nullptr, Tags(PortTag::System)});
            entries.push_back({0x00EE, 0x00FE, 0x00EE, "Z84C15 SCRP / SCDP: WCR, MWBR, CSBR, MCR (on-chip)", nullptr,
                               Tags(PortTag::System)});
            entries.push_back({0x00F0, 0x00FE, 0x00F0, "Z84C15 watchdog WDTMR / WDTCR (on-chip)", nullptr, Tags(PortTag::System)});
            entries.push_back({0x00F4, 0x00FF, 0x00F4, "Z84C15 interrupt priority (on-chip)", nullptr, Tags(PortTag::System)});
            break;
        }
        default:
            break;  // MM_SPECTRUM48: no paging / system latches
    }

    // ---- Fitment-conditional peripherals ----

    // Kempston Mouse: standard address decode (mouse design 3.1), rows only while the
    // device is fitted - `present:false` in /mouse/status explains their absence
    if (_mouse && _mouse->IsPresent())
    {
        const char* mouseGate = scorpion
                                    ? "TR-DOS session / Shadow Monitor beta mirrors"
                                    : "!CF_DOSPORTS (TR-DOS ports accessible) + no registered claim";
        if (evo)
        {
            // Low byte #DF only, A8 / A10 select, always answering (zkbdmus.v:118-120)
            entries.push_back({0xFADF, 0x01FF, 0x00DF, "Kempston mouse buttons (+ wheel)", nullptr, Tags(PortTag::Mouse)});
            entries.push_back({0xFBDF, 0x05FF, 0x01DF, "Kempston mouse X axis", nullptr, Tags(PortTag::Mouse)});
            entries.push_back({0xFFDF, 0x05FF, 0x05DF, "Kempston mouse Y axis", nullptr, Tags(PortTag::Mouse)});
        }
        else
        {
            entries.push_back({0xFADF, 0x023F, 0x021F, "Kempston mouse buttons (+ wheel)", mouseGate,
                               Tags(PortTag::Mouse)});
            entries.push_back({0xFBDF, 0x023F, 0x021F, "Kempston mouse X axis", mouseGate,
                               Tags(PortTag::Mouse)});
            entries.push_back({0xFFDF, 0x023F, 0x021F, "Kempston mouse Y axis", mouseGate,
                               Tags(PortTag::Mouse)});
        }
    }

    // Beta128 register set while the TR-DOS interface is fitted. On Scorpion the
    // FDC is off the bus outside a TR-DOS session / Shadow Monitor / armed
    // magic-button trigger (DecodePortIn Beta128 gating); elsewhere it answers
    // through the registered device key.
    // (the Sprinter reaches its WD1793 through the port table: its own row above)
    if (_context->config.trdos_present && model != MM_SPRINTER)
    {
        const char* betaGate = scorpion ? "CF_TRDOS / Shadow Monitor / magic-button trigger"
                               : IsProfiModel(model) ? "CF_DOSPORTS (DOS latch or CP/M mode)"
                               : evo                 ? "shadow: TR-DOS active or #BF bit 0"
                                                     : nullptr;
        // Off the Scorpion, Profi and Evo the FDC is on the bus exactly while TR-DOS is paged in (CF_TRDOS: the
        // DOS ROM runs, the ROM area): the TTD queries tell its accesses from the other devices on those ports
        const bool betaTrdos = betaGate == nullptr;
        // Data registers answer through exact registered device keys (IsBeta128Port /
        // TryBeta128MirrorPort switch on the five low bytes), so the rows are exact
        // matches - which also lets the registered-handler dedupe below absorb them.
        // The system register requires the full low byte 0xFF: partial-decode
        // addresses such as #xxF7 must not reach the FDC (see the Pentagon decode
        // table note on the TR-DOS 5.04T probe reset wedge).
        entries.push_back({0x001F, 0xFFFF, 0x001F, "Beta128 FDC status/command", betaGate,
                           Tags(PortTag::Storage), PagingLatch::None, betaTrdos});
        entries.push_back({0x003F, 0xFFFF, 0x003F, "Beta128 FDC track", betaGate,
                           Tags(PortTag::Storage), PagingLatch::None, betaTrdos});
        entries.push_back({0x005F, 0xFFFF, 0x005F, "Beta128 FDC sector", betaGate,
                           Tags(PortTag::Storage), PagingLatch::None, betaTrdos});
        entries.push_back({0x007F, 0xFFFF, 0x007F, "Beta128 FDC data", betaGate,
                           Tags(PortTag::Storage), PagingLatch::None, betaTrdos});
        entries.push_back({0x00FF, 0x00FF, 0x00FF, "Beta128 system register", betaGate,
                           Tags(PortTag::Storage), PagingLatch::None, betaTrdos});
    }

    // Explicitly registered peripheral devices (RegisterPortHandler) not already
    // covered by a static row's address qualification above, in port order
    std::vector<uint16_t> handlerPorts;
    for (const slots::ClaimEntry& claim : _peripheralClaims.Entries())
        handlerPorts.push_back(claim.match);
    std::sort(handlerPorts.begin(), handlerPorts.end());
    for (const uint16_t handlerPort : handlerPorts)
    {
        bool covered = false;
        for (const PortMapEntry& entry : entries)
        {
            if ((handlerPort & entry.mask) == entry.match)
            {
                covered = true;
                break;
            }
        }
        if (!covered)
        {
            PortTagSet handlerTags = 0;
            auto stored = _portDeviceTags.find(handlerPort);
            if (stored != _portDeviceTags.end())
                handlerTags = stored->second;
            entries.push_back({handlerPort, 0xFFFF, handlerPort, "Registered peripheral device", nullptr,
                              handlerTags});
        }
    }

    return entries;
}

/// region <Tagged port registry (port-tags-paging design §4.2, P1-2 Phase 1)>

std::vector<PortMapEntry> PortDecoder::GetEntriesByTags(PortTagSet categories) const
{
    std::vector<PortMapEntry> result;

    if (categories == 0)
        return result;

    for (const PortMapEntry& entry : getPortMapEntries())
    {
        if ((entry.tags & categories) == categories)
            result.push_back(entry);
    }

    return result;
}

std::vector<PortMapEntry> PortDecoder::GetSoundEntries(PortTag member) const
{
    std::vector<PortMapEntry> result;

    const PortTagSet query = static_cast<PortTagSet>(member) & ~Tags(PortTag::Sound);
    if (query == 0)
        return result;  // bare Sound (or None) is not a member query

    for (const PortMapEntry& entry : getPortMapEntries())
    {
        if ((entry.tags & query) != 0)
            result.push_back(entry);
    }

    return result;
}

bool PortDecoder::HasAnyTaggedPort(PortTagSet categories) const
{
    return !GetEntriesByTags(categories).empty();
}

std::vector<PortMapEntry> PortDecoder::GetPagingLatches(PortTagSet categories) const
{
    std::vector<PortMapEntry> result;

    for (const PortMapEntry& entry : getPortMapEntries())
    {
        if (entry.latch != PagingLatch::None && (entry.tags & categories) == categories)
            result.push_back(entry);
    }

    return result;
}

uint32_t PortDecoder::ReadPagingLatch(PagingLatch latch, const EmulatorState& state)
{
    switch (latch)
    {
        case PagingLatch::P7FFD:  return state.p7FFD;
        case PagingLatch::P1FFD:  return state.p1FFD;
        case PagingLatch::PDFFD:  return state.pDFFD;
        case PagingLatch::PFDFD:  return state.pFDFD;
        case PagingLatch::P7EFD:  return state.scorpion.p7EFD;
        case PagingLatch::PEFF7:  return state.pEFF7;
        case PagingLatch::PFF77:  return state.pFF77;
        case PagingLatch::AFE:    return state.atm.aFE;
        case PagingLatch::AFB:    return state.atm.aFB;
        case PagingLatch::PFFF7Window0: return state.atm.pFFF7[0];
        case PagingLatch::PFFF7Window1: return state.atm.pFFF7[1];
        case PagingLatch::PFFF7Window2: return state.atm.pFFF7[2];
        case PagingLatch::PFFF7Window3: return state.atm.pFFF7[3];
        case PagingLatch::PFE:    return state.pFE;
        case PagingLatch::PGmx00: return state.gmx.p00;
        case PagingLatch::P78FD:  return state.gmx.p78FD;
        case PagingLatch::P7AFD:  return state.gmx.p7AFD;
        case PagingLatch::P7CFD:  return state.gmx.p7CFD;
        case PagingLatch::None:
        default:
            return 0;
    }
}

/// endregion </Tagged port registry>

/// region <Tag / latch serialization (single source for every automation surface)>

std::vector<std::string> PortTagSetToStrings(PortTagSet tags)
{
    std::vector<std::string> result;

    if (tags == 0)
        return result;

    if (tags & PortTag::Keyboard)
        result.push_back("keyboard");
    if (tags & PortTag::Memory)
        result.push_back("memory");
    if (tags & PortTag::Rom)
        result.push_back("rom");
    if (tags & PortTag::Screen)
        result.push_back("screen");
    if (tags & PortTag::Storage)
        result.push_back("storage");
    if (tags & PortTag::Mouse)
        result.push_back("mouse");
    if (tags & PortTag::Joystick)
        result.push_back("joystick");
    if (tags & PortTag::System)
        result.push_back("system");

    // Sound members embed the Sound category bit; a row can carry several of
    // them (Pentagon #FB answers both covox and SoundDrive), so each present
    // member is reported - a plain Sound bit without any member degrades to
    // the bare "sound" name
    if (tags & PortTag::Sound)
    {
        bool memberReported = false;
        if ((tags & PortTag::SoundAy) == static_cast<PortTagSet>(PortTag::SoundAy))
        {
            result.push_back("sound_ay");
            memberReported = true;
        }
        if ((tags & PortTag::SoundCovox) == static_cast<PortTagSet>(PortTag::SoundCovox))
        {
            result.push_back("sound_covox");
            memberReported = true;
        }
        if ((tags & PortTag::SoundSoundDrive) == static_cast<PortTagSet>(PortTag::SoundSoundDrive))
        {
            result.push_back("sound_sounddrive");
            memberReported = true;
        }
        if ((tags & PortTag::SoundGs) == static_cast<PortTagSet>(PortTag::SoundGs))
        {
            result.push_back("sound_gs");
            memberReported = true;
        }
        if ((tags & PortTag::SoundMoonsound) == static_cast<PortTagSet>(PortTag::SoundMoonsound))
        {
            result.push_back("sound_moonsound");
            memberReported = true;
        }
        if (!memberReported)
            result.push_back("sound");
    }

    return result;
}

const char* PagingLatchToString(PagingLatch latch)
{
    switch (latch)
    {
        case PagingLatch::P7FFD:  return "p7FFD";
        case PagingLatch::P1FFD:  return "p1FFD";
        case PagingLatch::PDFFD:  return "pDFFD";
        case PagingLatch::PFDFD:  return "pFDFD";
        case PagingLatch::P7EFD:  return "p7EFD";
        case PagingLatch::PEFF7:  return "pEFF7";
        case PagingLatch::PFF77:  return "pFF77";
        case PagingLatch::AFE:    return "aFE";
        case PagingLatch::AFB:    return "aFB";
        case PagingLatch::PFFF7Window0: return "pFFF7_w0";
        case PagingLatch::PFFF7Window1: return "pFFF7_w1";
        case PagingLatch::PFFF7Window2: return "pFFF7_w2";
        case PagingLatch::PFFF7Window3: return "pFFF7_w3";
        case PagingLatch::PFE:    return "pFE";
        case PagingLatch::PGmx00: return "p00";
        case PagingLatch::P78FD:  return "p78FD";
        case PagingLatch::P7AFD:  return "p7AFD";
        case PagingLatch::P7CFD:  return "p7CFD";
        case PagingLatch::None:
        default:
            return nullptr;
    }
}

std::vector<DecodedLatchField> DecodePagingLatch(PagingLatch latch, uint32_t value, MEM_MODEL model, uint32_t ramSizeKB)
{
    std::vector<DecodedLatchField> result;

    auto intField = [&result](const char* key, int intValue)
    {
        DecodedLatchField field;
        field.key = key;
        field.intValue = intValue;
        result.push_back(field);
    };
    auto boolField = [&result](const char* key, bool boolValue)
    {
        DecodedLatchField field;
        field.key = key;
        field.isBool = true;
        field.boolValue = boolValue;
        result.push_back(field);
    };

    switch (latch)
    {
        case PagingLatch::PFE:
            // The ULA port as the CPU last wrote it (the keyboard is the read side, not latched)
            intField("border", static_cast<int>(value & 0x07));
            boolField("mic", (value & 0x08) != 0);
            boolField("ear", (value & 0x10) != 0);  // the beeper
            break;
        case PagingLatch::P7FFD:
        {
            // Pentagon 512K is the only master decoder folding bits [6:7] into
            // the bank index (PortDecoder_Pentagon512::switchRAMPage, 5-bit);
            // every other banked model - Scorpion included, whose #7FFD D6/D7
            // are unused (extensions live in #1FFD) - decodes bits [0:2] only
            int ramBank;
            if (model == MM_PENTAGON && ramSizeKB == 512)
            {
                ramBank = (value & 0x07) | ((value & 0xC0) >> 3);  // 5-bit bank
            }
            else
            {
                ramBank = static_cast<int>(value & 0x07);  // Standard 3-bit bank
            }
            intField("ram_bank", ramBank);
            boolField("shadow_screen", (value & 0x08) != 0);
            intField("rom_select", (value & 0x10) ? 1 : 0);
            boolField("locked", (value & 0x20) != 0);
            break;
        }
        case PagingLatch::P1FFD:
            if (IsScorpionModel(model))
            {
                boolField("shadow_monitor_paged", (value & 0x02) != 0);
                if (model == MM_GMX)
                {
                    boolField("ram0_at_0000", (value & 0x01) != 0);
                    boolField("trdos_page", (value & 0x04) != 0);
                    intField("ram_bank_bit3", (value & 0x10) ? 1 : 0);
                }
            }
            else if (model == MM_PLUS3 || model == MM_PLUS2A)
            {
                intField("special_paging", static_cast<int>(value & 0x07));
                boolField("disk_motor", (value & 0x08) != 0);
            }
            break;
        case PagingLatch::PDFFD:
            intField("extended_ram_bank", static_cast<int>(value & 0x07));
            if (model == MM_GMX)
                break;  // the GMX #DFFD carries the RAM page bits 4-6 only
            boolField("sco", (value & 0x08) != 0);
            boolField("worom", (value & 0x10) != 0);
            boolField("cpm", (value & 0x20) != 0);
            boolField("scr", (value & 0x40) != 0);
            boolField("video_512x240", (value & 0x80) != 0);
            break;
        case PagingLatch::PEFF7:
            // Pentagon 1024K #EFF7 bit assignments (Born Dead #10):
            // Bit 0: a4b (attribute per byte), Bit 1: 512x192 mode
            // Bit 2: memory above 128K (0=present, 1=absent)
            // Bit 3: read-only cache, Bit 4: GigaScreen, Bit 7: Gluk CMOS
            if (model == MM_PENTAGON && ramSizeKB >= 1024)
            {
                boolField("ext_memory_present", (value & 0x04) == 0);
                boolField("a4b_mode", (value & 0x01) != 0);
                boolField("mode_512x192", (value & 0x02) != 0);
                boolField("gigascreen", (value & 0x10) != 0);
                boolField("gluk_cmos", (value & 0x80) != 0);
            }
            else
            {
                intField("value", static_cast<int>(value));
            }
            break;
        case PagingLatch::P7EFD:
            if (model == MM_GMX)
            {
                boolField("turbo", (value & 0x80) != 0);
                intField("rom_plane", static_cast<int>((value >> 4) & 0x07));
                boolField("video_640x200", (value & 0x08) != 0);
                boolField("magic_blocked", (value & 0x04) != 0);
            }
            break;
        case PagingLatch::PGmx00:
            intField("scheme", static_cast<int>(value & 0x07));
            boolField("fixrom", (value & 0x10) != 0);
            boolField("blkext", (value & 0x20) != 0);
            boolField("blkex2", (value & 0x40) != 0);
            boolField("pentagon_int", (value & 0x80) != 0);
            break;
        case PagingLatch::P78FD:
            intField("ram_page", static_cast<int>((value & 0x7F) ^ 0x02));
            break;
        case PagingLatch::P7AFD:
        case PagingLatch::P7CFD:
            intField("value", static_cast<int>(value));
            break;
        case PagingLatch::PFF77:
            intField("video_mode", static_cast<int>((value >> 1) & 0x07));
            intField("ram_page", static_cast<int>((value >> 4) & 0x0F));
            intField("rom_page", static_cast<int>(value & 0x07));
            break;
        default:
            break;
    }

    return result;
}

/// endregion </Tag / latch serialization>

void PortDecoder::GetMouseRoutingState(bool& decoded, std::string& note) const
{
    decoded = false;

    if (!_mouse || !_mouse->IsPresent())
    {
        note = "mouse not fitted for this config ([INPUT] Mouse=)";
        return;
    }

    if (_state && (_state->flags & CF_DOSPORTS))
    {
        note = "TR-DOS ports accessible (CF_DOSPORTS): only Beta Disk operations answer";
        return;
    }

    // Canonical buttons port; ownership by an explicitly registered peripheral
    // keeps the address away from the mouse (Default_IsPort_KempstonMouse)
    static const uint16_t probePort = 0xFADF;
    if (_peripheralClaims.IsClaimed(probePort))
    {
        note = StringHelper::Format("port #%04X claimed by a registered peripheral", probePort);
        return;
    }

    uint8_t unusedRegister = 0;
    if (IsPort_KempstonMouse(probePort, unusedRegister))  // virtual: model deviations honored
    {
        decoded = true;
        note = "decoded (standard Kempston address decode)";
    }
    else
    {
        // The virtual gate refused the probe after the base checks passed:
        // model-specific gating (Scorpion TR-DOS session / magic-button trigger,
        // Shadow Monitor beta mirror claim)
        note = "hidden by model-specific decoder gating (TR-DOS session / Shadow Monitor)";
    }
}

/// endregion </Port map introspection>


/// Keyboard ports:
/// #FEFE
/// #FDFE
/// #FBFE
/// #F7FE
/// #EFFE
/// #DFFE
/// #BFFE
/// #7FFE
/// \param port Port to check for match
/// \return If port matched as #FE
bool PortDecoder::IsFEPort(uint16_t port)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_IN;
    /// endregion </Override submodule>

    // Any even port will be decoded as #FE
    static const uint16_t port_FE_full = 0b0000'0000'1111'1110;
    static const uint16_t port_FE_mask = 0b0000'0000'0000'0001;
    static const uint16_t port_FE_match = 0b0000'0000'0000'0000;

    // Compile-time check
    static_assert((port_FE_full & port_FE_mask) == port_FE_match && "Mask pattern incorrect");

    bool result = (port & port_FE_mask) == port_FE_match;

    return result;
}

/// Default implementation for 'in (#FE)'
/// Bits [0:4] - Keyboard selected half-row buttons state
/// Bit  [6]   - MIC In
/// \param port
/// \param pc
/// \return
uint8_t PortDecoder::Default_Port_FE_In(uint16_t port, [[maybe_unused]] uint16_t pc)
{
    uint8_t result = 0xFF;

    result = _keyboard->HandlePortIn(port);

    // Only bit 6 (EAR) of port #FE is affected by tape input signal
    static const uint8_t maskEAR = 0b0100'0000;
    static const uint8_t invMaskEAR = 0b1011'1111;

    result &= invMaskEAR;
    uint8_t inputEARSignal = _tape->handlePortIn(port) & maskEAR;
    result |= inputEARSignal;

    return result;
}

/// Standard Kempston Mouse decode (Kempston Mouse design §3.1), MiSTer ZX-Spectrum mouse.v /
/// kemp_sel equations:
///   qualify:  A5-A0 = 011111 (#1F, #5F, #9F, #DF low bytes; A7/A6 not decoded), A9 = 1
///   select :  A8 = 0          -> buttons (A10 don't-care: #FADF and #FEDF both answer)
///             A8 = 1, A10 = 0 -> X
///             A8 = 1, A10 = 1 -> Y
/// A15-A11 are mirrors.
bool PortDecoder::Standard_IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister)
{
    if ((port & 0x0200) == 0 || (port & 0x003F) != 0x001F)
        return false;

    if ((port & 0x0100) == 0)
        outRegister = 0;  // buttons (+ wheel)
    else if ((port & 0x0400) == 0)
        outRegister = 1;  // X
    else
        outRegister = 2;  // Y
    return true;
}

/// The mouse answers this address on this machine right now: fitted (config + feature), TR-DOS
/// not selected (common rule: while TR-DOS is selected only Beta Disk operations happen, nothing
/// else answers on any address - CF_DOSPORTS), no registered peripheral owning the exact address
/// (explicit devices keep their ports), and the standard decode matches. Model decoders call this
/// after their own higher-priority arms (keyboard, AY, FDC, joystick).
bool PortDecoder::Default_IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister) const
{
    if (!_mouse || !_mouse->IsPresent())
        return false;
    if (_state && (_state->flags & CF_DOSPORTS))
        return false;
    if (_peripheralClaims.IsClaimed(port))
        return false;
    return Standard_IsPort_KempstonMouse(port, outRegister);
}

/// Default mouse-port predicate: the gated standard decode. Scorpion overrides this
/// with its TR-DOS / Shadow Monitor deviations; models without a deviation inherit it
bool PortDecoder::IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister) const
{
    return Default_IsPort_KempstonMouse(port, outRegister);
}

int PortDecoder::SelectedIndex(slots::InputRole role) const
{
    if (role != slots::InputRole::AyIo || _context == nullptr || _context->pSoundManager == nullptr)
        return -1;
    const ITurboSoundDevice* ay = _context->pSoundManager->getTurboSound();
    return ay != nullptr ? ay->getBusReadRegister() : -1;
}

bool PortDecoder::IsKempstonJoystickFitted() const
{
    return _context && _context->pJoystick && _context->pJoystick->IsPresent();
}

uint8_t PortDecoder::Default_Port_KempstonJoystick_In() const
{
    return (_context && _context->pJoystick) ? _context->pJoystick->Read() : 0x00;
}

uint8_t PortDecoder::Default_Port_KempstonMouse_In(uint16_t port, [[maybe_unused]] uint16_t pc)
{
    uint8_t selectRegister = 0;
    if (_mouse && Standard_IsPort_KempstonMouse(port, selectRegister))
        return _mouse->ReadRegister(selectRegister);
    return 0xFF;
}

void PortDecoder::SetBorderFromPort(uint8_t color)
{
    if (!_context->machineEventWatch || _borderEventsByModel) [[likely]]
    {
        _screen->SetBorderColor(color);
        return;
    }
    // A change only: beeper sound and tape saving write #FE thousands of times a frame with the same border, and a
    // port breakpoint on #FE already stops on every write
    const uint8_t before = _screen->GetBorderColor();
    _screen->SetBorderColor(color);
    const uint8_t after = _screen->GetBorderColor();
    if (after != before)
        GSReportHostEvent(_context, GSCardEvent::BorderChange, after, before);
}

/// Default implementation for 'out (#FE)'
/// Bits [0:2]  - Border color
/// Bit  [3]    - MIC output bit
/// Bit  [4]    - EAR output bit
/// See: https://worldofspectrum.org/faq/reference/48kreference.htm
void PortDecoder::Default_Port_FE_Out(uint16_t port, uint8_t value, uint16_t pc)
{
    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT;
    /// endregion </Override submodule>

    [[maybe_unused]] const uint32_t tState = _context->pCore->GetZ80()->t;

    // Persist output value
    _context->emulatorState.pFE = value;

    uint8_t borderColor = value & 0b000'00111;
    [[maybe_unused]] bool micBit = (value & 0b0000'1000) > 0;
    [[maybe_unused]] bool beeperBit = (value & 0b0001'0000) > 0;

    // Sync border_attr with pFE bits 0-2 (TTD capture reads this field)
    _context->emulatorState.border_attr = borderColor;

    // Pass value to the tape and beeper sound generator
    _tape->handlePortOut(value);
    _soundManager->getBeeper().handlePortOut(value, _context->emulatorState.AudioTstate(tState));

    // Set border color (with the bright bit of a machine whose border has 16 colours)
    SetBorderFromPort(static_cast<uint8_t>(borderColor | _borderHighBits));

    /// region <Debug logging>

    // Treat all FE ports as one for logging purposes
    if ((port & 0x00FE) == 0x00FE)
        port = 0x00FE;

    if (!key_exists(_loggingMutePorts, port))
    {
        MLOGDEBUG(DumpPortValue(0xFE, port, value, pc, Dump_FE_value(value).c_str()));
    }
    /// endregion </Debug logging>
}

/// Whether a decoded port value belongs to the Beta128 FDC register set
/// (#1F status/cmd, #3F track, #5F sector, #7F data, #FF system) — hoisted
/// from PortDecoder_Pentagon128 so the Scorpion decoder shares it
bool PortDecoder::TryBeta128LowBytePortIn(uint16_t port, uint8_t& result, PortDecodeDisposition& disp)
{
    const uint16_t beta = port & 0x00FF;
    if (!IsBeta128Port(beta))
        return false;
    if (_context->emulatorState.flags & CF_TRDOS)
    {
        result = PeripheralPortIn(beta);
        if (_lastPortDecoded)
            disp.decodedPort = beta;
    }
    else
    {
        disp.wasBeta128Gated = true;
    }
    return true;
}

bool PortDecoder::TryBeta128LowBytePortOut(uint16_t port, uint8_t value, PortDecodeDisposition& disp)
{
    const uint16_t beta = port & 0x00FF;
    if (!IsBeta128Port(beta))
        return false;
    if (_context->emulatorState.flags & CF_TRDOS)
    {
        PeripheralPortOut(beta, value);
        disp.decodedPort = beta;
        disp.wasDecoded = true;
    }
    else
    {
        disp.wasBeta128Gated = true;
    }
    return true;
}

bool PortDecoder::IsBeta128Port(uint16_t decodedPort) const
{
    switch (decodedPort)
    {
        case 0x001F:
        case 0x003F:
        case 0x005F:
        case 0x007F:
        case 0x00FF:
            return true;
        default:
            return false;
    }
}

/// Whether a decoded port value belongs to the General Sound host mailbox
/// (#33/#B3/#BB) — see the header doc comment for why model decoders gate
/// these on card presence.
bool PortDecoder::IsGsPort(uint16_t decodedPort)
{
    switch (decodedPort)
    {
        case 0x0033:
        case 0x00B3:
        case 0x00BB:
            return true;
        default:
            return false;
    }
}

std::string PortDecoder::GetPCAddressLocator(uint16_t pc)
{
    std::string result;

    // Memory may be absent in unit-test contexts
    if (_memory == nullptr)
        return result;

    if (pc < 0x4000)
    {
        if (_memory->IsBank0ROM())
        {
            uint8_t romPage = static_cast<uint8_t>(_memory->GetROMPage());
            result = StringHelper::Format(" ROM_%d", romPage);
        }
        else
        {
            uint8_t ramPage = static_cast<uint8_t>(_memory->GetRAMPageForBank0());
            result = StringHelper::Format(" RAM_%d", ramPage);
        }
    }
    else if (pc >= 0xC000)
    {
        uint8_t ramPage = static_cast<uint8_t>(_memory->GetRAMPageForBank3());
        result = StringHelper::Format(" RAM_%d", ramPage);
    }

    return result;
}

/// endregion </Interface methods>

/// region <Interaction with peripherals>
bool PortDecoder::RegisterPortHandler(uint16_t port, PortDevice* device, PortTagSet tags)
{
    bool result = false;

    if (device)
    {
        if (!_peripheralClaims.IsClaimed(port))
        {
            // Control path: one exact claim on the decoded port
            slots::ClaimEntry entry;
            entry.mask = kPeripheralMask;
            entry.match = port;
            entry.owner = device;
            _peripheralClaims.Add(entry);
            _peripheralClaims.Build();
            _portDeviceTags.insert_or_assign(port, tags);
            result = true;  // Fix: return true on successful registration
        }
        else
        {
            MLOGWARNING("PortDecoder::registerPortHandler - handler for port: #%04X already registered", port);
        }
    }

    return result;
}

void PortDecoder::UnregisterPortHandler(uint16_t port)
{
    if (PortDevice* device = PeripheralDevice(port))
    {
        _peripheralClaims.Remove(kPeripheralMask, port, device);
        _peripheralClaims.Build();
        _portDeviceTags.erase(port);
    }
}

bool PortDecoder::RegisterFullDecodePort(uint16_t port, PortDevice* device)
{
    if (!device)
        return false;

    if (_fullDecodeClaims.Contains(kExactObserverMask, port))
    {
        MLOGWARNING("PortDecoder::RegisterFullDecodePort - observer for port: #%04X already registered", port);
        return false;
    }

    slots::ClaimEntry entry;
    entry.mask = kExactObserverMask;
    entry.match = port;
    entry.slot = kExactObserverSlot;
    entry.owner = device;
    _fullDecodeClaims.Add(entry);
    RebuildFullDecodeClaims();
    return true;
}

void PortDecoder::UnregisterFullDecodePort(uint16_t port, PortDevice* device)
{
    if (_fullDecodeClaims.Remove(kExactObserverMask, port, device))
        RebuildFullDecodeClaims();
}

bool PortDecoder::RegisterFullDecodeLowBytePort(uint8_t port, PortDevice* device)
{
    if (!device)
        return false;

    if (_fullDecodeClaims.Contains(kLowByteObserverMask, port))
    {
        MLOGWARNING("PortDecoder::RegisterFullDecodeLowBytePort - observer for port low byte: #%02X already registered", port);
        return false;
    }

    slots::ClaimEntry entry;
    entry.mask = kLowByteObserverMask;
    entry.match = port;
    entry.slot = kLowByteObserverSlot;
    entry.owner = device;
    _fullDecodeClaims.Add(entry);
    RebuildFullDecodeClaims();
    return true;
}

void PortDecoder::UnregisterFullDecodeLowBytePort(uint8_t port, PortDevice* device)
{
    if (_fullDecodeClaims.Remove(kLowByteObserverMask, port, device))
        RebuildFullDecodeClaims();
}

void PortDecoder::RebuildFullDecodeClaims()
{
    _fullDecodeClaims.Build();
}

void PortDecoder::SetFullDecodeScanTrapForTests(PortDevice* trap)
{
    _fullDecodeClaims.SetScanTrapForTests(trap);
    RebuildFullDecodeClaims();
}

PortDevice* PortDecoder::LowByteObserver(uint16_t rawPort) const
{
    // Legacy low-byte observers only: a slot-built card's low-byte claim is resolved by the claim table
    const slots::ClaimEntry* entry = _fullDecodeClaims.FindByMask(rawPort, kLowByteObserverMask);
    return entry && entry->slot < kSlotCardSlotBase ? entry->owner : nullptr;
}

/// Whether a low-byte card stands the board's decode down for this cycle.
/// A read only stands the model decode down when the card actually drives
/// this port's data (portDeviceClaimsRead) - a registered-but-silent low
/// byte (e.g. a write-only address latch) never asserts its output buffer,
/// so the real underlying device (ULA/AY/FDC) must answer exactly as if
/// the card were not attached. Writes have no such ambiguity: every OUT to
/// a registered low byte stands the model decode down unconditionally.
bool PortDecoder::LowByteCardStandsDown(uint16_t rawPort, bool isRead) const
{
    PortDevice* card = LowByteObserver(rawPort);
    return card && (!isRead || card->portDeviceClaimsRead(rawPort));
}

/// Model-decode claim override: see portdecoder.h. Called from each model's
/// DecodePortIn/Out right after decodePortEx, before any inline handler runs -
/// the claiming card was already serviced by the cycle's resolution.
/// The inline OverrideDecodeForFullDecodeClaim has already found the port claimed.
bool PortDecoder::OverrideDecodeForClaimedPort(uint16_t rawPort, uint16_t& decodedPort,
                                               PortDecodeDisposition& disp, bool isRead)
{
    if (decodedPort == 0x0000)
        return false;

    // The cycle's resolution decided it before the board decode ran (one lookup per claimed cycle); a direct
    // DecodePortIn/Out call outside a bus cycle (tests, tools) decides it here
    const bool standDown = (_claimCycle.active && rawPort == _claimCycle.port) ? _claimCycle.standDown
                                                                              : LowByteCardStandsDown(rawPort, isRead);
    if (!standDown)
        return false;

    // Beta-128 registers keep their TR-DOS session arbitration (R6): the FDC
    // owns #1F/#3F/#5F/#7F/#FF while a DOS session is open, card or no card
    if (IsBeta128Port(decodedPort))
        return false;

    decodedPort = 0x0000;
    disp.decodedPort = 0x0000;
    disp.decodeRuleIndex = PortTraceRule::kNoMatch;
    disp.wasDecoded = false;
    disp.wasHandledInline = false;
    disp.wasFullDecodeClaimed = true;

    return true;
}

std::vector<PortDecodeClash> PortDecoder::FindFullDecodeClashes() const
{
    std::vector<PortDecodeClash> result;

    const std::vector<PortTraceDecodeRule> rules = getPortTraceDecodeRules();

    for (size_t i = 0; i < rules.size(); i++)
    {
        const PortTraceDecodeRule& rule = rules[i];

        // A low byte L overlaps the rule when its constrained bits satisfy the
        // rule's low-byte half (the high half is always satisfiable because a
        // low-byte claim spans every high-byte alias)
        const uint16_t ruleMaskLow = rule.mask & 0x00FF;
        const uint16_t ruleMatchLow = rule.match & 0x00FF;

        for (uint16_t low = 0; low <= 0xFF; low++)
        {
            PortDevice* device = LowByteObserver(low);
            if (device == nullptr || (low & ruleMaskLow) != ruleMatchLow)
                continue;

            PortDecodeClash clash;
            clash.ruleIndex = static_cast<uint8_t>(i);
            clash.ruleMask = rule.mask;
            clash.ruleMatch = rule.match;
            clash.rulePort = rule.port;
            clash.claimLowByte = static_cast<uint8_t>(low);
            clash.device = device;
            // Required high bits come from the match value (don't-care bits stay 0)
            clash.sampleAddress = static_cast<uint16_t>((rule.match & 0xFF00) | low);
            clash.fdcProtected = IsBeta128Port(rule.port);
            result.push_back(clash);
        }
    }

    return result;
}

std::vector<PortDecodeRuleOverride> PortDecoder::FindFullDecodeRuleResolutions() const
{
    std::vector<PortDecodeRuleOverride> result;

    const std::vector<PortTraceDecodeRule> rules = getPortTraceDecodeRules();
    const std::vector<PortDecodeClash> clashes = FindFullDecodeClashes();

    for (size_t i = 0; i < rules.size(); i++)
    {
        PortDecodeRuleOverride resolution;
        resolution.ruleIndex = static_cast<uint8_t>(i);
        resolution.rulePort = rules[i].port;

        for (const PortDecodeClash& clash : clashes)
        {
            if (clash.ruleIndex == i)
                resolution.clashingClaims.push_back(clash.claimLowByte);
        }

        if (resolution.clashingClaims.empty())
            continue;

        // FDC-protected rules resolve through their own session gate, never
        // through mask tightening (the Beta-128 decode is deliberately loose)
        bool protectedRule = false;
        for (const PortDecodeClash& clash : clashes)
        {
            if (clash.ruleIndex == i && clash.fdcProtected)
                protectedRule = true;
        }

        if (!protectedRule)
        {
            // Minimal separating bits: low address bits the rule does not
            // decode yet, where the canonical port differs from at least one
            // claim. A subset S separates when every claim low byte disagrees
            // with the canonical low byte in at least one bit of S - adding S
            // to the mask (with canonical bit values) then keeps the canonical
            // port decoding while excluding the whole claim set.
            const uint8_t canonicalLow = static_cast<uint8_t>(rules[i].port & 0x00FF);
            const uint8_t ruleMaskLow = static_cast<uint8_t>(rules[i].mask & 0x00FF);

            uint8_t candidates = 0;
            for (uint8_t bit = 0; bit < 8; bit++)
            {
                const uint8_t mask = static_cast<uint8_t>(1u << bit);
                if (ruleMaskLow & mask)
                    continue;

                for (uint8_t claim : resolution.clashingClaims)
                {
                    if ((claim ^ canonicalLow) & mask)
                    {
                        candidates |= mask;
                        break;
                    }
                }
            }

            // Smallest separating subset of at most 3 candidate bits
            constexpr uint8_t kMaxSeparatingBits = 3;
            uint8_t bestSubset = 0;
            uint8_t bestPopcount = 0;
            bool found = false;

            for (uint8_t subset = 1; subset != 0; subset++)
            {
                if (static_cast<uint8_t>(subset & ~candidates) != 0)
                    continue;

                // Portable popcount (MSVC has no __builtin_popcount)
                uint8_t popcount = 0;
                for (uint8_t bits = subset; bits != 0; bits >>= 1)
                    popcount = static_cast<uint8_t>(popcount + (bits & 1));
                if (popcount > kMaxSeparatingBits || (found && popcount >= bestPopcount))
                    continue;

                bool separates = true;
                for (uint8_t claim : resolution.clashingClaims)
                {
                    if ((claim & subset) == (canonicalLow & subset))
                    {
                        separates = false;
                        break;
                    }
                }

                if (separates)
                {
                    bestSubset = subset;
                    bestPopcount = popcount;
                    found = true;
                }
            }

            if (found)
            {
                resolution.separatingMask = bestSubset;
                resolution.separatingMatch = static_cast<uint8_t>(canonicalLow & bestSubset);
                resolution.separatingBitCount = bestPopcount;
            }
        }

        resolution.precedenceRequired = !protectedRule && resolution.separatingBitCount == 0;
        // FDC-protected rules also report precedence - the runtime override
        // keeps the FDC in charge instead of the claiming card
        if (protectedRule)
            resolution.precedenceRequired = true;

        result.push_back(resolution);
    }

    return result;
}

/// Split-phase OUT tap, claimed port: forward the RAW port write to the
/// full-decode observer before the model decode - the observer sees the cycle
/// no matter which device the model decode attributes it to. The first claim
/// in slot order is the exact 16-bit observer, then the low-byte one (every
/// high-byte alias of a registered low byte reaches the card: guest
/// `out (n),a` forms put A in the high byte).
void PortDecoder::NotifyClaimedOut(uint16_t port, uint8_t value)
{
    if (const slots::ClaimEntry* entry = _fullDecodeClaims.FirstMatch(port))
        entry->owner->portDeviceOutMethod(port, value);
}

/// Z80 IN tap, claimed port: query the full-decode observer for the RAW port read.
/// Returns the observer's bus value (0xFF when none) and sets handled=true
/// when an observer drives the bus, claimsBus=true when it claims the read
/// over a model-decoded device (armed card, portDeviceClaimsRead). Z80::in()
/// applies the value with legacy-device priority unless the observer claims
/// the bus, and suppresses the floating bus override for handled ports.
uint8_t PortDecoder::NotifyClaimedIn(uint16_t port, bool& handled, bool& claimsBus)
{
    uint8_t result = 0xFF;
    handled = false;
    claimsBus = false;

    const slots::ClaimEntry* entry = _fullDecodeClaims.FirstMatch(port);
    if (PortDevice* observer = entry ? entry->owner : nullptr)
    {
        result = observer->portDeviceInMethod(port);
        handled = true;
        claimsBus = observer->portDeviceClaimsRead(port);
    }

    // Cache the observer's bus value for the claim override inside
    // DecodePortIn (single read of a stateful card register - see
    // _lastFullDecodeInValue)
    _lastFullDecodeInValue = result;

    return result;
}

/// ReadCycle, claimed port: the card's tap, the board's decode and the shared-bus rule R6 in one pass (see
/// ReadCycle in portdecoder.h)
uint8_t PortDecoder::ReadClaimedCycle(uint16_t port, uint16_t pc, bool& cardDrove)
{
    // The one claim lookup of the cycle: the first card in slot order (the
    // exact 16-bit observer before the low-byte one) drives the bus
    const slots::ClaimEntry* entry = _fullDecodeClaims.FirstMatch(port);
    if (entry && entry->slot >= kSlotCardSlotBase) [[unlikely]]
        return ReadSlotCardCycle(port, pc, cardDrove);
    PortDevice* card = entry ? entry->owner : nullptr;
    uint8_t cardValue = 0xFF;
    bool claimsBus = false;
    cardDrove = card != nullptr;
    if (card)
    {
        cardValue = card->portDeviceInMethod(port);
        claimsBus = card->portDeviceClaimsRead(port);
    }

    // The card's value for the board's claim override (the card is never
    // read twice: a second read would corrupt stateful status registers)
    _lastFullDecodeInPort = port;
    _lastFullDecodeInValue = cardValue;

    // Does a low-byte card stand the board decode down: decided here, applied
    // by the decoder's OverrideDecodeForFullDecodeClaim
    bool standDown = false;
    if (entry && entry->mask == kLowByteObserverMask)
        standDown = claimsBus;
    else if (entry)
        standDown = LowByteCardStandsDown(port, /*isRead*/ true);
    _claimCycle = { port, true, standDown };

    uint8_t result = DecodePortIn(port, pc);
    _claimCycle.active = false;

    // Shared read cycle, legacy-device priority (R6): when the board decode
    // already handed the port to a device (ULA/AY/FDC...), that device's value
    // IS the bus value - the card's data is discarded (its access side
    // effects still happened above). Two exceptions drive the bus with the
    // card's value: an otherwise-undecoded port (the floating bus is
    // suppressed for it, so the card value replaces the 0xFF placeholder) and
    // a CLAIMED port - an armed card overriding the legacy mirror
    // (ZXM-MoonSound wave data at #7F once OPL4 NEW is set;
    // MoonService-verified behaviour).
    if (cardDrove && (claimsBus || !_lastPortDecoded))
        result = cardValue;

    return result;
}

/// WriteCycle, claimed port: the card sees the write first, then the board decodes it
void PortDecoder::WriteClaimedCycle(uint16_t port, uint8_t value, uint16_t pc)
{
    // The one claim lookup of the cycle (exact observer before the low-byte one)
    const slots::ClaimEntry* entry = _fullDecodeClaims.FirstMatch(port);
    if (entry && entry->slot >= kSlotCardSlotBase) [[unlikely]]
    {
        WriteSlotCardCycle(port, value, pc);
        return;
    }
    bool standDown = false;
    if (entry)
    {
        entry->owner->portDeviceOutMethod(port, value);
        // Every write to a low-byte card's port stands the board decode down
        standDown = entry->mask == kLowByteObserverMask || LowByteObserver(port) != nullptr;
    }
    _claimCycle = { port, true, standDown };

    DecodePortOut(port, value, pc);
    _claimCycle.active = false;
}

bool PortDecoder::RegisterSelfDecodingDevice(PortDevice* device)
{
    if (!device)
        return false;
    for (const slots::ClaimEntry& entry : _selfDecodingClaims.Entries())
    {
        if (entry.owner == device)
            return false;
    }

    // Control path: the device's claims, one slot, registration order kept by the table's sequence
    for (const PortMaskMatch& claim : device->selfDecodingClaims())
    {
        slots::ClaimEntry entry;
        entry.mask = claim.mask;
        entry.match = claim.match;
        entry.owner = device;
        _selfDecodingClaims.Add(entry);
    }
    _selfDecodingClaims.Build();
    return true;
}

void PortDecoder::UnregisterSelfDecodingDevice(PortDevice* device)
{
    if (device && _selfDecodingClaims.RemoveOwner(device))
        _selfDecodingClaims.Build();
}

/// DispatchSelfDecodingOut, claimed port: every device whose claim covers the
/// port, in registration order, until one takes it (tryClaimOut). A device is
/// asked once however many of its claims cover the port
bool PortDecoder::DispatchClaimedSelfDecodingOut(uint16_t rawPort, uint8_t value)
{
    const PortDevice* asked = nullptr;
    return _selfDecodingClaims.ForEachMatch(rawPort, [&](const slots::ClaimEntry& entry)
    {
        if (entry.owner == asked)
            return false;
        asked = entry.owner;
        return entry.owner->tryClaimOut(rawPort, value);
    });
}

bool PortDecoder::DispatchClaimedSelfDecodingIn(uint16_t rawPort, uint8_t& outValue)
{
    const PortDevice* asked = nullptr;
    return _selfDecodingClaims.ForEachMatch(rawPort, [&](const slots::ClaimEntry& entry)
    {
        if (entry.owner == asked)
            return false;
        asked = entry.owner;
        return entry.owner->tryClaimIn(rawPort, outValue);
    });
}

/// Pass port IN operation to the peripheral device registered to handle specified port
/// \param port Specified port address
/// \return Value for the specified port returned by peripheral device (if exists). Otherwise #FF
uint8_t PortDecoder::PeripheralPortIn(uint16_t port)
{
    uint8_t result = 0xFF;

    if (PortDevice* device = PeripheralDevice(port))
    {
        // Peripheral registered to handle port event found
        result = device->portDeviceInMethod(port);
        _lastPortDecoded = true;
    }
    else
    {
        // No peripheral to handle this port IN available

        // Determine RAM/ROM page where code executed from
        // (pCore may be absent in unit-test contexts)
        uint16_t pc = _context->pCore ? _context->pCore->GetZ80()->m1_pc : 0;  // Use IN command PC, not the next one (z80->pc)
        MLOGWARNING("[In] [PC:%04X%s] Port: %02X - no peripheral device to handle", pc, GetPCAddressLocator(pc).c_str(),
                    port);
    }

    return result;
}

/// Pass port OUT operation to the peripheral device registered to handle specified port
/// \param port Specified port address
/// \param value Value to output into specified port
void PortDecoder::PeripheralPortOut(uint16_t port, uint8_t value)
{
    if (PortDevice* device = PeripheralDevice(port))
    {
        // Peripheral registered to handle port event found
        device->portDeviceOutMethod(port, value);
    }
    else
    {
        // No peripheral to handle this port OUT available

        // Determine RAM/ROM page where code executed from
        // (pCore may be absent in unit-test contexts)
        uint16_t pc = _context->pCore ? _context->pCore->GetZ80()->m1_pc : 0;  // Use OUT command PC, not the next one (z80->pc)
        MLOGWARNING("[Out] [PC:%04X%s] Port: %02X; Value: %02X - no peripheral device to handle", pc,
                    GetPCAddressLocator(pc).c_str(), port, value);
    }
}

/// endregion </Interaction with peripherals>

/// region <Privileged operations for snapshot loading / debug>

/// Unlock port 7FFD paging for snapshot loading or debug sessions: the lock is
/// the latch's bit 5 (IsPagingLocked), so clearing it lets Port_7FFD_Out() accept writes
void PortDecoder::UnlockPaging()
{
    if (_state)
    {
        _state->p7FFD &= ~PORT_7FFD_LOCK;
        MLOGINFO("Port 7FFD paging unlocked for snapshot/debug");
    }
}

/// Lock port 7FFD paging (for emulation accuracy or testing) by setting the
/// latch's lock bit
void PortDecoder::LockPaging()
{
    if (_state)
    {
        _state->p7FFD |= PORT_7FFD_LOCK;
        MLOGINFO("Port 7FFD paging locked");
    }
}

/// endregion </Privileged operations for snapshot loading / debug>

/// region <Debug information>

void PortDecoder::MuteLoggingForPort(uint16_t port)
{
    _loggingMutePorts.insert(port);
}

void PortDecoder::UnmuteLoggingForPort(uint16_t port)
{
    auto item = _loggingMutePorts.find(port);

    if (item != _loggingMutePorts.end())
    {
        _loggingMutePorts.erase(item);
    }
}

std::string PortDecoder::DumpPortValue(uint16_t refPort, uint16_t port, uint8_t value, uint16_t pc, const char* comment)
{
    std::string result;

    std::string pcString;
    if (pc == 0x0000)
    {
        // Port triggered during reset / debug
        pcString = "<Init>";
    }
    else
    {
        // Determine RAM/ROM page where code executed from
        std::string currentMemoryPage = GetPCAddressLocator(pc);

        pcString = StringHelper::Format("PC:0x%04X%s", pc, currentMemoryPage.c_str());
    }

    if (comment != nullptr)
    {
        result = StringHelper::Format("[Out] [%s] Port #%04X, decoded as #%04X value: 0x%02X (%s)", pcString.c_str(),
                                      port, refPort, value, comment);
    }
    else
    {
        result = StringHelper::Format("[Out] [%s] Port #%04X, decoded as #%04X value: 0x%02X", pcString.c_str(), port,
                                      refPort, value);
    }

    return result;
}

std::string PortDecoder::Dump_FE_value(uint8_t value)
{
    uint8_t borderColor = value & 0b000'00111;
    bool beeperBit = value & 0b0001'0000;
    std::string colorText = Screen::GetColorName(borderColor);

    std::string result =
        StringHelper::Format("Border color: %d (%s); Beeper: %d", borderColor, colorText.c_str(), beeperBit);

    return result;
}

/// endregion </Debug information>

/// region <Slot-built cards>

void PortDecoder::ConfigureSlotBus(slots::Arbitration arbitration, slots::ReadRule readRule,
                                   std::span<const slots::PortClaim> boardPorts,
                                   std::span<const slots::BuiltInDef> builtIns)
{
    _fullDecodeClaims.Configure(arbitration, readRule, boardPorts);
    _fullDecodeClaims.ClearBuiltIns();
    for (const slots::BuiltInDef& builtIn : builtIns)
        _fullDecodeClaims.AddBuiltIn(builtIn.id, builtIn.claims);
    RebuildFullDecodeClaims();
}

void PortDecoder::AttachSlotCard(PortDevice* card, std::span<const slots::PortClaim> claims, uint8_t slotOrder,
                                 slots::CycleDetection detection)
{
    if (!card)
        return;
    const uint8_t slot = std::max(slotOrder, kSlotCardSlotBase);
    for (const slots::PortClaim& claim : claims)
        _fullDecodeClaims.Add(slots::MakeClaimEntry(claim, slot, card, detection));
    RebuildFullDecodeClaims();
}

void PortDecoder::DetachSlotCard(PortDevice* card)
{
    if (card && _fullDecodeClaims.RemoveOwner(card))
        RebuildFullDecodeClaims();
}

void PortDecoder::SetBuiltInRemoved(const char* builtInId)
{
    _fullDecodeClaims.SetBuiltInRemoved(builtInId);
}

void PortDecoder::BindSlotSignals(const slots::IClaimSignals* claimSignals)
{
    _fullDecodeClaims.BindSignals(claimSignals);
}

bool PortDecoder::IsBuiltInShadowed(const char* builtInId) const
{
    const auto* builtIn = _fullDecodeClaims.FindBuiltIn(builtInId);   // auto: Qt units define `slots`
    return builtIn != nullptr && builtIn->shadowed;
}

/// ReadCycle, a port whose first claim is a slot-built card's: the claim table resolves the cycle (which cards see
/// it, IORQGE, the bus arbitration, the read rule); the board's decode is its board side
uint8_t PortDecoder::ReadSlotCardCycle(uint16_t port, uint16_t pc, bool& cardDrove)
{
    const SlotCycleGate gate = SlotCardGate(port, true);
    if (!gate.connected)
    {
        // The connector carries nothing: the board's alone, as on a port no card claims
        cardDrove = false;
        return DecodePortIn(port, pc);
    }
    bool boardRan = false;
    bool boardDrove = false;
    uint8_t boardValue = 0xFF;
    const slots::ReadResult read = _fullDecodeClaims.Read(port, [&](slots::BoardCycle, uint8_t& value) {
        // The board decodes as if no card were fitted (no machine with an UlaOnly bus fits slot-built cards yet:
        // UlaSilenced runs the whole decode too). Its claim override must not stand down for the card's low-byte
        // claims: they are not legacy observers
        boardRan = true;
        _claimCycle = { port, true, false };
        value = DecodePortIn(port, pc);
        _claimCycle.active = false;
        boardDrove = _lastPortDecoded;
        // A chip out of its socket drives nothing, whatever the board's decode says about the port
        if (boardDrove && _fullDecodeClaims.IsRemovedBuiltInRead(port))
        {
            boardDrove = false;
            _lastPortDecoded = false;
        }
        boardValue = value;
        return boardDrove;
    }, !gate.iorq);
    cardDrove = read.drivers > (boardDrove ? 1 : 0);
    uint8_t value = read.value;
    if (!gate.byReadRule && boardRan)
    {
        // The machine's own read mux (the Next's: the board's response first, the connector's data ANDed in or alone)
        const uint8_t cards = cardDrove ? read.cardsValue : 0xFF;
        const bool cardsUsed = boardDrove ? gate.cardsWithBoard : gate.cardsAlone;
        value = boardDrove ? static_cast<uint8_t>((gate.boardData ? boardValue : 0xFF) & (cardsUsed ? cards : 0xFF))
                           : (cardsUsed ? cards : 0xFF);
        cardDrove = cardDrove && cardsUsed;
    }
    if (!boardRan)
    {
        // A card's IORQGE hid the cycle from the board (CardWins): the board saw nothing, the CPU's access is still
        // traced and still meets its breakpoints
        _lastPortDecoded = false;
        PortDecodeDisposition disp;
        disp.wasFullDecodeClaimed = true;
        OnPortInComplete(port, read.value, pc, disp);
    }
    _lastFullDecodeInPort = port;
    _lastFullDecodeInValue = value;
    return value;
}

/// WriteCycle, a port whose first claim is a slot-built card's: every card that sees the write gets it, the board
/// unless a card's IORQGE hides the cycle
void PortDecoder::WriteSlotCardCycle(uint16_t port, uint8_t value, uint16_t pc)
{
    const SlotCycleGate gate = SlotCardGate(port, false);
    if (!gate.connected)
    {
        DecodePortOut(port, value, pc);
        return;
    }
    bool boardRan = false;
    _fullDecodeClaims.Write(port, value, [&](slots::BoardCycle) {
        boardRan = true;
        _claimCycle = { port, true, false };
        DecodePortOut(port, value, pc);
        _claimCycle.active = false;
    }, !gate.iorq);
    if (!boardRan)
    {
        PortDecodeDisposition disp;
        disp.wasFullDecodeClaimed = true;
        OnPortOutComplete(port, value, pc, disp);
    }
}

/// endregion </Slot-built cards>
