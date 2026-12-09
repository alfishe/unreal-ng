#include "soundchip_neogs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "3rdparty/digestpp/digestpp.hpp"
#include "common/filehelper.h"
#include "common/statebytes.h"
#include "debugger/targets/gscardtarget.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "emulator/sound/chips/gs/gsporttrace.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/media/mediamanager.h"
#include "emulator/media/medium.h"
#include "emulator/sound/chips/gs/gshostclock.h"
#include "emulator/sound/chips/gs/gsslotstats.h"
#include "emulator/sound/chips/neogs/neogsflashimages.h"

namespace
{
constexpr int64_t kNever = std::numeric_limits<int64_t>::max();

// Card-side port numbers (A5..A0, FPGA ports.v / ports.inc)
constexpr uint8_t P_MPAG = 0x00;
constexpr uint8_t P_ZXCMD = 0x01;   // R: command from host; W: LED
constexpr uint8_t P_ZXDATRD = 0x02;
constexpr uint8_t P_ZXDATWR = 0x03;
constexpr uint8_t P_ZXSTAT = 0x04;
constexpr uint8_t P_CLRCBIT = 0x05;
constexpr uint8_t P_VOL1 = 0x06;
constexpr uint8_t P_VOL4 = 0x09;
constexpr uint8_t P_DAMNPORT1 = 0x0A;
constexpr uint8_t P_DAMNPORT2 = 0x0B;
constexpr uint8_t P_INTENA = 0x0C;
constexpr uint8_t P_INTREQ = 0x0D;
constexpr uint8_t P_TIM_FREQ = 0x0E;
constexpr uint8_t P_GSCFG0 = 0x0F;
constexpr uint8_t P_MPAGEX = 0x10;
constexpr uint8_t P_SCTRL = 0x11;
constexpr uint8_t P_SSTAT = 0x12;
constexpr uint8_t P_SD_SEND = 0x13; // W: SD_SEND, R: SD_READ
constexpr uint8_t P_SD_RSTR = 0x14; // R: SD_RSTR, W: MD_SEND
constexpr uint8_t P_MC_SEND = 0x15; // W: MC_SEND, R: MC_READ
constexpr uint8_t P_VOL5 = 0x16;
constexpr uint8_t P_VOL8 = 0x19;
constexpr uint8_t P_DMA_MOD = 0x1B;
constexpr uint8_t P_DMA_HAD = 0x1C;
constexpr uint8_t P_DMA_CST = 0x1F;
constexpr uint8_t P_PG0 = 0x20;
constexpr uint8_t P_PG3 = 0x23;
} // namespace

using namespace statebytes;

/// region <Construction>

void SoundChip_NeoGS::Mp3Record::ToState(StateNode& node) const
{
    static const char* const kNames[16] = { "MODE", "STATUS", "REG2", "CLOCKF", "DECODE_TIME", "AUDATA", "WRAM",
                                            "WRAMADDR", "HDAT0", "HDAT1", "AIADDR", "VOL", "REG12", "AICTRL0",
                                            "AICTRL1", "AICTRL2" };
    node["frame"] = int64_t(frame);
    node["reg"] = int(reg);
    node["reg_name"] = kNames[reg & 0x0F];
    node["value"] = int(value);
}

SoundChip_NeoGS::SoundChip_NeoGS(EmulatorContext* context, const NeoGSConfig& config, size_t sampleRate)
    : _context(context)
    , _config(config)
    , _sampleRate(sampleRate)
    , _flash(TICKS_PER_SECOND, config.flashId == NeoGSConfig::FlashId::AMD ? Flash29F040B::Vendor::AMD
                                                                            : Flash29F040B::Vendor::ST)
    , _mem(config.ramKB, &_flash)
    , _dma(*this, _mem, _irq)
    , _audio(static_cast<double>(TICKS_PER_SECOND / TICKS_PER_CRYSTAL), sampleRate)
{
    _logger = _context ? _context->pModuleLogger : nullptr;
    _mb.counters = &_activityCounters;
    _profiler.Bind(this, &_activityCounters);
    _stereoMode = _config.stereoMode;
    _couplingL.configure(static_cast<double>(sampleRate), OUTPUT_HIGHPASS_HZ);
    _couplingR.configure(static_cast<double>(sampleRate), OUTPUT_HIGHPASS_HZ);
    _flash.setWritable(_config.flashWrite != NeoGSConfig::WriteMode::Off);

    _cpu = Z80CpuCreate();
    Z80CpuSetMemoryBus(_cpu, &SoundChip_NeoGS::memReadCb, this, &SoundChip_NeoGS::memWriteCb, this);
    Z80CpuSetPortBus(_cpu, &SoundChip_NeoGS::portReadCb, this, &SoundChip_NeoGS::portWriteCb, this);
    Z80CpuSetIntVectorFn(_cpu, &SoundChip_NeoGS::intVectorCb, this);
    _runner.bind(_cpu, this);

    _sd = std::make_unique<SdCardSpi>();
    _sd->AttachHistory(_context, [context = _context]() { return GSHistoryDevice(context) + ".sd"; });
    // TTD: the card's protocol state is in the blob, its sectors are not; a
    // guest write changes the medium, so it is a replay barrier (the media
    // manager's rule: at most one a frame)
    _sd->setWriteListener([this](uint64_t) {
        if (_context && _context->pMediaManager)
            _context->pMediaManager->NoteWrite(SD_SLOT_ID);
    });
    _sdDevice.SetInner(_sd.get());
    _spi.attach(NeoGSSpi::SD, &_sdDevice);
    if (_config.mp3Support != NGSMP3SupportKind::None)
    {
        _mp3 = std::make_unique<Vs10xxDecoder>(
            _config.mp3Chip == NeoGSConfig::Mp3Chip::VS1011 ? Vs10xxDecoder::Chip::VS1011 : Vs10xxDecoder::Chip::VS1001,
            _config.mp3Support == NGSMP3SupportKind::Software ? Vs10xxDecoder::Level::Software : Vs10xxDecoder::Level::Stub,
            TICKS_PER_SECOND);
        _sciDevice.SetInner(_mp3->sci());
        _sdiDevice.SetInner(_mp3->sdi());
        _spi.attach(NeoGSSpi::MC, &_sciDevice);
        _spi.attach(NeoGSSpi::MD, &_sdiDevice);
        _dma.attachMp3(_mp3.get());
        _mp3History = std::make_unique<history::Registered<Mp3Record>>(
            _context ? &_context->histories : nullptr,
            [context = _context]() { return GSHistoryDevice(context) + ".mp3"; }, "MP3 decoder SCI writes", 1024);
        _mp3->onSciWrite = [this](uint8_t reg, uint16_t value) {
            if (_mp3History->On() && !(_context && _context->ttdReplayActive)) [[unlikely]]
                (*_mp3History)->Push({ .frame = _context ? _context->emulatorState.frame_counter : 0, .reg = reg,
                                       .value = value });
        };
        _dma.attachMp3Data(&_sdiDevice);
    }
    _dma.attachSd(&_sdDevice);
    wireBusTaps();
    _zx.setAvailable(_config.fpga == NeoGSConfig::Fpga::Current); // fpgaD has no DMA
    _zx.setWatchFrames(_config.zxDmaWatchFrames);
    _zx.setWatchAlways(_config.zxDmaWatch == NeoGSConfig::ZxDmaWatch::Always);
    _sdWriteProtect = _config.sdWriteProtect;

    coldBoot();

    // The slot goes to the media manager last: registering may attach a
    // medium at once (one parked when the card was last removed, or the
    // configured one when the card is fitted at run time), and the card must
    // be complete by then. At machine creation the configured media follow
    // (MediaManager::ApplyConfiguredMedia)
    if (_context && _context->pMediaManager)
    {
        _context->pMediaManager->RegisterSlot(_sdSlot);
        _sdSlotRegistered = true;
    }
    else if (_config.sdCardPath[0])
        openSdImage(_config.sdCardPath);
}

bool SoundChip_NeoGS::insertSdCard(const std::string& path)
{
    if (MediaManager* manager = _sdSlotRegistered ? _context->pMediaManager : nullptr)
    {
        MediaSource source;
        source.path = path;
        source.type = FileHelper::IsFolder(path) ? MediaSourceType::Folder : MediaSourceType::File;
        InsertOptions options;
        options.access = configuredSdAccess(_config);
        options.writeProtect = _sdWriteProtect;
        options.disposition = Disposition::Discard; // the card's own call always replaced the card
        const MediaResult result = manager->Insert(SD_SLOT_ID, source, options);
        if (!result.Ok())
            MLOGWARNING("NeoGS: SD card '%s' not inserted: %s", FileHelper::PrintablePath(path).c_str(), result.message.c_str());
        return result.Ok();
    }
    // No media manager (a bare card): no machine, no rules - the coordinator decides in the manager's slot
    return openSdImage(path);
}

AccessMode SoundChip_NeoGS::configuredSdAccess(const NeoGSConfig& config)
{
    switch (config.sdWrite)
    {
        case NeoGSConfig::WriteMode::Persist: return AccessMode::WriteThrough;
        case NeoGSConfig::WriteMode::Off: return AccessMode::ReadOnly;
        default: return AccessMode::Session;
    }
}

SdCardSpi::Type SoundChip_NeoGS::sdType() const
{
    return _config.sdType == NeoGSConfig::SDType::SDHC   ? SdCardSpi::Type::SDHC
         : _config.sdType == NeoGSConfig::SDType::SDSC ? SdCardSpi::Type::SDSC
                                                       : SdCardSpi::Type::Auto;
}

void SoundChip_NeoGS::reselectSd()
{
    _sd->select((_spi.sctrlRaw() & NeoGSSpi::SCTRL_SD_NCS) == 0);
}

bool SoundChip_NeoGS::openSdImage(const std::string& path)
{
    const SdCardSpi::WriteMode mode = _config.sdWrite == NeoGSConfig::WriteMode::Persist ? SdCardSpi::WriteMode::Persist
                                    : _config.sdWrite == NeoGSConfig::WriteMode::Off     ? SdCardSpi::WriteMode::Off
                                                                                         : SdCardSpi::WriteMode::Session;
    if (!_sd->open(path, mode, sdType()))
    {
        MLOGWARNING("NeoGS: SD card image '%s' cannot be opened - slot left empty", FileHelper::PrintablePath(path).c_str());
        return false;
    }
    _counters.sdInserts++;
    reselectSd();
    return true;
}

bool SoundChip_NeoGS::ejectSdCard()
{
    if (MediaManager* manager = _sdSlotRegistered ? _context->pMediaManager : nullptr)
    {
        EjectOptions options;
        options.disposition = Disposition::Discard; // the programmatic eject of tests and automation wrappers
        const MediaResult result = manager->Eject(SD_SLOT_ID, options);
        if (!result.Ok())
            MLOGWARNING("NeoGS: SD card not ejected: %s", result.message.c_str());
        return result.Ok();
    }
    _sd->close();   // no media manager (a bare card): no machine, no rules
    _counters.sdEjects++;
    return true;
}

void SoundChip_NeoGS::markReplayBarrier(ttd::TTDExternalEventKind kind, const char* reason)
{
    // No-op unless a TTD session is recording
    if (_context && _context->pTimeTravelHooks)
        _context->pTimeTravelHooks->RecordExternalEvent(kind, reason);
}

/// region <SD slot>

SoundChip_NeoGS::SdSlot::SdSlot(SoundChip_NeoGS& owner) : _owner(owner)
{
    _descriptor.id = SD_SLOT_ID;
    _descriptor.kind = MediaKind::Block;
    _descriptor.label = "SD card (NeoGS)";
    _descriptor.removable = true;
    _descriptor.swapDelayMs = 500; // the players poll SD_DET and re-initialize the card
    _descriptor.acceptsFolder = true;
    _descriptor.defaultAccess = AccessMode::Session;
    _descriptor.defaultFs = FatType::Fat16; // the loader's bare-boot-sector path
    _descriptor.hasCardDetect = true;          // SSTAT bit 1
    _descriptor.hasWriteProtectSwitch = true;  // SSTAT bit 2
    _descriptor.tags = {"sd", "neogs", "addon"};
    _descriptor.guestName = "the NeoGS card's SD slot (NEOGS.ROM, MP3 and module players)";
}

void SoundChip_NeoGS::SdSlot::Attach(Medium& medium)
{
    _owner._sd->attach(*medium.Block(), _owner.sdType());
    _owner._counters.sdInserts++;
    {
        std::lock_guard<std::mutex> lock(_owner._sdSourceMutex);
        _owner._sdSource = medium.Source().path;
    }
    _owner.reselectSd();
}

