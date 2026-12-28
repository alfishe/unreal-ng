#include "stdafx.h"

#include "evehostcard.h"

#include "debugger/ttd/ttdserializable.h"

// The chip exists only in builds with the FT812 library (CMake ENABLE_VDAC2);
// without it a configuration that needs one is refused at load (config.cpp)
#ifdef ENABLE_VDAC2

#include <eve/eve.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <thread>
#include <type_traits>

#include "common/filehelper.h"
#include "common/modulelogger.h"
#include "common/threadhelper.h"
#include "debugger/waits/pollmonitor.h"
#include "emulator/cpu/core.h"
#include "emulator/memory/memory.h"
#include "emulator/platforms/tsconf/tsconfdma.h"
#include "emulator/ports/models/portdecoder_tsconf.h"
#include "emulator/emulatorcontext.h"
#include "emulator/video/screen.h"

namespace
{

/// Longest interval converted in one multiplication: a minute of raster
/// tacts x the fastest FT812 clock (80 MHz) stays far inside 64 bits
constexpr uint64_t kMaxChunkTacts = EveHostCard::kRasterHz * 60;

/// Resolve a ROM path the way ROM::LoadROM and the GS firmware do: as given
/// (working directory), then next to the executable, then in the resources
/// folder (macOS bundles). Empty when none exists
std::string ResolveRomPath(const std::string& path)
{
    const std::string normalized = FileHelper::NormalizePath(path);
    if (FileHelper::FileExists(normalized))
        return normalized;
    const std::string nextToExecutable = FileHelper::PathCombine(FileHelper::GetExecutablePath(), normalized);
    if (FileHelper::FileExists(nextToExecutable))
        return nextToExecutable;
    const std::string inResources = FileHelper::PathCombine(FileHelper::GetResourcesPath(), path);
    if (FileHelper::FileExists(inResources))
        return inResources;
    return {};
}

} // namespace

EveHostCard::EveHostCard(EmulatorContext* context, std::function<uint32_t()> rasterInFrame, Params params)
    : _context(context), _params(std::move(params)), _rasterInFrame(std::move(rasterInFrame)),
      _history(context ? &context->histories : nullptr, std::string(_params.historyId), _params.historyLabel, 4096)
{
    _logger = _context ? _context->pModuleLogger : nullptr;

    LoadRom();

    EveConfig config{};
    config.structSize = sizeof(EveConfig);
    config.model = static_cast<EveModel>(_params.model);
    config.externalClockHz = _params.crystalHz;
    config.romImage = _rom.empty() ? nullptr : _rom.data();
    config.romImageSize = _rom.size();
    config.decoders = nullptr;  // the library's built-in decoders (architecture A3)
    _chip = EveCreate(&config);
    if (!_chip)
        MLOGERROR("%s: the FT812 could not be created: %s", _params.name, EveLastError());
    else
    {
        // Lines side by side: 0 = by the host's cores (half of them, at most 4: the emulation, the renderer and the
        // host's own work keep theirs)
        uint32_t threads = _params.drawThreads;
        if (threads == 0)
            threads = std::clamp<uint32_t>(std::thread::hardware_concurrency() / 2, 1, 4);
        EveSetThreadStart(_chip, &EveHostCard::OnLibraryThread, nullptr);  // before any of them starts
        EveSetDrawThreads(_chip, threads);
        _drawThreads = threads;
        ConfigureGpu();
        _chipFrames = EveCompletedFrames(_chip);
        SetLineBudgetMargin(_params.lineBudgetMargin);
        EveSetLineBudgetMargin(_chip, _lineBudgetMargin.load());
        if (!_params.capturePath.empty())
        {
            if (_capture.Open(_params.capturePath, _params.crystalHz, _rom, nullptr, 0, CaptureChipModel()))
                MLOGINFO("%s: capturing the FT812 bus to '%s'", _params.name, _params.capturePath.c_str());
            else
                MLOGWARNING("%s: cannot write the capture file '%s'", _params.name, _params.capturePath.c_str());
        }
        ConfigureOutput();
    }

    _time.position = Now();
    PlanNextEvent();

    if (_context && _chip)
    {
        _context->pTtdDisplayParticipant = this;
        if (_context->pScreen)
            _context->pScreen->SetExternalCatchUp(&EveHostCard::CatchUpPicture, this);
    }
}

EveHostCard::~EveHostCard()
{
    if (_context && _context->pTtdDisplayParticipant == this)
        _context->pTtdDisplayParticipant = nullptr;
    // The Screen must not keep a pointer into _picture (at machine teardown
    // the Screen is gone first and pScreen is already null)
    if (_context && _context->pScreen)
    {
        _context->pScreen->SetExternalSettle(nullptr, this);
        _context->pScreen->SetExternalCatchUp(nullptr, this);
    }
    if (_showing && _context && _context->pScreen)
        _context->pScreen->ClearExternalPicture();
    if (_chip)
    {
        EveSetAsyncDrawing(_chip, 0, nullptr, nullptr);  // the renderer presents into this card
        _capture.Close(EveTotalClocks(_chip));
        EveDestroy(_chip);
    }
}

void EveHostCard::LoadRom()
{
    // The ROM holds the FT812's fonts 16-34 (CMD_TEXT, the TEXT8X8 / TEXTVGA
    // formats). It is Bridgetek's and never shipped: the user extracts it
    // (tools/machines/tsconf/vdac2/). Without it the chip works and the ROM
    // reads as zeros, i.e. ROM text is blank (D-C §10)
    const char* configured = _params.romPath.c_str();
    if (configured[0] == '\0')
        return;

    const std::string path = ResolveRomPath(configured);
    if (path.empty())
    {
        MLOGINFO("%s: no FT81x ROM image '%s' (RomImage) - the FT812's ROM fonts read as zeros", _params.name, configured);
        return;
    }

    FILE* file = FileHelper::OpenFile(path, "rb");
    if (!file)
    {
        MLOGWARNING("%s: cannot open the FT81x ROM image '%s' - the ROM fonts read as zeros", _params.name,
                    FileHelper::PrintablePath(path).c_str());
        return;
    }
    std::vector<uint8_t> image(kRomImageSize);
    const size_t size = std::fread(image.data(), 1, image.size(), file);
    const bool larger = size == image.size() && std::fgetc(file) != EOF;
    std::fclose(file);

    // A shorter image is the end of the ROM range (eve.h: EveConfig.romImage);
    // a longer one is not an FT81x ROM
    if (size == 0 || larger)
    {
        MLOGWARNING("%s: '%s' is not an FT81x ROM image (1..%zu bytes expected) - the ROM fonts read as zeros",
                    _params.name, FileHelper::PrintablePath(path).c_str(), kRomImageSize);
        return;
    }
    image.resize(size);
    _rom = std::move(image);
}

void EveHostCard::PowerOn()
{
    PowerOnAt(Now());
}

void EveHostCard::PowerOnAt(uint64_t at)
{
    if (_chip)
    {
        EveReset(_chip);
        _capture.PowerOn(EveTotalClocks(_chip));
        _chipFrames = EveCompletedFrames(_chip);
        if (ConfigureOutput())
            PublishPicture();
    }
    _time.position = at;
    _time.remainder = 0;
    _time.intAsserted = 0;
    _edgeCount = 0;
    PlanNextEvent();
}

void EveHostCard::OnFrameEnd()
{
    AdvanceTo(_time.frameBase + kFrameTacts);
    _time.frameBase += kFrameTacts;
    // The renderer may be one machine frame behind: here it must have finished the FT812 frames that ended by the
    // previous machine frame end, and draws this frame's while the next one runs (waiting for all of them made the
    // emulation and the drawing add up instead of overlapping: Metal Slug's 10+ ms frames on top of 6 ms of
    // emulation dropped it to 30 fps). Where the picture must be the machine's own (a pause, a command, the end of
    // run_frames) MainLoop::Park settles the rest (Screen::SettleExternalFrames -> SettleFrames)
    if (_async)
    {
        const uint64_t queued = EveQueuedFrameEnds(_chip);
        // Turbo: the frames the renderer is behind on are left undrawn instead (DropWhenBehindWanted); the wait
        // only keeps it inside the frame stamps' ring, which no emulation speed reaches
        if (_dropWhenBehind)
            EveFramesBarrierTo(_chip, queued > kTurboFramesBehind ? queued - kTurboFramesBehind : 0);
        else
            EveFramesBarrierTo(_chip, _frameEndsAtLastEnd);
        _frameEndsAtLastEnd = queued;
    }
    if (_gpu.load() && ++_gpuCheckFrames >= kGpuCheckFrames)
    {
        _gpuCheckFrames = 0;
        CheckGpu();
    }
}

void EveHostCard::SettleFrames(void* card)
{
    auto* self = static_cast<EveHostCard*>(card);
    if (self->_async)
        EveFramesBarrier(self->_chip);
}

