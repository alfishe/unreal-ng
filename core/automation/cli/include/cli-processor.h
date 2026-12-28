#pragma once

#include <functional>

#include <emulator/emulator.h>
#include "emulator/execution/executionarbiter.h"
#include "common/uuid.h"
#include <emulator/emulatormanager.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform-sockets.h"

namespace monitoring
{
struct Reply;
}

struct StateNode;
struct BreakpointSpec;
class BreakpointManager;
class EmulatorContext;

/**
 * @brief Session context for a client connection
 */
class ClientSession
{
public:
    ClientSession(SOCKET clientSocket) : _clientSocket(clientSocket), _shouldClose(false) {}

    SOCKET GetSocket() const
    {
        return _clientSocket;
    }


    // Send a response to the client
    void SendResponse(const std::string& message) const;

    // Format string for terminal output - replaces \n with NEWLINE constant
    static std::string FormatForTerminal(const std::string& text);

    // Mark session for closure
    void MarkForClosure()
    {
        _shouldClose = true;
    }

    // Check if session should be closed
    bool ShouldClose() const
    {
        return _shouldClose;
    }

private:
    SOCKET _clientSocket;
    bool _shouldClose;                // Flag indicating session should be closed
};

/**
 * @brief CLI processor that handles all command processing for a client session
 */
class CLIProcessor
{
public:
    // Newline constant (using CRLF for all platforms)
    static constexpr const char* NEWLINE = "\r\n";
    // Define a member function pointer type for command handlers
    using CommandHandler = void (CLIProcessor::*)(const ClientSession&, const std::vector<std::string>&);

    CLIProcessor();
    virtual ~CLIProcessor();

    // Process a command from a client
    void ProcessCommand(ClientSession& session, const std::string& command);

    // Initialize the processor without sending any response
    void InitializeProcessor();

