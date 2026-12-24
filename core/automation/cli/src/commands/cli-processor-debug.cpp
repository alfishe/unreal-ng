// CLI Debug and Stepping Commands
// Extracted from cli-processor.cpp - 2026-01-08

#include "cli-processor.h"

#include <algorithm>

#include <3rdparty/message-center/messagecenter.h>
#include <base/featuremanager.h>
#include <debugger/assembler/z80textassembler.h>
#include <debugger/debugerror.h>
#include <debugger/debugmanager.h>
#include <debugger/targets/cpuview.h>
#include <debugger/disassembler/disassemblywindow.h>
#include <debugger/disassembler/z80disasm.h>
#include <debugger/labels/labelmanager.h>
#include <debugger/labels/symbolcontrol.h>
#include <emulator/state/statenodejson.h>
#include <debugger/listing/listingparser.h>
#include <debugger/listing/sourcecontrol.h>
#include <emulator/emulator.h>
#include <emulator/emulatormanager.h>
#include <emulator/execution/runcontrol.h>
#include <emulator/memory/memory.h>
#include <emulator/notifications.h>
#include <emulator/platform.h>

#include <cctype>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <stdexcept>

// HandleStepIn - lines 879-1033

namespace
{
/// "Stopped at breakpoint #3 (write) at $9000" when a breakpoint ended the last steps, else nothing
std::string StepStopLine(const Emulator& emulator)
{
    const Emulator::BreakpointStop& stop = emulator.LastDirectStop();
    if (!stop.hit)
        return {};
    std::stringstream ss;
    ss << "Stopped at breakpoint #" << std::dec << stop.breakpointId << " (" << BreakpointHitKindName(stop.kind)
       << ") at $" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << stop.address << CLIProcessor::NEWLINE;
    return ss.str();
}

/// "--cpu gs" / "--cpu ms" in a label command: that card CPU's own labels (gs-debugger design §6.2), the pair taken out
/// of `args`; else the main CPU's. Null with the reason for an unknown name or a CPU the machine does not have
LabelManager* LabelsOf(EmulatorContext* ctx, std::vector<std::string>& args, std::string& error)
{
    DebugCpuId cpu = DebugCpuId::Main;
    for (size_t i = 0; i + 1 < args.size(); i++)
        if (args[i] == "--cpu")
        {
            if (!DebugManager::ParseCpuName(args[i + 1], cpu))
            {
                error = "Error: unknown cpu '" + args[i + 1] + "' (main, gs, ms)";
                return nullptr;
            }
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
            break;
        }
    LabelManager* labels = ctx->pDebugManager->GetLabelManager(cpu);
    if (!labels)
        error = cpu == DebugCpuId::Main ? "Label manager not available."
                                        : "Error: no " + std::string(DebugCpuName(cpu)) + " CPU in this emulator";
    return labels;
}
}  // namespace

// "Error: Run-control held by <surface>" while another surface (GDB) holds run control: the one rule for every
// command that advances the CPU (debugger additions tdd §5, F5). True when it answered
bool CLIProcessor::RunControlHeld(const ClientSession& session, const std::shared_ptr<Emulator>& emulator)
{
    EmulatorContext* ctx = emulator ? emulator->GetContext() : nullptr;
    if (!ctx || !ctx->IsRunControlClaimed() || HoldsControl(ctx))
        return false;
    session.SendResponse("Error: Run-control held by " + ctx->GetRunControlState().surfaceLabel +
                         ". Use that surface to step.");
    return true;
}

void CLIProcessor::HandleStepIn(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);

    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu gs / ms: the sound card CPU's step (cli-processor-cardcpu.cpp)
    if (HandleCardCpuCommand(session, *emulator, "step", args,
                             [&](const std::vector<std::string>& rest) { HandleStepIn(session, rest); }))
        return;

    // Check if the emulator is paused
    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    // Check run-control claim (GDB TDD §3.3 / 1A.7.2)
    auto* ctx = emulator->GetContext();
    if (ctx && ctx->IsRunControlClaimed() && !HoldsControl(ctx))
    {
        auto state = ctx->GetRunControlState();
        std::stringstream ss;
        ss << "Error: Run-control held by " << state.surfaceLabel << ". Use that surface to step.";
        session.SendResponse(ss.str());
        return;
    }

    // Parse step count argument
    int stepCount = 1;  // stepin always executes one instruction
    // Note: stepin ignores any count parameter - it always steps one instruction
    if (!args.empty())
    {
        // For stepin, we ignore the count parameter and always execute one instruction
        // This makes stepin behavior consistent and predictable
    }

    // Get memory and disassembler for instruction info
    Memory* memory = emulator->GetMemory();
    std::unique_ptr<Z80Disassembler>& disassembler = emulator->GetDebugManager()->GetDisassembler();

    if (!memory || !disassembler)
    {
        session.SendResponse("Error: Unable to access memory or disassembler.");
        return;
    }

    // Get the current PC and disassemble the instruction that's about to be executed
    Z80State* z80State = emulator->GetZ80State();
    if (!z80State)
    {
        session.SendResponse("Error: Unable to access Z80 state.\n");
        return;
    }

    // Store the current PC to show what's about to be executed
    uint16_t initialPC = z80State->pc;

    // Disassemble the instruction that's about to be executed
    uint8_t commandLen = 0;
    DecodedInstruction decodedBefore;
    std::vector<uint8_t> buffer(Z80Disassembler::MAX_INSTRUCTION_LENGTH);
    for (size_t i = 0; i < buffer.size(); i++)
    {
        buffer[i] = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(initialPC + i));
    }
    std::string instructionBefore = disassembler->disassembleSingleCommandWithRuntime(buffer, initialPC, &commandLen,
                                                                                      z80State, memory, &decodedBefore);

    // Execute the requested number of CPU cycles. Breakpoints are not skipped: one ends the steps
    // (an execution breakpoint before its instruction, a memory or port one after it)
    int executedCount = 0;
    for (int i = 0; i < stepCount; ++i)
    {
        emulator->RunSingleCPUCycle(false);
        const Emulator::BreakpointStop& stop = emulator->LastDirectStop();
        if (!(stop.hit && stop.kind == BreakpointHitKind::Execute))
            executedCount++;
        if (stop.hit)
            break;
    }
    stepCount = executedCount;

    // Get the Z80 state after execution
    z80State = emulator->GetZ80State();  // Refresh state after execution
    if (!z80State)
    {
        session.SendResponse("Error: Unable to access Z80 state after execution.");
        return;
    }

    // Get the new PC and disassemble the next instruction to be executed
    uint16_t newPC = z80State->pc;

    // Disassemble the next instruction to be executed
    for (size_t i = 0; i < Z80Disassembler::MAX_INSTRUCTION_LENGTH; i++)
    {
        buffer[i] = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(newPC + i));
    }

    DecodedInstruction decodedAfter;
    commandLen = 0;
    std::string instructionAfter =
        disassembler->disassembleSingleCommandWithRuntime(buffer, newPC, &commandLen, z80State, memory, &decodedAfter);

    // Format response with CPU state information
    std::stringstream ss;
    ss << "Executed " << stepCount << " instruction" << (stepCount != 1 ? "s" : "") << NEWLINE;
    ss << StepStopLine(*emulator);

    // Show executed instruction
    ss << std::hex << std::uppercase << std::setfill('0');
    ss << "Executed: [$" << std::setw(4) << initialPC << "] ";

    // Add hex dump of the executed instruction
    if (decodedBefore.instructionBytes.size() > 0)
    {
        for (uint8_t byte : decodedBefore.instructionBytes)
        {
            ss << std::setw(2) << static_cast<int>(byte) << " ";
        }
        // Add padding for alignment if needed
        for (size_t i = decodedBefore.instructionBytes.size(); i < 4; i++)
        {
            ss << "   ";
        }
    }

    ss << instructionBefore << NEWLINE;

    // Show next instruction
    ss << "Next:     [$" << std::setw(4) << newPC << "] ";

    // Add hex dump of the next instruction
    if (decodedAfter.instructionBytes.size() > 0)
    {
        for (uint8_t byte : decodedAfter.instructionBytes)
        {
            ss << std::setw(2) << static_cast<int>(byte) << " ";
        }
        // Add padding for alignment if needed
        for (size_t i = decodedAfter.instructionBytes.size(); i < 4; i++)
        {
            ss << "   ";
        }
    }

    ss << instructionAfter << "\n\n";

    // Format current PC and registers
    ss << "PC: $" << std::setw(4) << z80State->pc << "  ";

    // Show main registers (compact format)
    ss << "AF: $" << std::setw(4) << z80State->af << "  ";
    ss << "BC: $" << std::setw(4) << z80State->bc << "  ";
    ss << "DE: $" << std::setw(4) << z80State->de << "  ";
    ss << "HL: $" << std::setw(4) << z80State->hl << NEWLINE;

    // Show flags
    ss << "Flags: ";
    ss << (z80State->f & 0x80 ? "S" : "-");
    ss << (z80State->f & 0x40 ? "Z" : "-");
    ss << (z80State->f & 0x20 ? "5" : "-");
    ss << (z80State->f & 0x10 ? "H" : "-");
    ss << (z80State->f & 0x08 ? "3" : "-");
    ss << (z80State->f & 0x04 ? "P" : "-");
    ss << (z80State->f & 0x02 ? "N" : "-");
    ss << (z80State->f & 0x01 ? "C" : "-");
    ss << NEWLINE;

    // Add note about viewing full register state
    ss << "\nUse 'registers' command to view full CPU state\n";

    session.SendResponse(ss.str());
}