void EveHostCard::CatchUpPicture(void* card)
{
    // What the monitor shows where the machine stopped (display rule: the FT812 frame in flight drawn up to the
    // position over its previous frame), the picture a TTD seek to this position composes
    // (TTDPrepareComposedPicture). Only a picture that is drawn; not inside a TTD replay (it composes the
    // position's picture itself); not right after a state load (a seek put the composed picture there: the lines
    // the load left owed would be drawn with this moment's inputs, not with the ones the machine drew them with)
    auto* self = static_cast<EveHostCard*>(card);
    if (!self->_chip || !self->_showing || self->_owedFromLoad || !self->Drawing() ||
        (self->_context && self->_context->ttdReplayActive))
        return;
    self->Synchronize();
    if (self->ConfigureOutput())  // every line due drawn (or queued to the renderer); a new mode: a new buffer
    {
        self->PublishPicture();
        return;
    }
    if (self->_async)
        EveFramesBarrier(self->_chip);  // the renderer's frame ends presented (they write _picture)
    EveDrawingBarrier(self->_chip);
    if (self->_chipFrame.size() * 4 == self->_picture.size())
        self->ConvertFrameToPicture();
}

void EveHostCard::Synchronize()
{
    AdvanceTo(Now());
}

void EveHostCard::AdvanceTo(uint64_t absoluteRaster)
{
    if (absoluteRaster <= _time.position)
    {
        // Never backwards: the owner's position only moves on (a replayed
        // catch-up asks for the same tact again)
        return;
    }
    if (!_chip)
    {
        _time.position = absoluteRaster;
        return;
    }
    // Drawing() changed: a TTD replay started or ended, a capture, measure-always. The lines
    // a state load left owed and nothing has caught up since are drawn with the new output
    // (a replay starts right after its checkpoint is loaded)
    if (_drawing != Drawing())
        ConfigureOutput(!(_owedFromLoad && EveFrameLinesPassed(_chip) == 0));
    _owedFromLoad = false;
    if (_async != AsyncWanted())
        ConfigureAsync();
    if (_dropWhenBehind != DropWhenBehindWanted())
    {
        _dropWhenBehind = !_dropWhenBehind;
        EveSetFrameDrop(_chip, _dropWhenBehind ? EVE_DROP_WHEN_BEHIND : EVE_DRAW_EVERY_FRAME);
    }
    if (_gpu.load() != GpuWanted())
        ConfigureGpu();
    if (_async)
        StampNextFrame();

    while (_time.position < absoluteRaster)
    {
        const uint64_t start = _time.position;
        const uint64_t chunk = std::min(absoluteRaster - start, kMaxChunkTacts);
        const uint64_t hz = EveSystemClockHz(_chip);
        _time.position = start + chunk;
        if (hz == 0)
        {
            // Clock stopped (sleep, power-down): no edges, no phase to carry
            _time.remainder = 0;
            continue;
        }

        // The clocks this interval holds, and the remainder it leaves
        const uint64_t startRemainder = _time.remainder;
        if (_displayLogOn)
            SetAnchor(start, startRemainder);
        const uint64_t scaled = chunk * hz + startRemainder;
        _time.remainder = scaled % kRasterHz;
        const uint64_t due = scaled / kRasterHz;

        // Step from chip event to chip event so every INT_N change gets its
        // own tact: the first tact by which `done` clocks have elapsed is
        // ceil((done x 3.5 MHz - startRemainder) / f_sys) after `start`
        uint64_t done = 0;
        while (done < due)
        {
            // An event due "now" (0) still moves one clock: the loop always progresses
            const uint64_t step = std::max<uint64_t>(1, std::min(EveClocksToNextEvent(_chip), due - done));
            EveAdvance(_chip, step);
            done += step;
            if (EveCompletedFrames(_chip) != _chipFrames)
            {
                OnChipFrame();
                if (_async)
                    StampNextFrame();  // a later step of this advance may end the next one
            }
            const uint64_t need = done * kRasterHz;
            const uint64_t tacts = need > startRemainder ? (need - startRemainder + hz - 1) / hz : 0;
            SampleInt(start + tacts);
        }
    }
    if (_displayLogOn)
        SetAnchor(_time.position, _time.remainder);
    PlanNextEvent();
}

void EveHostCard::SetAnchor(uint64_t raster, uint64_t remainder)
{
    _anchor.raster = raster;
    _anchor.clock = EveTotalClocks(_chip);
    _anchor.remainder = remainder;
    _anchor.hz = EveSystemClockHz(_chip);
}

uint64_t EveHostCard::RasterOfClock(uint64_t clock) const
{
    // Before the anchor (never by much) or a stopped clock: the anchor's tact
    if (_anchor.hz == 0 || clock <= _anchor.clock)
        return _anchor.raster;
    const uint64_t need = (clock - _anchor.clock) * kRasterHz;
    const uint64_t tacts = need > _anchor.remainder ? (need - _anchor.remainder + _anchor.hz - 1) / _anchor.hz : 0;
    return _anchor.raster + tacts;
}

void EveHostCard::StartDisplayLog(size_t capacity, bool hazards)
{
    if (!_chip)
        return;
    WaitChipIdle();
    if (hazards && EveSetRamGAccessTracking(_chip, 1) != 0)
        hazards = false;  // out of memory: the log runs without the check
    else if (!hazards && _hazardsOn)
        EveSetRamGAccessTracking(_chip, 0);
    _hazardsOn = hazards;
    _byteWatch = _pollOpen || _hazardsOn;
    _ramGAccess.assign(hazards ? sizeof(EveRamGAccess) : 0, 0);
    _ramGWrites.clear();
    _ramGBytes = 0;
    auto* decoder = _context ? dynamic_cast<PortDecoder_TSConf*>(_context->pPortDecoder) : nullptr;
    _tsDma = decoder ? &decoder->GetDma() : nullptr;
    _displayLog.Start(capacity, hazards);
    // The callers of a request's / a write's PC: the Z80's open calls from now on (the CPU is held here)
    _calls.Start(_context && _context->pCore ? _context->pCore->GetZ80() : nullptr, _context ? _context->pMemory : nullptr);
    SetAnchor(_time.position, _time.remainder);
    _displayLogOn = true;
    EveSetSwapObserver(_chip, &EveHostCard::OnSwap, this);
    // Drawing follows Drawing() at the next advance (AdvanceTo); the frame then running is the partial one the
    // chip's tracking leaves out
}

void EveHostCard::StopDisplayLog()
{
    if (!_chip)
        return;
    WaitChipIdle();
    EveSetSwapObserver(_chip, nullptr, nullptr);
    if (_hazardsOn)
    {
        EveSetRamGAccessTracking(_chip, 0);
        _hazardsOn = false;
        _byteWatch = _pollOpen;
        _ramGWrites.clear();
    }
    _displayLogOn = false;
    _calls.Stop();
    _displayLog.Stop();
}

void EveHostCard::HazardSelect(bool selected)
{
    // A write transaction's data into RAM_G (bits 23:22 10, an address below 1 MB) ends with the deselect
    if (!selected && _ramGBytes > 3 && _ramGWrite.length != 0 && _ramGWrites.size() < kMaxRamGWritesPerFrame)
        _ramGWrites.push_back(_ramGWrite);
    _ramGBytes = 0;
    _ramGHeader = 0;
    _ramGWrite = {};
}

void EveHostCard::HazardByte(uint8_t mosi)
{
    const uint32_t index = _ramGBytes++;
    if (index < 3)
    {
        _ramGHeader = (_ramGHeader << 8) | mosi;
        return;
    }
    if ((_ramGHeader & 0xC00000) != 0x800000 || (_ramGHeader & 0x3FFFFF) >= EVE_RAMG_BLOCKS * EVE_RAMG_BLOCK_BYTES)
        return;
    if (index == 3)
    {
        // The first data byte: the instruction (or the DMA) that sends the data
        _ramGWrite.address = _ramGHeader & 0x3FFFFF;
        _ramGWrite.dma = _tsDma && _tsDma->SpiBusy();
        if (_pinnedNow == kNotPinned && _context && _context->pCore)
        {
            if (const Z80* z80 = _context->pCore->GetZ80())
            {
                _ramGWrite.pc = z80->m1_pc;
                _ramGWrite.page =
                    _context->pMemory ? static_cast<uint32_t>(_context->pMemory->ExecPhysOffset(_ramGWrite.pc) >> 14) : 0;
                _ramGWrite.pcKnown = true;
                _ramGWrite.callerCount =
                    static_cast<uint8_t>(_calls.Innermost(_ramGWrite.callers.data(), _ramGWrite.callers.size()));
            }
        }
    }
    _ramGWrite.length++;
}

