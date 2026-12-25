#include "memory.h"

#include <optional>

#include <atomic>
#include <cassert>
#include <cstring>
#include <new>
#include <mutex>
#include <random>
#include <thread>

#include "3rdparty/message-center/messagecenter.h"
#include "base/featuremanager.h"
#include "common/bithelper.h"
#include "common/modulelogger.h"
#include "common/stringhelper.h"
#include "common/timehelper.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/ttd/ttddirtytracker.h"
#include "debugger/ttd/timetravelcontroller.h"  // Phase 4 — RecordMemoryWrite hot-path call
#include "emulator/emulator.h"
#include "emulator/memory/hostbusoverlay.h"
#include "emulator/memory/memoryaccesstracker.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/video/screen.h"
#include "emulator/video/ulacontention.h"
#include "platform/processinfo.h"
#include "stdafx.h"

// Platform-specific includes for memory mapping
#ifdef _WIN32
#include <fileapi.h>
#include <handleapi.h>
#include <memoryapi.h>
#include <tchar.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// <mach/vm_page_size.h> (pulled in by any <mach/...> header) defines PAGE_SIZE as vm_page_size, the host's page: 16 KB
// on Apple silicon, by chance the Spectrum page, and 4 KB on Intel Macs. Included after platform.h it replaces the
// 16 KB page of every RAM / ROM address computed here, so no Mach header may come into this file
static_assert(PAGE_SIZE == 0x4000, "PAGE_SIZE is not the 16 KB Spectrum page: a system header redefined it");

namespace
{
/// Private (not shared) emulated memory: zero-filled pages straight from the
/// OS. The kernel hands out anonymous pages already zeroed and commits them on
/// first touch, so the ~6 MiB block (MAX_PAGES for the largest model) costs
/// nothing for the pages a machine never uses. `new uint8_t[n]()` zero-filled
/// all of it on every emulator instance instead, and a freed block handed
/// back by the allocator had to be zeroed again - memory fills were a top
/// cost of a test run that creates thousands of instances
uint8_t* AllocateZeroedRegion(size_t size)
{
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p == nullptr)
        throw std::bad_alloc();  // same contract as the array-new it replaced
#else
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED)
        throw std::bad_alloc();  // same contract as the array-new it replaced
#endif
    return static_cast<uint8_t*>(p);
}

void FreeZeroedRegion(uint8_t* p, size_t size)
{
    if (!p)
        return;
#ifdef _WIN32
    (void)size;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, size);
#endif
}
}  // namespace

// Global mutex to serialize shared memory migrations across ALL emulator instances
// This prevents race conditions when multiple emulators toggle shared memory simultaneously
static std::mutex s_sharedMemoryMigrationMutex;

/// region <Constructors / Destructors>

Memory::Memory(EmulatorContext* context)
{
    _context = context;
    _state = &context->emulatorState;
    _logger = context->pModuleLogger;

    // Update feature cache to see what's enabled
    FeatureManager* fm = _context->pFeatureManager;
    if (fm)
    {
        // It's probably better to have a master switch
        bool debugMode = fm->isEnabled(Features::kDebugMode);
        _feature_memorytracking_enabled = debugMode && fm->isEnabled(Features::kMemoryTracking);
        // The taps' hold (FeatureManager::setTapDebugHold): their breakpoints are checked anyway; the breakpoints'
        // hold (setBreakpointDebugHold): a stopping breakpoint is checked while 'breakpoints' is on
        _feature_breakpoints_enabled =
            (fm->isEnabled(Features::kBreakpoints) && (debugMode || fm->breakpointDebugHold())) || fm->tapDebugHold();
        _feature_sharedmemory_enabled = fm->isEnabled(Features::kSharedMemory);
        // TTD requires debugMode (uses the debug write path) AND the runtime timetravel flag.
        // Per TDD §6.2 the gate is the same shape as _feature_memorytracking_enabled:
        // cached bool checked once per write.
        _feature_ttd_enabled = debugMode && fm->isEnabled(Features::kTimeTravel);
    }

    // Allocate ZX-Spectrum memory and make it memory mapped to file for debugging
    // This checks _feature_sharedmemory_enabled internally
    AllocateAndExportMemoryToMmap();

    // Initialize all derived addresses
    _ramBase = _memory;
    _cacheBase = _memory + MAX_RAM_PAGES * PAGE_SIZE;
    _miscBase = _cacheBase + MAX_CACHE_PAGES * PAGE_SIZE;
    _romBase = _miscBase + MAX_MISC_PAGES * PAGE_SIZE;

    // Create memory access tracker
    _memoryAccessTracker = new MemoryAccessTracker(this, context);
    _memoryAccessTracker->Initialize();

    // Create TTD dirty tracker (per TDD §6.2). Always constructed; the
    // per-write MarkDirty call is gated by the cached _feature_ttd_enabled
    // bool, so cost is zero when TTD is off.
    _ttdDirtyTracker = new ttd::TTDDirtyTracker();

    // Power-on RAM ([MISC] RAMPowerOn, config.ramPowerOn). Private memory
    // comes from the OS zero-filled (AllocateZeroedRegion); a shared segment
    // may be one that already existed, so Zero clears it explicitly.
    // Random fills the screen pages the way real DRAM powers up - except in
    // shared memory, where the noise would show as changes to an external
    // memory viewer or change analyzer
    if (_context->config.ramPowerOn == RamPowerOn::Zero)
    {
        if (_feature_sharedmemory_enabled)
            std::memset(_ramBase, 0, MAX_RAM_SIZE);
    }
    else if (!_feature_sharedmemory_enabled)
    {
        RandomizeMemoryContent();
    }

    // Initialize with default (non-platform specific)
    // base_sos_rom should point to ROM Bank 0 (unit tests depend on that)
    base_sos_rom = ROMPageHostAddress(0);
    base_dos_rom = ROMPageHostAddress(1);
    base_128_rom = ROMPageHostAddress(2);
    base_sys_rom = ROMPageHostAddress(3);

    // Every window has a valid read source from construction on: tools (debugger, WebAPI)
    // may read before the first reset maps the model's layout
    _bank_read[0] = base_sos_rom;
    _bank_write[0] = _memory + TRASH_MEMORY_OFFSET;
    _bank_read[1] = _bank_write[1] = RAMPageAddress(5);
    _bank_read[2] = _bank_write[2] = RAMPageAddress(2);
    _bank_read[3] = _bank_write[3] = RAMPageAddress(0);

    // Set default memory banks mode
    _bank_mode[0] = BANK_ROM;
    _bank_mode[1] = BANK_RAM;
    _bank_mode[2] = BANK_RAM;
    _bank_mode[3] = BANK_RAM;

    // Initialize RAM page cache (kPhysPageNone = not RAM)
    _bank_ram_page_cache[0] = ttd::kPhysPageNone;  // Bank 0 is ROM
    _bank_ram_page_cache[1] = 5;     // Default bank 1 = RAM page 5
    _bank_ram_page_cache[2] = 2;     // Default bank 2 = RAM page 2
    _bank_ram_page_cache[3] = 0;     // Default bank 3 = RAM page 0

    /// region <Debug info>
    MLOGDEBUG("Memory::Memory() - Instance created");
    MLOGDEBUG("Memory::Memory() - Memory size: %zu bytes", _memorySize);
    MLOGDEBUG("Memory::Memory() - RAM base: %p", _ramBase);
    MLOGDEBUG("Memory::Memory() - Cache base: %p", _cacheBase);
    MLOGDEBUG("Memory::Memory() - Misc base: %p", _miscBase);
    MLOGDEBUG("Memory::Memory() - ROM base: %p", _romBase);
    /// endregion </Debug info>

    if (_memoryAccessTracker)
    {
        _memoryAccessTracker->ResetCounters();
    }
}

Memory::~Memory()
{
    UnmapMemory();
    ReleaseRetiredMemory();

    // Clean up memory access tracker
    if (_memoryAccessTracker != nullptr)
    {
        delete _memoryAccessTracker;
        _memoryAccessTracker = nullptr;
    }

    // Clean up TTD dirty tracker
    if (_ttdDirtyTracker != nullptr)
    {
        delete _ttdDirtyTracker;
        _ttdDirtyTracker = nullptr;
    }

    _context = nullptr;

    MLOGDEBUG("Memory::~Memory()");
}

/// region <Memory access implementation methods>

MemoryInterface* Memory::GetFastMemoryInterface()
{
    MemoryInterface* result = new MemoryInterface(&Memory::MemoryReadFast, &Memory::MemoryWriteFast);

    return result;
}

MemoryInterface* Memory::GetDebugMemoryInterface()
{
    MemoryInterface* result = new MemoryInterface(&Memory::MemoryReadDebug, &Memory::MemoryWriteDebug);

    return result;
}

MemoryInterface* Memory::GetReadTapMemoryInterface()
{
    return new MemoryInterface(&Memory::MemoryReadTapped, &Memory::MemoryWriteTapPass, &Memory::MemoryReadM1Tapped);
}

/// A read through the read-tap interface: the chosen interface's read (contention, overlay, the model's own fast
/// read), then the read filter's bit. As on the debug path a stopping breakpoint there is counted only: it stops on
/// the debug path
uint8_t Memory::MemoryReadTapped(uint16_t addr, bool isExecution)
{
    const uint8_t value = (this->*_readTapInner->MemoryRead)(addr, isExecution);
    if (_tapFilter->MemoryBit(BRK_KIND_READ, addr)) [[unlikely]]
        if (_context->pDebugManager != nullptr)
            _context->pDebugManager->GetBreakpointsManager()->HandleTappedMemoryRead(addr, value);
    return value;
}

/// The opcode fetch: the debug path tells the read taps of fetches too (ReadDebugEffects)
uint8_t Memory::MemoryReadM1Tapped(uint16_t addr, bool isExecution)
{
    const uint8_t value = (this->*_readTapInner->MemoryReadM1)(addr, isExecution);
    if (_tapFilter->MemoryBit(BRK_KIND_READ, addr)) [[unlikely]]
        if (_context->pDebugManager != nullptr)
            _context->pDebugManager->GetBreakpointsManager()->HandleTappedMemoryRead(addr, value);
    return value;
}

void Memory::MemoryWriteTapPass(uint16_t addr, uint8_t value)
{
    (this->*_readTapInner->MemoryWrite)(addr, value);
}

/// Overlay read: the inner access first (Fast / Debug, contended or not), so
/// the video logic's wait, model overrides (ScorpionMemory's ProfROM strobes,
/// virtual), the access tracker, TTD coverage and probes and read breakpoints
/// behave exactly as without an overlay; then the overlay decides what the CPU
/// gets for an address in its window
template <MemoryReadCallback Inner>
uint8_t Memory::MemoryReadOverlay(uint16_t addr, bool isExecution)
{
    const uint8_t normal = (this->*Inner)(addr, isExecution);
    HostBusOverlay* overlay = _busOverlay;
    if (!overlay->observesReads || addr < overlay->windowStart || addr >= overlay->windowEnd)
        return normal;
    if (overlay->ignoresRom && _bank_mode[addr >> 14] == BANK_ROM)
        return normal;
    return overlay->onRead(addr, normal, isExecution, _bank_mode[0] == BANK_ROM);
}

/// Overlay opcode fetch: as MemoryReadOverlay, through the overlay's onReadM1
template <MemoryReadCallback Inner>
uint8_t Memory::MemoryReadOverlayM1(uint16_t addr, bool isExecution)
{
    const uint8_t normal = (this->*Inner)(addr, isExecution);
    HostBusOverlay* overlay = _busOverlay;
    if (!overlay->observesReads || addr < overlay->windowStart || addr >= overlay->windowEnd)
        return normal;
    if (overlay->ignoresRom && _bank_mode[addr >> 14] == BANK_ROM)
        return normal;
    return overlay->onReadM1(addr, normal, _bank_mode[0] == BANK_ROM);
}

/// Overlay write: the inner write first (contention, RAM, the ROM trash page,
/// TTD dirty tracking, write breakpoints), then the overlay
template <MemoryWriteCallback Inner>
void Memory::MemoryWriteOverlay(uint16_t addr, uint8_t value)
{
    HostBusOverlay* overlay = _busOverlay;
    const bool inWindow = addr >= overlay->windowStart && addr < overlay->windowEnd;
    if (overlay->observesWriteStart && inWindow) [[unlikely]]
        overlay->onBeforeWrite(addr);
    (this->*Inner)(addr, value);
    overlay = _busOverlay;  // the write may have changed the installed set (a port-like window)
    if (addr >= overlay->windowStart && addr < overlay->windowEnd &&
        !(overlay->ignoresRom && _bank_mode[addr >> 14] == BANK_ROM))
        overlay->onWrite(addr, value, _bank_mode[0] == BANK_ROM);
}

