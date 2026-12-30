#include "fdcfuzz.h"

#include "3rdparty/message-center/messagecenter.h"
#include "common/modulelogger.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/diskimage.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/upd765.h"
#include "emulator/io/fdc/wd1772.h"
#include "emulator/io/fdc/wd1793.h"
#include "loaders/disk/loader_trd.h"
#include "unrealdisk/trdosfs.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#ifndef _CODE_UNDER_TEST
#error "fdcfuzz.cpp drives the controllers through their CUT wrappers: build it with _CODE_UNDER_TEST"
#endif

namespace fdcfuzz
{
uint32_t Source::Pick(uint32_t n)
{
    uint32_t value = Byte();
    if (n > 0x100)
        value = (value << 8) | Byte();
    if (n > 0x10000)
        value = (value << 8) | Byte();
    if (n > 0x1000000)
        value = (value << 8) | Byte();
    return value % n;
}

uint32_t Source::Word()
{
    uint32_t value = 0;
    for (int i = 0; i < 4; i++)
        value = (value << 8) | Byte();
    return value;
}

namespace
{
/// UNREAL_FDC_FUZZ_TRACE: every step on stderr
bool Trace()
{
    static const bool trace = std::getenv("UNREAL_FDC_FUZZ_TRACE") != nullptr;
    return trace;
}

/// Every sector index entry points inside its own track stream; the image stays within the drive's 86 cylinders.
/// "" or what is wrong
std::string ImageConsistent(DiskImage& image)
{
    if (image.getCylinders() > MAX_CYLINDERS)
        return "image grew to " + std::to_string(image.getCylinders()) + " cylinders";
    for (uint8_t c = 0; c < image.getCylinders(); c++)
        for (uint8_t s = 0; s < image.getSides(); s++)
        {
            DiskImage::Track* track = image.getTrackForCylinderAndSide(c, s);
            if (!track)
                continue;
            const uint8_t* begin = track->rawData();
            const uint8_t* end = begin + track->rawSize();
            const std::string where = " outside track " + std::to_string(c) + "/" + std::to_string(s);
            for (const DiskImage::Sector& sector : track->sectors())
            {
                const uint8_t* id = reinterpret_cast<const uint8_t*>(sector.id);
                if (id < begin || id + 7 > end)
                    return "ID field" + where;
                if (sector.hasData && (sector.data < begin || sector.data + sector.dataSize + 2 > end))
                    return "data field" + where;
            }
        }
    return "";
}

/// Whether a track the controller holds lies in an image still alive: a freed disk's track is a write after free,
/// which only a sanitizer would see when it happens (heap damage found much later, or never)
bool TrackIsLive(const DiskImage::Track* track, const std::vector<std::unique_ptr<DiskImage>>& images)
{
    if (track == nullptr)
        return true;
    for (const std::unique_ptr<DiskImage>& image : images)
    {
        if (!image)
            continue;
        const size_t tracks = static_cast<size_t>(image->getCylinders()) * image->getSides();
        for (size_t t = 0; t < tracks; t++)
            if (image->getTrack(static_cast<uint8_t>(t)) == track)
                return true;
    }
    return false;
}

/// Every image in the drives consistent; "" or the first that is not, with the drive and the step
std::string DrivesConsistent(FDD* const* drives, size_t count, size_t step)
{
    for (size_t d = 0; d < count; d++)
    {
        DiskImage* image = drives[d] ? drives[d]->getDiskImage() : nullptr;
        if (!image)
            continue;
        const std::string error = ImageConsistent(*image);
        if (!error.empty())
            return "step " + std::to_string(step) + ", drive " + std::to_string(d) + ": " + error;
    }
    return "";
}

/// The action of a step from a roll 0..99: the first upper bound at or above it, the last action above them all
template <size_t N>
int Action(uint32_t roll, const uint32_t (&upper)[N])
{
    int action = 0;
    while (action < static_cast<int>(N) && roll > upper[action]) action++;
    return action;
}

/// Host side damage, as a worn or copy-protected disk has it: a byte of a sector's ID field (its mark, C H R N or
/// CRC), its data mark, its data or its CRC changed, or made weak (read differently from revolution to revolution);
/// the track then reindexed, as a loader leaves it
void DamageTrack(Source& source, DiskImage* image)
{
    if (!image || image->getCylinders() == 0)
        return;
    DiskImage::Track* track = image->getTrackForCylinderAndSide(static_cast<uint8_t>(source.Pick(image->getCylinders())),
                                                                static_cast<uint8_t>(source.Pick(image->getSides())));
    if (!track || track->sectors().empty() || track->rawSize() == 0)
        return;
    const DiskImage::Sector& sector = track->sectors()[source.Pick(static_cast<uint32_t>(track->sectors().size()))];
    const uint8_t* begin = track->rawData();
    const uint8_t* id = reinterpret_cast<const uint8_t*>(sector.id);
    ptrdiff_t offset;
    switch (source.Pick(3))
    {
        case 0: offset = (id - begin) + source.Pick(7); break;                            // FE C H R N CRC CRC
        case 1: offset = sector.hasData ? (sector.data - begin) - 1 : id - begin; break;  // the data mark
        default:
            offset = sector.hasData ? (sector.data - begin) + source.Pick(static_cast<uint32_t>(sector.dataSize) + 2)
                                    : id - begin;
            break;
    }
    if (offset < 0 || static_cast<size_t>(offset) >= track->rawSize())
        return;
    if (source.Pick(3) == 0)
        track->setWeakByte(static_cast<size_t>(offset), true);
    else
        track->rawData()[offset] ^= static_cast<uint8_t>(1 + source.Pick(255));
    track->reindexSectors();
}

// region <WD1793>

/// Registers by number (A1 A0) and the Beta 128 system port
constexpr uint16_t PORT_BETA = 0xFF;
constexpr uint8_t REG_CMD = WD1793::REG_COMMAND_STATUS;
constexpr uint8_t REG_TRACK = 1;
constexpr uint8_t REG_SECTOR = 2;
constexpr uint8_t REG_DATA = WD1793::REG_DATA;

/// A controller built by hand (no Emulator) and its drives, accessed as its card does.
/// WD1793 (Beta 128): its constructor creates 4 FDDs in coreState.diskDrives[], which Emulator::Release would free in a
/// machine; the rig frees them, taken out of the context first (~WD1793 touches every drive still there). Ports #1F /
/// #3F / #5F / #7F and #FF.
/// WD1772 (MGT +D): two drives the rig owns, as the card owns them, freed after the controller; registers by number,
/// the drive select, side and density lines as the card's control port drives them.
/// No eject at the end: the FDD does not own the image
class WdRig
{
public:
    WdRig(EmulatorContext* context, bool wd1772) : _context(context), _wd1772(wd1772)
    {
        if (wd1772)
        {
            for (auto& drive : _cardDrives)
                drive = std::make_unique<FDD>(context);
            _card = std::make_unique<WD1772CUT>(
                context, std::array<FDD*, 4>{_cardDrives[0].get(), _cardDrives[1].get(), nullptr, nullptr}, "fuzz-plusd");
            _card->wakeUp();
            _card->_time = 1000;
            _card->_lastTime = 1000;
            drives = {_cardDrives[0].get(), _cardDrives[1].get(), nullptr, nullptr};
            driveCount = 2;
        }
        else
        {
            _beta = std::make_unique<WD1793>(context);
            for (size_t i = 0; i < drives.size(); i++)
                drives[i] = context->coreState.diskDrives[i];
            driveCount = 3;  // the fourth stays empty: a selected drive with no disk
        }
    }

