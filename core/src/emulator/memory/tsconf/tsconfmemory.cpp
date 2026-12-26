#include "tsconfmemory.h"

#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/atm/evoflash.h"
#include "emulator/platforms/tsconf/tsconfstate.h"

TsConfMemory::TsConfMemory(EmulatorContext* context) : Memory(context)
{
    _toolWriteNotify = true;  // a tool's write drops the cache entry it hits (ToolWroteWindow)
}

/// region <Latch-to-bank translation>

/// TS-Conf window map (hardware-spec §2.1-§2.2, [V] zmem.v:73,81):
///   W0 page = vdos     ? 0xFF (RAM, writable regardless of W0_WE)
///           : !W0_MAP  ? {PAGE0[7:2], ~DOS, ROM128}   (mapped mode)
///           :            PAGE0                          (normal mode)
///   W0 source = W0_RAM || vdos ? RAM : ROM (ROM uses page[4:0])
///   W1-W3 = RAM PAGE1-3
/// The DOS signal is TSConf's own (TsConfState::dos, switched by the decoder's
/// M1 hook); CF_TRDOS mirrors it for the shared consumers (debugger, FDC
/// session arbitration) and the generic #3Dxx trap flags stay clear - the
/// trap and its exit are the decoder's (technical-design §3.6)
bool TsConfMemory::UpdateModelBanks()
{
    EmulatorState& state = _context->emulatorState;

    state.flags &= ~(CF_TRDOS | CF_DOSPORTS | CF_Z80FBUS | CF_LEAVEDOSRAM | CF_LEAVEDOSADR | CF_SETDOSROM);

    if (!_ts)
    {
        // Before the decoder attaches its state: the reset layout
        SetROMPageToBank(0, 0);
        SetRAMPageToBank1(5);
        SetRAMPageToBank2(2);
        SetRAMPageToBank3(0);
        if (_flash)
            _flash->SetWriteWindows(0);
        return true;
    }

    const TsConfState& ts = *_ts;
    const uint8_t memConfig = ts.MemConfig();

    uint8_t page = ts.Page(0);
    bool ram = (memConfig & TsConfMemConfig::W0Ram) != 0;
    bool writable = (memConfig & TsConfMemConfig::W0We) != 0;

    if (ts.vdos)
    {
        page = 0xFF;
        ram = true;
        writable = true;
    }
    else if (!(memConfig & TsConfMemConfig::W0NoMap))
    {
        // Mapped mode: the 4-page group {service, TR-DOS, 128, 48} selected by
        // ~DOS and ROM128 - for RAM too (a ROM set can live in RAM)
        page = static_cast<uint8_t>((page & 0xFC) | (ts.dos ? 0 : 2) | (memConfig & TsConfMemConfig::Rom128));
    }

    if (ram)
    {
        SetRAMPageToBank0(page);
        if (!writable)
        {
            // Write-protected RAM: stores go to the trash page. The bank stays
            // a RAM bank of that page for TTD (reads, execution and the write
            // cycles are still that page's; the write journal and the probe
            // record bus cycles, and replay re-executes instead of applying it)
            _bank_write[0] = _memory + TRASH_MEMORY_OFFSET;
        }
    }
    else
    {
        SetROMPageToBank(0, page & 0x1F);
    }

    // The flash's /WE: a write cycle while W0_WE is set, its /CE: window 0 shows ROM ([V] zmem.v:83,294-298). The
    // chip's array is the ROM page itself, so the write still goes nowhere here (the trash page) and the flash
    // overlay takes it as a command or a program byte
    if (_flash)
        _flash->SetWriteWindows((!ram && writable) ? 0x01 : 0x00);

    SetRAMPageToBank1(ts.Page(1));
    SetRAMPageToBank2(ts.Page(2));
    SetRAMPageToBank3(ts.Page(3));

    if (ts.dos)
        state.flags |= CF_TRDOS;
    // The Beta-128 ports answer while DOS or FDD_VIRT[7] (VG_OPEN), §8.2
    if (ts.dos || (ts.regs[TsConfReg::FddVirt] & 0x80))
        state.flags |= CF_DOSPORTS;

    return true;
}

/// endregion </Latch-to-bank translation>

/// region <CPU cache>

namespace
{
    /// 13-bit tag {page[7:0], A[13:9]} with the valid bit (hardware-spec §2.5)
    inline uint16_t CacheTag(uint8_t page, uint16_t addr)
    {
        return static_cast<uint16_t>(0x8000 | (page << 5) | ((addr >> 9) & 0x1F));
    }
}