// HandleStepOver - lines 1035-1200
void CLIProcessor::HandleStepOver(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);

    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu gs / ms: the sound card CPU's step (cli-processor-cardcpu.cpp)
    if (HandleCardCpuCommand(session, *emulator, "stepover", args,
                             [&](const std::vector<std::string>& rest) { HandleStepOver(session, rest); }))
        return;

    // Check if the emulator is paused
    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    // Check run-control claim (GDB TDD §3.3 / 1A.7.2)
    auto* ctx = emulator->GetContext();
    if (ctx && ctx->IsRunControlClaimed() && !HoldsControl(ctx))
    {
        auto state = ctx->GetRunControlState();
        std::stringstream ss;
        ss << "Error: Run-control held by " << state.surfaceLabel << ". Use that surface to step.";
        session.SendResponse(ss.str());
        return;
    }

    // Get memory and disassembler for instruction info
    Memory* memory = emulator->GetMemory();
    std::unique_ptr<Z80Disassembler>& disassembler = emulator->GetDebugManager()->GetDisassembler();

    if (!memory || !disassembler)
    {
        session.SendResponse("Error: Unable to access memory or disassembler.");
        return;
    }

    // Get the current PC and disassemble the instruction that's about to be executed
    Z80State* z80State = emulator->GetZ80State();
    if (!z80State)
    {
        session.SendResponse("Error: Unable to access Z80 state.");
        return;
    }

    uint16_t initialPC = z80State->pc;

    // Disassemble the instruction that's about to be executed
    uint8_t commandLen = 0;
    DecodedInstruction decodedBefore;
    std::vector<uint8_t> buffer(Z80Disassembler::MAX_INSTRUCTION_LENGTH);
    for (size_t i = 0; i < buffer.size(); i++)
    {
        buffer[i] = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(initialPC + i));
    }
    std::string instructionBefore = disassembler->disassembleSingleCommandWithRuntime(buffer, initialPC, &commandLen,
                                                                                      z80State, memory, &decodedBefore);

    // Execute the step-over operation
    emulator->StepOver();

    // Get the updated Z80 state
    z80State = emulator->GetZ80State();
    if (!z80State)
    {
        session.SendResponse("Error: Unable to access Z80 state after step-over.");
        return;
    }

    uint16_t newPC = z80State->pc;

    // Determine if this was a simple step or actual step-over
    bool wasStepOver = (newPC != initialPC + decodedBefore.fullCommandLen);
    std::string operationType = wasStepOver ? "Step-over" : "Step-in (instruction didn't require step-over)";

    // Add instruction type information
    std::string instructionType = "";
    if (decodedBefore.hasJump && !decodedBefore.hasRelativeJump)
    {
        if (decodedBefore.isRst)
            instructionType = " (RST instruction)";
        else if (decodedBefore.opcode.mnem && strstr(decodedBefore.opcode.mnem, "call"))
            instructionType = " (CALL instruction)";
        else
            instructionType = " (JUMP instruction)";
    }
    else if (decodedBefore.isDjnz)
    {
        instructionType = " (DJNZ instruction)";
    }
    else if (decodedBefore.isBlockOp)
    {
        instructionType = " (Block instruction)";
    }
    else if (decodedBefore.hasCondition)
    {
        instructionType = " (Conditional instruction)";
    }

    // Disassemble the next instruction to be executed
    for (size_t i = 0; i < Z80Disassembler::MAX_INSTRUCTION_LENGTH; i++)
    {
        buffer[i] = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(newPC + i));
    }

    DecodedInstruction decodedAfter;
    commandLen = 0;
    std::string instructionAfter =
        disassembler->disassembleSingleCommandWithRuntime(buffer, newPC, &commandLen, z80State, memory, &decodedAfter);

    // Format response with CPU state information
    std::stringstream ss;
    ss << operationType << instructionType << " completed" << NEWLINE;

    // Show executed instruction
    ss << std::hex << std::uppercase << std::setfill('0');
    ss << "Executed: [$" << std::setw(4) << initialPC << "] ";

    // Add hex dump of the executed instruction
    if (decodedBefore.instructionBytes.size() > 0)
    {
        for (uint8_t byte : decodedBefore.instructionBytes)
        {
            ss << std::setw(2) << static_cast<int>(byte) << " ";
        }
        // Add padding for alignment if needed
        for (size_t i = decodedBefore.instructionBytes.size(); i < 4; i++)
        {
            ss << "   ";
        }
    }

    ss << instructionBefore << NEWLINE;

    // Show next instruction to be executed
    ss << "Next:     [$" << std::setw(4) << newPC << "] ";

    // Add hex dump of the next instruction
    if (decodedAfter.instructionBytes.size() > 0)
    {
        for (uint8_t byte : decodedAfter.instructionBytes)
        {
            ss << std::setw(2) << static_cast<int>(byte) << " ";
        }
        // Add padding for alignment if needed
        for (size_t i = decodedAfter.instructionBytes.size(); i < 4; i++)
        {
            ss << "   ";
        }
    }

    ss << instructionAfter << NEWLINE;

    // Show register state
    ss << NEWLINE << "Registers:" << NEWLINE;
    ss << "  PC: $" << std::setw(4) << z80State->pc << NEWLINE;
    ss << "  AF: $" << std::setw(4) << z80State->af << NEWLINE;
    ss << "  BC: $" << std::setw(4) << z80State->bc << NEWLINE;
    ss << "  DE: $" << std::setw(4) << z80State->de << NEWLINE;
    ss << "  HL: $" << std::setw(4) << z80State->hl << NEWLINE;
    ss << "  SP: $" << std::setw(4) << z80State->sp << NEWLINE;
    ss << "  IX: $" << std::setw(4) << z80State->ix << NEWLINE;
    ss << "  IY: $" << std::setw(4) << z80State->iy << NEWLINE;
    ss << "  Flags: ";
    ss << (z80State->f & 0x80 ? "S" : "-");
    ss << (z80State->f & 0x40 ? "Z" : "-");
    ss << (z80State->f & 0x20 ? "5" : "-");
    ss << (z80State->f & 0x10 ? "H" : "-");
    ss << (z80State->f & 0x08 ? "3" : "-");
    ss << (z80State->f & 0x04 ? "P" : "-");
    ss << (z80State->f & 0x02 ? "N" : "-");
    ss << (z80State->f & 0x01 ? "C" : "-");
    ss << NEWLINE;

    session.SendResponse(ss.str());
}

// HandleDebugMode - lines 2230-2280
void CLIProcessor::HandleDebugMode(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("Error: No emulator selected" + std::string(NEWLINE));
        return;
    }

    if (args.size() < 1)
    {
        // Show current mode
        bool isDebugMode = emulator->GetContext()->pCore->GetZ80()->isDebugMode;
        std::string mode = isDebugMode ? "on" : "off";
        session.SendResponse("Debug mode is currently " + mode + NEWLINE);
        session.SendResponse("Usage: debugmode <on|off>" + std::string(NEWLINE));
        return;
    }

    const std::string& mode = args[0];
    bool success = true;
    std::string response;

    // Through the 'debugmode' feature: its manager is the one writer of the CPU's debug mode (M4)
    FeatureManager* features = emulator->GetFeatureManager();
    if ((mode == "on" || mode == "off") && !features)
    {
        success = false;
        response = "Error: the emulator has no feature manager" + std::string(NEWLINE);
    }
    else if (mode == "on")
    {
        features->setFeature(Features::kDebugMode, true);
        response = "Debug mode enabled (slower, with breakpoint support)" + std::string(NEWLINE);
    }
    else if (mode == "off")
    {
        features->setFeature(Features::kDebugMode, false);
        response = "Debug mode disabled (faster, no breakpoints)" + std::string(NEWLINE);
    }
    else
    {
        success = false;
        response = "Error: Invalid parameter. Use 'on' or 'off'" + std::string(NEWLINE);
    }

    session.SendResponse(response);
    if (success)
    {
        // Also show the current mode after changing it
        bool isDebugMode = emulator->GetContext()->pCore->GetZ80()->isDebugMode;
        std::string currentMode = isDebugMode ? "on" : "off";
        session.SendResponse("Debug mode is now " + currentMode + NEWLINE);
    }
}

