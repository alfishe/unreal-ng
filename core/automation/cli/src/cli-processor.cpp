#include "cli-processor.h"
#include "emulator/coordinator/machineop.h"
#include "emulator/execution/automationgate.h"
#include "emulator/execution/companionregistry.h"

#include <3rdparty/message-center/eventqueue.h>
#include <3rdparty/message-center/messagecenter.h>
#include <debugger/analyzers/basic-lang/basicextractor.h>
#include <debugger/breakpoints/breakpointmanager.h>
#include <debugger/debugmanager.h>
#include <debugger/disassembler/z80disasm.h>
#include <emulator/memory/memory.h>
#include <emulator/notifications.h>
#include <emulator/platform.h>

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "base/featuremanager.h"
#include "common/stringhelper.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memoryaccesstracker.h"
#include "emulator/platform.h"
#include "platform-sockets.h"

/// region <ClientSession>

// ClientSession implementation
void ClientSession::SendResponse(const std::string& message) const
{
    if (_clientSocket != INVALID_SOCKET)
    {
        send(_clientSocket, message.c_str(), static_cast<int>(message.length()), 0);
    }
}

std::string ClientSession::FormatForTerminal(const std::string& text)
{
    std::ostringstream result;
    
    for (size_t i = 0; i < text.length(); ++i)
    {
        char c = text[i];
        
        if (c == '\r')
        {
            // Handle CRLF (\r\n) - consume both and emit single NEWLINE
            if (i + 1 < text.length() && text[i + 1] == '\n')
            {
                ++i; // Skip the \n
            }
            result << CLIProcessor::NEWLINE;
        }
        else if (c == '\n')
        {
            // Handle LFCR (\n\r) - consume both and emit single NEWLINE
            if (i + 1 < text.length() && text[i + 1] == '\r')
            {
                ++i; // Skip the \r
            }
            result << CLIProcessor::NEWLINE;
        }
        else
        {
            result << c;
        }
    }
    
    return result.str();
}

/// endregion </ClientSession>

