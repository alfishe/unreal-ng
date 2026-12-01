#pragma once
#include "stdafx.h"

#include <memory>
#include <string>

#include "emulator/bus/bustap.h"
#include "emulator/cpu/z80.h"
#include "emulator/io/sdcard/sdcardspi.h"
#include "emulator/io/spi/zcontrollerspi.h"
#include "emulator/media/mediaslot.h"
#include "emulator/memory/atm/evoavr.h"
#include "emulator/memory/atm/evoflash.h"
#include "emulator/memory/devicememory.h"
#include "emulator/memory/hostbusoverlay.h"
#include "emulator/platforms/tsconf/tsconfdma.h"
#include "emulator/platforms/tsconf/tsconfarbiter.h"
#include "emulator/platforms/tsconf/tsconfengine.h"
#include "emulator/platforms/tsconf/tsconfhistory.h"
#include "emulator/platforms/tsconf/tsconfinterrupts.h"
#include "emulator/platforms/tsconf/tsconfstate.h"
#include "emulator/ports/portdecoder.h"

class TsConfMemory;
class Screen;
class ScreenTSConf;
class EveHostCard;
class Vdac2Card;
class Vdac4Tang;
class Vdac4Board;

/// TS-Conf (ZX-Evo with the TS-Labs FPGA configuration) port decoder.
///
/// Design: docs/inprogress/2026-09-27-tsconf/technical-design.md §3.7;
/// hardware facts: hardware-spec.md (sections cited in the code). Owns the
/// machine state (TsConfState) and attaches it to TsConfMemory, which maps
/// the windows from it.
///
/// Ports (every mainboard port decodes the full low byte, [V] zports.v):
///   #xxAF     TS registers, register = A[15:8] (§3)
///   #7FFD     A15 = 0, low byte #FD: 128K paging folded into PAGE3 / MEM_CONFIG (§2.3)
///   #xxFD     A15 = 1: AY (BC1 = A14)
///   #xxFE     keyboard / tape / border / beeper
///   #xxFB     Covox (write)
///   #1F..#FF  Beta-128 while DOS or FDD_VIRT[7]; #1F is the joystick otherwise (§8.2)
///   #xxF7     A8 = 1: #EFF7 and the Gluk CMOS (EvoAvr, the board's AVR) (§9)
///   #xxDF     Kempston mouse
///   #57/#77   SD card SPI: the Z-Controller registers (media slot "sd.zc")
///   #xxEF     the TS AVR firmware: 16550 COM port (#F8EF..#FFEF) and ZiFi (NetworkManager fits them)
///   Nemo IDE  checked first (TryIdePortIn / TryIdePortOut)
///
/// M1 hook (IMachineM1Hook, installed only while needed): the DOS trap
/// (#3Dxx fetch in mapped mode with ROM128 = 1), its exit (fetch at >= #4000)
/// and the auto-LCK128 opcode latch.
class PortDecoder_TSConf : public PortDecoder, public IMachineM1Hook
{
public:
    /// The board function that answers one I/O cycle
    enum class PortArm : uint8_t
    {
        ZxBus = 0,       ///< not a mainboard port
        TsRegister,      ///< #xxAF
        Paging7FFD,      ///< #FD with A15 = 0
        Ay,              ///< #FD with A15 = 1
        KeyboardBorder,  ///< #FE
        Covox,           ///< #FB
        Fdc,             ///< #1F/#3F/#5F/#7F/#FF while DOS || FDD_VIRT[7]
        Joystick,        ///< #1F otherwise
        Gluk,            ///< #F7 with A8 = 1
        Mouse,           ///< #DF
        SdData,          ///< #57
        SdConfig,        ///< #77
        ComPort,         ///< #EF
    };

    /// STATUS [2:0] VDAC_VER of the emulated firmware build ([MISC] TS_VDAC):
    /// 0 = the standard `quartus` build (no VDAC, Nemo IDE), 3 = `quartus_vdac`
    /// (5-bit), 7 = `quartus_vdac2` (hardware-spec §0.1, §3.3)
    uint8_t VdacVersion() const { return _context->config.ts_vdac & 0x07; }

    /// region <Constructors / Destructors>
public:
    PortDecoder_TSConf() = delete;
    explicit PortDecoder_TSConf(EmulatorContext* context);
    ~PortDecoder_TSConf() override;
    /// endregion </Constructors / Destructors>