// HandleSteps - lines 2875-3048
void CLIProcessor::HandleSteps(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);

    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu gs / ms: the sound card CPU's step (cli-processor-cardcpu.cpp)
    if (HandleCardCpuCommand(session, *emulator, "steps", args,
                             [&](const std::vector<std::string>& rest) { HandleSteps(session, rest); }))
        return;

    // Check if the emulator is paused
    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    // Check run-control claim (GDB TDD §3.3 / 1A.7.2)
    auto* ctx = emulator->GetContext();
    if (ctx && ctx->IsRunControlClaimed() && !HoldsControl(ctx))
    {
        auto state = ctx->GetRunControlState();
        std::stringstream ss;
        ss << "Error: Run-control held by " << state.surfaceLabel << ". Use that surface to step.";
        session.SendResponse(ss.str());
        return;
    }

    // Parse step count argument
    int stepCount = 1;
    if (args.empty())
    {
        session.SendResponse("Usage: steps <count> - Execute 1 to N CPU instructions");
        return;
    }

    try
    {
        stepCount = std::stoi(args[0]);
        if (stepCount < 1)
        {
            session.SendResponse("Error: Step count must be at least 1");
            return;
        }
        if (stepCount > 1000)
        {
            session.SendResponse("Error: Step count cannot exceed 1000");
            return;
        }
    }
    catch (...)
    {
        session.SendResponse("Error: Invalid step count. Must be a number between 1 and 1000");
        return;
    }

    // Get memory and disassembler for instruction info
    Memory* memory = emulator->GetMemory();
    std::unique_ptr<Z80Disassembler>& disassembler = emulator->GetDebugManager()->GetDisassembler();

    if (!memory || !disassembler)
    {
        session.SendResponse("Error: Unable to access memory or disassembler.");
        return;
    }

    // Get the current PC and disassemble the instruction that's about to be executed
    Z80State* z80State = emulator->GetZ80State();
    if (!z80State)
    {
        session.SendResponse("Error: Unable to access Z80 state.");
        return;
    }

    // Store the current PC to show what's about to be executed
    uint16_t initialPC = z80State->pc;

    // Disassemble the instruction that's about to be executed
    uint8_t commandLen = 0;
    DecodedInstruction decodedBefore;
    std::vector<uint8_t> buffer(Z80Disassembler::MAX_INSTRUCTION_LENGTH);
    for (size_t i = 0; i < buffer.size(); i++)
    {
        buffer[i] = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(initialPC + i));
    }
    std::string instructionBefore = disassembler->disassembleSingleCommandWithRuntime(buffer, initialPC, &commandLen,
                                                                                      z80State, memory, &decodedBefore);

    // Execute the requested number of CPU cycles. Breakpoints are not skipped: one ends the steps
    // (an execution breakpoint before its instruction, a memory or port one after it)
    int executedCount = 0;
    for (int i = 0; i < stepCount; ++i)
    {
        emulator->RunSingleCPUCycle(false);
        const Emulator::BreakpointStop& stop = emulator->LastDirectStop();
        if (!(stop.hit && stop.kind == BreakpointHitKind::Execute))
            executedCount++;
        if (stop.hit)
            break;
    }
    stepCount = executedCount;

    // Get the Z80 state after execution
    z80State = emulator->GetZ80State();  // Refresh state after execution
    if (!z80State)
    {
        session.SendResponse("Error: Unable to access Z80 state after execution.");
        return;
    }

    // Get the new PC and disassemble the next instruction to be executed
    uint16_t newPC = z80State->pc;

    // Disassemble the next instruction to be executed
    for (size_t i = 0; i < Z80Disassembler::MAX_INSTRUCTION_LENGTH; i++)
    {
        buffer[i] = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(newPC + i));
    }

    DecodedInstruction decodedAfter;
    commandLen = 0;
    std::string instructionAfter =
        disassembler->disassembleSingleCommandWithRuntime(buffer, newPC, &commandLen, z80State, memory, &decodedAfter);

    // Format response with CPU state information
    std::stringstream ss;
    ss << "Executed " << stepCount << " instruction" << (stepCount != 1 ? "s" : "") << NEWLINE;
    ss << StepStopLine(*emulator);

    // Show executed instruction
    ss << std::hex << std::uppercase << std::setfill('0');
    ss << "Executed: [$" << std::setw(4) << initialPC << "] ";

    // Add hex dump of the executed instruction
    if (decodedBefore.instructionBytes.size() > 0)
    {
        for (uint8_t byte : decodedBefore.instructionBytes)
        {
            ss << std::setw(2) << static_cast<int>(byte) << " ";
        }
        // Add padding for alignment if needed
        for (size_t i = decodedBefore.instructionBytes.size(); i < 4; i++)
        {
            ss << "   ";
        }
    }

    ss << instructionBefore << NEWLINE;

    // Show next instruction
    ss << "Next:     [$" << std::setw(4) << newPC << "] ";

    // Add hex dump of the next instruction
    if (decodedAfter.instructionBytes.size() > 0)
    {
        for (uint8_t byte : decodedAfter.instructionBytes)
        {
            ss << std::setw(2) << static_cast<int>(byte) << " ";
        }
        // Add padding for alignment if needed
        for (size_t i = decodedAfter.instructionBytes.size(); i < 4; i++)
        {
            ss << "   ";
        }
    }

    ss << instructionAfter << "\n\n";

    // Format current PC and registers
    ss << "PC: $" << std::setw(4) << z80State->pc << "  ";

    // Show main registers (compact format)
    ss << "AF: $" << std::setw(4) << z80State->af << "  ";
    ss << "BC: $" << std::setw(4) << z80State->bc << "  ";
    ss << "DE: $" << std::setw(4) << z80State->de << "  ";
    ss << "HL: $" << std::setw(4) << z80State->hl << NEWLINE;

    // Show flags
    ss << "Flags: ";
    ss << (z80State->f & 0x80 ? "S" : "-");
    ss << (z80State->f & 0x40 ? "Z" : "-");
    ss << (z80State->f & 0x20 ? "5" : "-");
    ss << (z80State->f & 0x10 ? "H" : "-");
    ss << (z80State->f & 0x08 ? "3" : "-");
    ss << (z80State->f & 0x04 ? "P" : "-");
    ss << (z80State->f & 0x02 ? "N" : "-");
    ss << (z80State->f & 0x01 ? "C" : "-");
    ss << NEWLINE;

    // Add note about viewing full register state
    ss << "\nUse 'registers' command to view full CPU state\n";

    session.SendResponse(ss.str());
}

// Atomic Stepping Commands

namespace
{
/// A run count 1..max from the command line; else the refusal (RunCountRefusal) and false: nothing runs, nothing is cut
bool ParseRunCount(const ClientSession& session, const std::string& text, const char* unit, uint64_t max,
                   uint64_t& count)
{
    try
    {
        size_t used = 0;
        if (text.empty() || text[0] == '-')
            throw std::invalid_argument(text);
        count = std::stoull(text, &used);
        if (used != text.size())
            throw std::invalid_argument(text);
    }
    catch (...)
    {
        session.SendResponse("Error: Invalid count '" + text + "'. Must be a number between 1 and " +
                             std::to_string(max));
        return false;
    }
    if (count < 1 || count > max)
    {
        session.SendResponse("Error: " + execution::RunCountRefusal(unit, count, max));
        return false;
    }
    return true;
}

/// What a counted run did, in the planes' words (RunOutcomeText), then PC and SP
void SendRunOutcome(const ClientSession& session, Emulator& emulator, const char* unit, uint64_t requested,
                    const Emulator::DirectRunResult& result)
{
    const execution::RunOutcome outcome =
        execution::RunOutcomeOf(unit, requested, result.frames, result.tstates, result.reached);
    std::stringstream ss;
    ss << execution::RunOutcomeText(emulator, outcome) << CLIProcessor::NEWLINE;
    if (Z80State* z80 = emulator.GetZ80State())
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80->pc << "  SP: $" << std::setw(4) << z80->sp << CLIProcessor::NEWLINE;
    }
    session.SendResponse(ss.str());
}
}  // namespace


void CLIProcessor::HandleRunTStates(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    if (args.empty())
    {
        session.SendResponse("Usage: run_tstates <count> [breakpoints] - Run N t-states (1 t-state = 1 ULA step / 2 "
                             "pixels; 1.." + std::to_string(execution::kMaxRunTStates) + ", on the run_frames timeline)");
        return;
    }

    uint64_t count = 0;
    if (!ParseRunCount(session, args[0], "tstates", execution::kMaxRunTStates, count))
        return;
    const bool breakpoints = args.size() > 1 && (args[1] == "breakpoints" || args[1] == "bp");

    // On the direct-run timeline, as every plane's run_tstates: slices end where one run ends
    const Emulator::DirectRunResult result = emulator->RunTStates(count, !breakpoints, /*onTimeline=*/true);
    SendRunOutcome(session, *emulator, "tstates", count, result);
}