// CLIProcessor implementation
CLIProcessor::CLIProcessor() : _emulator(nullptr), _isFirstCommand(true)
{
    // Initialize command handlers map
    _commandHandlers = {{"help", &CLIProcessor::HandleHelp},
                        {"?", &CLIProcessor::HandleHelp},
                        {"status", &CLIProcessor::HandleStatus},
                        {"list", &CLIProcessor::HandleList},
                        {"select", &CLIProcessor::HandleSelect},
                        {"reset", &CLIProcessor::HandleReset},
                        {"ops", &CLIProcessor::HandleOps},        // Operation log (machine state coordinator)
                        {"nmi", &CLIProcessor::HandleNmi},    // Pulse the NMI line
                        {"mni", &CLIProcessor::HandleMni},    // Scorpion magic button (NMI + service monitor)
                        {"switch", &CLIProcessor::HandleSwitch},  // Front-panel switches (Profi TURBO)
                        {"pause", &CLIProcessor::HandlePause},
                        {"resume", &CLIProcessor::HandleResume},
                        {"step", &CLIProcessor::HandleStepIn},        // Always one instruction
                        {"stepin", &CLIProcessor::HandleStepIn},      // Always one instruction
                        {"steps", &CLIProcessor::HandleSteps},        // Execute 1...N instructions
                        {"stepover", &CLIProcessor::HandleStepOver},  // Execute instruction, skip calls
                        {"stepout", &CLIProcessor::HandleStepOut},      // Run until current subroutine returns
                        {"skip_until", &CLIProcessor::HandleSkipUntil},  // Fast-forward until PC reaches target
                        {"card_run_to", &CLIProcessor::HandleCardRunTo},  // A card CPU to a cycle, INT, command, main T
                        {"run_until", &CLIProcessor::HandleRunUntil},    // Whole frames until a frame watch's rules hold
                        {"plan", &CLIProcessor::HandlePlan},             // Test plans: run / validate a JSON plan
                        {"watch", &CLIProcessor::HandleWatch},           // Armed frame watches: add, list, del
                        {"watches", &CLIProcessor::HandleWatch},         // Alias for watch (list by default)
                        {"run_tstates", &CLIProcessor::HandleRunTStates},        // Run N t-states
                        {"run_to_scanline", &CLIProcessor::HandleRunToScanline}, // Run to scanline N
                        {"run_scanlines", &CLIProcessor::HandleRunNScanlines},   // Run N scanlines
                        {"run_to_pixel", &CLIProcessor::HandleRunToPixel},       // Run to next screen pixel
                        {"run_to_interrupt", &CLIProcessor::HandleRunToInterrupt}, // Run to interrupt
                        {"run_frame", &CLIProcessor::HandleRunFrame},               // Run one frame
                        {"run_frames", &CLIProcessor::HandleRunFrames},             // Run N frames
                        {"run_ncycles", &CLIProcessor::HandleRunNCycles},           // Run N CPU cycles
                        {"pace", &CLIProcessor::HandlePace},                        // The paced run (RunPacer)
                        {"memory", &CLIProcessor::HandleMemory},
                        {"session", &CLIProcessor::HandleSession},  // automation session: take / release run control
                        {"companion", &CLIProcessor::HandleCompanion},  // companion client: act as the user's hands
                        {"rtc", &CLIProcessor::HandleRtc},   // CMOS clock: report, read / write cells
                        {"cmos", &CLIProcessor::HandleRtc},
                        {"romflash", &CLIProcessor::HandleRomFlash},  // ZX-Evo flash ROM: the saved flash
                        {"isa", &CLIProcessor::HandleIsa},   // ISA slots (Sprinter): report, cycles
                        {"network", &CLIProcessor::HandleNetwork},  // Network adapters: card, sockets, virtual network
                        {"net", &CLIProcessor::HandleNetwork},
                        {"find", &CLIProcessor::HandleFind},  // Search Z80 memory for a byte pattern
                        {"debug-snapshot", &CLIProcessor::HandleDebugSnapshot},  // One coherent debugger snapshot (DebugSnapshot)
                        {"next", &CLIProcessor::HandleNext},  // ZX Spectrum Next: write a NextREG (NextRegWriteControl), `next dma` ...
                        {"out", &CLIProcessor::HandlePortOut},  // A debugger's port write through the decoder (PortWrite)
                        {"debug-wait", &CLIProcessor::HandleDebugWait},  // Long-poll on the debugger snapshot's seq
                        {"pchist", &CLIProcessor::HandlePcHistory},      // PC history with pages (PcHistory)
                        {"timeline", &CLIProcessor::HandleTimeline},     // The GS debugger's twin timeline (twintimeline.h)
                        {"selected-cpu", &CLIProcessor::HandleSelectedCpu},  // The CPU front-ends show (CpuView::SetSelected)
                        {"debug-targets", &CLIProcessor::HandleDebugTargets},  // The CPUs a debugger can name (CpuView::Targets)
                        {"board", &CLIProcessor::HandleBoard},  // Device boards (DebugBoards)
                        {"boards", &CLIProcessor::HandleBoard},
                        {"registers", &CLIProcessor::HandleRegisters},
                        {"debugmode", &CLIProcessor::HandleDebugMode},

                        // Breakpoint commands
                        {"bp", &CLIProcessor::HandleBreakpoint},          // Set execution breakpoint
                        {"break", &CLIProcessor::HandleBreakpoint},       // Alias for bp
                        {"breakpoint", &CLIProcessor::HandleBreakpoint},  // Alias for bp
                        {"bplist", &CLIProcessor::HandleBPList},          // List all breakpoints
                        {"wp", &CLIProcessor::HandleWatchpoint},          // Set memory read/write watchpoint
                        {"bport", &CLIProcessor::HandlePortBreakpoint},   // Set port breakpoint
                        {"bnextreg", &CLIProcessor::HandleNextRegBreakpoint},  // Set ZX Next register breakpoint
                        {"bbeam", &CLIProcessor::HandleBeamBreakpoint},        // Set ZX Next beam position breakpoint
                        {"bmagic", &CLIProcessor::HandleMagicBreakpoint},      // Set ZX Next magic-opcode (ED FF / DD 01) breakpoint
                        {"bcopper", &CLIProcessor::HandleCopperBreakpoint},    // Set ZX Next copper instruction breakpoint
                        {"bphits", &CLIProcessor::HandleBPHits},          // Breakpoint hit counters (reset)
                        {"bpclear", &CLIProcessor::HandleBPClear},        // Clear breakpoints
                        {"bpgroup", &CLIProcessor::HandleBPGroup},        // Manage breakpoint groups
                        {"bpon", &CLIProcessor::HandleBPActivate},        // Activate breakpoints
                        {"bpoff", &CLIProcessor::HandleBPDeactivate},     // Deactivate breakpoints
                        {"bptoggle", &CLIProcessor::HandleBPToggle},      // Toggle a selection of breakpoints
                        {"bkey", &CLIProcessor::HandleKeyBreakpoint},     // Keyboard breakpoint (the program sees a key)
                        {"bevent", &CLIProcessor::HandleEventBreakpoint}, // General Sound protocol event breakpoint
                        {"bchip", &CLIProcessor::HandleChipRegisterBreakpoint}, // sound chip register write breakpoint
                        {"bpnote", &CLIProcessor::HandleBPNote},          // Set a breakpoint's note
                        {"bpcond", &CLIProcessor::HandleBPCondition},     // Set a breakpoint's condition
                        {"callback", &CLIProcessor::HandleCallback},      // The scripts' callbacks: list, resume, remove, policy
                        {"callbacks", &CLIProcessor::HandleCallback},     // Alias for callback (list by default)

                        {"open", &CLIProcessor::HandleOpen},
                        {"exit", &CLIProcessor::HandleExit},
                        {"quit", &CLIProcessor::HandleExit},
                        {"dummy", &CLIProcessor::HandleDummy},
                        {"memcounters", &CLIProcessor::HandleMemCounters},
                        {"memstats", &CLIProcessor::HandleMemCounters},
                        {"calltrace", &CLIProcessor::HandleCallTrace},
                        {"feature", &CLIProcessor::HandleFeature},
                        {"disasm", &CLIProcessor::HandleDisasm},
                        {"disasm_page", &CLIProcessor::HandleDisasmPage},
                        {"u", &CLIProcessor::HandleDisasm},  // Shortcut like debug monitors

                        // Label/symbol commands
                        {"label", &CLIProcessor::HandleLabel},    // Single label operations
                        {"labels", &CLIProcessor::HandleLabels},  // List/filter labels
                        {"symbols", &CLIProcessor::HandleSymbols}, // Load/save symbol files

                        // Assembler and source-listing commands
                        {"assemble", &CLIProcessor::HandleAssemble},  // Assemble Z80 text into memory
                        {"asm", &CLIProcessor::HandleAsm},           // Assembler sources (asm decode ...), else assemble
                        {"signature", &CLIProcessor::HandleSignature},  // Media signatures (file, media, compare)
                        {"listing", &CLIProcessor::HandleListing},    // Source-listing navigation

                        // Analysis commands (screen digest, beam, frame cost, analyzers)
                        {"digest", &CLIProcessor::HandleDigest},              // Screen area digest (change detection)
                        {"ports", &CLIProcessor::HandlePorts},                // Static port map + live routing flags
                        {"paging", &CLIProcessor::HandlePaging},              // Tagged paging latches + bank table (P1-2)
                        {"beam", &CLIProcessor::HandleBeam},                  // Raster beam position/zone
                        {"video", &CLIProcessor::HandleVideo},                // Video debug translation (layout/pixel/address/text)
                        {"frame_cost", &CLIProcessor::HandleFrameCost},      // Halt/active frame cost stats
                        {"coverage", &CLIProcessor::HandleCoverage},          // Code coverage control/queries
                        {"analysis", &CLIProcessor::HandleAnalysis},          // Analysis layers: start/stop/status/explain
                        {"jobs", &CLIProcessor::HandleJobs},                  // Long verbs as jobs: list/status/wait/cancel/start
                        {"markup", &CLIProcessor::HandleMarkup},              // Memory markup: show/layers/mark/unmark/save
                        {"cpuprofile", &CLIProcessor::HandleCpuProfile},      // CPU time profile: start/stop/report/frames/export
                        {"invariants", &CLIProcessor::HandleInvariants},      // Live invariants: load/list/clear/violations
                        {"peephole", &CLIProcessor::HandlePeephole},          // Peephole hints: start/stop/reset/status/report
                        {"irq", &CLIProcessor::HandleIrq},                    // Frame INT diagnostics: start/stop/reset/status/report
                        {"waits", &CLIProcessor::HandleWaits},                // Wait accounting: start/stop/clear/status/report
                        {"aylog", &CLIProcessor::HandleAyLog},                // AY register-write logging
                        {"audiocapture", &CLIProcessor::HandleAudioCapture},  // Buffered stereo capture
                        {"sectiontimer", &CLIProcessor::HandleSectionTimer},  // Section timing (entry / exit markers)
                        {"mixer", &CLIProcessor::HandleMixer},                // Per-device mixer (mute, solo, volume)
                        {"videorecord", &CLIProcessor::HandleVideoRecord},    // Video recording control
                        {"recent", &CLIProcessor::HandleRecent},              // Files opened lately (RecentFiles)

                        // BASIC commands
                        {"basic", &CLIProcessor::HandleBasic},

                        // Analyzer commands
                        {"analyzer", &CLIProcessor::HandleAnalyzer},

                        // Profiler commands
                        {"profiler", &CLIProcessor::HandleProfiler},

                        // Port trace commands (runtime feature "porttrace")
                        {"port-trace", &CLIProcessor::HandlePortTrace},
                        {"porttrace", &CLIProcessor::HandlePortTrace},

                        // TS-Conf VDAC2 card (FT812): bus capture
                        {"vdac2", &CLIProcessor::HandleVdac2},
                        {"displaylog", &CLIProcessor::HandleDisplayLog},  // FT812 display log: start/stop/clear/status/report
                        // TS-Conf VDAC4 board: Tang, ESP, app state and the ESP log
                        {"vdac4", &CLIProcessor::HandleVdac4},
                        {"bus", &CLIProcessor::HandleBus},

                        // General Sound coprocessor triage (activity counters + port/DAC trace)
                        {"gsporttrace", &CLIProcessor::HandleGSPortTrace},
                        {"gs-porttrace", &CLIProcessor::HandleGSPortTrace},

                        // General Sound card control (reset/nmi/send/read/switch_personality/dump_module)
                        {"gs", &CLIProcessor::HandleGS},

                        // Settings commands
                        {"setting", &CLIProcessor::HandleSetting},
                        {"settings", &CLIProcessor::HandleSetting},
                        {"set", &CLIProcessor::HandleSetting},

                        // State inspection commands
                        {"state", &CLIProcessor::HandleState},

                        // Instance management commands
                        {"start", &CLIProcessor::HandleStart},
                        {"create", &CLIProcessor::HandleCreate},
                        {"preset", &CLIProcessor::HandleLab},  // a preset machine in one call (MachinePreset)
                        {"stop", &CLIProcessor::HandleStop},
                        {"remove", &CLIProcessor::HandleStop},  // Alias for stop (stop also removes the instance)
                        {"models", &CLIProcessor::HandleModels},
                        {"machines", &CLIProcessor::HandleMachines},
                        {"zxpoly", &CLIProcessor::HandleZXPoly},
                        {"model", &CLIProcessor::HandleModel},

                        // Tape control commands
                        {"tape", &CLIProcessor::HandleTape},

                        // Disk control commands
                        {"disk", &CLIProcessor::HandleDisk},

                        // Media: every slot (floppy, SD, later tape / IDE / CD)
                        {"media", &CLIProcessor::HandleMedia},

                        // ZX-bus slots: buses, slots, cards (plug / remove / set restart the machine)
                        {"slots", &CLIProcessor::HandleSlots},
                        {"history", &CLIProcessor::HandleHistory},
                        // Joystick connectors: the retro devices plugged into them, live input (ControllerControl)
                        {"controllers", &CLIProcessor::HandleControllers},
                        {"action", &CLIProcessor::HandleAction},
                        // The GUI control plane's methods (windows, views), when the program registered them
                        {"gui", &CLIProcessor::HandleGui},
                        {"surface", &CLIProcessor::HandleSurface},
                        // The Stream Deck daemon's supervision by unreal-qt, settings, pairing, brightness
                        {"streamdeck", &CLIProcessor::HandleStreamDeck},
                        // Monitoring: host process, clients, each instance's pace and summaries (monitoring::Call)
                        {"monitor", &CLIProcessor::HandleMonitor},

                        // ZX-MultiSound card and its MIDI synthesizer
                        {"multisound", &CLIProcessor::HandleMultiSound},
                        {"wildsound", &CLIProcessor::HandleWildSound},
                        {"ultrags", &CLIProcessor::HandleUltraGs},
                        {"midi", &CLIProcessor::HandleMidi},

                        // CD audio of the ATAPI CD drives
                        {"cdaudio", &CLIProcessor::HandleCdAudio},


                        // Memory aliases
                        {"mem", &CLIProcessor::HandleMemory},
                        {"m", &CLIProcessor::HandleMemory},
                        {"regs", &CLIProcessor::HandleRegisters},
                        {"r", &CLIProcessor::HandleRegisters},

                        // Snapshot control commands
                        {"snapshot", &CLIProcessor::HandleSnapshot},

                        // RZX input recording playback
                        {"rzx", &CLIProcessor::HandleRzx},

                        // Interpreter control commands
                        {"python", &CLIProcessor::HandlePython},
                        {"py", &CLIProcessor::HandlePython},  // Alias
                        {"lua", &CLIProcessor::HandleLua},

                        // Capture commands (OCR, screen, ROM text)
                        {"capture", &CLIProcessor::HandleCapture},

                        // Keyboard injection commands
                        {"key", &CLIProcessor::HandleKey},
                        {"keyboard", &CLIProcessor::HandleKey},

                        // Kempston Mouse injection commands
                        {"mouse", &CLIProcessor::HandleMouse},

                        // Kempston joystick injection commands
                        {"joystick", &CLIProcessor::HandleJoystick},

                        // Time-Travel Debug commands
                        {"ttd", &CLIProcessor::HandleTTD}};
}