    ~WdRig()
    {
        _card.reset();
        if (_wd1772)
            return;  // the card's drives go with _cardDrives
        _beta.reset();
        for (size_t i = 0; i < drives.size(); i++)
        {
            if (_context->coreState.diskDrives[i] == drives[i])
                _context->coreState.diskDrives[i] = nullptr;
            delete drives[i];
        }
    }

    WdRig(const WdRig&) = delete;
    WdRig& operator=(const WdRig&) = delete;

    WdController& fdc() { return _wd1772 ? static_cast<WdController&>(*_card) : *_beta; }

    /// Time passes: the card's controller is moved by hand, the Beta 128's follows the machine
    void Advance(size_t tstates)
    {
        if (_wd1772)
            _card->_time += tstates;
        else
            _context->emulatorState.t_states += tstates;
    }
    void Process()
    {
        if (_wd1772)
            _card->process();
        else
            _beta->CatchUp();
    }
    /// The WD1772 keeps pointers into the image it works on, the WD1793 none
    bool HoldsLiveTracks(const std::vector<std::unique_ptr<DiskImage>>& images) const
    {
        return !_wd1772 || (TrackIsLive(_card->_writeTrackTarget, images) && TrackIsLive(_card->_currentReadTrack, images));
    }
    /// The state a recording holds
    std::vector<uint8_t> Save()
    {
        const size_t own = fdc().TTDStateSize();
        std::vector<uint8_t> state(own + (_wd1772 ? WD1772::kTransferContextSize : 0));
        fdc().TTDSaveState(state.data());
        if (_wd1772)
            _card->SaveTransferContext(state.data() + own);
        return state;
    }
    void Load(const std::vector<uint8_t>& state)
    {
        fdc().TTDLoadState(state.data());
        if (_wd1772)
            _card->LoadTransferContext(state.data() + fdc().TTDStateSize());
    }
    bool wd1772() const { return _wd1772; }

