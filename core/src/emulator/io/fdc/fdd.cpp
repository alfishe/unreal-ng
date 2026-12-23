#include "fdd.h"

#include <cstring>
#include "common/filehelper.h"
#include "loaders/disk/loader_trd.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulator.h"
#include "emulator/cpu/core.h"
#include "emulator/notifications.h"
#include "emulator/io/fdc/floppydriveslot.h"

/// region <Constructors / destructors>
FDD::FDD(EmulatorContext* context) : _context(context)
{
    // A fresh drive reports a defined state: head on track 0, bottom side,
    // motor off, no disk. (Until 2026-09-13 the constructor seeded the head
    // with a random track "like an unknown real drive"; that leaked as
    // garbage into every state report and TTD snapshot of an untouched drive.)
    setTrack(0);

    // TODO: remove debug
    /// region <Debug image initialization>
    if (false)
    {
        std::string filepath = "../../../tests/loaders/trd/EyeAche.trd";
        filepath = FileHelper::AbsolutePath(filepath);
        LoaderTRD trdLoader(_context, filepath);
        [[maybe_unused]] bool imageLoaded = trdLoader.loadImage();

        DiskImage *diskImage = trdLoader.getImage();
        /// endregion </Load disk image>

        _diskImage = diskImage;
        _diskInserted = true;
    }
    /// endregion </Debug Image initialization>
}

FDD::~FDD()
{
    // Note: FDD does not own the DiskImage, just holds a pointer
    // DiskImage is managed by Emulator/CoreState and deleted elsewhere
}
/// endregion </Constructors / destructors>

/// region <Methods>

/// Method must be called at
void FDD::process()
{
    uint64_t frame = _context->emulatorState.frame_counter;
    uint64_t time = _context->pCore->GetZ80()->t;




    _lastFrame = frame;
    _lastTime = static_cast<uint32_t>(time);
}

DiskImage::Track* FDD::trackUnderHead(uint8_t side)
{
    if (!_diskImage)
        return nullptr;

    uint8_t cylinder = _track;
    if (_driveCylinders >= 80 && _diskImage->isFortyTrack())
    {
        if (_track & 1)
            return nullptr;  // between two 48 tpi tracks: nothing readable
        cylinder = static_cast<uint8_t>(_track / 2);
    }
    return _diskImage->getTrackForCylinderAndSide(cylinder, side);
}

DiskImage::Track* FDD::trackUnderHeadForWrite(uint8_t side)
{
    DiskImage::Track* track = trackUnderHead(side);
    if (track || !_diskImage || side >= _diskImage->getSides())
        return track;

    uint8_t cylinder = _track;
    if (_driveCylinders >= 80 && _diskImage->isFortyTrack())
    {
        if (_track & 1)
            return nullptr;
        cylinder = static_cast<uint8_t>(_track / 2);
    }
    if (cylinder >= MAX_CYLINDERS)
        return nullptr;
    if (_slotId.empty())
        FloppyDriveSlot::BeforeImageGrow(_context, _driveID, *_diskImage);
    else
        FloppyDriveSlot::BeforeImageGrow(_context, _slotId, *_diskImage);  // the undo log (TTD) keeps the size first
    if (!_diskImage->growCylinders(static_cast<uint8_t>(cylinder + 1)))
        return nullptr;
    return _diskImage->getTrackForCylinderAndSide(cylinder, side);
}

void FDD::insertDisk(DiskImage* diskImage)
{
    if (diskImage)
    {
        diskImage->setLayoutMutex(&_imageMutex);
        DiskImage* previous = nullptr;
        {
            std::lock_guard<unrealdisk::LayoutMutex> lock(_imageMutex);  // no reader holds the previous image after this
            previous = _diskImage;
            _diskImage = diskImage;
            _diskInserted = true;
            _diskChanges++;
        }
        if (previous && previous != diskImage)
            previous->setLayoutMutex(nullptr);
        if (_diskChanged)
            _diskChanged(this); // the previous image may be released right after this call
        
        // Notify subscribers about disk insertion with full context
        MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
        std::string emulatorId = (_context && _context->pEmulator) ? _context->pEmulator->GetId() : "";
        std::string path = diskImage->getFilePath();
        messageCenter.Post(NC_FDD_DISK_INSERTED, new FDDDiskPayload(emulatorId, _driveID, path), true);
    }
}

void FDD::ejectDisk()
{
    if (!_diskInserted && !_diskImage)
    {
        return;
    }

    // Capture path before clearing pointer
    std::string path;
    if (_diskImage)
    {
        path = _diskImage->getFilePath();
    }
    
    // Get emulator ID before any cleanup
    std::string emulatorId = (_context && _context->pEmulator) ? _context->pEmulator->GetId() : "";
    
    // Note: FDD does not own the DiskImage, just holds a pointer to it
    // The DiskImage is owned and managed by the Emulator/CoreState
    DiskImage* previous = nullptr;
    {
        std::lock_guard<unrealdisk::LayoutMutex> lock(_imageMutex);  // no reader holds the image after this
        previous = _diskImage;
        _diskImage = nullptr;
        _diskInserted = false;
        _diskChanges++;
    }
    if (previous)
        previous->setLayoutMutex(nullptr);
    if (_diskChanged)
        _diskChanged(this);
    
    // Notify subscribers about disk ejection with full context
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_FDD_DISK_EJECTED, new FDDDiskPayload(emulatorId, _driveID, path), true);
}