void CLIProcessor::ProcessCommand(ClientSession& session, const std::string& command)
{
    // Special handling for the first command
    if (_isFirstCommand)
    {
        // Force a direct response to ensure the client connection is working
        session.SendResponse(std::string("Processing first command...") + NEWLINE);

        // Force a refresh of the emulator manager
        auto* emulatorManager = EmulatorManager::GetInstance();
        if (emulatorManager)
        {
            auto mostRecent = emulatorManager->GetMostRecentEmulator();
            auto emulatorIds = emulatorManager->GetEmulatorIds();
        }

        // Mark that we've handled the first command
        _isFirstCommand = false;
    }

    // Check for auto-selection of emulators if none is currently selected
    // This handles the case where emulators appear asynchronously after connection
    // In async mode, we auto-select only if there's exactly one emulator (stateless behavior)
    if (!_emulator)
    {
        auto* emulatorManager = EmulatorManager::GetInstance();
        if (emulatorManager)
        {
            auto emulatorIds = emulatorManager->GetEmulatorIds();
            auto selectedId = emulatorManager->GetSelectedEmulatorId();

            // Auto-select only if there's exactly one emulator and none is globally selected (stateless)
            if (emulatorIds.size() == 1 && selectedId.empty())
            {
                _emulator = emulatorManager->GetEmulator(emulatorIds[0]);
                // Note: We don't change global selection for stateless CLI behavior
            }
            // If there's already a global selection, use it
            else if (!selectedId.empty())
            {
                _emulator = emulatorManager->GetEmulator(selectedId);
            }
        }
    }

    if (command.empty())
    {
        return;
    }

    // Split the command and arguments
    std::string cmd;
    std::vector<std::string> args;

    // Find the first space to separate command from arguments
    size_t spacePos = command.find_first_of(' ');
    if (spacePos != std::string::npos)
    {
        // We have a command with arguments
        cmd = command.substr(0, spacePos);

        // Parse the rest as arguments
        std::string argsStr = command.substr(spacePos + 1);
        std::istringstream iss(argsStr);
        std::string arg;

        // Handle quoted arguments properly
        while (iss >> std::quoted(arg))
        {
            args.push_back(arg);
        }
    }
    else
    {
        // Just a command with no arguments
        cmd = command;
    }

    if (cmd.empty())
    {
        return;
    }

    // The user took control back from this connection's session at the GUI (execution arbiter design §6a): the
    // command does not run, the session is over - final, the client must not retry or take control again by itself
    if (!_controlSession.isNil() && _controlEmulator && _controlEmulator->GetContext() &&
        _controlEmulator->GetContext()->IsRunControlRevoked(_controlSession))
    {
        _controlSession = unreal::UUID();
        _controlEmulator.reset();
        session.SendResponse(
            std::string("Error: revoked_by_user - the user took control back (at the GUI or from a companion); "
                        "this session has ended. Do not retry, and do not take control again "
                        "without asking the user.") +
            NEWLINE);
        if (cmd != "session")
            return;
    }

    // A companion connection whose companion was revoked: the command does not run (as an ordinary one it would open
    // a session the user did not expect); the connection is ordinary from now on
    if (!_companionId.empty() && !companion::CompanionRegistry::Instance().Find(_companionId))
    {
        _companionId.clear();
        session.SendResponse(std::string("Error: companion_unknown - this companion was revoked; the connection is an "
                                         "ordinary one again") + NEWLINE);
        return;
    }

    // Find and execute the command handler
    auto it = _commandHandlers.find(cmd);
    if (it != _commandHandlers.end())
    {
        if (!_companionId.empty() ? !PassCompanionGate(session, cmd, args) : !PassAutomationGate(session, cmd, args))
            return;
        try
        {
            // A companion's operations are the companion's in the operation log
            std::optional<coordinator::SourceScope> companionSource;
            if (!_companionId.empty())
                companionSource.emplace(coordinator::OpSource::Companion);
            // Call the member function using 'this' pointer to provide context to the handler
            (this->*(it->second))(session, args);
            // Taken back while this command ran (a long run_frames ends at once): the same final answer
            if (!_controlSession.isNil() && _controlEmulator && _controlEmulator->GetContext() &&
                _controlEmulator->GetContext()->IsRunControlRevoked(_controlSession))
            {
                _controlSession = unreal::UUID();
                _controlEmulator.reset();
                session.SendResponse(
                    std::string("Error: revoked_by_user - the user took control back (at the "
                                "GUI or from a companion); this session has ended. Do not retry, and do not "
                                "take control again without asking the user.") +
                    NEWLINE);
            }
        }
        catch (const std::exception& e)
        {
            session.SendResponse("Error processing command: " + std::string(e.what()));
        }
    }
    else
    {
        std::string error = "Unknown command: " + cmd + NEWLINE + "Type 'help' for available commands.";
        session.SendResponse(error);
    }
}

std::shared_ptr<Emulator> CLIProcessor::GetSelectedEmulator(const ClientSession& /*session*/)
{
    auto* emulatorManager = EmulatorManager::GetInstance();
    if (!emulatorManager)
    {
        return nullptr;
    }

    // Get the globally selected emulator ID
    std::string selectedId = emulatorManager->GetSelectedEmulatorId();

    // If a specific emulator is globally selected, try to use it
    if (!selectedId.empty())
    {
        auto emulator = emulatorManager->GetEmulator(selectedId);
        if (emulator)
        {
            _emulator = emulator;
            return _emulator;
        }

        // Selected emulator no longer exists, clear the global selection
        emulatorManager->SetSelectedEmulatorId("");
    }

    // No global selection or selected emulator is gone - auto-select if only one emulator exists
    auto emulatorIds = emulatorManager->GetEmulatorIds();

    if (emulatorIds.size() == 1)
    {
        // Only one emulator - auto-select it (stateless behavior)
        _emulator = emulatorManager->GetEmulator(emulatorIds[0]);
        return _emulator;
    }
    else if (emulatorIds.size() > 1)
    {
        // Multiple emulators - require explicit selection
        _emulator.reset();
        return nullptr;
    }

    // No emulators available
    _emulator.reset();
    return nullptr;
}

std::shared_ptr<Emulator> CLIProcessor::ResolveEmulator(const ClientSession& session,
                                                        const std::vector<std::string>& args, std::string& errorMessage)
{
    auto* emulatorManager = EmulatorManager::GetInstance();
    if (!emulatorManager)
    {
        errorMessage = "EmulatorManager not available.";
        return nullptr;
    }

    // Check if an emulator ID or index is provided as first argument
    if (!args.empty() && !args[0].empty())
    {
        std::string idOrIndex = args[0];

        // Try as index first (numeric)
        bool isIndex = true;
        for (char c : idOrIndex)
        {
            if (!std::isdigit(c))
            {
                isIndex = false;
                break;
            }
        }

        if (isIndex)
        {
            // Parse as index (user provides 1-based, convert to 0-based for internal API)
            int userIndex = std::stoi(idOrIndex);
            if (userIndex < 1)
            {
                errorMessage =
                    "Invalid index " + idOrIndex + ". Index must be at least 1. Use 'list' to see available emulators.";
                return nullptr;
            }

            int internalIndex = userIndex - 1;  // Convert from 1-based to 0-based
            auto emulator = emulatorManager->GetEmulatorByIndex(internalIndex);
            if (emulator)
            {
                _emulator = emulator;
                return _emulator;
            }
            else
            {
                errorMessage = "No emulator found with index " + idOrIndex + ". Use 'list' to see available emulators.";
                return nullptr;
            }
        }
        else
        {
            // Try as UUID
            auto emulator = emulatorManager->GetEmulator(idOrIndex);
            if (emulator)
            {
                _emulator = emulator;
                return _emulator;
            }
            else
            {
                errorMessage = "No emulator found with ID '" + idOrIndex + "'. Use 'list' to see available emulators.";
                return nullptr;
            }
        }
    }

    // No argument provided - use stateless auto-selection logic
    return GetSelectedEmulator(session);
}