    /// region <Interface methods>
public:
    void reset() override;
    void PowerCycle() override { PowerOn(); }
    uint8_t DecodePortIn(uint16_t port, uint16_t pc) override;
    void DecodePortOut(uint16_t port, uint8_t value, uint16_t pc) override;

    /// The 7FFD lock is TSConf's own latch (§2.3)
    bool IsPagingLocked() const override { return _ts.lock48 != 0; }
    /// A 48K / 128K snapshot: MEM_CONFIG in mapped mode (window 0 = the {service, TR-DOS, 128, 48} ROM group by ~DOS and
    /// ROM128, so #7FFD bit 4 picks the BASIC) with #7FFD decoded as on a 128K (LCK128 = 128K). The reset leaves the normal
    /// mode: window 0 is ROM page 0, whatever #7FFD says, and bits 7:6 of #7FFD add page bits
    void EnterSpectrum128Paging(uint16_t pc) override;

    /// RM_DOS, the disk autostart's quick reset (Core::ResetKeepingClock): straight into TR-DOS, as TS-BIOS hands over
    /// when "Reset to" names ROM #00 and the disk is booted from TR-DOS. Mapped mode, ROM128 = 1, PAGE0 = 0 and DOS on:
    /// window 0 is ROM page 1, TR-DOS 5.04T of zxevo.rom. #7FFD decodes as on a 128K. Every other mode leaves the reset
    /// as it is: the CPU starts in TS-BIOS (ROM page 0), which reads its settings and boots what they name
    void ApplyBootROMDefaults(ROMModeEnum mode) override;
    /// SYS_CONFIG[1:0], the CPU clock TS-BIOS (or the program) set: the quick reset skips TS-BIOS, so the clock it
    /// chose is put back after the reset
    uint16_t GetClockSelect() const override;
    void RestoreClockSelect(uint16_t select) override;

    /// SYS_CONFIG selects 3.5, 7 or 14 MHz
    uint8_t TtdClockUnits() const override { return 4; }

    /// #1F outside DOS answers Joystick::Read()
    bool BoardHasKempstonJoystick() const override { return true; }

    /// #xxEF belongs to the AVR (its 16550 and ZiFi): a ZX-WiFi card does not fit
    bool ReservesLowByte(uint8_t lowByte) const override { return lowByte == 0xEF; }

    /// ZX-Bus cards fit; the serial port is the TS AVR firmware's 16550 + ZiFi
    /// (docs/inprogress/2026-10-02-tsconf-zifi/tdd.md)
    NetworkCapabilities DescribeNetwork() override;

    std::vector<ttd::TTDDeviceType> GetTTDModelStateTypes() const override;
    /// The mouse ports read the AVR's PS/2 mouse registers
    bool PeekMouseRegister(uint8_t reg, uint8_t& value) const override
    {
        value = _evoAvr.Ps2Mouse().PeekRegister(reg);
        return true;
    }
    bool HasMachineMouse() const override { return true; }
    std::vector<std::unique_ptr<ttd::TTDSerializable>> CreateTTDSerializers() const override;
    void CollectTTDRegionSources(std::vector<ttd::ITTDRegionSource*>& out) override
    {
        out.push_back(&_evoAvr);
        out.push_back(&_flash);
    }

    /// region <SD card (hardware-spec §8.1)>
    /// The card is the media manager's slot "sd.zc", as on the ZX-Evo
    /// BaseConf; it outlives Core::Reset() like the board's
    SdCardSpi& GetSdCard() { return _sdCard; }
    ZControllerSpi& GetZController() { return _zc; }
    BusTap& SpiTap() { return _spiTap; }
    /// The FT812 on the IDE connector: the VDAC2 card ([MISC] TS_VDAC2=1) or
    /// the VDAC4 board's Tang ([MISC] TS_VDAC4=1) in a binary with
    /// ENABLE_VDAC2, else nullptr (vdac2-integration-design.md §5)
    EveHostCard* GetEveCard() const { return _vdac2.get(); }
    /// The VDAC4 board's Tang ([MISC] TS_VDAC4=1), else nullptr (design §5)
    Vdac4Tang* GetVdac4Tang() const { return _vdac4Tang; }
    /// The VDAC4 board's ESP32-S3 (SPI slot 2) with its app runtime, else nullptr (design §6, §8)
    Vdac4Board* GetVdac4Board() const { return _vdac4Board.get(); }
    bool PeekEspAppByte(uint32_t address, uint8_t& value) const override;
    /// Insert an image file / a medium through the media manager (directly
    /// when the context has none: bare decoder tests)
    bool InsertSdCard(const std::string& path, SdCardSpi::WriteMode mode, bool writeProtect = false);
    bool InsertSdCard(std::unique_ptr<IBlockDevice> media, SdCardSpi::WriteMode mode, bool writeProtect = false);
    void EjectSdCard();
    /// endregion