void SoundChip_NeoGS::SdSlot::Detach()
{
    _owner._sd->detach();
    _owner._counters.sdEjects++;
    std::lock_guard<std::mutex> lock(_owner._sdSourceMutex);
    _owner._sdSource.clear();
}

bool SoundChip_NeoGS::SdSlot::IsBusy() const
{
    return _owner._sd->busy();
}

void SoundChip_NeoGS::SdSlot::SetWriteProtectSwitch(bool on)
{
    _owner._sdWriteProtect = on;
}

void SoundChip_NeoGS::SdSlot::SourceChanged(Medium& medium)
{
    std::lock_guard<std::mutex> lock(_owner._sdSourceMutex);
    _owner._sdSource = medium.Source().path;
}

/// endregion </SD slot>

void SoundChip_NeoGS::wireBusTaps()
{
    // Time: the host frame, and the card's position in it in host T-states; the PC is the card CPU's
    auto stamp = [this](BusStamp& st) {
        if (!_context || _context->ttdReplayActive)
        {
            st.skip = _context != nullptr;
            return;
        }
        st.frame = static_cast<uint32_t>(_context->emulatorState.frame_counter);
        const double unitsPerT = zxUnitsPerHostT();
        const int64_t offset = _runner.now() - _frameStartTicks;
        st.t = unitsPerT > 0 && offset > 0 ? static_cast<uint32_t>(static_cast<double>(offset) / unitsPerT) : 0;
        if (_cpu)
        {
            Z80CpuRegisters regs{};
            Z80CpuGetRegisters(_cpu, &regs);
            st.pc = regs.pc;
        }
    };
    // Byte times at the 24 MHz card clock: SD and SDI at /2 (16 clocks), SCI at its reset divider /4 (8 x 4 + 2)
    const double nsPerClock = 1000.0 / 24.0;
    BusTap* taps[] = {&_sdTap, &_sciTap, &_sdiTap};
    const double clocks[] = {16, 34, 16};
    for (int i = 0; i < 3; i++)
    {
        taps[i]->SetStamp(stamp);
        taps[i]->SetSource(BusSource::CardCpu);
        taps[i]->SetByteTimeNs(clocks[i] * nsPerClock);
    }
    _sdTap.SetDevice(0, "sd");
    _sdTap.Attach(_context);
    if (_mp3)
    {
        _sciTap.SetDevice(0, "vs10xx");
        _sdiTap.SetDevice(0, "vs10xx");
        _sciTap.Attach(_context);
        _sdiTap.Attach(_context);
    }
    _sd->SetBusTap(&_sdTap, 0);
    _sd->SetClock([this]() { return static_cast<uint64_t>(static_cast<double>(_runner.now()) / (TICKS_PER_SECOND / 1e6)); });
}

SoundChip_NeoGS::~SoundChip_NeoGS()
{
    // The host must not call into a card that is going away
    _zx.shutdown();

    // The medium is parked with its session writes until a NeoGS card returns
    if (_sdSlotRegistered && _context->pMediaManager)
        _context->pMediaManager->UnregisterSlot(SD_SLOT_ID);

    if (_config.flashWrite == NeoGSConfig::WriteMode::Persist && _flash.modified())
        saveFlash();

    if (_cpu)
    {
        Z80CpuDestroy(_cpu);
        _cpu = nullptr;
    }
}

std::string SoundChip_NeoGS::deviceDescription() const
{
    char text[128];
    snprintf(text, sizeof text, "NeoGS (Z80 @ %u MHz, 8 x 8-bit DAC, %zu KB RAM)", cardClockHz() / 1000000,
             getRamSizeKB());
    return text;
}

void SoundChip_NeoGS::setSampleRate(size_t sampleRate)
{
    _sampleRate = sampleRate;
    _audio.setRates(static_cast<double>(TICKS_PER_SECOND / TICKS_PER_CRYSTAL), _sampleRate);
    _couplingL.configure(static_cast<double>(_sampleRate), OUTPUT_HIGHPASS_HZ);
    _couplingR.configure(static_cast<double>(_sampleRate), OUTPUT_HIGHPASS_HZ);
}

void SoundChip_NeoGS::setSynthesisSuppressed(bool suppressed)
{
    if (_synthesisSuppressed == suppressed)
        return;
    _synthesisSuppressed = suppressed;
    if (!suppressed)
        _audio.clear();
}

/// endregion </Construction>

/// region <Reset and boot>

void SoundChip_NeoGS::reset()
{
    coldBoot();
}

void SoundChip_NeoGS::hostReset()
{
    // Decided 2026-09-27 (neogs-tdd.md §3.4): any emulator reset is a cold
    // boot of the whole card. The J1 warm-reset link is not modelled.
    coldBoot();
}

void SoundChip_NeoGS::resetCard()
{
    _activityCounters.resetsHost++;
    // Host #33 = 100: the FPGA registers and the CPU reset; the loader runs
    // again from flash page 0. Latches, volumes, PG2/PG3 and the dividers stay.
    fpgaReset();
}

void SoundChip_NeoGS::coldBoot()
{
    _activityCounters.resetsCold++;
    Z80CpuReset(_cpu);
    if (_analysis) [[unlikely]]
        _analysis->CardReset();

    // The crystal dividers start from zero at configuration
    _phaseOrigin = _runner.now();
    _runner.setStallUntil(0);

    _flash.reset();
    _sd->powerOn();
    _mem.powerOn();
    _snd.powerOn();
    _mb.resetAll();
    _gscfg0 = GSCFG0_RESET;
    _port09Bit5 = 0;
    _led = 0;
    _dma.reset();
    memset(_dma.rawRegisters(), 0, sizeof _dma.rawRegisters());
    _zx.reset();
    _irq.reset();
    _spi.reset();
    _sd->select(false);
    if (_mp3)
        _mp3->setReset(false, _runner.now()); // SCTRL #0B: XRESET low
    memset(_mp3Buffer, 0, _mp3Descriptor.memoryBufferSizeInBytes);
    _mp3WasActive = false;
    _nmiPending = false;
    _resetRequest = ResetKind::None;
    _ready = false;
    _mainRomStartTicks = -1;
    _firmwareBaseline.clear();
    _upload.clear();

    _ticksPerCycle = _nextTicksPerCycle = ticksPerCycleFor(_gscfg0);
    _mem.setConfig(_gscfg0);

    _nextDacCrystal = CRYSTAL_PER_DAC_SIDE;
    scheduleTimer(NeoGSInterrupts::nextTickCrystal(_irq.timFreq(), 0));
    _extraStrobeAt = kNever;

    _outL = 0;
    _outR = 0;
    _audio.reset();
    memset(_buffer, 0, _audioDescriptor.memoryBufferSizeInBytes);
    _frameHadActivity = false;
    _wasActive = false;

    applyBootMode();
    reschedule();
}

void SoundChip_NeoGS::fpgaReset()
{
    Z80CpuReset(_cpu);
    if (_debugHooks) [[unlikely]]
        _debugHooks->onEvent(GSCardEvent::Reset, 0, 0);
    if (_analysis) [[unlikely]]
        _analysis->CardReset();
    _mem.resetRegisters();
    writeGscfg0(GSCFG0_RESET);
    _ticksPerCycle = _nextTicksPerCycle;
    _irq.reset();
    _spi.reset();
    if (_mp3)
        _mp3->setReset(false, _runner.now());
    _led = 0;
    _dma.reset(); // only the run bits reset
    _zx.reset();
    _nmiPending = false;
    _resetRequest = ResetKind::None;
    _ready = false;
    _mainRomStartTicks = -1;
    _firmwareBaseline.clear();
    _runner.setStallUntil(0);

    // The firmware reboots and forgets any uploaded module
    _upload.clear();

    // TIM_FREQ is back to 0: the next regular tick follows the new rate (the
    // dividers themselves run on)
    scheduleTimer(NeoGSInterrupts::nextTickCrystal(0, crystalNow()));
    _extraStrobeAt = kNever;
    reschedule();
}

void SoundChip_NeoGS::applyBootMode()
{
    if (_config.boot == NeoGSConfig::Boot::Direct && _flashLoaded)
    {
        // What the loader's GS105 path leaves (neogs-tdd.md §4.2): the main
        // ROM copied into RAM pages 0-1, RAM mode + RAMRO at 20 MHz, MPAG 0,
        // SP = #4080, IM 0, DI, and the SD chip select still asserted
        memcpy(_mem.ram(), _flash.data() + FLASH_MAIN_ROM, MAIN_ROM_SIZE);
        writeGscfg0(GSCFG0_MAIN_ROM);
        _ticksPerCycle = _nextTicksPerCycle;
        _mem.writeMpag(0);
        writeSctrl(NeoGSSpi::SCTRL_SD_NCS); // d7 = 0: SD selected -> SCTRL #0A
        Z80CpuSetReg(_cpu, Z80CpuRegSp, 0x4080);
        Z80CpuSetReg(_cpu, Z80CpuRegPc, 0x0000);
    }

    if (_config.bootDelayMs > 0)
        _runner.stall(static_cast<int64_t>(_config.bootDelayMs) * static_cast<int64_t>(TICKS_PER_SECOND / 1000));
}

void SoundChip_NeoGS::requestReset(ResetKind kind)
{
    // Called from inside a CPU step (a port write): applied at the next
    // round of the runner, between instructions
    _resetRequest = kind;
    reschedule();
}

void SoundChip_NeoGS::writeGscfg0(uint8_t value)
{
    _gscfg0 = value;
    _mem.setConfig(value);
    _nextTicksPerCycle = ticksPerCycleFor(value);
    if (value == GSCFG0_MAIN_ROM && _mainRomStartTicks < 0)
    {
        _mainRomStartTicks = _runner.now();
        // The firmware as it starts: its tables' baseline (once per boot)
        _firmwareBaseline.assign(_mem.ram(), _mem.ram() + 2 * NeoGSMemory::PAGE_SIZE);
    }
}

void SoundChip_NeoGS::applyClockChange()
{
    const int64_t now = _runner.now();
    _counters.clockSwitches++;
    // The execution history's clock-change record (the twin timeline's marker): from the next instruction on
    if (_runExec) [[unlikely]]
        recordExecClockChange(Z80CpuRegisterFilePtr(_cpu)->pc, now,
                              static_cast<uint32_t>(TICKS_PER_SECOND / static_cast<double>(_ticksPerCycle) + 0.5),
                              static_cast<uint32_t>(TICKS_PER_SECOND / static_cast<double>(_nextTicksPerCycle) + 0.5));
    _spi.onClockChange(now, _ticksPerCycle, _nextTicksPerCycle);
    _dma.onClockChange(now, _ticksPerCycle, _nextTicksPerCycle);
    _ticksPerCycle = _nextTicksPerCycle;
    reschedule();
    if (_debugHooks) [[unlikely]]
        _debugHooks->onEvent(GSCardEvent::ClockChange,
                             static_cast<uint16_t>(TICKS_PER_SECOND / 1e6 / static_cast<double>(_ticksPerCycle) + 0.5), _gscfg0);
}

void SoundChip_NeoGS::writeSctrl(uint8_t value)
{
    const int64_t now = _runner.now();
    _spi.writeSctrl(value, now);
    if (_mp3)
    {
        _mp3->advance(now);
        _mp3->setReset((_spi.sctrlRaw() & NeoGSSpi::SCTRL_MC_XRESET) != 0, now);
    }
}

