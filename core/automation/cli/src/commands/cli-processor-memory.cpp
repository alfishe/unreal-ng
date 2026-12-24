// CLI Memory Inspection Commands
// Extracted from cli-processor.cpp - 2026-01-08

#include "cli-processor.h"

#include <debugger/debugerror.h>
#include <debugger/targets/cpuview.h>
#include "cli-memory-region.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/memory/memoryread.h"
#include "debugger/pchistory/pchistory.h"
#include "debugger/timeline/twintimeline.h"
#include "emulator/state/statenodejson.h"
#include "debugger/ports/portwrite.h"
#include "debugger/snapshot/debugsnapshot.h"
#include "debugger/search/memorysearch.h"

#include <common/dumphelper.h>
#include <common/filehelper.h>
#include <emulator/emulator.h>
#include <emulator/emulatormanager.h>
#include <emulator/emulatorcontext.h>
#include <emulator/config.h>
#include <emulator/memory/memory.h>
#include <emulator/memory/memoryaccesstracker.h>
#include <emulator/memory/memorymap.h>  // TD-3 sparse map
#include <emulator/platform.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <sstream>

// HandleMemory - Unified memory command dispatcher
// Supports two addressing modes:
// 1. Z80 address space: memory read <addr> [len], memory write <addr> <bytes...>
// 2. Physical pages: memory read <type> <page> <offset> [len], etc.
void CLIProcessor::HandleMemory(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);

    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu gs / ms: the sound card CPU's view (cli-processor-cardcpu.cpp)
    if (HandleCardCpuCommand(session, *emulator, "memory", args,
                             [&](const std::vector<std::string>& rest) { HandleMemory(session, rest); }))
        return;

    if (args.empty())
    {
        ShowMemoryHelp(session);
        return;
    }

    Memory* memory = emulator->GetMemory();
    if (!memory)
    {
        session.SendResponse("Memory not available" + std::string(NEWLINE));
        return;
    }

    const std::string& subcommand = args[0];

    if (subcommand == "region" || subcommand == "regions")
    {
        // Device memory regions (the Sprinter's video RAM): core DeviceMemory, cli-memory-region.h
        session.SendResponse(CliMemoryRegion::Text(emulator->GetContext(), args, NEWLINE));
        return;
    }

    if (subcommand == "read")
    {
        HandleMemoryRead(session, memory, args);
    }
    else if (subcommand == "write")
    {
        // A tool edit (Emulator::EditMemoryFromTool): one event per command with
        // the bytes it wrote, so a TTD replay reproduces it (D9)
        const std::string refused =
            emulator->EditMemoryFromTool(Emulator::ToolEdit::Of("CLI memory write", "memory"),
                                         [&]() { HandleMemoryWrite(session, memory, args); });
        if (!refused.empty())
            session.SendResponse("Error: " + refused + NEWLINE);
    }
    else if (subcommand == "dump")
    {
        HandleMemoryDump(session, memory, args);
    }
    else if (subcommand == "save")
    {
        HandleMemorySave(session, memory, args);
    }
    else if (subcommand == "load")
    {
        HandleMemoryLoad(session, memory, args);
    }
    else if (subcommand == "fill")
    {
        HandleMemoryFill(session, memory, args);
    }
    else if (subcommand == "info")
    {
        HandleMemoryInfo(session, memory);
    }
    else if (subcommand == "map")
    {
        EmulatorContext* ctx = emulator->GetContext();
        if (!ctx)
        {
            session.SendResponse("Emulator context not available" + std::string(NEWLINE));
            return;
        }
        HandleMemoryMap(session, memory, ctx->config, args);
    }
    else
    {
        // Legacy mode: treat first arg as address for backwards compatibility
        // memory 0x8000 -> memory read 0x8000
        uint16_t address;
        if (ParseAddress(args[0], address))
        {
            // Default length is 128 bytes
            uint16_t length = 128;
            if (args.size() > 1)
            {
                if (!ParseAddress(args[1], length, 0xFFFF))
                {
                    session.SendResponse("Invalid length format" + std::string(NEWLINE));
                    return;
                }
            }
            DumpZ80Memory(session, memory, address, length);
        }
        else
        {
            session.SendResponse("Unknown subcommand: " + subcommand + NEWLINE);
            ShowMemoryHelp(session);
        }
    }
}

// Show memory command help
void CLIProcessor::ShowMemoryHelp(const ClientSession& session)
{
    std::ostringstream oss;
    oss << "Usage: memory <subcommand> [args]" << NEWLINE;
    oss << NEWLINE;
    oss << "Z80 Address Space:" << NEWLINE;
    oss << "  memory read <addr> [len]          - Read from Z80 address space" << NEWLINE;
    oss << "  memory write <addr> <bytes...>    - Write to Z80 address space" << NEWLINE;
    oss << "  ... --cpu gs|ms                   - The sound card CPU's view (read, write, info / map: its windows)"
        << NEWLINE;
    oss << NEWLINE;
    oss << "Device memory regions (the Sprinter's video RAM 'vram'):" << NEWLINE;
    oss << "  memory regions                                    - List the regions" << NEWLINE;
    oss << "  memory region read <name> <offset> [len]          - Hex dump" << NEWLINE;
    oss << "  memory region write <name> <offset> <hex bytes>   - Write through the device's path" << NEWLINE;
    oss << "  memory region save|load <name> <file> [offset] [len] - To / from a file" << NEWLINE;
    oss << NEWLINE;
    oss << "Physical Pages (ram|rom|cache|misc; cache = the Sprinter's fast RAM):" << NEWLINE;
    oss << "  memory read <type> <page> <offset> [len]   - Read from physical page" << NEWLINE;
    oss << "  memory write <type> <page> <offset> <bytes...> [--force]  - Write to page" << NEWLINE;
    oss << "  memory dump <type> <page>                  - Dump entire 16KB page" << NEWLINE;
    oss << "  memory fill <type> <page> <offset> <len> <byte>  - Fill region" << NEWLINE;
    oss << NEWLINE;
    oss << "File Operations:" << NEWLINE;
    oss << "  memory save bank <N> <file>       - Save Z80 bank to file" << NEWLINE;
    oss << "  memory save <type> <page> <file>  - Save physical page to file" << NEWLINE;
    oss << "  memory load bank <N> <file>       - Load file into Z80 bank" << NEWLINE;
    oss << "  memory load <type> <page> <file> [--force] - Load file into page" << NEWLINE;
    oss << NEWLINE;
    oss << "Configuration:" << NEWLINE;
    oss << "  memory info                       - Show memory configuration" << NEWLINE;
    oss << "  memory map [address|ram] [min_run] [max_blocks] - Sparse non-zero block map" << NEWLINE;
    oss << NEWLINE;
    oss << "Page Types: ram (0-255), rom (0-3), cache (0-15), misc (0-15)" << NEWLINE;
    oss << "Address formats: 0x8000, $8000, #8000, 32768" << NEWLINE;
    session.SendResponse(oss.str());
}

// Determine if a string is a page type
static bool IsPageType(const std::string& str)
{
    return str == "ram" || str == "rom" || str == "cache" || str == "misc";
}

// Parse page type string to enum-like value
static int ParsePageType(const std::string& str)
{
    if (str == "ram") return 0;
    if (str == "rom") return 1;
    if (str == "cache") return 2;
    if (str == "misc") return 3;
    return -1;
}

// memory read <addr> [len]  OR  memory read <type> <page> <offset> [len]
void CLIProcessor::HandleMemoryRead(const ClientSession& session, Memory* memory, const std::vector<std::string>& args)
{
    if (args.size() < 2)
    {
        session.SendResponse("Usage: memory read <addr> [len]  OR  memory read <type> <page> <offset> [len]" + std::string(NEWLINE));
        return;
    }

    // Check if second arg is a page type (physical page mode) or address (Z80 mode)
    if (IsPageType(args[1]))
    {
        // Physical page mode: memory read <type> <page> <offset> [len]
        if (args.size() < 4)
        {
            session.SendResponse("Usage: memory read <type> <page> <offset> [len]" + std::string(NEWLINE));
            return;
        }

        int pageType = ParsePageType(args[1]);
        uint16_t page, offset;
        uint16_t length = 128;

        if (!ParseAddress(args[2], page, 0xFF))
        {
            session.SendResponse("Invalid page number (0-255)" + std::string(NEWLINE));
            return;
        }

        if (!ParseAddress(args[3], offset, 0x3FFF))
        {
            session.SendResponse("Invalid offset (0-16383)" + std::string(NEWLINE));
            return;
        }

        if (args.size() > 4)
        {
            if (!ParseAddress(args[4], length, 0x4000))
            {
                session.SendResponse("Invalid length (max 16384)" + std::string(NEWLINE));
                return;
            }
        }

        // Clamp length to not exceed page boundary
        if (offset + length > 0x4000)
        {
            length = 0x4000 - offset;
        }

        DumpPhysicalPage(session, memory, pageType, page, offset, length);
    }
    else
    {
        // Z80 mode: memory read <addr> [len]
        uint16_t address;
        if (!ParseAddress(args[1], address))
        {
            session.SendResponse("Invalid address format" + std::string(NEWLINE));
            return;
        }

        uint16_t length = 128;
        if (args.size() > 2)
        {
            if (!ParseAddress(args[2], length, 0xFFFF))
            {
                session.SendResponse("Invalid length format" + std::string(NEWLINE));
                return;
            }
        }

        DumpZ80Memory(session, memory, address, length);
    }
}

// Dump Z80 address space memory
void CLIProcessor::DumpZ80Memory(const ClientSession& session, Memory* memory, uint16_t address, uint16_t length)
{
    std::ostringstream oss;
    oss << "Memory at 0x" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << address << ":" << NEWLINE;

    uint16_t remaining = length;
    uint16_t currentAddr = address;

    while (remaining > 0)
    {
        uint16_t rowLen = std::min((uint16_t)16, remaining);
        
        oss << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << currentAddr << ": ";

        // Hex values
        for (uint16_t i = 0; i < rowLen; ++i)
        {
            uint8_t value = memory->DirectReadFromZ80Memory(currentAddr + i);
            oss << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << static_cast<int>(value) << " ";
        }

        // Padding for incomplete rows
        for (uint16_t i = rowLen; i < 16; ++i)
        {
            oss << "   ";
        }

        oss << " | ";

        // ASCII representation
        for (uint16_t i = 0; i < rowLen; ++i)
        {
            uint8_t value = memory->DirectReadFromZ80Memory(currentAddr + i);
            oss << (value >= 32 && value <= 126 ? static_cast<char>(value) : '.');
        }

        oss << NEWLINE;

        currentAddr += rowLen;
        remaining -= rowLen;
    }

    session.SendResponse(oss.str());
}