    Ds12887& GetRtc() { return _evoAvr; }
    EvoAvr& GetEvoAvr() { return _evoAvr; }
    /// The board's ROM chip as a flash: MEM_CONFIG.W0_WE with ROM in window 0 writes it ([V] zmem.v:297)
    EvoFlash& GetFlash() { return _flash; }
    EvoFlash* GetEvoFlash() override { return &_flash; }
    /// The machine goes away: a flashed board stays flashed (the saved flash file); the FT812's renderer thread
    /// stops before the Screen and the CPU it presents into are released
    void BeforeRelease() override;
    /// The frame ended: a flash operation that finished since takes the overlay away; a quiet change is saved
    void OnFrameEnd() override;
    /// The saved flash (zxevo-flash-tsconf-<hash>.rom) replaces the image's bytes
    void OnRomLoaded(uint16_t imageBanks) override { _flash.OnRomImageLoaded(static_cast<size_t>(imageBanks) * 0x4000); }
    /// Changes when CRAM may have changed (port / FM-window writes, DMA, a state
    /// load): the screen rebuilds its palette only then. Direct writes into
    /// GetState().cram are seen by the whole-frame renders only
    uint32_t CramVersion() const { return _cramVersion + _dma.CramWrites(); }
    RtcBinding GetRtcBinding() override;

    void BeforeMachineM1(uint16_t address) override;
    void OnMachineM1(uint16_t address) override;
    bool RepeatM1IsInert(uint16_t address) const override;
    /// endregion </Interface methods>

    /// region <TS-Conf state>
public:
    TsConfState& GetState() { return _ts; }
    const TsConfState& GetState() const { return _ts; }
    TsConfInterrupts& GetInterrupts() { return _interrupts; }
    /// The NMI button: TS-Conf generates no NMI - its znmi module is wired to nothing and /NMI floats
    /// ([V] top.v:208,1111-1123 `nmi_n = 1'bZ`). The board takes the press and does nothing
    bool RequestBoardNmi() override { return true; }
    TsConfEngine& GetEngine() { return _engine; }
    TsConfDma& GetDma() { return _dma; }
    /// Bring the engine (line starts, DRAM budget, DMA) up to the current CPU T-state
    void CatchUpEngine();
    /// The CPU on #57 / #77 while an SPI DMA still runs after the catch-up: the two interleave on the board's one
    /// SPI master (the bus analyzer's dma_collision finding)
    void CheckSpiDmaCollision(bool write, uint8_t value);

    /// Registers the picture depends on (hardware-spec §3.2): a write first
    /// brings the engine and the screen up to the write
    static bool IsVideoRegister(uint8_t reg);
    /// Engine line starts, then the screen, up to the current CPU T-state
    void FlushVideo();
    /// The screen draws what it has not drawn yet up to the end of the instruction before this one: before a write
    /// to memory and before a DMA transfer, whose moment inside the instruction the picture does not model
    void VideoCatchUpToStepEnd();

    /// Classify one I/O cycle
    PortArm ClassifyPort(uint16_t port) const;

    /// Port trace internal codes: each PortArm, and #100 + n for TS register n
    /// (#xxAF) with the register's name
    static constexpr uint16_t kTraceRegisterBase = 0x100;
    std::vector<PortTraceCodeName> GetPortTraceCodeTable() const override;
    /// The register's name (V_CONFIG, PAGE3, DMA_CTRL ...), empty when not built
    static const char* RegisterName(uint8_t reg);

