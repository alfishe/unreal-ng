#pragma once

/// @file soundchip_neogs.h
/// @brief NeoGS sound card (NedoPC): a real Z80 plus FPGA glue - 2/4 MB RAM,
/// 512 KB flash, four switchable windows, eight DAC channels, an interrupt
/// controller, SPI masters for an SD card and an MP3 decoder, DMA
/// (design: docs/inprogress/2026-09-19-general-sound/neogs-tdd.md).
///
/// The third personality of the General Sound slot (GSType=NGS). It runs the
/// card's own flash firmware unchanged: the loader from flash page 0, which
/// copies the GS-compatible main ROM into RAM (or loads NEOGS.ROM from the SD
/// card) and starts it at 20 MHz.
///
/// Time is counted in base ticks of 1/120,000,000 s (§5.2): the card CPU runs
/// at 24, 20, 12 or 10 MHz (5, 6, 10 or 12 ticks per cycle, GSCFG0 bits 5:4,
/// taking effect from the next instruction), while the timer and the DAC run
/// from the 24 MHz crystal (5 ticks per clock), phase-locked to each other and
/// free-running from power-on.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "3rdparty/unreal-z80/z80cpu.h"
#include "common/sound/filters/filterdcblocker.h"
#include "common/modulelogger.h"
#include "emulator/bus/bustap.h"
#include "emulator/bus/spitapdevice.h"
#include "emulator/io/flash/flash29f040b.h"
#include "emulator/io/sdcard/sdcardspi.h"
#include "emulator/media/mediaslot.h"
#include "emulator/platform.h"
#include "emulator/sound/audio.h"
#include "emulator/sound/chips/gs/generalsoundcard.h"
#include "emulator/sound/chips/gs/gsaudioout.h"
#include "emulator/sound/chips/gs/gscardrunner.h"
#include "emulator/sound/chips/gs/gscpuregisters.h"
#include "emulator/sound/chips/gs/gshostclock.h"
#include "emulator/sound/chips/gs/gsmailbox.h"
#include "emulator/sound/chips/gs/gsmodulereplay.h"
#include "emulator/sound/chips/gs/gsporttrace.h"
#include "emulator/sound/chips/neogs/neogsdma.h"
#include "emulator/sound/chips/neogs/neogsinterrupts.h"
#include "emulator/sound/chips/neogs/neogsmemory.h"
#include "emulator/sound/chips/neogs/neogssound.h"
#include "emulator/sound/chips/neogs/neogsspi.h"
#include "emulator/sound/chips/neogs/neogszxdma.h"
#include "emulator/sound/chips/neogs/vs10xx.h"
#include "debugger/history/devicehistory.h"
#include "sysdefs.h"

class EmulatorContext;
namespace ttd
{
enum class TTDExternalEventKind : uint8_t;
}

/// The card's own counters beside its devices' (neogs-automation-design.md §4.1, §4.3, §4.9, §4.11): statistics,
/// not machine state (no snapshot)
struct NeoGSCounters
{
    uint64_t interrupts[3] = {};   // accepted, by source: timer, SD DMA, MP3 DMA (the request the acknowledge served)
    uint64_t interruptsNoSource = 0; // accepted with no enabled request left (IM 2 vector #FF)
    uint64_t clockSwitches = 0;    // GSCFG0 clock changes applied
    uint64_t sdInserts = 0;
    uint64_t sdEjects = 0;
    uint64_t flashSaves = 0;
};