std::unique_ptr<DiskImage> FDD::SnapshotDisk() const
{
    // One track per hold of the lock (about a microsecond each): the emulation thread waits at most for one track's
    // copy, and a reader the OS preempts is unlikely to be holding the lock. A disk change between two holds
    // starts the copy again; after a few such restarts the whole copy runs under one hold
    constexpr int kRestarts = 3;
    DiskImage::RawCopy raw;
    for (int attempt = 0;; attempt++)
    {
        const DiskImage* image = nullptr;
        uint64_t changes = 0;
        {
            unrealdisk::LayoutMutex::ReaderGuard lock(_imageMutex);
            image = _diskImage;
            changes = _diskChanges;
            if (!image)
                return nullptr;
            if (attempt >= kRestarts)
            {
                raw = image->CopyRaw();
                break;
            }
            image->CopyRawHeader(raw);
        }
        bool same = true;
        for (size_t i = 0; same; i++)
        {
            unrealdisk::LayoutMutex::ReaderGuard lock(_imageMutex);
            same = _diskChanges == changes;
            if (same && !image->CopyRawTrack(i, raw))
                break;
        }
        if (same)
            break;
    }
    return DiskImage::FromRaw(std::move(raw));
}

/// endregion </Methods>

/// region <TTDSerializable (P1.5 — parent TDD §6.4, §4 row 4)>
//
// Cursor-packed layout (27 bytes):
//   0   1   _driveID
//   1   1   _sideTop
//   2   1   _motorOn
//   3   1   _direction
//   4   1   _headLoad
//   5   1   _diskInserted
//   6   1   _track
//   7   1   _index (cached output signal)
//   8   1   _ready
//   9   1   _writeProtect
//   10  8   _motorStopTimeoutMs (size_t → uint64)
//   18  8   _motorRotationCounter (size_t → uint64)
//   26  1   reserved (alignment / future use)
//
// Note: total is 27 bytes; the trailing reserved byte keeps the format
// at a round size for snapshot-version bump headroom.

namespace
{
inline void put_u8 (uint8_t*& cur, uint8_t v)        { *cur++ = v; }
inline void put_u64(uint8_t*& cur, uint64_t v)      { std::memcpy(cur, &v, 8); cur += 8; }
inline uint8_t  get_u8 (const uint8_t*& cur)        { return *cur++; }
inline uint64_t get_u64(const uint8_t*& cur)        { uint64_t v; std::memcpy(&v, cur, 8); cur += 8; return v; }
} // anonymous namespace

static constexpr size_t kFddStateSize = 27;
static_assert(kFddStateSize == 27, "FDD state size drift");

void FDD::TTDFields(ttd::TTDStateFieldList& out, const std::string& prefix, uint32_t base)
{
    using ttd::AddStateField;
    constexpr uint8_t kCounter = ttd::kStateFieldCounter;
    AddStateField(out, prefix, base, "drive", 0, 1);
    AddStateField(out, prefix, base, "side", 1, 1);
    AddStateField(out, prefix, base, "motor", 2, 1);
    AddStateField(out, prefix, base, "direction", 3, 1);
    AddStateField(out, prefix, base, "head_load", 4, 1);
    AddStateField(out, prefix, base, "disk_inserted", 5, 1);
    AddStateField(out, prefix, base, "track", 6, 1);
    AddStateField(out, prefix, base, "index", 7, 1, kCounter);
    AddStateField(out, prefix, base, "ready", 8, 1);
    AddStateField(out, prefix, base, "write_protect", 9, 1);
    AddStateField(out, prefix, base, "motor_stop_timeout", 10, 8, kCounter);
    AddStateField(out, prefix, base, "rotation", 18, 8, kCounter);
    AddStateField(out, prefix, base, "reserved", 26, 1);
}

size_t FDD::TTDStateSize() const
{
    return kFddStateSize;
}

void FDD::TTDSaveState(uint8_t* dst) const
{
    uint8_t* cur = dst;
    put_u8 (cur, _driveID);
    put_u8 (cur, _sideTop          ? 1 : 0);
    put_u8 (cur, _motorOn          ? 1 : 0);
    put_u8 (cur, _direction        ? 1 : 0);
    put_u8 (cur, _headLoad         ? 1 : 0);
    put_u8 (cur, _diskInserted     ? 1 : 0);
    put_u8 (cur, _track);
    put_u8 (cur, _index            ? 1 : 0);
    put_u8 (cur, _ready            ? 1 : 0);
    put_u8 (cur, _writeProtect     ? 1 : 0);
    put_u64(cur, static_cast<uint64_t>(_motorStopTimeoutMs));
    put_u64(cur, static_cast<uint64_t>(_motorRotationCounter));
    put_u8 (cur, 0);  // reserved
}

void FDD::TTDLoadState(const uint8_t* src)
{
    const uint8_t* cur = src;
    _driveID           = get_u8(cur);
    _sideTop           = get_u8(cur) != 0;
    _motorOn           = get_u8(cur) != 0;
    _direction         = get_u8(cur) != 0;
    _headLoad          = get_u8(cur) != 0;
    _diskInserted      = get_u8(cur) != 0;
    _track             = get_u8(cur);
    _index             = get_u8(cur) != 0;
    _ready             = get_u8(cur) != 0;
    _writeProtect      = get_u8(cur) != 0;
    _motorStopTimeoutMs   = static_cast<size_t>(get_u64(cur));
    _motorRotationCounter = static_cast<size_t>(get_u64(cur));
    (void)get_u8(cur);  // reserved

    // _diskImage pointer is intentionally not restored — disk image identity
    // is session-scoped per TDD §12.2; the loader layer (Emulator::LoadDisk)
    // re-establishes the pointer from coreState.diskImages[_driveID] before
    // any FDD operation. _context, _readDataBit/_writeDataBit/_step, and
    // sync counters (_lastFrame/_lastTime) are host-side / transient.
}

/// endregion </TTDSerializable>