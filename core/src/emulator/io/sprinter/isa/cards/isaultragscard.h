#pragma once

/// @file isaultragscard.h
/// @brief The Ultra GS sound card (PicoGUS / PicoMEM in firmware mode 8) in a Sprinter ISA slot
/// (docs/inprogress/2026-12-27-ultrags): the card's own firmware code (core/src/3rdparty/ultrags) behind ISA I/O.
///
/// Ports: BASE..BASE+31 (default #2A0: BULK data, status, control, frames, snapshot, GS data +#13 / command +#1B),
/// the PicoGUS configuration #1D0-#1D2, OPL2 #388-#389, #B3 / #BB with the GS alias on. 10 address bits, a cycle
/// with AEN = 1 is ignored. The card has no IRQ / DMA on the ISA bus.
///
/// Reset: RESET DRV goes through an inverter to the RP2040's RUN pin (PicoGUS schematic, U5 on the v1.x board, U3 / U5
/// on v2.0): the whole card reboots. Music, objects, a half-sent command and settings not saved to its flash are
/// gone, the session id is new. The Sprinter's reset button does not drive the slots' line itself, but the BIOS
/// pulses it (`#9FBD` <- #FF, then #00) at every start, so a machine reset ends the music here as on the board.
///
/// Time: the card runs on emulated microseconds, the sum of the finished frames' lengths plus the position inside
/// the frame. It renders 48 kHz stereo; the mixer row is that stream resampled to the mixer's core rate.
///
/// Storage (docs/inprogress/2026-12-27-ultrags/media.md): the firmware's media player reads the board's own drives,
/// slots of the media manager: `usb.ultrags` (a stick) and `sd.ultrags` (an SD card: in a reader on the USB port of a
/// PicoGUS, in the microSD socket of a PicoMEM). The guest never writes to them.
///
/// Worked example (Patefon finds the card): `#1FFD` <- #11, `OUT (#E2),#D4`, `#9FBD` <- #00, `LD (#C1D0),#CC`
/// unlocks the configuration, `LD (#C1D0),#E4` selects the mode register, `LD A,(#C1D2)` reads 8.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "debugger/ttd/engine/ttdregiontracker.h"
#include "emulator/io/sprinter/isa/iisacard.h"
#include "emulator/io/sprinter/isa/isaslotconfig.h"
#include "emulator/io/storage/iblockdevice.h"
#include "emulator/media/mediaslot.h"
#include "emulator/sound/cardaudio.h"
#include "ultrags/ultragscard.h"

class EmulatorContext;

namespace sprinterisa
{

class IsaUltraGsCard final : public IIsaCard, public ICardAudio, public ttd::ITTDRegionSource
{
public:
    static constexpr uint16_t kDefaultBase = 0x2A0;
    /// The firmware's first statement after a reset is busy_wait_ms(250): until then nothing on the card answers.
    /// (The boot loader before it and the memory probe after it add a little that is not documented)
    static constexpr uint64_t kBootUs = 250000;

    /// With a context the card attaches its sound to the machine's SoundManager (null: the bus side alone, for
    /// tests, with the time given by SetTestTimeUs)
    IsaUltraGsCard(EmulatorContext* context, uint16_t base = kDefaultBase, bool gsAliases = false,
                   UltraGsBoardKind board = UltraGsBoardKind::PicoGus, bool stockFirmware = false);
    ~IsaUltraGsCard() override;
    IsaUltraGsCard(const IsaUltraGsCard&) = delete;
    IsaUltraGsCard& operator=(const IsaUltraGsCard&) = delete;

    /// region <IIsaCard>
    const char* Kind() const override { return "ultrags"; }
    bool IoRead(const IsaCycle& cycle, uint8_t& value) override;
    bool IoWrite(const IsaCycle& cycle, uint8_t value) override;
    bool IoPeek(uint32_t address, uint8_t& value) const override;
    void SetReset(bool asserted) override;
    void FrameEnd() override;
    bool IoRange(uint32_t& first, uint32_t& last) const override;
    std::vector<AuxIoRange> AuxIoRanges() const override;
    const char* RegisterName(bool io, uint32_t address, bool write) const override;
    std::string SummaryNote() const override;
    void Describe(StateNode& out) const override;
    size_t StateSize() const override;
    void SaveState(uint8_t* dst) const override;
    void LoadState(const uint8_t* src) override;
    /// endregion </IIsaCard>