    /// `OUT (reg << 8 | #AF), value` - also reached through the FM window (§2.4)
    void WriteRegister(uint8_t reg, uint8_t value);
    /// BORDER was written (#nnAF register 0x0F, or #FE: PAL_SEL << 4 | the color), `before` its old value: a change is
    /// border_change while the machine's events are watched (value the new palette index, detail the old one)
    void NoteBorderRegister(uint8_t before);
    /// `IN (reg << 8 | #AF)`: only 0x00, 0x12, 0x13, 0x27 are readable (§3.2)
    uint8_t ReadRegister(uint8_t reg);
    /// A #7FFD write (§2.3)
    void Write7FFD(uint8_t value);
    /// A CRAM (`cram`) or SFILE word changes outside DMA - the FM window, a debugger's region write: the screen
    /// catches up first, a CRAM word rebuilds the palette and enters the video change log
    void CommitTableWord(bool cram, uint8_t index, uint16_t word);
    /// The regions `cram` and `sfile` (tsconfmemoryregions.h)
    void CollectMemoryRegions(std::vector<IDeviceMemoryRegion*>& out) override;

    /// Re-derive everything that follows from the state (banks, hooks,
    /// overlays, clock, screen) - after a reset and a TTD restore
    void ApplyState();

    /// Power-on values: the "not reset" registers zeroed, CRAM from the
    /// firmware's power-on table, PWR_UP set (§10). The first reset() runs it
    void PowerOn();
    /// endregion </TS-Conf state>

private:
    /// FM window (§2.4): a write-only host bus overlay installed while MEN = 1
    class FmWindow : public HostBusOverlay
    {
    public:
        explicit FmWindow(PortDecoder_TSConf& owner) : _owner(owner) { observesReads = false; }
        uint8_t onRead(uint16_t, uint8_t normal, bool, bool) override { return normal; }
        void onWrite(uint16_t addr, uint8_t value, bool romPaged) override;

    private:
        PortDecoder_TSConf& _owner;
    };

    /// CPU writes to DRAM: counted in the DRAM budget, the cache entry they hit
    /// invalidated (§2.5), and the 14 MHz write waits (TsConfArbiter); a
    /// write-only overlay, always installed
    class DramWriteWait : public HostBusOverlay
    {
    public:
        explicit DramWriteWait(PortDecoder_TSConf& owner) : _owner(owner)
        {
            observesReads = false;
            observesWriteStart = true;
        }
        uint8_t onRead(uint16_t, uint8_t normal, bool, bool) override { return normal; }
        void onWrite(uint16_t addr, uint8_t value, bool romPaged) override;
        /// The picture not drawn yet shows the byte the write replaces (ScreenTSConf::CatchUpToStepEnd)
        void onBeforeWrite(uint16_t addr) override;

    private:
        PortDecoder_TSConf& _owner;
    };

    void RefreshM1Hook();
    /// Fit or remove the VDAC2 card to match the configured firmware build
    void RefreshVdac2Card();
    /// TS-BIOS settings that boot Wild Commander from the SD card ([EVO] TsBiosNvram=SDBOOT)
    void ApplyTsBiosSdBootNvram();
    void UpdateSdStatus();
    /// [HDD] IdeStall: the CPU waits for an IDE bus cycle (hardware-spec §8.3)
    /// The 4-fclk clock stop of a DOS entry or a vdos exit (TIM-7)
    void DosStall();
    void ApplyIdeStall();
    void ApplyExternalIoStall(uint16_t port, PortArm arm);
    void InstallInterrupts();
    /// platform-debugging P6: the DMA's RAM bytes against the page watchpoints, the beam against the beam breakpoints
    void ReportDmaAccess(bool write, uint32_t byteAddress, uint8_t value);
    void WatchBeam(uint32_t from, uint32_t to);
    void RefreshFmWindow();
    void ApplyClock();
    void ApplyVideoPage();
    void UpdateBanks();

    uint8_t FdcAccess(uint8_t port, bool isWrite, uint8_t value);
    /// #FE write: border, tape out, and the beeper bit into the sound DAC
    void PortFeOut(uint16_t port, uint8_t value, uint16_t pc);
    /// The board's one 8-bit sound DAC (hardware-spec §7, [V] sound.v)
    void DacWrite(uint8_t value);
    uint8_t DecodeF7In(uint16_t port);
    void DecodeF7Out(uint16_t port, uint8_t value);
    bool CmosReachable() const;
    /// The AVR firmware's wait handler and main-loop timing from [EVO] Avr= (TS-Labs: 2016-02 or the current line)
    Uart16550::AvrFirmware ConfigureAvrWait();