bool CLIProcessor::ParseAddress(const std::string& addressStr, uint16_t& result, uint16_t maxValue) const
{
    if (addressStr.empty())
        return false;

    try
    {
        // Default base is 10 (decimal)
        int base = 10;
        std::string processedStr = addressStr;

        // Check for hex prefixes
        if (addressStr.size() >= 2)
        {
            if (addressStr.substr(0, 2) == "0x" || addressStr.substr(0, 2) == "0X")
            {
                base = 16;
                processedStr = addressStr.substr(2);
            }
            else if (addressStr[0] == '$')
            {
                base = 16;
                processedStr = addressStr.substr(1);
            }
            else if (addressStr[0] == '#')
            {
                base = 16;
                processedStr = addressStr.substr(1);
            }
        }

        // Parse the number using the determined base
        unsigned long value = std::stoul(processedStr, nullptr, base);

        // Check if the value is within the valid range
        if (value > maxValue)
        {
            return false;
        }

        result = static_cast<uint16_t>(value);
        return true;
    }
    catch (const std::exception&)
    {
        // Any parsing error (invalid format, etc.)
        return false;
    }
}

std::string CLIProcessor::FormatForTerminal(const std::string& text)
{
    std::string result;
    result.reserve(text.size() + text.size() / 10);  // Reserve extra space for \r characters

    for (size_t i = 0; i < text.size(); ++i)
    {
        char c = text[i];

        if (c == '\n')
        {
            // Check if this \n is already part of \r\n
            if (i > 0 && text[i - 1] == '\r')
            {
                // Already have \r\n, just add \n
                result += c;
            }
            else
            {
                // Convert standalone \n to \r\n
                result += NEWLINE;
            }
        }
        else if (c == '\r')
        {
            // Check if next char is \n
            if (i + 1 < text.size() && text[i + 1] == '\n')
            {
                // Already \r\n, keep \r
                result += c;
            }
            else
            {
                // Standalone \r, convert to \r\n
                result += NEWLINE;
            }
        }
        else
        {
            result += c;
        }
    }

    return result;
}

void CLIProcessor::onBreakpointsChanged()
{
    // Notify UI components that breakpoints have changed
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_BREAKPOINT_CHANGED, nullptr, true);
}