void EveHostCard::RecordRamGAccess()
{
    auto* access = reinterpret_cast<EveRamGAccess*>(_ramGAccess.data());
    if (!CaptureLive() || EveGetRamGAccess(_chip, access) != 1)
    {
        _ramGWrites.clear();
        return;
    }
    _displayLog.CountHazardFrame(access->drawn != 0);
    if (access->drawn && (access->hostHazards != 0 || access->coproHazards != 0))
    {
        auto bit = [](const uint8_t* map, uint32_t block) { return (map[block / 8] >> (block % 8)) & 1; };
        EveDisplayLog::Entry entry;
        entry.kind = EveDisplayLog::Kind::Hazard;
        entry.source = access->hostHazards != 0 ? EveDisplayLog::Source::Host : EveDisplayLog::Source::Coprocessor;
        entry.clock = EveTotalClocks(_chip);
        entry.chipFrame = access->frame;
        entry.hz = EveSystemClockHz(_chip);
        entry.hostHazards = access->hostHazards;
        entry.coproHazards = access->coproHazards;
        entry.readBlocks = access->readBlocks;
        entry.hostWriteBlocks = access->hostWriteBlocks;
        entry.coproWriteBlocks = access->coproWriteBlocks;
        for (uint32_t block = 0; block < EVE_RAMG_BLOCKS; block++)
            if (bit(access->read, block) && (bit(access->hostWrite, block) || bit(access->coproWrite, block)))
            {
                entry.firstHazard = block * EVE_RAMG_BLOCK_BYTES;
                break;
            }
        for (const EveDisplayLog::RamGWrite& write : _ramGWrites)
        {
            const uint32_t first = write.address / EVE_RAMG_BLOCK_BYTES;
            const uint32_t last = std::min<uint32_t>((write.address + write.length - 1) / EVE_RAMG_BLOCK_BYTES,
                                                     EVE_RAMG_BLOCKS - 1);
            bool hits = false;
            for (uint32_t block = first; block <= last && !hits; block++)
                hits = bit(access->read, block) && bit(access->hostWrite, block);
            if (!hits)
                continue;
            if (entry.writerCount < entry.writers.size())
                entry.writers[entry.writerCount] = write;
            entry.writerCount++;
        }
        StampMachineTime(entry.clock, entry);
        _displayLog.Record(entry);
    }
    _ramGWrites.clear();
}

namespace
{
// EveWalkDisplayList(Words)'s steps into an EveDisplayListWalk, up to `max`
struct WalkSink
{
    EveDisplayListWalk* out;
    size_t max;

    static int OnStep(void* user, const EveDlStep* s)
    {
        auto* c = static_cast<WalkSink*>(user);
        if (c->out->steps.size() >= c->max)
            return 1;
        EveDisplayListStep step;
        step.index = s->index;
        step.word = s->word;
        step.depth = s->depth;
        step.fromMacro = s->fromMacro != 0;
        step.primitive = s->primitive;
        step.vertex = s->vertex != 0;
        step.handle = s->handle;
        step.cell = s->cell;
        step.vertexFormat = s->vertexFormat;
        step.format = s->format;
        step.x = s->vertexX;
        step.y = s->vertexY;
        step.translateX = s->translateX;
        step.translateY = s->translateY;
        std::copy(std::begin(s->transform), std::end(s->transform), std::begin(step.transform));
        step.source = s->source;
        step.stride = s->stride;
        step.layoutHeight = s->layoutHeight;
        step.width = s->width;
        step.height = s->height;
        c->out->steps.push_back(step);
        return 0;
    }

    static EveDisplayListWalk::End EndOf(uint32_t reason)
    {
        return reason == EVE_WALK_STOPPED ? EveDisplayListWalk::End::Truncated
                                          : static_cast<EveDisplayListWalk::End>(std::min<uint32_t>(reason, 4));
    }
};

// FT81x REG_MACRO_0 / 1 (the chip's register table)
constexpr uint32_t kRegMacro0 = 0x3020D8;
constexpr uint32_t kRegMacro1 = 0x3020DC;

uint32_t PeekWord(const EveChip* chip, uint32_t address)
{
    return static_cast<uint32_t>(EvePeek(chip, address)) | static_cast<uint32_t>(EvePeek(chip, address + 1)) << 8 |
           static_cast<uint32_t>(EvePeek(chip, address + 2)) << 16 |
           static_cast<uint32_t>(EvePeek(chip, address + 3)) << 24;
}
} // namespace

bool EveHostCard::WalkDisplayList(bool shown, size_t max, EveDisplayListWalk& out)
{
    out = EveDisplayListWalk{};
    if (!_chip)
        return false;
    WaitChipIdle();
    Synchronize();
    WalkSink sink{&out, max};
    out.end = WalkSink::EndOf(EveWalkDisplayList(_chip, shown ? 1 : 0, &WalkSink::OnStep, &sink));
    return true;
}

bool EveHostCard::WalkKeptList(const EveDisplayLog::KeptList& list, size_t max, EveDisplayListWalk& out)
{
    out = EveDisplayListWalk{};
    if (!_chip)
        return false;
    WaitChipIdle();
    WalkSink sink{&out, max};
    out.end = WalkSink::EndOf(EveWalkDisplayListWords(_chip, list.words.data(), list.words.size(), list.macro0,
                                                      list.macro1, &WalkSink::OnStep, &sink));
    return true;
}

void EveHostCard::OnSwap(void* user, const EveSwapEvent* event)
{
    static_cast<EveHostCard*>(user)->RecordSwap(*event);
}

void EveHostCard::RecordSwap(const EveSwapEvent& event)
{
    // A TTD replay runs history again: its swaps were logged when they happened
    if (!CaptureLive())
        return;
    EveDisplayLog::Entry entry;
    entry.kind = event.kind == EVE_SWAP_APPLIED ? EveDisplayLog::Kind::Applied : EveDisplayLog::Kind::Requested;
    entry.source = event.source == EVE_SWAP_FROM_COPROCESSOR ? EveDisplayLog::Source::Coprocessor
                   : event.source == EVE_SWAP_FROM_STATE     ? EveDisplayLog::Source::State
                                                             : EveDisplayLog::Source::Host;
    entry.mode = event.mode;
    entry.changed = event.changed != 0;
    entry.unscanned = event.unscanned != 0;
    entry.line = event.line;
    entry.clock = event.clock;
    entry.chipFrame = event.frame;
    entry.list = event.dlVersion;
    entry.hz = EveSystemClockHz(_chip);
    if (entry.kind == EveDisplayLog::Kind::Applied && entry.mode == EveDisplayLog::kModeLine && !entry.unscanned)
    {
        // At the end of a visible line that is not the last: the lines below show the new list
        EveTiming timing{};
        EveGetTiming(_chip, &timing);
        entry.midFrame = event.line >= timing.voffset && event.line + 1u < static_cast<uint32_t>(timing.voffset) + timing.vsize;
    }

    StampMachineTime(event.clock, entry);

    // A host request on the CPU's side (not the VDAC4 ESP's job): the instruction whose SPI write asked
    if (entry.kind == EveDisplayLog::Kind::Requested && entry.source == EveDisplayLog::Source::Host &&
        _pinnedNow == kNotPinned && _context && _context->pCore)
    {
        if (const Z80* z80 = _context->pCore->GetZ80())
        {
            entry.pc = z80->m1_pc;
            entry.page = _context->pMemory ? static_cast<uint32_t>(_context->pMemory->ExecPhysOffset(entry.pc) >> 14) : 0;
            entry.pcKnown = true;
            entry.callerCount = static_cast<uint8_t>(_calls.Innermost(entry.callers.data(), entry.callers.size()));
        }
    }
    if (entry.kind != EveDisplayLog::Kind::Applied)
    {
        _displayLog.Record(entry);
        return;
    }
    // The list it shows, kept by the log once per distinct list (a copy of RAM_DL: no wait for the renderer)
    _swapWords.resize(EveDisplayLog::kDlWords);
    const size_t count = EveGetDisplayList(_chip, 1, _swapWords.data(), _swapWords.size());
    _displayLog.Record(entry, _swapWords.data(), count, PeekWord(_chip, kRegMacro0), PeekWord(_chip, kRegMacro1));
}

void EveHostCard::StampMachineTime(uint64_t clock, EveDisplayLog::Entry& entry)
{
    // The machine's time of the chip's clock: the card's frame base is the current machine frame's tact 0
    const uint64_t raster = RasterOfClock(clock);
    const uint64_t frameCounter = _context ? _context->emulatorState.frame_counter : 0;
    if (raster >= _time.frameBase)
    {
        entry.machineFrame = frameCounter;
        entry.frameTact = static_cast<uint32_t>(std::min<uint64_t>(raster - _time.frameBase, UINT32_MAX));
    }
    else
    {
        const uint64_t back = (_time.frameBase - raster + kFrameTacts - 1) / kFrameTacts;
        entry.machineFrame = frameCounter >= back ? frameCounter - back : 0;
        entry.frameTact = static_cast<uint32_t>(raster + back * kFrameTacts - _time.frameBase);
    }
}

void EveHostCard::SampleInt(uint64_t at)
{
    const uint8_t asserted = EveIntAsserted(_chip) ? 1 : 0;
    if (asserted && !_time.intAsserted)
    {
        // A falling edge of INT_N. The FPGA samples it through two fclk
        // flip-flops ([V] top.v:468-471): seen within the same raster tact
        if (_edgeCount < kMaxPendingEdges)
            _edges[_edgeCount++] = at;
        else
            _edges[kMaxPendingEdges - 1] = at;  // the latch is one bit: the newest edge is the one that counts
    }
    _time.intAsserted = asserted;
}