    void Out(uint8_t reg, uint8_t value)
    {
        if (_wd1772)
            _card->WriteRegister(reg, value);
        else
            _beta->portDeviceOutMethod(static_cast<uint16_t>(0x1F + 0x20 * reg), value);
    }

    uint8_t In(uint8_t reg)
    {
        return _wd1772 ? _card->ReadRegister(reg) : _beta->portDeviceInMethod(static_cast<uint16_t>(0x1F + 0x20 * reg));
    }

    /// The Beta 128 system port byte (drive in bits 0-1, reset bit 2, head load bit 3, side bit 4, density bit 6);
    /// the +D: the same drive, side and density on its lines, no reset line (a drive number past its two: none)
    void Control(uint8_t value)
    {
        if (!_wd1772)
        {
            _beta->portDeviceOutMethod(PORT_BETA, value);
            return;
        }
        _card->selectDriveLine(value & 0x03);
        _card->setSide((value & 0x10) == 0);
        _card->setDensityLine((value & 0x40) != 0);  // Beta 128 bit 6: 1 = FM
    }

    /// DRQ as the card's program sees it: the Beta 128 port bit 6, the +D's status bit 1
    bool Drq()
    {
        return _wd1772 ? (_card->ReadRegister(REG_CMD) & WD1793::WDS_DRQ) != 0 : (_beta->portDeviceInMethod(PORT_BETA) & 0x40) != 0;
    }

    std::array<FDD*, 4> drives = {};
    size_t driveCount = 0;

private:
    EmulatorContext* _context;
    bool _wd1772;
    std::array<std::unique_ptr<FDD>, 2> _cardDrives;
    std::unique_ptr<WD1772CUT> _card;
    std::unique_ptr<WD1793> _beta;
};

/// A TR-DOS image with two files, cylinders as given (83 = step8_PL.fdi of the ZF6 B2 report)
std::unique_ptr<DiskImage> MakeTrdosImage(EmulatorContext* context, uint8_t cylinders, uint8_t sides)
{
    auto image = std::make_unique<DiskImage>(cylinders, sides);
    LoaderTRD(context, "").format(image.get());
    unrealdisk::TrdosFileSystem fs(*image);
    std::string error;
    unrealdisk::TrdosFileSystem::WriteOptions options;
    fs.Write("MAKTAB", 'C', std::vector<uint8_t>(3 * 256, 0x11), options, error);
    fs.Write("boot", 'B', std::vector<uint8_t>(5 * 256, 0x22), options, error);
    return image;
}

/// A disk for a swap: the controller's own layout mostly (TR-DOS with files on the WD1793, MGT on the WD1772),
/// sometimes another one or none (no address marks)
std::unique_ptr<DiskImage> MakeWdImage(Source& source, EmulatorContext* context, bool wd1772)
{
    const uint8_t cylinders = static_cast<uint8_t>(source.Pick(2) ? (wd1772 ? 80 : 83) : 40 + source.Pick(47));
    const uint8_t sides = static_cast<uint8_t>(1 + source.Pick(2));
    std::unique_ptr<DiskImage> image;
    switch (source.Pick(6))
    {
        case 0: image = std::make_unique<DiskImage>(cylinders, sides, DiskImage::TrackFormatSpec::plus3()); break;
        case 1:
            image = std::make_unique<DiskImage>(cylinders, sides);
            image->eraseAll();
            break;
        default:
            image = wd1772 ? std::make_unique<DiskImage>(cylinders, sides, DiskImage::TrackFormatSpec::plusD())
                           : MakeTrdosImage(context, cylinders, sides);
            break;
    }
    return image;
}

/// The context of a hand-built WD1793: a Core with a Z80 (the controller reads the CPU's clock and state)
struct WD1793Context
{
    EmulatorContext* context;
    CoreCUT* core;
    Z80* z80;