/// Every CPU read from RAM takes a DRAM cycle that writes the entry ([V]
/// zmem.v:121 ramreq, arbiter.v:214 cpu_strobe = every CPU read cycle,
/// zmem.v:229,265 the cache RAM written on cpu_strobe), unless CACHE_CONFIG
/// enables the window and the entry hits (zmem.v:213-214 cache_hit_en: no
/// DRAM cycle, the word comes from the cache). So the cache fills with the
/// cache off too, and a hit answers whatever word the entry was filled with,
/// even if a DMA wrote DRAM since. The DRAM cycle also comes off the DMA's
/// budget (technical-design §3.8); ROM is a separate chip, never cached
uint8_t TsConfMemory::CacheRead(uint16_t addr, uint8_t normal, bool& dram)
{
    const uint8_t bank = static_cast<uint8_t>(addr >> 14);
    if (_bank_mode[bank] != BANK_RAM)
        return normal;

    const uint8_t index = static_cast<uint8_t>(addr >> 1);
    const uint16_t tag = CacheTag(WindowPage(bank), addr);
    if (_ts->cacheTag[index] == tag && ((_ts->regs[TsConfReg::CacheConfig] >> bank) & 1))
    {
        const uint16_t word = _ts->cacheWord[index];
        _dram.hits++;
        return static_cast<uint8_t>((addr & 1) ? (word >> 8) : word);  // a hit takes no DRAM cycle
    }
    _ts->cpuAccesses++;
    _dram.reads++;
    dram = true;

    // A DRAM read fills the whole word
    const uint8_t* even = _bank_read[bank] + (addr & 0x3FFE);
    _ts->cacheTag[index] = tag;
    _ts->cacheWord[index] = static_cast<uint16_t>(even[0] | (even[1] << 8));
    return normal;
}

bool TsConfMemory::ReadTakesDram(uint16_t addr) const
{
    const uint8_t bank = static_cast<uint8_t>(addr >> 14);
    if (!_ts || _bank_mode[bank] != BANK_RAM)
        return false;
    const uint8_t index = static_cast<uint8_t>(addr >> 1);
    return _ts->cacheTag[index] != CacheTag(WindowPage(bank), addr) || !((_ts->regs[TsConfReg::CacheConfig] >> bank) & 1);
}

bool TsConfMemory::CountIdleFetches(uint16_t fetch, uint32_t count)
{
    if (!_ts || _bank_mode[fetch >> 14] != BANK_RAM)
        return false;  // ROM: a separate chip
    const bool dram = ReadTakesDram(fetch);
    (dram ? _dram.reads : _dram.hits) += count;
    return dram;
}

/// 14 MHz: a CPU access that goes to DRAM waits for the arbiter
/// (TsConfArbiter: the zmem.v wait by the DRAM phase its request falls in,
/// plus the cycles video holds, plus the refused cycles that stop the clock
/// in this machine cycle). The request comes 3 fclk after T1; the
/// 14 MHz clock is not locked to the DRAM phases and every stall shifts it,
/// so the phase comes from the stretched counter itself - 2 fclk per clock, a
/// frame starting at c0
void TsConfMemory::DramWait(TsConfArbiter::Access kind)
{
    const uint32_t fclkTicks = _waitCpu->rate / 2;  // a CPU clock is `rate` ticks at every speed (turbo scales the frame)
    if (!fclkTicks || !_arbiter)
        return;
    const uint32_t start = _waitCpu->tt - 3u * _waitCpu->rate;  // T1 of the access (rd / wd charged its 3 T)
    const uint32_t request = start / fclkTicks + 3u;
    uint32_t fclks = 0;
    if (!_arbiter->QuickAccess(request, kind, fclks))
        fclks = _arbiter->CpuAccess(request, kind);
    if (fclks)
        _waitCpu->AddWaitTicks(fclks * fclkTicks);
}

/// A machine cycle that takes no DRAM cycle while refused cycles may stop the clock (the CPU is in a read or
/// not: TsConfArbiter::Settle). Out of line: only while a refused window is open
void TsConfMemory::RefusedWait(TsConfArbiter::Access kind)
{
    const uint32_t fclkTicks = _waitCpu->rate / 2;
    if (!fclkTicks)
        return;
    const uint32_t start = _waitCpu->tt - 3u * _waitCpu->rate;  // T1 of the access
    const uint32_t fclks = _arbiter->Settle(start / fclkTicks, kind);
    if (fclks)
        _waitCpu->AddWaitTicks(fclks * fclkTicks);
}

/// Before an opcode fetch (the clock is at its T1): stops of the refused cycles that delayed it
void TsConfMemory::RefusedBeforeM1()
{
    const uint32_t fclkTicks = _waitCpu->rate / 2;
    if (!fclkTicks)
        return;
    const uint32_t fclks = _arbiter->SettleBeforeM1(_waitCpu->tt / fclkTicks);
    if (fclks)
        _waitCpu->AddWaitTicks(fclks * fclkTicks);
}