void EveHostCard::PlanNextEvent()
{
    const uint64_t hz = _chip ? EveSystemClockHz(_chip) : 0;
    if (hz == 0)
    {
        _time.nextEvent = UINT64_MAX;
        return;
    }
    // Further than a minute away: look again in a minute (keeps the
    // multiplication inside 64 bits)
    const uint64_t clocks = std::min(EveClocksToNextEvent(_chip), hz * 60);
    const uint64_t need = clocks * kRasterHz;
    const uint64_t tacts = need > _time.remainder ? (need - _time.remainder + hz - 1) / hz : 0;
    _time.nextEvent = _time.position + tacts;
}

void EveHostCard::IntEdgeWatch(const bool*& hold, const uint64_t*& frameBase, const uint64_t*& nextEvent,
                               const size_t*& edgeCount) const
{
    hold = nullptr;
    frameBase = &_time.frameBase;
    nextEvent = &_time.nextEvent;
    edgeCount = &_edgeCount;
}

size_t EveHostCard::TakeIntEdges(uint32_t rasterInFrame, uint32_t* out, size_t max)
{
    const uint64_t target = _time.frameBase + rasterInFrame;
    if (target >= _time.nextEvent)
        AdvanceTo(target);
    if (_edgeCount == 0)
        return 0;

    size_t taken = 0;
    size_t kept = 0;
    for (size_t i = 0; i < _edgeCount; i++)
    {
        const uint64_t edge = _edges[i];
        if (edge <= target && taken < max)
            out[taken++] = edge > _time.frameBase ? static_cast<uint32_t>(edge - _time.frameBase) : 0;
        else
            _edges[kept++] = edge;
    }
    _edgeCount = kept;
    return taken;
}

void EveHostCard::SetShowing(bool showing)
{
    if (showing == _showing || !_chip)
        return;
    _showing = showing;
    ConfigureOutput();
    PublishPicture();
}

void EveHostCard::PublishPicture()
{
    Screen* screen = _context ? _context->pScreen : nullptr;
    if (!screen)
        return;
    if (!_showing)
    {
        screen->ClearExternalPicture();
        return;
    }
    EveTiming timing{};
    EveGetTiming(_chip, &timing);
    const uint64_t hz = EveSystemClockHz(_chip);
    const uint32_t periodUs = hz ? static_cast<uint32_t>(timing.framePeriodClocks * 1'000'000 / hz) : 0;
    screen->SetExternalPicture(_picture.data(), _pictureWidth, _pictureHeight, periodUs);
}

bool EveHostCard::ConfigureOutput(bool catchUp)
{
    EveTiming timing{};
    EveGetTiming(_chip, &timing);
    // The visible picture is HSIZE x VSIZE (behavior spec §4); an unset mode
    // still gets a 1 x 1 buffer so the Screen always has a picture
    const uint16_t width = std::max<uint16_t>(1, timing.hsize);
    const uint16_t height = std::max<uint16_t>(1, timing.vsize);
    const bool resized = width != _pictureWidth || height != _pictureHeight || _picture.empty();
    if (resized)
    {
        EveDrawingBarrier(_chip);  // the renderer may still draw into the old buffers
        _pictureWidth = width;
        _pictureHeight = height;
        const size_t pixels = static_cast<size_t>(width) * height;
        _chipFrame.assign(pixels, 0xFF000000u);
        _picture.assign(pixels * 4, 0);
        for (size_t i = 0; i < pixels; i++)
            _picture[i * 4 + 3] = 0xFF;  // opaque black
    }
    const bool drawing = Drawing();
    const bool changed = resized || drawing != _drawing || !_outputSet;
    _drawing = drawing;
    _asyncPresent.store(_showing);
    if (catchUp)
        EveSetOutput(_chip, _chipFrame.data(), width, width, height, _drawing ? 1 : 0);
    else if (changed)
        EveSetOutputAfterLoad(_chip, _chipFrame.data(), width, width, height, _drawing ? 1 : 0);
    _outputSet = true;
    return resized;
}

bool EveHostCard::CaptureLive() const
{
    return !(_context && _context->ttdReplayActive);
}

bool EveHostCard::Drawing() const
{
    // Only a shown picture is drawn, and not while turbo skips the frames
    // (all timing runs either way: nothing the guest sees depends on drawing)
    if (_capture.IsOpen())
        return true;  // a capture hashes every frame
    if (_measureAlways)
        return true;  // line metrics for every frame
    if (_hazardsOn)
        return true;  // the RAM_G hazard check: a frame's reads are known only when it is drawn
    if (_context && _context->ttdReplayActive)
        return true;  // a TTD replay composes the position's picture from what is drawn
    const Screen* screen = _context ? _context->pScreen : nullptr;
    return _showing && !(screen && screen->IsTurboRenderSkip());
}

void EveHostCard::OnChipFrame()
{
    _chipFrames = EveCompletedFrames(_chip);
    if (_hazardsOn) [[unlikely]]
        RecordRamGAccess();
    EveSetLineBudgetMargin(_chip, _lineBudgetMargin.load());  // for the frame now starting
    if (_capture.IsOpen() && CaptureLive())
    {
        // The frame a capture started in is recorded as not drawn: the lines above the start were drawn before the
        // saved state (or not at all), so a replay from that state cannot draw them
        const bool drawn = _drawing && !_captureInFlight;
        if (drawn)
            TakeGpuLines();
        _capture.Frame(EveTotalClocks(_chip), _chipFrames, drawn, _pictureWidth, _pictureHeight,
                       drawn ? Vdac2Capture::HashPicture(_chipFrame.data(), _chipFrame.size()) : 0);
    }
    _captureInFlight = false;
    if (!_showing)
    {
        if (_capture.IsOpen())
            ConfigureOutput();  // follow mode changes: the next frame is drawn at the right size
        return;
    }

    // Set up the next frame first: a new mode resizes the buffers (the frame
    // just finished was drawn for the old size and is not presented), and the
    // drawing switch follows turbo decimation
    const bool drew = _drawing;
    if (ConfigureOutput())
    {
        PublishPicture();
        return;
    }
    if (!drew || _async)
        return;  // nothing new was drawn: the Screen keeps its last frame; or the renderer presents it

    // Not from a throwaway TTD replay (it composes a position's picture and publishes it itself): a latch there
    // would push frames nobody asked to see into the present queue, as MainLoop's native latch gate explains
    TakeGpuLines();
    PresentPicture();
    _latchedFrames++;
    if (_measureAlways.load())
        KeepPresentedMetrics(false);  // the FT812 Debug window shows what the monitor shows
}

void EveHostCard::StampNextFrame()
{
    // The CPU does not move while the chip advances: a frame this advance ends ends at this position
    const Z80* z80 = _context && _context->pCore ? _context->pCore->GetZ80() : nullptr;
    const uint64_t length = _context ? _context->config.frame : 0;
    FrameStamp& slot = _frameStamps[(_chipFrames + 1) % kFrameStamps];
    slot.frameNumber.store(_context ? _context->emulatorState.frame_counter : 0, std::memory_order_relaxed);
    slot.position.store(z80 ? (length << 32) | static_cast<uint32_t>(z80->t) : 0, std::memory_order_relaxed);
}

void EveHostCard::BeforeRelease()
{
    _params.drawThread = false;  // AdvanceTo does not turn it on again
    if (_async)
    {
        EveSetAsyncDrawing(_chip, 0, nullptr, nullptr);
        _async = false;
    }
}

bool EveHostCard::AsyncWanted() const
{
    return _params.drawThread && _chip && !_capture.IsOpen() && !(_context && _context->ttdReplayActive);
}

bool EveHostCard::DropWhenBehindWanted() const
{
    return _async && _context && _context->config.turbo_mode && !_measureAlways.load();
}

void EveHostCard::ConfigureAsync()
{
    const bool want = AsyncWanted();
    if (EveSetAsyncDrawing(_chip, want ? 1 : 0, &EveHostCard::OnRendererFrame, this) != 0)
    {
        MLOGWARNING("%s: the FT812 draws on the emulation thread: %s", _params.name, EveLastError());
        _params.drawThread = false;
        return;
    }
    _async = want;
    _frameEndsAtLastEnd = 0;  // the renderer's counts start again
    if (Screen* screen = _context ? _context->pScreen : nullptr)
        screen->SetExternalSettle(want ? &EveHostCard::SettleFrames : nullptr, this);
}

bool EveHostCard::GpuWanted() const
{
    return _params.gpu && _chip && _gpuUnavailable.empty() && !_measureAlways.load();
}

void EveHostCard::ConfigureGpu()
{
    const bool want = GpuWanted();
    const bool on = EveSetGpuDrawing(_chip, want ? 1 : 0) != 0;
    if (want && !on)
    {
        // No GPU drawing in this build, on this machine or for this chip: the CPU draws, as with FtGpu=0
        const std::string why = EveLastError();
        {
            std::lock_guard<std::mutex> lock(_gpuStatsLock);
            _gpuUnavailable = why;
        }
        MLOGINFO("%s: the FT812 draws on the CPU: %s", _params.name, why.c_str());
    }
    else if (on && !_gpu.load() && !_gpuDeviceLogged)
        MLOGINFO("%s: the FT812 draws on the GPU where it can (FtGpu)", _params.name);
    _gpu.store(on);
}