// The contended overlay opcode fetches are the inner read of the opcode fetch with ULA snow (memorycontended.cpp)
template uint8_t Memory::MemoryReadOverlayM1<&Memory::MemoryReadContended<&Memory::MemoryReadDebug, true>>(uint16_t, bool);
template uint8_t Memory::MemoryReadOverlayM1<&Memory::MemoryReadContended<&Memory::MemoryReadFast, false>>(uint16_t, bool);
template uint8_t Memory::MemoryReadOverlayM1<&Memory::MemoryReadContended<&Memory::MemoryReadFastStock, false>>(uint16_t, bool);

MemoryInterface* Memory::GetOverlayMemoryInterface(bool debug, bool contended, bool stockRead)
{
    if (stockRead && !debug && contended)
        return new MemoryInterface(&Memory::MemoryReadOverlay<&Memory::MemoryReadContended<&Memory::MemoryReadFastStock, false>>,
                                   &Memory::MemoryWriteOverlay<&Memory::MemoryWriteContended<&Memory::MemoryWriteFast, false>>,
                                   &Memory::MemoryReadM1Snow<&Memory::MemoryReadOverlayM1<&Memory::MemoryReadContended<&Memory::MemoryReadFastStock, false>>>);
    if (stockRead && !debug)
        return new MemoryInterface(&Memory::MemoryReadOverlay<&Memory::MemoryReadFastStock>, &Memory::MemoryWriteOverlay<&Memory::MemoryWriteFast>,
                                   &Memory::MemoryReadOverlayM1<&Memory::MemoryReadFastStock>);
    if (debug && contended)
        return new MemoryInterface(&Memory::MemoryReadOverlay<&Memory::MemoryReadContended<&Memory::MemoryReadDebug, true>>,
                                   &Memory::MemoryWriteOverlay<&Memory::MemoryWriteContended<&Memory::MemoryWriteDebug, true>>,
                                   &Memory::MemoryReadM1Snow<&Memory::MemoryReadOverlayM1<&Memory::MemoryReadContended<&Memory::MemoryReadDebug, true>>>);
    if (contended)
        return new MemoryInterface(&Memory::MemoryReadOverlay<&Memory::MemoryReadContended<&Memory::MemoryReadFast, false>>,
                                   &Memory::MemoryWriteOverlay<&Memory::MemoryWriteContended<&Memory::MemoryWriteFast, false>>,
                                   &Memory::MemoryReadM1Snow<&Memory::MemoryReadOverlayM1<&Memory::MemoryReadContended<&Memory::MemoryReadFast, false>>>);
    if (debug)
        return new MemoryInterface(&Memory::MemoryReadOverlay<&Memory::MemoryReadDebug>, &Memory::MemoryWriteOverlay<&Memory::MemoryWriteDebug>,
                                   &Memory::MemoryReadOverlayM1<&Memory::MemoryReadDebug>);
    return new MemoryInterface(&Memory::MemoryReadOverlay<&Memory::MemoryReadFast>, &Memory::MemoryWriteOverlay<&Memory::MemoryWriteFast>,
                               &Memory::MemoryReadOverlayM1<&Memory::MemoryReadFast>);
}

/// Implementation memory read method
/// Used from: Z80::FastMemIf
/// \param addr 16-bit address in Z80 memory space
/// \return Byte read from Z80 memory
uint8_t Memory::MemoryReadFast(uint16_t addr, [[maybe_unused]] bool isExecution)
{
    // Determine CPU bank (from address bits 14 and 15)
    uint8_t bank = (addr >> 14) & 0b0000'0011;
    uint16_t addressInBank = addr & 0b0011'1111'1111'1111;

    // Read byte from the correspondent memory bank mapped to global memory buffer
    uint8_t result = *(_bank_read[bank] + addressInBank);

    return result;
}

/// The debug read's bookkeeping after the byte is fetched: access tracking, TTD coverage and probe, read
/// breakpoints. physPage is the RAM page behind addr (kPhysPageNone for ROM). Shared with the derivatives that
/// map memory their own way (NextMemory)
__forceinline void Memory::ReadDebugEffectsInline(uint16_t addr, uint8_t result, bool isExecution,
                                                  ttd::PhysPage physPage, uint8_t flip)
{
    /// region <Memory access tracking>
    if (_memoryAccessTracker != nullptr)
    {
        uint16_t pc = _context->pCore->GetZ80()->m1_pc;
        if (isExecution)
        {
            _memoryAccessTracker->TrackMemoryExecute(addr, pc);
        }
        else
        {
            _memoryAccessTracker->TrackMemoryRead(addr, result, pc);
        }
    }
    /// endregion </Memory access tracking>

    // Per-frame read coverage for reverse search. Instruction fetches are
    // covered by the Execute path in the Z80 M1 cycle, so only data reads land
    // here. Reads have no journal, so this set is the only thing that lets a
    // reverse read-watchpoint skip frames rather than replay all of them.
    if (!isExecution && _context->ttdCoverageActive && _context->ttdCoverage != nullptr)
    {
        // TtdPageOfBank: a window on the fast RAM is keyed by that space's page (ROM shares one bucket)
        _context->ttdCoverage->Record(ttd::TTDCoverageKind::Read,
                                      ttd::MakeCoverageKey(physPage, static_cast<uint16_t>(addr ^ (flip << 13))));
    }

    // Phase 4 — access probe hot-path check for Read access type (§9.2).
    // Instruction fetches (isExecution=true) are handled by the Execute
    // probe in the Z80 M1 cycle, not here — so skip this check for those.
    if (!isExecution && _feature_ttd_enabled && _context->ttdProbe.IsArmed())
    {
        const uint16_t pc = _context->pCore ? _context->pCore->GetZ80()->m1_pc : 0;
        // Resolve the bank behind `addr` so a read watchpoint can be scoped to
        // one physical page. Reads used to report page 0 unconditionally, which
        // made every hit on a banked address indistinguishable.
        // A window on the fast RAM: that space's page and the offset in it
        const ttd::PhysPage readPhysPage = physPage;
        const uint16_t readAddr = ttd::SpaceOfPage(readPhysPage) == ttd::TTDMemorySpace::Ram ? addr : (addr & 0x3FFF);
        if (_context->ttdProbe.Matches(readAddr, ttd::TTDAccessType::Read, result, pc, readPhysPage, flip))
        {
            const auto& st = _context->emulatorState;
            // TTD time units (B4); 32-bit - a frame is longer than 65535 T-states
            const uint32_t tin = _context->pCore ? st.TtdTInFrame(_context->pCore->GetZ80()->t) : 0;
            const ttd::TTDTimePoint tp{st.frame_counter, tin};
            _context->ttdProbe.RecordHit(tp, readAddr, pc, result, readPhysPage,
                                          ttd::TTDAccessType::Read, flip);
        }
    }

    /// region <Read breakpoint logic>
    // Read taps armed on the read-tap interface still hear the debug path's reads (debug mode on for another reason)
    if ((_feature_breakpoints_enabled || _readTapDemand) && _context->pDebugManager != nullptr)
    {
        Emulator& emulator = *_context->pEmulator;
        BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();

        uint16_t breakpointID = brk.HandleMemoryRead(addr, result);
        if (breakpointID != BRK_INVALID)
        {
            // Pause and park, or during a direct run end it after this instruction
            emulator.OnBreakpointHit(breakpointID, addr, BreakpointHitKind::MemoryRead);
        }
    }
    /// endregion </Read breakpoint logic>
}

/// The out-of-line form for the derivatives (NextMemory)
void Memory::ReadDebugEffects(uint16_t addr, uint8_t result, bool isExecution, ttd::PhysPage physPage, uint8_t flip)
{
    ReadDebugEffectsInline(addr, result, isExecution, physPage, flip);
}

// Implementation memory read method
/// Used from: Z80::DbgMemIf
/// \param addr 16-bit address in Z80 memory space
/// \return Byte read from Z80 memory
uint8_t Memory::MemoryReadDebug(uint16_t addr, bool isExecution)
{
    /// region <MemoryReadFast functionality>

    // Determine CPU bank (from address bits 14 and 15)
    uint8_t bank = (addr >> 14) & 0b0000'0011;
    uint16_t addressInBank = addr & 0b0011'1111'1111'1111;

    // Read byte from  the correspondent memory bank mapped to global memory buffer
    uint8_t result = *(_bank_read[bank] + addressInBank);

    /// endregion </MemoryReadFast functionality>

    // Inlined: the call per debug read cost the classic machines 2-4 % of a debug frame
    // (docs/inprogress/2026-10-07-zx-next/ab-n2-n3c-2026-11-20.md)
    ReadDebugEffectsInline(addr, result, isExecution, TtdPageOfBank(static_cast<uint8_t>(addr >> 14)), 0);

    return result;
}

/// Implementation memory write method
/// Used from Z80::FastMemIf
/// \param addr 16-bit address in Z80 memory space
/// \param value 8-bit value to write into Z80 memory
void Memory::MemoryWriteFast(uint16_t addr, uint8_t value)
{
    // Determine CPU bank (from address bits 14 and 15)
    uint8_t bank = (addr >> 14) & 0b0000'0011;
    uint16_t addressInBank = addr & 0b0011'1111'1111'1111;

    // The hooks (breakpoint-taps §5): one byte, so the plain write pays one test
    if (_writeHooks) [[unlikely]]
    {
        // A screen on the event rule draws what it has not drawn yet first: RAM page 5 or 7 (page | 2 == 7)
        if (_videoWatch && (_bank_ram_page_cache[bank] | 2) == 7)
            _videoWatch->CatchUpToStepStart();
        *(_bank_write[bank] + addressInBank) = value;
        // A write tap: the write filter's bit, then the resolve (told after the store)
        if ((_writeHooks & kWriteHookTap) && _tapFilter->MemoryBit(BRK_KIND_WRITE, addr))
            MemoryWriteTapped(addr, value);
        return;
    }

    // Write byte to the correspondent memory bank cell
    *(_bank_write[bank] + addressInBank) = value;
}

/// A write the write filter marks, on the fast path: the taps there are told; a stopping breakpoint does not stop off
/// the debug path (it is counted only)
void Memory::MemoryWriteTapped(uint16_t addr, uint8_t value)
{
    if (_context->pDebugManager != nullptr)
        _context->pDebugManager->GetBreakpointsManager()->HandleTappedMemoryWrite(addr, value);
}

void Memory::SetWriteTapDemand(bool on, const BreakpointHotState* filter)
{
    _writeTapDemand = on && filter != nullptr;
    if (filter != nullptr)
        _tapFilter = filter;
    RefreshWriteHooks();
}

void Memory::RefreshWriteHooks()
{
    _writeHooks = static_cast<uint8_t>((_videoWatch != nullptr ? kWriteHookVideo : 0) |
                                       (_writeTapDemand ? kWriteHookTap : 0));
}

/// The debug write's bookkeeping after the byte is stored: memory tracking, TTD dirty page / journal / probe,
/// video flag, write breakpoints. physPage is the 16K RAM page behind addr (kPhysPageNone for ROM)
void Memory::WriteDebugEffects(uint16_t addr, uint8_t value, ttd::PhysPage physPage, uint8_t flip)
{
    // the 16K bank of the address and the offset in it (for the fast-RAM TTD branch below)
    const uint8_t bank = (addr >> 14) & 0b0000'0011;
    const uint16_t addressInBank = addr & 0b0011'1111'1111'1111;

    // Cache pCore pointer once — used by multiple features below.
    // Safe: pCore is set during Init() and never null during emulation.
    Core* const core = _context->pCore;

    // Track memory write if tracker is initialized
    if (_feature_memorytracking_enabled && _memoryAccessTracker != nullptr)
    {
        const uint16_t pc = core->GetZ80()->m1_pc;
        _memoryAccessTracker->TrackMemoryWrite(addr, value, pc);
    }

    // TTD hot path — single feature gate for all TTD logic.
    // Uses cached RAM page number to avoid expensive GetRAMPageForBank() call.
    // physPage is kPhysPageNone for ROM/Cache banks (no TTD tracking needed).
    if (_feature_ttd_enabled && physPage != ttd::kPhysPageNone)
    {
        // Dirty-page tracking (parent TDD §6.2): single OR into bitmap
        if (_ttdDirtyTracker != nullptr)
        {
            _ttdDirtyTracker->MarkDirty(physPage);
        }

        // Write journal (parent TDD §9.3): record for reverse-watchpoint queries
        if (_context->ttdWriteSink != nullptr)
        {
            const uint16_t m1pc = core->GetZ80()->m1_pc;
            _context->ttdWriteSink->RecordMemoryWrite(addr, /*oldVal=*/0, value, m1pc, physPage, flip);
        }

        // Access probe (parent TDD §9.2): check armed watchpoint
        if (_context->ttdProbe.IsArmed())
        {
            const uint16_t pc = core->GetZ80()->m1_pc;
            if (_context->ttdProbe.Matches(addr, ttd::TTDAccessType::Write, value, pc, physPage, flip))
            {
                const auto& st = _context->emulatorState;
                // TTD time units (B4); 32-bit - a frame is longer than 65535 T-states
                const uint32_t tin = st.TtdTInFrame(core->GetZ80()->t);
                const ttd::TTDTimePoint t{st.frame_counter, tin};
                _context->ttdProbe.RecordHit(t, addr, pc, value, physPage, ttd::TTDAccessType::Write, flip);
            }
        }
    }
    else if (_feature_ttd_enabled && _bank_mode[bank] == BANK_CACHE) [[unlikely]]
    {
        // The fast RAM (the Sprinter's): its space's page and the offset (no RAM page to mark dirty: the engine
        // compares the fast RAM region at each capture)
        TtdNoteAccess(TtdPageOfBank(bank), addressInBank, value, true);
    }

    // Raise a flag that video memory was changed
    if (addr >= 0x4000 && addr <= 0x5B00)
    {
        _state->video_memory_changed = true;
    }

    /// region <Write breakpoint logic>
    // Write taps are checked here too while the debug path runs (the fast write's hook does not see these writes)
    if ((_feature_breakpoints_enabled || _writeTapDemand) && _context->pDebugManager != nullptr)
    {
        Emulator& emulator = *_context->pEmulator;
        BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();
        uint16_t breakpointID = brk.HandleMemoryWrite(addr, value);
        if (breakpointID != BRK_INVALID)
        {
            // Pause and park, or during a direct run end it after this instruction
            emulator.OnBreakpointHit(breakpointID, addr, BreakpointHitKind::MemoryWrite);
        }
    }
    /// endregion </Write breakpoint logic>
}