// Command handler implementations
void CLIProcessor::HandleHelp(const ClientSession& session, const std::vector<std::string>& /*args*/)
{
    std::ostringstream oss;
    oss << "Available commands:" << NEWLINE;
    oss << "  help, ?       - Show this help message" << NEWLINE;
    oss << "  status        - Show emulator status" << NEWLINE;
    oss << "  list          - List managed emulator instances" << NEWLINE;
    oss << "  select <id>   - Select an emulator" << NEWLINE;
    oss << "  start [model] [--ram-power-on random|zero] - Start new emulator instance (default 48K or specified model)" << NEWLINE;
    oss << "  create [model] [--ram-power-on random|zero] - Create an emulator instance without starting it" << NEWLINE;
    oss << "  preset <model> [ram=zero|random] [card=edge.1=kempston] [feature=kempstonmouse=off] [muted=on] [paused=on]" << NEWLINE;
    oss << "      [fast_tape=off] [take_control=on] [replace=off] [select=off] - A preset machine in one call: created with its cards," << NEWLINE;
    oss << "      features set, muted, started and paused at power-on, run control taken" << NEWLINE;
    oss << "                (--ram-power-on zero: every RAM page reads 0; random: noise in the screen pages like real DRAM;" << NEWLINE;
    oss << "                default: [MISC] RAMPowerOn of the model's unreal.ini)" << NEWLINE;
    oss << "                Profi: --profi-keyboard matrix|xt|xttable|default, --profi-zq3 16..24 (v5 hi-res crystal, MHz)," << NEWLINE;
    oss << "                --profi-ay-clock old|new (v5 SB7: the AY at 1.5 MHz in hi-res, or 1.75 always)" << NEWLINE;
    oss << "  stop [id|index|all] - Stop emulator (single if only one running, or by ID/index/all)" << NEWLINE;
    oss << "  remove        - Alias for stop (stops and removes instance)" << NEWLINE;
    oss << "  models        - List available ZX Spectrum models" << NEWLINE;
    oss << "  machines [all] - The machines by family (creatable ones; 'all' for every one)" << NEWLINE;
    oss << "  zxpoly start <model> [file] [--ram-power-on random|zero] - Start a ZX-Poly machine (4 synchronized <model>s; file: .zxp/.prom/disk)" << NEWLINE;
    oss << "  zxpoly status [id|index]    - ZX-Poly group status (modules, registers, lock, video mode, lockstep)" << NEWLINE;
    oss << "  reset [hard] [id|index] - Reset the emulator: soft (the reset button); hard = power cycle (Next: boot ROM + firmware)" << NEWLINE;
    oss << "  ops [n|all] | ops since <seq> [n] - Operation log: reset, snapshot, media changes, refusals (newest 20)" << NEWLINE;
    oss << "  pause [id|index]    - Pause emulation (auto-select if only one, or by ID/index)" << NEWLINE;
    oss << "  switch [turbo|cpm [on|off]] - Front-panel switches (Profi TURBO, v5 CP/M; recorded by TTD like a key)" << NEWLINE;
    oss << "  resume [id|index]   - Resume emulation (auto-select if only one, or by ID/index)" << NEWLINE;
    oss << "  step          - Execute single CPU instruction" << NEWLINE;
    oss << "  stepin        - Execute single CPU instruction (alias for step)" << NEWLINE;
    oss << "  steps <count> - Execute 1 to N CPU instructions" << NEWLINE;
    oss << "  stepover      - Execute instruction, skip calls and subroutines" << NEWLINE;
    oss << "  stepout       - Run until the current subroutine returns" << NEWLINE;
    oss << "  ... --cpu gs|ms - step [count] / steps / stepover / stepout of the sound card CPU: the machine runs" << NEWLINE;
    oss << "                  until the card's step ends (the main CPU moves on to the card's catch-up point)" << NEWLINE;
    oss << "  skip_until <pc> [max_tstates] - Fast-forward until PC reaches target" << NEWLINE;
    oss << "  skip_until <pc> --cpu gs|ms   - Run the sound card CPU to <pc> (a breakpoint on the way ends it)" << NEWLINE;
    oss << "  card_run_to <cycle N|int|command|main_t N> [--cpu gs|ms] - Run the sound card CPU to card cycle N of the" << NEWLINE;
    oss << "                                  frame, its next interrupt, the host's next command, or main T N" << NEWLINE;
    oss << "  run_until key=value ...       - Frames until if= / text= / screen= / event= holds ('run_until help')" << NEWLINE;
    oss << "  plan run|validate <file|json> - A test plan: steps, runs, checks, one report ('plan help')" << NEWLINE;
    oss << "  watch add|list|del            - Armed frame watches: a hit pauses and is pushed as watch_hit" << NEWLINE;
    oss << "  pace [show|presets|set <preset> [ms]|interval <ms>|next|prev|start|stop|toggle|step] - Run at a pace (25 / 5 / 1 fps, a frame, lines, an instruction per interval); stops at a breakpoint" << NEWLINE;
    oss << "  memory <addr> - View memory at address" << NEWLINE;
    oss << "  find <hex-pattern, ?? = any> [--space S] [--mask HEX] [--from N] [--to N] [--align 1|2] [--max N] - Search memory" << NEWLINE;
    oss << "  debug-snapshot [--disasm N] [--stack N] [--memory space:addr:len]... [--pchist N] - Registers, pages, time, code, stack, memory, PC history at one moment" << NEWLINE;
    oss << "  next nextreg <reg> <value> [nextreg|port|internal] - ZX Spectrum Next: write a NextREG through the board's write choke point (the journal sees it); `next dma|video|palette|ports|nextreg|copper|sprites` read the reports; `next pixel <x> <y> [sx]` says which layer draws a pixel of the last frame and why; `next layer-capture [on|off]` switches the per-layer record (images: `capture screen --layer=ula|layer2|tilemap|sprites|ids`)" << NEWLINE;
    oss << "  out <port> <value> - Write a port like a CPU OUT (paging, TS-Conf registers); no breakpoints, a TTD tool edit" << NEWLINE;
    oss << "  pchist [depth] | pchist on|off - PC history: the newest instructions with their window's page" << NEWLINE;
    oss << "  timeline [gs|ms] [span=T] [recent=N] [json] | timeline on [lease_ms] | timeline off - Twin timeline: main "
           "and a sound card's CPU on one clock (blocks, NOW, next, markers; running: density per frame)" << NEWLINE;
    oss << "  selected-cpu [main|gs|ms] - The CPU the front-ends show; a card shown follows the main CPU's steps" << NEWLINE;
    oss << "  board [list] | board <id> [values] | board <id> <action> [arg] - Device boards (gs, neogs, neogs_dma, "
           "neogs_sd, neogs_mp3, neogs_flash); neogs_sd insert <image|folder> / eject, neogs_flash save" << NEWLINE;
    oss << "  debug-wait [since] [--timeout ms] - Wait until something a debugger shows changes (a stop, a run start, an edit)" << NEWLINE;
    oss << "  registers     - Show CPU registers" << NEWLINE;
    oss << NEWLINE;
    oss << "Breakpoint commands:" << NEWLINE;
    oss << "  bp <addr>     - Set execution breakpoint at address" << NEWLINE;
    oss << "  wp <addr> <type> - Set memory watchpoint (r/w/rw)" << NEWLINE;
    oss << "  bport <port> <type> - Set port breakpoint (i/o/io)" << NEWLINE;
    oss << "  bnextreg <reg> <type> - Set ZX Next register breakpoint (r/w/rw; --via, --value)" << NEWLINE;
    oss << "  bbeam <line> [--hc N] - Break when the beam passes a place (ZX Next)" << NEWLINE;
    oss << "  bmagic <edff|dd01>    - Break after the magic opcode ED FF / DD 01 ran (ZX Next)" << NEWLINE;
    oss << "  bcopper <index> - Break when the copper completes a list instruction (ZX Next)" << NEWLINE;
    oss << "  bevent <kind> [--value V] - Break on a General Sound / NeoGS event (card_command, host_data, int, ...)" << NEWLINE;
    oss << "  bevent kinds             - List the event kinds and chip register kinds, which can fire here" << NEWLINE;
    oss << "  bchip <chip> <reg> [--value V] - Break on a sound chip register write (ay, fm, saa, opl4, opl4wave, dac, cbl)" << NEWLINE;
    oss << "  bplist        - List all breakpoints" << NEWLINE;
    oss << "  bp import|export <file> [--replace] [--cpu C] [--select S] - Breakpoints to / from a JSON file" << NEWLINE;
    oss << "  --cpu gs|ms   - On bp / wp / bport / bplist / bpclear / bpon / bpoff / bptoggle / bphits / bpgroup /" << NEWLINE;
    oss << "                  bpnote / bpcond: the sound card CPU's breakpoints, ms the MultiSound's GS (default: main)" << NEWLINE;
    oss << "  bpclear       - Clear breakpoints" << NEWLINE;
    oss << "  bpgroup <add|remove|list> <group> [bp_id] - Manage breakpoint groups" << NEWLINE;
    oss << "  bpon <all|group <name>|id <id>>        - Activate breakpoints" << NEWLINE;
    oss << "  bpoff <all|group <name>|id <id>>       - Deactivate breakpoints" << NEWLINE;
    oss << "  callback [list|resume <id>|remove <id>|policy <id> <suspend|disable|ignore|unpaced>] - Script callbacks (Lua / Python on_tap ...)" << NEWLINE;
    oss << "  memory <hex address> [length]          - Dump memory contents" << NEWLINE;
    oss << "  debugmode <on|off>                     - Toggle debug memory mode (affects performance)" << NEWLINE;
    oss << NEWLINE;
    oss << "Feature toggles:" << NEWLINE;
    oss << "  feature                      - List all features and their states/modes" << NEWLINE;
    oss << "  feature <name> on|off        - Enable or disable a feature" << NEWLINE;
    oss << "  feature <name> mode <mode>   - Set mode for a feature" << NEWLINE;
    oss << "  feature save                 - Save current feature settings to features.ini" << NEWLINE;
    oss << NEWLINE;
    oss << "State Inspection:" << NEWLINE;
    oss << "  state screen                 - Show screen configuration (brief)" << NEWLINE;
    oss << "  state screen verbose         - Show screen configuration (detailed)" << NEWLINE;
    oss << "  state screen mode            - Show video mode details" << NEWLINE;
    oss << "  state screen flash           - Show flash state and counter" << NEWLINE;
    oss << "  state screen attributes      - Show decoded per-cell ink/paper/bright/flash" << NEWLINE;
    oss << "  state audio gs [--verbose]   - General Sound card state" << NEWLINE;
    oss << NEWLINE;
    oss << "CMOS clock (ATM3 / ZX-Evo, Profi, Scorpion with SMUC):" << NEWLINE;
    oss << "  rtc | cmos | state rtc       - Time, registers A-D, alarms, every cell" << NEWLINE;
    oss << "  session take [name] | release - Automation session: hold run control (the GUI shows it; the user can" << NEWLINE;
    oss << "                                  take it back - then: revoked_by_user, do not retry)" << NEWLINE;
    oss << "  state execution | exec       - Execution arbiter: intent and who set it, the command holding the CPU, queue, claim" << NEWLINE;
    oss << "  rtc read <start> [count]     - Read cells as the guest reads them (no side effects)" << NEWLINE;
    oss << "  rtc write <start> <b> [b..]  - Write cells like the guest (time registers set the clock)" << NEWLINE;
    oss << "  romflash [status]            - ZX-Evo (TS-Conf, ATM3) flash ROM: the saved flash file, unsaved changes" << NEWLINE;
    oss << "  romflash save | discard      - Write the flash file now / delete it (shipped ROM back at the next reset)" << NEWLINE;
    oss << "  isa | state isa              - ISA slots (Sprinter): #9FBD latch, window 3, cards, counters" << NEWLINE;
    oss << "  isa io|mem <slot> <addr> [v] - An ISA cycle (read, or write v); isa peek, isa reset, isa latch" << NEWLINE;
    oss << NEWLINE;
    oss << "Network adapters ([NETWORK] Card= ZX-Bus cards, ComPort= the machine's serial port):" << NEWLINE;
    oss << "  network | net | state network - Cards, serial port, W5300 sockets, virtual network, devices not fitted" << NEWLINE;
    oss << "  network set key=value ..     - card=none|zxnetusb|zxwifi|atm2ioesp (a list with ',') host_access=on|off dns_mode=host|pass" << NEWLINE;
    oss << "                                 hosts=name=ip,.. forwards=tcp:host:guest,.. connect_timeout_ms=n" << NEWLINE;
    oss << "                                 remote_access=on|off (guest servers listen on 0.0.0.0; off: 127.0.0.1 only)" << NEWLINE;
    oss << "                                 com_port=none|loopback|tcp:host:port|serial:dev[,baud]|espnet[,baud]|at[,firmware][,baud]|modem[,port]" << NEWLINE;
    oss << "                                 (the machine's own port; modem = a Hayes modem that dials host:port)" << NEWLINE;
    oss << "                                 zx_wifi=at|espnet|... (the ZX-WiFi card's ESP) com_modem_lines=on|off" << NEWLINE;
    oss << "                                 esp_chip=esp32|esp8266|esp8266-at221|esp8266-at222 (the SprinterESP takes an ESP8266 one, else at222)" << NEWLINE;
    oss << "                                 isa1_peer=at|modem[,port]|loopback|tcp:..|serial:.. isa2_peer=.. (Sprinter: a UART card's line;" << NEWLINE;
    oss << "                                 the ISA modem's default modem, SprinterSerial's COM1) isa1_peer_b= isa2_peer_b= (SprinterSerial COM2)" << NEWLINE;
    oss << "                                 modem_phonebook=5551234=host:port,.. (numbers a Hayes modem peer dials; any machine)" << NEWLINE;
    oss << "                                 avr_firmware=baseconf|base2010..base2023|ts|ts2013|ts2016-02|ts2016-04 (ZX-Evo)" << NEWLINE;
    oss << "                                 kbc_firmware=none|v22-7..v41 (ATM Turbo 2+ keyboard controller, RS-232 from v31)" << NEWLINE;
    oss << "                                 atm2ioesp=at|espnet|... atm2ioesp_address=0xF0|0xF8 (ATM2IOESP on the ATM Turbo 2+ INTERNAL I/O)" << NEWLINE;
    oss << "                                 zifi=none|at[,firmware]|zifi-native[,s3|esp01s]|loopback|tcp:..|serial:.. (TS-Conf / ZX-Evo TS firmware: the ZiFi board's ESP)" << NEWLINE;
    oss << NEWLINE;
    oss << "Bus analyzer (SPI buses: zc.spi, next.spi, divmmc.spi, neogs.*):" << NEWLINE;
    oss << "  bus [list] | bus <id|all> on [checks|nochecks]|off|clear | bus <id> events|findings [...]" << NEWLINE;
    oss << "  bus <id> sd-timing [ideal|realistic|slow] [seed=N] | bus <id> export <vcd|jsonl> <file>" << NEWLINE;
    oss << "                                - transactions, SD protocol events, driver checks, SD card timing ('bus help')" << NEWLINE;
    oss << NEWLINE;
    oss << "TS-Conf VDAC2 card (FT812):" << NEWLINE;
    oss << "  vdac2 capture <start <path>|stop|status>" << NEWLINE;
    oss << "                                - FT812 bus to an .evr replay stream (chip selects, bytes, clocks, frame hashes)" << NEWLINE;
    oss << "                                  (bin/eve-replay <file.evr> --png N out.png: the picture of frame N)" << NEWLINE;
    oss << "  displaylog start [capacity= hazards=]|stop|clear|status|report [last=]|list [which=|event=|frame= max= vertices=]" << NEWLINE;
    oss << "                                - FT812 display list swaps asked and applied, how long each list was shown (VDAC2, VDAC4)" << NEWLINE;
    oss << NEWLINE;
    oss << "TS-Conf VDAC4 board (Tang FT812 core + ESP32-S3):" << NEWLINE;
    oss << "  vdac4 state [log N] | vdac4 log [N] | vdac4 esp-memory <address> [size] [app]" << NEWLINE;
    oss << "                                - Tang personality, ESP phase, running app, link, audio, ESP log" << NEWLINE;
    oss << NEWLINE;
    oss << "General Sound card:" << NEWLINE;
    oss << "  gsporttrace <start|stop|pause|resume|clear|status|counters|events [n]>" << NEWLINE;
    oss << "                                - GS activity counters + opt-in port/DAC event trace" << NEWLINE;
    oss << "  gs <reset|reset_card|nmi|send_command <byte>|send_data <byte>|read_status|read_data" << NEWLINE;
    oss << "      |switch_personality <z80|lle|lw|lightweight|ngs|neogs>|dump_module [path]>" << NEWLINE;
    oss << "                                  (switch_personality replaces the card in the GS slot: a machine restart)" << NEWLINE;
    oss << "                                - GS card control (same actions as WebAPI /control/audio/gs)" << NEWLINE;
    oss << "  gs zxdma [last] [--since <seq>] - NeoGS ZX-DMA trace: the bytes the host moved (while gsporttrace captures)" << NEWLINE;
    oss << "  gs profile [start|stop|clear] [--cpu gs|ms] [--routines N] - card CPU profiler: ISR budget, command cost, routines, activity" << NEWLINE;
    oss << "  gs events [--cpu gs|ms] [--first N] [--count N] [--rows N] - last frame per card interrupt period: ISR bars, host / DAC / port events" << NEWLINE;
    oss << "  gs analysis [status|on|off|reset|release] [--cpu gs|ms] [--decay N]" << NEWLINE;
    oss << "                                - card CPU coverage / heat map switch (off by default, no cost off)" << NEWLINE;
    oss << "  gs coverage [--space rom|ram] [--page N] [--ranges N] [--raw] [--cpu gs|ms]" << NEWLINE;
    oss << "                                - code / data log per physical page, handlers run, never-written reads" << NEWLINE;
    oss << "  gs heatmap [--channels ..] [--recent dac] [--frames N] [--format none|hex|base64] [--cpu gs|ms]" << NEWLINE;
    oss << "                                - card RAM heat map: fetch, read, write, dac, sd_dma, zx_dma" << NEWLINE;
    oss << NEWLINE;
    oss << "Emulator Settings:" << NEWLINE;
    oss << "  setting, setting list        - List all emulator settings and their values" << NEWLINE;
    oss << "  setting <name>               - Show current value of a specific setting" << NEWLINE;
    oss << "  setting <name> <value>       - Change a setting value" << NEWLINE;
    oss << "    Available settings:" << NEWLINE;
    oss << "      fast_tape on|off         - Enable/disable fast tape loading" << NEWLINE;
    oss << "      fast_disk on|off         - Enable/disable fast disk I/O" << NEWLINE;
    oss << NEWLINE;
    oss << "Memory Access Tracking:" << NEWLINE;
    oss << "  memcounters [all|reset] - Show memory access counters" << NEWLINE;
    oss << "  memcounters save [opts] - Save memory access data to file" << NEWLINE;
    oss << NEWLINE;
    oss << "Disassembly:" << NEWLINE;
    oss << "  disasm [addr] [count] [before] - Disassemble at address, [before] rows above (or, u for short)" << NEWLINE;
    oss << "  disasm_page <ram|rom> <page> [offset] [count] - Disassemble from physical page" << NEWLINE;
    oss << NEWLINE;
    oss << "Call Trace:" << NEWLINE;
    oss << "  calltrace [latest [N]] - Show latest N call trace events" << NEWLINE;
    oss << "  calltrace stats        - Show call trace buffer statistics" << NEWLINE;
    oss << "  calltrace save [file]  - Save call trace to file" << NEWLINE;
    oss << NEWLINE;
    oss << "Assembler and Source Listings:" << NEWLINE;
    oss << "  assemble <addr> <code...> [--write] - Assemble Z80 text (no write by default)" << NEWLINE;
    oss << "  listing load <path>    - Load a source listing (.lis)" << NEWLINE;
    oss << "  listing info           - Show listing statistics" << NEWLINE;
    oss << "  listing source [addr]  - Show source line for address (default: PC)" << NEWLINE;
    oss << "  listing stepline       - Step to the next source line" << NEWLINE;
    oss << "  listing runtoline <n>  - Run until source line n" << NEWLINE;
    oss << NEWLINE;
    oss << "Analysis (digest, beam, frame cost, coverage, capture):" << NEWLINE;
    oss << "  digest [<start> <end>|--banks p1,p2] [--active] [--no-border] - Screen digest" << NEWLINE;
    oss << "  ports                   - Port map: which devices answer which I/O ports" << NEWLINE;
    oss << "  paging                 - Paging state: latches + bank table" << NEWLINE;
    oss << "  beam                   - Raster beam position and zone" << NEWLINE;
    oss << "  video layout|pixel|address|text [args] - What makes a pixel, which pixels a byte feeds" << NEWLINE;
    oss << "  video temporal [status|list|off|<name>] - ZX DLSS de-flicker: status, algorithms, switch" << NEWLINE;
    oss << "  frame_cost             - Halt/active cost of the last frame + averages" << NEWLINE;
    oss << "  coverage start|stop|clear|status|gaps [args] - Code coverage" << NEWLINE;
    oss << "  cpuprofile start|stop|reset|mark|status|report|frames|export - CPU time per routine" << NEWLINE;
    oss << "  invariants load <file|json>|list|clear|violations [since] [limit=N] [top=N] - Live rules: readonly, exec_only_in, sp_within, write_before_read" << NEWLINE;
    oss << "  peephole start [max_sites= replay= reset= profile= min_ratio=]|stop|reset|status|report [top= profile=speed|size|both min_ratio= smc=] - Peephole hints from executed code" << NEWLINE;
    oss << "  irq start [file=|config=] [events=missed,guard_busy,late max_events= late_t=]|stop|reset|status|report [top=] - Frame INT: missed pulses, why, where; guards, late acceptances" << NEWLINE;
    oss << "  waits start [max_gap= sources= ports=]|stop|clear|status|report [top=] - Wait accounting: CPU time in poll loops (FT812, TS-Conf, VDAC4 link, ports)" << NEWLINE;
    oss << "  coverage export [<path>] [--start A] [--end B] [--merge] - SkoolKit code execution map ($HHHH lines)" << NEWLINE;
    oss << "  analysis start [facts|counters] [z80|physical]|stop|status - Analysis layers: L0 access facts" << NEWLINE;
    oss << "  analysis explain <addr> [page] [--json] - What L0 knows of a byte: kinds, last reader/writer, frames, values" << NEWLINE;
    oss << "  jobs [list] | status <job> | wait <job> [ms] | cancel <job> | start <ttd|analysis> <verb> [k=v] - Long verbs as jobs" << NEWLINE;
    oss << "  markup [show] [range] | layers | mark <range> <kind> [title] | unmark <range> | comment <addr> [text] | clear [layer] | save [profile] [keep] - Memory markup" << NEWLINE;
    oss << "  aylog start [cap]|stop|clear|status|dump [N]  - AY register-write log" << NEWLINE;
    oss << "  audiocapture start <s>|stop|clear|status|result|save <wav> - Audio" << NEWLINE;
    oss << "  sectiontimer start [SECTION..] [break-if NAME>T] [stack] [no-opcodes]|stop|clear|status|result - "
           "Section timing (needs 'feature sectiontimer on')"
        << NEWLINE;
    oss << "  sectiontimer markers|add|add-op|update|remove|opcodes on|off - Edit the marker pairs live" << NEWLINE;
    oss << "  videorecord start|stop|pause|resume|toggle|status|presets [opts] - Video (--preset gameplay, --mode audio, --audio aac, --profile 4k)" << NEWLINE;
    oss << "  recent [kind] | recent clear [kind]                     - Files opened lately (open: action run media.open_recent index=N)" << NEWLINE;
    oss << NEWLINE;
    oss << "BASIC Program Tools:" << NEWLINE;
    oss << "  basic                  - Show BASIC command help" << NEWLINE;
    oss << "  basic extract          - Extract BASIC program from memory" << NEWLINE;
    oss << NEWLINE;
    oss << "Analyzer Commands:" << NEWLINE;
    oss << "  analyzer list          - List all registered analyzers" << NEWLINE;
    oss << "  analyzer enable <name> - Activate an analyzer" << NEWLINE;
    oss << "  analyzer disable <name>- Deactivate an analyzer" << NEWLINE;
    oss << "  analyzer status [name] - Show analyzer status" << NEWLINE;
    oss << "  analyzer <name> events - Get captured events" << NEWLINE;
    oss << NEWLINE;
    oss << "Media Commands (every slot: floppy drives, SD card, ...):" << NEWLINE;
    oss << "  media list             - Every slot, its medium and state" << NEWLINE;
    oss << "  media insert <slot|auto> <path> - Insert a file or folder (A, B, sd, fdd.b, ...)" << NEWLINE;
    oss << "  media eject <slot> [--save|--export <path>|--discard]" << NEWLINE;
    oss << "  media help             - All verbs and options" << NEWLINE;
    oss << NEWLINE;
    oss << "ZX-bus Slots (cards on the machine's buses; a change restarts the machine):" << NEWLINE;
    oss << "  slots [list]           - Buses, slots, fitted cards, built-in devices" << NEWLINE;
    oss << "  slots catalog          - Every card, its options and how it fits this machine" << NEWLINE;
    oss << "  slots plug <slot> <card> [opt=val ..] [--replace] [--dry-run] - e.g. plug zxbus.next multisound" << NEWLINE;
    oss << "  slots remove <slot> | set <slot> opt=val .. | gs <gs|gs-lw|neogs> | matrix [table]" << NEWLINE;
    oss << "  slots help             - All verbs and flags" << NEWLINE;
    oss << "  history [<device> [N] [since=S]] - Device histories (FDC commands, ...): list, a device's newest N, or the first N after record S" << NEWLINE;
    oss << "  history <device> mode <off|ring|capture> [limit=N] [stream=<file>] [stream_limit=N] [filter=<field=value>].. | clear | pause | resume" << NEWLINE;
    oss << NEWLINE;
    oss << "Controllers (joystick connectors and the retro devices in them):" << NEWLINE;
    oss << "  controllers [list]     - Connectors, devices, what is held" << NEWLINE;
    oss << "  controllers plug <connector|auto> <device> [opt=val ..] | unplug <connector>" << NEWLINE;
    oss << "  controllers input <connector> press=up+fire | release=fire | set=none" << NEWLINE;
    oss << "  controllers help       - All verbs and flags" << NEWLINE;
    oss << "  signature <file> [--details] [--external] - Media signatures: exact, tape content, TR-DOS file set, memory" << NEWLINE;
    oss << "  signature media | compare <known> <candidate> - Of the loaded media; how two files relate" << NEWLINE;
    oss << "  action [list]          - Host actions (run control, time travel, machine) and whether they can run" << NEWLINE;
    oss << "  action run <id> [value] - Run one, e.g. action run run.pause_toggle, action run ttd.jog_frames -10" << NEWLINE;
    oss << "  surface [views]        - Control surface targets: views, target, sessions, pin, readouts, activity" << NEWLINE;
    oss << "  monitor [name]         - Host CPU / memory / threads, clients, fps / speed, breakpoints, media, TTD ..." << NEWLINE;
    oss << "  gui [list]             - The GUI programs, their windows and views; gui catalogue, gui state <target>" << NEWLINE;
    oss << "  gui <method> [k=v ..]  - Drive a window or view, e.g. gui memory.goto addr=0x6000 (gui help)" << NEWLINE;
    oss << NEWLINE;
    oss << "ZX-MultiSound and MIDI:" << NEWLINE;
    oss << "  multisound [--full|--json] - The card: options, CPLD, YM2203 pair, SAA1099, GS, DACs, MIDI" << NEWLINE;
    oss << "  ultrags [--json]           - Sprinter ISA Ultra GS: status, sample memory, music position, voices" << NEWLINE;
    oss << "  wildsound [--json]         - Sprinter ISA Wild Sound: mode, stream, storage, track, XM player, AY" << NEWLINE;
    oss << "  midi [--json]          - MIDI line, bank, 16 parts (program, volume, notes sounding)" << NEWLINE;
    oss << "  midi panic             - Every voice of the synthesizer stops" << NEWLINE;
    oss << NEWLINE;
    oss << "CD Audio (ATAPI CD drives):" << NEWLINE;
    oss << "  cdaudio [status]       - Disc, tracks, audio status, head, volume of every CD drive" << NEWLINE;
    oss << "  cdaudio play track=N   - Play a track; pause / resume / stop; volume; mixer" << NEWLINE;
    oss << "  cdaudio help           - All verbs and options" << NEWLINE;
    oss << NEWLINE;
    oss << "Disk Inspection:" << NEWLINE;
    oss << "  disk list              - List all disk drives and status" << NEWLINE;
    oss << "  disk sector <drv> <cyl> <side> <sec> - Read sector data" << NEWLINE;
    oss << "  disk write <drv> <cyl> <side> <sec> <hex> [--offset N] - Write bytes into the sector's data field (debugger)" << NEWLINE;
    oss << "  disk track <drv> <cyl> <side>        - Read track summary" << NEWLINE;
    oss << "  disk sysinfo <drv>     - Show TR-DOS system info (sector 9)" << NEWLINE;
    oss << "  disk catalog <drv>     - Show TR-DOS file catalog" << NEWLINE;
    oss << NEWLINE;
    oss << "Snapshot Commands:" << NEWLINE;
    oss << "  snapshot load <file>           - Load snapshot (.sna, .z80, .szx; .rzx plays)" << NEWLINE;
    oss << "  snapshot save <file> [--force] - Save snapshot (.sna, .z80, .szx, .nex on the Next: by extension)" << NEWLINE;
    oss << "  snapshot info                  - Show current snapshot status" << NEWLINE;
    oss << NEWLINE;
    oss << "RZX Playback:" << NEWLINE;
    oss << "  rzx play <file> [--tolerant]   - Play an RZX recording (switches model if needed)" << NEWLINE;
    oss << "  rzx seek <frame>               - Move to a frame (back via keyframes)" << NEWLINE;
    oss << "  rzx record <file>              - Record RZX from now until 'rzx stop' (writes the file)" << NEWLINE;
    oss << "  rzx stop                       - Stop the recording or the playback; the machine runs live" << NEWLINE;
    oss << "  rzx status                     - Frame, progress, desyncs" << NEWLINE;
    oss << NEWLINE;
    oss << "Capture Commands:" << NEWLINE;
    oss << "  capture ocr                    - OCR text from screen (ROM font)" << NEWLINE;
    oss << "  capture romtext                - Capture ROM print output (TODO)" << NEWLINE;
    oss << "  capture screen [5|7|shadow]    - Capture screen bitmap (TODO)" << NEWLINE;
    oss << NEWLINE;
    oss << "Keyboard Injection:" << NEWLINE;
    oss << "  key tap <key>                  - Tap a key (press and release)" << NEWLINE;
    oss << "  key press <key>                - Press and hold a key" << NEWLINE;
    oss << "  key release <key>              - Release a held key" << NEWLINE;
    oss << "  key combo <key1> <key2>...     - Tap multiple keys simultaneously" << NEWLINE;
    oss << "  key macro <name>               - Execute predefined macro (e_mode, format, cat, etc.)" << NEWLINE;
    oss << "  key type <text>                - Type text with auto modifier handling" << NEWLINE;
    oss << "  key list                       - List all recognized key names" << NEWLINE;
    oss << "  key clear                      - Release all keys" << NEWLINE;
    oss << NEWLINE;
    oss << "Mouse Injection:" << NEWLINE;
    oss << "  mouse move <dx> <dy>           - Move by dx,dy pixels (+x right, +y up; -127..127)" << NEWLINE;
    oss << "  mouse glide <dx> <dy>          - Long move (-4096..4096), one step per frame" << NEWLINE;
    oss << "  mouse press|release <button>   - Press or release left|right|middle (l|r|m)" << NEWLINE;
    oss << "  mouse click <button> [frames]  - Press, hold for frames (default 2), release" << NEWLINE;
    oss << "  mouse buttons <none|b1,b2..>   - Set exactly which buttons are pressed" << NEWLINE;
    oss << "  mouse wheel <steps>            - Scroll wheel -7..7 (+ = away from you)" << NEWLINE;
    oss << "  mouse clear                    - Release all buttons, cancel pending click" << NEWLINE;
    oss << "  mouse status [device]          - Show counters, port values, the machine's mouse" << NEWLINE;
    oss << "  mouse devices                  - The machine's mouse devices" << NEWLINE;
    oss << "  mouse set <x> <y>              - Debug: write raw X/Y counters (0..255)" << NEWLINE;
    oss << NEWLINE;
    oss << "Joystick Injection (Kempston, IN #1F):" << NEWLINE;
    oss << "  joystick press|release <btns>  - Hold or release up|down|left|right|fire|b5..b7 (several: up+fire)" << NEWLINE;
    oss << "  joystick set <state|btns|none> - Set exactly the held buttons (byte 0..255 or a list)" << NEWLINE;
    oss << "  joystick tap <btns> [frames]   - Press, hold for frames (default 2), release" << NEWLINE;
    oss << "  joystick clear                 - Release everything, cancel pending tap" << NEWLINE;
    oss << "  joystick status                - Show state, port value, routing, host keys" << NEWLINE;
    oss << "  joystick list                  - List the button names" << NEWLINE;
    oss << NEWLINE;
    oss << "  open [file]   - Open a file or show file dialog" << NEWLINE;
    oss << "  exit, quit    - Exit the CLI" << NEWLINE;
    oss << NEWLINE;
    oss << "Type any command followed by -h or --help for more information.";

    session.SendResponse(oss.str());
}