void EveHostCard::TakeGpuLines()
{
    if (_gpu.load() && !_async)
        EveDrawingBarrier(_chip);
}

void EveHostCard::CheckGpu()
{
    if (!_chip)
        return;
    EveGpuDrawingStats stats{};
    EveGetGpuDrawingStats(_chip, &stats);
    {
        std::lock_guard<std::mutex> lock(_gpuStatsLock);
        _gpuStats.device = stats.device;
        _gpuStats.lines = stats.lines;
        _gpuStats.linesRead = stats.linesRead;
        _gpuStats.pages = stats.pages;
        _gpuStats.submissions = stats.submissions;
        _gpuStats.waitNs = stats.waitNs;
        _gpuStats.why = stats.failure;
    }
    if (!_gpuDeviceLogged && stats.device[0])
    {
        _gpuDeviceLogged = true;
        MLOGINFO("%s: the FT812's GPU: %s", _params.name, stats.device);
    }
    if (!_gpuFailureLogged && stats.failure[0])
    {
        _gpuFailureLogged = true;
        MLOGWARNING("%s: the FT812's GPU failed (%s): the CPU draws", _params.name, stats.failure);
    }
}

void EveHostCard::OnLibraryThread(void*, const char* role)
{
    const std::string name = std::string("FT812 ") + role;  // at most 15 characters (Linux): "FT812 renderer"
    ThreadHelper::setThreadName(name.c_str());
    ThreadHelper::setSupportingPriority();
}

void EveHostCard::OnRendererFrame(void* user, uint64_t frame, int drawn)
{
    // OnChipFrame's presentation, on the renderer thread once the frame's last line is drawn. The buffers are
    // not resized meanwhile (ConfigureOutput waits for the renderer first)
    auto* card = static_cast<EveHostCard*>(user);
    if (!drawn || !card->_asyncPresent.load())
        return;
    const FrameStamp& slot = card->_frameStamps[frame % kFrameStamps];
    const uint64_t position = slot.position.load(std::memory_order_relaxed);
    const uint32_t length = static_cast<uint32_t>(position >> 32);
    const float fraction = length ? std::min(static_cast<float>(static_cast<uint32_t>(position)) / length, 1.0f) : 1.0f;
    card->PresentPicture(slot.frameNumber.load(std::memory_order_relaxed), fraction);
    card->_latchedFrames++;
    if (card->_measureAlways.load())
        card->KeepPresentedMetrics(false);  // the library answers the renderer without waiting
}

void EveHostCard::ConvertFrameToPicture()
{
    ConvertFrame(_picture.data(), nullptr, _chipFrame.size());
}

void EveHostCard::ConvertFrame(uint8_t* out, uint8_t* copy, size_t pixels) const
{
    // ARGB8888 (0xAARRGGBB) -> the framebuffer's RGBA8888 (bytes R, G, B, A), whole words so the compiler
    // vectorises it; into a second buffer in the same pass (the present slot: one read of the frame, not two)
    const uint32_t* in = _chipFrame.data();
    for (size_t i = 0; i < pixels; i++)
    {
        const uint32_t argb = in[i];
        uint32_t rgba;
        if constexpr (std::endian::native == std::endian::little)
            rgba = ((argb >> 16) & 0xFFu) | (argb & 0xFF00u) | ((argb & 0xFFu) << 16) | 0xFF000000u;
        else
            rgba = ((argb << 8) & 0xFFFFFF00u) | 0xFFu;
        std::memcpy(out + i * 4, &rgba, 4);
        if (copy)
            std::memcpy(copy + i * 4, &rgba, 4);
    }
}

void EveHostCard::PresentPicture()
{
    PresentPicture(nullptr);
}

void EveHostCard::PresentPicture(uint64_t frameNumber, float fraction)
{
    Screen::ExternalFrameStamp stamp;
    stamp.frameNumber = frameNumber;
    stamp.fraction = fraction;
    PresentPicture(&stamp);
}

void EveHostCard::PresentPicture(const void* stampPointer)
{
    const auto* stamp = static_cast<const Screen::ExternalFrameStamp*>(stampPointer);
    Screen* screen = _context ? _context->pScreen : nullptr;
    if (!screen || (_context && _context->ttdReplayActive))
    {
        ConvertFrameToPicture();
        return;
    }
    // The picture and the present slot in one pass; no slot to latch: the picture alone
    auto fill = [](void* self, uint8_t* slot, size_t bytes) {
        auto* card = static_cast<EveHostCard*>(self);
        const size_t pixels = card->_chipFrame.size();
        if (bytes == pixels * 4 && card->_picture.size() == bytes)
        {
            card->ConvertFrame(card->_picture.data(), slot, pixels);
            return;
        }
        // Not the picture's size (the Screen latches only its own size): the copy the latch makes
        card->ConvertFrameToPicture();
        std::memcpy(slot, card->_picture.data(), std::min(bytes, card->_picture.size()));
    };
    if (!screen->LatchExternalFrame(fill, this, stamp))
        ConvertFrameToPicture();
}

void EveHostCard::SetLineBudgetMargin(uint32_t percent)
{
    _lineBudgetMargin.store(std::min<uint32_t>(percent, 50));
}

void EveHostCard::SetMeasureAlways(bool on)
{
    _measureAlways.store(on);  // AdvanceTo reconfigures the output when Drawing() changes
}

void EveHostCard::ReadFrameMetrics(Vdac2Control::FrameMetrics& out, bool withLines, bool inFlight)
{
    out = Vdac2Control::FrameMetrics{};
    out.margin = _lineBudgetMargin.load();
    out.measureAlways = _measureAlways.load();
    if (!_chip)
        return;
    EveFrameMetrics block{};
    std::vector<uint16_t> lines;
    if (withLines)
        lines.resize(4096);
    lines.resize(EveGetFrameMetrics(_chip, &block, withLines ? lines.data() : nullptr, lines.size()));
    out.valid = block.valid != 0;
    out.frame = block.frame;
    out.lines = block.lines;
    out.hardBudget = block.hardBudget;
    out.softBudget = block.softBudget;
    out.worstLine = block.worstLine;
    out.worstClocks = block.worstClocks;
    out.totalClocks = block.totalClocks;
    out.linesOverSoft = block.linesOverSoft;
    out.linesOverHard = block.linesOverHard;
    out.lineClocks = std::move(lines);
    EveHostDrawStats last{};
    EveHostDrawStats summary{};
    std::vector<uint32_t> lineNs(withLines ? 4096 : 0);
    const size_t drawn = EveGetHostDrawStats(_chip, &last, &summary, withLines ? lineNs.data() : nullptr, lineNs.size());
    lineNs.resize(std::min(drawn, lineNs.size()));  // the chip fills at most the room given
    out.host.frame = last.frame;
    out.host.valid = last.valid != 0;
    out.host.lines = last.lines;
    out.host.totalNs = last.totalNs;
    out.host.worstLine = last.worstLine;
    out.host.worstLineNs = last.worstLineNs;
    out.host.frames = summary.frames;
    out.host.sumNs = summary.sumNs;
    out.host.maxFrameNs = summary.maxFrameNs;
    out.host.maxFrame = summary.maxFrame;
    out.host.cpuNs = last.cpuNs;
    out.host.sumCpuNs = summary.cpuNs;
    out.host.maxCpuNs = summary.maxCpuNs;
    out.host.maxCpuFrame = summary.maxCpuFrame;
    out.host.maxWorstLine = summary.worstLine;
    out.host.maxWorstLineNs = summary.worstLineNs;
    if (withLines)
    {
        out.host.maxLineNs.resize(4096);
        out.host.maxLineNs.resize(EveGetHostDrawMaxLines(_chip, out.host.maxLineNs.data(), out.host.maxLineNs.size()));
    }
    out.host.lineNs = std::move(lineNs);
    {
        // A copy (CheckGpu): this may run on the renderer thread (KeepPresentedMetrics), which must not wait for itself
        std::lock_guard<std::mutex> lock(_gpuStatsLock);
        out.gpu = _gpuStats;
        if (!_gpuUnavailable.empty())
            out.gpu.why = _gpuUnavailable;
    }
    out.gpu.wanted = _params.gpu;
    out.gpu.on = _gpu.load();
    if (out.gpu.why.empty() && _params.gpu && _measureAlways.load())
        out.gpu.why = "measuring every frame: the CPU draws (it measures the line costs)";
    if (!inFlight)
        return;
    Synchronize();
    ConfigureOutput();  // EveSetOutput catches the drawing up to the chip's position
    out.inFlightKnown = true;
    out.inFlightLinesPassed = EveFrameLinesPassed(_chip);
    if (withLines)
    {
        const uint32_t passed = std::min<uint32_t>(out.inFlightLinesPassed, 4096);
        out.inFlightLineClocks.resize(passed);
        for (uint32_t line = 0; line < passed; ++line)
        {
            EveLineCost cost{};
            EveGetLineCost(_chip, line, &cost);
            out.inFlightLineClocks[line] = cost.valid ? static_cast<int32_t>(cost.totalClocks) : -1;
        }
    }
}