void SoundChip_NeoGS::loadROM(const std::string& flashPath)
{
    _flashLoaded = false;
    _flashTitle.clear();
    _mainRomV111 = false;

    std::string path = flashPath.empty() ? std::string(_config.flashPath) : flashPath;
    if (path.empty())
    {
        MLOGWARNING("NeoGS: no flash image configured - the card has nothing to run");
        coldBoot();
        return;
    }

    std::string resolved = FileHelper::NormalizePath(path);
    if (!FileHelper::FileExists(resolved))
    {
        resolved = FileHelper::PathCombine(FileHelper::GetExecutablePath(), path);
        if (!FileHelper::FileExists(resolved))
            resolved = FileHelper::PathCombine(FileHelper::GetResourcesPath(), path);
    }

    FILE* file = FileHelper::FileExists(resolved) ? FileHelper::OpenFile(resolved, "rb") : nullptr;
    if (!file)
    {
        MLOGWARNING("NeoGS: flash image '%s' not found (tried working dir, executable and resources paths)",
                    FileHelper::PrintablePath(path).c_str());
        coldBoot();
        return;
    }

    std::vector<uint8_t> image(Flash29F040B::SIZE, 0xFF);
    const size_t size = fread(image.data(), 1, image.size(), file);
    fclose(file);
    if (size == 0)
    {
        MLOGWARNING("NeoGS: flash image '%s' is empty", FileHelper::PrintablePath(resolved).c_str());
        coldBoot();
        return;
    }
    if (size != Flash29F040B::SIZE)
        MLOGWARNING("NeoGS: flash image '%s' is %zu bytes (expected 512 KB) - the rest reads as erased",
                    FileHelper::PrintablePath(resolved).c_str(), size);

    const std::string digest = digestpp::sha256().absorb(image.data(), image.size()).hexdigest();

    // FlashWrite=persist: a previously saved copy of this image replaces it
    const std::string folder = _flashPersistFolder.empty() ? FileHelper::GetWritablePath() : _flashPersistFolder;
    _flashPersistPath = FileHelper::PathCombine(folder, "neogs-flash-" + digest + ".rom");
    bool persisted = false;
    if (_config.flashWrite == NeoGSConfig::WriteMode::Persist && FileHelper::FileExists(_flashPersistPath))
    {
        std::vector<uint8_t> saved(Flash29F040B::SIZE, 0xFF);
        if (FileHelper::ReadFileToBuffer(_flashPersistPath, saved.data(), saved.size()) == saved.size())
        {
            MLOGINFO("NeoGS: using the reprogrammed flash '%s'", FileHelper::PrintablePath(_flashPersistPath).c_str());
            image.swap(saved);
            persisted = true;
        }
    }
    if (const NeoGSFlashImage* known = findNeoGSFlashImage(digest.c_str()))
    {
        _flashTitle = known->title;
        _mainRomV111 = known->mainRomV111;
        if (known->fpgaD && _config.fpga != NeoGSConfig::Fpga::D)
            MLOGWARNING("NeoGS: '%s' was made for the fpgaD board revision ([NGS] Fpga=D)", known->title);
    }
    else
    {
        _flashTitle = "unknown NeoGS flash image";
        MLOGINFO("NeoGS: flash image SHA-256 %s is not a known release", digest.c_str());
    }

    _flash.load(image.data(), image.size());
    _flashLoaded = true;
    if (persisted)
        _flashTitle += " (reprogrammed)";
    coldBoot();
}

bool SoundChip_NeoGS::neogsState(NeoGSStateInfo& out) const
{
    // The card panes, the ZX-DMA banner and the device report read a running card on purpose, about 60 fields of it
    // (paging, DAC levels, interrupts, SPI, DMA, SD, MP3), each a byte or an aligned scalar whose worst case is a value
    // one step older or newer. The SD / MP3 objects live as long as the card, the flash strings are set when it is made,
    // the SD path is copied under its mutex (sdCardImage)
    const LiveReadScope live;
    static const char* const kWriteModes[] = {"session", "persist", "off"};
    out = NeoGSStateInfo{};
    out.flashTitle = _flashTitle;
    out.flashModified = _flash.modified();
    out.flashMode = _flash.busyUntil() != INT64_MAX ? "busy" : _flash.arrayMode() ? "read" : "command";
    out.flashVendor = _config.flashId == NeoGSConfig::FlashId::AMD ? "AMD" : "ST";
    out.flashWriteMode = kWriteModes[static_cast<int>(_config.flashWrite) % 3];
    out.flashPersistPath = _flashPersistPath;
    out.gscfg0 = _gscfg0;
    out.clockHz = cardClockHz();
    for (int w = 0; w < 4; w++)
    {
        out.pages[w] = _mem.page(w);
        out.windowFlash[w] = _mem.isFlash(w);
    }
    out.mpag = _mem.lastMpag();
    out.mpagex = _mem.lastMpagEx();
    out.extendedPaging = _mem.extendedPaging();
    out.ledOn = ledOn();
    out.readyForCommands = isReadyForCommands();
    out.dacLeft = dacLevel(false);
    out.dacRight = dacLevel(true);
    out.intEnable = _irq.enable();
    out.intRequest = _irq.readRequest();
    out.timFreq = _irq.timFreq();
    out.sctrl = _spi.readSctrl();
    out.sdPresent = sdCardPresent();
    out.sdWriteMode = kWriteModes[static_cast<int>(_config.sdWrite) % 3];
    out.sdWriteProtect = _sdWriteProtect;
    if (_sd)
    {
        out.sdInitialized = _sd->initialized();
        out.sdState = _sd->stateName();
        out.sdMode = _sd->modeName();
        out.sdLastCommand = _sd->lastCommand();
        out.sdLastArgument = _sd->lastArgument();
    }
    if (out.sdPresent)
    {
        out.sdPath = sdCardImage();
        out.sdSdhc = _sd->isSdhc();
        out.sdSizeBytes = _sd->sizeBytes();
        out.sdBlocksRead = _sd->blocksRead();
        out.sdBlocksWritten = _sd->blocksWritten();
    }
    out.mp3Fitted = _mp3 != nullptr;
    if (_mp3)
    {
        out.mp3Chip = _mp3->chip() == Vs10xxDecoder::Chip::VS1011 ? "VS1011" : "VS1001";
        out.mp3Running = _mp3->running();
        out.mp3Dreq = _mp3->running() && _mp3->inputFill() + Vs10xxDecoder::DREQ_FREE <= Vs10xxDecoder::INPUT_FIFO;
        out.mp3Rate = _mp3->streamRate();
        out.mp3Channels = _mp3->streamChannels();
        out.mp3Frames = _mp3->framesDecoded();
        out.mp3DecodeSeconds = _mp3->streamRate() ? static_cast<uint32_t>(_mp3->samplesPlayed() / _mp3->streamRate()) : 0;
        out.mp3InputFill = _mp3->inputFill();
        out.mp3PcmQueued = _mp3->pcmQueued();
        out.mp3SamplesPlayed = _mp3->samplesPlayed();
        out.mp3BytesReceived = _mp3->bytesReceived();
        out.mp3Gain = _config.mp3Gain;
        for (int r = 0; r < 16; r++)
            out.mp3Sci[r] = _mp3->reg(r);
    }
    // SSTAT as the card's IN (#12) would read it, without the read's SPI catch-up: {0000, MCRDY, SD_WP, SD_DET, DREQ},
    // WP and DET low-active
    out.sstat = static_cast<uint8_t>((_spi.busy(NeoGSSpi::MC, _runner.now()) ? 0 : 0x08) | (_sdWriteProtect ? 0 : 0x04) |
                                     (out.sdPresent ? 0 : 0x02) | (out.mp3Dreq ? 0x01 : 0));
    out.dmaSelect = _dma.moduleSelect();
    for (int m = 0; m < 3; m++)
    {
        out.dmaRunning[m] = _dma.running(static_cast<NeoGSDma::Module>(m));
        out.dmaAddress[m] = _dma.address(static_cast<NeoGSDma::Module>(m));
    }
    {
        static const char* kModes[] = {"off", "watch", "divert"};
        static const char* kPending[] = {"none", "read", "write"};
        out.zxMode = kModes[static_cast<int>(_zx.mode())];
        out.zxOverlayInstalled = _zx.installed();
        out.zxHostMemoryBus = zxHostMemoryBus();
        out.zxReadLatch = _zx.readLatch();
        out.zxNextByte = _zx.nextReadByte();
        out.zxPending = kPending[static_cast<int>(_zx.pending())];
        out.zxPendingAddress = _zx.pendingAddress();
        out.zxBytesRead = _zx.bytesRead();
        out.zxBytesWritten = _zx.bytesWritten();
        out.zxBytesDropped = _zx.bytesDropped();
        out.zxWaitTStates = _zx.waitTStates();
        out.zxLateStarts = _zx.lateStarts();
        out.zxLateStartUnits = _zx.lateStartUnits();
        out.zxWatchSetting = _zx.watchAlways() ? "always" : "selected";
        out.zxWatchFrames = _zx.watchFrames();
        out.zxWatchFramesLeft = _zx.watchFramesLeft();
    }
    return true;
}

void SoundChip_NeoGS::collectStats(GSStatsWriter& sections) const
{
    NeoGSStateInfo s;
    neogsState(s);

    GSStatsWriter card = sections.Child("card");
    card.State("clock_hz", s.clockHz);
    card.State("gscfg0", s.gscfg0);
    StateNode pages = StateNode::Array();
    StateNode windowFlash = StateNode::Array();
    for (int w = 0; w < 4; w++)
    {
        pages.push(s.pages[w]);
        windowFlash.push(s.windowFlash[w]);
    }
    card.State("pages", std::move(pages));
    card.State("window_flash", std::move(windowFlash));
    card.State("mpag", s.mpag);
    card.State("led", s.ledOn);
    card.Counter("clock_switches", _counters.clockSwitches);

    GSStatsWriter interrupts = sections.Child("interrupts");
    interrupts.State("enable", s.intEnable);
    interrupts.State("request", s.intRequest);
    interrupts.State("tim_freq", s.timFreq);
    GSStatsWriter bySource = interrupts.Child("by_source");
    bySource.Counter("timer", _counters.interrupts[0]);
    bySource.Counter("sd_dma", _counters.interrupts[1]);
    bySource.Counter("mp3_dma", _counters.interrupts[2]);
    bySource.Counter("none", _counters.interruptsNoSource);

    GSStatsWriter audio = sections.Child("audio");
    audio.State("mode", (s.gscfg0 & NeoGSSound::CFG_8CHANS) ? "8ch" : (s.gscfg0 & NeoGSSound::CFG_PAN4CH) ? "pan4ch" : "4ch");
    GSStatsWriter level = audio.Child("dac_level");
    level.State("left", s.dacLeft);
    level.State("right", s.dacRight);

    // DMA as transactions (§4.7)
    GSStatsWriter dma = sections.Child("dma");
    static constexpr const char* kModules[3] = {"zx", "sd", "mp3"};
    for (int m = 0; m < 3; m++)
    {
        const NeoGSDma::Counters& c = _dma.counters(static_cast<NeoGSDma::Module>(m));
        GSStatsWriter module = dma.Child(kModules[m]);
        module.State("selected", s.dmaSelect == m + 1);
        module.State("running", s.dmaRunning[m]);
        module.State("address", s.dmaAddress[m] & 0x1FFFFF);
        module.State("page", (s.dmaAddress[m] & 0x1FFFFF) >> 14);
        module.Counter("starts", c.starts);
        module.Counter("completions", c.completions);
        if (m != NeoGSDma::ZX)
        {
            module.Counter("bytes", c.bytes);
            module.Counter("aborts", c.aborts);
            module.Counter("stall_clocks", c.stallClocks);
            GSStatsWriter last = module.Child("last");
            last.State("address", c.lastAddress);
            last.State("bytes", c.lastBytes);
        }
        if (m == NeoGSDma::SD)
            module.Counter("errors", c.errors);
    }
    GSStatsWriter zx = dma.Child("zx");
    zx.State("mode", s.zxMode);
    zx.State("overlay_installed", s.zxOverlayInstalled);
    zx.State("read_latch", s.zxReadLatch);
    zx.State("pending", s.zxPending);
    zx.State("pending_address", s.zxPendingAddress);
    zx.Counter("bytes_read", s.zxBytesRead);
    zx.Counter("bytes_written", s.zxBytesWritten);
    zx.Counter("bytes_dropped", s.zxBytesDropped);
    zx.Counter("wait_tstates", s.zxWaitTStates);
    zx.Counter("late_starts", s.zxLateStarts);
    zx.Counter("late_start_units", s.zxLateStartUnits);
    zx.State("watch_setting", s.zxWatchSetting);
    zx.State("watch_frames", s.zxWatchFrames);
    zx.State("watch_frames_left", s.zxWatchFramesLeft);

    GSStatsWriter spi = sections.Child("spi");
    spi.State("sctrl", s.sctrl);
    static constexpr const char* kMasters[3] = {"sd", "mc", "md"};
    for (int m = 0; m < 3; m++)
    {
        const NeoGSSpi::Master master = static_cast<NeoGSSpi::Master>(m);
        GSStatsWriter w = spi.Child(kMasters[m]);
        w.Counter("bytes", _spi.counters(master).bytes);
        w.Counter("restarts", _spi.counters(master).restarts);
        w.State("last_tx", _spi.state(master).tx);
        w.State("last_rx", _spi.state(master).rx);
    }

    GSStatsWriter sd = sections.Child("sd");
    sd.State("present", s.sdPresent);
    sd.State("path", s.sdPath);
    sd.State("type", s.sdPresent ? (s.sdSdhc ? "sdhc" : "sdsc") : "");
    sd.State("size_bytes", s.sdSizeBytes);
    sd.State("initialized", s.sdInitialized);
    sd.State("write_mode", s.sdWriteMode);
    sd.State("write_protect", s.sdWriteProtect);
    if (_sd)
    {
        const SdCardSpi::Counters& c = _sd->counters();
        GSStatsWriter commands = sd.Child("commands");
        for (int i = 0; i < 64; i++)
        {
            if (c.commands[i])
                commands.Counter("cmd" + std::to_string(i), c.commands[i]);
            if (c.appCommands[i])
                commands.Counter("acmd" + std::to_string(i), c.appCommands[i]);
        }
        sd.Counter("illegal_commands", c.illegal);
        sd.Counter("crc_errors", c.crcErrors);
        sd.Counter("write_errors", c.writeErrors);
        sd.Counter("out_of_range", c.outOfRange);
    }
    sd.Counter("blocks_read", s.sdBlocksRead);
    sd.Counter("blocks_written", s.sdBlocksWritten);
    sd.Counter("inserts", _counters.sdInserts);
    sd.Counter("ejects", _counters.sdEjects);

    if (_mp3)
    {
        const Vs10xxDecoder::Counters& c = _mp3->counters();
        GSStatsWriter mp3 = sections.Child("mp3");
        mp3.State("chip", s.mp3Chip);
        mp3.State("running", s.mp3Running);
        mp3.State("dreq", s.mp3Dreq);
        mp3.State("rate", s.mp3Rate);
        mp3.State("channels", s.mp3Channels);
        mp3.State("bitrate_kbps", _mp3->bitrateKbps());
        mp3.State("input_fill", static_cast<uint64_t>(s.mp3InputFill));
        mp3.State("pcm_queued", static_cast<uint64_t>(s.mp3PcmQueued));
        mp3.State("gain", s.mp3Gain);
        mp3.Counter("bytes_received", s.mp3BytesReceived);
        mp3.Counter("frames_decoded", s.mp3Frames);
        mp3.Counter("samples_played", s.mp3SamplesPlayed);
        mp3.Counter("bytes_while_busy", c.bytesWhileBusy);
        mp3.Counter("bytes_dropped", c.bytesDropped);
        mp3.Counter("resync_bytes", c.resyncBytes);
        mp3.Counter("underruns", c.underruns);
        mp3.Counter("control_reads", c.controlReads);
        mp3.Counter("control_writes", c.controlWrites);
    }

    const Flash29F040B::Counters& f = _flash.counters();
    GSStatsWriter flash = sections.Child("flash");
    flash.State("title", s.flashTitle);
    flash.State("modified", s.flashModified);
    flash.State("write_mode", s.flashWriteMode);
    flash.State("persist_path", s.flashPersistPath);
    flash.State("busy", std::string(s.flashMode) == "busy");
    flash.Counter("bytes_programmed", f.bytesProgrammed);
    flash.Counter("program_failures", f.programFailures);
    flash.Counter("sectors_erased", f.sectorsErased);
    flash.Counter("chip_erases", f.chipErases);
    flash.Counter("saves", _counters.flashSaves);
}