CLIProcessor::~CLIProcessor()
{
    // The session ends with the connection
    if (!_controlSession.isNil() && _controlEmulator && _controlEmulator->GetContext())
        _controlEmulator->GetContext()->ReleaseRunControl(_controlSession);
}

bool CLIProcessor::HoldsControl(EmulatorContext* context) const
{
    return context && !_controlSession.isNil() && context->HasRunControl(_controlSession);
}

bool CLIProcessor::PassAutomationGate(const ClientSession& session, const std::string& command,
                                      const std::vector<std::string>& args)
{
    if (!automation_gate::CliCommandChangesMachine(command, args))
        return true;
    auto emulator = GetSelectedEmulator(session);
    EmulatorContext* context = emulator ? emulator->GetContext() : nullptr;
    if (!context || HoldsControl(context))
        return true;
    const std::string peer = PeerAddressOf(session.GetSocket());
    const EmulatorContext::ImplicitControl gate =
        context->EnterImplicitRunControl("cli", "cli|" + peer, "cli", std::chrono::milliseconds(0), peer);
    if (!gate.allowed)
    {
        session.SendResponse("Error: " + gate.error + " - " + gate.message + NEWLINE);
        return false;
    }
    if (gate.opened)
    {
        _controlSession = gate.owner;
        _controlEmulator = emulator;
        session.SendResponse(std::string("Note: ") + automation_gate::kAdvice + NEWLINE);
    }
    return true;
}