    WD1793Context()
    {
        context = new EmulatorContext(LoggerLevel::LogError);
        context->pModuleLogger->TurnOffLoggingForAll();
        core = new CoreCUT(context);
        z80 = new Z80(context);
        core->_z80 = z80;
        context->pCore = core;
    }

    ~WD1793Context()
    {
        core->_z80 = nullptr;
        delete z80;
        context->pCore = nullptr;
        delete core;
        delete context;
    }

    WD1793Context(const WD1793Context&) = delete;
    WD1793Context& operator=(const WD1793Context&) = delete;
};

/// The byte a WRITE TRACK loop feeds at position i of its table: a TR-DOS track of 16 sectors in the format language
/// (gap, sync, F5 F5 F5, FE C H R N F7, gap, F5 F5 F5, FB, 256 data, F7), the track and sector bytes as constants
uint8_t FormatByte(size_t i)
{
    static const std::vector<uint8_t> track = [] {
        std::vector<uint8_t> t(80, 0x4E);
        for (uint8_t n = 1; n <= 16; n++)
        {
            t.insert(t.end(), 12, 0x00);
            t.insert(t.end(), 3, 0xF5);
            const uint8_t id[] = {0xFE, 0x00, 0x00, n, 0x01, 0xF7};
            t.insert(t.end(), id, id + sizeof(id));
            t.insert(t.end(), 22, 0x4E);
            t.insert(t.end(), 12, 0x00);
            t.insert(t.end(), 3, 0xF5);
            t.push_back(0xFB);
            t.insert(t.end(), 256, 0xE5);
            t.push_back(0xF7);
            t.insert(t.end(), 54, 0x4E);
        }
        t.insert(t.end(), 600, 0x4E);
        return t;
    }();
    return track[i % track.size()];
}

std::string RunWD1793Steps(Source& source, size_t steps, EmulatorContext* context)
{
    auto pick = [&source](uint32_t n) { return source.Pick(n); };
    auto byte = [&source]() { return source.Byte(); };

    // One run in four the +D's WD1772, the rest the Beta 128's WD1793
    const bool wd1772 = pick(4) == 0;

    // Declared before the rig: the drives it frees still point at them while it goes
    std::vector<std::unique_ptr<DiskImage>> images;
    if (wd1772)
    {
        images.push_back(std::make_unique<DiskImage>(80, 2, DiskImage::TrackFormatSpec::plusD()));
        images.push_back(std::make_unique<DiskImage>(80, 2, DiskImage::TrackFormatSpec::plusD()));
    }
    else
    {
        images.push_back(MakeTrdosImage(context, 83, 2));
        images.push_back(MakeTrdosImage(context, 80, 2));
        images.push_back(MakeTrdosImage(context, 40, 1));
    }

    WdRig rig(context, wd1772);
    WdController& fdc = rig.fdc();
    const size_t driveCount = rig.driveCount;
    for (size_t d = 0; d < driveCount; d++)
        rig.drives[d]->insertDisk(images[d].get());

    // Reset released, drive A, head loaded
    rig.Control(0x3C);

    // The byte a program feeds on DRQ: mostly the format language of a WRITE TRACK, sometimes any byte
    auto feedByte = [&]() -> uint8_t {
        static const uint8_t language[] = {0x4E, 0x00, 0xF5, 0xF5, 0xF5, 0xFE, 0xF7, 0xF7, 0xFB, 0xF8, 0xF6, 0xFC, 0xE5};
        return pick(4) ? language[pick(sizeof(language))] : byte();
    };
    auto run = [&rig](size_t span) {
        for (size_t t = 0; t < span; t += 50)
        {
            rig.Advance(50);
            rig.Process();
        }
    };

    // Weights in percent: the actions below in order, the last one the rest
    static const uint32_t upper[] = {9, 14, 19, 24, 27, 57, 62, 84, 88, 90, 92, 94, 95, 96, 98};
    size_t step = 0;
    for (; step < steps && !source.Empty(); step++)
    {
        const int action = Action(pick(100), upper);
        if (Trace())
            fprintf(stderr, "step %zu action %d cmd %02X status %02X\n", step, action, fdc.getCommandRegister(), fdc.getStatusRegister());
        switch (action)
        {
            case 0:  // A command: any byte (Type I..IV, every flag)
                rig.Out(REG_CMD, byte());
                break;
            case 1:  // The commands that matter for a format / read-back cycle, flags random
            {
                static const uint8_t base[] = {0x00, 0x10, 0x40, 0x60, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xE0, 0xF0, 0xD0};
                rig.Out(REG_CMD, static_cast<uint8_t>(base[pick(sizeof(base))] | (byte() & 0x0F)));
                break;
            }
            case 2:
                rig.Out(REG_TRACK, pick(3) ? static_cast<uint8_t>(pick(90)) : byte());
                break;
            case 3:
                rig.Out(REG_SECTOR, pick(3) ? static_cast<uint8_t>(1 + pick(16)) : byte());
                break;
            case 4:  // Drive, side, density; rarely a reset pulse (bit 2 low)
            {
                uint8_t beta = static_cast<uint8_t>((byte() & 0x53) | 0x08 | 0x04 | 0x20);
                if (pick(20) == 0)
                    beta &= ~0x04;
                rig.Control(beta);
                break;
            }
            case 5:  // DRQ service as INI / OUTI loops do it: one byte, or a loop polling DRQ up to a whole track (a
                     // multi-sector command runs to its end)
            {
                const size_t polls = pick(8) ? 1 : 1 + pick(4000);  // 4000 polls: a revolution and a bit
                const uint8_t fill = byte();  // a WRITE SECTOR loop's data
                size_t written = 0;             // a WRITE TRACK loop's position in its table
                for (size_t i = 0; i < polls; i++)
                {
                    if (rig.Drq())
                    {
                        if (fdc.getLastDecodedCommand() == WD1793::WD_CMD_WRITE_TRACK)
                            rig.Out(REG_DATA, polls == 1 ? feedByte() : FormatByte(written++));
                        else if (fdc.getLastDecodedCommand() == WD1793::WD_CMD_WRITE_SECTOR)
                            rig.Out(REG_DATA, fill);
                        else
                            rig.In(REG_DATA);
                    }
                    rig.Advance(polls == 1 ? 1 + pick(60) : 56);  // a loop polls twice per MFM byte cell (112 T)
                }
                break;
            }
            case 6:
                rig.In(static_cast<uint8_t>(pick(4)));
                break;
            case 7:  // Time passes: one byte cell .. 3 revolutions
                run(pick(4) ? 1 + pick(400) : 1 + pick(3 * 70000));
                break;
            case 8:  // TTD: save, run on, restore in the middle of whatever runs
            {
                const std::vector<uint8_t> state = rig.Save();
                run(pick(3000));
                rig.Load(state);
                break;
            }
            case 9:  // A disk swap in any drive, selected or not: the old image is freed as the emulator frees it
            {
                const size_t d = pick(static_cast<uint32_t>(driveCount));
                auto fresh = MakeWdImage(source, context, wd1772);
                rig.drives[d]->insertDisk(fresh.get());
                images[d] = std::move(fresh);
                if (!rig.HoldsLiveTracks(images))
                    return "step " + std::to_string(step) + ": the controller holds a track of the disk swapped out";
                break;
            }
            case 10:  // Host side: list and read every file (inspect / disk catalog)
            {
                DiskImage* image = rig.drives[pick(static_cast<uint32_t>(driveCount))]->getDiskImage();
                if (image)
                {
                    unrealdisk::TrdosFileSystem fs(*image);
                    std::vector<unrealdisk::TrdosFile> files;
                    std::string error;
                    if (fs.List(files, error))
                        for (const unrealdisk::TrdosFile& f : files)
                        {
                            std::vector<uint8_t> data;
                            fs.Read(f, data, nullptr, error);
                        }
                }
                break;
            }
            case 11:  // Host side: a file written into the image under a running command
            {
                DiskImage* image = rig.drives[pick(static_cast<uint32_t>(driveCount))]->getDiskImage();
                if (image)
                {
                    unrealdisk::TrdosFileSystem fs(*image);
                    std::string error;
                    unrealdisk::TrdosFileSystem::WriteOptions options;
                    const std::string name = "F" + std::to_string(pick(100));
                    fs.Write(name, 'C', std::vector<uint8_t>(1 + pick(2000), 0x33), options, error);
                }
                break;
            }
            case 12:  // An eject under a running command: the drive left empty, the image freed
            {
                const size_t d = pick(static_cast<uint32_t>(driveCount));
                rig.drives[d]->ejectDisk();
                images[d].reset();
                if (!rig.HoldsLiveTracks(images))
                    return "step " + std::to_string(step) + ": the controller holds a track of the disk ejected";
                break;
            }
            case 13:  // The write-protect tab of any drive
                rig.drives[pick(static_cast<uint32_t>(driveCount))]->setWriteProtect(pick(2) != 0);
                break;
            case 14:
                DamageTrack(source, rig.drives[pick(static_cast<uint32_t>(driveCount))]->getDiskImage());
                break;
            default:  // A debugger's register access by number (any number): read, peek or write
            {
                const uint8_t reg = static_cast<uint8_t>(pick(8) ? pick(4) : byte());
                switch (pick(3))
                {
                    case 0: fdc.ReadRegister(reg); break;
                    case 1: fdc.PeekRegister(reg); break;
                    default: fdc.WriteRegister(reg, byte()); break;
                }
                break;
            }
        }

        if (step % 64 == 0)
        {
            std::string error = DrivesConsistent(rig.drives.data(), driveCount, step);
            if (!error.empty())
                return error;
        }
    }
    return DrivesConsistent(rig.drives.data(), driveCount, step);
}

// endregion </WD1793>

// region <uPD765>

/// A disk of one of the layouts a +3 meets: +3DOS, a TR-DOS image, a mixed / unformatted one
std::unique_ptr<DiskImage> MakeImage(Source& source)
{
    const uint8_t cylinders = static_cast<uint8_t>(source.Pick(2) ? 40 : 30 + source.Pick(57));
    const uint8_t sides = static_cast<uint8_t>(1 + source.Pick(2));
    std::unique_ptr<DiskImage> image;
    switch (source.Pick(4))
    {
        case 0:
            image = std::make_unique<DiskImage>(cylinders, sides);  // TR-DOS layout
            break;
        case 1:
            image = std::make_unique<DiskImage>(cylinders, sides, DiskImage::TrackFormatSpec::plusD());
            break;
        default:
            image = std::make_unique<DiskImage>(cylinders, sides, DiskImage::TrackFormatSpec::plus3());
            break;
    }
    if (source.Pick(8) == 0)
        image->eraseAll();  // unformatted: no address marks
    return image;
}

/// Two FDDs in the context's first slots for a hand-built uPD765, taken out and freed at the end (images ejected)
struct UPD765Context
{
    EmulatorContext* context;
    FDD* drives[UPD765::DRIVES] = {};