    /// region <ICardAudio>
    void FrameEnd(size_t samples) override;
    void SetOutputRate(uint32_t rate) override;
    void MixerRows(std::vector<CardMixerRow>& out) const override;
    const int16_t* MixerBuffer(AudioSourceType type) const override;
    uint64_t RenderEpoch() const override { return _epoch; }
    /// endregion </ICardAudio>

    /// The card's 8 MiB PSRAM as the engine region `ultrags.psram`; `instance` names the slot ("isa.1")
    void SetRegionInstance(std::string instance) { _regionInstance = std::move(instance); }
    void TTDRegions(std::vector<ttd::TTDDeviceRegion>& out) override;
    void TTDArmRegions(bool on) override;

    /// The drives of the card: the media manager's ids (empty with the stock firmware)
    std::vector<std::string> MediaSlotIds() const;

    /// The machine goes away: leave SoundManager and the media manager while they exist
    /// (PortDecoder_Sprinter::BeforeRelease)
    void Detach();

    void GetStatus(UltraGsStatus& out) const { UltraGsGetStatus(_card, &out); }
    void GetMedia(UltraGsMediaStatus& out) const { UltraGsGetMedia(_card, &out); }
    uint16_t Base() const { return _base; }
    bool GsAliases() const { return _gsAliases; }
    void SetTestTimeUs(uint64_t us) { _testUs = us; }

private:
    /// A drive of the card as a slot of the media manager
    class Drive final : public IMediaSlot
    {
    public:
        Drive(IsaUltraGsCard& owner, unsigned unit, SlotDescriptor descriptor)
            : _owner(owner), _unit(unit), _descriptor(std::move(descriptor)) {}
        const SlotDescriptor& Descriptor() const override { return _descriptor; }
        unsigned Unit() const { return _unit; }
        void Attach(Medium& medium) override;
        void Detach() override;

    private:
        static bool Read(void* context, uint32_t sector, uint8_t* out, unsigned count);

        IsaUltraGsCard& _owner;
        unsigned _unit;
        SlotDescriptor _descriptor;
        IBlockDevice* _device = nullptr;
    };
    void AddDrive(unsigned unit, bool sd);
    void DescribeMedia(StateNode& card) const;
    std::string MusicFormat(const UltraGsStatus& status) const;

    /// In reset or still booting: the card drives nothing
    bool Offline() const { return _resetHeld || NowUs() < _bootedAtUs; }
    /// The card's clock now, emulated microseconds
    uint64_t NowUs() const;
    uint64_t FrameUs() const;
    /// Pass the card's writes of PSRAM on to the region tracker
    void CollectDirtyPages();

    /// The resampler between the card's 48 kHz and the mixer (part of the state: a replay gives the same samples)
    struct Resampler
    {
        uint64_t phase = 0;   ///< position between `previous` and `current`, 32.32
        int16_t previous[2] = {};
        int16_t current[2] = {};
    };

    EmulatorContext* _context;
    uint16_t _base;
    bool _gsAliases;
    std::unique_ptr<uint8_t[]> _psram;
    UltraGsCard* _card = nullptr;
    UltraGsBoardKind _board;
    std::vector<std::unique_ptr<Drive>> _drives;
    bool _drivesRegistered = false;

    uint64_t _baseUs = 0;   ///< the start of the current frame on the card's clock
    uint64_t _testUs = 0;
    uint64_t _bootedAtUs = 0;   ///< the card answers from here on (0: powered long ago)
    bool _resetHeld = false;

    bool _audioAttached = false;
    uint32_t _rate = 44100;
    Resampler _resampler;
    uint64_t _epoch = 0;
    std::vector<int16_t> _output;
    std::vector<int16_t> _input;

    ttd::TTDRegionTracker _psramTracker;
    bool _regionsArmed = false;
    std::string _regionInstance = "isa";
};

}  // namespace sprinterisa