execution::Requester CLIProcessor::CliRequester(EmulatorContext* context) const
{
    if (!_companionId.empty())
        return execution::Requester{execution::Origin::Companion, {}};
    if (HoldsControl(context))
        return execution::Requester{execution::Origin::Cli, _controlSession.toString()};
    return execution::Requester{execution::Origin::Cli, {}};
}

void CLIProcessor::HandleSession(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    EmulatorContext* context = emulator ? emulator->GetContext() : nullptr;
    if (!context)
    {
        session.SendResponse(std::string("Error: no emulator selected") + NEWLINE);
        return;
    }
    const std::string sub = args.empty() ? std::string() : args[0];
    if (sub == "take" && !_companionId.empty())
    {
        session.SendResponse(std::string("Error: companion_session - a companion acts as the user and takes no "
                                         "session ('companion logout' first)") + NEWLINE);
        return;
    }
    if (sub == "take")
    {
        // The gate's implicit session for this connection gives way to the explicit one
        if (HoldsControl(context) && context->GetRunControlState().implicit)
        {
            context->ReleaseRunControl(_controlSession);
            _controlSession = unreal::UUID();
            _controlEmulator.reset();
        }
        if (HoldsControl(context))
        {
            session.SendResponse(std::string("This connection already holds run control") + NEWLINE);
            return;
        }
        const std::string client = args.size() > 1 ? args[1] : std::string("cli");
        const unreal::UUID owner = unreal::UUID::Generate();
        // Another client's implicit session gives way to an explicit take (the reply says whose)
        const EmulatorContext::RunControlState before = context->GetRunControlState();
        std::string reason;
        if (!context->TakeRunControl(owner, "cli", &reason, client, std::chrono::milliseconds(0),
                                     PeerAddressOf(session.GetSocket())))
        {
            session.SendResponse("Error: " + reason + " (do not retry)" + NEWLINE);
            return;
        }
        _controlSession = owner;
        _controlEmulator = emulator;
        const std::string tookOver = before.claimed && before.implicit
                                         ? " Took over the implicit session of " + before.surfaceLabel +
                                               (before.client.empty() ? std::string() : " (" + before.client + ")") + "."
                                         : std::string();
        session.SendResponse(std::string("Run control taken: the user sees it at the GUI and can take it back. ") +
                             "'session release' ends it; closing the connection does too." + tookOver + NEWLINE);
        return;
    }
    if (sub == "release")
    {
        const bool held = HoldsControl(context);
        if (!_controlSession.isNil() && _controlEmulator && _controlEmulator->GetContext())
            _controlEmulator->GetContext()->ReleaseRunControl(_controlSession);
        _controlSession = unreal::UUID();
        _controlEmulator.reset();
        session.SendResponse((held ? std::string("Run control released")
                                   : "This connection holds no session here. " +
                                         EmulatorContext::DescribeHolder(context->GetRunControlState())) +
                             NEWLINE);
        return;
    }
    const EmulatorContext::RunControlState state = context->GetRunControlState();
    std::string text = state.claimed ? "Run control held by " + state.surfaceLabel +
                                           (state.client.empty() ? std::string() : " (" + state.client + ")") +
                                           (state.implicit ? ", implicit" : ", explicit") +
                                           (state.leaseMs ? ", lease ends in " +
                                                                std::to_string((state.leaseLeftMs + 999) / 1000) + " s"
                                                          : std::string()) +
                                           (HoldsControl(context) ? " - this connection" : std::string())
                                     : std::string("Run control: free");
    for (const auto& [key, secondsLeft] : state.cooldowns)
        text += std::string(NEWLINE) + "  cooldown after a take-back: " + key + ", " + std::to_string(secondsLeft) + " s";
    session.SendResponse(text + NEWLINE);
}