// Dump physical page memory
void CLIProcessor::DumpPhysicalPage(const ClientSession& session, Memory* memory, int pageType, uint16_t page, uint16_t offset, uint16_t length)
{
    uint8_t* pagePtr = nullptr;
    const char* typeName = nullptr;

    switch (pageType)
    {
        case 0:  // RAM
            if (page >= MAX_RAM_PAGES)
            {
                session.SendResponse("Invalid RAM page (max " + std::to_string(MAX_RAM_PAGES - 1) + ")" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->RAMPageAddress(page);
            typeName = "RAM";
            break;
        case 1:  // ROM
            if (page >= MAX_ROM_PAGES)
            {
                session.SendResponse("Invalid ROM page (max " + std::to_string(MAX_ROM_PAGES - 1) + ")" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->ROMPageHostAddress(static_cast<uint8_t>(page));
            typeName = "ROM";
            break;
        case 2:  // Cache
            if (page >= MAX_CACHE_PAGES)
            {
                session.SendResponse("Invalid cache page (max " + std::to_string(MAX_CACHE_PAGES - 1) + ")" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->CacheBase() + (page * PAGE_SIZE);
            typeName = "Cache";
            break;
        case 3:  // Misc
            if (page >= MAX_MISC_PAGES)
            {
                session.SendResponse("Invalid misc page (max " + std::to_string(MAX_MISC_PAGES - 1) + ")" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->MiscBase() + (page * PAGE_SIZE);
            typeName = "Misc";
            break;
        default:
            session.SendResponse("Unknown page type" + std::string(NEWLINE));
            return;
    }

    if (!pagePtr)
    {
        session.SendResponse("Page not available" + std::string(NEWLINE));
        return;
    }

    std::ostringstream oss;
    oss << typeName << " page " << page << " at offset 0x" << std::hex << std::uppercase 
        << std::setw(4) << std::setfill('0') << offset << ":" << NEWLINE;

    uint16_t remaining = length;
    uint16_t currentOffset = offset;

    while (remaining > 0)
    {
        uint16_t rowLen = std::min((uint16_t)16, remaining);
        
        oss << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << currentOffset << ": ";

        // Hex values
        for (uint16_t i = 0; i < rowLen; ++i)
        {
            uint8_t value = pagePtr[currentOffset + i];
            oss << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << static_cast<int>(value) << " ";
        }

        // Padding for incomplete rows
        for (uint16_t i = rowLen; i < 16; ++i)
        {
            oss << "   ";
        }

        oss << " | ";

        // ASCII representation
        for (uint16_t i = 0; i < rowLen; ++i)
        {
            uint8_t value = pagePtr[currentOffset + i];
            oss << (value >= 32 && value <= 126 ? static_cast<char>(value) : '.');
        }

        oss << NEWLINE;

        currentOffset += rowLen;
        remaining -= rowLen;
    }

    session.SendResponse(oss.str());
}

// memory write <addr> <bytes...>  OR  memory write <type> <page> <offset> <bytes...> [--force]
void CLIProcessor::HandleMemoryWrite(const ClientSession& session, Memory* memory, const std::vector<std::string>& args)
{
    if (args.size() < 3)
    {
        session.SendResponse("Usage: memory write <addr> <bytes...>  OR  memory write <type> <page> <offset> <bytes...> [--force]" + std::string(NEWLINE));
        return;
    }

    // Check if second arg is a page type (physical page mode) or address (Z80 mode)
    if (IsPageType(args[1]))
    {
        // Physical page mode
        if (args.size() < 5)
        {
            session.SendResponse("Usage: memory write <type> <page> <offset> <bytes...> [--force]" + std::string(NEWLINE));
            return;
        }

        int pageType = ParsePageType(args[1]);
        uint16_t page, offset;

        if (!ParseAddress(args[2], page, 0xFF))
        {
            session.SendResponse("Invalid page number" + std::string(NEWLINE));
            return;
        }

        if (!ParseAddress(args[3], offset, 0x3FFF))
        {
            session.SendResponse("Invalid offset" + std::string(NEWLINE));
            return;
        }

        // Check for --force flag (required for ROM)
        bool forceFlag = false;
        std::vector<uint8_t> bytes;
        
        for (size_t i = 4; i < args.size(); ++i)
        {
            if (args[i] == "--force")
            {
                forceFlag = true;
                continue;
            }
            
            uint16_t byteVal;
            if (!ParseAddress(args[i], byteVal, 0xFF))
            {
                session.SendResponse("Invalid byte value: " + args[i] + NEWLINE);
                return;
            }
            bytes.push_back(static_cast<uint8_t>(byteVal));
        }

        if (bytes.empty())
        {
            session.SendResponse("No bytes to write" + std::string(NEWLINE));
            return;
        }

        // ROM requires --force
        if (pageType == 1 && !forceFlag)
        {
            session.SendResponse("Error: ROM write requires --force flag" + std::string(NEWLINE));
            return;
        }

        WriteToPhysicalPage(session, memory, pageType, page, offset, bytes);
    }
    else
    {
        // Z80 mode: memory write <addr> <bytes...>
        uint16_t address;
        if (!ParseAddress(args[1], address))
        {
            session.SendResponse("Invalid address format" + std::string(NEWLINE));
            return;
        }

        std::vector<uint8_t> bytes;
        for (size_t i = 2; i < args.size(); ++i)
        {
            uint16_t byteVal;
            if (!ParseAddress(args[i], byteVal, 0xFF))
            {
                session.SendResponse("Invalid byte value: " + args[i] + NEWLINE);
                return;
            }
            bytes.push_back(static_cast<uint8_t>(byteVal));
        }

        if (bytes.empty())
        {
            session.SendResponse("No bytes to write" + std::string(NEWLINE));
            return;
        }

        // Write to Z80 address space
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            uint16_t addr = address + static_cast<uint16_t>(i);
            memory->DirectWriteToZ80Memory(addr, bytes[i]);
        }

        std::ostringstream oss;
        oss << "Wrote " << bytes.size() << " bytes at 0x" << std::hex << std::uppercase 
            << std::setw(4) << std::setfill('0') << address << NEWLINE;
        session.SendResponse(oss.str());
    }
}

// Write to physical page
void CLIProcessor::WriteToPhysicalPage(const ClientSession& session, Memory* memory, int pageType, 
                                        uint16_t page, uint16_t offset, const std::vector<uint8_t>& bytes)
{
    uint8_t* pagePtr = nullptr;
    const char* typeName = nullptr;

    switch (pageType)
    {
        case 0:  // RAM
            if (page >= MAX_RAM_PAGES)
            {
                session.SendResponse("Invalid RAM page" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->RAMPageAddress(page);
            typeName = "RAM";
            break;
        case 1:  // ROM
            if (page >= MAX_ROM_PAGES)
            {
                session.SendResponse("Invalid ROM page" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->ROMPageHostAddress(static_cast<uint8_t>(page));
            typeName = "ROM";
            break;
        case 2:  // Cache
            if (page >= MAX_CACHE_PAGES)
            {
                session.SendResponse("Invalid cache page" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->CacheBase() + (page * PAGE_SIZE);
            typeName = "Cache";
            break;
        case 3:  // Misc
            if (page >= MAX_MISC_PAGES)
            {
                session.SendResponse("Invalid misc page" + std::string(NEWLINE));
                return;
            }
            pagePtr = memory->MiscBase() + (page * PAGE_SIZE);
            typeName = "Misc";
            break;
        default:
            session.SendResponse("Unknown page type" + std::string(NEWLINE));
            return;
    }

    if (!pagePtr)
    {
        session.SendResponse("Page not available" + std::string(NEWLINE));
        return;
    }

    // Check bounds
    if (offset + bytes.size() > PAGE_SIZE)
    {
        session.SendResponse("Write would exceed page boundary" + std::string(NEWLINE));
        return;
    }

    // Write bytes
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        pagePtr[offset + i] = bytes[i];
    }

    std::ostringstream oss;
    oss << "Wrote " << bytes.size() << " bytes to " << typeName << " page " << page 
        << " at offset 0x" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << offset << NEWLINE;
    session.SendResponse(oss.str());
}

// memory dump <type> <page>
void CLIProcessor::HandleMemoryDump(const ClientSession& session, Memory* memory, const std::vector<std::string>& args)
{
    if (args.size() < 3)
    {
        session.SendResponse("Usage: memory dump <type> <page>" + std::string(NEWLINE));
        return;
    }

    if (!IsPageType(args[1]))
    {
        session.SendResponse("Invalid page type. Use: ram, rom, cache, misc" + std::string(NEWLINE));
        return;
    }

    int pageType = ParsePageType(args[1]);
    uint16_t page;

    if (!ParseAddress(args[2], page, 0xFF))
    {
        session.SendResponse("Invalid page number" + std::string(NEWLINE));
        return;
    }

    // Dump entire page (16KB)
    DumpPhysicalPage(session, memory, pageType, page, 0, PAGE_SIZE);
}

// memory save bank <N> <file>  OR  memory save <type> <page> <file>
void CLIProcessor::HandleMemorySave(const ClientSession& session, Memory* memory, const std::vector<std::string>& args)
{
    // memory save <space>:<address>:<length> <file> - any window of any space (MemoryRead, the snapshot's syntax)
    if (args.size() == 3 && args[1].find(':') != std::string::npos)
    {
        std::string space, error;
        uint32_t address = 0, length = 0;
        auto emulator = GetSelectedEmulator(session);
        if (!emulator || !MemoryRead::ParseWindow(args[1], space, address, length, error))
        {
            session.SendResponse((emulator ? error : std::string("No emulator selected.")) + NEWLINE);
            return;
        }
        const MemoryRead::Result read = MemoryRead::Bytes(emulator->GetContext(), space, address, length);
        if (!read.error.empty())
        {
            session.SendResponse("memory save: " + read.error + NEWLINE);
            return;
        }
        std::ofstream file(FileHelper::ToFsPath(args[2]), std::ios::binary);
        if (!file)
        {
            session.SendResponse("Failed to create file: " + args[2] + NEWLINE);
            return;
        }
        file.write(reinterpret_cast<const char*>(read.bytes.data()), static_cast<std::streamsize>(read.bytes.size()));
        std::ostringstream oss;
        oss << "Saved " << read.bytes.size() << " bytes of " << read.space << " from 0x" << std::hex << std::uppercase
            << read.address << " to " << args[2] << NEWLINE;
        session.SendResponse(oss.str());
        return;
    }
    if (args.size() < 4)
    {
        session.SendResponse("Usage: memory save bank <N> <file>  OR  memory save <type> <page> <file>  OR  "
                             "memory save <space>:<addr>:<len> <file>" + std::string(NEWLINE));
        return;
    }

    const std::string& target = args[1];
    
    if (target == "bank")
    {
        // Save Z80 bank
        uint16_t bankNum;
        if (!ParseAddress(args[2], bankNum, 3))
        {
            session.SendResponse("Invalid bank number (0-3)" + std::string(NEWLINE));
            return;
        }

        const std::string& filename = args[3];
        
        // Get bank base address
        uint16_t bankAddr = bankNum * 0x4000;
        
        // Read 16KB from Z80 address space
        std::vector<uint8_t> buffer(PAGE_SIZE);
        for (size_t i = 0; i < PAGE_SIZE; ++i)
        {
            buffer[i] = memory->DirectReadFromZ80Memory(bankAddr + static_cast<uint16_t>(i));
        }

        // Write to file
        std::ofstream file(filename, std::ios::binary);
        if (!file)
        {
            session.SendResponse("Failed to create file: " + filename + NEWLINE);
            return;
        }

        file.write(reinterpret_cast<const char*>(buffer.data()), buffer.size());
        file.close();

        std::ostringstream oss;
        oss << "Saved " << PAGE_SIZE << " bytes to " << filename << NEWLINE;
        session.SendResponse(oss.str());
    }
    else if (IsPageType(target))
    {
        // Save physical page
        int pageType = ParsePageType(target);
        uint16_t page;

        if (!ParseAddress(args[2], page, 0xFF))
        {
            session.SendResponse("Invalid page number" + std::string(NEWLINE));
            return;
        }

        const std::string& filename = args[3];
        
        uint8_t* pagePtr = nullptr;
        const char* typeName = nullptr;

        switch (pageType)
        {
            case 0:
                if (page >= MAX_RAM_PAGES) { session.SendResponse("Invalid RAM page" + std::string(NEWLINE)); return; }
                pagePtr = memory->RAMPageAddress(page);
                typeName = "RAM";
                break;
            case 1:
                if (page >= MAX_ROM_PAGES) { session.SendResponse("Invalid ROM page" + std::string(NEWLINE)); return; }
                pagePtr = memory->ROMPageHostAddress(static_cast<uint8_t>(page));
                typeName = "ROM";
                break;
            case 2:
                if (page >= MAX_CACHE_PAGES) { session.SendResponse("Invalid cache page" + std::string(NEWLINE)); return; }
                pagePtr = memory->CacheBase() + (page * PAGE_SIZE);
                typeName = "Cache";
                break;
            case 3:
                if (page >= MAX_MISC_PAGES) { session.SendResponse("Invalid misc page" + std::string(NEWLINE)); return; }
                pagePtr = memory->MiscBase() + (page * PAGE_SIZE);
                typeName = "Misc";
                break;
        }

        if (!pagePtr)
        {
            session.SendResponse("Page not available" + std::string(NEWLINE));
            return;
        }

        std::ofstream file(filename, std::ios::binary);
        if (!file)
        {
            session.SendResponse("Failed to create file: " + filename + NEWLINE);
            return;
        }

        file.write(reinterpret_cast<const char*>(pagePtr), PAGE_SIZE);
        file.close();

        std::ostringstream oss;
        oss << "Saved " << typeName << " page " << page << " (" << PAGE_SIZE << " bytes) to " << filename << NEWLINE;
        session.SendResponse(oss.str());
    }
    else
    {
        session.SendResponse("Invalid target. Use 'bank' or page type (ram, rom, cache, misc)" + std::string(NEWLINE));
    }
}

// memory load bank <N> <file>  OR  memory load <type> <page> <file> [--force]
void CLIProcessor::HandleMemoryLoad(const ClientSession& session, Memory* memory, const std::vector<std::string>& args)
{
    if (args.size() < 4)
    {
        session.SendResponse("Usage: memory load bank <N> <file>  OR  memory load <type> <page> <file> [--force]" + std::string(NEWLINE));
        return;
    }

    const std::string& target = args[1];
    bool forceFlag = false;
    
    // Check for --force flag
    for (const auto& arg : args)
    {
        if (arg == "--force") forceFlag = true;
    }

    if (target == "bank")
    {
        // Load into Z80 bank
        uint16_t bankNum;
        if (!ParseAddress(args[2], bankNum, 3))
        {
            session.SendResponse("Invalid bank number (0-3)" + std::string(NEWLINE));
            return;
        }

        const std::string& filename = args[3];
        
        std::ifstream file(filename, std::ios::binary | std::ios::ate);
        if (!file)
        {
            session.SendResponse("Failed to open file: " + filename + NEWLINE);
            return;
        }

        std::streamsize fileSize = file.tellg();
        if (fileSize > PAGE_SIZE)
        {
            session.SendResponse("File too large (max 16384 bytes)" + std::string(NEWLINE));
            return;
        }

        file.seekg(0, std::ios::beg);
        std::vector<uint8_t> buffer(fileSize);
        file.read(reinterpret_cast<char*>(buffer.data()), fileSize);
        file.close();

        // Write to Z80 address space
        uint16_t bankAddr = bankNum * 0x4000;
        for (size_t i = 0; i < buffer.size(); ++i)
        {
            memory->DirectWriteToZ80Memory(bankAddr + static_cast<uint16_t>(i), buffer[i]);
        }

        std::ostringstream oss;
        oss << "Loaded " << buffer.size() << " bytes into bank " << bankNum << NEWLINE;
        session.SendResponse(oss.str());
    }
    else if (IsPageType(target))
    {
        int pageType = ParsePageType(target);
        uint16_t page;

        if (!ParseAddress(args[2], page, 0xFF))
        {
            session.SendResponse("Invalid page number" + std::string(NEWLINE));
            return;
        }

        // ROM requires --force
        if (pageType == 1 && !forceFlag)
        {
            session.SendResponse("Error: ROM load requires --force flag" + std::string(NEWLINE));
            return;
        }

        const std::string& filename = args[3];
        
        std::ifstream file(filename, std::ios::binary | std::ios::ate);
        if (!file)
        {
            session.SendResponse("Failed to open file: " + filename + NEWLINE);
            return;
        }

        std::streamsize fileSize = file.tellg();
        if (fileSize > PAGE_SIZE)
        {
            session.SendResponse("File too large (max 16384 bytes)" + std::string(NEWLINE));
            return;
        }

        file.seekg(0, std::ios::beg);
        std::vector<uint8_t> buffer(fileSize);
        file.read(reinterpret_cast<char*>(buffer.data()), fileSize);
        file.close();

        uint8_t* pagePtr = nullptr;
        const char* typeName = nullptr;

        switch (pageType)
        {
            case 0:
                if (page >= MAX_RAM_PAGES) { session.SendResponse("Invalid RAM page" + std::string(NEWLINE)); return; }
                pagePtr = memory->RAMPageAddress(page);
                typeName = "RAM";
                break;
            case 1:
                if (page >= MAX_ROM_PAGES) { session.SendResponse("Invalid ROM page" + std::string(NEWLINE)); return; }
                pagePtr = memory->ROMPageHostAddress(static_cast<uint8_t>(page));
                typeName = "ROM";
                break;
            case 2:
                if (page >= MAX_CACHE_PAGES) { session.SendResponse("Invalid cache page" + std::string(NEWLINE)); return; }
                pagePtr = memory->CacheBase() + (page * PAGE_SIZE);
                typeName = "Cache";
                break;
            case 3:
                if (page >= MAX_MISC_PAGES) { session.SendResponse("Invalid misc page" + std::string(NEWLINE)); return; }
                pagePtr = memory->MiscBase() + (page * PAGE_SIZE);
                typeName = "Misc";
                break;
        }

        if (!pagePtr)
        {
            session.SendResponse("Page not available" + std::string(NEWLINE));
            return;
        }

        // Copy data to page
        std::memcpy(pagePtr, buffer.data(), buffer.size());

        std::ostringstream oss;
        oss << "Loaded " << buffer.size() << " bytes into " << typeName << " page " << page << NEWLINE;
        session.SendResponse(oss.str());
    }
    else
    {
        session.SendResponse("Invalid target. Use 'bank' or page type (ram, rom, cache, misc)" + std::string(NEWLINE));
    }
}

// memory fill <type> <page> <offset> <len> <byte>
void CLIProcessor::HandleMemoryFill(const ClientSession& session, Memory* memory, const std::vector<std::string>& args)
{
    if (args.size() < 6)
    {
        session.SendResponse("Usage: memory fill <type> <page> <offset> <len> <byte>" + std::string(NEWLINE));
        return;
    }

    if (!IsPageType(args[1]))
    {
        session.SendResponse("Invalid page type. Use: ram, rom, cache, misc" + std::string(NEWLINE));
        return;
    }

    int pageType = ParsePageType(args[1]);
    uint16_t page, offset, length, byteVal;

    if (!ParseAddress(args[2], page, 0xFF))
    {
        session.SendResponse("Invalid page number" + std::string(NEWLINE));
        return;
    }

    if (!ParseAddress(args[3], offset, 0x3FFF))
    {
        session.SendResponse("Invalid offset" + std::string(NEWLINE));
        return;
    }

    if (!ParseAddress(args[4], length, 0x4000))
    {
        session.SendResponse("Invalid length" + std::string(NEWLINE));
        return;
    }

    if (!ParseAddress(args[5], byteVal, 0xFF))
    {
        session.SendResponse("Invalid byte value" + std::string(NEWLINE));
        return;
    }

    // ROM fill would require --force but we don't support it for fill
    if (pageType == 1)
    {
        session.SendResponse("Error: Cannot fill ROM pages" + std::string(NEWLINE));
        return;
    }

    uint8_t* pagePtr = nullptr;
    const char* typeName = nullptr;

    switch (pageType)
    {
        case 0:
            if (page >= MAX_RAM_PAGES) { session.SendResponse("Invalid RAM page" + std::string(NEWLINE)); return; }
            pagePtr = memory->RAMPageAddress(page);
            typeName = "RAM";
            break;
        case 2:
            if (page >= MAX_CACHE_PAGES) { session.SendResponse("Invalid cache page" + std::string(NEWLINE)); return; }
            pagePtr = memory->CacheBase() + (page * PAGE_SIZE);
            typeName = "Cache";
            break;
        case 3:
            if (page >= MAX_MISC_PAGES) { session.SendResponse("Invalid misc page" + std::string(NEWLINE)); return; }
            pagePtr = memory->MiscBase() + (page * PAGE_SIZE);
            typeName = "Misc";
            break;
    }

    if (!pagePtr)
    {
        session.SendResponse("Page not available" + std::string(NEWLINE));
        return;
    }

    // Clamp length to not exceed page boundary
    if (offset + length > PAGE_SIZE)
    {
        length = PAGE_SIZE - offset;
    }

    // Fill memory
    std::memset(pagePtr + offset, static_cast<uint8_t>(byteVal), length);

    std::ostringstream oss;
    oss << "Filled " << length << " bytes with 0x" << std::hex << std::uppercase 
        << std::setw(2) << std::setfill('0') << byteVal 
        << " in " << typeName << " page " << std::dec << page 
        << " at offset 0x" << std::hex << std::setw(4) << std::setfill('0') << offset << NEWLINE;
    session.SendResponse(oss.str());
}

// memory info
void CLIProcessor::HandleMemoryInfo(const ClientSession& session, Memory* memory)
{
    std::ostringstream oss;
    oss << "Memory Configuration:" << NEWLINE;
    oss << "  RAM:   pages 0-" << (MAX_RAM_PAGES - 1) << " (" << (MAX_RAM_PAGES * 16) << " KB)" << NEWLINE;
    oss << "  ROM:   pages 0-" << (MAX_ROM_PAGES - 1) << " (" << (MAX_ROM_PAGES * 16) << " KB)" << NEWLINE;
    oss << "  Cache: pages 0-" << (MAX_CACHE_PAGES - 1) << " (" << (MAX_CACHE_PAGES * 16) << " KB)" << NEWLINE;
    oss << "  Misc:  pages 0-" << (MAX_MISC_PAGES - 1) << " (" << (MAX_MISC_PAGES * 16) << " KB)" << NEWLINE;
    oss << NEWLINE;
    oss << "Current Z80 Bank Mapping:" << NEWLINE;

    for (int bank = 0; bank < 4; ++bank)
    {
        uint16_t startAddr = bank * 0x4000;
        uint16_t endAddr = startAddr + 0x3FFF;
        
        oss << "  Bank " << bank << " (0x" << std::hex << std::uppercase 
            << std::setw(4) << std::setfill('0') << startAddr << "-0x" 
            << std::setw(4) << std::setfill('0') << endAddr << "): ";
        
        std::string bankName = memory->GetCurrentBankName(bank);
        oss << bankName << NEWLINE;
    }

    session.SendResponse(oss.str());
}

// memory map [address|ram] [min_run] [max_blocks]
// TD-3 Phase 1: sparse non-zero block overview rendered from the same core
// source as GET /memory/map and MCP inspect_state 'memory_map'
void CLIProcessor::HandleMemoryMap(const ClientSession& session, Memory* memory, const CONFIG& config,
                                   const std::vector<std::string>& args)
{
    MemoryMapView view = MemoryMapView::AddressSpace;
    uint32_t minRun = kMemoryMapDefaultMinRun;
    uint32_t maxBlocks = kMemoryMapDefaultMaxBlocks;

    size_t index = 1;
    if (args.size() > index)
    {
        if (args[index] == "ram" || args[index] == "pages")
        {
            view = MemoryMapView::RamPages;
            index++;
        }
        else if (args[index] == "address")
        {
            index++;
        }
    }

    uint16_t parsed = 0;
    if (args.size() > index && ParseAddress(args[index], parsed))
    {
        minRun = parsed;
        index++;
        if (args.size() > index && ParseAddress(args[index], parsed))
            maxBlocks = parsed;
    }
    if (minRun < 1) minRun = 1;
    if (maxBlocks < 1) maxBlocks = 1;

    const MemoryMapReport report = BuildMemoryMap(*memory, config, view, minRun, maxBlocks);
    const uint32_t percent = report.totalSize > 0 ? report.nonZeroBytes * 100 / report.totalSize : 0;

    std::ostringstream oss;
    oss << "Sparse Memory Map: " << report.model << ", " << (report.ramView ? "ram" : "address") << " view" << NEWLINE;
    oss << "Total " << report.totalSize << " bytes, non-zero " << report.nonZeroBytes
        << " (" << percent << "%), " << report.blocks.size() << " block(s)" << NEWLINE;
    oss << NEWLINE;
    oss << "ADDRESS  SIZE    TYPE         STATUS  NON-ZERO  HASH" << NEWLINE;

    for (const MemoryMapBlock& block : report.blocks)
    {
        oss << "0x" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << block.address
            << std::dec << std::setfill(' ')
            << "  " << std::setw(5) << block.size
            << "  " << std::left << std::setw(12) << block.typeName << std::right
            << "  " << std::setw(6) << (block.IsZeroFill() ? "zeros" : "data")
            << "  " << std::setw(8) << block.nonZero
            << "  ";
        if (block.IsZeroFill())
            oss << "-";
        else
            oss << std::hex << std::setw(16) << std::setfill('0') << block.hash << std::dec << std::setfill(' ');
        oss << NEWLINE;
    }

    if (report.truncated)
        oss << NEWLINE << "TRUNCATED: block budget exhausted even at min_run " << report.minRun << NEWLINE;
    else if (report.minRun != minRun)
        oss << NEWLINE << "min_run raised to " << report.minRun << " to fit the block budget" << NEWLINE;

    session.SendResponse(oss.str());
}

// HandleRegisters - lines 1272-1361
void CLIProcessor::HandleRegisters(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);

    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    // --cpu gs / ms: the sound card CPU's registers (cli-processor-cardcpu.cpp)
    if (HandleCardCpuCommand(session, *emulator, "registers", args,
                             [&](const std::vector<std::string>& rest) { HandleRegisters(session, rest); }))
        return;

    // Get the Z80 state from the emulator
    Z80State* z80State = emulator->GetZ80State();
    if (!z80State)
    {
        session.SendResponse("Error: Unable to access Z80 state.");
        return;
    }

    // Helper to show register help
    auto showRegisterHelp = [&session]() {
        std::stringstream ss;
        ss << "Usage:" << NEWLINE;
        ss << "  reg                      - Show all registers" << NEWLINE;
        ss << "  reg <name>               - Get single register" << NEWLINE;
        ss << "  reg get <name>           - Get single register" << NEWLINE;
        ss << "  reg <name> <value>       - Set register" << NEWLINE;
        ss << "  reg set <name> <value>   - Set register" << NEWLINE;
        ss << "  ... --cpu gs|ms          - The sound card CPU's (General Sound / NeoGS, MultiSound)" << NEWLINE;
        ss << NEWLINE;
        ss << "8-bit registers:  A, B, C, D, E, H, L, F, I, R" << NEWLINE;
        ss << "                  A', B', C', D', E', H', L', F' (alternate)" << NEWLINE;
        ss << "                  IXH, IXL, IYH, IYL" << NEWLINE;
        ss << "16-bit registers: AF, BC, DE, HL, IX, IY, SP, PC, IR" << NEWLINE;
        ss << "                  AF', BC', DE', HL' (alternate)" << NEWLINE;
        ss << "                  MEMPTR (alias WZ)" << NEWLINE;
        ss << "Interrupt state:  IM (0-2), IFF1, IFF2 (0-1)" << NEWLINE;
        ss << NEWLINE;
        ss << "Examples:" << NEWLINE;
        ss << "  reg A            - Get A register" << NEWLINE;
        ss << "  reg HL           - Get HL register pair" << NEWLINE;
        ss << "  reg A 0x7F       - Set A to 0x7F" << NEWLINE;
        ss << "  reg set HL 0x4000 - Set HL to 0x4000" << NEWLINE;
        session.SendResponse(ss.str());
    };

    // Parse arguments
    if (!args.empty())
    {
        std::string firstArg = args[0];
        std::transform(firstArg.begin(), firstArg.end(), firstArg.begin(), ::toupper);

        // reg get <name>
        if (firstArg == "GET")
        {
            if (args.size() < 2)
            {
                showRegisterHelp();
                return;
            }
            std::string regName = args[1];
            std::transform(regName.begin(), regName.end(), regName.begin(), ::toupper);

            uint16_t value;
            bool is16bit;
            if (Z80::GetRegisterValue(z80State,regName, value, is16bit))
            {
                std::stringstream ss;
                ss << regName << " = 0x" << std::hex << std::uppercase << std::setfill('0');
                ss << std::setw(is16bit ? 4 : 2) << value;
                ss << " (" << std::dec << value << ")" << NEWLINE;
                session.SendResponse(ss.str());
            }
            else
            {
                session.SendResponse("Error: Unknown register '" + regName + "'" + NEWLINE);
            }
            return;
        }

        // reg set <name> <value>
        if (firstArg == "SET")
        {
            if (args.size() < 3)
            {
                showRegisterHelp();
                return;
            }
            std::string regName = args[1];
            std::transform(regName.begin(), regName.end(), regName.begin(), ::toupper);

            uint16_t value = 0;
            if (!ParseAddress(args[2], value, 0xFFFF))
            {
                session.SendResponse("Error: Invalid value '" + args[2] + "'" + NEWLINE);
                return;
            }

            const Z80::RegisterInfo* regInfo = Z80::FindRegister(regName);
            std::string refused;
            if (regInfo && emulator->SetRegisterFromTool("cli register", regName, value, &refused))   // a tool edit
            {
                std::stringstream ss;
                ss << "Set " << regName << " = 0x" << std::hex << std::uppercase << std::setfill('0');
                ss << std::setw(regInfo->is16bit ? 4 : 2) << value << NEWLINE;
                session.SendResponse(ss.str());
            }
            else if (!refused.empty())
            {
                session.SendResponse("Error: " + refused + NEWLINE);
            }
            else if (regInfo)
            {
                session.SendResponse("Error: " + regName + " is at most " + std::to_string(regInfo->maxValue) + NEWLINE);
            }
            else
            {
                session.SendResponse("Error: Unknown register '" + regName + "'" + NEWLINE);
            }
            return;
        }

        // Check if first arg is a register name
        uint16_t regValue;
        bool is16bit;
        if (Z80::GetRegisterValue(z80State,firstArg, regValue, is16bit))
        {
            // reg <name> <value> - set register
            if (args.size() >= 2)
            {
                uint16_t value = 0;
                if (!ParseAddress(args[1], value, 0xFFFF))
                {
                    session.SendResponse("Error: Invalid value '" + args[1] + "'" + NEWLINE);
                    return;
                }

                std::string refused;
                if (emulator->SetRegisterFromTool("cli register", firstArg, value, &refused))   // a tool edit
                {
                    std::stringstream ss;
                    ss << "Set " << firstArg << " = 0x" << std::hex << std::uppercase << std::setfill('0');
                    ss << std::setw(is16bit ? 4 : 2) << value << NEWLINE;
                    session.SendResponse(ss.str());
                }
                else if (!refused.empty())
                {
                    session.SendResponse("Error: " + refused + NEWLINE);
                }
                else
                {
                    session.SendResponse("Error: " + firstArg + " is at most " +
                                         std::to_string(Z80::FindRegister(firstArg)->maxValue) + NEWLINE);
                }
                return;
            }

            // reg <name> - get single register
            std::stringstream ss;
            ss << firstArg << " = 0x" << std::hex << std::uppercase << std::setfill('0');
            ss << std::setw(is16bit ? 4 : 2) << regValue;
            ss << " (" << std::dec << regValue << ")" << NEWLINE;
            session.SendResponse(ss.str());
            return;
        }

        // Unknown first argument
        session.SendResponse("Error: Unknown register or command '" + args[0] + "'" + NEWLINE);
        return;
    }

    // Format the register values
    std::stringstream ss;
    ss << "Z80 Registers:" << NEWLINE;
    ss << "=============" << NEWLINE << NEWLINE;

    // Main register pairs and alternate registers side by side
    ss << "Main registers:                     Alternate registers:" << NEWLINE;
    ss << std::hex << std::uppercase << std::setfill('0');

    // Access alternate registers from the shadow registers in Z80State
    ss << "  AF: " << std::setw(4) << z80State->af << "  (A: " << std::setw(2) << static_cast<int>(z80State->a)
       << ", F: " << std::setw(2) << static_cast<int>(z80State->f) << ")";
    ss << "           AF': " << std::setw(4) << z80State->alt.af << "  (A': " << std::setw(2)
       << static_cast<int>(z80State->alt.a) << ", F': " << std::setw(2) << static_cast<int>(z80State->alt.f) << ")"
       << NEWLINE;

    ss << "  BC: " << std::setw(4) << z80State->bc << "  (B: " << std::setw(2) << static_cast<int>(z80State->b)
       << ", C: " << std::setw(2) << static_cast<int>(z80State->c) << ")";
    ss << "           BC': " << std::setw(4) << z80State->alt.bc << "  (B': " << std::setw(2)
       << static_cast<int>(z80State->alt.b) << ", C': " << std::setw(2) << static_cast<int>(z80State->alt.c) << ")"
       << NEWLINE;

    ss << "  DE: " << std::setw(4) << z80State->de << "  (D: " << std::setw(2) << static_cast<int>(z80State->d)
       << ", E: " << std::setw(2) << static_cast<int>(z80State->e) << ")";
    ss << "           DE': " << std::setw(4) << z80State->alt.de << "  (D': " << std::setw(2)
       << static_cast<int>(z80State->alt.d) << ", E': " << std::setw(2) << static_cast<int>(z80State->alt.e) << ")"
       << NEWLINE;

    ss << "  HL: " << std::setw(4) << z80State->hl << "  (H: " << std::setw(2) << static_cast<int>(z80State->h)
       << ", L: " << std::setw(2) << static_cast<int>(z80State->l) << ")";
    ss << "           HL': " << std::setw(4) << z80State->alt.hl << "  (H': " << std::setw(2)
       << static_cast<int>(z80State->alt.h) << ", L': " << std::setw(2) << static_cast<int>(z80State->alt.l) << ")"
       << NEWLINE;

    ss << NEWLINE;

    // Index and special registers in two columns
    ss << "Index registers:                    Special registers:" << NEWLINE;
    ss << "  IX: " << std::setw(4) << z80State->ix << "  (IXH: " << std::setw(2) << static_cast<int>(z80State->xh)
       << ", IXL: " << std::setw(2) << static_cast<int>(z80State->xl) << ")";
    ss << "       PC: " << std::setw(4) << z80State->pc << NEWLINE;

    ss << "  IY: " << std::setw(4) << z80State->iy << "  (IYH: " << std::setw(2) << static_cast<int>(z80State->yh)
       << ", IYL: " << std::setw(2) << static_cast<int>(z80State->yl) << ")";
    ss << "       SP: " << std::setw(4) << z80State->sp << NEWLINE;

    // Empty line for IR and first line of flags
    ss << "                                     IR: " << std::setw(4) << z80State->ir_ << "  (I: " << std::setw(2)
       << static_cast<int>(z80State->i) << ", R: " << std::setw(2) << static_cast<int>(Z80::RegisterR(z80State)) << ")"
       << NEWLINE;
    ss << "                                     MEMPTR: " << std::setw(4) << z80State->memptr << "  Q: " << std::setw(2)
       << static_cast<int>(z80State->q) << NEWLINE;
    ss << NEWLINE;

    // Flags and interrupt state in two columns
    ss << "Flags (" << std::setw(2) << static_cast<int>(z80State->f) << "):                         Interrupt state:\n";
    ss << "  S: " << ((z80State->f & 0x80) ? "1" : "0") << " (Sign)";
    ss << "                        IFF1: " << (z80State->iff1 ? "Enabled" : "Disabled") << NEWLINE;

    ss << "  Z: " << ((z80State->f & 0x40) ? "1" : "0") << " (Zero)";
    ss << "                        IFF2: " << (z80State->iff2 ? "Enabled" : "Disabled") << NEWLINE;

    ss << "  5: " << ((z80State->f & 0x20) ? "1" : "0") << " (Unused bit 5)";
    ss << "                HALT: " << (z80State->halted ? "Yes" : "No") << NEWLINE;

    ss << "  H: " << ((z80State->f & 0x10) ? "1" : "0") << " (Half-carry)";
    ss << "                    IM: " << std::dec << static_cast<int>(z80State->im) << NEWLINE;
    ss << "  3: " << ((z80State->f & 0x08) ? "1" : "0") << " (Unused bit 3)";
    ss << "                Boundary: " << Z80::BoundaryName(z80State->boundary) << NEWLINE;
    ss << "  P/V: " << ((z80State->f & 0x04) ? "1" : "0") << " (Parity/Overflow)" << NEWLINE;
    ss << "  N: " << ((z80State->f & 0x02) ? "1" : "0") << " (Add/Subtract)" << NEWLINE;
    ss << "  C: " << ((z80State->f & 0x01) ? "1" : "0") << " (Carry)" << NEWLINE << NEWLINE;
    ss << "Time: frame " << std::dec << emulator->GetContext()->emulatorState.frame_counter << ", T " << z80State->t
       << " (CPU T-states since the frame's start)";

    // Send the formatted register dump
    session.SendResponse(ss.str());
}

// HandleMemCounters - lines 2282-2503
void CLIProcessor::HandleMemCounters(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("Error: No emulator selected" + std::string(NEWLINE));
        return;
    }

    // Check for save command first
    if (!args.empty() && args[0] == "save")
    {
        std::string outputPath = "";
        bool singleFile = false;
        std::vector<std::string> filterPages;

        // Parse options
        for (size_t i = 1; i < args.size(); i++)
        {
            if (args[i] == "--single-file" || args[i] == "-s")
            {
                singleFile = true;
            }
            else if (args[i] == "--output" || args[i] == "-o")
            {
                if (i + 1 < args.size())
                {
                    outputPath = args[++i];
                }
                else
                {
                    session.SendResponse("Error: Missing output path" + std::string(NEWLINE));
                    return;
                }
            }
            else if (args[i] == "--page" || args[i] == "-p")
            {
                if (i + 1 < args.size())
                {
                    filterPages.push_back(args[++i]);
                }
                else
                {
                    session.SendResponse("Error: Missing page specification" + std::string(NEWLINE));
                    return;
                }
            }
        }

        // Set the subfolder name
        if (!singleFile)
        {
            outputPath = "memory_logs";
        }

        // Get the memory access tracker
        auto* memory = emulator->GetContext()->pMemory;
        auto& tracker = memory->GetAccessTracker();

        std::string savedPath = tracker.SaveAccessData(outputPath, "yaml", singleFile, filterPages);
        if (!savedPath.empty())
        {
            session.SendResponse("Memory access data saved successfully to " + savedPath + NEWLINE);
        }
        else
        {
            session.SendResponse("Failed to save memory access data" + std::string(NEWLINE));
        }
        return;
    }

    // Parse command line arguments
    bool showAll = false;
    bool resetAfter = false;

    for (const auto& arg : args)
    {
        if (arg == "all")
            showAll = true;
        else if (arg == "reset")
            resetAfter = true;
    }

    // Get the memory access tracker
    auto* memory = emulator->GetContext()->pMemory;
    auto& tracker = memory->GetAccessTracker();

    // Get the current counters by summing up all banks
    uint64_t totalReads = 0;
    uint64_t totalWrites = 0;
    uint64_t totalExecutes = 0;

    // Get per-Z80 bank (4 banks of 16KB each)
    uint64_t bankReads[4] = {0};
    uint64_t bankWrites[4] = {0};
    uint64_t bankExecutes[4] = {0};

    for (int bank = 0; bank < 4; bank++)
    {
        bankReads[bank] = tracker.GetZ80BankReadAccessCount(bank);
        bankWrites[bank] = tracker.GetZ80BankWriteAccessCount(bank);
        bankExecutes[bank] = tracker.GetZ80BankExecuteAccessCount(bank);

        totalReads += bankReads[bank];
        totalWrites += bankWrites[bank];
        totalExecutes += bankExecutes[bank];
    }

    uint64_t totalAccesses = totalReads + totalWrites + totalExecutes;

    // Format the output
    std::stringstream ss;
    ss << "Memory Access Counters" << NEWLINE;
    ss << "=====================" << NEWLINE;
    ss << "Total Reads:    " << StringHelper::Format("%'llu", totalReads) << NEWLINE;
    ss << "Total Writes:   " << StringHelper::Format("%'llu", totalWrites) << NEWLINE;
    ss << "Total Executes: " << StringHelper::Format("%'llu", totalExecutes) << NEWLINE;
    ss << "Total Accesses: " << StringHelper::Format("%'llu", totalAccesses) << NEWLINE << NEWLINE;

    // Always show Z80 memory page (bank) counters with physical page mapping
    ss << "Z80 Memory Banks (16KB each):" << NEWLINE;
    ss << "----------------------------" << NEWLINE;

    const char* bankNames[4] = {"0x0000-0x3FFF", "0x4000-0x7FFF", "0x8000-0xBFFF", "0xC000-0xFFFF"};

    // Process each bank
    for (int bank = 0; bank < 4; bank++)
    {
        uint64_t bankTotal = bankReads[bank] + bankWrites[bank] + bankExecutes[bank];

        // Get bank info using helper methods
        bool isROM = (bank < 2) ? (bank == 0 ? memory->IsBank0ROM() : memory->GetMemoryBankMode(bank) == BANK_ROM)
                                : false;  // Banks 2-3 are always RAM

        const char* type = isROM ? "ROM" : "RAM";
        std::string bankName = memory->GetCurrentBankName(bank);

        // Format the output
        ss << StringHelper::Format("Bank %d (%s) -> %s page: %s", bank, bankNames[bank], type, bankName.c_str())
           << NEWLINE;
        ss << StringHelper::Format("  Reads:    %'llu", bankReads[bank]) << NEWLINE;
        ss << StringHelper::Format("  Writes:   %'llu", bankWrites[bank]) << NEWLINE;
        ss << StringHelper::Format("  Executes: %'llu", bankExecutes[bank]) << NEWLINE;
        ss << StringHelper::Format("  Total:    %'llu", bankTotal) << NEWLINE << NEWLINE;
    }

    // Show all physical pages if requested
    if (showAll)
    {
        ss << "Physical Memory Pages with Activity:" << NEWLINE;
        ss << "-----------------------------------" << NEWLINE;

        bool foundActivity = false;

        // Check RAM pages (0-255)
        for (uint16_t page = 0; page < MAX_RAM_PAGES; page++)
        {
            uint32_t reads = tracker.GetPageReadAccessCount(page);
            uint32_t writes = tracker.GetPageWriteAccessCount(page);
            uint32_t executes = tracker.GetPageExecuteAccessCount(page);

            if (reads > 0 || writes > 0 || executes > 0)
            {
                foundActivity = true;
                ss << StringHelper::Format("RAM Page %d:", page) << NEWLINE;
                ss << StringHelper::Format("  Reads:    %'u", reads) << NEWLINE;
                ss << StringHelper::Format("  Writes:   %'u", writes) << NEWLINE;
                ss << StringHelper::Format("  Executes: %'u", executes) << NEWLINE;
                ss << StringHelper::Format("  Total:    %'u", reads + writes + executes) << NEWLINE << NEWLINE;
            }
        }

        // Check ROM pages (start after RAM, cache, and misc pages)
        const uint16_t FIRST_ROM_PAGE = MAX_RAM_PAGES + MAX_CACHE_PAGES + MAX_MISC_PAGES;
        for (uint16_t page = 0; page < MAX_ROM_PAGES; page++)
        {
            uint16_t physicalPage = FIRST_ROM_PAGE + page;
            uint32_t reads = tracker.GetPageReadAccessCount(physicalPage);
            uint32_t writes = tracker.GetPageWriteAccessCount(physicalPage);
            uint32_t executes = tracker.GetPageExecuteAccessCount(physicalPage);

            if (reads > 0 || writes > 0 || executes > 0)
            {
                foundActivity = true;
                ss << StringHelper::Format("ROM Page %d:", page) << NEWLINE;
                ss << StringHelper::Format("  Reads:    %'u", reads) << NEWLINE;
                ss << StringHelper::Format("  Writes:   %'u", writes) << NEWLINE;
                ss << StringHelper::Format("  Executes: %'u", executes) << NEWLINE;
                ss << StringHelper::Format("  Total:    %'u", reads + writes + executes) << NEWLINE << NEWLINE;
            }
        }

        if (!foundActivity)
        {
            ss << "No memory access activity detected in any physical page." << NEWLINE;
        }
    }

    // Show usage if no arguments provided
    if (args.empty())
    {
        ss << "Usage: memcounters [all] [reset] | save [options]" << NEWLINE;
        ss << "  all   - Show all physical pages with activity" << NEWLINE;
        ss << "  reset - Reset counters after displaying" << NEWLINE;
        ss << "  save  - Save memory access data to files" << NEWLINE;
        ss << "    Options:" << NEWLINE;
        ss << "      --single-file, -s     Save to single file" << NEWLINE;
        ss << "      --output <path>, -o   Output path (default: memory_logs)" << NEWLINE;
        ss << "      --page <name>, -p     Filter specific pages (e.g., 'RAM 0', 'ROM 2')" << NEWLINE;
    }

    // Send the response
    session.SendResponse(ss.str());

    // Reset counters if requested
    if (resetAfter)
    {
        tracker.ResetCounters();
        session.SendResponse("Memory counters have been reset." + std::string(NEWLINE));
    }
}

// HandleCallTrace - lines 2505-2727
void CLIProcessor::HandleCallTrace(const ClientSession& session, const std::vector<std::string>& argsIn)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("Error: No emulator selected" + std::string(NEWLINE));
        return;
    }
    // --cpu: the call trace is the main CPU's only (a card CPU is refused, code not_supported)
    std::vector<std::string> args = argsIn;
    if (!MainCpuOnly(session, *emulator, args, "the call trace"))
        return;
    auto* memory = emulator->GetMemory();
    if (!memory)
    {
        session.SendResponse("Error: Memory not available" + std::string(NEWLINE));
        return;
    }
    auto& tracker = memory->GetAccessTracker();
    auto* callTrace = tracker.GetCallTraceBuffer();
    if (!callTrace)
    {
        session.SendResponse("Error: Call trace buffer not available" + std::string(NEWLINE));
        return;
    }
    if (args.empty() || args[0] == "help")
    {
        std::ostringstream oss;
        oss << "calltrace latest [N]   - Show latest N control flow events (default 10)" << NEWLINE;
        oss << "calltrace save <file> - Save full call trace history to file (binary)" << NEWLINE;
        oss << "calltrace reset       - Reset call trace buffer" << NEWLINE;
        oss << "calltrace help        - Show this help message" << NEWLINE;
        session.SendResponse(oss.str());
        return;
    }
    if (args[0] == "latest")
    {
        size_t count = 10;
        if (args.size() > 1)
        {
            try
            {
                count = std::stoul(args[1]);
            }
            catch (...)
            {
            }
        }
        auto events = callTrace->GetLatestCold(count);
        auto hotEvents = callTrace->GetLatestHot(count);
        std::ostringstream oss;
        if (!events.empty())
        {
            oss << "Latest " << events.size() << " cold control flow events:" << NEWLINE;
            oss << "Idx   m1_pc   type    target    flags   sp      opcodes        bank0    bank1    bank2    bank3    "
                   "stack_top         loop_count"
                << NEWLINE;
            for (size_t i = 0; i < events.size(); ++i)
            {
                const auto& ev = events[i];
                oss << StringHelper::Format("%4d   %04X   ", (int)i, ev.m1_pc);

                // type
                const char* typenames[] = {"JP", "JR", "CALL", "RST", "RET", "RETI", "DJNZ"};
                oss << StringHelper::Format("%-6s   ", typenames[static_cast<int>(ev.type)]);
                oss << StringHelper::Format("%04X     ", ev.target_addr);
                oss << StringHelper::Format("%02X      ", (int)ev.flags);
                oss << StringHelper::Format("%04X    ", ev.sp);
                // opcodes
                for (uint8_t j = 0; j < ev.opcode_len; ++j)
                    oss << StringHelper::Format("%02X ", (int)ev.opcode_bytes[j]);
                oss << std::string(12 - static_cast<size_t>(ev.opcode_len) * 3, ' ');
                oss << "   ";

                // banks
                for (int b = 0; b < 4; ++b)
                {
                    oss << StringHelper::Format("%s%-2d    ", ev.banks[b].is_rom ? "ROM" : "RAM",
                                                (int)ev.banks[b].page_num);
                }

                // stack top
                for (int s = 0; s < 3; ++s)
                {
                    if (ev.stack_top[s])
                        oss << StringHelper::Format("%04X ", ev.stack_top[s]);
                    else
                        oss << "     ";
                }

                oss << std::string(18 - 5 * 3, ' ');
                oss << StringHelper::Format("   %u", ev.loop_count);
                oss << NEWLINE;
            }
            oss << NEWLINE;
        }
        if (!hotEvents.empty())
        {
            oss << "Latest " << hotEvents.size() << " hot control flow events:" << NEWLINE;
            oss << "Idx   m1_pc   type    target    flags   sp      opcodes        bank0    bank1    bank2    bank3    "
                   "stack_top         loop_count   last_seen_frame"
                << NEWLINE;
            for (size_t i = 0; i < hotEvents.size(); ++i)
            {
                const auto& hot = hotEvents[i];
                const auto& ev = hot.event;
                oss << StringHelper::Format("%4d   %04X   ", (int)i, ev.m1_pc);
                // type
                const char* typenames[] = {"JP", "JR", "CALL", "RST", "RET", "RETI", "DJNZ"};
                oss << StringHelper::Format("%-6s ", typenames[static_cast<int>(ev.type)]);
                oss << StringHelper::Format("%04X     ", ev.target_addr);
                oss << StringHelper::Format("%02X     ", (int)ev.flags);
                oss << StringHelper::Format("%04X    ", ev.sp);

                // opcodes
                for (uint8_t j = 0; j < ev.opcode_len; ++j)
                    oss << StringHelper::Format("%02X ", (int)ev.opcode_bytes[j]);
                oss << std::string(12 - static_cast<size_t>(ev.opcode_len) * 3, ' ');
                oss << "   ";
                // banks
                for (int b = 0; b < 4; ++b)
                {
                    oss << StringHelper::Format("%s%-2d    ", ev.banks[b].is_rom ? "ROM" : "RAM",
                                                (int)ev.banks[b].page_num);
                }
                // stack top
                for (int s = 0; s < 3; ++s)
                {
                    if (ev.stack_top[s])
                        oss << StringHelper::Format("%04X ", ev.stack_top[s]);
                    else
                        oss << "     ";
                }
                oss << std::string(18 - 5 * 3, ' ');
                oss << StringHelper::Format("   %u   %llu", hot.loop_count, hot.last_seen_frame);
                oss << NEWLINE;
            }
            oss << NEWLINE;
        }
        session.SendResponse(oss.str());
        return;
    }
    if (args[0] == "save")
    {
        // Generate a unique filename with timestamp if not provided
        std::string filename;
        if (args.size() > 1)
        {
            filename = args[1];
        }
        else
        {
            auto now = std::chrono::system_clock::now();
            auto in_time_t = std::chrono::system_clock::to_time_t(now);
            std::stringstream ss;
            ss << "calltrace_" << std::put_time(std::localtime(&in_time_t), "%Y%m%d_%H%M%S") << ".yaml";
            filename = ss.str();
        }

        // Use CallTraceBuffer's SaveToFile method
        if (!callTrace->SaveToFile(filename))
        {
            session.SendResponse("Failed to create call trace file: " + filename + NEWLINE);
            return;
        }
        session.SendResponse("Call trace saved to " + filename + NEWLINE);
        return;
    }
    if (args[0] == "reset")
    {
        callTrace->Reset();
        session.SendResponse("Call trace buffer reset." + std::string(NEWLINE));
        return;
    }
    if (args[0] == "stats")
    {
        size_t cold_count = callTrace->ColdSize();
        size_t cold_capacity = callTrace->ColdCapacity();
        size_t hot_count = callTrace->HotSize();
        size_t hot_capacity = callTrace->HotCapacity();
        size_t cold_bytes = cold_count * sizeof(Z80ControlFlowEvent);
        size_t hot_bytes = hot_count * sizeof(HotEvent);
        auto format_bytes = [](size_t bytes) -> std::string {
            char buf[32];
            if (bytes >= 1024 * 1024)
                snprintf(buf, sizeof(buf), "%.2f MB", bytes / 1024.0 / 1024.0);
            else if (bytes >= 1024)
                snprintf(buf, sizeof(buf), "%.2f KB", bytes / 1024.0);
            else
                snprintf(buf, sizeof(buf), "%zu B", bytes);
            return buf;
        };

        std::ostringstream oss;
        oss << "CallTraceBuffer stats:" << NEWLINE;
        oss << "  Cold buffer: " << cold_count << " / " << cold_capacity << "  (" << format_bytes(cold_bytes) << ")"
            << NEWLINE;
        oss << "  Hot buffer:  " << hot_count << " / " << hot_capacity << "  (" << format_bytes(hot_bytes) << ")"
            << NEWLINE;

        // Add was_hot and top 5 loop_count info
        auto allCold = callTrace->GetAll();
        size_t was_hot_count = 0;
        std::vector<uint32_t> loop_counts;
        for (const auto& ev : allCold)
        {
            if (ev.was_hot)
                was_hot_count++;
            loop_counts.push_back(ev.loop_count);
        }

        std::sort(loop_counts.begin(), loop_counts.end(), std::greater<uint32_t>());
        oss << "  Cold buffer: " << was_hot_count << " events were previously hot (was_hot=true)" << NEWLINE;
        oss << "  Top 5 loop_count values in cold buffer: ";
        for (size_t i = 0; i < std::min<size_t>(5, loop_counts.size()); ++i)
        {
            oss << loop_counts[i];
            if (i + 1 < std::min<size_t>(5, loop_counts.size()))
                oss << ", ";
        }
        oss << NEWLINE;

        session.SendResponse(oss.str());
        return;
    }
    session.SendResponse("Unknown calltrace command. Use 'calltrace help' for usage." + std::string(NEWLINE));
}

// HandleFind — search memory for a byte pattern through MemorySearch (the WebAPI memory/find, Lua / Python
// mem_find and MCP find_bytes use the same): hex bytes with ?? / A? wildcards, in the CPU view, one page or all RAM.
void CLIProcessor::HandleFind(const ClientSession& session, const std::vector<std::string>& argsIn)
{
    static const char* const kUsage =
        "Usage: find <hex pattern, ?? = any byte> [--space cpu|ram|ram5|rom2|cache0|<region>] [--mask <hex>] [--from N] [--to N] "
        "[--align 1|2] [--max N] [--cpu main|gs|ms]";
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
    std::string pattern, mask, space;
    uint32_t start = 0, end = 0xFFFFFFFF;
    unsigned max = 64, alignment = 1;
    for (size_t i = 0; i < args.size(); i++)
    {
        const bool value = i + 1 < args.size();
        try
        {
            if (args[i] == "--from" && value)
                start = static_cast<uint32_t>(std::stoul(args[++i], nullptr, 0));
            else if (args[i] == "--to" && value)
                end = static_cast<uint32_t>(std::stoul(args[++i], nullptr, 0));
            else if (args[i] == "--align" && value)
                alignment = static_cast<unsigned>(std::stoul(args[++i], nullptr, 0));
            else if (args[i] == "--max" && value)
                max = static_cast<unsigned>(std::stoul(args[++i], nullptr, 0));
            else if (args[i] == "--space" && value)
                space = args[++i];
            else if (args[i] == "--mask" && value)
                mask = args[++i];
            else
                pattern += (pattern.empty() ? "" : " ") + args[i];   // "CD ?? 00" arrives as three words
        }
        catch (...)
        {
            session.SendResponse("Invalid value for " + args[i - 1] + ". " + kUsage + NEWLINE);
            return;
        }
    }
    if (pattern.empty())
    {
        session.SendResponse(std::string(kUsage) + NEWLINE);
        return;
    }
    MemorySearchRequest request;
    std::string error;
    if (!MemorySearch::BuildRequest(pattern, nullptr, mask, space, start, end, max, alignment, request, error))
    {
        session.SendResponse("find: " + DebugError::WithCode(error, DebugError::kInvalidArgument) + NEWLINE);
        return;
    }
    request.cpu = cpu;
    const MemorySearchResult result = MemorySearch::Search(emulator->GetContext(), request);
    if (!result.error.empty())
    {
        session.SendResponse("find: " + DebugError::WithCode(result.error, result.code) + NEWLINE);
        return;
    }

    std::stringstream ss;
    ss << std::hex << std::uppercase << std::setfill('0');
    ss << "Pattern:";
    for (size_t i = 0; i < request.pattern.size(); i++)
    {
        const uint8_t m = request.mask.empty() ? 0xFF : request.mask[i];
        ss << " ";
        if (m == 0)
            ss << "??";
        else if (m == 0xFF)
            ss << std::setw(2) << static_cast<int>(request.pattern[i]);
        else
            ss << std::setw(2) << static_cast<int>(request.pattern[i]) << "/" << std::setw(2) << static_cast<int>(m);
    }
    ss << "  in " << MemorySearch::SpaceName(request) << (IsCardCpu(cpu) ? std::string(" of cpu ") + DebugCpuName(cpu) : "")
       << NEWLINE;
    for (const MemorySearchMatch& m : result.matches)
    {
        // The address (a page match: page:offset), then the context from context_start: 4 before, the match, 4 after
        if (!m.region.empty())
            ss << "  " << m.region << ":$" << std::setw(5) << m.address << ":";
        else if (m.page < 0)
            ss << "  $" << std::setw(4) << m.address << ":";
        else
            ss << "  " << BreakpointManager::PageKindName(static_cast<MemoryBankModeEnum>(m.pageType)) << std::dec << m.page
               << std::hex << ":$" << std::setw(4) << m.address << ":";
        for (size_t i = 0; i < m.bytes.size(); i++)
        {
            const bool inside = m.contextStart + i >= m.address && m.contextStart + i < m.address + request.pattern.size();
            ss << (inside && m.contextStart + i == m.address ? " [" : " ") << std::setw(2) << static_cast<int>(m.bytes[i])
               << (inside && m.contextStart + i + 1 == m.address + request.pattern.size() ? "]" : "");
        }
        ss << NEWLINE;
    }
    ss << std::dec << "Found " << result.matches.size() << (result.truncated ? "+ matches (truncated at --max)" : " match(es)");
    session.SendResponse(ss.str() + NEWLINE);
}


// HandlePortOut - out <port> <value>: a debugger's port write through the machine's decoder (core PortWrite, the
// WebAPI POST /ports/out)
void CLIProcessor::HandlePortOut(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse(std::string("No emulator selected.") + NEWLINE);
        return;
    }
    if (args.size() != 2)
    {
        session.SendResponse("Usage: out <port> <value>   (numbers: 0x13AF, #13AF, 13AFh or decimal)" + std::string(NEWLINE));
        return;
    }
    uint16_t port = 0;
    uint8_t value = 0;
    std::string error;
    if (!PortWrite::Parse(args[0], args[1], port, value, error))
    {
        session.SendResponse("out: " + error + NEWLINE);
        return;
    }
    const PortWrite::Result result = PortWrite::Write(emulator.get(), port, value, "cli");
    if (!result.ok)
    {
        session.SendResponse("out: " + result.error + NEWLINE);
        return;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "Port #%04X <- #%02X (%s)", port, value, result.moment.c_str());
    session.SendResponse(std::string(text) + NEWLINE);
}

// HandlePcHistory - pchist [depth] | pchist on | off: the PC history, newest first (core PcHistory, the WebAPI
// GET / POST /debug/pchist); the first read starts recording
void CLIProcessor::HandlePcHistory(const ClientSession& session, const std::vector<std::string>& argsIn)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse(std::string("No emulator selected.") + NEWLINE);
        return;
    }
    // --cpu: the PC history is the main CPU's only (a card CPU is refused, code not_supported)
    std::vector<std::string> args = argsIn;
    if (!MainCpuOnly(session, *emulator, args, "the PC history"))
        return;
    if (!args.empty() && (args[0] == "on" || args[0] == "off"))
    {
        const std::string error = PcHistory::SetArmed(emulator.get(), args[0] == "on");
        session.SendResponse((error.empty() ? std::string("PC history ") + (args[0] == "on" ? "started (empty)" : "stopped")
                                            : "pchist: " + error) + NEWLINE);
        return;
    }
    size_t depth = 16;
    try
    {
        if (!args.empty())
            depth = std::stoul(args[0], nullptr, 0);
    }
    catch (const std::exception&)
    {
        session.SendResponse("Usage: pchist [depth] | pchist on | pchist off" + std::string(NEWLINE));
        return;
    }
    const PcHistory::Result result = PcHistory::Report(emulator.get(), depth);
    if (!result.error.empty())
    {
        session.SendResponse("pchist: " + result.error + NEWLINE);
        return;
    }
    std::ostringstream ss;
    const StateNode& report = result.report;
    ss << "PC history: " << report.find("entries")->items.size() << " of " << report.find("total")->i
       << (report.find("started_now")->b ? " (recording started now)" : "") << NEWLINE;
    for (const StateNode& entry : report.find("entries")->items)
        ss << "  " << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << entry.find("address")->i
           << "  " << entry.find("kind")->s << std::dec << entry.find("page")->i << NEWLINE;
    session.SendResponse(ss.str());
}

// HandleTimeline - timeline [gs|ms] [span=T] [recent=N] [json] | timeline on [lease_ms] | timeline off: the GS
// debugger's twin timeline (core timeline::Read, the WebAPI GET /debug/timeline). A read holds the CLI's lease until
// `timeline off` (no timeout: a console session asks when it wants)
void CLIProcessor::HandleTimeline(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse(std::string("No emulator selected.") + NEWLINE);
        return;
    }
    const std::string usage =
        "Usage: timeline [gs|ms] [span=T] [recent=N] [json] | timeline on [lease_ms] | timeline off" + std::string(NEWLINE);
    if (!args.empty() && (args[0] == "on" || args[0] == "off"))
    {
        uint32_t leaseMs = 0;
        try
        {
            if (args.size() > 1)
                leaseMs = static_cast<uint32_t>(std::stoul(args[1]));
        }
        catch (const std::exception&)
        {
            session.SendResponse(usage);
            return;
        }
        const timeline::Reply reply = timeline::SetArmed(emulator.get(), "cli", args[0] == "on", leaseMs);
        if (reply.status != 200)
        {
            session.SendResponse("timeline: " + reply.error + NEWLINE);
            return;
        }
        session.SendResponse(std::string("Timeline ") + (reply.body.find("armed")->b ? "armed" : "off") + NEWLINE);
        return;
    }
    timeline::Query query;
    query.client = "cli";
    query.leaseMs = 0;
    bool json = false;
    try
    {
        for (const std::string& arg : args)
        {
            if (arg == "json")
                json = true;
            else if (arg.rfind("span=", 0) == 0)
                query.spanT = std::stod(arg.substr(5));
            else if (arg.rfind("recent=", 0) == 0)
                query.recent = std::stoul(arg.substr(7));
            else if (arg == "gs" || arg == "ms")
                query.cpu = arg;
            else
            {
                session.SendResponse(usage);
                return;
            }
        }
    }
    catch (const std::exception&)
    {
        session.SendResponse(usage);
        return;
    }
    const timeline::Reply reply = timeline::Read(emulator.get(), query);
    if (reply.status != 200)
    {
        session.SendResponse("timeline: " + reply.error + NEWLINE);
        return;
    }
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.body) + NEWLINE);
        return;
    }
    std::string text = timeline::TextOf(reply.body);
    std::string out;
    for (char c : text)
    {
        if (c == '\n')
            out += NEWLINE;
        else
            out += c;
    }
    session.SendResponse(out + NEWLINE);
}

// HandleDebugWait - debug-wait [since] [--timeout ms]: long-poll on the debugger snapshot's seq (core
// DebugSnapshot::Wait, the WebAPI GET /debug/wait)
void CLIProcessor::HandleDebugWait(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse(std::string("No emulator selected.") + NEWLINE);
        return;
    }
    uint64_t since = emulator->DebugSeq();
    uint32_t timeoutMs = 10000;
    try
    {
        for (size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--timeout" && i + 1 < args.size())
                timeoutMs = std::min<uint32_t>(static_cast<uint32_t>(std::stoul(args[++i])), 60000);
            else
                since = std::stoull(args[i]);
        }
    }
    catch (const std::exception&)
    {
        session.SendResponse("Usage: debug-wait [since] [--timeout ms]" + std::string(NEWLINE));
        return;
    }
    const StateNode answer = DebugSnapshot::Wait(emulator.get(), since, timeoutMs);
    const StateNode* pause = answer.find("pause");
    std::ostringstream ss;
    ss << (answer.find("changed")->b ? "Changed: seq " : "No change: seq ") << answer.find("seq")->i << ", "
       << answer.find("state")->s;
    if (pause && pause->find("reason")->s == "breakpoint")
        ss << " at breakpoint #" << pause->find("breakpoint_id")->i << " (" << std::hex << std::uppercase
           << std::setw(4) << std::setfill('0') << pause->find("address")->i << ")";
    else if (pause && pause->find("reason")->s != "none")
        ss << " (last stop: " << pause->find("reason")->s << ")";
    session.SendResponse(ss.str() + NEWLINE);
}