/// Implementation memory write method (debug path with TTD/breakpoint hooks).
/// Used from Z80::DbgMemIf. Optimized for hot-path performance:
///   - Cached RAM page lookup via _bank_ram_page_cache[] (avoids pointer arithmetic)
///   - Single TTD feature check guards all TTD-related logic
///   - pCore pointer cached once at entry
///
/// \param addr 16-bit address in Z80 memory space
/// \param value 8-bit value to write into Z80 memory
void Memory::MemoryWriteDebug(uint16_t addr, uint8_t value)
{
    /// region <MemoryWriteFast functionality>

    // Determine CPU bank (from address bits 14 and 15)
    const uint8_t bank = (addr >> 14) & 0b0000'0011;
    const uint16_t addressInBank = addr & 0b0011'1111'1111'1111;

    if (_videoWatch && (_bank_ram_page_cache[bank] | 2) == 7) [[unlikely]]
        _videoWatch->CatchUpToStepStart();

    // Write byte to the correspondent memory bank cell
    *(_bank_write[bank] + addressInBank) = value;

    /// endregion </MemoryWriteFast functionality>

    WriteDebugEffects(addr, value, _bank_ram_page_cache[bank]);
}

/// endregion /<Memory access implementation methods>

/// region <Initialization>

void Memory::Reset()
{
    // Set default banks mapping
    // Bank 0 [0000:3FFF] - ROM
    // Bank 1 [4000:7FFF] - RAM
    // Bank 2 [8000:BFFF] - RAM
    // Bank 3 [C000:FFFF] - RAM
    DefaultBanksFor48k();

    // Reset memory access counters
    if (_memoryAccessTracker)
    {
        _memoryAccessTracker->ResetCounters();
    }
}

void Memory::ClearModelRAM()
{
    uint32_t pages = _context->config.ramsize >> 4;  // KB -> 16 KB pages
    if (pages == 0 || pages > MAX_RAM_PAGES)
        pages = MAX_RAM_PAGES;
    std::memset(_ramBase, 0, static_cast<size_t>(pages) * PAGE_SIZE);
}

/// Fill RAM pages visible in 48K mode with random values
/// Only pages 5 (0x4000-0x7FFF) and 7 (0xC000-0xFFFF in 48K) are randomized.
/// Other pages (0,1,2,3,4,6) remain zeroed to allow empty page detection for snapshot saving.
void Memory::RandomizeMemoryContent()
{
    // Note: full memory randomization was used previously but since not visible
    // to the user, it was replaced with randomization of visible RAM pages only (screen 5 and shadow screen 7)
    // RandomizeMemoryBlock(RAMPageAddress(0), MAX_RAM_SIZE);

    // Page 5: Screen memory and lower RAM (0x4000-0x7FFF in Z80 space)
    RandomizeMemoryBlock(RAMPageAddress(5), PAGE_SIZE);
    
    // Page 7: Not typically visible in 48K but used for shadow screen in 128K
    // Randomize for consistency with visible memory behavior
    RandomizeMemoryBlock(RAMPageAddress(7), PAGE_SIZE);
}

/// Fill block of memory with specified size with random values
/// Note: It's assumed that buffer is 32 bit (4 bytes) aligned
/// \param buffer Buffer pointer
/// \param size Size in bytes
void Memory::RandomizeMemoryBlock(uint8_t* buffer, size_t size)
{
    if (buffer == nullptr || size == 0)
    {
        LOGWARNING("Memory::RandomizeMemoryBlock: unable to randomize non-existing block");
        return;
    }

    // 32 random bits per word on every platform: rand() gives 15 on Windows (RAND_MAX 32767),
    // which left two of every four bytes zero
    thread_local std::mt19937 generator{std::random_device{}()};

    // Use 32-bit blocks to fill faster
    uint32_t* buffer32bit = (uint32_t*)buffer;
    size_t size32bit = size / 4;

    for (uint32_t i = 0; i < size32bit; i++)
    {
        *(buffer32bit + i) = static_cast<uint32_t>(generator());
    }
}

void Memory::AllocateAndExportMemoryToMmap()
{
    // Check if shared memory feature is enabled at runtime
    if (!_feature_sharedmemory_enabled)
    {
        // Feature disabled - allocate regular heap memory
        _memory = AllocateZeroedRegion(_memorySize);  // zero-init: deterministic power-on RAM
        MLOGDEBUG("Memory allocated using heap (sharedmemory feature disabled)");
        return;
    }

    // Shared memory feature is enabled - export memory via mmap/shared memory
    // If we already have a mapped memory, clean it up first
    if (_memory != nullptr)
    {
        UnmapMemory();
    }

    // Generate unique shared memory name using emulator instance ID
    // This supports multiple emulator instances in the same process
    std::string instanceId;
    if (_context && _context->pEmulator)
    {
        instanceId = _context->pEmulator->GetUUID();
        // Truncate UUID to last 12 characters for readability (still unique within process)
        if (instanceId.length() > 12)
        {
            instanceId = instanceId.substr(instanceId.length() - 12);
        }
    }
    else
    {
        // Fallback to PID if emulator not available (shouldn't happen in normal use)
        instanceId = std::to_string(platform::CurrentProcessId());
    }

#ifdef _WIN32
    // Windows implementation using named shared memory
    std::string shmName = "Local\\zxspectrum_memory-" + instanceId;

    // Clean up any existing mapping with the same name
    if (_mappedMemoryHandle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(_mappedMemoryHandle);
        _mappedMemoryHandle = INVALID_HANDLE_VALUE;
    }

    // Create a file mapping object with a unique name
    _mappedMemoryHandle = CreateFileMappingA(INVALID_HANDLE_VALUE,         // Use the paging file
                                             NULL,                         // Default security
                                             PAGE_READWRITE | SEC_COMMIT,  // Read/write access and commit all pages
                                             (DWORD)(_memorySize >> 32),   // High-order DWORD of size
                                             (DWORD)(_memorySize & 0xFFFFFFFF),  // Low-order DWORD of size
                                             shmName.c_str()                     // Name of mapping object
    );

    if (_mappedMemoryHandle == NULL)
    {
        DWORD error = GetLastError();
        LOGERROR("Failed to create file mapping object (Error %lu), falling back to heap allocation", error);
        _mappedMemoryHandle = INVALID_HANDLE_VALUE;
        _memory = AllocateZeroedRegion(_memorySize);  // zero-init: deterministic power-on RAM
        return;
    }

    // Map the view of the file mapping into the address space
    _memory = (uint8_t*)MapViewOfFile(_mappedMemoryHandle,  // Handle to map object
                                      FILE_MAP_ALL_ACCESS,  // Read/write permission
                                      0,                    // High-order DWORD of offset
                                      0,                    // Low-order DWORD of offset
                                      _memorySize           // Number of bytes to map
    );

    if (_memory == NULL)
    {
        DWORD error = GetLastError();
        LOGERROR("Failed to map view of file (Error %lu), falling back to heap allocation", error);
        CloseHandle(_mappedMemoryHandle);
        _mappedMemoryHandle = INVALID_HANDLE_VALUE;
        _memory = AllocateZeroedRegion(_memorySize);  // zero-init: deterministic power-on RAM
        return;
    }

    // Store the name for reference
    _mappedMemoryFilepath = shmName;
    LOGINFO("Memory mapped successfully using shared memory: %s (%zu bytes)", shmName.c_str(), _memorySize);

#else
    // Unix/Linux/macOS implementation using POSIX shared memory
    std::string shmName = "/zxspectrum_memory-" + instanceId;

    // Try to clean up any existing shared memory with this name
    shm_unlink(shmName.c_str());

    // Create a new shared memory object
    _mappedMemoryFd = shm_open(shmName.c_str(), O_CREAT | O_RDWR, 0666);
    if (_mappedMemoryFd == -1)
    {
        LOGERROR("Failed to create shared memory object: %s (errno=%d), falling back to heap allocation",
                 strerror(errno), errno);
        _memory = AllocateZeroedRegion(_memorySize);  // zero-init: deterministic power-on RAM
        return;
    }

    // Set the size of the shared memory object
    if (ftruncate(_mappedMemoryFd, _memorySize) == -1)
    {
        LOGERROR("Failed to set size of shared memory object: %s, falling back to heap allocation", strerror(errno));
        close(_mappedMemoryFd);
        shm_unlink(shmName.c_str());
        _mappedMemoryFd = -1;
        _memory = AllocateZeroedRegion(_memorySize);  // zero-init: deterministic power-on RAM
        return;
    }

    // Map the shared memory object into memory
    _memory = (uint8_t*)mmap(NULL,  // Let the kernel choose the address
                             _memorySize, PROT_READ | PROT_WRITE, MAP_SHARED, _mappedMemoryFd, 0);

    if (_memory == MAP_FAILED)
    {
        LOGERROR("Failed to map shared memory: %s (errno=%d), falling back to heap allocation", strerror(errno), errno);
        close(_mappedMemoryFd);
        shm_unlink(shmName.c_str());
        _mappedMemoryFd = -1;
        _memory = AllocateZeroedRegion(_memorySize);  // zero-init: deterministic power-on RAM
        return;
    }

    // Store the name for later cleanup
    _mappedMemoryFilepath = shmName;
    LOGINFO("Memory mapped successfully using shared memory: %s", shmName.c_str());
#endif  // _WIN32

    LOGINFO("Memory mapped successfully. External tools can now access ZX-Spectrum memory in real-time.");
}

/// Unmap a shared memory view (the handle may be closed already: the view outlives it)
static void UnmapView(uint8_t* view, [[maybe_unused]] size_t size)
{
#ifdef _WIN32
    if (!UnmapViewOfFile(view))
    {
        DWORD error = GetLastError();
        LOGWARNING("Failed to unmap view of file (Error %lu)", error);
    }
#else
    if (munmap(view, size) == -1)
    {
        LOGWARNING("Failed to unmap shared memory: %s", strerror(errno));
    }
#endif  // _WIN32
}

void Memory::UnmapMemory()
{
    // Check if we're using shared memory mapping (indicated by non-empty filepath)
    if (!_mappedMemoryFilepath.empty())
    {
        // Shared memory is in use - clean it up
        if (_memory != nullptr)
        {
            UnmapView(_memory, _memorySize);
            _memory = nullptr;
        }

        CloseSharedMemory();
    }
    else
    {
        // Private (not shared) memory - see AllocateZeroedRegion
        if (_memory)
        {
            FreeZeroedRegion(_memory, _memorySize);
            _memory = nullptr;
        }
    }
}

void Memory::CloseSharedMemory()
{
    if (_mappedMemoryFilepath.empty())
        return;

#ifdef _WIN32
    if (_mappedMemoryHandle != INVALID_HANDLE_VALUE)
    {
        if (!CloseHandle(_mappedMemoryHandle))
        {
            DWORD error = GetLastError();
            LOGWARNING("Failed to close shared memory handle (Error %lu)", error);
        }
        _mappedMemoryHandle = INVALID_HANDLE_VALUE;
    }
#else
    if (_mappedMemoryFd != -1)
    {
        close(_mappedMemoryFd);
        _mappedMemoryFd = -1;
    }

    shm_unlink(_mappedMemoryFilepath.c_str());
#endif  // _WIN32
    _mappedMemoryFilepath.clear();
}