bool SoundChip_NeoGS::saveFlash()
{
    if (!_flashLoaded || _flashPersistPath.empty())
        return false;
    if (!FileHelper::SaveBufferToFile(_flashPersistPath, _flash.data(), Flash29F040B::SIZE))
    {
        MLOGWARNING("NeoGS: cannot save the flash to '%s'", FileHelper::PrintablePath(_flashPersistPath).c_str());
        return false;
    }
    _flash.clearModified();
    _counters.flashSaves++;
    MLOGINFO("NeoGS: flash saved to '%s'", FileHelper::PrintablePath(_flashPersistPath).c_str());
    return true;
}

/// endregion </Reset and boot>

/// region <Runner hooks and events>

void SoundChip_NeoGS::scheduleTimer(int64_t tickCrystal)
{
    // The tick reaches the controller through a synchroniser on the card clock
    _nextTimerCrystal = tickCrystal;
    _timerStrobeAt = crystalToTicks(tickCrystal) + TIMER_SYNC_CYCLES * _ticksPerCycle;
}

void SoundChip_NeoGS::reschedule()
{
    int64_t next = std::min({_timerStrobeAt, _extraStrobeAt, crystalToTicks(_nextDacCrystal), _dma.nextEvent(), _zx.nextEvent()});
    if (_resetRequest != ResetKind::None)
        next = _runner.now();
    _runner.setNextEvent(next);
}

void SoundChip_NeoGS::runEvents(int64_t now)
{
    if (_resetRequest != ResetKind::None)
    {
        const ResetKind kind = _resetRequest;
        _resetRequest = ResetKind::None;
        if (kind == ResetKind::Cold)
            coldBoot();
        else
            fpgaReset();
        return;
    }

    auto timerStrobe = [this]()
    {
        _activityCounters.interruptPeriods++;
        if (_irq.readRequest() & NeoGSInterrupts::REQ_TIMER)
            _activityCounters.interruptsCoalesced++; // a pending request absorbs the tick
        _irq.raise(NeoGSInterrupts::REQ_TIMER);
    };

    if (now >= _extraStrobeAt)
    {
        timerStrobe();
        _extraStrobeAt = kNever;
    }

    while (now >= _timerStrobeAt)
    {
        timerStrobe();
        scheduleTimer(NeoGSInterrupts::nextTickCrystal(_irq.timFreq(), _nextTimerCrystal));
    }

    while (now >= crystalToTicks(_nextDacCrystal))
    {
        dacSideEvent(_nextDacCrystal);
        _nextDacCrystal += CRYSTAL_PER_DAC_SIDE;
    }

    if (now >= _dma.nextEvent())
    {
        // The bus analyzer sees the DMA's bytes as the card DMA's
        const bool tap = _sdTap.Active() || _sdiTap.Active();
        if (tap) [[unlikely]]
        {
            _sdTap.SetSource(BusSource::CardDma);
            _sdiTap.SetSource(BusSource::CardDma);
        }
        _dma.run(now);
        if (tap) [[unlikely]]
        {
            _sdTap.SetSource(BusSource::CardCpu);
            _sdiTap.SetSource(BusSource::CardCpu);
        }
    }
    if (now >= _zx.nextEvent())
        _zx.run(now);

    reschedule();
}

// Inside an idle-loop sleep (GSCardRunner): the timer ticks and mixer sides before `end` at once. Quiet only while
// each mixer side recomputes the level it already holds and the output already carries it (the samples and volumes
// cannot change while the CPU sleeps); the CPU cannot take the timer INT, so a tick only counts and keeps the
// request raised. Anything else due before `end` (a reset, the TIM_FREQ edge, DMA, ZX-DMA): one by one
bool SoundChip_NeoGS::sleepQuietEventsBefore(int64_t end)
{
    if (_resetRequest != ResetKind::None || _extraStrobeAt < end || _dma.nextEvent() < end || _zx.nextEvent() < end)
        return false;
    if (mixerLevel(false) != _outL || mixerLevel(true) != _outR)
        return false;
    if (_hostGainDirty || (!_hostGainUnity && (hostMixerLevel(false) != _hostOutL || hostMixerLevel(true) != _hostOutR)))
        return false;
    if (_frameTicks > 0)
    {
        int32_t left = 0;
        int32_t right = 0;
        listeningMix(left, right);
        if (left != _audio.lastLeft() || right != _audio.lastRight())
            return false;
    }

    constexpr int64_t dacSideTicks = CRYSTAL_PER_DAC_SIDE * TICKS_PER_CRYSTAL;
    const int64_t firstDac = crystalToTicks(_nextDacCrystal);
    if (firstDac < end)
        _nextDacCrystal += ((end - 1 - firstDac) / dacSideTicks + 1) * CRYSTAL_PER_DAC_SIDE;

    if (_timerStrobeAt < end)
    {
        // The first tick may follow a TIM_FREQ change off the period grid; the rest are on it
        _activityCounters.interruptPeriods++;
        if (_irq.readRequest() & NeoGSInterrupts::REQ_TIMER)
            _activityCounters.interruptsCoalesced++;
        _irq.raise(NeoGSInterrupts::REQ_TIMER);
        scheduleTimer(NeoGSInterrupts::nextTickCrystal(_irq.timFreq(), _nextTimerCrystal));
        if (_timerStrobeAt < end)
        {
            const int64_t periodCrystal = NeoGSInterrupts::tickPeriodCrystal(_irq.timFreq());
            const int64_t ticks = (end - 1 - _timerStrobeAt) / (periodCrystal * TICKS_PER_CRYSTAL) + 1;
            _activityCounters.interruptPeriods += static_cast<uint64_t>(ticks);
            _activityCounters.interruptsCoalesced += static_cast<uint64_t>(ticks);
            scheduleTimer(_nextTimerCrystal + ticks * periodCrystal);
        }
    }
    reschedule();
    return true;
}

void SoundChip_NeoGS::onNmiAccepted()
{
    _nmiPending = false;
    _activityCounters.nmisAccepted++;
    traceEvent(GSTraceSide::Interrupt, 0, 0, false, 0, GSTraceFlags::kNmi);
}

void SoundChip_NeoGS::onIntAccepted()
{
    // The acknowledge clears the request it served (priority at its M1)
    const uint8_t vector = _irq.vector();
    const uint8_t pending = static_cast<uint8_t>(_irq.readRequest() & _irq.enable());
    _irq.acknowledge();
    _activityCounters.interruptsAccepted++;
    // The request the acknowledge served: the lowest pending bit (NeoGSInterrupts::priority)
    if (pending & NeoGSInterrupts::REQ_TIMER)
        _counters.interrupts[0]++;
    else if (pending & NeoGSInterrupts::REQ_SD_DMA)
        _counters.interrupts[1]++;
    else if (pending & NeoGSInterrupts::REQ_MP3_DMA)
        _counters.interrupts[2]++;
    else
        _counters.interruptsNoSource++;
    traceEvent(GSTraceSide::Interrupt, 0, vector, false);
}

/// endregion </Runner hooks and events>

/// region <Audio>

void SoundChip_NeoGS::dacSideEvent(int64_t crystal)
{
    // The mixer computes one side per 320 crystal clocks, alternately; the
    // side whose turn starts on a timer boundary (multiple of 640) is right
    const bool right = ((crystal / CRYSTAL_PER_DAC_SIDE) & 1) == 0;
    const int32_t level = mixerLevel(right);
    if (right)
        _outR = level;
    else
        _outL = level;
    if (!_hostGainUnity)
        (right ? _hostOutR : _hostOutL) = hostMixerLevel(right);

    if (_frameTicks <= 0)
        return;
    const int64_t eventTicks = crystalToTicks(crystal);
    const int64_t position = eventTicks / TICKS_PER_CRYSTAL - _frameStartTicks / TICKS_PER_CRYSTAL;
    int32_t left = 0;
    int32_t right_ = 0;
    listeningMix(left, right_);
    if (_audio.set(position, blipFrameLength(), left, right_, !_synthesisSuppressed))
        _frameHadActivity = true;
}

void SoundChip_NeoGS::listeningMix(int32_t& left, int32_t& right) const
{
    // The listening choice: as on the board, the classic GS's 50% cross-feed
    // (the opposite side at half level, scaled so both sides full stays full)
    // or mono
    // The mixer's channel volumes (host-side) replace the board's sides while any is not unity
    const int32_t outL = _hostGainUnity ? _outL : _hostOutL;
    const int32_t outR = _hostGainUnity ? _outR : _hostOutR;
    left = outL;
    right = outR;
    if (_stereoMode == NeoGSConfig::StereoMode::GS)
    {
        left = (2 * outL + outR) / 3;
        right = (2 * outR + outL) / 3;
    }
    else if (_stereoMode == NeoGSConfig::StereoMode::Mono)
    {
        left = right = (outL + outR) / 2;
    }
}