class SoundChip_NeoGS : public GeneralSoundCard, public ttd::ITTDRegionSource, private NeoGSDma::Host,
                        private NeoGSZxDma::Host
{
    /// region <ModuleLogger definitions for Module/Submodule>
protected:
    ModuleLogger* _logger = nullptr;
    /// endregion </ModuleLogger definitions for Module/Submodule>

public:
    // Time base (§5.2)
    static constexpr double TICKS_PER_SECOND = 120e6;
    static constexpr int64_t TICKS_PER_CRYSTAL = 5;            // 24 MHz crystal
    static constexpr int64_t CRYSTAL_PER_DAC_SIDE = 320;       // 75 kHz, L and R alternate
    static constexpr int64_t TICKS_PER_DAC_SIDE = CRYSTAL_PER_DAC_SIDE * TICKS_PER_CRYSTAL; // 1,600
    static constexpr int64_t TIMER_SYNC_CYCLES = 2;            // tick -> controller, card clocks

    /// Base ticks per card CPU cycle for GSCFG0 bits 5:4 (#00 24 MHz, #10 12,
    /// #20 20, #30 10)
    static constexpr int64_t ticksPerCycleFor(uint8_t gscfg0)
    {
        constexpr int64_t table[4] = {5, 10, 6, 12};
        return table[(gscfg0 >> 4) & 3];
    }

    // GSCFG0
    static constexpr uint8_t GSCFG0_RESET = 0x30;
    static constexpr uint8_t GSCFG0_MAIN_ROM = 0x23; // RAM mode, RAMRO, 20 MHz

    // Main ROM v1.11 facts (neogs-tdd.md §4.2)
    static constexpr uint16_t MAIN_ROM_COMINT = 0x026E; // command poll loop (IN A,(ZXSTAT))
    static constexpr uint32_t FLASH_MAIN_ROM = 0x10000;  // GS105 source in flash
    static constexpr size_t MAIN_ROM_SIZE = 0x8000;

    SoundChip_NeoGS(EmulatorContext* context, const NeoGSConfig& config, size_t sampleRate = 44100);
    ~SoundChip_NeoGS() override;

    SoundChip_NeoGS() = delete;
    SoundChip_NeoGS(const SoundChip_NeoGS&) = delete;
    SoundChip_NeoGS& operator=(const SoundChip_NeoGS&) = delete;

    /// region <GeneralSoundCard>
    void reset() override;       // cold boot of the whole card
    void resetCard() override;   // host #33 = 100: FPGA registers + CPU, from the loader
    void hostReset() override;   // any emulator reset is a cold boot (§3.4)
    void loadROM(const std::string& flashPath) override;

    void handleFrameStart() override;
    void handleFrameEnd(size_t expectedSamples = 0) override;
    void onEmulatorPaused() override;

    int16_t* getBuffer() override { return _buffer; }
    int16_t* getAuxBuffer() override { return _mp3 ? _mp3Buffer : nullptr; }
    bool hadAuxAudioActivityLastFrame() const override { return _mp3WasActive; }
    bool hadDmaActivityLastFrame() const override { return _dmaWasActive; }
    bool hadHostTransferActivityLastFrame() const override { return _zxDmaWasActive; }
    void setSampleRate(size_t sampleRate) override;
    void setSynthesisSuppressed(bool suppressed) override;
    bool isSynthesisSuppressed() const override { return _synthesisSuppressed; }

    uint8_t readStatus() override;
    uint8_t readData() override;
    void sendCommand(uint8_t cmd) override;
    void sendData(uint8_t data) override;
    void triggerNMI() override;

    uint8_t getStatusRaw() const override { return LiveRead(_mb.status); }  // tools, live
    uint8_t getDataFromHost() const override { return LiveRead(_mb.dataFromHost); }
    uint8_t getDataToHost() const override { return LiveRead(_mb.dataToHost); }
    uint8_t getCommandFromHost() const override { return LiveRead(_mb.commandFromHost); }
    size_t getCommandQueueCount() const override { return (LiveRead(_mb.status) & 0x01) ? 1 : 0; }
    size_t getDataQueueCount() const override { return (LiveRead(_mb.status) & 0x80) ? 1 : 0; }
    uint8_t getMPAG() const override { return _mem.lastMpagLive(); }  // tools, live
    uint8_t getChannelSample(int channel) const override { return _snd.sampleLive(channel); }  // tools, live
    uint8_t getChannelVolume(int channel) const override { return _snd.volume(channel); }
    bool isROMLoaded() const override { return _flashLoaded; }
    size_t getRamSizeKB() const override { return _mem.ramSize() / 1024; }
    bool hadAudioActivityLastFrame() const override { return _wasActive; }
    int channelCount() const override { return NeoGSSound::CHANNELS; }
    bool isReadyForCommands() const override;

    bool hasCoprocessor() const override { return true; }
    GSCardImplementation implementation() const override { return GSCardImplementation::NGS; }
    std::string deviceDescription() const override;
    bool isCPUHalted() const override { return _cpu && Z80CpuHalted(_cpu) != 0; }
    uint16_t getCPUReg(GSCpuRegister reg) const override;
    // Card CPU debugging (gs-debugger design §4)
    bool setDebugHooks(IGSDebugHooks* hooks) override;
    CardPage mapCardAddress(uint16_t addr) const override;
    uint32_t cardPageCount(CardPage::Kind kind) const override;
    const uint8_t* cardRomPage(uint32_t page) const override;
    const uint8_t* cardRamPage(uint32_t page) const override;
    /// RAM pages 0-1 once the main ROM runs (the loader's copy, or NEOGS.ROM from the SD card), else the flash copy
    /// at FLASH_MAIN_ROM the loader will start
    const uint8_t* firmwarePage(uint32_t page) const override;
    CardPage firmwareCardPage(uint32_t page) const override;
    /// RAM pages 0-1 as they were when the main ROM started (the loader's copy, or NEOGS.ROM), kept from that moment;
    /// without it (before the start, a state loaded from elsewhere) the flash copy at FLASH_MAIN_ROM
    const uint8_t* firmwareBaselinePage(uint32_t page) const override;
    bool cardRegisters(Z80CpuRegisters& out) const override;
    int64_t cardTime() const override { return _runner.nowLive(); }  // tools, live
    void catchUpToHost() override;
    int64_t hostLead() const override;
    int64_t cardFrameTime() const override { return _runner.nowLive() - LiveRead(_frameStartTicks); }  // tools, live
    int64_t cardFrameLength() const override { return _frameTicks; }
    bool inFrameEndCatchUp() const override { return _frameEndCatchUp; }
    bool pokeCardMemory(uint16_t addr, uint8_t value) override { return _cpu && _mem.writeRam(addr, value); }
    bool setCardRegisters(const Z80CpuRegisters& regs) override;
    double cardUnitsPerSecond() const override { return TICKS_PER_SECOND; }
    uint32_t cardCpuClockHz() const override { return cardClockHz(); }

    const GSActivityCounters& getActivityCounters() const override { return _activityCounters; }
    /// The card's own counters (clock switches, interrupts by source, SD and flash events)
    const NeoGSCounters& counters() const { return _counters; }
    void resetActivityCounters() override
    {
        _instructionCountOffset += static_cast<int64_t>(_activityCounters.cpuSteps);   // the count goes on
        _activityCounters = GSActivityCounters{};
    }
    bool cardInstructionCount(uint64_t& count) const override
    {
        // Read live by the tools (the TTD card positions) while the card runs
        count = LiveRead(_activityCounters.cpuSteps) + static_cast<uint64_t>(LiveRead(_instructionCountOffset));
        return LiveRead(_instructionCountKnown);
    }

    void attachPortTrace(GSHistory* history) override { _portTrace.attach(history, _context); }

    // The ZX-DMA ring (_zxDmaTrace) follows the port trace's session verbs
    void startPortTrace() override { _portTrace.start(); _zxDmaTrace.start(); }
    void stopPortTrace() override { _portTrace.stop(); _zxDmaTrace.stop(); }
    void pausePortTrace() override { _portTrace.pause(); _zxDmaTrace.pause(); }
    void resumePortTrace() override { _portTrace.resume(); _zxDmaTrace.resume(); }
    void clearPortTrace() override { _portTrace.clear(); _zxDmaTrace.clear(); }
    /// Tests (core and Qt): a ZX-DMA trace record as the module would make it, the report's decoding without a module
    void zxTraceForTest(bool write, uint32_t address, uint8_t value, uint32_t waitT, bool dropped)
    {
        zxTrace(write, address, value, waitT, dropped);
    }
    bool isPortTraceCapturing() const override { return _portTrace.isCapturing(); }
    bool isPortTraceArmed() const override { return _portTrace.isArmed(); }
    std::vector<GSTraceEvent> getPortTraceEvents() const override { return _portTrace.getAll(); }
    std::vector<GSTraceEvent> getPortTraceLast(size_t count) const override { return _portTrace.getLast(count); }
    std::vector<std::pair<uint64_t, GSTraceEvent>> getPortTraceSide(GSTraceSide side, uint64_t since, size_t last,
                                                                    size_t& matched, uint64_t& lastSeq,
                                                                    uint64_t& evicted) const override
    {
        const GSPortTraceRecorder& trace = side == GSTraceSide::ZxDma ? _zxDmaTrace : _portTrace;
        evicted = trace.totalEvicted();
        return trace.select(side, since, last, matched, lastSeq);
    }
    size_t getPortTraceEventCount() const override { return _portTrace.eventCount(); }
    uint64_t getPortTraceTotalProduced() const override { return _portTrace.totalProduced(); }
    uint64_t getPortTraceTotalEvicted() const override { return _portTrace.totalEvicted(); }

    GSForwardMailbox snapshotMailbox() const override;
    void restoreMailbox(const GSForwardMailbox& snapshot) override;
    void accumulateActivityCounters(const GSActivityCounters& other) override;
    bool captureModuleUpload(std::vector<uint8_t>& bytes, bool& playing) const override;
    void replayModuleUpload(const std::vector<uint8_t>& bytes, bool startPlayback) override;
    /// endregion </GeneralSoundCard>

    // PortDevice (host ports #B3/#BB/#33)
    uint8_t portDeviceInMethod(uint16_t port) override;
    void portDeviceOutMethod(uint16_t port, uint8_t value) override;

    /// region <TTDSerializable>
    size_t TTDStateSize() const override;
    void TTDSaveState(uint8_t* dst) const override;
    void TTDLoadState(const uint8_t* src) override;
    ttd::PeripheralId TTDPeripheralId() const override { return ttd::PeripheralId::NeoGS; }
    /// The card's clocks that advance with time (offsets in serializeFixedState
    /// and the VS10xx block): the engine stores each as its residual from a line
    ttd::TTDDeviceDescriptor TTDDescribe() const override
    {
        ttd::TTDDeviceDescriptor d = ttd::TTDSerializable::TTDDescribe();
        d.runsBehindCpu = true;
        d.timeFields = {{89, 8},     // _timerStrobeAt
                        {105, 8},    // _nextDacCrystal
                        {123, 8},    // _runner.now()
                        {232, 8},    // _nextTimerCrystal
                        {static_cast<uint16_t>(TTD_MP3_OFFSET + 34), 8}};   // VS10xx _now
        return d;
    }
    /// Synced: the card's frame base is where its CPU stood at the frame
    /// start, after the frame end ran it through the frame; the card is at or
    /// after that base and less than a frame past it
    bool TTDSyncedTime(int64_t& offset) const override
    {
        offset = _runner.now() - _frameStartTicks;
        return offset >= 0 && (_frameTicks <= 0 || offset < _frameTicks);
    }

    /// Time-travel engine regions (Phase 1, Step 6): the card RAM (2-4 MB) and
    /// the flash (512 KB), recorded as changed 4 KB pieces
    void TTDRegions(std::vector<ttd::TTDDeviceRegion>& out) override;
    void TTDArmRegions(bool on) override;
    std::string TTDDeviceName() const override { return "NeoGS"; }
    /// Hashes the machine-visible state: registers, devices, not RAM, flash
    /// or decoded audio
    uint64_t TTDHashState() const override;
    /// endregion </TTDSerializable>

    /// region <NeoGS introspection (automation, debugger, tests)>
    uint8_t gscfg0() const { return _gscfg0; }
    /// The DAC's level on one side now, scaled by [NGS] Volume: the mixer's
    /// output before the line output's coupling capacitors (a held level
    /// shows here; getBuffer() passes only its changes)
    int32_t dacLevel(bool right) const { return right ? _outR : _outL; }
    void setStereoMode(NeoGSConfig::StereoMode mode) override { _stereoMode = mode; }
    NeoGSConfig::StereoMode stereoMode() const { return _stereoMode; }
    uint8_t pageRegister(int window) const { return _mem.page(window); }
    bool windowIsFlash(int window) const { return _mem.isFlash(window); }
    bool ledOn() const { return (_led & 1) == 0; } // #01 d0: 0 = on
    // Tools only (the reports, the timeline): read live while the card runs
    uint32_t cardClockHz() const { return static_cast<uint32_t>(TICKS_PER_SECOND / static_cast<double>(ticksPerCycleFor(LiveRead(_gscfg0)))); }
    int64_t cardTicks() const { return _runner.now(); }
    const NeoGSInterrupts& interrupts() const { return _irq; }
    const NeoGSSpi& spi() const { return _spi; }
    const NeoGSDma& dma() const { return _dma; }
    const NeoGSZxDma& zxDma() const { return _zx; }
    NeoGSSpi& spi() { return _spi; }
    NeoGSMemory& memory() { return _mem; }
    /// What the DMA modules tell the card (tests: a module's RAM write without the module)
    NeoGSDma::Host& dmaHost() { return *this; }
    NeoGSZxDma::Host& zxHost() { return *this; }
    const NeoGSMemory& memory() const { return _mem; }
    Flash29F040B& flash() { return _flash; }
    const NeoGSConfig& config() const { return _config; }
    const std::string& flashTitle() const { return _flashTitle; }
    uint8_t peek(uint16_t addr) const { return _mem.peek(addr); }
    /// What the runner may do with this card (GSCardRunner reads these, not the private hooks themselves: a
    /// requires-expression on a befriended private member is false under MSVC 2019, which compiled the sleep out)
    static constexpr bool kRunnerIdleSleep = true;          ///< sleepAllowed() and the rest: the idle loop is slept through
    static constexpr bool kRunnerBatchQuietEvents = true;   ///< sleepQuietEventsBefore()

    /// The firmware's idle poll loop slept through (on by default; off steps it: comparison tests, diagnosis)
    void setIdleSleep(bool on) { _runner.setSleepOn(on); }
    /// Card CPU steps the sleeps stood for (tests, diagnosis)
    uint64_t stepsSlept() const { return _runner.stepsSlept(); }
    uint64_t cardStepsSlept() const override { return stepsSlept(); }
    void poke(uint16_t addr, uint8_t value) { _mem.poke(addr, value); }
    /// Flash persistence ([NGS] FlashWrite, neogs-tdd.md §5.8). In persist
    /// mode a modified flash is saved as neogs-flash-<sha256 of the shipped
    /// image>.rom in the writable folder, and loaded next time in its place;
    /// the shipped image is never modified. saveFlash() also works on demand.
    bool saveFlash() override;
    const std::string& flashPersistPath() const { return _flashPersistPath; }
    /// Where the persisted copy lives (tests and automation may redirect it;
    /// set before loadROM)
    void setFlashPersistFolder(const std::string& folder) { _flashPersistFolder = folder; }

    /// SD card slot `sd.ngs`: insert an image or a folder, eject, inspect.
    /// With a media manager these go through it (the slot's settings from
    /// [MEDIA] / [NGS], the media rules while TTD records); without one (bare
    /// contexts) the card opens the image itself
    static constexpr const char* SD_SLOT_ID = "sd.ngs";
    /// [NGS] SDWrite as the slot's access mode (session / persist / off)
    static AccessMode configuredSdAccess(const NeoGSConfig& config);
    bool insertSdCard(const std::string& path) override;
    bool ejectSdCard() override;
    /// The inserted image or folder (the medium's source), empty = none
    std::string sdCardImage() const override
    {
        if (!sdCardPresent())
            return std::string();
        if (!_sdSlotRegistered)
            return _sd->path();
        std::lock_guard<std::mutex> lock(_sdSourceMutex);
        return _sdSource;
    }
    bool neogsState(NeoGSStateInfo& out) const override;
    void collectStats(GSStatsWriter& sections) const override;
    bool peekCardMemory(uint16_t addr, uint8_t& out) const override
    {
        out = _mem.peek(addr);
        return true;
    }
    std::string firmwareDescription() const override
    {
        return _flashLoaded ? _flashTitle + (_flash.modified() ? " (modified)" : "") : "Missing (no flash image)";
    }
    SdCardSpi* sdCard() { return _sd.get(); }
    Vs10xxDecoder* mp3Decoder() { return _mp3.get(); }
    bool sdCardPresent() const { return _sd && _sd->present(); }

    /// Run the card by itself for `ticks` (tests, module replay)
    void runFor(int64_t ticks) { runTo(_runner.now() + ticks); }
    /// endregion

    /// TTD blob (neogs-tdd.md §7.4): the fixed card state, the SD card's
    /// protocol, the decoder, the DMA modules, ZX-DMA; RAM and flash are the
    /// engine's regions (layout 4)
    static constexpr size_t TTD_FIXED_STATE_SIZE = 256;
    static constexpr size_t TTD_SD_OFFSET = TTD_FIXED_STATE_SIZE;
    static constexpr size_t TTD_MP3_OFFSET = TTD_SD_OFFSET + SdCardSpi::STATE_SIZE;
    static constexpr size_t TTD_DMA_OFFSET = TTD_MP3_OFFSET + Vs10xxDecoder::STATE_SIZE;
    static constexpr size_t TTD_ZX_OFFSET = TTD_DMA_OFFSET + NeoGSDma::STATE_SIZE;
    static constexpr size_t TTD_DEVICE_STATE_END = TTD_ZX_OFFSET + NeoGSZxDma::STATE_SIZE;
    /// 3: + ZX-DMA (neogs-zxdma-design.md §5.9). 4: card RAM and flash left
    /// out - they are the engine's memory regions (a v1 checkpoint carried up
    /// to 4.5 MB of them)
    static constexpr uint8_t TTD_LAYOUT = 4;
    /// The card CPU's instruction count in the fixed part: a little-endian u64, then its flag byte (1: present; a
    /// blob made before the count has 0 there)
    static constexpr size_t TTD_COUNT_OFFSET = 240;
    static constexpr size_t TTD_COUNT_FLAG_OFFSET = 248;

private:
    friend class GSCardRunner<SoundChip_NeoGS>;
    template <class Card>
    friend GSModuleReplayResult gsReplayModuleUpload(Card&, const std::vector<uint8_t>&, bool, size_t*);

    // GSCardRunner hooks
    static constexpr bool kCanStall = true;
    bool nmiPending() const { return _nmiPending; }
    void onNmiAccepted();
    bool intLine() const { return _irq.intLine(); }
    void onIntAccepted();
    void runEvents(int64_t now);
    int64_t unitsPerCycle() const { return _ticksPerCycle; }
    // Sleeping through the firmware's idle poll loop (GSCardRunner): the bus accesses that are not plain RAM / ROM
    // reads or the mailbox status and command reads count as side effects; the quiet events are the timer and the
    // DAC sides (nothing the loop reads changes with them)
    uint32_t busEffects() const { return _busEffects; }
    bool sleepAllowed() const
    {
        return !_nmiPending && _resetRequest == ResetKind::None && _nextTicksPerCycle == _ticksPerCycle &&
               !Z80CpuIntPossible(_cpu);
    }
    int64_t sleepHardStop() const { return std::min(_dma.nextEvent(), _zx.nextEvent()); }
    void onStepsSkipped(uint64_t steps) { _activityCounters.cpuSteps += steps; }
    /// One sleep, one record in each history that is on (the event trace's Idle, the execution history's idle)
    void onSlept(uint16_t head, int64_t start, uint64_t iterations)
    {
        if (_portTrace.isCapturing()) [[unlikely]]
            traceIdle(head, start, iterations);
        recordExecIdle(head, iterations, start);
        if (_runProfile) [[unlikely]]
            _profiler.Idle(start, _runner.now());
        if (_analysis) [[unlikely]]
            analysisIdle(head);
    }
    bool sleepQuietEventsBefore(int64_t end);
    // Forced: the fast and the debug loop both call it, and an outlined call per instruction costs the fast one 4 %
    __forceinline void onStep()
    {
        _activityCounters.cpuSteps++;
        // A GSCFG0 clock change applies from the next instruction
        if (_nextTicksPerCycle != _ticksPerCycle)
            applyClockChange();
    }
    /// The card clock changes now: SPI bytes in flight and DMA steps count
    /// card clocks, so their remaining time follows the new clock
    void applyClockChange();
    void reschedule();
    void scheduleTimer(int64_t tickCrystal);

    // GSModuleReplay hooks
    void replayAdvanceFrame();
    void replayDrainReply();
    void replayRunFor(int64_t ticks) { runFor(ticks); }
    int64_t replayByteStepUnits() const { return 2 * 3200; }                   // two timer periods
    int64_t replayMaxByteWaitUnits() const { return 200 * 239602 * int64_t{10}; } // as the classic card, in ticks

    // Z80 bus callbacks. Never inlined: the CPU calls them through pointers anyway, and a debug callback that inlined
    // one would give its own inlined parts (readMem, cardIn) a second site and push them out of the fast callback
    static UNREAL_NOINLINE uint8_t memReadCb(Z80CPU* cpu, uint16_t addr, int m1State, void* userData);
    static UNREAL_NOINLINE void memWriteCb(Z80CPU* cpu, uint16_t addr, uint8_t value, void* userData);
    static UNREAL_NOINLINE uint8_t portReadCb(Z80CPU* cpu, uint16_t port, void* userData);
    static UNREAL_NOINLINE void portWriteCb(Z80CPU* cpu, uint16_t port, uint8_t value, void* userData);
    static uint8_t intVectorCb(Z80CPU* cpu, void* userData);
    // The same with the debug hooks told (setDebugHooks): the access done, then reported
    static uint8_t memReadDebugCb(Z80CPU* cpu, uint16_t addr, int m1State, void* userData);
    static void memWriteDebugCb(Z80CPU* cpu, uint16_t addr, uint8_t value, void* userData);
    static uint8_t portReadDebugCb(Z80CPU* cpu, uint16_t port, void* userData);
    static void portWriteDebugCb(Z80CPU* cpu, uint16_t port, uint8_t value, void* userData);
    // The same with the card analysis told (gscardanalysis.h; bound only while it is on): the access done, then marked
    static uint8_t memReadAnalysisCb(Z80CPU* cpu, uint16_t addr, int m1State, void* userData);
    static void memWriteAnalysisCb(Z80CPU* cpu, uint16_t addr, uint8_t value, void* userData);
    void analysisRead(Z80CPU* cpu, uint16_t addr, uint8_t value, int m1State);
    void analysisWrite(uint16_t addr);
    void analysisIdle(uint16_t head);
    /// The memory and port callbacks for the debugger's hooks and the analysis now
    void bindBus();
    void bindAnalysisBus() override { bindBus(); }
    /// The catch-up: the fast loop, or the debug loop while a debugger's hooks are set (one test per run)
    void runTo(int64_t target)
    {
        syncExecHistory();
        syncAnalysis();
        if (_debugHooks) [[unlikely]]
            runToDebug(target);
        else if (recordLoopWanted()) [[unlikely]]
            runToRecord(target);
        else
            _runner.runTo(target);
    }
    /// Out of line: the debug loop's and the execution history's code stay away from the fast loop's
    void runToDebug(int64_t target);
    void runToRecord(int64_t target);
    /// The profiler's part (generalsoundcard.h): SP, the code bytes and the HALT latch before the step at `pc`; an
    /// acknowledge with its return address; the run's start with the timer's grid
    void profileStep(uint16_t pc) override;
    void profileInterrupt(bool nmi, int64_t ackUnits) override;
    void beginRun();

    uint8_t readMem(uint16_t addr)
    {
        // Flash reads are timed, #6000-#7FFF reads feed the DAC: neither is a plain read the idle loop may repeat
        if (!_mem.plainRead(addr) || (addr & 0xE000) == 0x6000)
            _busEffects++;
        const uint8_t value = _mem.read(addr, _runner.now());
        if ((addr & 0xE000) == 0x6000)
            dacCapture(addr, value);
        return value;
    }
    void dacCapture(uint16_t addr, uint8_t value);
    uint8_t cardIn(uint16_t port);
    void cardOut(uint16_t port, uint8_t value);

    // Reset paths
    enum class ResetKind : uint8_t { None, Card, Cold };
    void coldBoot();         // power-on: everything, then the boot mode
    void fpgaReset();        // FPGA registers (the #33 / J1 reset)
    void applyBootMode();
    void requestReset(ResetKind kind);
    void writeGscfg0(uint8_t value);
    void writeSctrl(uint8_t value);

    // NeoGSDma::Host
    void dmaStall(int64_t units) override { _runner.stall(units); }
    int64_t dmaUnitsPerCycle() const override { return _ticksPerCycle; }
    void dmaSdByteDone(uint8_t received) override { _spi.state(NeoGSSpi::SD).rx = received; }
    void dmaStarted(NeoGSDma::Module m) override
    {
        if (_debugHooks) [[unlikely]]
            _debugHooks->onEvent(GSCardEvent::DmaStart, 0, static_cast<uint8_t>(m));
    }
    void dmaEnded(NeoGSDma::Module m, bool finished) override
    {
        if (_debugHooks) [[unlikely]]
            _debugHooks->onEvent(GSCardEvent::DmaDone, finished ? 1 : 0, static_cast<uint8_t>(m));
    }
    void dmaRamWritten(uint32_t offset, uint32_t length) override;
    void dmaRamRead(uint32_t offset, uint32_t length) override
    {
        if (_analysis) [[unlikely]]
            _analysis->BusMaster(GSCardAnalysis::SdDma, offset, length, false);
    }

    // NeoGSZxDma::Host (neogs-zxdma-design.md §5.5)
    void zxCatchUp() override { flush(); }
    bool zxHostNowUnits(int64_t& now) const override;
    double zxUnitsPerHostT() const override;
    void zxAddHostWait(uint32_t tStates) override;
    int64_t zxUnitsPerCycle() const override { return _ticksPerCycle; }
    void zxStall(int64_t units) override { _runner.stall(units); }
    int64_t zxStallUntil() const override { return _runner.stallUntil(); }
    bool zxInstall(bool installed) override;
    bool zxHostMemoryBus() const override;
    void onHostBusChanged() override { _zx.hostBusChanged(); }
    uint32_t zxFrame() const override { return currentFrameNumber(); }
    void zxReschedule() override { reschedule(); }
    void zxLateStart(int64_t units) override;
    void zxTrace(bool write, uint32_t address, uint8_t value, uint32_t waitT, bool dropped) override;
    void zxRamWritten(uint32_t offset, uint8_t value) override;
    void zxRamRead(uint32_t offset) override
    {
        if (_analysis) [[unlikely]]
            _analysis->BusMaster(GSCardAnalysis::ZxDma, offset, 1, false);
    }

    // Lazy sync with the host
    void flush();
    /// A host GS port access: catch up, and let ZX-DMA renew its watch window
    void hostPortSync()
    {
        flush();
        _zx.onHostPortAccess();
    }
    int64_t crystalNow() const { return (_runner.now() - _phaseOrigin) / TICKS_PER_CRYSTAL; }
    int64_t crystalToTicks(int64_t crystal) const { return _phaseOrigin + crystal * TICKS_PER_CRYSTAL; }

    // Audio
    void dacSideEvent(int64_t crystal);
    /// One mixer side as the board's DAC gets it
    int32_t mixerLevel(bool right) const
    {
        return _snd.mix(right, _gscfg0) * static_cast<int32_t>(_config.volume) / 16384;
    }
    /// One side with the mixer's channel volumes (host-side, setHostChannelGain): what the listener hears of it
    int32_t hostMixerLevel(bool right) const
    {
        return _snd.mixGained(right, _gscfg0, _hostGain) * static_cast<int32_t>(_config.volume) / 16384;
    }
    /// Both sides after the listening choice (stereo mode): what the output stage is given
    void listeningMix(int32_t& left, int32_t& right) const;
    int64_t blipPosition() const { return _runner.now() / TICKS_PER_CRYSTAL - _frameStartTicks / TICKS_PER_CRYSTAL; }
    int64_t blipFrameLength() const
    {
        return (_frameStartTicks + _frameTicks) / TICKS_PER_CRYSTAL - _frameStartTicks / TICKS_PER_CRYSTAL;
    }

    // Host mailbox writes (ports and automation)
    void onHostDataWrite(uint8_t value);
    void onHostCommandWrite(uint8_t value);

    void traceEvent(GSTraceSide side, uint16_t port, uint8_t value, bool isOut, uint8_t channel = 0, uint8_t extraFlags = 0);
    void traceIdle(uint16_t head, int64_t start, uint64_t iterations);
    uint32_t currentFrameNumber() const;
    void markReplayBarrier(ttd::TTDExternalEventKind kind, const char* reason);
    bool openSdImage(const std::string& path); // no media manager: the card opens the image itself
    SdCardSpi::Type sdType() const;
    void reselectSd();
    void wireBusTaps();
    void serializeFixedState(uint8_t* dst) const;
    void serializeDeviceState(uint8_t* dst, bool machineVisibleOnly) const;

    EmulatorContext* _context;
    NeoGSConfig _config;
    size_t _sampleRate;

    Z80CPU* _cpu = nullptr;
    Flash29F040B _flash;
    NeoGSMemory _mem;
    ttd::TTDRegionTracker _ramTracker;
    ttd::TTDRegionTracker _flashTracker;
    NeoGSInterrupts _irq;
    NeoGSSound _snd;
    // The bus analyzer's view of the card's three SPI masters (docs/inprogress/2026-10-11-bus-analyzer): the taps
    // sit in front of the devices, so the master's bytes and the DMA's are both seen
    BusTap _sdTap{"neogs.sd", BusProtocol::Spi, "NeoGS SD card SPI (SD_SEND / SD_READ, SCTRL chip select, card DMA)"};
    BusTap _sciTap{"neogs.mp3.sci", BusProtocol::Spi, "NeoGS MP3 decoder control SPI (SCI)"};
    BusTap _sdiTap{"neogs.mp3.sdi", BusProtocol::Spi, "NeoGS MP3 decoder data SPI (SDI, no chip select)"};
    SpiTapDevice _sdDevice{_sdTap, 0};
    SpiTapDevice _sciDevice{_sciTap, 0};
    SpiTapDevice _sdiDevice{_sdiTap, 0};
    NeoGSSpi _spi;
    std::unique_ptr<SdCardSpi> _sd;

    // The SD slot the media manager attaches media to (registered while the card is fitted)
    class SdSlot : public IMediaSlot
    {
    public:
        explicit SdSlot(SoundChip_NeoGS& owner);
        const SlotDescriptor& Descriptor() const override { return _descriptor; }
        void Attach(Medium& medium) override;
        void Detach() override;
        bool IsBusy() const override;
        void SetWriteProtectSwitch(bool on) override;
        void SourceChanged(Medium& medium) override;

    private:
        SoundChip_NeoGS& _owner;
        SlotDescriptor _descriptor;
    };
    SdSlot _sdSlot{*this};
    bool _sdSlotRegistered = false;
    bool _sdWriteProtect = false; // the slot's write-protect switch (SSTAT bit 2)
    std::string _sdSource;        // the attached medium's source path
    mutable std::mutex _sdSourceMutex; // _sdSource: a mount writes it with the CPU held, a tool may read it then
    std::unique_ptr<Vs10xxDecoder> _mp3; // absent with MP3Support=none
    /// The MP3 decoder's SCI register writes, `<slot>.mp3` (with the decoder only)
    struct Mp3Record
    {
        uint64_t frame = 0;
        uint8_t reg = 0;
        uint16_t value = 0;
        void ToState(StateNode& node) const;
    };
    std::unique_ptr<history::Registered<Mp3Record>> _mp3History;
    NeoGSDma _dma;
    NeoGSZxDma _zx{*this, _dma, _mem};
    bool _zxLateStartLogged = false;
    GSForwardMailbox _mb;
    GSCardRunner<SoundChip_NeoGS> _runner;

    bool _flashLoaded = false;
    std::string _flashTitle;
    std::string _flashPersistFolder;  // empty: FileHelper::GetWritablePath()
    std::string _flashPersistPath;    // the persisted copy for the loaded image
    bool _mainRomV111 = false;

    // FPGA registers not owned by a component
    uint8_t _gscfg0 = GSCFG0_RESET;
    uint8_t _port09Bit5 = 0;
    uint8_t _led = 0;

    // Timing
    int64_t _ticksPerCycle = 12;      // in effect for the current instruction
    int64_t _nextTicksPerCycle = 12;  // after a GSCFG0 write
    int64_t _phaseOrigin = 0;         // ticks at power-on: crystal phase 0
    int64_t _nextTimerCrystal = 0;    // next regular tick, crystal clocks
    int64_t _timerStrobeAt = 0;       // ... reaching the controller (ticks)
    int64_t _extraStrobeAt = 0;       // TIM_FREQ switch edge (INT64_MAX: none)
    int64_t _nextDacCrystal = 0;      // next mixer side, crystal clocks
    bool _nmiPending = false;
    uint32_t _busEffects = 0;         // GSCardRunner::busEffects
    ResetKind _resetRequest = ResetKind::None;

    // Ready detection (§7.1)
    bool _ready = false;
    int64_t _mainRomStartTicks = -1;  // when GSCFG0 = #23 was first written
    std::vector<uint8_t> _firmwareBaseline;  // RAM pages 0-1 at that moment (firmwareBaselinePage); empty before

    // Host frame bases
    uint64_t _frameStartZxTacts = 0;
    int64_t _frameStartTicks = 0;
    bool _frameEndCatchUp = false;  // inside handleFrameEnd's run (a card hook's edit names the frame)
    int64_t _frameTicks = 0;
    GSHostClock::Rate _tightRate;  // catchUpToHost's conversion, per host instruction in tight mode

    // Audio
    AudioFrameDescriptor _audioDescriptor;
    int16_t* const _buffer = reinterpret_cast<int16_t*>(_audioDescriptor.memoryBuffer);
    GSAudioOut _audio;
    /// The line output's coupling capacitors (one per side): the board passes
    /// no DC. The DAC channels do carry DC - a channel the firmware leaves
    /// idle keeps, at full volume, whatever the boot's memory test last read
    /// through #6000-#7FFF (neogs-tdd.md §3.6). Without the coupling the two
    /// sides sat thousands of units off centre, by different amounts, and
    /// jumped whenever a channel started or stopped. 5 Hz, as for the AY
    static constexpr double OUTPUT_HIGHPASS_HZ = 5.0;
    FilterDCBlocker _couplingL;
    FilterDCBlocker _couplingR;
    bool _synthesisSuppressed = false;
    int32_t _outL = 0; // each side as the board's DAC gets it
    int32_t _outR = 0;
    // Each side with the mixer's channel volumes (host-side, not state; read only while a gain is not unity)
    int32_t _hostOutL = 0;
    int32_t _hostOutR = 0;
    NeoGSConfig::StereoMode _stereoMode = NeoGSConfig::StereoMode::Separated; // listening choice, not state
    bool _frameHadActivity = false;
    bool _wasActive = false;
    AudioFrameDescriptor _mp3Descriptor;
    int16_t* const _mp3Buffer = reinterpret_cast<int16_t*>(_mp3Descriptor.memoryBuffer);
    bool _mp3WasActive = false;
    // Per-frame DMA activity for the HUD: the card's own DMA (SD, MP3) and
    // ZX-DMA (host <-> card), from the byte counters at the previous frame end
    bool _dmaWasActive = false;
    bool _zxDmaWasActive = false;
    uint64_t _dmaBytesSeen = 0;
    uint64_t _zxDmaBytesSeen = 0;

    GSUploadCapture _upload;
    GSActivityCounters _activityCounters;
    NeoGSCounters _counters;
    // The instruction count (cardInstructionCount) = cpuSteps + this; false after a TTD blob without a count
    int64_t _instructionCountOffset = 0;
    bool _instructionCountKnown = true;
    GSPortTraceRecorder _portTrace;
    // The ZX-DMA bytes again, in a ring of their own (the ZX-DMA trace, gszxdmatrace.h): in the port trace's ring the
    // DAC fetches (about 150,000 a second) evict them within half a second. Recorded while it captures; the port
    // trace's verbs drive both
    GSPortTraceRecorder _zxDmaTrace;
    IGSDebugHooks* _debugHooks = nullptr;  // a card CPU debugger (setDebugHooks): the debug loop and bus
};