void CLIProcessor::HandleRunToScanline(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    if (args.empty())
    {
        session.SendResponse("Usage: run_to_scanline <line> - Run until scanline N boundary (0-319)");
        return;
    }

    unsigned scanline = 0;
    try
    {
        scanline = static_cast<unsigned>(std::stoul(args[0]));
    }
    catch (...)
    {
        session.SendResponse("Error: Invalid scanline number");
        return;
    }

    emulator->RunUntilScanline(scanline);

    Z80State* z80 = emulator->GetZ80State();
    std::stringstream ss;
    ss << "Ran to scanline " << scanline << NEWLINE;
    if (z80)
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80->pc << "  SP: $" << std::setw(4) << z80->sp << NEWLINE;
    }
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleRunNScanlines(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    if (args.empty())
    {
        session.SendResponse("Usage: run_scanlines <count> - Run N complete scanlines from current position");
        return;
    }

    unsigned count = 0;
    try
    {
        count = static_cast<unsigned>(std::stoul(args[0]));
        if (count < 1 || count > 1000)
        {
            session.SendResponse("Error: Scanline count must be between 1 and 1000");
            return;
        }
    }
    catch (...)
    {
        session.SendResponse("Error: Invalid count. Must be a number between 1 and 1000");
        return;
    }

    emulator->RunNScanlines(count);

    Z80State* z80 = emulator->GetZ80State();
    std::stringstream ss;
    ss << "Ran " << count << " scanlines" << NEWLINE;
    if (z80)
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80->pc << "  SP: $" << std::setw(4) << z80->sp << NEWLINE;
    }
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleRunToPixel(const ClientSession& session, const std::vector<std::string>& /*args*/)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    emulator->RunUntilNextScreenPixel();

    Z80State* z80 = emulator->GetZ80State();
    std::stringstream ss;
    ss << "Ran to next screen pixel" << NEWLINE;
    if (z80)
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80->pc << "  SP: $" << std::setw(4) << z80->sp << NEWLINE;
    }
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleRunToInterrupt(const ClientSession& session, const std::vector<std::string>& /*args*/)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    emulator->RunUntilInterrupt();

    Z80State* z80 = emulator->GetZ80State();
    std::stringstream ss;
    ss << "Ran to interrupt" << NEWLINE;
    if (z80)
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80->pc << "  SP: $" << std::setw(4) << z80->sp << NEWLINE;
    }
    session.SendResponse(ss.str());
}

// Run one complete video frame
void CLIProcessor::HandleRunFrame(const ClientSession& session, const std::vector<std::string>& /*args*/)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    emulator->RunFrame();

    Z80State* z80 = emulator->GetZ80State();
    std::stringstream ss;
    ss << "Ran one frame" << NEWLINE;
    if (z80)
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80->pc << "  SP: $" << std::setw(4) << z80->sp << NEWLINE;
    }
    session.SendResponse(ss.str());
}

// Run N complete video frames
void CLIProcessor::HandleRunFrames(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    if (args.empty())
    {
        session.SendResponse("Usage: run_frames <count> [breakpoints] - Run N video frames (1.." +
                             std::to_string(execution::kMaxRunFrames) + "; split-independent: 30 + 70 == 100)");
        return;
    }

    uint64_t count = 0;
    if (!ParseRunCount(session, args[0], "frames", execution::kMaxRunFrames, count))
        return;
    const bool breakpoints = args.size() > 1 && (args[1] == "breakpoints" || args[1] == "bp");

    const Emulator::DirectRunResult result = emulator->RunNFrames(static_cast<unsigned>(count), !breakpoints);
    SendRunOutcome(session, *emulator, "frames", count, result);
}

// Run N CPU cycles (instructions)
void CLIProcessor::HandleRunNCycles(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    if (args.empty())
    {
        session.SendResponse("Usage: run_ncycles <count> - Run N CPU cycles (instructions)");
        return;
    }

    unsigned count = 0;
    try
    {
        count = static_cast<unsigned>(std::stoul(args[0]));
        if (count < 1 || count > execution::kMaxRunSteps)
        {
            session.SendResponse("Error: " + execution::RunCountRefusal("instructions", count, execution::kMaxRunSteps));
            return;
        }
    }
    catch (...)
    {
        session.SendResponse("Error: Invalid count. Must be a number between 1 and " +
                             std::to_string(execution::kMaxRunSteps));
        return;
    }

    const unsigned executed = emulator->RunNCPUCycles(count, false);

    Z80State* z80 = emulator->GetZ80State();
    std::stringstream ss;
    ss << "Ran " << executed << " CPU cycles" << NEWLINE;
    ss << StepStopLine(*emulator);
    if (z80)
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80->pc << "  SP: $" << std::setw(4) << z80->sp << NEWLINE;
    }
    session.SendResponse(ss.str());
}

// HandleDisasm - disassemble Z80 code at address or PC
void CLIProcessor::HandleDisasm(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu gs / ms: the sound card CPU's code from its PC (cli-processor-cardcpu.cpp)
    if (HandleCardCpuCommand(session, *emulator, "disasm", args,
                             [&](const std::vector<std::string>& rest) { HandleDisasm(session, rest); }))
        return;

    Memory* memory = emulator->GetMemory();
    std::unique_ptr<Z80Disassembler>& disassembler = emulator->GetDebugManager()->GetDisassembler();

    if (!memory || !disassembler)
    {
        session.SendResponse("Error: Unable to access memory or disassembler.");
        return;
    }

    // Parse arguments: disasm [address] [count] [before]
    uint16_t address = emulator->GetZ80State()->pc;  // Default: PC
    int count = 10;  // Default count
    int before = 0;  // Rows above the address (the virtual window's backward sync)

    try {
        if (args.size() >= 1)
        {
            const std::string& addrStr = args[0];
            if (addrStr.find("0x") == 0 || addrStr.find("0X") == 0 || addrStr.find("$") == 0)
                address = static_cast<uint16_t>(std::stoul(addrStr.substr(addrStr[0] == '$' ? 1 : 2), nullptr, 16));
            else
                address = static_cast<uint16_t>(std::stoul(addrStr));
        }
        if (args.size() >= 2)
        {
            count = std::stoi(args[1]);
            if (count < 1) count = 1;
            if (count > 100) count = 100;
        }
        if (args.size() >= 3)
            before = std::clamp(std::stoi(args[2]), 0, 100);
    } catch (...) {
        session.SendResponse("Error: Invalid address, count or before. Usage: disasm [address] [count] [before]");
        return;
    }

    std::stringstream ss;
    ss << std::hex << std::uppercase << std::setfill('0');

    // The virtual window: anchors (PC, labels, breakpoints, the markup) and the markup's data ranges as db rows
    disasm::EmulatorSource source(emulator->GetContext());
    disasm::Window window(*disassembler, source);
    for (const disasm::Row& row : window.Around(address, static_cast<size_t>(before), static_cast<size_t>(count)))
    {
        // Format: $XXXX: XX XX XX XX  mnemonic
        ss << "$" << std::setw(4) << row.address << ": ";
        for (uint8_t j = 0; j < row.length; ++j)
            ss << std::setw(2) << static_cast<int>(row.bytes[j]) << " ";
        for (int j = row.length; j < 4; ++j)
            ss << "   ";
        ss << " " << row.mnemonic << NEWLINE;
    }

    session.SendResponse(ss.str());
}

// HandleDisasmPage - disassemble from physical RAM/ROM page
void CLIProcessor::HandleDisasmPage(const ClientSession& session, const std::vector<std::string>& argsIn)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu: the disassembly of a machine page is the main CPU's only (a card CPU is refused, code not_supported)
    std::vector<std::string> args = argsIn;
    if (!MainCpuOnly(session, *emulator, args, "the disassembly of a machine page"))
        return;

    Memory* memory = emulator->GetMemory();
    std::unique_ptr<Z80Disassembler>& disassembler = emulator->GetDebugManager()->GetDisassembler();

    if (!memory || !disassembler)
    {
        session.SendResponse("Error: Unable to access memory or disassembler.");
        return;
    }

    // Parse arguments: disasm_page <ram|rom> <page> [offset] [count]
    if (args.size() < 2)
    {
        session.SendResponse("Usage: disasm_page <ram|rom> <page> [offset] [count]\n"
                             "Example: disasm_page rom 2 0 20  (TR-DOS ROM start)");
        return;
    }

    std::string type = args[0];
    bool isROM = (type == "rom");
    if (type != "rom" && type != "ram")
    {
        session.SendResponse("Error: First argument must be 'ram' or 'rom'");
        return;
    }

    uint8_t page = 0;
    uint16_t offset = 0;
    int count = 10;

    try {
        page = static_cast<uint8_t>(std::stoul(args[1]));
        if (args.size() >= 3)
        {
            const std::string& offStr = args[2];
            if (offStr.find("0x") == 0 || offStr.find("0X") == 0 || offStr.find("$") == 0)
                offset = static_cast<uint16_t>(std::stoul(offStr.substr(offStr[0] == '$' ? 1 : 2), nullptr, 16));
            else
                offset = static_cast<uint16_t>(std::stoul(offStr));
        }
        if (args.size() >= 4)
        {
            count = std::stoi(args[3]);
            if (count < 1) count = 1;
            if (count > 100) count = 100;
        }
    } catch (...) {
        session.SendResponse("Error: Invalid parameters. Usage: disasm_page <ram|rom> <page> [offset] [count]");
        return;
    }

    if (offset >= PAGE_SIZE) offset = PAGE_SIZE - 1;

    uint8_t* pageBase = isROM ? memory->ROMPageHostAddress(page) : memory->RAMPageAddress(page);
    if (!pageBase)
    {
        session.SendResponse("Error: Invalid page number");
        return;
    }

    std::stringstream ss;
    ss << type << " page " << static_cast<int>(page) << " @ offset $" << std::hex << std::uppercase << offset << ":" << NEWLINE;
    ss << std::hex << std::uppercase << std::setfill('0');

    uint16_t currentOffset = offset;
    for (int i = 0; i < count && currentOffset < PAGE_SIZE; ++i)
    {
        std::vector<uint8_t> buffer(4);
        for (int j = 0; j < 4 && (currentOffset + j) < PAGE_SIZE; ++j)
            buffer[j] = pageBase[currentOffset + j];

        uint8_t cmdLen = 0;
        DecodedInstruction decoded;
        std::string mnemonic = disassembler->disassembleSingleCommand(buffer, currentOffset, &cmdLen, &decoded);
        if (cmdLen == 0) cmdLen = 1;

        // Format: $XXXX: XX XX XX XX  mnemonic
        ss << "$" << std::setw(4) << currentOffset << ": ";
        for (uint8_t j = 0; j < cmdLen; ++j)
            ss << std::setw(2) << static_cast<int>(buffer[j]) << " ";
        for (int j = cmdLen; j < 4; ++j)
            ss << "   ";
        ss << " " << mnemonic << NEWLINE;

        currentOffset += cmdLen;
    }

    session.SendResponse(ss.str());
}