void SoundChip_NeoGS::dacCapture(uint16_t addr, uint8_t value)
{
    const int channel = _snd.capture(addr, value, _gscfg0);
    _activityCounters.dacFetches++;
    _activityCounters.lastDacFetchGsCycle = _runner.now();
    _activityCounters.lastDacFetchFrame = currentFrameNumber();
    traceEvent(GSTraceSide::DacFetch, addr, value, false, static_cast<uint8_t>(channel));
    if (_debugHooks) [[unlikely]]
        _debugHooks->onEvent(GSCardEvent::DacFetch, static_cast<uint16_t>(channel), value);
}

/// endregion </Audio>

/// region <Frame lifecycle and host sync>

bool SoundChip_NeoGS::zxHostNowUnits(int64_t& now) const
{
    return GSHostClock::targetUnits(_context, TICKS_PER_SECOND, _frameStartZxTacts, _frameStartTicks, now);
}

double SoundChip_NeoGS::zxUnitsPerHostT() const
{
    // Host T-states count at the CPU rate; the ZX tact domain has hardware
    // turbo descaled (EmulatorState::AudioTstate)
    const unsigned ratio = _context ? _context->emulatorState.hw_turbo_ratio_applied : 1u;
    const unsigned den = _context ? _context->emulatorState.ClockDen() : 1u;
    return GSHostClock::unitsPerZxTact(_context, TICKS_PER_SECOND) * den / static_cast<double>(ratio ? ratio : 1u);
}

void SoundChip_NeoGS::zxAddHostWait(uint32_t tStates)
{
    if (_context && _context->pCore && _context->pCore->GetZ80())
        _context->pCore->GetZ80()->AddWaitStates(tStates);
}

bool SoundChip_NeoGS::zxHostMemoryBus() const
{
    // The Sprinter's ISA ZX-bus adapter passes I/O cycles only: the module never sees a host memory access (it stays
    // selected or running, as on such a board). Before the machine's decoder exists: assume the machine's own ZX-bus;
    // SoundManager re-checks once the card is attached (onHostBusChanged)
    return !(_context && _context->pPortDecoder) || _context->pPortDecoder->ZxBusMemoryCycles();
}

bool SoundChip_NeoGS::zxInstall(bool installed)
{
    if (!_context || !_context->pCore)
        return false;
    if (!installed)
    {
        _context->pCore->RemoveBusOverlay(&_zx);
        return true;
    }
    return _context->pCore->AddBusOverlay(&_zx);
}

void SoundChip_NeoGS::zxLateStart(int64_t units)
{
    if (_zxLateStartLogged)
        return;
    _zxLateStartLogged = true;
    MLOGWARNING("NeoGS: ZX-DMA started while not watched; seen %.1f us late (raise [NGS] ZxDmaWatchFrames or set "
                "ZxDmaWatch=always). Further late starts are counted, not logged.",
                static_cast<double>(units) / (TICKS_PER_SECOND / 1e6));
}

void SoundChip_NeoGS::dmaRamWritten(uint32_t offset, uint32_t length)
{
    if (_analysis) [[unlikely]]
        _analysis->BusMaster(GSCardAnalysis::SdDma, offset, length, true);
    if (!_debugHooks) [[likely]]
        return;
    const uint8_t* ram = _mem.ram();
    const size_t size = _mem.ramSize();
    for (uint32_t i = 0; i < length; i++)
    {
        const uint32_t at = static_cast<uint32_t>((offset + i) % size);
        _debugHooks->onBusMasterWrite(NeoGSDma::SD, static_cast<uint8_t>(at / NeoGSMemory::PAGE_SIZE),
                                      static_cast<uint16_t>(at % NeoGSMemory::PAGE_SIZE), ram[at]);
    }
}

void SoundChip_NeoGS::zxRamWritten(uint32_t offset, uint8_t value)
{
    if (_analysis) [[unlikely]]
        _analysis->BusMaster(GSCardAnalysis::ZxDma, offset, 1, true);
    if (_debugHooks) [[unlikely]]
        _debugHooks->onBusMasterWrite(NeoGSDma::ZX, static_cast<uint8_t>(offset / NeoGSMemory::PAGE_SIZE),
                                      static_cast<uint16_t>(offset % NeoGSMemory::PAGE_SIZE), value);
}

void SoundChip_NeoGS::zxTrace(bool write, uint32_t address, uint8_t value, uint32_t waitT, bool dropped)
{
    if (!_portTrace.isCapturing() && !_zxDmaTrace.isCapturing())
        return;
    GSTraceEvent event;
    event.timestamp = _runner.now();
    event.frameNumber = currentFrameNumber();
    event.port = static_cast<uint16_t>(address);
    event.channel = static_cast<uint8_t>((address >> 16) & 0x1F);
    const Z80* cpu = _context && _context->pCore ? _context->pCore->GetZ80() : nullptr;
    event.pc = cpu ? cpu->m1_pc : 0;
    // The host side (gsporttrace.h): its T-state in the frame at the access end, after the wait, and the wait
    event.iterations = GSTraceEvent::PackZxDmaHost(cpu ? cpu->t : 0, waitT);
    event.value = value;
    event.side = GSTraceSide::ZxDma;
    event.flags = static_cast<uint8_t>((write ? GSTraceFlags::kDirectionOut : 0) | (dropped ? GSTraceFlags::kDropped : 0));
    _portTrace.record(event);
    _zxDmaTrace.record(event);
}

void SoundChip_NeoGS::flush()
{
    int64_t target = 0;
    if (!GSHostClock::targetUnits(_context, TICKS_PER_SECOND, _frameStartZxTacts, _frameStartTicks, target))
        return;
    runTo(target);
}

void SoundChip_NeoGS::catchUpToHost()
{
    // Never past the frame's end (SoundChip_GeneralSound::catchUpToHost); no frame yet: no base. Asked per host
    // instruction: a card already at the target costs a test
    int64_t target = 0;
    if (_frameTicks <= 0 ||
        !GSHostClock::targetUnits(_context, TICKS_PER_SECOND, _frameStartZxTacts, _frameStartTicks, _tightRate, target))
        return;
    target = std::min(target, _frameStartTicks + _frameTicks);
    if (target > _runner.now())
        runTo(target);
}

int64_t SoundChip_NeoGS::hostLead() const
{
    int64_t target = 0;
    return GSHostClock::targetUnits(_context, TICKS_PER_SECOND, _frameStartZxTacts, _frameStartTicks, target)
               ? target - _runner.now()
               : 0;
}

void SoundChip_NeoGS::handleFrameStart()
{
    _frameHadActivity = false;
    logFrame();
    // Nominal base, not the card's actual time: the card ends a frame up to one
    // instruction past it, and that overshoot must not pile up frame after frame.
    // Taken against the previous ZX anchor, so before the anchor moves
    _frameStartTicks = GSHostClock::nextFrameBase(_frameStartTicks, _frameTicks, _runner.now(),
                                                  GSHostClock::zxElapsedSince(_context, _frameStartZxTacts),
                                                  GSHostClock::unitsPerZxTact(_context, TICKS_PER_SECOND));
    _frameStartZxTacts = GSHostClock::currentZxTacts(_context, _frameStartZxTacts);
    _frameTicks = GSHostClock::frameUnits(_context, TICKS_PER_SECOND);

    // A channel volume changed (the mixer's channel layer): both sides again from the latches, the level steps at the
    // frame's start
    if (_hostGainDirty)
    {
        _hostGainDirty = false;
        _hostOutL = hostMixerLevel(false);
        _hostOutR = hostMixerLevel(true);
        if (_frameTicks > 0)
        {
            int32_t left = 0;
            int32_t right = 0;
            listeningMix(left, right);
            if (_audio.set(std::max<int64_t>(0, blipPosition()), blipFrameLength(), left, right, !_synthesisSuppressed))
                _frameHadActivity = true;
        }
    }
}

void SoundChip_NeoGS::handleFrameEnd(size_t expectedSamples)
{
    if (_frameTicks <= 0)
        return;

    _frameEndCatchUp = true;
    runTo(_frameStartTicks + _frameTicks);
    _frameEndCatchUp = false;
    profileFrameEnd(_runner.now(), currentFrameNumber());
    _zx.onFrameEnd();

    int samples = expectedSamples > 0
                      ? static_cast<int>(expectedSamples)
                      : static_cast<int>(std::llround(static_cast<double>(_frameTicks) * static_cast<double>(_sampleRate) / TICKS_PER_SECOND));
    _audio.endFrame(blipFrameLength(), samples, _buffer);
    for (int i = 0; i < samples; i++)
    {
        _buffer[2 * i] = static_cast<int16_t>(std::clamp(std::lround(_couplingL.filter(_buffer[2 * i])), -32768L, 32767L));
        _buffer[2 * i + 1] = static_cast<int16_t>(std::clamp(std::lround(_couplingR.filter(_buffer[2 * i + 1])), -32768L, 32767L));
    }
    _wasActive = _frameHadActivity;
    const uint64_t dmaBytes = _dma.bytesMoved();
    const uint64_t zxDmaBytes = _zx.bytesRead() + _zx.bytesWritten();
    _dmaWasActive = dmaBytes != _dmaBytesSeen;
    _zxDmaWasActive = zxDmaBytes != _zxDmaBytesSeen;
    _dmaBytesSeen = dmaBytes;
    _zxDmaBytesSeen = zxDmaBytes;

    if (_mp3)
    {
        _spi.sync(_runner.now());
        _mp3->advance(_runner.now());
        _mp3WasActive = _mp3->renderFrame(_mp3Buffer, std::clamp(samples, 0, static_cast<int>(MAX_SAMPLES_PER_FRAME)),
                                          _synthesisSuppressed ? 0.0 : _config.mp3Gain);
    }
}

void SoundChip_NeoGS::onEmulatorPaused()
{
    memset(_buffer, 0, _audioDescriptor.memoryBufferSizeInBytes);
    memset(_mp3Buffer, 0, _mp3Descriptor.memoryBufferSizeInBytes);
    _wasActive = false;
    _mp3WasActive = false;
}

uint32_t SoundChip_NeoGS::currentFrameNumber() const
{
    return _context ? static_cast<uint32_t>(_context->emulatorState.frame_counter) : 0;
}

void SoundChip_NeoGS::traceEvent(GSTraceSide side, uint16_t port, uint8_t value, bool isOut, uint8_t channel, uint8_t extraFlags)
{
    if (!_portTrace.isCapturing())
        return;

    GSTraceEvent event;
    event.timestamp = _runner.now();
    event.frameNumber = currentFrameNumber();
    event.port = port;
    event.pc = Z80CpuGetReg(_cpu, Z80CpuRegPc);
    event.value = value;
    event.channel = channel;
    event.side = side;
    event.flags = static_cast<uint8_t>((isOut ? GSTraceFlags::kDirectionOut : 0) | extraFlags);
    _portTrace.record(event);
}

void SoundChip_NeoGS::traceIdle(uint16_t head, int64_t start, uint64_t iterations)
{
    GSTraceEvent event;
    event.timestamp = start;
    event.frameNumber = currentFrameNumber();
    event.pc = head;
    event.side = GSTraceSide::Idle;
    event.iterations = static_cast<uint32_t>(std::min<uint64_t>(iterations, UINT32_MAX));
    _portTrace.record(event);
}

/// endregion </Frame lifecycle and host sync>

/// region <Host ports>

uint8_t SoundChip_NeoGS::portDeviceInMethod(uint16_t port)
{
    switch (port & 0x00FF)
    {
        case 0xB3: // reply byte; the data bit clears after the cycle
            hostPortSync();
            logHostReplyRead(_mb.dataToHost);
            _mb.status &= 0x7F;
            _activityCounters.hostDataRead++;
            traceEvent(GSTraceSide::Host, PORT_DATA, _mb.dataToHost, false);
            GSReportHostEvent(_context, GSCardEvent::HostReplyRead, _mb.dataToHost);
            return _mb.dataToHost;
        case 0xBB: // status: bit 7 data, bit 0 command; bits 6:1 read as 1
            hostPortSync();
            _activityCounters.hostStatusPolls++;
            logHostStatusRead(_mb.status);
            traceEvent(GSTraceSide::Host, PORT_COMMAND, _mb.status | 0x7E, false);
            return _mb.status | 0x7E;
        default:
            return 0xFF; // #33 reads are not driven
    }
}