void Memory::RetireMemory(uint8_t* memory, bool mapped)
{
    ReleaseRetiredMemory();
    _retiredMemory = memory;
    _retiredMemoryMapped = mapped;
}

void Memory::ReleaseRetiredMemory()
{
    if (_retiredMemory == nullptr)
        return;

    if (_retiredMemoryMapped)
        UnmapView(_retiredMemory, _memorySize);
    else
        FreeZeroedRegion(_retiredMemory, _memorySize);
    _retiredMemory = nullptr;
    _retiredMemoryMapped = false;
}

// Sync shared memory for external viewers
// For POSIX shm_open based shared memory, we use a memory barrier
// to ensure writes are visible to other processes (msync is for disk persistence)
void Memory::SyncToDisk()
{
    // Only sync if shared memory is in use
    if (_mappedMemoryFilepath.empty() || !_memory)
    {
        return;
    }

#ifndef _WIN32
    // Use a full memory barrier to ensure all writes are visible
    // This is more appropriate for shm_open-based shared memory than msync
    __sync_synchronize();
    
    // Also use msync with MS_INVALIDATE to force cache coherence
    msync(_memory, _memorySize, MS_SYNC | MS_INVALIDATE);
#else
    if (_mappedMemoryHandle != INVALID_HANDLE_VALUE)
    {
        if (FlushViewOfFile(_memory, _memorySize) == 0)
        {
            LOGWARNING("Windows: FlushViewOfFile failed: " + std::to_string(GetLastError()));
        }
    }
#endif
}

/// @brief Migrate all cached pointers after memory base address changes.
/// 
/// This method is called during heap↔shared memory transitions when the SharedMemory
/// feature is toggled at runtime. When switching between regular heap allocation and
/// POSIX/Windows shared memory (for external tools like Screen Viewer), the entire
/// memory buffer is reallocated at a different address.
/// 
/// Calculates the offset between old and new base addresses, then applies
/// this offset to all cached pointers that reference the memory region.
/// 
/// @param oldBase The previous memory base address (heap or shared memory)
/// @param newBase The new memory base address (shared memory or heap)
void Memory::MigratePointersAfterReallocation(uint8_t* oldBase, uint8_t* newBase)
{
    // Calculate pointer offset: how much each pointer needs to shift
    // This preserves relative positioning within the memory region
    ptrdiff_t offset = newBase - oldBase;

    // Step 1: Update derived base addresses
    // These are the fundamental region pointers that other calculations depend on
    _ramBase = newBase;                                           // RAM pages start at base
    _cacheBase = newBase + MAX_RAM_PAGES * PAGE_SIZE;             // Cache follows RAM
    _miscBase = _cacheBase + MAX_CACHE_PAGES * PAGE_SIZE;         // Misc follows cache
    _romBase = _miscBase + MAX_MISC_PAGES * PAGE_SIZE;            // ROM follows misc

    // Step 2: Update Z80 bank pointers
    // These are the hot-path pointers used by Z80::DirectRead/DirectWrite
    // Stale pointers here cause reads/writes to freed memory!
    for (int i = 0; i < 4; i++)
    {
        if (_bank_read[i] != nullptr)
            _bank_read[i] += offset;     // Bank read pointer for Z80 address space window i
        if (_bank_write[i] != nullptr)
            _bank_write[i] += offset;    // Bank write pointer for Z80 address space window i
    }

    // Step 3: Update ROM base pointers
    // These shortcuts point to specific ROM pages used by SetROMPage()
    if (base_sos_rom != nullptr) base_sos_rom += offset;   // SOS 48K ROM
    if (base_dos_rom != nullptr) base_dos_rom += offset;   // TR-DOS ROM
    if (base_128_rom != nullptr) base_128_rom += offset;   // 128K ROM
    if (base_sys_rom != nullptr) base_sys_rom += offset;   // System/service ROM

    // Step 4: Notify dependent subsystems to refresh their cached pointers
    // Screen caches _activeScreenMemoryOffset for rendering performance
    if (_context->pScreen)
    {
        _context->pScreen->RefreshMemoryPointers();
    }
}

/// endregion </Initialization>

/// region <Runtime methods>

//
// Switch to certain ROM section RM_SOS | RM_128 | RM_DOS | RM_SYS
// Address space: [0x0000 - 0x3FFF]
bool Memory::IsDosAvailable() const
{
    if (base_dos_rom == nullptr)
        return false;
    return base_sys_rom != nullptr || _context->config.mem_model == MM_SPECTRUM48;
}

void Memory::SetROMMode(ROMModeEnum mode)
{
    EmulatorState& state = _context->emulatorState;
    const CONFIG& config = _context->config;

    if (mode == RM_NOCHANGE)
        return;

    // Validate the requested mode against the available ROMs (guards from the
    // original m_reset()): TR-DOS mode requires the DOS + service ROMs to be
    // loaded, the memory cache is not emulated
    const bool dosAvailable = IsDosAvailable();
    if (mode == RM_DOS && !(config.trdos_present && dosAvailable))
        mode = RM_SOS;
    if (mode == RM_CACHE)
        mode = RM_SOS;

    // No RAM/cache/SERVICE — except on Scorpion machines: p1FFD bits 0-2 are
    // plain OUT #1FFD latches (RAM at #0000 / Shadow Monitor / RS-232 line)
    // that a ROM-mode switch must not clobber. The #0000 priority chain in
    // ScorpionMemory::UpdateModelBanks() derives everything from the latches (design §3)
    if (!IsScorpionModel(config.mem_model))
        state.p1FFD &= ~7;
    state.pDFFD &= ~0x10;
    state.flags &= ~CF_CACHEON;

    // comp.aFF77 |= 0x100; // enable ATM memory

    switch (mode)
    {
        case RM_128:
            state.flags &= ~CF_TRDOS;
            state.p7FFD &= ~0x10;
            break;
        case RM_SOS:
            state.flags &= ~CF_TRDOS;
            state.p7FFD |= 0x10;

            if (config.mem_model == MM_PLUS3 || config.mem_model == MM_PLUS2A)
            {
                state.p7FFD |= 0x20;  // Disable paging
                state.p1FFD |= 0x04;  // ROM 3 (48 BASIC): the ROM number's high bit is in #1FFD
            }
            break;
        case RM_SYS:
            state.flags |= CF_TRDOS;
            state.p7FFD &= ~0x10;
            break;
        case RM_DOS:
            state.flags |= CF_TRDOS;
            state.p7FFD |= 0x10;

            if (config.mem_model == MM_ATM710 || config.mem_model == MM_ATM3)
                state.p7FFD &= ~0x10;
            break;
        default:
            break;
    }

    UpdateZ80Banks();
}

/// input: ports 7FFD,1FFD,DFFD,FFF7,FF77,EFF7, flags CF_TRDOS,CF_CACHEON
void Memory::UpdateZ80Banks()
{
    EmulatorState& state = _context->emulatorState;
    const CONFIG& config = _context->config;

    // A debugger-forced window 1/2 has no latch behind it. Models whose decoder
    // re-derives these windows overwrite it below (the page changes, the force is
    // gone); on models that leave them alone the force stays in effect.
    struct ForcedWindowGuard
    {
        Memory& m;
        ttd::PhysPage before[3];
        explicit ForcedWindowGuard(Memory& mem) : m(mem)
        {
            before[1] = m._bank_ram_page_cache[1];
            before[2] = m._bank_ram_page_cache[2];
        }
        ~ForcedWindowGuard()
        {
            for (int b = 1; b <= 2; ++b)
                if (m._bank_ram_page_cache[b] != before[b] || m._bank_mode[b] != BANK_RAM)
                    m._debugger_bank_forced[b] = false;
        }
    } forcedWindowGuard(*this);

    // Model derivatives may own the whole latch-to-bank translation
    // (ScorpionMemory does for MM_SCORP / MM_PROFSCORP); a true return skips
    // the generic body below and keeps every base model byte-identical
    // (design §3)
    if (UpdateModelBanks())
        return;

    // TR-DOS session machinery requires the DOS ROM and (with a #7FFD) the service ROM
    // (models without them can never enter a TR-DOS session)
    const bool dosAvailable = IsDosAvailable();
    // The 48K has no #7FFD: its only ROM is the 48K BASIC one, so it always counts as selected
    // (a snapshot may leave p7FFD at 0 there)
    const bool sosSelected = (state.p7FFD & 0x10) || config.mem_model == MM_SPECTRUM48;

    // Recalculate TR-DOS session flags on every bank update (port of the original
    // UnrealSpeccy set_banks()): CF_TRDOS itself is preserved, the derived session
    // flags are re-derived below from the current CF_TRDOS / p7FFD state
    state.flags &= ~(CF_DOSPORTS | CF_Z80FBUS | CF_LEAVEDOSRAM | CF_LEAVEDOSADR | CF_SETDOSROM);

    const bool decoderOwnsMemoryManager = config.mem_model == MM_ATM450 || config.mem_model == MM_ATM710 ||
                                          config.mem_model == MM_ATM3 || config.mem_model == MM_PLUS3 ||
                                          config.mem_model == MM_PLUS2A;
    if (decoderOwnsMemoryManager)
    {
        // ATM models own their memory manager: the bank computation runs in the
        // port decoder (port of the original set_banks() MM_ATM450 / MM_ATM710 / MM_ATM3
        // branch; the +2A/+3 decoder maps its four ROMs and all-RAM modes from
        // #7FFD and #1FFD the same way)
        // branch). The session-flags tail below still applies to every model.
        if (_context->pPortDecoder)
            _context->pPortDecoder->UpdateModelMemoryBanks();
    }
    else if ((state.flags & CF_TRDOS) && dosAvailable)
    {
        if (sosSelected)
        {
            SetROMDOS();
        }
        else
        {
            SetROMSystem();
        }
    }
    else
    {
        if (sosSelected)
        {
            SetROM48k();
        }
        else
        {
            SetROM128k();
        }
    }

    if (!decoderOwnsMemoryManager && _context->pPortDecoder)
    {
        // ROM slot chosen above; the RAM windows come from the model's latches,
        // derived by its decoder: #7FFD on 128K/Pentagon (+#EFF7 on Pentagon
        // 1024), #7FFD/#DFFD plus WOROM and CPM (CF_DOSPORTS) on Profi (port of
        // the UnrealSpeccy set_banks() cases). Without it a rebuild after a
        // restore that bypassed the port write (TTD, snapshots) left #C000 on
        // whatever page the previous state had mapped.
        _context->pPortDecoder->UpdateModelMemoryBanks();
    }

    unsigned char dosflags = CF_LEAVEDOSRAM;
    // The Beta 128 on a 48K pages TR-DOS out on an M1 at #4000 and above, as the Pentagon (its ROM select
    // flip-flop resets on A14 | A15 during M1)
    if (config.mem_model == MM_PENTAGON || IsProfiModel(config.mem_model) || config.mem_model == MM_SPECTRUM48)
        dosflags = CF_LEAVEDOSADR;

    if ((state.flags & CF_TRDOS) && dosAvailable)
    {
        // TR-DOS session active: FDC ports on the bus; session closes per model
        // semantics (PC leaves ROM area / execution from RAM)
        state.flags |= dosflags | CF_DOSPORTS;
    }
    else if (sosSelected && config.trdos_present && dosAvailable)
    {
        // 48K ROM slot selected with Beta128 attached: the DOS ROM will be paged in
        // automatically once execution reaches $3Dxx (armed in Z80Step).
        // Skipped for RAM-bank0 models with LEAVEDOSRAM semantics while bank0 is RAM
        // (matches the original set_banks() guard)
        if (!((dosflags & CF_LEAVEDOSRAM) && _bank_mode[0] == MemoryBankModeEnum::BANK_RAM))
            state.flags |= CF_SETDOSROM;
    }

    // TODO: implement support for extended ports and cache
}

/// RAM bank mask derived from the configured RAM size (KB): 256 KB → 0x0F,
/// 1024 KB → 0x3F. config.ramsize is in kilobytes (platform.h RAM_256 = 256);
/// a byte-based >>14 shift would compute 0 pages and underflow the mask to
/// 0xFF, unmasking every bank bit (design §3)
uint8_t Memory::GetRamMask() const
{
    uint32_t pages = _context->config.ramsize >> 4;  // KB -> 16 KB pages
    if (pages == 0 || pages > MAX_RAM_PAGES)
        pages = MAX_RAM_PAGES;

    return static_cast<uint8_t>(pages - 1);
}