    UPD765Context()
    {
        context = new EmulatorContext(LoggerLevel::LogError);
        context->pModuleLogger->TurnOffLoggingForAll();
        context->emulatorState.base_z80_frequency = 3'500'000;
        for (uint8_t i = 0; i < UPD765::DRIVES; i++)
        {
            drives[i] = new FDD(context);
            context->coreState.diskDrives[i] = drives[i];
        }
    }

    ~UPD765Context()
    {
        for (uint8_t i = 0; i < UPD765::DRIVES; i++)
        {
            context->coreState.diskDrives[i] = nullptr;
            delete drives[i];
        }
        delete context;
        MessageCenter::DisposeDefaultMessageCenter();
    }

    UPD765Context(const UPD765Context&) = delete;
    UPD765Context& operator=(const UPD765Context&) = delete;
};

std::string RunUPD765Steps(Source& source, size_t steps, FDD* const* drives, EmulatorContext* context)
{
    auto pick = [&source](uint32_t n) { return source.Pick(n); };
    auto byte = [&source]() { return source.Byte(); };

    std::vector<std::unique_ptr<DiskImage>> images;
    for (uint8_t d = 0; d < UPD765::DRIVES; d++)
    {
        images.push_back(MakeImage(source));
        drives[d]->insertDisk(images[d].get());
    }

    UPD765CUT fdc(context);
    fdc._time = 1000;
    fdc.setMotor(true);
    std::vector<uint8_t> ttdBlob(fdc.TTDStateSize());
    size_t executionReads = 0, executionWrites = 0, results = 0;  // what the traffic reached (shown with TRACE)

    // A parameter byte as a program would send it: mostly what a disk holds (the cylinder the head is on, a sector
    // the layouts have), sometimes any byte
    uint8_t unit = 0;
    auto parameter = [&](size_t index, uint8_t code) -> uint8_t {
        if (pick(5) == 0)
            return byte();
        if (index == 0)  // HD US1 US0
        {
            const uint8_t value = static_cast<uint8_t>(pick(4) ? (pick(2) << 2) | pick(2) : pick(8));
            unit = value & 0x03;
            return value;
        }
        if (code == UPD765::CMD_FORMAT_TRACK)
        {
            static const uint8_t format[] = {2, 9, 0x52, 0xE5};  // N, SC, GPL, D
            const uint8_t typical = format[(index - 1) & 3];
            return pick(2) ? typical : static_cast<uint8_t>(index == 2 ? pick(20) : index == 1 ? pick(4) : byte());
        }
        if (code == UPD765::CMD_SPECIFY)
            return byte();
        switch (index)  // C H R N EOT GPL DTL
        {
            case 1: return pick(4) ? fdc.getPresentCylinder(unit) : static_cast<uint8_t>(pick(45));
            case 2: return static_cast<uint8_t>(pick(4) ? 0 : pick(2));
            case 3: return static_cast<uint8_t>(1 + pick(pick(4) ? 9 : 18));
            case 4: return static_cast<uint8_t>(pick(2) ? 2 : pick(4));
            case 5: return static_cast<uint8_t>(1 + pick(pick(4) ? 9 : 18));
            case 6: return pick(2) ? 0x2A : byte();
            default: return pick(2) ? 0xFF : byte();
        }
    };
    auto run = [&fdc](size_t span) {
        for (size_t t = 0; t < span; t += 50)
        {
            fdc._time += 50;
            fdc.process();
        }
    };

    std::string error;
    // Weights in percent: the actions below in order, the last one the rest
    static const uint32_t upper[] = {4, 19, 54, 64, 82, 86, 88, 90, 92, 95, 96, 97};
    size_t step = 0;
    for (; step < steps && !source.Empty(); step++)
    {
        const int action = Action(pick(100), upper);
        if (Trace())
            fprintf(stderr, "step %zu action %d phase %d state %d msr %02X\n", step, action, int(fdc._phase),
                    int(fdc._state), fdc.readMainStatus());
        switch (action)
        {
            case 0:  // Any byte to the data register, whatever phase
                fdc.writeData(byte());
                break;
            case 1:  // A whole command: a code of every kind, random flags, its parameter bytes
            {
                static const uint8_t codes[] = {
                    UPD765::CMD_READ_TRACK,         UPD765::CMD_SPECIFY,           UPD765::CMD_SENSE_DRIVE_STATUS,
                    UPD765::CMD_WRITE_DATA,         UPD765::CMD_READ_DATA,         UPD765::CMD_RECALIBRATE,
                    UPD765::CMD_SENSE_INTERRUPT_STATUS, UPD765::CMD_WRITE_DELETED_DATA, UPD765::CMD_READ_ID,
                    UPD765::CMD_READ_DELETED_DATA,  UPD765::CMD_FORMAT_TRACK,      UPD765::CMD_SEEK,
                    UPD765::CMD_SCAN_EQUAL,         UPD765::CMD_SCAN_LOW_OR_EQUAL, UPD765::CMD_SCAN_HIGH_OR_EQUAL};
                const uint8_t code = codes[pick(sizeof(codes))];
                const uint8_t flags = static_cast<uint8_t>(pick(3) ? UPD765::CMD_FLAG_MF | (byte() & 0xA0) : byte() & 0xE0);
                fdc.writeData(static_cast<uint8_t>(code | flags));
                for (size_t i = 0; i < 8 && (fdc.readMainStatus() & (UPD765::MSR_RQM | UPD765::MSR_DIO)) == UPD765::MSR_RQM &&
                                   fdc.getPhase() == UPD765::PHASE_COMMAND;
                     i++)
                    fdc.writeData(parameter(i, code));
                break;
            }
            case 2:  // Execution / result phase served as a fast CPU loop serves it
            {
                const size_t bytes = 1 + pick(pick(2) ? 16 : 2500);  // a few bytes, or whole sectors (each byte cell ~112 T)
                for (size_t i = 0; i < bytes; i++)
                {
                    const uint8_t msr = fdc.readMainStatus();
                    if ((msr & UPD765::MSR_RQM) == 0)
                    {
                        fdc._time += 1 + pick(120);
                        fdc.process();
                        continue;
                    }
                    if (msr & UPD765::MSR_DIO)
                    {
                        (msr & UPD765::MSR_EXM ? executionReads : results)++;
                        fdc.readData();
                    }
                    else if ((msr & UPD765::MSR_EXM) && ++executionWrites)
                        fdc.writeData(pick(4) ? static_cast<uint8_t>(pick(pick(2) ? 45 : 10)) : byte());
                    else
                        break;  // waiting for a command byte
                    fdc._time += 1 + pick(60);
                }
                break;
            }
            case 3:  // Status reads and result bytes; a debugger's look at the chip
                fdc.readMainStatus();
                if (pick(4) == 0)
                    (void)fdc.getSnapshot();
                if (fdc.readMainStatus() & UPD765::MSR_DIO)
                    fdc.readData();
                break;
            case 4:  // Time passes: one byte cell .. 3 revolutions
                run(pick(4) ? 1 + pick(400) : 1 + pick(3 * 70000));
                break;
            case 5:  // TTD: save, run on, restore in the middle of whatever runs
                fdc.TTDSaveState(ttdBlob.data());
                run(pick(3000));
                fdc.TTDLoadState(ttdBlob.data());
                break;
            case 6:  // A disk swap in either drive, selected or not: the old image is freed as the emulator frees it
            {
                const size_t d = pick(UPD765::DRIVES);
                auto fresh = MakeImage(source);
                drives[d]->insertDisk(fresh.get());
                images[d] = std::move(fresh);
                break;
            }
            case 7:  // Motor off / on (#1FFD bit 3)
                fdc.setMotor(pick(3) != 0);
                break;
            case 8:  // Reset
                fdc.reset();
                fdc.setMotor(true);
                break;
            case 9:  // Host side: a sector written into the image, or a track laid out anew, under a running command
            {
                DiskImage* image = drives[pick(UPD765::DRIVES)]->getDiskImage();
                if (!image || image->getCylinders() == 0)
                    break;
                const uint8_t c = static_cast<uint8_t>(pick(image->getCylinders()));
                const uint8_t s = static_cast<uint8_t>(pick(image->getSides()));
                DiskImage::Track* track = image->getTrackForCylinderAndSide(c, s);
                if (!track)
                    break;
                if (pick(2))
                {
                    const std::vector<uint8_t> data(512, byte());
                    track->writeSectorData(static_cast<uint8_t>(pick(10)), data.data(), data.size());
                }
                else
                {
                    track->formatTrack(c, s, pick(2) ? DiskImage::TrackFormatSpec::plus3() : DiskImage::TrackFormatSpec::trdos());
                }
                break;
            }
            case 10:  // An eject under a running command: the drive left empty, the image freed
            {
                const size_t d = pick(UPD765::DRIVES);
                drives[d]->ejectDisk();
                images[d].reset();
                break;
            }
            case 11:  // The write-protect tab of either drive
                drives[pick(UPD765::DRIVES)]->setWriteProtect(pick(2) != 0);
                break;
            default:
                DamageTrack(source, drives[pick(UPD765::DRIVES)]->getDiskImage());
                break;
        }

        if (step % 64 == 0)
        {
            error = DrivesConsistent(drives, UPD765::DRIVES, step);
            if (!error.empty())
                break;
        }
    }
    if (error.empty())
        error = DrivesConsistent(drives, UPD765::DRIVES, step);

    if (Trace())
        fprintf(stderr, "%zu execution bytes read, %zu written, %zu result bytes\n", executionReads, executionWrites,
                results);
    for (uint8_t d = 0; d < UPD765::DRIVES; d++)
        drives[d]->ejectDisk();
    return error;
}

// endregion </uPD765>
}  // namespace

std::string RunWD1793(Source& source, size_t steps)
{
    WD1793Context rig;
    return RunWD1793Steps(source, steps, rig.context);
}

std::string RunUPD765(Source& source, size_t steps)
{
    UPD765Context rig;
    return RunUPD765Steps(source, steps, rig.drives, rig.context);
}
}  // namespace fdcfuzz