void SoundChip_NeoGS::portDeviceOutMethod(uint16_t port, uint8_t value)
{
    switch (port & 0x00FF)
    {
        case 0x33:
            // Decoded on d7..d5 exactly (zxbus.v): 100 reset, 010 NMI, 001 LED
            traceEvent(GSTraceSide::Host, PORT_CONTROL, value, true);
            switch (value & 0xE0)
            {
                case 0x80:
                    hostPortSync();
                    logHostReset();
                    resetCard();
                    return;
                case 0x40:
                    hostPortSync();
                    _activityCounters.nmiRequests++;
                    _nmiPending = true;
                    return;
                case 0x20:
                    hostPortSync();
                    _led ^= 1;
                    return;
                default:
                    return;
            }
        case 0xB3:
            hostPortSync();
            traceEvent(GSTraceSide::Host, PORT_DATA, value, true);
            logHostData(value);
            onHostDataWrite(value);
            GSReportHostEvent(_context, GSCardEvent::HostDataWrite, value);
            return;
        case 0xBB:
            hostPortSync();
            traceEvent(GSTraceSide::Host, PORT_COMMAND, value, true);
            logHostCommand(value);
            onHostCommandWrite(value);
            GSReportHostEvent(_context, GSCardEvent::HostCommandWrite, value, -1, this);
            return;
        default:
            return;
    }
}

void SoundChip_NeoGS::onHostDataWrite(uint8_t value)
{
    _activityCounters.hostDataWritten++;
    _activityCounters.dataOverwrites += _mb.status >> 7;
    _mb.dataFromHost = value;
    _mb.status |= 0x80;
    _upload.onData(value, _mem.ramSize());
}

void SoundChip_NeoGS::onHostCommandWrite(uint8_t value)
{
    _activityCounters.hostCommandsReceived++;
    _activityCounters.commandOverwrites += _mb.status & 0x01;
    _mb.commandFromHost = value;
    _mb.status |= 0x01;
    _upload.onCommand(value);
}

uint8_t SoundChip_NeoGS::readStatus()
{
    hostPortSync();
    return _mb.status | 0x7E;
}

uint8_t SoundChip_NeoGS::readData()
{
    hostPortSync();
    logHostReplyRead(_mb.dataToHost, true);
    noteAutomationRead(_mb.dataToHost);
    _mb.status &= 0x7F;
    return _mb.dataToHost;
}

void SoundChip_NeoGS::sendCommand(uint8_t command)
{
    hostPortSync();
    logHostCommand(command, true);
    onHostCommandWrite(command);
}

void SoundChip_NeoGS::sendData(uint8_t data)
{
    hostPortSync();
    logHostData(data, true);
    onHostDataWrite(data);
}

void SoundChip_NeoGS::triggerNMI()
{
    hostPortSync();
    _activityCounters.nmiRequests++;
    _nmiPending = true;
}

/// endregion </Host ports>

/// region <Card-side ports>

uint8_t SoundChip_NeoGS::cardIn(uint16_t port)
{
    const uint8_t low = static_cast<uint8_t>(port);
    if (low & 0xC0)
        return 0xFF; // CPLD ports: the bus floats after configuration

    const uint8_t p = low & 0x3F;
    const int64_t now = _runner.now();
    uint8_t value = 0xFF;
    // The mailbox command and status (only the host changes them) and GSCFG0 are plain reads; the status read's
    // one-time readiness latch is not, nor any other port
    if (!(p == P_ZXCMD || p == P_GSCFG0 || (p == P_ZXSTAT && _ready)))
        _busEffects++;

    switch (p)
    {
        case P_ZXCMD:
            _activityCounters.cardCommandsRead++;
            value = _mb.commandFromHost;
            break;
        case P_ZXDATRD:
            _activityCounters.cardDataIn++;
            _mb.status &= 0x7F;
            value = _mb.dataFromHost;
            break;
        case P_ZXSTAT:
            _activityCounters.cardStatusPolls++;
            value = static_cast<uint8_t>(_mb.status | 0x7E);
            // The v1.11 main ROM's command poll loop (neogs-tdd.md §7.1)
            if (!_ready && _mainRomV111 && Z80CpuInstructionPc(_cpu) == MAIN_ROM_COMINT && _gscfg0 == GSCFG0_MAIN_ROM &&
                _mem.page(0) == 0)
                _ready = true;
            break;
        case P_CLRCBIT:
            _activityCounters.cardCommandAcks++;
            _mb.status &= 0xFE;
            break;
        case P_DAMNPORT1:
            _mb.status = static_cast<uint8_t>((_mb.status & 0x7F) | ((~_mem.page(2) & 0x01) << 7));
            break;
        case P_DAMNPORT2:
            _mb.status = static_cast<uint8_t>((_mb.status & 0xFE) | _port09Bit5);
            break;
        case P_INTREQ:
            value = _irq.readRequest();
            break;
        case P_GSCFG0:
            value = _gscfg0;
            break;
        case P_SCTRL:
            _spi.sync(now);
            value = _spi.readSctrl();
            break;
        case P_SSTAT:
        {
            _spi.sync(now);
            const bool mcReady = !_spi.busy(NeoGSSpi::MC, now);
            const bool sdPresent = sdCardPresent();
            const bool dreq = _mp3 && _mp3->dreq(now);
            // {0000, MCRDY, SD_WP, SD_DET, DREQ}; WP and DET are low-active switches
            value = static_cast<uint8_t>((mcReady ? 0x08 : 0) | (_sdWriteProtect ? 0 : 0x04) |
                                         (sdPresent ? 0 : 0x02) | (dreq ? 0x01 : 0));
            break;
        }
        case P_SD_SEND: // SD_READ
            _spi.sync(now);
            value = _spi.received(NeoGSSpi::SD);
            break;
        case P_SD_RSTR: // last byte, and a new exchange sending #FF
            _spi.sync(now);
            value = _spi.received(NeoGSSpi::SD);
            _spi.start(NeoGSSpi::SD, 0xFF, now, _ticksPerCycle);
            break;
        case P_MC_SEND: // MC_READ
            _spi.sync(now);
            value = _spi.received(NeoGSSpi::MC);
            break;
        case P_DMA_MOD:
            value = _dma.moduleSelect();
            break;
        default:
            if (p >= P_DMA_HAD && p <= P_DMA_CST)
                value = _dma.readRegister(p - P_DMA_HAD);
            break;
    }

    traceEvent(GSTraceSide::GsInternal, p, value, false);
    return value;
}

void SoundChip_NeoGS::cardOut(uint16_t port, uint8_t value)
{
    const uint8_t low = static_cast<uint8_t>(port);
    if (low & 0xC0)
    {
        // CPLD: #80 is its FPGA reconfiguration port - the card restarts from
        // scratch (the flasher's last instruction)
        if (low == 0x80)
            requestReset(ResetKind::Cold);
        return;
    }

    const uint8_t p = low & 0x3F;
    const int64_t now = _runner.now();
    traceEvent(GSTraceSide::GsInternal, p, value, true);

    switch (p)
    {
        case P_MPAG:
            _mem.writeMpag(value);
            return;
        case P_MPAGEX:
            _mem.writeMpagEx(value);
            return;
        case P_ZXCMD: // LED
            _led = static_cast<uint8_t>(value & 1);
            return;
        case P_ZXDATWR:
            _activityCounters.cardDataOut++;
            _activityCounters.dataOverwrites += _mb.status >> 7;
            _mb.dataToHost = value;
            _mb.status |= 0x80;
            return;
        case P_CLRCBIT:
            _activityCounters.cardCommandAcks++;
            _mb.status &= 0xFE;
            return;
        case P_DAMNPORT1:
            _mb.status = static_cast<uint8_t>((_mb.status & 0x7F) | ((~_mem.page(2) & 0x01) << 7));
            return;
        case P_DAMNPORT2:
            _mb.status = static_cast<uint8_t>((_mb.status & 0xFE) | _port09Bit5);
            return;
        case P_INTENA:
            _irq.writeEnable(value);
            return;
        case P_INTREQ:
            _irq.writeRequest(value);
            return;
        case P_TIM_FREQ:
        {
            const int64_t crystal = crystalNow();
            if (_irq.writeTimFreq(value, crystal))
                _extraStrobeAt = now + TIMER_SYNC_CYCLES * _ticksPerCycle;
            scheduleTimer(NeoGSInterrupts::nextTickCrystal(_irq.timFreq(), crystal));
            reschedule();
            return;
        }
        case P_GSCFG0:
            writeGscfg0(value);
            // The card's own write (a reset's GSCFG0 is the reset event)
            if (_debugHooks) [[unlikely]]
                _debugHooks->onEvent(GSCardEvent::ConfigWrite, 0, value);
            return;
        case P_SCTRL:
            writeSctrl(value);
            return;
        case P_SD_SEND:
            _spi.start(NeoGSSpi::SD, value, now, _ticksPerCycle);
            return;
        case P_SD_RSTR: // MD_SEND
            _spi.start(NeoGSSpi::MD, value, now, _ticksPerCycle);
            return;
        case P_MC_SEND:
            _spi.start(NeoGSSpi::MC, value, now, _ticksPerCycle);
            return;
        case P_DMA_MOD:
            _dma.writeModuleSelect(value);
            _zx.onModuleSelectWritten();
            return;
        default:
            break;
    }

    if ((p >= P_VOL1 && p <= P_VOL4) || (p >= P_VOL5 && p <= P_VOL8))
    {
        // VOL1-VOL8: always stored, bits 5:0
        const int channel = (p >= P_VOL5) ? 4 + (p - P_VOL5) : (p - P_VOL1);
        _snd.setVolume(channel, value);
        if (p == P_VOL4)
            _port09Bit5 = static_cast<uint8_t>((value >> 5) & 1);
        _activityCounters.volumeLatchWrites++;
        return;
    }

    if (p >= P_PG0 && p <= P_PG3)
    {
        _mem.writePage(p - P_PG0, value);
        return;
    }

    if (p >= P_DMA_HAD && p <= P_DMA_CST)
    {
        _spi.sync(now); // the SD module shares the SD master
        const bool zxWasRunning = _dma.running(NeoGSDma::ZX);
        _dma.writeRegister(p - P_DMA_HAD, value, now);
        if (p == P_DMA_CST && _dma.moduleSelect() == 1)
            _zx.onControlWritten(zxWasRunning, now);
        reschedule();
    }
}

/// endregion </Card-side ports>

/// region <Z80 bus callbacks>

uint8_t SoundChip_NeoGS::memReadCb(Z80CPU* /*cpu*/, uint16_t addr, int /*m1State*/, void* userData)
{
    return static_cast<SoundChip_NeoGS*>(userData)->readMem(addr);
}

void SoundChip_NeoGS::memWriteCb(Z80CPU* /*cpu*/, uint16_t addr, uint8_t value, void* userData)
{
    auto* self = static_cast<SoundChip_NeoGS*>(userData);
    self->_busEffects++;
    self->_mem.write(addr, value, self->_runner.now());
}

uint8_t SoundChip_NeoGS::portReadCb(Z80CPU* /*cpu*/, uint16_t port, void* userData)
{
    return static_cast<SoundChip_NeoGS*>(userData)->cardIn(port);
}

void SoundChip_NeoGS::portWriteCb(Z80CPU* /*cpu*/, uint16_t port, uint8_t value, void* userData)
{
    static_cast<SoundChip_NeoGS*>(userData)->_busEffects++;
    static_cast<SoundChip_NeoGS*>(userData)->cardOut(port, value);
}

uint8_t SoundChip_NeoGS::intVectorCb(Z80CPU* /*cpu*/, void* userData)
{
    return static_cast<SoundChip_NeoGS*>(userData)->_irq.vector();
}

void SoundChip_NeoGS::runToDebug(int64_t target)
{
    beginRun();
    _runner.runToDebug(target, _debugHooks);
    endRecordedRun(_runner.now());
}

void SoundChip_NeoGS::runToRecord(int64_t target)
{
    beginRun();
    _runner.runToRecord(target);
    endRecordedRun(_runner.now());
}

void SoundChip_NeoGS::beginRun()
{
    // The timer's grid: its next strobe and its period now (ticks)
    const int64_t period = NeoGSInterrupts::tickPeriodCrystal(_irq.timFreq()) * TICKS_PER_CRYSTAL;
    beginRecordedRun(_runner.now(), _timerStrobeAt, period, _ticksPerCycle, _context && _context->ttdReplayActive);
}

void SoundChip_NeoGS::profileStep(uint16_t pc)
{
    const Z80CpuRegisterFile* r = Z80CpuRegisterFilePtr(_cpu);
    _profiler.Step(pc, r->sp, _mem.peek(pc), _mem.peek(static_cast<uint16_t>(pc + 1)), _runner.now(),
                   (r->halted & 1) != 0, _ticksPerCycle);
}