/// Set ROM page
/// Address space: [0x0000 - 0x3FFF]
/// \param page ROM page number
void Memory::SetROMPage(uint16_t page, bool updatePorts)
{
    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_ROM;
    /// endregion </Override submodule>

    /// region <Sanity check>
    // A ROM page past MAX_ROM_PAGES has no host address: bank 0 would read through a null pointer
    if (page == MEMORY_UNMAPPABLE || page >= MAX_ROM_PAGES)
    {
        std::string message = StringHelper::Format(
            "Memory::SetROMPage - Invalid bank: %04X provided. MAX_ROM_PAGES: %04X", page, MAX_ROM_PAGES);
        throw std::logic_error(message);
    }
    /// endregion </Sanity check>

    // Track previous page for change notification
    uint16_t prevPage = GetROMPage();

    // Set access pointers
    uint8_t* romBankHostAddress = ROMPageHostAddress(static_cast<uint8_t>(page));

    _bank_mode[0] = BANK_ROM;
    _bank_read[0] = romBankHostAddress;
    _bank_write[0] = _memory + TRASH_MEMORY_OFFSET;  // Redirect all ROM writes to special memory region
    _bank_ram_page_cache[0] = ttd::kPhysPageNone;  // Invalidate RAM cache for bank 0
    UpdateSlotContention(0);

    // Set property flags (_isPage0ROM48k, _isPage0ROM128k, _isPage0ROMDOS, _isPage0ROMService)
    SetROMPageFlags();

    // Update ports information if requested
    if (updatePorts)
        _context->pPortDecoder->SetROMPage(static_cast<uint8_t>(page));

    // Record ROM page switch for frame-end notification (zero overhead if HUD disabled)
    if (page != prevPage && _feature_hud_enabled)
    {
        _romSwitchTracker.recordSwitch(static_cast<uint8_t>(page));
    }

    /// region <Debug info>
    MLOGDEBUG("ROM page %d activated. pc: 0x%04X", page, _context->pCore->GetZ80()->pc);
    /// endregion </Debug info>
}

/// Map a ROM page to any of the four Z80 memory banks (ATM memory manager)
/// Writes to a ROM-mapped bank are redirected to the trash page
/// Address space: bank * [0x4000] .. bank * [0x4000] + 0x3FFF
/// \param bank Z80 memory bank (window) 0-3
/// \param page ROM page number
void Memory::SetROMPageToBank(uint8_t bank, uint16_t page)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_ROM;
    /// endregion </Override submodule>

    /// region <Sanity check>
    if (bank > 3 || page >= MAX_ROM_PAGES)
    {
        std::string message = StringHelper::Format(
            "Memory::SetROMPageToBank - Invalid bank/page: %d / %04X provided. MAX_ROM_PAGES: %04X", (int)bank, page, MAX_ROM_PAGES);
        throw std::logic_error(message);
    }
    /// endregion </Sanity check>

    _bank_mode[bank] = BANK_ROM;
    _bank_read[bank] = ROMPageHostAddress(static_cast<uint8_t>(page));
    _bank_write[bank] = _memory + TRASH_MEMORY_OFFSET;  // Redirect all ROM writes to special memory region
    // Not RAM any more. Left stale, time travel would journal the trash-page
    // writes as writes to the RAM page that was here before and file ROM
    // accesses under it.
    _bank_ram_page_cache[bank] = ttd::kPhysPageNone;
    UpdateSlotContention(bank);

    // Bank 0 ROM identity flags are consumed by the TR-DOS session logic
    if (bank == 0)
        SetROMPageFlags();
}

/// Keep the read mapping of a RAM bank and send its writes to the trash page (ZX-Evo `#xBF7`)
/// \param bank Z80 memory bank (window) 0-3
void Memory::SetBankWriteProtected(uint8_t bank)
{
    if (bank > 3)
        return;

    _bank_write[bank] = _memory + TRASH_MEMORY_OFFSET;
    // The writes no longer reach the page: left stale, time travel would journal them as writes to it
    _bank_ram_page_cache[bank] = ttd::kPhysPageNone;
}

/// Switch to specified RAM Bank in RAM Page 3
/// Address space: [0x0000 - 0x3FFF]
/// \param page Page number (in 16KiB pages)
void Memory::SetRAMPageToBank0(uint16_t page, [[maybe_unused]] bool updatePorts)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_RAM;
    /// endregion </Override submodule>

    /// region <Sanity check>
    if (page == MEMORY_UNMAPPABLE || page >= MAX_RAM_PAGES)
    {
        std::string message = StringHelper::Format(
            "Memory::SetRAMPageToBank0 - Invalid bank: %04X provided. MAX_RAM_PAGES: %04X", page, MAX_RAM_PAGES);
        throw std::logic_error(message);
    }
    /// endregion </Sanity check>

    _bank_mode[0] = BANK_RAM;
    _bank_write[0] = _bank_read[0] = RAMPageAddress(page);
    _bank_ram_page_cache[0] = page;  // validated < MAX_RAM_PAGES above
    UpdateSlotContention(0);
}

/// Switch to specified RAM Bank in RAM Page 1
/// Address space: [0x4000 - 0x7FFF]
/// \param page Page number (in 16KiB pages)
void Memory::SetRAMPageToBank1(uint16_t page)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_RAM;
    /// endregion </Override submodule>

    /// region <Sanity check>
    if (page == MEMORY_UNMAPPABLE || page >= MAX_RAM_PAGES)
    {
        std::string message = StringHelper::Format(
            "Memory::SetRAMPageToBank1 - Invalid bank: %04X provided. MAX_RAM_PAGES: %04X", page, MAX_RAM_PAGES);
        throw std::logic_error(message);
    }
    /// endregion </Sanity check>

    _bank_mode[1] = BANK_RAM;
    _bank_write[1] = _bank_read[1] = RAMPageAddress(page);
    _bank_ram_page_cache[1] = page;  // validated < MAX_RAM_PAGES above
    UpdateSlotContention(1);
}

/// Switch to specified RAM Bank in RAM Page 2
/// Address space: [0x8000 - 0xBFFF]
/// \param page Page number (in 16KiB pages)
void Memory::SetRAMPageToBank2(uint16_t page)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_RAM;
    /// endregion </Override submodule>

    /// region <Sanity check>
    if (page == MEMORY_UNMAPPABLE || page >= MAX_RAM_PAGES)
    {
        std::string message = StringHelper::Format(
            "Memory::SetRAMPageToBank2 - Invalid bank: %04X provided. MAX_RAM_PAGES: %04X", page, MAX_RAM_PAGES);
        throw std::logic_error(message);
    }
    /// endregion </Sanity check>

    _bank_mode[2] = BANK_RAM;
    _bank_write[2] = _bank_read[2] = RAMPageAddress(page);
    _bank_ram_page_cache[2] = page;  // validated < MAX_RAM_PAGES above
    UpdateSlotContention(2);
}

/// Switch to specified RAM Bank in RAM Page 3
/// Address space: [0xC000 - 0xFFFF]
/// \param page Page number (in 16KiB pages)
void Memory::SetRAMPageToBank3(uint16_t page, bool updatePorts)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_RAM;
    /// endregion </Override submodule>

    /// region <Sanity check>
    if (page == MEMORY_UNMAPPABLE || page >= MAX_RAM_PAGES)
    {
        std::string message = StringHelper::Format(
            "Memory::SetRAMPageToBank3 - Invalid bank: %04X provided. MAX_RAM_PAGES: %04X", page, MAX_RAM_PAGES);
        throw std::logic_error(message);
    }
    /// endregion </Sanity check>

    // Track previous page for change notification
    const ttd::PhysPage prevPage = _bank_ram_page_cache[3];

    _bank_mode[3] = BANK_RAM;
    _bank_write[3] = _bank_read[3] = RAMPageAddress(page);
    _bank_ram_page_cache[3] = page;  // validated < MAX_RAM_PAGES above

    UpdateSlotContention(3);

    if (updatePorts)
        _context->pPortDecoder->SetRAMPage(static_cast<uint8_t>(page));

    // Record RAM page switch for frame-end notification (zero overhead if HUD disabled)
    if (prevPage != ttd::kPhysPageNone && page != prevPage && _feature_hud_enabled)
    {
        _ramSwitchTracker.recordSwitch(static_cast<uint8_t>(page));
    }
}

void Memory::SetDebuggerRAMPageToBank(uint8_t bank, uint16_t page)
{
    if ((bank == 1 || bank == 2) && !_debugger_bank_forced[bank])
        _debugger_bank_base[bank] = GetRAMPageForBank(bank);
    switch (bank)
    {
        case 1: SetRAMPageToBank1(page); break;
        case 2: SetRAMPageToBank2(page); break;
        default: return;
    }
    _debugger_bank_forced[bank] = true;
}

void Memory::RevertDebuggerBankOverride(uint8_t bank)
{
    if ((bank != 1 && bank != 2) || !_debugger_bank_forced[bank])
        return;
    const uint16_t base = _debugger_bank_base[bank];
    _debugger_bank_forced[bank] = false;
    if (base < MAX_RAM_PAGES)
    {
        if (bank == 1)
            SetRAMPageToBank1(base);
        else
            SetRAMPageToBank2(base);
    }
}

uint16_t Memory::GetDebuggerBankOverride(uint8_t bank) const
{
    if ((bank != 1 && bank != 2) || !_debugger_bank_forced[bank] || _bank_mode[bank] != BANK_RAM)
        return MEMORY_UNMAPPABLE;
    return _bank_ram_page_cache[bank];
}

bool Memory::IsBank0ROM()
{
    return _bank_mode[0] == BANK_ROM;
}

uint16_t Memory::GetROMPage()
{
    return GetROMPageFromAddress(_bank_read[0]);
}

/// The RAM page a RAM bank maps. The cache holds kPhysPageNone for a write-protected bank (its writes are not
/// the page's), so the page comes from the read pointer then
uint16_t Memory::MappedRAMPage(uint8_t bank)
{
    const ttd::PhysPage cached = _bank_ram_page_cache[bank];
    return cached != ttd::kPhysPageNone ? cached : GetRAMPageFromAddress(_bank_read[bank]);
}

uint16_t Memory::GetRAMPageForBank0()
{
    // Use cache if bank mode is RAM (cache is kPhysPageNone for ROM)
    return _bank_mode[0] == BANK_RAM ? MappedRAMPage(0) : MEMORY_UNMAPPABLE;
}

uint16_t Memory::GetRAMPageForBank1()
{
    return _bank_mode[1] == BANK_RAM ? MappedRAMPage(1) : MEMORY_UNMAPPABLE;
}

uint16_t Memory::GetRAMPageForBank2()
{
    return _bank_mode[2] == BANK_RAM ? MappedRAMPage(2) : MEMORY_UNMAPPABLE;
}

uint16_t Memory::GetRAMPageForBank3()
{
    return _bank_mode[3] == BANK_RAM ? MappedRAMPage(3) : MEMORY_UNMAPPABLE;
}

///
/// \param bank Z80 bank [0:3]
/// \return
uint16_t Memory::GetROMPageForBank(uint8_t bank)
{
    uint16_t result = MEMORY_UNMAPPABLE;
    bank = bank & 0b0000'0011;

    if (_bank_mode[bank] == BANK_ROM)
    {
        result = GetROMPageFromAddress(_bank_read[bank]);
    }

    return result;
}

///
/// \param bank Z80 bank [0:3]
/// \return RAM page number or MEMORY_UNMAPPABLE if bank is not RAM
uint16_t Memory::GetRAMPageForBank(uint8_t bank)
{
    bank = bank & 0b0000'0011;

    // Use cache (kPhysPageNone = not RAM); return MEMORY_UNMAPPABLE if bank is ROM
    if (_bank_mode[bank] == BANK_RAM)
    {
        return MappedRAMPage(bank);
    }
    return MEMORY_UNMAPPABLE;
}

/// Returns absolute page number without distinction to RAM/Cache/Misc/ROM - since they all located in the same block
/// \param bank Z80 bank [0:3]
/// \return
uint16_t Memory::GetPageForBank(uint8_t bank)
{
    uint16_t result = MEMORY_UNMAPPABLE;
    bank = bank & 0b0000'0011;

    uint8_t* bankPageAddress = _bank_read[bank];
    if (bankPageAddress && bankPageAddress >= _memory)
    {
        size_t page = (bankPageAddress - _memory) / PAGE_SIZE;
        if (page < MAX_PAGES)
        {
            result = static_cast<uint16_t>(page);
        }
#ifdef _DEBUG
        else
        {
            std::string message =
                StringHelper::Format("Memory::GetPageForBank - invalid page %04X detected for bank: %d", page, bank);
            throw std::logic_error(message);
        }
#endif
    }
#ifdef _DEBUG
    else
    {
        std::string message =
            StringHelper::Format("Memory::GetPageForBank - invalid bankPageAddress=%X detected for bank:%d. _memory=%X",
                                 bankPageAddress, bank, _memory);
        throw std::logic_error(message);
    }

    if (result == MEMORY_UNMAPPABLE)
    {
        std::string message = StringHelper::Format("Memory::GetPageForBank - unable to get page for bank:%d", bank);
        throw std::logic_error(message);
    }
#endif

    return result;
}