// ============================================================================
// Label/Symbol Management Commands
// ============================================================================

void CLIProcessor::HandleLabel(const ClientSession& session, const std::vector<std::string>& arguments)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    auto* ctx = emulator->GetContext();
    if (!ctx || !ctx->pDebugManager)
    {
        session.SendResponse("Debug manager not available.");
        return;
    }

    // --cpu gs / ms: the card CPU's own labels
    std::vector<std::string> args = arguments;
    std::string error;
    LabelManager* labelMgr = LabelsOf(ctx, args, error);
    if (!labelMgr)
    {
        session.SendResponse(error);
        return;
    }

    if (args.empty())
    {
        std::stringstream ss;
        ss << "Usage:" << NEWLINE;
        ss << "  label <name>                    - Get label by name" << NEWLINE;
        ss << "  label add <name> <addr>         - Add label" << NEWLINE;
        ss << "  label remove <name>             - Remove label" << NEWLINE;
        ss << "  label toggle <name>             - Toggle active state" << NEWLINE;
        ss << "  label resolve <name|addr>       - Resolve name or address to label(s)" << NEWLINE;
        ss << "  (--cpu gs|ms: the sound card CPU's own labels)" << NEWLINE;
        session.SendResponse(ss.str());
        return;
    }

    const std::string& subcmd = args[0];

    if (subcmd == "add" && args.size() >= 3)
    {
        const std::string& name = args[1];
        uint16_t address = 0;
        try
        {
            address = static_cast<uint16_t>(std::stoul(args[2], nullptr, 0));
        }
        catch (...)
        {
            session.SendResponse("Error: Invalid address.");
            return;
        }

        std::string type, module, comment;
        uint16_t bank = UINT16_MAX;

        for (size_t i = 3; i < args.size(); i++)
        {
            if (args[i] == "--type" && i + 1 < args.size())
                type = args[++i];
            else if (args[i] == "--module" && i + 1 < args.size())
                module = args[++i];
            else if (args[i] == "--bank" && i + 1 < args.size())
                bank = static_cast<uint16_t>(std::stoul(args[++i], nullptr, 0));
            else if (args[i] == "--comment" && i + 1 < args.size())
                comment = args[++i];
        }

        if (labelMgr->AddLabel(name, address, bank, UINT16_MAX, type, module, comment))
            session.SendResponse("Label '" + name + "' added at $" +
                (std::stringstream() << std::hex << std::uppercase << address).str() + NEWLINE);
        else
            session.SendResponse("Error: Failed to add label." + std::string(NEWLINE));
    }
    else if (subcmd == "remove" && args.size() >= 2)
    {
        if (labelMgr->RemoveLabel(args[1]))
            session.SendResponse("Label '" + args[1] + "' removed." + std::string(NEWLINE));
        else
            session.SendResponse("Error: Label not found." + std::string(NEWLINE));
    }
    else if (subcmd == "toggle" && args.size() >= 2)
    {
        auto label = labelMgr->GetLabelByName(args[1]);
        if (label)
        {
            label->active = !label->active;
            session.SendResponse("Label '" + args[1] + "' " +
                (label->active ? "activated" : "deactivated") + "." + std::string(NEWLINE));
        }
        else
            session.SendResponse("Error: Label not found." + std::string(NEWLINE));
    }
    else if (subcmd == "resolve" && args.size() >= 2)
    {
        // Name direction: exact label lookup. Address direction (0x/$/decimal):
        // exact label + aliases + nearest labels around the address.
        const std::string& query = args[1];
        std::stringstream ss;
        ss << std::hex << std::uppercase << std::setfill('0');

        bool looksLikeAddress = false;
        uint16_t address = 0;
        if (query.rfind("0x", 0) == 0 || query.rfind("0X", 0) == 0 || (!query.empty() && query[0] == '$'))
        {
            looksLikeAddress = true;
            try
            {
                const std::string digits = query[0] == '$' ? query.substr(1) : query.substr(2);
                address = static_cast<uint16_t>(std::stoul(digits, nullptr, 16));
            }
            catch (...)
            {
                session.SendResponse("Error: Invalid address format.");
                return;
            }
        }
        else
        {
            for (char c : query)
            {
                if (!std::isdigit(static_cast<unsigned char>(c)))
                    break;
                looksLikeAddress = true;
            }
            if (looksLikeAddress)
            {
                try
                {
                    address = static_cast<uint16_t>(std::stoul(query));
                }
                catch (...)
                {
                    looksLikeAddress = false;
                }
            }
        }

        if (!looksLikeAddress)
        {
            auto label = labelMgr->GetLabelByName(query);
            if (!label)
            {
                std::stringstream hint;
                hint << "Error: Label not found: " << query;
                if (labelMgr->GetLabelCount() == 0)
                    hint << " (no labels loaded — 'symbols load <file>' first)";
                session.SendResponse(hint.str() + std::string(NEWLINE));
                return;
            }

            ss << "Label: " << label->name << " = $" << std::setw(4) << label->address << NEWLINE;
            if (!label->type.empty())
                ss << "Type: " << label->type << NEWLINE;
            session.SendResponse(ss.str());
            return;
        }

        ss << "Address: $" << std::setw(4) << address << NEWLINE;

        auto exact = labelMgr->GetLabelByZ80Address(address);
        if (exact)
        {
            ss << "Exact: " << exact->name << NEWLINE;
        }

        auto atAddress = labelMgr->GetAllLabelsAtAddress(address);
        if (atAddress.size() > 1)
        {
            ss << "Aliases:" << NEWLINE;
            for (const auto& l : atAddress)
                ss << "  $" << std::setw(4) << l->address << "  " << l->name << NEWLINE;
        }

        // Nearest labels around the address — context for disassembly annotation
        const Label* bestBelow = nullptr;
        const Label* bestAbove = nullptr;
        for (const auto& l : labelMgr->GetAllLabels())
        {
            if (l->address < address && (!bestBelow || l->address > bestBelow->address))
                bestBelow = l.get();
            else if (l->address > address && (!bestAbove || l->address < bestAbove->address))
                bestAbove = l.get();
        }
        if (bestBelow)
        {
            ss << std::dec;
            ss << "Nearest below: " << bestBelow->name << " (-" << (address - bestBelow->address) << ")" << NEWLINE;
        }
        if (bestAbove)
        {
            ss << std::dec;
            ss << "Nearest above: " << bestAbove->name << " (+" << (bestAbove->address - address) << ")" << NEWLINE;
        }

        if (!exact && atAddress.empty())
            ss << "No label at this address." << NEWLINE;

        session.SendResponse(ss.str());
    }
    else
    {
        auto label = labelMgr->GetLabelByName(args[0]);
        if (label)
        {
            std::stringstream ss;
            ss << std::hex << std::uppercase << std::setfill('0');
            ss << "Name: " << label->name << NEWLINE;
            ss << "Address: $" << std::setw(4) << label->address << NEWLINE;
            if (label->bank != UINT16_MAX)
                ss << "Bank: " << std::dec << label->bank << " (" << (label->isROM() ? "ROM" : "RAM") << ")" << NEWLINE;
            if (!label->type.empty())
                ss << "Type: " << label->type << NEWLINE;
            if (!label->module.empty())
                ss << "Module: " << label->module << NEWLINE;
            if (!label->comment.empty())
                ss << "Comment: " << label->comment << NEWLINE;
            ss << "Active: " << (label->active ? "yes" : "no") << NEWLINE;
            session.SendResponse(ss.str());
        }
        else
            session.SendResponse("Label not found: " + args[0] + NEWLINE);
    }
}