    static PortDecodeDisposition TraceDisposition(PortArm arm, uint16_t port);

    TsConfState _ts{};
    TsConfInterrupts _interrupts{_context, _ts};
    TsConfDma _dma{_ts, _interrupts};
    /// The register writes and the DMA transfers (tsconfhistory.h), named by the registers' registry id
    TsRegisterHistory _registerHistory{ &_context->histories, [this]() { return RegistersDevice(); },
                                        "TS-Conf register writes", 4096 };
    TsDmaHistory _dmaHistory{ &_context->histories, [this]() { return RegistersDevice() + ".dma"; },
                              "TS-Conf DMA transfers", 1024 };
    std::string RegistersDevice() const;
    void RecordRegister(uint8_t reg, uint8_t value);
    bool _dmaRunningAtWrite = false;
    TsConfEngine _engine{_context, _ts, _interrupts, _dma};
    TsConfArbiter _arbiter{_engine};
    TsConfMemory* _tsMemory = nullptr;
    uint32_t _cramVersion = 0;
    bool _poweredOn = false;

    FmWindow _fmWindow{*this};
    std::unique_ptr<IDeviceMemoryRegion> _cramRegion;
    std::unique_ptr<IDeviceMemoryRegion> _sfileRegion;
    DramWriteWait _dramWriteWait{*this};
    Screen* _catchUpScreenBase = nullptr;
    ScreenTSConf* _catchUpScreen = nullptr;

    // The board's AVR behind the Gluk CMOS ports (clock, NVRAM, extension
    // registers F0-FF), shared with ATM3: lives with the decoder so the
    // contents survive Core::Reset() like the battery
    EvoAvr _evoAvr;
    bool _nvramLoaded = false;

    // The ROM chip (a 29F040 flash) working on the machine's ROM pages; window 0 writes reach it while W0_WE is set
    // (TsConfMemory tells it the write window when it maps the banks)
    EvoFlash _flash{_context, _memory, "tsconf"};

    /// The "sd.zc" media slot
    class SdSlot : public IMediaSlot
    {
    public:
        explicit SdSlot(PortDecoder_TSConf& owner);
        const SlotDescriptor& Descriptor() const override { return _descriptor; }
        void Attach(Medium& medium) override;
        void Detach() override;
        bool IsBusy() const override;
        void SetWriteProtectSwitch(bool on) override;

    private:
        PortDecoder_TSConf& _owner;
        SlotDescriptor _descriptor;
    };

    // The bus analyzer's view of the Z-Controller bus (docs/inprogress/2026-10-11-bus-analyzer): declared
    // before the card and the controller, which point at it
    BusTap _spiTap{"zc.spi", BusProtocol::Spi, "Z-Controller SPI (#57 data, #77 chip selects): SD card, VDAC2 FT812"};
    SdCardSpi _sdCard;
    ZControllerSpi _zc;
    SdSlot _sdSlot{*this};
    bool _sdWriteProtect = false;

    /// The VDAC2 card's INT_N as the line interrupt's source on msel lines
    /// (vdac2-integration-design.md §6)
    class Vdac2LineSource : public ITsConfLineSource
    {
    public:
        explicit Vdac2LineSource(PortDecoder_TSConf& owner) : _owner(owner) {}
        bool DrivesLine(uint32_t line) const override;
        size_t TakeLineEdges(uint32_t raster, uint32_t* out, size_t max) override;
        EdgeWatch Watch() const override;

    private:
        PortDecoder_TSConf& _owner;
    };

    // The VDAC2 card: slot 1 of the SPI hub (declared after _zc, so it is
    // destroyed first; the destructor detaches it)
    std::unique_ptr<EveHostCard> _vdac2;
    Vdac4Tang* _vdac4Tang = nullptr;  ///< _vdac2 when it is the VDAC4 board's Tang
    /// The VDAC4 board's ESP (slot 2 of the hub); destroyed before the Tang it talks to
    std::unique_ptr<Vdac4Board> _vdac4Board;
    bool _vdac4FrameEnd = false;  ///< the ESP runs from the engine's frame end: the engine is up to date
    uint64_t _vdac4BaseUs = 0;  ///< the VDAC4 board's time: microseconds of the frames the CPU closed
    uint64_t _vdac4Frames = 0;  ///< frame_counter the base has counted
    Vdac2LineSource _vdac2Lines{*this};
};