void TsConfMemory::AfterWrite(uint16_t addr)
{
    const uint8_t bank = static_cast<uint8_t>(addr >> 14);
    if (_bank_mode[bank] != BANK_RAM || _bank_write[bank] == _memory + TRASH_MEMORY_OFFSET)
    {
        // ROM is a separate chip; a write-protected window starts no DRAM cycle
        if (_waitCpu && _arbiter && _arbiter->Refusing()) [[unlikely]]
            RefusedWait(TsConfArbiter::Access::Write);
        return;
    }
    // A RAM write takes a DRAM cycle the DMA and the TSU cannot use ([V] zmem.v:121 memwr && ramwr_en)
    // and invalidates the cache entry it hits, cache on or off ([V] zmem.v:215 cache_inv: the tag
    // compare alone, without cache_en; a write never fills)
    if (_ts)
    {
        _ts->cpuAccesses++;
        _dram.writes++;
        const uint8_t index = static_cast<uint8_t>(addr >> 1);
        if (_ts->cacheTag[index] == CacheTag(WindowPage(bank), addr))
            _ts->cacheTag[index] = 0;
    }
    if (_waitCpu) [[unlikely]]
        DramWait(TsConfArbiter::Access::Write);
}

void TsConfMemory::ToolWroteWindow(uint8_t bank, uint16_t offset)
{
    if (!_ts)
        return;
    const uint8_t index = static_cast<uint8_t>(offset >> 1);
    if (_ts->cacheTag[index] == CacheTag(WindowPage(bank), offset))
        _ts->cacheTag[index] = 0;
}

/// The DRAM word an entry's tag names: page {tag[12:5]}, address {tag[4:0], index, 0}
uint16_t TsConfMemory::RamWordOfEntry(uint8_t index) const
{
    const uint16_t tag = _ts->cacheTag[index];
    const size_t page = (tag >> 5) & 0xFF;
    const size_t offset = (size_t(tag & 0x1F) << 9) | (size_t(index) << 1);
    const uint8_t* word = _ramBase + page * PAGE_SIZE + offset;
    return static_cast<uint16_t>(word[0] | (word[1] << 8));
}

void TsConfMemory::ToolEditBegins()
{
    if (_toolEditDepth++ != 0 || !_ts)
        return;
    for (unsigned i = 0; i < 256; ++i)
    {
        _toolEditTags[i] = _ts->cacheTag[i];
        if (_ts->cacheTag[i] & 0x8000)
            _toolEditWords[i] = RamWordOfEntry(static_cast<uint8_t>(i));
    }
}

void TsConfMemory::ToolEditEnds()
{
    if (_toolEditDepth == 0 || --_toolEditDepth != 0 || !_ts)
        return;
    // Only an entry still naming the word it named at the start, with the word changed, is dropped: one the edit
    // filled or moved (a CPU read inside it, a loader's trap) holds what it read
    for (unsigned i = 0; i < 256; ++i)
        if ((_ts->cacheTag[i] & 0x8000) && _ts->cacheTag[i] == _toolEditTags[i] &&
            RamWordOfEntry(static_cast<uint8_t>(i)) != _toolEditWords[i])
            _ts->cacheTag[i] = 0;
}

inline uint8_t TsConfMemory::AfterRead(uint16_t addr, uint8_t normal)
{
    bool dram = false;
    uint8_t value = normal;
    if (_ts) [[likely]]
        value = CacheRead(addr, normal, dram);
    if (_waitCpu) [[unlikely]]
    {
        const bool m1 = _nextIsM1;
        _nextIsM1 = false;
        if (dram)
            DramWait(m1 ? TsConfArbiter::Access::M1 : TsConfArbiter::Access::Read);
        else if (_arbiter && _arbiter->Refusing()) [[unlikely]]
            RefusedWait(m1 ? TsConfArbiter::Access::M1 : TsConfArbiter::Access::Read);
    }
    return value;
}

/// Cache model on the CPU read path. The normal read runs first, so access
/// tracking, breakpoints and TTD see every read; a hit only changes the byte
/// the CPU gets. Every RAM read that takes a DRAM cycle fills its entry, with
/// the cache on or off (CacheRead) - technical-design §3.5 item 3
uint8_t TsConfMemory::MemoryReadFast(uint16_t addr, bool isExecution)
{
    return AfterRead(addr, Memory::MemoryReadFast(addr, isExecution));
}

uint8_t TsConfMemory::MemoryReadDebug(uint16_t addr, bool isExecution)
{
    return AfterRead(addr, Memory::MemoryReadDebug(addr, isExecution));
}

/// endregion </CPU cache>