void EveHostCard::KeepPresentedMetrics(bool withInFlight)
{
    Vdac2Control::FrameMetrics metrics;
    ReadFrameMetrics(metrics, true, withInFlight);
    std::lock_guard<std::mutex> lock(_presentedLock);
    _presented = std::move(metrics);
    _presentedKnown = true;
}

bool EveHostCard::PresentedFrameMetrics(Vdac2Control::FrameMetrics& out) const
{
    if (!_showing)
        return false;
    std::lock_guard<std::mutex> lock(_presentedLock);
    if (!_presentedKnown)
        return false;
    out = _presented;
    out.margin = _lineBudgetMargin.load();
    out.measureAlways = _measureAlways.load();
    return true;
}

uint32_t EveHostCard::CaptureChipModel() const
{
    return _params.model == EVE_MODEL_VDAC4 ? Vdac2Capture::kChipModelVdac4 : Vdac2Capture::kChipModel;
}

bool EveHostCard::StartCapture(const std::string& path, std::string* error)
{
    if (!_chip)
    {
        if (error)
            *error = "the FT812 is not available";
        return false;
    }
    WaitChipIdle();
    Synchronize();
    StopCapture();

    // The chip as it is now: the state blob and every memory region
    Vdac2Capture::ChipState state;
    state.state.resize(EveStateSize(_chip));
    EveSaveState(_chip, state.state.data());
    for (size_t i = 0; i < EveRegionCount(_chip); i++)
    {
        EveRegion region{};
        EveGetRegion(_chip, i, &region);
        state.regions.push_back({region.name ? region.name : "", std::vector<uint8_t>(region.base, region.base + region.size)});
    }
    if (!_capture.Open(path, _params.crystalHz, _rom, &state, EveTotalClocks(_chip), CaptureChipModel()))
    {
        if (error)
            *error = "cannot write '" + path + "'";
        return false;
    }
    _captureInFlight = true;  // the frame now in flight is not compared (OnChipFrame)
    ConfigureOutput();  // a capture draws every frame (Drawing)
    MLOGINFO("%s: capturing the FT812 bus to '%s'", _params.name, path.c_str());
    return true;
}

/// region <TTD>

namespace
{
// Card blob layout (version 1): padding-free, followed by the chip's EveSaveState bytes
struct CardBlob
{
    uint8_t version;
    uint8_t showing;
    uint8_t intAsserted;
    uint8_t reserved;
    uint32_t edgeCount;
    uint64_t frameBase;
    uint64_t position;
    uint64_t remainder;
    uint64_t nextEvent;
    uint64_t edges[EveHostCard::kMaxPendingEdges];
};
static_assert(std::is_trivially_copyable_v<CardBlob>, "the card blob is a plain byte image");

static_assert(sizeof(CardBlob) == 8 + 8 * 4 + 8 * EveHostCard::kMaxPendingEdges, "card blob layout drift");
constexpr uint8_t kCardBlobVersion = 1;

uint64_t HashBytes(uint64_t h, const uint8_t* data, size_t size)
{
    // 64-bit multiply-xor over 8-byte words, then the tail: deterministic, ~1 MB in a fraction of a ms
    size_t i = 0;
    for (; i + 8 <= size; i += 8)
    {
        uint64_t word;
        std::memcpy(&word, data + i, 8);
        h = (h ^ word) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < size; i++)
        h = (h ^ data[i]) * 0x100000001b3ull;
    return h;
}
}  // namespace

std::vector<ttd::TTDTimeField> EveHostCard::TtdTimeFields()
{
    // Measured 2026-10-09: frameBase and position advance one frame's tacts every frame at an idle machine
    return {{static_cast<uint16_t>(offsetof(CardBlob, frameBase)), 8},
            {static_cast<uint16_t>(offsetof(CardBlob, position)), 8},
            {static_cast<uint16_t>(offsetof(CardBlob, nextEvent)), 8}};
}

size_t EveHostCard::TtdStateSize() const
{
    return _chip ? sizeof(CardBlob) + EveStateSize(_chip) : 0;
}

void EveHostCard::TtdSaveState(uint8_t* dst) const
{
    if (!_chip)
        return;
    CardBlob blob{};
    blob.version = kCardBlobVersion;
    blob.showing = _showing ? 1 : 0;
    blob.intAsserted = _time.intAsserted;
    blob.edgeCount = static_cast<uint32_t>(_edgeCount);
    blob.frameBase = _time.frameBase;
    blob.position = _time.position;
    blob.remainder = _time.remainder;
    blob.nextEvent = _time.nextEvent;
    std::memcpy(blob.edges, _edges, sizeof(blob.edges));
    std::memcpy(dst, &blob, sizeof(blob));
    EveSaveState(_chip, dst + sizeof(blob));
}

bool EveHostCard::TtdLoadState(const uint8_t* src)
{
    if (!_chip)
        return false;
    CardBlob blob{};
    std::memcpy(&blob, src, sizeof(blob));
    if (blob.version != kCardBlobVersion || blob.edgeCount > kMaxPendingEdges)
        return false;
    if (EveLoadState(_chip, src + sizeof(blob), EveStateSize(_chip)) != 0)
    {
        MLOGWARNING("%s: TTD state not loaded: %s", _params.name, EveLastError());
        return false;
    }
    _time.frameBase = blob.frameBase;
    _time.position = blob.position;
    _time.remainder = blob.remainder;
    _time.nextEvent = blob.nextEvent;
    _time.intAsserted = blob.intAsserted;
    _edgeCount = blob.edgeCount;
    std::memcpy(_edges, blob.edges, sizeof(_edges));
    _chipFrames = EveCompletedFrames(_chip);
    _chipFramesAtLoad = _chipFrames;

    // The output follows the restored mode; the FT812 picture is not state: what a
    // position shows is composed by the TTD replay (TTDPrepareComposedPicture). The load
    // invalidated the drawing (lines drawn again from line 0): they are drawn at the chip's
    // next catch-up, which comes before any input of theirs changes, not here. A live state
    // put back after a seek is often loaded again before it runs (ttd-design.md §9.4)
    const bool showingChanged = (blob.showing != 0) != _showing;
    _showing = blob.showing != 0;
    const bool resized = ConfigureOutput(false);
    _owedFromLoad = true;
    if (showingChanged || resized)
        PublishPicture();
    return true;
}

// Memory blob (zero runs dropped): u32 magic "VZR1", u32 encoded bytes after the
// header, then tokens per region in region order. A token is a u32: bit 31 set =
// a run of (token & 0x7FFFFFFF) zero bytes; clear = that many bytes follow as they
// are. Zero runs shorter than kZeroRunMin stay in the data (a run costs a token and
// splits the data around it: 8 bytes; zstd shrinks short zero stretches anyway).
// No token crosses a region boundary. Worst case (no long zero run): the regions'
// size + 12 bytes; the fixed-size blob's tail is zero, which zstd stores in a few bytes
constexpr uint32_t kZeroRunMagic = 0x3152'5A56;  // "VZR1"
constexpr size_t kZeroRunMin = 64;
constexpr size_t kZeroRunHeader = 8;

namespace
{
/// The region the chip added after the blob's format was set (CMD_SNAPSHOT's RAM_SCREENSHOT): the blob keeps it last,
/// and a blob written before it ends with the regions before it
constexpr const char* kLateRegion = "SCREENSHOT";

bool IsLateRegion(const EveRegion& region)
{
    return region.name != nullptr && std::strcmp(region.name, kLateRegion) == 0;
}

/// The chip's regions in the blob's order: the chip's own order, the late region moved to the end
std::vector<EveRegion> BlobRegions(EveChip* chip)
{
    std::vector<EveRegion> regions;
    EveRegion late{};
    bool hasLate = false;
    for (size_t i = 0; i < EveRegionCount(chip); i++)
    {
        EveRegion region{};
        EveGetRegion(chip, i, &region);
        if (IsLateRegion(region))
        {
            late = region;
            hasLate = true;
        }
        else
            regions.push_back(region);
    }
    if (hasLate)
        regions.push_back(late);
    return regions;
}
}  // namespace

size_t EveHostCard::TtdMemorySize() const
{
    if (!_chip)
        return 0;
    size_t size = kZeroRunHeader;
    for (size_t i = 0; i < EveRegionCount(_chip); i++)
    {
        EveRegion region{};
        EveGetRegion(_chip, i, &region);
        size += region.size + 4;  // worst case: one data token per region
    }
    return size;
}

namespace
{
/// Length of the zero run starting at `p`, at most `max` bytes (8 bytes at a time)
size_t ZeroRun(const uint8_t* p, size_t max)
{
    size_t n = 0;
    while (n + 8 <= max)
    {
        uint64_t word;
        std::memcpy(&word, p + n, 8);
        if (word != 0)
            break;
        n += 8;
    }
    while (n < max && p[n] == 0)
        ++n;
    return n;
}

void PutToken(uint8_t*& out, uint32_t token)
{
    std::memcpy(out, &token, 4);
    out += 4;
}
}  // namespace