    // Set the current emulator reference
    void SetEmulator(std::shared_ptr<Emulator> emulator)
    {
        _emulator = emulator;
    }

private:
    // Command handlers
    void HandleHelp(const ClientSession& session, const std::vector<std::string>& args);
    void HandleStatus(const ClientSession& session, const std::vector<std::string>& args);
    void HandleList(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSelect(const ClientSession& session, const std::vector<std::string>& args);
    void HandleReset(const ClientSession& session, const std::vector<std::string>& args);
    void HandleNmi(const ClientSession& session, const std::vector<std::string>& args);
    void HandleOps(const ClientSession& session, const std::vector<std::string>& args);  // operation log
    void HandleMni(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSwitch(const ClientSession& session, const std::vector<std::string>& args);
    void HandlePause(const ClientSession& session, const std::vector<std::string>& args);
    void HandleResume(const ClientSession& session, const std::vector<std::string>& args);
    void HandleCreate(const ClientSession& session, const std::vector<std::string>& args);
    /// preset <model> [name=value ...]: a preset machine in one call (MachinePreset, core/src/emulator/preset/machinepreset.h)
    void HandleLab(const ClientSession& session, const std::vector<std::string>& args);
    void HandleStepIn(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSteps(const ClientSession& session, const std::vector<std::string>& args);
    void HandleStepOver(const ClientSession& session, const std::vector<std::string>& args);
    void HandleStepOut(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSkipUntil(const ClientSession& session, const std::vector<std::string>& args);
    /// Frame watches (cli-processor-watch.cpp): run_until key=value ..., watch add|list|del
    void HandleRunUntil(const ClientSession& session, const std::vector<std::string>& args);
    void HandlePlan(const ClientSession& session, const std::vector<std::string>& args);
    void HandleWatch(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunTStates(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunToScanline(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunNScanlines(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunToPixel(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunToInterrupt(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunFrame(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunFrames(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRunNCycles(const ClientSession& session, const std::vector<std::string>& args);
    /// The paced run (core RunPacer): pace [show|presets|set|interval|next|prev|start|stop|toggle|step]
    void HandlePace(const ClientSession& session, const std::vector<std::string>& args);
    void HandleMemory(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRtc(const ClientSession& session, const std::vector<std::string>& args);
    /// Automation session (execution arbiter design §6a): `session take [name]`, `session release`, `session`
    void HandleSession(const ClientSession& session, const std::vector<std::string>& args);
    /// Companion clients (docs/inprogress/2026-10-16-companion-client): `companion auth <token>`, `logout`, `list`,
    /// `revoke <id|name|all|me>`, `take-back`, `allow-again`, `companion` (status) - cli-processor-companion.cpp
    void HandleCompanion(const ClientSession& session, const std::vector<std::string>& args);
    /// ZX-Evo flash ROM: the saved flash (status, save, discard) - cli-processor-romflash.cpp
    void HandleRomFlash(const ClientSession& session, const std::vector<std::string>& args);
    void HandleIsa(const ClientSession& session, const std::vector<std::string>& args);
    static std::string RtcReportText(EmulatorContext* context);
    static std::string IsaReportText(EmulatorContext* context);
    void HandleNetwork(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRegisters(const ClientSession& session, const std::vector<std::string>& args);

    // Memory command helpers
    void ShowMemoryHelp(const ClientSession& session);
    void HandleMemoryRead(const ClientSession& session, Memory* memory, const std::vector<std::string>& args);
    void HandleMemoryWrite(const ClientSession& session, Memory* memory, const std::vector<std::string>& args);
    void HandleMemoryDump(const ClientSession& session, Memory* memory, const std::vector<std::string>& args);
    void HandleMemorySave(const ClientSession& session, Memory* memory, const std::vector<std::string>& args);
    void HandleMemoryLoad(const ClientSession& session, Memory* memory, const std::vector<std::string>& args);
    void HandleMemoryFill(const ClientSession& session, Memory* memory, const std::vector<std::string>& args);
    void HandleMemoryInfo(const ClientSession& session, Memory* memory);
    void HandleMemoryMap(const ClientSession& session, Memory* memory, const CONFIG& config, const std::vector<std::string>& args);
    void HandleFind(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDebugSnapshot(const ClientSession& session, const std::vector<std::string>& args);
    void HandlePortOut(const ClientSession& session, const std::vector<std::string>& args);
    void HandleNext(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDebugWait(const ClientSession& session, const std::vector<std::string>& args);
    void HandlePcHistory(const ClientSession& session, const std::vector<std::string>& args);
    void HandleTimeline(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSelectedCpu(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDebugTargets(const ClientSession& session, const std::vector<std::string>& args);
    /// card_run_to <until> [value] [--cpu gs|ms]: a card CPU's run to a moment (RunControl::CardRunTo)
    void HandleCardRunTo(const ClientSession& session, const std::vector<std::string>& args);
    // Device boards: board list | board <id> [values] | board <id> <action> [arg] (core DebugBoards)
    void HandleBoard(const ClientSession& session, const std::vector<std::string>& args);
    /// Another surface holds run control: answers the claim message and returns true (tdd §5, F5)
    bool RunControlHeld(const ClientSession& session, const std::shared_ptr<Emulator>& emulator);
    void DumpZ80Memory(const ClientSession& session, Memory* memory, uint16_t address, uint16_t length);
    void DumpPhysicalPage(const ClientSession& session, Memory* memory, int pageType, uint16_t page, uint16_t offset, uint16_t length);
    void WriteToPhysicalPage(const ClientSession& session, Memory* memory, int pageType, uint16_t page, uint16_t offset, const std::vector<uint8_t>& bytes);

    // Breakpoint command handlers
    void HandleBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPList(const ClientSession& session, const std::vector<std::string>& args);
    void HandleWatchpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPHits(const ClientSession& session, const std::vector<std::string>& args);
    void HandlePortBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleNextRegBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBeamBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleMagicBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleCopperBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPClear(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPGroup(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPActivate(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPDeactivate(const ClientSession& session, const std::vector<std::string>& args);
    void HandleKeyBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleEventBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleChipRegisterBreakpoint(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPToggle(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPNote(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBPCondition(const ClientSession& session, const std::vector<std::string>& args);
    void HandleCallback(const ClientSession& session, const std::vector<std::string>& args);
    /// bpon / bpoff / bpclear / bptoggle on a selection BreakpointSelection names (a kind such as nextreg, beam, keyboard;
    /// group:<name>); false when `text` is not one (the caller answers)
    bool ApplyBreakpointSelection(const ClientSession& session, BreakpointManager& manager, const std::string& text,
                                  const char* verb);

    void HandleOpen(const ClientSession& session, const std::vector<std::string>& args);
    void HandleExit(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDummy(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDebugMode(const ClientSession& session, const std::vector<std::string>& args);
    void HandleMemCounters(const ClientSession& session, const std::vector<std::string>& args);
    void HandleCallTrace(const ClientSession& session, const std::vector<std::string>& args);
    void HandleFeature(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDisasm(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDisasmPage(const ClientSession& session, const std::vector<std::string>& args);

    // Label/symbol management
    void HandleLabel(const ClientSession& session, const std::vector<std::string>& args);
    void HandleLabels(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSymbols(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSymbolVerb(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);

    // Assembler and source-listing commands
    void HandleAssemble(const ClientSession& session, const std::vector<std::string>& args);
    void HandleAsm(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSignature(const ClientSession& session, const std::vector<std::string>& args);
    void HandleListing(const ClientSession& session, const std::vector<std::string>& args);

    // Analysis command handlers (screen digest, beam, frame cost, analyzers)
    void HandleDigest(const ClientSession& session, const std::vector<std::string>& args);
    void HandlePorts(const ClientSession& session, const std::vector<std::string>& args);
    void HandlePaging(const ClientSession& session, const std::vector<std::string>& args);
    void HandleBeam(const ClientSession& session, const std::vector<std::string>& args);
    void HandleVideo(const ClientSession& session, const std::vector<std::string>& args);
    void HandleVideoTemporal(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleVideoWindow(const ClientSession& session, const std::vector<std::string>& args);
    void HandleVideoWindowRecord(const ClientSession& session, const std::vector<std::string>& args);
    void HandleVideoViewport(const ClientSession& session, Emulator& emulator, const std::vector<std::string>& args);
    void HandleFrameCost(const ClientSession& session, const std::vector<std::string>& args);
    void HandleCoverage(const ClientSession& session, const std::vector<std::string>& args);
    void HandleAnalysis(const ClientSession& session, const std::vector<std::string>& args);  // analysis layers (L0 facts)
    void HandleJobs(const ClientSession& session, const std::vector<std::string>& args);  // long verbs as jobs (S2)
    void HandleMarkup(const ClientSession& session, const std::vector<std::string>& args);    // memory markup
    void HandleCpuProfile(const ClientSession& session, const std::vector<std::string>& args);  // CPU time profile (profilecontrol.h)
    void HandleInvariants(const ClientSession& session, const std::vector<std::string>& args);  // live invariants (invariantcontrol.h)
    void HandlePeephole(const ClientSession& session, const std::vector<std::string>& args);    // peephole hints (peepholecontrol.h)
    void HandleIrq(const ClientSession& session, const std::vector<std::string>& args);         // frame INT diagnostics (irqcontrol.h)
    void HandleWaits(const ClientSession& session, const std::vector<std::string>& args);       // wait accounting (waitscontrol.h)
    void HandleAyLog(const ClientSession& session, const std::vector<std::string>& args);
    void HandleAudioCapture(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSectionTimer(const ClientSession& session, const std::vector<std::string>& args);  // section timing (sectiontimeranalyzer.h)
    void HandleMixer(const ClientSession& session, const std::vector<std::string>& args);
    void HandleVideoRecord(const ClientSession& session, const std::vector<std::string>& args);
    void HandleRecent(const ClientSession& session, const std::vector<std::string>& args);

    // Interpreter control command handlers (Python)
    void HandlePython(const ClientSession& session, const std::vector<std::string>& args);
    void executePythonCode(const ClientSession& session, const std::string& code);
    void executePythonFile(const ClientSession& session, const std::string& path);
    void showPythonStatus(const ClientSession& session);
    void stopPythonExecution(const ClientSession& session);
    void ShowPythonHelp(const ClientSession& session);

    // Interpreter control command handlers (Lua)
    void HandleLua(const ClientSession& session, const std::vector<std::string>& args);
    void executeLuaCode(const ClientSession& session, const std::string& code);
    void executeLuaFile(const ClientSession& session, const std::string& path);
    void showLuaStatus(const ClientSession& session);
    void stopLuaExecution(const ClientSession& session);
    void ShowLuaHelp(const ClientSession& session);

    // BASIC command handlers
    void HandleBasic(const ClientSession& session, const std::vector<std::string>& args);

    // Analyzer command handlers
    void HandleAnalyzer(const ClientSession& session, const std::vector<std::string>& args);

    // Profiler command handlers
    void HandleProfiler(const ClientSession& session, const std::vector<std::string>& args);
    void ShowProfilerHelp(const ClientSession& session);
    void ShowProfilerOpcodeHelp(const ClientSession& session);
    void HandleProfilerOpcodeStart(const ClientSession& session, EmulatorContext* context, class OpcodeProfiler* profiler);
    void HandleProfilerOpcodeStop(const ClientSession& session, class OpcodeProfiler* profiler);
    void HandleProfilerOpcodeClear(const ClientSession& session, class OpcodeProfiler* profiler);
    void HandleProfilerOpcodeStatus(const ClientSession& session, class OpcodeProfiler* profiler);
    void HandleProfilerOpcodeCounters(const ClientSession& session, class OpcodeProfiler* profiler, size_t limit);
    void HandleProfilerOpcodeTrace(const ClientSession& session, class OpcodeProfiler* profiler, size_t count);
    void HandleProfilerOpcodeSave(const ClientSession& session, class OpcodeProfiler* profiler, const std::string& path);
    void HandleProfilerMemory(const ClientSession& session, const std::vector<std::string>& args);
    void HandleProfilerCalltrace(const ClientSession& session, const std::vector<std::string>& args);
    void HandleProfilerAll(const ClientSession& session, const std::vector<std::string>& args);

    // Port trace command handlers (runtime feature "porttrace")
    void HandlePortTrace(const ClientSession& session, const std::vector<std::string>& args);
    void ShowPortTraceHelp(const ClientSession& session);

    // TS-Conf VDAC2 card (FT812) command handlers: bus capture
    void HandleVdac2(const ClientSession& session, const std::vector<std::string>& args);
    void HandleDisplayLog(const ClientSession& session, const std::vector<std::string>& args);  // FT812 display log (displaylogcontrol.h)
    // Bus analyzer (cli-processor-bus.cpp)
    void HandleBus(const ClientSession& session, const std::vector<std::string>& args);
    void ShowBusHelp(const ClientSession& session);
    void HandleVdac2Metrics(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void ShowVdac2Help(const ClientSession& session);
    // TS-Conf VDAC4 board (Tang + ESP32-S3) state (cli-processor-vdac4.cpp)
    void HandleVdac4(const ClientSession& session, const std::vector<std::string>& args);
    void HandleVdac4EspMemory(const ClientSession& session, const std::vector<std::string>& args);
    void ShowVdac4Help(const ClientSession& session);


    // Settings command handlers
    void HandleSetting(const ClientSession& session, const std::vector<std::string>& args);

    // State inspection command handlers
    void HandleState(const ClientSession& session, const std::vector<std::string>& args);
    void HandleStateMemory(const ClientSession& session, EmulatorContext* context);
    void HandleStateMemoryRAM(const ClientSession& session, EmulatorContext* context);
    void HandleStateMemoryROM(const ClientSession& session, EmulatorContext* context);
    void HandleStateScreen(const ClientSession& session, EmulatorContext* context);
    void HandleStateScreenVerbose(const ClientSession& session, EmulatorContext* context);
    void HandleStateScreenMode(const ClientSession& session, EmulatorContext* context);
    void HandleStateScreenFlash(const ClientSession& session, EmulatorContext* context);
    void HandleStateScreenAttributes(const ClientSession& session, EmulatorContext* context);

    // Audio state handlers
    void HandleStateAudio(const ClientSession& session, EmulatorContext* context);
    void HandleStateAudioAY(const ClientSession& session, EmulatorContext* context);
    void HandleStateAudioAYIndex(const ClientSession& session, EmulatorContext* context, const std::string& indexStr);
    void HandleStateAudioAYRegister(const ClientSession& session, EmulatorContext* context, const std::string& chipStr,
                                    const std::string& regStr);
    void HandleStateAudioBeeper(const ClientSession& session, EmulatorContext* context);
    void HandleStateAudioFM(const ClientSession& session, EmulatorContext* context, const std::string& chipArg);
    void HandleStateFdc(const ClientSession& session, EmulatorContext* context);
    void HandleStateContention(const ClientSession& session, EmulatorContext* context);
    void HandleStateAudioGS(const ClientSession& session, EmulatorContext* context, const std::string& optionArg);

    // GS coprocessor triage: activity counters + opt-in port/DAC event trace
    void HandleGSPortTrace(const ClientSession& session, const std::vector<std::string>& args);
    // GS card control: reset/reset_card/nmi/send_command/send_data/read_status/
    // read_data/switch_personality/dump_module - same actions as the WebAPI
    // /control/audio/gs endpoint and the MCP gs_* tool actions
    void HandleGS(const ClientSession& session, const std::vector<std::string>& args);
    void HandleStateAudioCovox(const ClientSession& session, EmulatorContext* context);
    void HandleStateAudioChannels(const ClientSession& session, EmulatorContext* context);

    // Keyboard injection command handlers
    void HandleKey(const ClientSession& session, const std::vector<std::string>& args);
    void ShowKeyHelp(const ClientSession& session);
    void HandleKeyPress(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleKeyRelease(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleKeySet(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleKeyTap(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleKeyCombo(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleKeyMacro(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleKeyType(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleKeyList(const ClientSession& session);
    void HandleKeyClear(const ClientSession& session, EmulatorContext* context);

    // Kempston Mouse injection command handlers (cli-processor-mouse.cpp)
    void HandleMouse(const ClientSession& session, const std::vector<std::string>& args);
    void ShowMouseHelp(const ClientSession& session);

    // Kempston joystick injection command handlers (cli-processor-joystick.cpp)
    void HandleJoystick(const ClientSession& session, const std::vector<std::string>& args);
    void ShowJoystickHelp(const ClientSession& session);


    // Instance management command handlers
    void HandleStart(const ClientSession& session, const std::vector<std::string>& args);
    void HandleZXPoly(const ClientSession& session, const std::vector<std::string>& args);
    void HandleStop(const ClientSession& session, const std::vector<std::string>& args);
    void HandleModels(const ClientSession& session, const std::vector<std::string>& args);
    /// machines [all]: the machines grouped family -> machine -> RAM size (MachineCatalog)
    void HandleMachines(const ClientSession& session, const std::vector<std::string>& args);
    /// model <name> [--ram <kb>] [--stranded save|discard|keep]: switch the
    /// selected emulator's model; the media follow (ModelSwitch)
    void HandleModel(const ClientSession& session, const std::vector<std::string>& args);

    // Helper method to get the currently selected emulator
    std::shared_ptr<Emulator> GetSelectedEmulator(const ClientSession& session);

    // Helper method to resolve emulator from optional argument or stateless auto-selection
    // If args is not empty and first arg is an ID/index, resolves that emulator
    // Otherwise uses GetSelectedEmulator logic
    std::shared_ptr<Emulator> ResolveEmulator(const ClientSession& session, const std::vector<std::string>& args,
                                              std::string& errorMessage);

    // Universal address parsing method for memory addresses and port numbers
    // Returns true if parsing was successful, false otherwise
    // The parsed address is stored in the 'result' parameter
    // maxValue specifies the maximum allowed value (default: 0xFFFF for 16-bit addresses)
    bool ParseAddress(const std::string& addressStr, uint16_t& result, uint16_t maxValue = 0xFFFF) const;

    // Breakpoint arguments shared by bp / wp / bport: args[addressIndex] is an address or a range "A-B", the
    // arguments from `flagsFrom` on carry --page ramN, --slot-only, --mask M, --hits N|>=N|%N anywhere; what
    // is left is the note. False with the reason in `error`
    bool ParseBreakpointArgs(const std::vector<std::string>& args, size_t addressIndex, size_t flagsFrom,
                             BreakpointSpec& spec, std::string& error) const;
    // `--cpu main|gs|ms` anywhere in a breakpoint command: taken out of `args`, the CPU in `cpu` (main without it).
    // False after the reply when the name is not one
    bool TakeCpuOption(const ClientSession& session, std::vector<std::string>& args, DebugCpuId& cpu) const;
    /// TakeCpuOption, and a card CPU named must be there now: false after the error line (with its code)
    bool TakeAvailableCpu(const ClientSession& session, Emulator& emulator, std::vector<std::string>& args,
                          DebugCpuId& cpu) const;
    /// A main-only command (`what`: "the call trace", ...) with --cpu: false after the refusal of a card CPU (code
    /// not_supported) or a bad name; `args` loses the option
    bool MainCpuOnly(const ClientSession& session, Emulator& emulator, std::vector<std::string>& args,
                     const std::string& what) const;
    // The breakpoints of that CPU (a card's: gs-debugger design §3.1)
    static BreakpointManager* BreakpointsOf(Emulator& emulator, DebugCpuId cpu);
    // `--cpu gs|ms` on registers / memory / disasm (gs-debugger design §7.1): the sound card CPU's answer, true when
    // this replied (a card CPU, a bad name, a card that is not there). `--cpu main` runs `again` without the option
    bool HandleCardCpuCommand(const ClientSession& session, Emulator& emulator, const char* command,
                              const std::vector<std::string>& args,
                              const std::function<void(const std::vector<std::string>&)>& again);
    // Adds the breakpoint and says what was set ("Breakpoint #3 set at 0x8000 ...") or why not
    std::string AddBreakpointAndDescribe(BreakpointManager& manager, const BreakpointSpec& spec, const char* what);
    /// The text of monitoring::Call breakpoint_hits: the counts and one line per recorded hit
    static std::string BreakpointHitsText(const monitoring::Reply& reply);

    // Helper method to format text for terminal output (converts \n to \r\n)
    // This ensures proper line breaks in telnet/terminal clients
    static std::string FormatForTerminal(const std::string& text);

    // Helper method to notify UI components that breakpoints have changed
    void onBreakpointsChanged();

    // Tape control command handlers
    void HandleTape(const ClientSession& session, const std::vector<std::string>& args);
    void ShowTapeHelp(const ClientSession& session);
    void HandleTapeLoad(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context,
                        const std::vector<std::string>& args);
    void HandleTapeEject(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    void HandleTapePlay(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    void HandleTapeStop(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    void HandleTapeRewind(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    void HandleTapeSeek(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context,
                        const std::vector<std::string>& args);
    void HandleTapePos(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    void HandleTapeBlocks(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    void HandleTapePause(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    void HandleTapeInfo(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);

    // Tape audio bridge (tape-audio-bridge design §7.1): pure file conversions,
    // no emulator state — no emulator needs to be selected for these two
    void HandleTapeRender(const ClientSession& session, const std::vector<std::string>& args);
    void HandleTapeImport(const ClientSession& session, const std::vector<std::string>& args);

    // Media command handlers (every slot through MediaControl)
    void HandleMedia(const ClientSession& session, const std::vector<std::string>& args);
    // ZX-bus slots: buses, slots, cards; plug / remove / set applied by a restart (cli-processor-slots.cpp, SlotControl)
    void HandleSlots(const ClientSession& session, const std::vector<std::string>& args);
    void HandleHistory(const ClientSession& session, const std::vector<std::string>& args);
    void HandleControllers(const ClientSession& session, const std::vector<std::string>& args);
    /// action [list | run <id> [value] [param=val ..]]: the core ActionRegistry (cli-processor-action.cpp)
    void HandleAction(const ClientSession& session, const std::vector<std::string>& args);
    void HandleSurface(const ClientSession& session, const std::vector<std::string>& args);
    /// streamdeck <verb>: the Stream Deck daemon's supervision, settings, pairing (companion::streamdeck::Call)
    void HandleStreamDeck(const ClientSession& session, const std::vector<std::string>& args);
    void HandleGui(const ClientSession& session, const std::vector<std::string>& args);
    /// monitor [name]: host process, clients, each instance's pace and summaries (monitoring::Call)
    void HandleMonitor(const ClientSession& session, const std::vector<std::string>& args);
    // ZX-MultiSound and its MIDI synthesizer (cli-processor-multisound.cpp, DeviceState::MultiSound / Midi, MidiControl)
    void HandleMultiSound(const ClientSession& session, const std::vector<std::string>& args);
    void HandleUltraGs(const ClientSession& session, const std::vector<std::string>& args);
    void HandleWildSound(const ClientSession& session, const std::vector<std::string>& args);
    void HandleMidi(const ClientSession& session, const std::vector<std::string>& args);
    // CD audio of the ATAPI CD drives (cli-processor-cdaudio.cpp, CdAudioControl)
    void HandleCdAudio(const ClientSession& session, const std::vector<std::string>& args);
    void ShowCdAudioHelp(const ClientSession& session);
    static std::string CdAudioStateText(const StateNode& state);
    void ShowMediaHelp(const ClientSession& session);

    // Disk control command handlers
    void HandleDisk(const ClientSession& session, const std::vector<std::string>& args);
    void ShowDiskHelp(const ClientSession& session);
    uint8_t ParseDriveParameter(const std::string& driveStr, std::string& errorMsg);
    void HandleDiskInsert(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context,
                          const std::vector<std::string>& args);
    void HandleDiskEject(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context,
                         const std::vector<std::string>& args);
    void HandleDiskInfo(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    
    // Disk inspection command handlers
    void HandleDiskList(const ClientSession& session, EmulatorContext* context);
    void HandleDiskSector(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleDiskWrite(const ClientSession& session, std::shared_ptr<Emulator> emulator, const std::vector<std::string>& args);
    void HandleDiskTrack(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleDiskSysinfo(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleDiskCatalog(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleDiskCreate(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context,
                          const std::vector<std::string>& args);

    // Snapshot control command handlers
    void HandleSnapshot(const ClientSession& session, const std::vector<std::string>& args);
    void ShowSnapshotHelp(const ClientSession& session);

    // RZX playback commands (cli-processor-rzx.cpp)
    void HandleRzx(const ClientSession& session, const std::vector<std::string>& args);
    void ShowRzxHelp(const ClientSession& session);
    void HandleSnapshotLoad(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context,
                            const std::vector<std::string>& args);
    void HandleSnapshotSave(const ClientSession& session, std::shared_ptr<Emulator> emulator, 
                            const std::vector<std::string>& args);
    void HandleSnapshotInfo(const ClientSession& session, std::shared_ptr<Emulator> emulator, EmulatorContext* context);
    /// snapshot formats - which formats this machine can be saved in right now, and why not
    void HandleSnapshotFormats(const ClientSession& session, std::shared_ptr<Emulator> emulator);
    void HandleSnapshotTransfer(const ClientSession& session, std::shared_ptr<Emulator> emulator,
                                const std::vector<std::string>& args);
    void HandleSnapshotInspect(const ClientSession& session, std::shared_ptr<Emulator> emulator,
                               const std::vector<std::string>& args);

    // Capture command handlers (OCR, screen capture, ROM text)
    void HandleCapture(const ClientSession& session, const std::vector<std::string>& args);
    void ShowCaptureHelp(const ClientSession& session);
    void HandleCaptureOCR(const ClientSession& session, std::shared_ptr<Emulator> emulator);
    void HandleCaptureScreen(const ClientSession& session, std::shared_ptr<Emulator> emulator,
                              const std::vector<std::string>& args);

    // TTD (Time-Travel Debug) command handlers
    void HandleTTD(const ClientSession& session, const std::vector<std::string>& args);
    void ShowTTDHelp(const ClientSession& session);
    void HandleTTDStatus(const ClientSession& session, EmulatorContext* context);
    void HandleTTDFileInfo(const ClientSession& session, const std::string& path);
    void HandleTTDStart(const ClientSession& session, EmulatorContext* context,
                         const std::vector<std::string>& args);
    void HandleTTDStop(const ClientSession& session, EmulatorContext* context);
    void HandleTTDJournal(const ClientSession& session, EmulatorContext* context,
                          const std::vector<std::string>& args);
    void HandleTTDHistoryLimit(const ClientSession& session, EmulatorContext* context,
                               const std::vector<std::string>& args);
    void HandleTTDInvalidate(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDSeek(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDStepBack(const ClientSession& session, EmulatorContext* context);
    void HandleTTDStepForward(const ClientSession& session, EmulatorContext* context);
    void HandleTTDResume(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDPosition(const ClientSession& session, EmulatorContext* context);
    void HandleTTDMarkers(const ClientSession& session, EmulatorContext* context);
    void HandleTTDBookmark(const ClientSession& session, EmulatorContext* context,
                           const std::vector<std::string>& args);
    void HandleTTDBranch(const ClientSession& session, EmulatorContext* context,
                         const std::vector<std::string>& args);
    void HandleTTDDump(const ClientSession& session, EmulatorContext* context,
                       const std::vector<std::string>& args);
    void HandleTTDLoad(const ClientSession& session, EmulatorContext* context,
                       const std::vector<std::string>& args);
    void HandleTTDExportClip(const ClientSession& session, EmulatorContext* context,
                             const std::vector<std::string>& args);
    void HandleTTDFindLast(const ClientSession& session, EmulatorContext* context,
                           const std::vector<std::string>& args);
    void HandleTTDPortEvents(const ClientSession& session, EmulatorContext* context,
                             const std::vector<std::string>& args);
    void HandleTTDStepInstruction(const ClientSession& session, EmulatorContext* context,
                                   const std::vector<std::string>& args);
    void HandleTTDReverseStepOver(const ClientSession& session, EmulatorContext* context,
                                  const std::vector<std::string>& args);
    void HandleTTDReverseStep(const ClientSession& session, EmulatorContext* context,
                              const std::vector<std::string>& args);
    void HandleTTDReverseContinue(const ClientSession& session, EmulatorContext* context,
                                   const std::vector<std::string>& args);
    void HandleTTDProbeFrames(const ClientSession& session, EmulatorContext* context,
                              const std::vector<std::string>& args);
    void HandleTTDTimeline(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDCauseChain(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDBacktrace(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDFindEvent(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDExplainFrame(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDInputs(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDActivity(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDWatches(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDDiffMoments(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDReplayCheck(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDSeekCheck(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDCoverage(const ClientSession& session, EmulatorContext* context,
                           const std::vector<std::string>& args);
    void HandleTTDMemoryAt(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);
    void HandleTTDPastRead(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args);

    // Command map
    std::unordered_map<std::string, CommandHandler> _commandHandlers;

    // Reference to the current emulator (if any)
    std::shared_ptr<Emulator> _emulator;
    /// The automation session this connection holds (nil: none) and its machine: ends with the connection; when the
    /// user takes control back, the next command answers revoked_by_user and the session is forgotten
    unreal::UUID _controlSession;
    std::shared_ptr<Emulator> _controlEmulator;
    /// The session holds this machine's run control
    bool HoldsControl(EmulatorContext* context) const;
    /// The automation gate (automationgate.h): a command that changes the machine without a session opens one
    /// implicitly for this connection (it ends with the connection). False: refused, the answer is sent
    bool PassAutomationGate(const ClientSession& session, const std::string& command,
                            const std::vector<std::string>& args);
    /// Who asks, for the execution arbiter: this connection's session when it holds control, else the CLI
    execution::Requester CliRequester(EmulatorContext* context) const;
    /// The companion this connection acts as (`companion auth`); "" = an ordinary connection. Looked up again per
    /// command, so a revoke takes effect at once
    std::string _companionId;
    /// The companion's gate (automationgate.h): its user actions pass without a session within its scopes; refused
    /// while a session holds the machine. False: refused, the answer is sent
    bool PassCompanionGate(const ClientSession& session, const std::string& command,
                           const std::vector<std::string>& args);

    // Flag to track if this is the first command
    bool _isFirstCommand;
};