/// endregion </Runtime methods>

/// region  <Address helper methods>

uint8_t Memory::GetZ80BankFromAddress(uint16_t address)
{
    uint8_t bank = (address >> 14) & 0b0000'0000'0000'0011;

    return bank;
}

/// Up to MAX_RAM_PAGES 256 pages
/// \param page
/// \return
uint8_t* Memory::RAMPageAddress(uint16_t page)
{
    uint8_t* result = nullptr;

    if (page < MAX_RAM_PAGES)
    {
        result = _ramBase + (PAGE_SIZE * page);
    }

    return result;
}

/// Up to MAX_ROM_PAGES pages (2 MB since the ProfROM quadrant expansion)
/// \param page
/// \return
uint8_t* Memory::ROMPageHostAddress(uint8_t page)
{
    uint8_t* result = nullptr;

    if (page < MAX_ROM_PAGES)
    {
        result = _romBase + (PAGE_SIZE * page);
    }

    return result;
}

/// Returns RAM page number (16KiB page size) for the specified host address if mapping is available
/// \param hostAddress Host address
/// \return RAM page number relative to RAMBase() or MEMORY_UNMAPPABLE =0xFF if address is outside emulated RAM space
uint16_t Memory::GetRAMPageFromAddress(uint8_t* hostAddress)
{
    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_RAM;
    /// endregion </Override submodule>

    uint16_t result = MEMORY_UNMAPPABLE;

    if (hostAddress >= RAMBase() && hostAddress < RAMBase() + MAX_RAM_PAGES * PAGE_SIZE)
    {
        result = static_cast<uint16_t>((hostAddress - RAMBase()) / PAGE_SIZE);
    }
    else
    {
        MLOGWARNING("Memory::GetRAMPageFromAddress - unable to map 0x%08x to any RAM page:0x%08x-0x%08x", hostAddress,
                    RAMBase(), RAMBase() + MAX_RAM_PAGES * PAGE_SIZE - 1);
    }

    return result;
}

/// Returns ROM page number (16KiB page size) for the specified host address if mapping is available
/// \param hostAddress Host address
/// \return ROM page number relative to ROMBase() or MEMORY_UNMAPPABLE =0xFF if address is outside emulated RAM space
uint16_t Memory::GetROMPageFromAddress(uint8_t* hostAddress)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_ROM;
    /// endregion </Override submodule>

    uint16_t result = MEMORY_UNMAPPABLE;
    uint8_t* romBase = ROMBase();

#ifndef NDEBUG
    if (hostAddress >= romBase && hostAddress < romBase + MAX_ROM_PAGES * PAGE_SIZE)
    {
        result = (hostAddress - romBase) / PAGE_SIZE;
    }
    else
    {
        MLOGWARNING("Memory::GetRAMPageFromAddress - unable to map 0x%08x to any RAM page:0x%08x-0x%08x", hostAddress,
                    ROMBase(), ROMBase() + MAX_ROM_PAGES * PAGE_SIZE - 1);
    }
#else
    result = static_cast<uint16_t>((hostAddress - romBase) / PAGE_SIZE);
#endif

    return result;
}

/// Get offset in physical memory area for Z80 address
/// \param address Z80 space adress
/// \return Offset in '_memory' array
size_t Memory::GetPhysicalOffsetForZ80Address(uint16_t address)
{
    uint8_t* physicalAddress = MapZ80AddressToPhysicalAddress(address);

    size_t result = physicalAddress - _memory;

    return result;
}

/// Get offset in physical memory area for Z80 bank start address
/// \param bank Z80 bank index [0:3]
/// \return Offset in '_memory' array
size_t Memory::GetPhysicalOffsetForZ80Bank(uint8_t bank)
{
    bank = bank & 0b0000'0011;

    size_t result = GetPhysicalOffsetForZ80Address(bank * 0x4000);

    return result;
}

uint8_t* Memory::GetPhysicalAddressForZ80Page(uint8_t bank)
{
    uint8_t* result = RAMBase() + GetPhysicalOffsetForZ80Bank(bank);

    return result;
}

/// Returns pointer in Host memory for the address in Z80 space mapped to current bank configuration
/// \param address Z80 space address
/// \return Pointer to Host memory mapped
uint8_t* Memory::MapZ80AddressToPhysicalAddress(uint16_t address)
{
    uint8_t bank = (address >> 14) & 0b0000'0000'0000'0011;
    uint16_t addressInBank = address & 0b0011'1111'1111'1111;

    uint8_t* result = _bank_read[bank] + addressInBank;

    return result;
}

/// Returns MemoryPageDescriptor filled with information about memory page corresponding to specified Z80 address
/// \param address Z80 space address
/// \return memory page descriptor
MemoryPageDescriptor Memory::MapZ80AddressToPhysicalPage(uint16_t address)
{
    const uint8_t bank = (address >> 14) & 0b0000'0000'0000'0011;
    MemoryPageDescriptor result;
    if (_bank_read[bank])
        result = DescribeWindow(_bank_mode[bank], static_cast<uint32_t>(_bank_read[bank] - _memory));
    result.addressInPage = address & 0b0011'1111'1111'1111;

    return result;
}

bool Memory::GetWindowMap(uint32_t offsets[4], uint8_t modes[4]) const
{
    if (_toolReadRedirect || PhysicalSlotShift() != 14)
        return false;
    for (uint8_t w = 0; w < 4; w++)
    {
        offsets[w] = static_cast<uint32_t>(_bank_read[w] - _memory);
        modes[w] = static_cast<uint8_t>(_bank_mode[w]);
    }
    return true;
}

MemoryPageDescriptor Memory::DescribeWindow(uint8_t mode, uint32_t offset)
{
    MemoryPageDescriptor result;
    uint8_t* read = _memory + offset;

    result.mode = static_cast<MemoryBankModeEnum>(mode);
    switch (result.mode)
    {
        case BANK_ROM:
            result.page = static_cast<uint8_t>(GetROMPageFromAddress(read));
            break;
        case BANK_RAM:
            result.page = static_cast<uint8_t>(GetRAMPageFromAddress(read));
            break;
        case BANK_CACHE:
        {
            // The Sprinter's fast RAM: page 0..MAX_CACHE_PAGES-1 counted from the cache base (a page-bound
            // breakpoint keys on it; left unset, it matched or missed at random)
            const ptrdiff_t cacheOffset = read - _cacheBase;
            const ptrdiff_t pageSize = static_cast<ptrdiff_t>(PAGE_SIZE);
            if (cacheOffset >= 0 && cacheOffset < static_cast<ptrdiff_t>(MAX_CACHE_PAGES) * pageSize)
                result.page = static_cast<uint8_t>(cacheOffset / pageSize);
            else
                result.mode = BANK_INVALID;
            break;
        }
        default:
            result.mode = BANK_INVALID;  // page stays 0xFF: matches no page-bound breakpoint
            break;
    }

    return result;
}

/// endregion </Address helper methods>

/// region <Debug methods>

void Memory::SetROM48k(bool updatePorts)
{
    // Same backstop as SetROMDOS: a model without this ROM role leaves base_sos_rom null,
    // and installing it would fault on the next read (CPU fetch or a debugger tool read)
    if (base_sos_rom == nullptr)
    {
        MLOGWARNING("Memory::SetROM48k - model has no such ROM; keeping the current ROM bank");
        return;
    }

    // Switch to 48k (SOS) ROM page
    _bank_mode[0] = BANK_ROM;
    _bank_read[0] = base_sos_rom;
    _bank_write[0] = _memory + TRASH_MEMORY_OFFSET;
    _bank_ram_page_cache[0] = ttd::kPhysPageNone;  // Invalidate RAM cache
    UpdateSlotContention(0);

    // Update ROM page identification flags
    SetROMPageFlags();

    // Update port decoder state if requested
    if (updatePorts && _context->pPortDecoder)
    {
        _context->pPortDecoder->SetROMPage(static_cast<uint8_t>(GetROMPageFromAddress(base_sos_rom)));
    }
}

void Memory::SetROM128k(bool updatePorts)
{
    // Same backstop as SetROMDOS: a model without this ROM role leaves base_128_rom null,
    // and installing it would fault on the next read (CPU fetch or a debugger tool read)
    if (base_128_rom == nullptr)
    {
        MLOGWARNING("Memory::SetROM128k - model has no such ROM; keeping the current ROM bank");
        return;
    }

    // Switch to 128k ROM page
    _bank_mode[0] = BANK_ROM;
    _bank_read[0] = base_128_rom;
    _bank_write[0] = _memory + TRASH_MEMORY_OFFSET;
    _bank_ram_page_cache[0] = ttd::kPhysPageNone;  // Invalidate RAM cache
    UpdateSlotContention(0);

    // Update ROM page identification flags
    SetROMPageFlags();

    // Update port decoder state if requested
    if (updatePorts && _context->pPortDecoder)
    {
        _context->pPortDecoder->SetROMPage(static_cast<uint8_t>(GetROMPageFromAddress(base_128_rom)));
    }
}

void Memory::SetROMDOS(bool updatePorts)
{
    // A model without a TR-DOS ROM (48K, plain 128K) leaves base_dos_rom null,
    // and installing it would fault on the next instruction fetch. The TR-DOS
    // session flags (CF_SETDOSROM et al.) already prevent this structurally by
    // only arming when a Beta128 is present; this is a backstop for any future
    // path that reaches here without that guarantee.
    if (base_dos_rom == nullptr)
    {
        MLOGWARNING("Memory::SetROMDOS — model has no TR-DOS ROM; keeping the current ROM bank");
        return;
    }

    // Switch to DOS ROM page
    _bank_mode[0] = BANK_ROM;
    _bank_read[0] = base_dos_rom;
    _bank_write[0] = _memory + TRASH_MEMORY_OFFSET;
    _bank_ram_page_cache[0] = ttd::kPhysPageNone;  // Invalidate RAM cache
    UpdateSlotContention(0);

    // Update ROM page identification flags
    SetROMPageFlags();

    // Update port decoder state if requested (like regular Z80 OUT to port 1FFD)
    if (updatePorts && _context->pPortDecoder)
    {
        _context->pPortDecoder->SetROMPage(static_cast<uint8_t>(GetROMPageFromAddress(base_dos_rom)));
    }
}

void Memory::SetROMSystem(bool updatePorts)
{
    // Same backstop as SetROMDOS: models without a service ROM leave
    // base_sys_rom null, and mapping it would fault on the next fetch.
    if (base_sys_rom == nullptr)
    {
        MLOGWARNING("Memory::SetROMSystem — model has no service ROM; keeping the current ROM bank");
        return;
    }

    // Switch to System ROM page
    _bank_mode[0] = BANK_ROM;
    _bank_read[0] = base_sys_rom;
    _bank_write[0] = _memory + TRASH_MEMORY_OFFSET;
    _bank_ram_page_cache[0] = ttd::kPhysPageNone;  // Invalidate RAM cache
    UpdateSlotContention(0);

    // Update ROM page identification flags
    SetROMPageFlags();

    // Update port decoder state if requested
    if (updatePorts && _context->pPortDecoder)
    {
        _context->pPortDecoder->SetROMPage(static_cast<uint8_t>(GetROMPageFromAddress(base_sys_rom)));
    }
}

/// endregion </Debug methods>

/// region <Service methods>

/// Load content from contentBuffer with length size to emulated memory starting specified address in Z80 space
/// Note: current active bank configuration will be used. No overflow after 0xFFFF address available
/// \param contentBuffer
/// \param size
/// \param z80address
void Memory::LoadContentToMemory(uint8_t* contentBuffer, size_t size, uint16_t z80address)
{
    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_RAM;
    /// endregion </Override submodule>

    if (contentBuffer == nullptr || size <= 0)
    {
        MLOGWARNING("Memory::LoadContentToMemory: Nothing to load");
        return;
    }

    // Fill Z80 memory only until 0xFFFF address, then stop
    uint16_t sizeAvailable = 0xFFFF - z80address;
    if (sizeAvailable > size)
        sizeAvailable = static_cast<uint16_t>(size);

    for (uint16_t addr = z80address; addr < z80address + sizeAvailable; addr++)
    {
    }
}