uint8_t* EveHostCard::TtdEncodeZeroRuns(const uint8_t* p, size_t size, uint8_t* out)
{
    // The tokens are the region's maximal zero runs of kZeroRunMin+ bytes and the data between them. Such a run
    // holds a whole 8-byte word at an offset that is a multiple of 8: only those words are looked at, then the run
    // through a zero one is measured both ways (it cannot reach back past the last run measured: a nonzero byte
    // or the region's start ends that one)
    size_t dataStart = 0;
    size_t measured = 0;  // offsets below are inside a run already measured
    auto flushData = [&](size_t end) {
        if (end > dataStart)
        {
            PutToken(out, static_cast<uint32_t>(end - dataStart));
            std::memcpy(out, p + dataStart, end - dataStart);
            out += end - dataStart;
        }
    };
    for (size_t at = 0; at + 8 <= size; at += 8)
    {
        if (at < measured)
            continue;
        uint64_t word;
        std::memcpy(&word, p + at, 8);
        if (word != 0)
            continue;
        size_t start = at;
        while (start > measured && p[start - 1] == 0)
            --start;
        const size_t end = at + ZeroRun(p + at, size - at);
        measured = end;
        if (end - start >= kZeroRunMin)
        {
            flushData(start);
            PutToken(out, 0x8000'0000u | static_cast<uint32_t>(end - start));
            dataStart = end;
        }
    }
    flushData(size);
    return out;
}

size_t EveHostCard::TtdSaveMemory(uint8_t* dst) const
{
    if (!_chip)
        return 0;
    uint8_t* out = dst + kZeroRunHeader;
    for (const EveRegion& region : BlobRegions(_chip))
        out = TtdEncodeZeroRuns(region.base, region.size, out);
    const uint32_t encoded = static_cast<uint32_t>(out - dst - kZeroRunHeader);
    std::memcpy(dst, &kZeroRunMagic, 4);
    std::memcpy(dst + 4, &encoded, 4);
    return static_cast<size_t>(out - dst);
}

void EveHostCard::TtdSaveMemoryHeader(uint8_t* dst)
{
    const uint32_t encoded = 0;
    std::memcpy(dst, &kZeroRunMagic, 4);
    std::memcpy(dst + 4, &encoded, 4);
}

bool EveHostCard::TtdLoadMemory(const uint8_t* src)
{
    if (!_chip)
        return false;
    uint32_t magic = 0;
    uint32_t encoded = 0;
    std::memcpy(&magic, src, 4);
    std::memcpy(&encoded, src + 4, 4);
    if (magic != kZeroRunMagic || encoded > TtdMemorySize() - kZeroRunHeader)
        return false;
    const uint8_t* in = src + kZeroRunHeader;
    const uint8_t* end = in + encoded;
    for (const EveRegion& region : BlobRegions(_chip))
    {
        if (in == end && IsLateRegion(region))
        {
            std::memset(region.base, 0, region.size); // a blob from before the region: as the chip powers up
            continue;
        }
        size_t pos = 0;
        while (pos < region.size)
        {
            if (end - in < 4)
                return false;
            uint32_t token;
            std::memcpy(&token, in, 4);
            in += 4;
            const size_t length = token & 0x7FFF'FFFFu;
            if (length == 0 || length > region.size - pos)
                return false;
            if (token & 0x8000'0000u)
                std::memset(region.base + pos, 0, length);
            else
            {
                if (static_cast<size_t>(end - in) < length)
                    return false;
                std::memcpy(region.base + pos, in, length);
                in += length;
            }
            pos += length;
        }
    }
    EveMemoryRestored(_chip);
    return in == end;
}

void EveHostCard::TtdMaskNonState(uint8_t* state, size_t size) const
{
    // The chip's metrics block measures the drawing, not the chip: lines drawn on the GPU (whose Vulkan device is made
    // on a thread of its own, seconds late on a busy host) and frames left undrawn (turbo, a hidden picture) are not
    // measured, while a TTD replay draws every line. The blob keeps the block (a restore puts it back); what tells a
    // divergence (the state hash, the replay check) leaves it out
    if (!_chip || state == nullptr)
        return;
    size_t metricsOffset = 0;
    size_t metricsSize = 0;
    EveStateMetricsRange(&metricsOffset, &metricsSize);
    if (sizeof(CardBlob) + metricsOffset + metricsSize <= size)
        std::memset(state + sizeof(CardBlob) + metricsOffset, 0, metricsSize);
}

uint64_t EveHostCard::TtdStateHash() const
{
    std::vector<uint8_t> state(TtdStateSize());
    if (state.empty())
        return 0;
    TtdSaveState(state.data());
    TtdMaskNonState(state.data(), state.size());
    return HashBytes(0xcbf29ce484222325ull, state.data(), state.size());
}

uint64_t EveHostCard::TtdMemoryHash() const
{
    uint64_t h = 0xcbf29ce484222325ull;
    if (!_chip)
        return h;
    for (size_t i = 0; i < EveRegionCount(_chip); i++)
    {
        EveRegion region{};
        EveGetRegion(_chip, i, &region);
        h = HashBytes(h, region.base, region.size);
    }
    return h;
}

unsigned EveHostCard::TTDLeadInFrames() const
{
    // The replay from the checkpoint of the target frame minus the lead-in must hold two whole FT812 frames: the
    // one shown (inside a frame: in flight) and the one under it. The frame in flight at the checkpoint is drawn
    // again from line 0 with the checkpoint's inputs, so its lines above the checkpoint are not the ones the
    // machine showed. (lead-in + 1) machine frames >= 2 FT812 frames
    if (!_chip)
        return 1;
    EveTiming timing{};
    EveGetTiming(_chip, &timing);
    const uint64_t hz = EveSystemClockHz(_chip);
    if (hz == 0 || timing.framePeriodClocks == 0)
        return 1;
    const uint64_t twoFrames = (2 * timing.framePeriodClocks * kRasterHz + hz - 1) / hz;  // raster tacts
    const uint64_t frames = (twoFrames + kFrameTacts - 1) / kFrameTacts;
    return static_cast<unsigned>(std::clamp<uint64_t>(frames, 2, 16) - 1);
}

bool EveHostCard::TTDComposedPictureComplete() const
{
    // Not shown: the machine's own raster is the picture. Else two FT812 frames ended since the checkpoint: the
    // one under the frame in flight (or the one shown at a frame boundary) started after it
    return !_chip || !_showing || EveCompletedFrames(_chip) >= _chipFramesAtLoad + 2;
}

void EveHostCard::TTDPrepareComposedPicture(bool frameTarget)
{
    if (!_chip)
        return;
    // The chip brought up to the position (it runs behind the CPU until it is asked)
    Synchronize();
    if (!_showing)
        return;
    if (frameTarget)
    {
        KeepPresentedMetrics(false);  // the FT812 frame that finished last: _picture already
        return;
    }

    // Inside a frame: the FT812 frame in flight, drawn up to the position over its
    // previous frame. The library draws lines lazily (at a frame end or before a
    // memory write); handing it the output again draws every line due by now
    ConfigureOutput();
    EveDrawingBarrier(_chip);  // the lines due drawn by the renderer
    if (_chipFrame.size() * 4 == _picture.size())
        ConvertFrameToPicture();
    KeepPresentedMetrics(true);  // with the lines of the frame in flight drawn so far
}

/// endregion

bool EveHostCard::StopCapture()
{
    if (!_capture.IsOpen())
        return false;
    WaitChipIdle();
    Synchronize();
    _capture.Close(EveTotalClocks(_chip));
    ConfigureOutput();
    MLOGINFO("%s: capture '%s' finished, %llu bytes", _params.name, _capture.GetStats().path.c_str(),
             static_cast<unsigned long long>(_capture.GetStats().bytesWritten));
    return true;
}

/// A transaction's byte: the header, then the data (a read's data after its dummy byte, as MISO)
void EveHostCard::HistoryByte(uint8_t mosi, uint8_t miso)
{
    const uint32_t i = _transactionBytes++;
    if (i < 3)
    {
        _transaction.header[i] = mosi;
        return;
    }
    const bool read = (_transaction.header[0] >> 6) == 0;
    if (read && i == 3)
        return;  // the dummy byte
    const uint32_t at = i - (read ? 4 : 3);
    if (at < sizeof(_transaction.data))
        _transaction.data[at] = read ? miso : mosi;
    _transaction.length = at + 1;
}

void EveHostCard::select(bool selected)
{
    Synchronize();
    if (!_chip)
        return;
    EveSelect(_chip, selected ? 1 : 0);
    if (CaptureLive())
        _capture.Select(EveTotalClocks(_chip), selected);
    if (_pollOpen && !selected) [[unlikely]]
        PollDeselect();
    if (_hazardsOn) [[unlikely]]
        HazardSelect(selected);
    _pollOpen = selected && _context && _context->pPollMonitor && _pinnedNow == kNotPinned;
    _byteWatch = _pollOpen || _hazardsOn;
    _pollBytes = 0;
    if (_history.On() && !(_context && _context->ttdReplayActive)) [[unlikely]]
    {
        if (!selected && _transactionBytes != 0)
            _history->Push(_transaction);
        _transaction = {};
        _transactionBytes = 0;
        if (selected)
        {
            _transaction.frame = _context ? _context->emulatorState.frame_counter : 0;
            _transaction.clock = EveTotalClocks(_chip);
        }
    }
    SampleInt(_time.position);
    PlanNextEvent();
}

uint8_t EveHostCard::exchange(uint8_t mosi)
{
    Synchronize();
    if (!_chip)
        return 0xFF;
    const uint8_t miso = EveExchange(_chip, mosi);
    if (CaptureLive())
        _capture.Byte(EveTotalClocks(_chip), mosi, miso);
    if (_history.On()) [[unlikely]]
        HistoryByte(mosi, miso);
    if (_byteWatch) [[unlikely]]
    {
        if (_pollOpen)
            PollByte(mosi, miso);
        if (_hazardsOn)
            HazardByte(mosi);
    }
    // A register write can raise INT_N at once (INT_EN with flags pending)
    // or release it (the REG_INT_FLAGS read)
    SampleInt(_time.position);
    PlanNextEvent();
    return miso;
}

void EveHostCard::PollByte(uint8_t mosi, uint8_t miso)
{
    // 3 address bytes (bits 23:22 00: a read), a dummy byte, then the data, least significant first
    const uint32_t index = _pollBytes++;
    if (index < 3)
        _pollAddress = (_pollAddress << 8) | mosi;
    else if (index == 3)
        _pollValue = 0;
    else if (index < 8)
        _pollValue |= static_cast<uint32_t>(miso) << (8 * (index - 4));
}

void EveHostCard::PollDeselect()
{
    // A register read of 1..4 data bytes: REG_* (#302000..) and the media FIFO / tracker registers (#309000..)
    const uint32_t address = _pollAddress & 0x3FFFFF;
    const bool read = (_pollAddress & 0xC00000) == 0;
    const bool reg = (address >= 0x302000 && address < 0x303000) || (address >= 0x309000 && address < 0x30A000);
    // Through the Z-Controller a read clocks one byte more than it keeps (an IN of #57 returns the previous
    // exchange and starts the next): 1..4 data bytes are 2..5 exchanges after the dummy
    if (read && reg && _pollBytes >= 5 && _pollBytes <= 9)
        ReportPollRead(*_context, PollSource::Ft812Register, address, _pollValue);
    _pollAddress = 0;
}

void EveHostCard::Transaction(const uint8_t* mosi, uint8_t* miso, size_t count)
{
    if (!_chip || (_capture.IsOpen() && CaptureLive()) || _history.On() || (_context && _context->pPollMonitor) ||
        _hazardsOn)
    {
        // Not the virtual calls: a subclass's select / exchange is its own bus, not this chip's
        EveHostCard::select(true);
        for (size_t i = 0; i < count; i++)
        {
            const uint8_t value = EveHostCard::exchange(mosi[i]);
            if (miso)
                miso[i] = value;
        }
        EveHostCard::select(false);
        return;
    }
    Synchronize();
    EveSelect(_chip, 1);
    SampleInt(_time.position);
    for (size_t i = 0; i < count; i++)
    {
        const uint8_t value = EveExchange(_chip, mosi[i]);
        if (miso)
            miso[i] = value;
        // A register byte can raise or release INT_N: sampled per byte as the byte path does
        SampleInt(_time.position);
    }
    EveSelect(_chip, 0);
    SampleInt(_time.position);
    PlanNextEvent();
}

void EveHostCard::WriteWords(uint32_t address, const uint8_t* words, size_t count)
{
    // A capture or a history records the bytes of each transaction: those go as transactions
    const bool pass = _chip && !(_capture.IsOpen() && CaptureLive()) && !_history.On() && !_hazardsOn;
    size_t done = 0;
    while (done < count)
    {
        const uint32_t at = address + 4 * static_cast<uint32_t>(done);
        if (pass)
        {
            Synchronize();
            const size_t stored = EveWriteRamGWords(_chip, at & 0x3FFFFF, words + 4 * done, count - done);
            if (stored != 0)
            {
                // RAM_G stores change neither INT_N nor the next event: once, as the last transaction did
                SampleInt(_time.position);
                PlanNextEvent();
                done += stored;
                continue;
            }
        }
        const uint8_t* word = words + 4 * done;
        const uint8_t mosi[7] = {static_cast<uint8_t>(0x80 | ((at >> 16) & 0x3F)), static_cast<uint8_t>(at >> 8),
                                 static_cast<uint8_t>(at), word[0], word[1], word[2], word[3]};
        EveHostCard::Transaction(mosi, nullptr, sizeof(mosi));
        ++done;
    }
}

#else // ENABLE_VDAC2

// A build without the FT812 library: the decoder never fits a card (a
// configuration that needs one is refused at load), but the decoder's calls
// still link against these. Nothing here runs
EveHostCard::EveHostCard(EmulatorContext* context, std::function<uint32_t()> rasterInFrame, Params params)
    : _context(context), _params(std::move(params)), _rasterInFrame(std::move(rasterInFrame)),
      _history(context ? &context->histories : nullptr, std::string(_params.historyId), _params.historyLabel, 4096)
{
}
void EveHostCard::HistoryByte(uint8_t, uint8_t) {}
EveHostCard::~EveHostCard() = default;
void EveHostCard::PowerOn() {}
void EveHostCard::PowerOnAt(uint64_t) {}
void EveHostCard::OnFrameEnd() {}
void EveHostCard::Synchronize() {}
void EveHostCard::CatchUpPicture(void*) {}
void EveHostCard::SetShowing(bool) {}
size_t EveHostCard::TakeIntEdges(uint32_t, uint32_t*, size_t) { return 0; }
void EveHostCard::IntEdgeWatch(const bool*& hold, const uint64_t*& frameBase, const uint64_t*& nextEvent,
                               const size_t*& edgeCount) const
{
    hold = nullptr;
    frameBase = nullptr;
    nextEvent = nullptr;
    edgeCount = nullptr;
}
bool EveHostCard::StartCapture(const std::string&, std::string* error)
{
    if (error)
        *error = "this build has no FT812 support";
    return false;
}
bool EveHostCard::StopCapture() { return false; }
void EveHostCard::StartDisplayLog(size_t, bool) {}
bool EveHostCard::WalkDisplayList(bool, size_t, EveDisplayListWalk& out)
{
    out = EveDisplayListWalk{};
    return false;
}
bool EveHostCard::WalkKeptList(const EveDisplayLog::KeptList&, size_t, EveDisplayListWalk& out)
{
    out = EveDisplayListWalk{};
    return false;
}
void EveHostCard::StopDisplayLog() {}
void EveHostCard::SetLineBudgetMargin(uint32_t percent) { _lineBudgetMargin.store(percent > 50 ? 50 : percent); }
void EveHostCard::SetMeasureAlways(bool on) { _measureAlways.store(on); }
void EveHostCard::ReadFrameMetrics(Vdac2Control::FrameMetrics& out, bool, bool) { out = Vdac2Control::FrameMetrics{}; }
void EveHostCard::CheckGpu() {}
bool EveHostCard::PresentedFrameMetrics(Vdac2Control::FrameMetrics&) const { return false; }
void EveHostCard::select(bool) {}
uint8_t EveHostCard::exchange(uint8_t) { return 0xFF; }
void EveHostCard::Transaction(const uint8_t*, uint8_t* miso, size_t count)
{
    if (miso)
        for (size_t i = 0; i < count; i++)
            miso[i] = 0xFF;
}
void EveHostCard::WriteWords(uint32_t, const uint8_t*, size_t) {}
std::vector<ttd::TTDTimeField> EveHostCard::TtdTimeFields() { return {}; }
size_t EveHostCard::TtdStateSize() const { return 0; }
void EveHostCard::TtdSaveState(uint8_t*) const {}
bool EveHostCard::TtdLoadState(const uint8_t*) { return false; }
size_t EveHostCard::TtdMemorySize() const { return 0; }
size_t EveHostCard::TtdSaveMemory(uint8_t*) const { return 0; }
void EveHostCard::TtdSaveMemoryHeader(uint8_t*) {}
uint8_t* EveHostCard::TtdEncodeZeroRuns(const uint8_t*, size_t, uint8_t* out) { return out; }
bool EveHostCard::TtdLoadMemory(const uint8_t*) { return false; }
void EveHostCard::TtdMaskNonState(uint8_t*, size_t) const {}
uint64_t EveHostCard::TtdStateHash() const { return 0; }
uint64_t EveHostCard::TtdMemoryHash() const { return 0; }
unsigned EveHostCard::TTDLeadInFrames() const { return 1; }
void EveHostCard::TTDPrepareComposedPicture(bool) {}
bool EveHostCard::TTDComposedPictureComplete() const { return true; }

#endif // ENABLE_VDAC2