// HandleDebugSnapshot - one coherent debugger snapshot (core DebugSnapshot, the WebAPI GET /debug/snapshot) as text
void CLIProcessor::HandleDebugSnapshot(const ClientSession& session, const std::vector<std::string>& argsIn)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse(std::string("No emulator selected.") + NEWLINE);
        return;
    }
    // --cpu gs / ms: the sound card CPU (a card that is not there: an error with its code)
    std::vector<std::string> args = argsIn;
    DebugCpuId cpu = DebugCpuId::Main;
    if (!TakeAvailableCpu(session, *emulator, args, cpu))
        return;
    DebugSnapshot::Options options;
    options.rawBytes = true;
    options.cpu = cpu;
    for (size_t i = 0; i < args.size(); ++i)
    {
        const bool value = i + 1 < args.size();
        try
        {
            if (args[i] == "--disasm" && value)
                options.disasm = std::min<unsigned>(static_cast<unsigned>(std::stoul(args[++i], nullptr, 0)), 100u);
            else if (args[i] == "--stack" && value)
                options.stack = static_cast<unsigned>(std::stoul(args[++i], nullptr, 0));
            else if (args[i] == "--memory" && value)
                options.memory.push_back(args[++i]);
            else if (args[i] == "--pchist" && value)
                options.pchist = static_cast<unsigned>(std::stoul(args[++i], nullptr, 0));
            else
            {
                session.SendResponse("Usage: debug-snapshot [--disasm N] [--stack N] [--memory space:addr:len]... [--pchist N] "
                                     "[--cpu main|gs|ms]" + std::string(NEWLINE));
                return;
            }
        }
        catch (...)
        {
            session.SendResponse("Invalid number for " + args[i - 1] + NEWLINE);
            return;
        }
    }
    const DebugSnapshot::Result result = DebugSnapshot::Build(emulator.get(), options);
    if (!result.error.empty())
    {
        session.SendResponse("debug-snapshot: " + DebugError::WithCode(result.error, result.code) + NEWLINE);
        return;
    }
    const StateNode& s = result.snapshot;
    auto num = [](const StateNode* node, const char* key) -> int64_t {
        const StateNode* v = node ? node->find(key) : nullptr;
        return v ? v->i : 0;
    };
    auto text = [](const StateNode* node, const char* key) -> std::string {
        const StateNode* v = node ? node->find(key) : nullptr;
        return v ? v->s : std::string();
    };
    std::ostringstream o;
    o << std::uppercase << std::hex << std::setfill('0');
    const StateNode* pause = s.find("pause");
    o << "Snapshot seq " << std::dec << num(&s, "seq") << ", " << text(&s, "state") << " (read " << text(&s, "consistency")
      << "), last stop: " << text(pause, "reason");
    if (text(pause, "reason") == "breakpoint")
        o << " #" << num(pause, "breakpoint_id") << " at $" << std::hex << std::setw(4) << num(pause, "address");
    o << NEWLINE;
    const StateNode* regs = s.find("regs");
    const StateNode* main = regs ? regs->find("main") : nullptr;
    const StateNode* alt = regs ? regs->find("alternate") : nullptr;
    const StateNode* index = regs ? regs->find("index") : nullptr;
    const StateNode* special = regs ? regs->find("special") : nullptr;
    const StateNode* interrupt = regs ? regs->find("interrupt") : nullptr;
    o << std::hex << "AF=" << std::setw(4) << num(main, "af") << " BC=" << std::setw(4) << num(main, "bc") << " DE=" << std::setw(4)
      << num(main, "de") << " HL=" << std::setw(4) << num(main, "hl") << " IX=" << std::setw(4) << num(index, "ix") << " IY="
      << std::setw(4) << num(index, "iy") << " SP=" << std::setw(4) << num(special, "sp") << " PC=" << std::setw(4)
      << num(special, "pc") << NEWLINE;
    o << "AF'=" << std::setw(4) << num(alt, "af_") << " BC'=" << std::setw(4) << num(alt, "bc_") << " DE'=" << std::setw(4)
      << num(alt, "de_") << " HL'=" << std::setw(4) << num(alt, "hl_") << " I=" << std::setw(2) << num(special, "i") << " R="
      << std::setw(2) << num(special, "r") << std::dec << " IM " << num(interrupt, "im") << " IFF1=" << num(interrupt, "iff1")
      << " IFF2=" << num(interrupt, "iff2") << NEWLINE;
    o << "Pages:";
    if (const StateNode* pages = s.find("pages"))
        for (const StateNode& p : pages->items)
            o << " " << num(&p, "window") << ":" << text(&p, "kind") << num(&p, "page");
    o << NEWLINE;
    const StateNode* time = s.find("time");
    o << "Time: frame " << num(time, "frame") << ", t " << num(time, "t") << "/" << num(time, "frame_t") << ", line "
      << num(time, "line") << " dot " << num(time, "dot") << NEWLINE;
    if (const StateNode* stack = s.find("stack"))
    {
        o << "Stack $" << std::hex << std::setw(4) << num(stack, "sp") << ":";
        if (const StateNode* words = stack->find("words"))
            for (const StateNode& w : words->items)
                o << " " << std::setw(4) << w.i;
        o << NEWLINE;
    }
    if (const StateNode* history = s.find("pchist"))
    {
        o << "PC history:";
        if (const StateNode* entries = history->find("entries"))
            for (const StateNode& e : entries->items)
                o << " " << std::hex << std::setw(4) << num(&e, "address") << std::dec << ":" << text(&e, "kind")
                  << num(&e, "page");
        o << NEWLINE;
    }
    if (const StateNode* code = s.find("disasm"))
        for (const StateNode& line : code->items)
            o << "  $" << std::hex << std::setw(4) << num(&line, "address") << "  " << std::left << std::setfill(' ') << std::setw(10)
              << text(&line, "bytes") << std::right << std::setfill('0') << text(&line, "mnemonic") << NEWLINE;
    if (const StateNode* windows = s.find("memory"))
        for (const StateNode& w : windows->items)
        {
            o << "Memory " << text(&w, "space") << " $" << std::hex << std::setw(4) << num(&w, "address");
            if (w.find("error"))
            {
                o << ": " << text(&w, "error") << NEWLINE;
                continue;
            }
            const std::string bytes = text(&w, "bytes");
            o << std::dec << " (" << bytes.size() << " bytes)" << NEWLINE << std::hex;
            for (size_t i = 0; i < bytes.size(); i += 16)
            {
                o << "  " << std::setw(4) << (num(&w, "address") + static_cast<int64_t>(i)) << ":";
                for (size_t j = i; j < std::min(bytes.size(), i + 16); ++j)
                    o << " " << std::setw(2) << static_cast<int>(static_cast<uint8_t>(bytes[j]));
                o << NEWLINE;
            }
        }
    session.SendResponse(o.str());
}