///
/// \param page - RAM page to populate with data
/// \param fromBuffer - source buffer address
/// \param bufferSize - source buffer size
/// Note: if source buffer size > 16k - only first 16k will be loaded
///       if source buffer size < 16k - all it's data will be copied to RAM page, remaining memory kept untouched
void Memory::LoadRAMPageData(uint8_t page, uint8_t* fromBuffer, size_t bufferSize)
{
    /// region <Override submodule>
    [[maybe_unused]]
    static const uint16_t _SUBMODULE = PlatformMemorySubmodulesEnum::SUBMODULE_MEM_RAM;
    /// endregion </Override submodule>

    if (fromBuffer != nullptr && bufferSize > 0)
    {
        if (bufferSize > PAGE_SIZE)
            bufferSize = PAGE_SIZE;

        uint8_t* pageAddress = RAMPageAddress(page);
        memcpy(pageAddress, fromBuffer, bufferSize);
    }
}

/// Set _isPage0ROM48k, _isPage0ROM128k, _isPage0ROMDOS, _isPage0ROMService flags accordingly
/// for current bank mapped to Page0
/// Contention cache of one slot (UlaContention::IsAddressContended reads it on every access): ROM is never
/// contended, a RAM page per the machine's rule (odd pages behind the 128K ULA, pages 4-7 behind the +2A/+3
/// gate array). Cold path: runs when a slot is mapped
void Memory::UpdateSlotContention(uint8_t slot)
{
    UlaContention* ula = _context ? _context->pUlaContention : nullptr;
    if (ula == nullptr || slot > 3)
        return;

    const bool ram = _bank_mode[slot] == BANK_RAM && _bank_ram_page_cache[slot] != ttd::kPhysPageNone;
    ula->SetSlotContended(slot, ram && ula->IsRamPageContended(static_cast<uint16_t>(_bank_ram_page_cache[slot])));
}

void Memory::RefreshSlotContention()
{
    for (uint8_t slot = 0; slot < 4; slot++)
        UpdateSlotContention(slot);
}

void Memory::SetROMPageFlags()
{
    // User lookup array
    static constexpr std::array<std::tuple<bool, bool, bool, bool>, 5> romFlagPatterns = {
        std::tuple(true, false, false, false),  // 48k
        std::tuple(false, true, false, false),  // 128k
        std::tuple(false, false, true, false),  // DOS
        std::tuple(false, false, false, true),  // Service
        std::tuple(false, false, false,
                   false)  // Everything else (RAM mapped to Page0, extended Scorpion rom bank, etc)
    };

    // Determine current Page0 bank host address
    uint8_t* romBankHostAddress = _bank_read[0];
    std::tuple<bool, bool, bool, bool> flags;

    if (romBankHostAddress == base_sos_rom)
    {
        flags = romFlagPatterns[0];
    }
    else if (romBankHostAddress == base_128_rom)
    {
        flags = romFlagPatterns[1];
    }
    else if (romBankHostAddress == base_dos_rom)
    {
        flags = romFlagPatterns[2];
    }
    else if (romBankHostAddress == base_sys_rom)
    {
        flags = romFlagPatterns[3];
    }
    else  // Everything else
    {
        flags = romFlagPatterns[4];
    }

    _isPage0ROM48k = std::get<0>(flags);
    _isPage0ROM128k = std::get<1>(flags);
    _isPage0ROMDOS = std::get<2>(flags);
    _isPge0ROMService = std::get<3>(flags);

    RecordROMPageSwitch();
}

/// @brief Record a ROM page change for the frame-end HUD notification
/// @details Called from SetROMPageFlags, which every ROM switch runs through
///          right after repointing bank 0 - SetROMPage, SetROM48k, SetROM128k,
///          SetROMDOS and SetROMSystem alike. Hooking the individual entry
///          points instead would miss runtime paging on the 128K family, which
///          reaches the ROM through SetROMMode -> UpdateZ80Banks -> SetROMxxx
///          and never calls SetROMPage at all (that one only runs at reset).
///          Self-deduplicating against the tracker's own current page, so the
///          paths that additionally round-trip through the port decoder back
///          into SetROMPage still count a switch once.
void Memory::RecordROMPageSwitch()
{
    // Zero overhead when HUD is disabled
    if (!_feature_hud_enabled)
        return;

    const uint16_t page = GetROMPage();
    if (page == MEMORY_UNMAPPABLE)
        return;

    if (static_cast<uint8_t>(page) != _romSwitchTracker.currentPage)
        _romSwitchTracker.recordSwitch(static_cast<uint8_t>(page));
}

/// endregion </Service methods>

/// region <Helper methods>

/// The mode of Z80 window `bank` [0:3]; BANK_INVALID for any other number
MemoryBankModeEnum Memory::GetMemoryBankMode(uint8_t bank)
{
    if (bank >= 4)
    {
        // assert("...") on a string literal never fires: the read went on past the four-entry array
        LOGERROR("Memory::GetMemoryBankMode() - Z80 memory bank can only be [0:3]. Found: %d", bank);
        return BANK_INVALID;
    }

    return _bank_mode[bank];
}

/// Read single byte from address mapped to Z80 address space
/// Note: Direct access method. Not shown in any traces, memory counters are not incremented
/// \param address - Z80 space address
/// \return 8-bit value from memory on specified address
/// Tools read guest memory live (debugger views, WebAPI, Lua/Python) while the CPU writes it: the worst case is the
/// byte one write older or newer, the pages live as long as the instance. TSan does not instrument it (UNREAL_NO_TSAN,
/// as LiveRead): such a read is no report and no wait on the symbolizer, and costs nothing in other builds (the function
/// is not inlined either way). The emulation thread's own reads through it (screen, ULA fetches) are unseen as well,
/// as the race_top entry it replaces left them
UNREAL_NO_TSAN uint8_t Memory::DirectReadFromZ80Memory(uint16_t address)
{
    uint8_t result = 0x00;

    // Address bits 14 and 15 contain bank number
    uint8_t bank = (address >> 14) & 0b0000'0000'0000'0011;
    address = address & 0b0011'1111'1111'1111;
    result = *(_bank_read[bank] + address);

    // A window that does not read as its mapped page (Sprinter graphics pages, ISA view,
    // loader fast RAM): the model says what the CPU would read, without side effects.
    // One flag test on a tool path; the emulated CPU never comes here
    if (_toolReadRedirect) [[unlikely]]
        result = ToolReadRedirect(static_cast<uint16_t>((bank << 14) | address), result);

    return result;
}

/// Write single byte by address mapped to Z80 address space
/// Note: Direct access method. Not shown in any traces, memory counters are not incremented
/// \param address - Z80 space address
/// \param value - Single byte value to be written by address
void Memory::ToolWriteToZ80Memory(uint16_t address, uint8_t value)
{
    if (_bank_mode[(address >> 14) & 0b11] == BANK_RAM)
        DirectWriteToZ80Memory(address, value);
    else
        MemoryWriteFast(address, value);  // ROM: the write lands where a CPU write would
}

void Memory::MarkRamPageEdited(uint16_t page)
{
    if (_feature_ttd_enabled && _ttdDirtyTracker != nullptr)
        _ttdDirtyTracker->MarkDirty(page);
}

void Memory::DirectWriteToZ80Memory(uint16_t address, uint8_t value)
{
    // A model whose windows are not the CPU's view (the Next's 8K slots) places the byte itself. One flag test on a
    // tool path; the emulated CPU never comes here
    if (_toolWriteRedirect && ToolWriteRedirect(address, value)) [[unlikely]]
        return;

    // Address bits 14 and 15 contain bank number
    uint8_t bank = (address >> 14) & 0b0000000000000011;
    address = address & 0b0011'1111'1111'1111;
    uint8_t* baseAddress = nullptr;

    if (_bank_mode[bank] == BANK_ROM || _bank_write[bank] == _memory + TRASH_MEMORY_OFFSET)
    {
        baseAddress = _bank_read[bank];  // Usually ROM is blocked from write so _bank_write[<bank>] pointer is set to
                                         // fake region. Use read address (a write-protected RAM bank is the same:
                                         // a tool's poke is not the CPU's write the protect is about)
    }
    else
    {
        baseAddress = _bank_write[bank];
    }

    // A cache of RAM in front of the CPU drops the entry of a byte the tool changed (as for a page the tool edits,
    // ToolEditEnds). One flag test on a tool path
    if (_toolWriteNotify && _bank_mode[bank] == BANK_RAM && *(baseAddress + address) != value) [[unlikely]]
    {
        *(baseAddress + address) = value;
        ToolWroteWindow(bank, address);
    }
    else
        *(baseAddress + address) = value;

    // TTD dirty-page tracking (parent TDD §6.2). Mirrors the hook in
    // MemoryWriteDebug. Callers of DirectWriteToZ80Memory (WebAPI
    // /memory/write, snapshot loader, Lua poke) historically bypassed the
    // dirty tracker, which silently dropped their writes from TTD
    // checkpoints — seeks to frames captured after such writes returned
    // the pre-write byte. The tracker is a single OR into a bitmap; cost
    // is one predictable branch (+ one OR when TTD is enabled).
    //
    // ROM is immutable within a session per TDD §6.3, so we only mark RAM.
    if (_feature_ttd_enabled && _ttdDirtyTracker != nullptr)
    {
        if (_bank_mode[bank] == BANK_RAM)
        {
            uint16_t absRamPage = GetRAMPageForBank(bank);
            _ttdDirtyTracker->MarkDirty(absRamPage);
        }
    }

    // Mirror the video-memory-changed flag set by MemoryWriteDebug so the
    // renderer knows a refresh may be needed.
    if (address >= 0x4000 && address <= 0x5B00 && bank >= 1)
    {
        _state->video_memory_changed = true;
    }
}

//
// Initialize according Spectrum 48K standard address space settings
//
void Memory::DefaultBanksFor48k()
{
    // Initialize according Spectrum 128K standard address space settings
    _bank_write[0] =
        _memory + TRASH_MEMORY_OFFSET;  // ROM is not writable - redirect such requests to unused memory bank
    // 48K (SOS) ROM for [0x0000 - 0x3FFF]. A model without that ROM role (the Sprinter: its
    // Spectrum ROMs live in RAM pages) has base_sos_rom == nullptr and gets ROM page 0: the
    // decoder maps the model's own layout right after, but a tool reading between the two
    // (the debugger on the UI thread during a WebAPI reset) must never meet a null window
    _bank_read[0] = base_sos_rom != nullptr ? base_sos_rom : ROMPageHostAddress(0);
    _bank_write[1] = _bank_read[1] = RAMPageAddress(5);  // Set Screen 1 (page 5) as default	for [0x4000 - 0x7FFF]
    _bank_write[2] = _bank_read[2] = RAMPageAddress(2);  // Set page 2 as default			for [0x8000 - 0xBFFF]
    _bank_write[3] = _bank_read[3] = RAMPageAddress(0);  // Set page 0 as default			for [0xC000 - 0xFFFF]

    _bank_mode[0] = MemoryBankModeEnum::BANK_ROM;  // Bank 0 is ROM [0x0000 - 0x3FFF]
    _bank_mode[1] = MemoryBankModeEnum::BANK_RAM;  // Bank 1 is RAM [0x4000 - 0x7FFF]
    _bank_mode[2] = MemoryBankModeEnum::BANK_RAM;  // Bank 2 is RAM [0x8000 - 0xBFFF]
    _bank_mode[3] = MemoryBankModeEnum::BANK_RAM;  // Bank 3 is RAM [0xC000 - 0xFFFF]

    // Keep the TTD page cache in step with the banks set above
    _bank_ram_page_cache[0] = ttd::kPhysPageNone;
    _bank_ram_page_cache[1] = 5;
    _bank_ram_page_cache[2] = 2;
    _bank_ram_page_cache[3] = 0;
    RefreshSlotContention();
}

/// endregion </Helper methods>

/// region <Debug methods>

/// Gets the bank name for a given Z80 address
/// @param address - Address in Z80 address space (0x0000-0xFFFF)
/// @return bank name string (e.g., "ROM 0", "RAM 5")
std::string Memory::GetBankNameForAddress(uint16_t address)
{
    // Determine which 16KB bank the address belongs to (0-3)
    uint8_t bank = address >> 14;  // Divide by 16384 (0x4000) to get bank number

    // Use the existing method to get the bank name
    return GetCurrentBankName(bank);
}

/// Gets the current bank name for a given bank index
/// @param bank - Bank index (0-3)
/// @return bank name string (e.g., "ROM 0", "RAM 5")
std::string Memory::GetCurrentBankName(uint8_t bank)
{
    if (bank > 3)
    {
        throw std::logic_error("ZX-Spectrum can only have 4 banks [0:3], 16KiB each");
    }

    return WindowName(static_cast<uint8_t>(_bank_mode[bank]), static_cast<uint32_t>(_bank_read[bank] - _memory));
}