void SoundChip_NeoGS::profileInterrupt(bool nmi, int64_t ackUnits)
{
    const Z80CpuRegisterFile* r = Z80CpuRegisterFilePtr(_cpu);
    const uint16_t ret = static_cast<uint16_t>(_mem.peek(r->sp) | (_mem.peek(static_cast<uint16_t>(r->sp + 1)) << 8));
    _profiler.Interrupt(nmi, _runner.now(), ackUnits, r->pc, r->sp, ret, _ticksPerCycle);
}

bool SoundChip_NeoGS::setDebugHooks(IGSDebugHooks* hooks)
{
    if (!_cpu)
        return false;
    _debugHooks = hooks;
    bindBus();
    return true;
}

void SoundChip_NeoGS::bindBus()
{
    if (_debugHooks)
    {
        Z80CpuSetMemoryBus(_cpu, &SoundChip_NeoGS::memReadDebugCb, this, &SoundChip_NeoGS::memWriteDebugCb, this);
        Z80CpuSetPortBus(_cpu, &SoundChip_NeoGS::portReadDebugCb, this, &SoundChip_NeoGS::portWriteDebugCb, this);
        return;
    }
    if (_analysis)
        Z80CpuSetMemoryBus(_cpu, &SoundChip_NeoGS::memReadAnalysisCb, this, &SoundChip_NeoGS::memWriteAnalysisCb, this);
    else
        Z80CpuSetMemoryBus(_cpu, &SoundChip_NeoGS::memReadCb, this, &SoundChip_NeoGS::memWriteCb, this);
    Z80CpuSetPortBus(_cpu, &SoundChip_NeoGS::portReadCb, this, &SoundChip_NeoGS::portWriteCb, this);
}

// Analysis bus (gscardanalysis.h): the plain access, then the mark on the physical byte the window maps (flash or RAM)
uint8_t SoundChip_NeoGS::memReadAnalysisCb(Z80CPU* cpu, uint16_t addr, int m1State, void* userData)
{
    const uint8_t value = memReadCb(cpu, addr, m1State, userData);
    static_cast<SoundChip_NeoGS*>(userData)->analysisRead(cpu, addr, value, m1State);
    return value;
}

void SoundChip_NeoGS::memWriteAnalysisCb(Z80CPU* cpu, uint16_t addr, uint8_t value, void* userData)
{
    auto* self = static_cast<SoundChip_NeoGS*>(userData);
    // Where the byte goes is decided before the write (a flash command may re-point the windows)
    const int window = addr >> 14;
    const bool flash = self->_mem.isFlash(window);
    const bool landed = !flash && self->_mem.ramWritable(window);
    const uint32_t offset = self->_mem.physical(addr);
    memWriteCb(cpu, addr, value, userData);
    self->_analysis->CpuWrite(flash ? GSCardAnalysis::Rom : GSCardAnalysis::Ram, offset, landed);
}

void SoundChip_NeoGS::analysisRead(Z80CPU* cpu, uint16_t addr, uint8_t value, int m1State)
{
    const GSCardAnalysis::Space space = _mem.isFlash(addr >> 14) ? GSCardAnalysis::Rom : GSCardAnalysis::Ram;
    const uint32_t offset = _mem.physical(addr);
    _analysis->CpuRead(space, offset, addr, value, m1State, cpu);
    if ((addr & 0xE000) == 0x6000)
        _analysis->DacRead(space, offset);
}

void SoundChip_NeoGS::analysisWrite(uint16_t addr)
{
    const int window = addr >> 14;
    const bool flash = _mem.isFlash(window);
    _analysis->CpuWrite(flash ? GSCardAnalysis::Rom : GSCardAnalysis::Ram, _mem.physical(addr),
                        !flash && _mem.ramWritable(window));
}

void SoundChip_NeoGS::analysisIdle(uint16_t head)
{
    _analysis->IdleLoop(_mem.isFlash(head >> 14) ? GSCardAnalysis::Rom : GSCardAnalysis::Ram, _mem.physical(head));
}

// Debug bus (gsdebughooks.h): the plain access, then the hooks with the instruction's PC. Opcode and operand fetches
// are not data reads; the mailbox ports and the page registers (MPAG, MPAGEX, PG0-PG3) are card events too
uint8_t SoundChip_NeoGS::memReadDebugCb(Z80CPU* cpu, uint16_t addr, int m1State, void* userData)
{
    const uint8_t value = memReadCb(cpu, addr, m1State, userData);
    auto* self = static_cast<SoundChip_NeoGS*>(userData);
    if (self->_analysis) [[unlikely]]
        self->analysisRead(cpu, addr, value, m1State);
    if (m1State)
        return value;
    return self->_debugHooks->onMemoryRead(Z80CpuInstructionPc(cpu), addr, value);
}

void SoundChip_NeoGS::memWriteDebugCb(Z80CPU* cpu, uint16_t addr, uint8_t value, void* userData)
{
    auto* self = static_cast<SoundChip_NeoGS*>(userData);
    if (self->_analysis) [[unlikely]]
        self->analysisWrite(addr);  // before: a flash command may re-point the windows
    memWriteCb(cpu, addr, value, userData);
    self->_debugHooks->onMemoryWrite(Z80CpuInstructionPc(cpu), addr, value);
}

uint8_t SoundChip_NeoGS::portReadDebugCb(Z80CPU* cpu, uint16_t port, void* userData)
{
    IGSDebugHooks* hooks = static_cast<SoundChip_NeoGS*>(userData)->_debugHooks;
    const uint8_t value = hooks->onPortIn(Z80CpuInstructionPc(cpu), port, portReadCb(cpu, port, userData));
    const uint8_t low = static_cast<uint8_t>(port);
    if (!(low & 0xC0))
    {
        if ((low & 0x3F) == P_ZXCMD)
            hooks->onEvent(GSCardEvent::CardCommandRead, port, value);
        else if ((low & 0x3F) == P_ZXDATRD)
            hooks->onEvent(GSCardEvent::CardDataRead, port, value);
    }
    return value;
}

void SoundChip_NeoGS::portWriteDebugCb(Z80CPU* cpu, uint16_t port, uint8_t value, void* userData)
{
    portWriteCb(cpu, port, value, userData);
    IGSDebugHooks* hooks = static_cast<SoundChip_NeoGS*>(userData)->_debugHooks;
    hooks->onPortOut(Z80CpuInstructionPc(cpu), port, value);
    const uint8_t low = static_cast<uint8_t>(port);
    if (low & 0xC0)
        return;
    const uint8_t p = low & 0x3F;
    if (p == P_MPAG || p == P_MPAGEX || (p >= P_PG0 && p <= P_PG3))
        hooks->onEvent(GSCardEvent::PageSwitch, port, value);
    else if (p == P_ZXDATWR)
        hooks->onEvent(GSCardEvent::CardReplyWrite, port, value);
}

GeneralSoundCard::CardPage SoundChip_NeoGS::mapCardAddress(uint16_t addr) const
{
    CardPage where;
    where.kind = _mem.isFlash(addr >> 14) ? CardPage::Rom : CardPage::Ram;
    where.page = static_cast<uint8_t>(_mem.physical(addr) / NeoGSMemory::PAGE_SIZE);
    where.offset = static_cast<uint16_t>(addr & (NeoGSMemory::PAGE_SIZE - 1));
    return where;
}

uint32_t SoundChip_NeoGS::cardPageCount(CardPage::Kind kind) const
{
    switch (kind)
    {
        case CardPage::Rom: return static_cast<uint32_t>(Flash29F040B::SIZE / NeoGSMemory::PAGE_SIZE);
        case CardPage::Ram: return static_cast<uint32_t>(_mem.ramPages());
        default: return 0;
    }
}

const uint8_t* SoundChip_NeoGS::cardRomPage(uint32_t page) const
{
    if (!_cpu || (static_cast<size_t>(page) + 1) * NeoGSMemory::PAGE_SIZE > Flash29F040B::SIZE)
        return nullptr;
    return _flash.data() + static_cast<size_t>(page) * NeoGSMemory::PAGE_SIZE;
}

const uint8_t* SoundChip_NeoGS::cardRamPage(uint32_t page) const
{
    if (!_cpu || page >= _mem.ramPages())
        return nullptr;
    return _mem.ram() + static_cast<size_t>(page) * NeoGSMemory::PAGE_SIZE;
}

const uint8_t* SoundChip_NeoGS::firmwarePage(uint32_t page) const
{
    if (!_cpu || page > 1)
        return nullptr;
    // The firmware identity of the reports, read live while the card runs (its start copies the firmware to RAM)
    if (LiveRead(_mainRomStartTicks) >= 0)
        return _mem.ram() + static_cast<size_t>(page) * NeoGSMemory::PAGE_SIZE;
    return _flash.data() + FLASH_MAIN_ROM + static_cast<size_t>(page) * NeoGSMemory::PAGE_SIZE;
}

GeneralSoundCard::CardPage SoundChip_NeoGS::firmwareCardPage(uint32_t page) const
{
    CardPage where;
    if (!_cpu || page > 1)
        return where;
    where.kind = _mainRomStartTicks >= 0 ? CardPage::Ram : CardPage::Rom;
    where.page = static_cast<uint8_t>(_mainRomStartTicks >= 0 ? page : FLASH_MAIN_ROM / NeoGSMemory::PAGE_SIZE + page);
    return where;
}

const uint8_t* SoundChip_NeoGS::firmwareBaselinePage(uint32_t page) const
{
    if (!_cpu || page > 1)
        return nullptr;
    if (!_firmwareBaseline.empty())
        return _firmwareBaseline.data() + static_cast<size_t>(page) * NeoGSMemory::PAGE_SIZE;
    return _flash.data() + FLASH_MAIN_ROM + static_cast<size_t>(page) * NeoGSMemory::PAGE_SIZE;
}

bool SoundChip_NeoGS::cardRegisters(Z80CpuRegisters& out) const
{
    if (!_cpu)
        return false;
    Z80CpuGetRegisters(_cpu, &out);
    return true;
}

bool SoundChip_NeoGS::setCardRegisters(const Z80CpuRegisters& regs)
{
    if (!_cpu)
        return false;
    Z80CpuSetRegisters(_cpu, &regs);
    return true;
}

uint16_t SoundChip_NeoGS::getCPUReg(GSCpuRegister reg) const
{
    return gsReadCpuRegister(_cpu, reg);
}

/// endregion </Z80 bus callbacks>

/// region <Personality switch>

bool SoundChip_NeoGS::isReadyForCommands() const
{
    if (_ready)
        return true;
    // Unknown firmware: 200 ms after it switched to the main ROM configuration
    return !_mainRomV111 && _mainRomStartTicks >= 0 &&
           _runner.now() - _mainRomStartTicks >= static_cast<int64_t>(0.2 * TICKS_PER_SECOND);
}

GSForwardMailbox SoundChip_NeoGS::snapshotMailbox() const
{
    GSForwardMailbox snapshot = _mb;
    snapshot.counters = nullptr;
    return snapshot;
}

void SoundChip_NeoGS::restoreMailbox(const GSForwardMailbox& snapshot)
{
    _mb = snapshot;
    _mb.counters = &_activityCounters;
}

void SoundChip_NeoGS::accumulateActivityCounters(const GSActivityCounters& other)
{
    accumulateGSActivityCounters(_activityCounters, other);
    _instructionCountOffset -= static_cast<int64_t>(other.cpuSteps);   // the folded steps are not this card's
}

bool SoundChip_NeoGS::captureModuleUpload(std::vector<uint8_t>& bytes, bool& playing) const
{
    return _upload.capture(bytes, playing);
}

void SoundChip_NeoGS::replayAdvanceFrame()
{
    runFor(GSHostClock::frameUnits(_context, TICKS_PER_SECOND));
}

void SoundChip_NeoGS::replayDrainReply()
{
    if (_mb.status & 0x80)
        (void)readData();
}

void SoundChip_NeoGS::replayModuleUpload(const std::vector<uint8_t>& bytes, bool startPlayback)
{
    size_t stalledAt = 0;
    switch (gsReplayModuleUpload(*this, bytes, startPlayback, &stalledAt))
    {
        case GSModuleReplayResult::NoFirmware:
            MLOGWARNING("NeoGS: personality switch cannot replay the module upload - no flash image");
            break;
        case GSModuleReplayResult::ByteStalled:
            MLOGWARNING("NeoGS: personality switch module replay stalled at byte %zu of %zu - firmware not draining",
                        stalledAt + 1, bytes.size());
            break;
        default:
            break;
    }
}