void CLIProcessor::HandleLabels(const ClientSession& session, const std::vector<std::string>& arguments)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    auto* ctx = emulator->GetContext();
    if (!ctx || !ctx->pDebugManager)
    {
        session.SendResponse("Debug manager not available.");
        return;
    }

    // --cpu gs / ms: the card CPU's own labels
    std::vector<std::string> args = arguments;
    std::string error;
    LabelManager* labelMgr = LabelsOf(ctx, args, error);
    if (!labelMgr)
    {
        session.SendResponse(error);
        return;
    }

    LabelManager::LabelFilter filter;

    for (size_t i = 0; i < args.size(); i++)
    {
        if (args[i] == "--module" && i + 1 < args.size())
            filter.module = args[++i];
        else if (args[i] == "--type" && i + 1 < args.size())
            filter.type = args[++i];
        else if (args[i] == "--bank" && i + 1 < args.size())
            filter.bank = static_cast<uint16_t>(std::stoul(args[++i], nullptr, 0));
        else if (args[i] == "--active")
            filter.activeOnly = true;
        else if (args[i] == "--from" && i + 1 < args.size())
            filter.addressFrom = static_cast<uint16_t>(std::stoul(args[++i], nullptr, 0));
        else if (args[i] == "--to" && i + 1 < args.size())
            filter.addressTo = static_cast<uint16_t>(std::stoul(args[++i], nullptr, 0));
    }

    auto labels = labelMgr->GetLabels(filter);

    std::stringstream ss;
    ss << std::hex << std::uppercase << std::setfill('0');
    ss << "Labels (" << std::dec << labels.size() << " of " << labelMgr->GetLabelCount() << "):" << NEWLINE;

    for (const auto& label : labels)
    {
        ss << std::hex << "  $" << std::setw(4) << label->address << "  " << label->name;
        if (!label->type.empty())
            ss << " [" << label->type << "]";
        if (!label->module.empty())
            ss << " (" << label->module << ")";
        if (!label->active)
            ss << " (inactive)";
        ss << NEWLINE;
    }

    session.SendResponse(ss.str());
}

void CLIProcessor::HandleSymbols(const ClientSession& session, const std::vector<std::string>& arguments)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    auto* ctx = emulator->GetContext();
    if (!ctx || !ctx->pDebugManager)
    {
        session.SendResponse("Debug manager not available.");
        return;
    }

    // --cpu gs / ms: the card CPU's own labels
    std::vector<std::string> args = arguments;
    std::string error;
    LabelManager* labelMgr = LabelsOf(ctx, args, error);
    if (!labelMgr)
    {
        session.SendResponse(error);
        return;
    }

    if (args.empty())
    {
        std::stringstream ss;
        ss << "Usage:" << NEWLINE;
        ss << "  symbols load <file>             - Load symbol file" << NEWLINE;
        ss << "  symbols save <file>             - Save symbols to file" << NEWLINE;
        ss << "  symbols clear                   - Clear all symbols" << NEWLINE;
        ss << "  symbols info                    - Show symbol count" << NEWLINE;
        ss << "  symbols formats                 - Symbol file formats" << NEWLINE;
        ss << "  symbols detect <file>           - Which format a file is" << NEWLINE;
        ss << "  symbols sets                    - Symbol sets: user, one per file, named" << NEWLINE;
        ss << "  symbols set <id> on|off         - Show / hide a set's labels" << NEWLINE;
        ss << "  symbols set <id> priority <n>   - Higher wins (user 1000000, files 100+)" << NEWLINE;
        ss << "  symbols drop <id>               - Remove a set" << NEWLINE;
        ss << "  symbols import <file> [--format f] [--set s] [--space ram3] [--base n] [--policy both|keep|replace|fail]" << NEWLINE;
        ss << "  symbols export <file> [--format f] [--sets a,b] [--pages fold|comment|drop]" << NEWLINE;
        ss << "  symbols scan                    - Label tables of assemblers in RAM (ALASM, XAS)" << NEWLINE;
        ss << "  symbols import-live [--scanner s] [--page n] [--offset n] [--set s] [--policy p]" << NEWLINE;
        ss << "  symbols import-source <source|image|disk:A/NAME.T> [--main NAME] [--set s] [--generated]  - labels of a source" << NEWLINE;
        ss << "  (add --json for the reply as JSON; --cpu gs|ms: the sound card CPU's own store)" << NEWLINE;
        session.SendResponse(ss.str());
        return;
    }

    const std::string& subcmd = args[0];

    if (subcmd == "formats" || subcmd == "detect" || subcmd == "sets" || subcmd == "set" || subcmd == "drop" ||
        subcmd == "import" || subcmd == "export" || subcmd == "scan" || subcmd == "import-live" || subcmd == "import-source")
    {
        HandleSymbolVerb(session, ctx, arguments);
        return;
    }

    if (subcmd == "load" && args.size() >= 2)
    {
        if (labelMgr->LoadLabels(args[1]))
            session.SendResponse("Loaded " + std::to_string(labelMgr->GetLabelCount()) +
                " symbols from " + args[1] + NEWLINE);
        else
            session.SendResponse("Error: Failed to load symbols from " + args[1] + NEWLINE);
    }
    else if (subcmd == "save" && args.size() >= 2)
    {
        if (labelMgr->SaveLabels(args[1]))
            session.SendResponse("Saved " + std::to_string(labelMgr->GetLabelCount()) +
                " symbols to " + args[1] + NEWLINE);
        else
            session.SendResponse("Error: Failed to save symbols to " + args[1] + NEWLINE);
    }
    else if (subcmd == "clear")
    {
        labelMgr->ClearAllLabels();
        session.SendResponse("All symbols cleared." + std::string(NEWLINE));
    }
    else if (subcmd == "info")
    {
        session.SendResponse("Symbol count: " + std::to_string(labelMgr->GetLabelCount()) + NEWLINE);
    }
    else
    {
        session.SendResponse("Unknown subcommand: " + subcmd + NEWLINE);
    }
}

// symbols formats | detect | sets | set | drop | import | export: SymbolControl's verbs (the same checks and fields as
// the WebAPI, MCP, Lua and Python); positional arguments and --name value options, --json prints the reply as is
void CLIProcessor::HandleSymbolVerb(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args)
{
    const std::string& verb = args[0];
    SymbolRequest request{verb, {}};
    bool json = false;
    std::vector<std::string> positional;
    for (size_t i = 1; i < args.size(); i++)
    {
        if (args[i] == "--json")
            json = true;
        else if (args[i].size() > 2 && args[i].compare(0, 2, "--") == 0)
        {
            const std::string name = args[i].substr(2);
            request.options[name] = i + 1 < args.size() ? args[++i] : std::string();
        }
        else
            positional.push_back(args[i]);
    }
    if ((verb == "detect" || verb == "import" || verb == "export" || verb == "import-source") && !positional.empty())
        request.options["path"] = positional[0];
    if ((verb == "set" || verb == "drop") && !positional.empty())
        request.options["id"] = positional[0];
    if (verb == "set" && positional.size() >= 2)
    {
        if (positional[1] == "priority")
            request.options["priority"] = positional.size() >= 3 ? positional[2] : std::string();
        else
            request.options["enabled"] = positional[1];
    }

    const SymbolReply reply = SymbolControl(context).Execute(request);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }

    const StateNode& body = reply.body;
    const auto text = [&](const char* key) {
        const StateNode* n = body.find(key);
        return n && n->kind == StateNode::Kind::String ? n->s : std::string("-");
    };
    const auto number = [&](const StateNode& node, const char* key) {
        const StateNode* n = node.find(key);
        return n ? std::to_string(n->i) : std::string("0");
    };
    std::stringstream ss;
    if (verb == "formats")
    {
        for (const StateNode& f : body.find("formats")->items)
        {
            std::string extensions;
            for (const StateNode& e : f.find("extensions")->items)
                extensions += (extensions.empty() ? "" : " ") + e.s;
            ss << f.find("id")->s << "  " << f.find("title")->s << "  [" << f.find("family")->s << "] " << extensions << NEWLINE;
        }
    }
    else if (verb == "detect")
    {
        ss << "Format: " << text("format") << " (score " << number(body, "score") << ")" << NEWLINE;
        for (const StateNode& c : body.find("candidates")->items)
            ss << "  " << c.find("format")->s << "  " << number(c, "score") << NEWLINE;
    }
    else if (verb == "sets")
    {
        for (const StateNode& set : body.find("sets")->items)
            ss << (set.find("enabled")->b ? "on  " : "off ") << set.find("priority")->i << "  " << set.find("id")->s << "  ("
               << set.find("symbols")->i << " symbols)" << NEWLINE;
        ss << "Labels: " << number(body, "labels") << NEWLINE;
    }
    else if (verb == "set")
    {
        const StateNode& set = *body.find("set");
        ss << set.find("id")->s << ": " << (set.find("enabled")->b ? "on" : "off") << ", priority " << set.find("priority")->i
           << "; labels: " << number(body, "labels") << NEWLINE;
    }
    else if (verb == "drop")
        ss << "Dropped " << text("dropped") << "; labels: " << number(body, "labels") << NEWLINE;
    else if (verb == "import")
    {
        ss << "Imported " << text("path") << " as " << text("format") << " into " << text("set") << ": " << number(body, "records")
           << " records, " << number(body, "added") << " added, " << number(body, "aliased") << " aliases, "
           << number(body, "updated") << " updated, " << number(body, "skipped") << " skipped; labels: " << number(body, "labels")
           << NEWLINE;
        for (const StateNode& c : body.find("conflicts")->items)
            ss << "  conflict line " << c.find("line")->i << ": " << c.find("name")->s << " " << c.find("old")->s << " -> "
               << c.find("new")->s << " (" << c.find("resolution")->s << ")" << NEWLINE;
    }
    else if (verb == "export")
        ss << "Exported " << number(body, "written") << " symbols to " << text("path") << " as " << text("format") << NEWLINE;
    else if (verb == "scan")
    {
        const auto& candidates = body.find("candidates")->items;
        if (candidates.empty())
            ss << "No label table in " << number(body, "pages") << " RAM pages" << NEWLINE;
        for (const StateNode& c : candidates)
            ss << c.find("scanner")->s << " " << c.find("version")->s << "  ram" << c.find("page")->i << " offset " << c.find("offset")->i
               << "  " << c.find("count")->i << " entries, score " << c.find("score")->i << NEWLINE;
    }
    else if (verb == "import-source")
        ss << "Imported " << number(body, "records") << " labels of " << text("main") << " (" << text("dialect") << ") into " << text("set")
           << (body.find("complete") && body.find("complete")->b ? "" : " (not every label got a value)") << "; labels: " << number(body, "labels")
           << NEWLINE;
    else if (verb == "import-live")
        ss << "Imported " << number(body, "records") << " labels from " << body.find("candidate")->find("scanner")->s << " ram"
           << body.find("candidate")->find("page")->i << " into " << text("set") << "; labels: " << number(body, "labels") << NEWLINE;
    if (const StateNode* diagnostics = body.find("diagnostics"))
        for (const StateNode& d : diagnostics->items)
            ss << "  " << d.find("severity")->s << " line " << d.find("line")->i << ": " << d.find("message")->s << NEWLINE;
    session.SendResponse(ss.str());
}