std::string Memory::WindowName(uint8_t mode, uint32_t offset)
{
    std::string result = "<UNKNOWN>";
    uint8_t* read = _memory + offset;

    if (mode == BANK_ROM)
    {
        const uint16_t bankPage = GetROMPageFromAddress(read);
        if (bankPage != MEMORY_UNMAPPABLE)
        {
            result = StringHelper::Format("ROM %d", bankPage);
        }
    }
    else
    {
        const uint16_t bankPage = GetRAMPageFromAddress(read);
        if (bankPage != MEMORY_UNMAPPABLE)
        {
            result = StringHelper::Format("RAM %d", bankPage);
        }
    }

    return result;
}

/// Dumps memory bank information
/// @return string containing bank information for all four banks
std::string Memory::DumpMemoryBankInfo()
{
    std::string result;
    std::stringstream ss;

    for (uint8_t i = 0; i < 4; i++)
    {
        ss << StringHelper::Format("Bank%d: %s; ", i, GetCurrentBankName(i).c_str());
    }
    ss << std::endl;

    result = ss.str();

    return result;
}

/// Dumps all memory regions
/// @return string containing memory regions information
std::string Memory::DumpAllMemoryRegions()
{
    std::string result = "\n\nMemory regions:\n";
    result += StringHelper::Format("rambase:  0x%08x\n", _ramBase);
    result += StringHelper::Format("rombase:  0x%08x\n\n", _romBase);

    for (int i = 0; i < 4; i++)
    {
        result += StringHelper::Format("rompage%d: 0x%08x\n", i, ROMPageHostAddress(i));
    }

    result += "\n";

    for (int i = 0; i < 8; i++)
    {
        result += StringHelper::Format("rampage%d: 0x%08x\n", i, RAMPageAddress(i));
    }

    result += StringHelper::Format("\nNormal screen (Bank5): 0x%08x\n", RAMPageAddress(5));
    result += StringHelper::Format("Shadow screen (Bank7): 0x%08x\n", RAMPageAddress(7));

    result += "\n";

    return result;
}

/// endregion <Debug methods>

// Update feature cache (call when features change at runtime)
void Memory::UpdateFeatureCache()
{
    FeatureManager* fm = _context->pFeatureManager;
    if (fm)
    {
        bool debugMode = fm->isEnabled(Features::kDebugMode);
        _feature_memorytracking_enabled = debugMode && fm->isEnabled(Features::kMemoryTracking);
        // The taps' hold (FeatureManager::setTapDebugHold): their breakpoints are checked anyway; the breakpoints'
        // hold (setBreakpointDebugHold): a stopping breakpoint is checked while 'breakpoints' is on
        _feature_breakpoints_enabled =
            (fm->isEnabled(Features::kBreakpoints) && (debugMode || fm->breakpointDebugHold())) || fm->tapDebugHold();
        // A TTD replay observes accesses whatever the user's debug mode: it
        // engages the debug path for its own duration (EnterReplayMode)
        _feature_ttd_enabled = (debugMode && fm->isEnabled(Features::kTimeTravel)) || _context->ttdReplayActive;
        _feature_hud_enabled = fm->isEnabled(Features::kHud);

        // Handle sharedmemory feature - can be toggled at runtime
        bool sharedMemoryRequested = fm->isEnabled(Features::kSharedMemory);
        if (sharedMemoryRequested != _feature_sharedmemory_enabled)
        {
            // GLOBAL LOCK: Serialize all shared memory migrations across ALL emulators
            // This prevents race conditions when multiple emulators toggle shared memory simultaneously
            std::lock_guard<std::mutex> lock(s_sharedMemoryMigrationMutex);
            
            // Re-check after acquiring lock (another thread might have changed state)
            sharedMemoryRequested = fm->isEnabled(Features::kSharedMemory);
            if (sharedMemoryRequested == _feature_sharedmemory_enabled)
            {
                // State already changed by another thread while we waited for lock
                return;
            }
            
            // CRITICAL: the CPU held for the migration (Emulator::CpuHold, execution arbiter): the Z80 thread would
            // access stale bank pointers during the reallocation. A hold never broadcasts and leaves the pause as
            // it was. It does not stop the tool readers (UI refresh, WebAPI): the old buffer is retired, not
            // freed, so a read through an old bank pointer still lands in valid memory
            Emulator* emulator = _context->pEmulator;
            LOGDEBUG("Memory::UpdateFeatureCache - SharedMemory toggle: requested=%s, current=%s, emulator=%p",
                    sharedMemoryRequested ? "ON" : "OFF",
                    _feature_sharedmemory_enabled ? "ON" : "OFF",
                    (void*)emulator);
            std::optional<Emulator::CpuHold> hold;
            if (emulator)
                hold.emplace(*emulator, "shared memory migration");

            if (sharedMemoryRequested && !_feature_sharedmemory_enabled)
            {
                // Transition: OFF -> ON (enable shared memory)
                // If we have heap memory, need to migrate to shared memory
                if (_memory != nullptr && _mappedMemoryFilepath.empty())
                {
                    // Save current memory content
                    uint8_t* oldMemory = _memory;

                    // Set flag before allocation so AllocateAndExportMemoryToMmap uses shared memory
                    _feature_sharedmemory_enabled = true;

                    // Allocate new shared memory
                    _memory = nullptr;
                    AllocateAndExportMemoryToMmap();

                    if (_memory != nullptr && !_mappedMemoryFilepath.empty())
                    {
                        // Copy content from old heap to new shared memory
                        memcpy(_memory, oldMemory, _memorySize);
                        
                        // Flush shared memory to ensure external processes see the data immediately
#ifdef _WIN32
                        // Windows: FlushViewOfFile is the equivalent of msync
                        FlushViewOfFile(_memory, _memorySize);
#else
                        // POSIX (Linux, macOS): use msync
                        msync(_memory, _memorySize, MS_SYNC | MS_INVALIDATE);
#endif

                        // Migrate all cached pointers to reference new memory location
                        // See MigratePointersAfterReallocation() for full documentation
                        MigratePointersAfterReallocation(oldMemory, _memory);

                        // The old private memory outlives the readers still in it
                        RetireMemory(oldMemory, false);

                        LOGDEBUG("Shared memory enabled - migrated %zu bytes to shared memory", _memorySize);
                    }
                    else
                    {
                        // Fallback - shared memory creation failed, restore old memory
                        _memory = oldMemory;
                        _feature_sharedmemory_enabled = false;
                        LOGWARNING("Failed to enable shared memory - keeping heap allocation");
                    }
                }
                else
                {
                    _feature_sharedmemory_enabled = true;
                }
            }
            else if (!sharedMemoryRequested && _feature_sharedmemory_enabled)
            {
                // Transition: ON -> OFF (disable shared memory)
                // Migrate from shared memory to heap memory
                if (_memory != nullptr && !_mappedMemoryFilepath.empty())
                {
                    // Save old shared memory pointer for offset calculation
                    uint8_t* oldMemory = _memory;

                    // Allocate new private memory (fully overwritten by the copy below)
                    uint8_t* newMemory = AllocateZeroedRegion(_memorySize);

                    // Copy content from shared memory to heap
                    memcpy(newMemory, _memory, _memorySize);

                    // Set new heap memory
                    _memory = newMemory;

                    // Migrate all cached pointers to reference new memory location
                    // See MigratePointersAfterReallocation() for full documentation
                    MigratePointersAfterReallocation(oldMemory, _memory);

                    // The name and handle go now; the old view outlives the readers still in it
                    CloseSharedMemory();
                    RetireMemory(oldMemory, true);

                    LOGDEBUG("Shared memory disabled - migrated %zu bytes to heap memory", _memorySize);
                }

                _feature_sharedmemory_enabled = false;
            }
            
            // The CPU handed back after the migration. The barrier makes every pointer update visible to all CPU
            // cores before the Z80 thread runs again (ARM's weak memory model); the hold's mutex orders it too
            std::atomic_thread_fence(std::memory_order_seq_cst);
            hold.reset();
        }

        // Update memory access tracker if it exists
        if (_memoryAccessTracker)
        {
            _memoryAccessTracker->UpdateFeatureCache();
        }
    }
    else
    {
        _feature_memorytracking_enabled = false;
        _feature_breakpoints_enabled = false;
        _feature_sharedmemory_enabled = false;
    }
}

/// region <Frame lifecycle>

void Memory::handleFrameStart()
{
    // Zero overhead when HUD is disabled
    if (!_feature_hud_enabled)
        return;

    // Initialize trackers with current page values
    _ramSwitchTracker.reset(static_cast<uint8_t>(GetRAMPageForBank3()));
    _romSwitchTracker.reset(static_cast<uint8_t>(GetROMPage()));
}

void Memory::handleFrameEnd()
{
    // The memory watches' totals for the debug.watches topic (nothing while no watch exists)
    if (_memoryAccessTracker)
        _memoryAccessTracker->PublishWatches();

    // Zero overhead when HUD is disabled
    if (!_feature_hud_enabled || !_context)
        return;

    // Emit RAM notification if any switches occurred this frame
    if (_ramSwitchTracker.hadActivity())
    {
        MessageCenter::DefaultMessageCenter().Post(
            NC_MEMORY_PAGE_CHANGED,
            new MemoryPagePayload(
                _context->emulatorId, 3,
                _ramSwitchTracker.currentPage,
                _ramSwitchTracker.minPage,
                _ramSwitchTracker.maxPage,
                _ramSwitchTracker.switchCount));
    }

    // Emit ROM notification if any switches occurred this frame
    if (_romSwitchTracker.hadActivity())
    {
        auto* payload = new ROMPagePayload(
            _context->emulatorId,
            _romSwitchTracker.currentPage,
            _romSwitchTracker.minPage,
            _romSwitchTracker.maxPage,
            _romSwitchTracker.switchCount);

        // ProfROM composes the page as plane * ROM_QUADRANT_PAGES + role, so the
        // plane falls straight out of the absolute page. floor() is monotonic,
        // which is what lets the frame's min/max pages carry the plane range too
        if (_context->config.mem_model == MM_PROFSCORP || _context->config.mem_model == MM_GMX)
        {
            payload->planeAware = true;
            payload->plane = static_cast<uint8_t>(payload->page / ROM_QUADRANT_PAGES);
            payload->minPlane = static_cast<uint8_t>(payload->minPage / ROM_QUADRANT_PAGES);
            payload->maxPlane = static_cast<uint8_t>(payload->maxPage / ROM_QUADRANT_PAGES);
        }

        MessageCenter::DefaultMessageCenter().Post(NC_ROM_PAGE_CHANGED, payload);
    }
}

/// endregion </Frame lifecycle>

ttd::PhysPage Memory::TtdSpacePageOfBank(uint8_t bank) const
{
    bank &= 3;
    if (_bank_mode[bank] != BANK_CACHE || !_cacheBase)
        return ttd::kPhysPageNone;
    const ptrdiff_t offset = _bank_write[bank] - _cacheBase;
    if (offset < 0 || offset >= static_cast<ptrdiff_t>(MAX_CACHE_PAGES) * static_cast<ptrdiff_t>(ttd::kSpacePageBytes))
        return ttd::kPhysPageNone;
    return ttd::SpacePage(ttd::TTDMemorySpace::Cache, static_cast<uint32_t>(offset));
}

void Memory::CheckSpaceWatch(ttd::PhysPage page, uint16_t offset, uint16_t addr, bool write)
{
    if (!_feature_breakpoints_enabled || !_context->pDebugManager || !_context->pEmulator)
        return;
    BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();
    const uint16_t id = brk.HandleSpaceAccess(page, offset, write);
    if (id != BRK_INVALID)
        _context->pEmulator->OnBreakpointHit(id, addr, write ? BreakpointHitKind::MemoryWrite : BreakpointHitKind::MemoryRead);
}

void Memory::TtdNoteAccess(ttd::PhysPage page, uint16_t addr, uint8_t value, bool write)
{
    if (page == ttd::kPhysPageNone)
        return;
    Core* const core = _context->pCore;
    const uint16_t pc = core ? core->GetZ80()->m1_pc : 0;
    const ttd::TTDAccessType kind = write ? ttd::TTDAccessType::Write : ttd::TTDAccessType::Read;
    if (write && _context->ttdWriteSink)
        _context->ttdWriteSink->RecordMemoryWrite(addr, /*oldVal=*/0, value, pc, page, 0);   // the journal and the coverage
    else if (!write && _context->ttdCoverageActive && _context->ttdCoverage)
        _context->ttdCoverage->Record(ttd::TTDCoverageKind::Read, ttd::MakeCoverageKey(page, addr));
    if (_context->ttdProbe.IsArmed() && _context->ttdProbe.Matches(addr, kind, value, pc, page))
    {
        const auto& st = _context->emulatorState;
        const uint32_t tin = core ? st.TtdTInFrame(core->GetZ80()->t) : 0;
        _context->ttdProbe.RecordHit(ttd::TTDTimePoint{st.frame_counter, tin}, addr, pc, value, page, kind);
    }
}