/// endregion </Personality switch>

/// region <TTD>

void SoundChip_NeoGS::serializeFixedState(uint8_t* dst) const
{
    memset(dst, 0, TTD_FIXED_STATE_SIZE);
    dst[0] = TTD_LAYOUT;
    dst[1] = _mb.status;
    dst[2] = _mb.dataFromHost;
    dst[3] = _mb.dataToHost;
    dst[4] = _mb.commandFromHost;
    dst[5] = _gscfg0;
    for (int i = 0; i < 4; i++)
        dst[6 + i] = _mem.page(i);
    dst[10] = _mem.lastMpag();
    dst[11] = _port09Bit5;
    dst[12] = _led;
    dst[13] = _irq.enable();
    dst[14] = _irq.readRequest();
    dst[15] = _irq.timFreq();
    for (int i = 0; i < 8; i++)
    {
        dst[16 + i] = _snd.sample(i);
        dst[24 + i] = _snd.volume(i);
    }
    dst[32] = _spi.sctrlRaw();
    for (int m = 0; m < 3; m++)
    {
        const NeoGSSpi::MasterState& s = _spi.state(static_cast<NeoGSSpi::Master>(m));
        uint8_t* at = dst + 33 + m * 11;
        put64(at, s.end);
        at[8] = s.tx;
        at[9] = s.rx;
        at[10] = s.pending ? 1 : 0;
    }
    // 66: the MPAGEX shadow (a layout 4 blob made before it has 0 there: what power-on sets). 67..78: DMA registers
    // until layout 2, now in the DMA block (zero)
    dst[66] = _mem.lastMpagEx();
    dst[79] = static_cast<uint8_t>(_ticksPerCycle);
    dst[80] = static_cast<uint8_t>(_nextTicksPerCycle);
    put64(dst + 81, _phaseOrigin);
    put64(dst + 89, _timerStrobeAt);
    put64(dst + 97, _extraStrobeAt);
    put64(dst + 105, _nextDacCrystal);
    dst[113] = static_cast<uint8_t>((_nmiPending ? 1 : 0) | (_ready ? 2 : 0));
    dst[114] = static_cast<uint8_t>(_resetRequest);
    put64(dst + 115, _mainRomStartTicks);
    put64(dst + 123, _runner.now());
    put64(dst + 131, _runner.stallUntil());
    put64(dst + 139, _runner.now() - _frameStartTicks);
    put32(dst + 147, static_cast<uint32_t>(_frameStartZxTacts));
    put32(dst + 151, static_cast<uint32_t>(_frameTicks));
    put32(dst + 155, static_cast<uint32_t>(_outL));
    put32(dst + 159, static_cast<uint32_t>(_outR));

    Z80CpuRegisters regs{};
    Z80CpuGetRegisters(_cpu, &regs);
    uint8_t* z80 = dst + 163;
    put16(z80 + 0, regs.af);
    put16(z80 + 2, regs.bc);
    put16(z80 + 4, regs.de);
    put16(z80 + 6, regs.hl);
    put16(z80 + 8, regs.afAlt);
    put16(z80 + 10, regs.bcAlt);
    put16(z80 + 12, regs.deAlt);
    put16(z80 + 14, regs.hlAlt);
    put16(z80 + 16, regs.ix);
    put16(z80 + 18, regs.iy);
    put16(z80 + 20, regs.sp);
    put16(z80 + 22, regs.pc);
    put16(z80 + 24, regs.memptr);
    z80[26] = regs.i;
    z80[27] = regs.r;
    z80[28] = regs.q;
    z80[29] = regs.boundary;
    z80[30] = regs.iff1;
    z80[31] = regs.iff2;
    z80[32] = regs.im;
    z80[33] = regs.halted;
    z80[34] = regs.nmiInProgress; // 163..197

    _flash.saveState(dst + 200); // 200..231
    put64(dst + 232, _nextTimerCrystal);
    // 240..247 + 248: the card CPU's instruction count and its flag (TTDHashState leaves them out: a position)
    uint64_t count = 0;
    if (cardInstructionCount(count))
    {
        putU64(dst + TTD_COUNT_OFFSET, count);
        dst[TTD_COUNT_FLAG_OFFSET] = 1;
    }
}

void SoundChip_NeoGS::serializeDeviceState(uint8_t* dst, bool machineVisibleOnly) const
{
    // dst covers [TTD_SD_OFFSET, TTD_DEVICE_STATE_END)
    memset(dst, 0, TTD_DEVICE_STATE_END - TTD_SD_OFFSET);
    _sd->saveState(dst);
    if (_mp3)
        _mp3->saveState(dst + (TTD_MP3_OFFSET - TTD_SD_OFFSET), machineVisibleOnly);
    _dma.saveState(dst + (TTD_DMA_OFFSET - TTD_SD_OFFSET));
    _zx.saveState(dst + (TTD_ZX_OFFSET - TTD_SD_OFFSET));
}

size_t SoundChip_NeoGS::TTDStateSize() const
{
    // Registers and device state only. The card RAM (2-4 MB) and the flash
    // (512 KB) are the engine's regions 4 and 5 (TTDRegions below)
    return TTD_DEVICE_STATE_END;
}

void SoundChip_NeoGS::TTDSaveState(uint8_t* dst) const
{
    serializeFixedState(dst);
    serializeDeviceState(dst + TTD_SD_OFFSET, false);
}

void SoundChip_NeoGS::TTDLoadState(const uint8_t* src)
{
    if (src[0] != TTD_LAYOUT)
    {
        MLOGWARNING("NeoGS: TTD state layout %u is not supported - card state left as is", src[0]);
        return;
    }
    _mb.status = src[1];
    _mb.dataFromHost = src[2];
    _mb.dataToHost = src[3];
    _mb.commandFromHost = src[4];
    _gscfg0 = src[5];
    _port09Bit5 = src[11];
    _led = src[12];
    _irq.setRaw(src[13], src[14]);
    _irq.setTimFreqRaw(src[15]);
    for (int i = 0; i < 8; i++)
    {
        _snd.setSampleRaw(i, src[16 + i]);
        _snd.setVolume(i, src[24 + i]);
    }
    _spi.setSctrlRaw(src[32]);
    for (int m = 0; m < 3; m++)
    {
        NeoGSSpi::MasterState& s = _spi.state(static_cast<NeoGSSpi::Master>(m));
        const uint8_t* at = src + 33 + m * 11;
        s.end = get64(at);
        s.tx = at[8];
        s.rx = at[9];
        s.pending = at[10] != 0;
    }
    _ticksPerCycle = src[79];
    _nextTicksPerCycle = src[80];
    _phaseOrigin = get64(src + 81);
    _timerStrobeAt = get64(src + 89);
    _extraStrobeAt = get64(src + 97);
    _nextDacCrystal = get64(src + 105);
    _nmiPending = (src[113] & 1) != 0;
    _ready = (src[113] & 2) != 0;
    _resetRequest = static_cast<ResetKind>(src[114]);
    _mainRomStartTicks = get64(src + 115);
    if (_mainRomStartTicks < 0)
        _firmwareBaseline.clear();  // a state before the start; after it the baseline kept stands (else the flash's)
    _runner.setNow(get64(src + 123));
    _runner.setStallUntil(get64(src + 131));
    _frameStartTicks = _runner.now() - get64(src + 139);
    _frameStartZxTacts = get32(src + 147);
    _frameTicks = static_cast<int64_t>(get32(src + 151));
    _outL = static_cast<int32_t>(get32(src + 155));
    _outR = static_cast<int32_t>(get32(src + 159));

    const uint8_t* z80 = src + 163;
    Z80CpuRegisters regs{};
    regs.af = get16(z80 + 0);
    regs.bc = get16(z80 + 2);
    regs.de = get16(z80 + 4);
    regs.hl = get16(z80 + 6);
    regs.afAlt = get16(z80 + 8);
    regs.bcAlt = get16(z80 + 10);
    regs.deAlt = get16(z80 + 12);
    regs.hlAlt = get16(z80 + 14);
    regs.ix = get16(z80 + 16);
    regs.iy = get16(z80 + 18);
    regs.sp = get16(z80 + 20);
    regs.pc = get16(z80 + 22);
    regs.memptr = get16(z80 + 24);
    regs.i = z80[26];
    regs.r = z80[27];
    regs.q = z80[28];
    regs.boundary = z80[29];
    regs.iff1 = z80[30];
    regs.iff2 = z80[31];
    regs.im = z80[32];
    regs.halted = z80[33];
    regs.nmiInProgress = z80[34];
    Z80CpuSetRegisters(_cpu, &regs);

    _flash.loadState(src + 200);
    _nextTimerCrystal = get64(src + 232);
    _instructionCountKnown = src[TTD_COUNT_FLAG_OFFSET] == 1;
    if (_instructionCountKnown)
        _instructionCountOffset =
            static_cast<int64_t>(get64(src + TTD_COUNT_OFFSET)) - static_cast<int64_t>(_activityCounters.cpuSteps);
    _sd->loadState(src + TTD_SD_OFFSET);
    if (_mp3)
        _mp3->loadState(src + TTD_MP3_OFFSET);
    _dma.loadState(src + TTD_DMA_OFFSET);

    const uint8_t pages[4] = {src[6], src[7], src[8], src[9]};
    _mem.setPagesRaw(pages, src[10], src[66], _gscfg0);

    // After the DMA registers: the ZX mode follows from them, and loading
    // re-selects the host memory interface
    _zx.loadState(src + TTD_ZX_OFFSET);

    if (!_hostGainUnity)
    {
        _hostOutL = hostMixerLevel(false);
        _hostOutR = hostMixerLevel(true);
    }
    _audio.setLevels(_outL, _outR);
    _audio.clear();
    _frameHadActivity = false;
    // The activity latches (telemetry, not machine state): the byte counts as they are now are the ones "seen", so
    // the next frame end reports what that frame moves, not the difference to the counts before the restore (a
    // false Transfer / DMA pulse after every seek)
    _dmaBytesSeen = _dma.bytesMoved();
    _zxDmaBytesSeen = _zx.bytesRead() + _zx.bytesWritten();
    _dmaWasActive = _zxDmaWasActive = _mp3WasActive = _wasActive = false;
    reschedule();
}

void SoundChip_NeoGS::TTDRegions(std::vector<ttd::TTDDeviceRegion>& out)
{
    _ramTracker.Bind(_mem.ram(), _mem.ramSize());
    _flashTracker.Bind(_flash.data(), Flash29F040B::SIZE);

    ttd::TTDDeviceRegion ram;
    ram.desc.id = ttd::TTDRegionId::NeoGSRam;
    ram.desc.name = "neogs.ram";
    ram.desc.ownerType = static_cast<uint16_t>(ttd::PeripheralId::NeoGS);
    ram.desc.memory = _mem.ram();
    ram.desc.bytes = static_cast<uint32_t>(_mem.ramSize());
    ram.desc.pieces = _ramTracker.Pieces();
    ram.tracker = &_ramTracker;
    out.push_back(ram);

    ttd::TTDDeviceRegion flash;
    flash.desc.id = ttd::TTDRegionId::NeoGSFlash;
    flash.desc.name = "neogs.flash";
    flash.desc.ownerType = static_cast<uint16_t>(ttd::PeripheralId::NeoGS);
    flash.desc.memory = _flash.data();
    flash.desc.bytes = static_cast<uint32_t>(Flash29F040B::SIZE);
    flash.desc.pieces = _flashTracker.Pieces();
    flash.tracker = &_flashTracker;
    out.push_back(flash);
}

void SoundChip_NeoGS::TTDArmRegions(bool on)
{
    _mem.setRamTracker(on ? &_ramTracker : nullptr);
    _flash.setTracker(on ? &_flashTracker : nullptr);
}

uint64_t SoundChip_NeoGS::TTDHashState() const
{
    std::vector<uint8_t> blob(TTD_DEVICE_STATE_END);
    serializeFixedState(blob.data());
    std::fill_n(blob.begin() + TTD_COUNT_OFFSET, 9, static_cast<uint8_t>(0));   // the instruction count: a position
    serializeDeviceState(blob.data() + TTD_SD_OFFSET, true);
    uint64_t hash = 14695981039346656037ull;
    for (const uint8_t byte : blob)
    {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

/// endregion </TTD>