// HandleStepOut — run until the current subroutine returns (mirrors the WebAPI
// stepout endpoint). Breakpoints are skipped for the walk; emulation ends paused.
void CLIProcessor::HandleStepOut(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu gs / ms: the sound card CPU's step (cli-processor-cardcpu.cpp)
    if (HandleCardCpuCommand(session, *emulator, "stepout", args,
                             [&](const std::vector<std::string>& rest) { HandleStepOut(session, rest); }))
        return;

    if (RunControlHeld(session, emulator))
        return;

    if (!emulator->IsPaused())
    {
        session.SendResponse("Emulator must be paused before stepping. Use 'pause' command first.");
        return;
    }

    try
    {
        emulator->StepOut();

        Z80State* z80State = emulator->GetZ80State();
        std::stringstream ss;
        ss << "Step out completed" << NEWLINE;
        if (z80State)
        {
            ss << std::hex << std::uppercase << std::setfill('0');
            ss << "PC: $" << std::setw(4) << z80State->pc << "  SP: $" << std::setw(4) << z80State->sp << NEWLINE;
        }
        session.SendResponse(ss.str());
    }
    catch (const std::exception& e)
    {
        session.SendResponse(std::string("Step out failed: ") + e.what());
    }
}

// HandleSkipUntil — fast-forward execution until PC reaches the target address
// (mirrors the WebAPI skip_until endpoint). Breakpoints are skipped for the walk.
void CLIProcessor::HandleSkipUntil(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }

    if (RunControlHeld(session, emulator))
        return;

    // skip_until <pc> --cpu gs|ms: that card CPU runs to the cursor
    if (HandleCardCpuCommand(session, *emulator, "skip_until", args,
                             [&](const std::vector<std::string>& rest) { HandleSkipUntil(session, rest); }))
        return;

    if (args.empty())
    {
        session.SendResponse("Usage: skip_until <pc> [max_tstates]");
        return;
    }

    // Target address: 0x / $ / plain decimal or hex
    const std::string& targetStr = args[0];
    uint32_t target32 = 0;
    try
    {
        if (targetStr.rfind("0x", 0) == 0 || targetStr.rfind("0X", 0) == 0)
            target32 = static_cast<uint32_t>(std::stoul(targetStr.substr(2), nullptr, 16));
        else if (targetStr[0] == '$')
            target32 = static_cast<uint32_t>(std::stoul(targetStr.substr(1), nullptr, 16));
        else
            target32 = static_cast<uint32_t>(std::stoul(targetStr, nullptr, 0));
    }
    catch (...)
    {
        session.SendResponse("Invalid target address (expected hex or decimal).");
        return;
    }

    if (target32 > 0xFFFF)
    {
        session.SendResponse("Target address is out of the 16-bit address range.");
        return;
    }
    const uint16_t target = static_cast<uint16_t>(target32);

    // Safety budget: default 100 frames of emulated time (~2 s), hard cap 200 s
    EmulatorContext* context = emulator->GetContext();
    unsigned maxTStates = 0;
    if (args.size() >= 2)
    {
        try
        {
            maxTStates = std::stoul(args[1], nullptr, 0);
        }
        catch (...)
        {
            session.SendResponse("Invalid max_tstates value.");
            return;
        }
    }
    if (maxTStates == 0 && context)
    {
        maxTStates = context->config.frame * 100;
    }
    if (maxTStates == 0)
    {
        maxTStates = 6988800;  // Fallback if config is unavailable
    }
    if (maxTStates > 700000000u)
    {
        maxTStates = 700000000u;
    }

    emulator->RunUntilCondition([target](const Z80State& state) { return state.pc == target; }, maxTStates);

    Z80State* z80State = emulator->GetZ80State();
    const bool hit = z80State && z80State->pc == target;

    std::stringstream ss;
    ss << (hit ? "Reached target address" : "T-state budget exhausted before reaching target") << NEWLINE;
    ss << "Budget: " << std::dec << maxTStates << " t-states" << NEWLINE;
    if (z80State)
    {
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "PC: $" << std::setw(4) << z80State->pc << "  SP: $" << std::setw(4) << z80State->sp << NEWLINE;
    }
    session.SendResponse(ss.str());
}

// HandleAssemble — assemble Z80 source text (mirrors the WebAPI assemble
// endpoint). Bytes are shown; --write also stores them into emulator RAM.
void CLIProcessor::HandleAssemble(const ClientSession& session, const std::vector<std::string>& argsIn)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    // --cpu gs / ms: the sound card CPU (a card that is not there: an error with its code)
    std::vector<std::string> args = argsIn;
    DebugCpuId cpu = DebugCpuId::Main;
    if (!TakeAvailableCpu(session, *emulator, args, cpu))
        return;

    // assemble <addr> <code...> [--write] [--cpu gs|ms]
    if (args.size() < 2)
    {
        session.SendResponse("Usage: assemble <addr> <code...> [--write] [--cpu main|gs|ms]");
        return;
    }

    uint16_t address = 0;
    const std::string& addressStr = args[0];
    try
    {
        if (addressStr.rfind("0x", 0) == 0 || addressStr.rfind("0X", 0) == 0)
            address = static_cast<uint16_t>(std::stoul(addressStr.substr(2), nullptr, 16));
        else if (addressStr[0] == '$')
            address = static_cast<uint16_t>(std::stoul(addressStr.substr(1), nullptr, 16));
        else
            address = static_cast<uint16_t>(std::stoul(addressStr, nullptr, 0));
    }
    catch (...)
    {
        session.SendResponse("Invalid address format.");
        return;
    }

    bool write = false;
    std::string code;
    for (size_t i = 1; i < args.size(); i++)
    {
        if (args[i] == "--write")
        {
            write = true;
            continue;
        }
        if (!code.empty())
            code += " ";
        code += args[i];
    }

    if (code.empty())
    {
        session.SendResponse("No code provided.");
        return;
    }

    Z80TextAssembler assembler;
    AsmResult result = assembler.Assemble(code, address);

    if (!result.ok)
    {
        std::stringstream ss;
        ss << "Assembly failed (line " << result.error.line << "): " << result.error.message << NEWLINE;
        ss << "  Source: " << result.error.sourceLine;
        session.SendResponse(ss.str());
        return;
    }

    // Optional: write the emitted bytes into emulator RAM (a card CPU: its view, as a tool edit)
    if (write && IsCardCpu(cpu))
    {
        if (const std::string refused = CpuView::Write(emulator.get(), cpu, "CLI assemble write",
                                                       static_cast<uint16_t>(result.startAddress), result.bytes);
            !refused.empty())
        {
            session.SendResponse("Error: " + DebugError::WithCode(refused, DebugError::kRefused) + NEWLINE);
            return;
        }
    }
    else if (write)
    {
        Memory* memory = emulator->GetMemory();
        if (!memory)
        {
            session.SendResponse("Memory not available.");
            return;
        }

        // A tool edit (Emulator::EditMemoryFromTool): the edited event, TTD, refused in the recorded past
        const std::string refused = emulator->EditMemoryFromTool(
            Emulator::ToolEdit::Of("CLI assemble write", "memory", static_cast<int32_t>(result.startAddress),
                                   result.bytes.size()),
            [&]() {
                uint32_t addr = result.startAddress;
                for (uint8_t b : result.bytes)
                    memory->DirectWriteToZ80Memory(static_cast<uint16_t>((addr++) & 0xFFFF), b);
            });
        if (!refused.empty())
        {
            session.SendResponse("Error: " + DebugError::WithCode(refused, DebugError::kRefused) + NEWLINE);
            return;
        }
    }

    std::stringstream ss;
    ss << std::hex << std::uppercase << std::setfill('0');
    ss << "Assembled " << std::dec << result.bytes.size() << " bytes at $" << std::hex << std::setw(4)
       << result.startAddress << "-$" << std::setw(4) << result.endAddress
       << (IsCardCpu(cpu) ? std::string(" (cpu ") + DebugCpuName(cpu) + ")" : std::string()) << NEWLINE;

    for (const auto& line : result.lines)
    {
        ss << "  $" << std::setw(4) << line.address;
        if (!line.label.empty())
            ss << " " << line.label << ":";
        ss << "  " << line.source;
        if (!line.bytes.empty())
        {
            ss << "   ;";
            for (uint8_t b : line.bytes)
                ss << " " << std::setw(2) << static_cast<int>(b);
        }
        ss << NEWLINE;
    }

    if (!result.symbols.empty())
    {
        ss << "Symbols:" << NEWLINE;
        for (const auto& sym : result.symbols)
            ss << "  " << sym.first << " = $" << std::setw(4) << sym.second << NEWLINE;
    }

    if (write)
        ss << "Bytes written to emulator memory." << NEWLINE;

    session.SendResponse(ss.str());
}

namespace
{
const StateNode* Member(const StateNode& node, const char* key)
{
    return node.find(key);
}

constexpr const char* NEWLINE = CLIProcessor::NEWLINE;

std::string Hex4(int64_t value)
{
    char text[8];
    std::snprintf(text, sizeof(text), "$%04X", static_cast<unsigned>(value & 0xFFFF));
    return text;
}

/// "main.asm:23:18  $C003-$C003 page 3  ld (hl),a  [stale]" for a SourceControl line node
std::string ListingLineText(const StateNode& line)
{
    std::string text;
    if (const StateNode* file = Member(line, "file"))
        text += file->s + ":";
    if (const StateNode* number = Member(line, "line"))
        text += std::to_string(number->i);
    if (const StateNode* column = Member(line, "column"))
        text += ":" + std::to_string(column->i);
    const StateNode* address = Member(line, "address");
    const StateNode* end = Member(line, "address_end");
    if (address != nullptr && end != nullptr)
        text += "  " + Hex4(address->i) + "-" + Hex4(end->i);
    if (const StateNode* page = Member(line, "page"))
        text += " page " + std::to_string(page->i);
    if (const StateNode* macroFile = Member(line, "macro_file"))
        text += " (macro " + macroFile->s + ":" + std::to_string(Member(line, "macro_line") ? Member(line, "macro_line")->i : 0) + ")";
    if (const StateNode* source = Member(line, "source"))
        text += std::string(NEWLINE) + "  " + source->s;
    if (const StateNode* stale = Member(line, "stale"); stale != nullptr && stale->b)
        text += std::string(NEWLINE) + "  [stale: memory differs from the build]";
    return text;
}

/// What is loaded, for `listing load` and `listing info`
std::string ListingStatusText(const StateNode& body)
{
    std::stringstream ss;
    if (const StateNode* files = Member(body, "files"))
        for (const StateNode& file : files->items)
            ss << "File: " << file.s << NEWLINE;
    auto count = [&body](const char* key) { return Member(body, key) ? Member(body, key)->i : 0; };
    ss << "Lines: " << count("lines") << " (" << count("code_lines") << " code), bytes: " << count("total_bytes") << NEWLINE;
    ss << "Address range: " << Hex4(count("min_address")) << "-" << Hex4(count("max_address"));
    if (const StateNode* device = Member(body, "device"))
        ss << NEWLINE << "Device: " << (Member(*device, "page_count") ? Member(*device, "page_count")->i : 0) << " pages of "
           << (Member(*device, "page_size") ? Member(*device, "page_size")->i : 0) << " bytes";
    if (const StateNode* check = Member(body, "check"))
    {
        auto field = [check](const char* key) { return Member(*check, key) ? Member(*check, key)->i : 0; };
        ss << NEWLINE << "Bytes vs memory: " << field("matching") << " match, " << field("differing") << " differ, "
           << field("unmapped") << " unmapped, " << field("unchecked") << " unchecked";
    }
    return ss.str();
}
}  // namespace

// HandleListing — source-level debug info (SourceControl; stepping through RunControl): the same verbs and refusals
// as the WebAPI listing/load, listing/status, listing/source_at, listing/step_line and listing/run_to_line endpoints.
void CLIProcessor::HandleListing(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    EmulatorContext* ctx = emulator->GetContext();
    SourceControl control(ctx);
    const std::string subcommand = args.empty() ? "info" : args[0];

    if (subcommand == "load")
    {
        if (args.size() < 2)
        {
            session.SendResponse("Usage: listing load <path>   (an sjasmplus .lst or .sld; the other file beside it too)");
            return;
        }
        const SourceReply reply = control.Load(args[1]);
        session.SendResponse(reply.Ok() ? "Loaded" + std::string(NEWLINE) + ListingStatusText(reply.body) : "Error: " + reply.message);
        return;
    }

    if (subcommand == "clear")
    {
        if (ctx != nullptr && ctx->pDebugManager != nullptr && ctx->pDebugManager->GetListingParser() != nullptr)
            ctx->pDebugManager->GetListingParser()->Clear();
        session.SendResponse("Listing cleared.");
        return;
    }

    if (subcommand == "info" || subcommand == "status")
    {
        const SourceReply reply = control.Status();
        if (!reply.Ok())
            session.SendResponse("Error: " + reply.message);
        else if (const StateNode* loaded = Member(reply.body, "loaded"); loaded == nullptr || !loaded->b)
            session.SendResponse("No listing loaded. Use 'listing load <path>' first.");
        else
            session.SendResponse(ListingStatusText(reply.body));
        return;
    }

    if (subcommand == "source" || subcommand == "source_at")
    {
        Z80State* z80State = emulator->GetZ80State();
        uint16_t address = z80State != nullptr ? z80State->pc : 0;
        if (args.size() >= 2)
        {
            try
            {
                const std::string& addrStr = args[1];
                if (addrStr.rfind("0x", 0) == 0 || addrStr.rfind("0X", 0) == 0)
                    address = static_cast<uint16_t>(std::stoul(addrStr.substr(2), nullptr, 16));
                else if (addrStr[0] == '$' || addrStr[0] == '#')
                    address = static_cast<uint16_t>(std::stoul(addrStr.substr(1), nullptr, 16));
                else
                    address = static_cast<uint16_t>(std::stoul(addrStr, nullptr, 10));
            }
            catch (...)
            {
                session.SendResponse("Invalid address format.");
                return;
            }
        }
        else if (z80State == nullptr)
        {
            session.SendResponse("Z80 state not available.");
            return;
        }
        const SourceReply reply = control.SourceAt(address, 0);
        if (!reply.Ok())
        {
            const StateNode* hint = Member(reply.body, "hint");
            session.SendResponse("Error: " + reply.message + " (" + Hex4(address) + ")" +
                                 (hint != nullptr ? std::string(NEWLINE) + hint->s : std::string()));
            return;
        }
        session.SendResponse(ListingLineText(*Member(reply.body, "line")));
        return;
    }

    const bool step = subcommand == "stepline" || subcommand == "step_line";
    const bool runTo = subcommand == "runtoline" || subcommand == "run_to_line";
    if (step || runTo)
    {
        int lineNumber = 0;
        if (runTo)
        {
            if (args.size() < 2)
            {
                session.SendResponse("Usage: listing runtoline <line>");
                return;
            }
            try
            {
                lineNumber = std::stoi(args[1]);
            }
            catch (...)
            {
                session.SendResponse("Invalid line number.");
                return;
            }
        }
        if (RunControlHeld(session, emulator))
            return;
        execution::RunControl run(emulator);
        const execution::RunReply reply = step ? run.StepLine(CliRequester(ctx), 0) : run.RunToLine(CliRequester(ctx), lineNumber, 0);
        if (!reply.Ok())
        {
            session.SendResponse("Error: " + reply.message);
            return;
        }
        std::string text = reply.message;
        if (const StateNode* line = Member(reply.body, step ? "to_line" : "target_line"))
            text += std::string(NEWLINE) + ListingLineText(*line);
        if (Z80State* z80State = emulator->GetZ80State())
            text += std::string(NEWLINE) + "PC: " + Hex4(z80State->pc);
        session.SendResponse(text);
        return;
    }

    session.SendResponse("Unknown subcommand: " + subcommand + " (expected load|clear|info|source|stepline|runtoline)");
}
