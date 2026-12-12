#include "fuzzone.h"

#include "unrealdisk/blockdevice.h"
#include "unrealdisk/diskfs.h"
#include "unrealdisk/diskimage.h"
#include "unrealdisk/loaders/loader_dsk.h"
#include "unrealdisk/loaders/loader_fdi.h"
#include "unrealdisk/loaders/loader_hfe.h"
#include "unrealdisk/loaders/loader_hobeta.h"
#include "unrealdisk/loaders/loader_mb02.h"
#include "unrealdisk/loaders/loader_mdos.h"
#include "unrealdisk/loaders/loader_mgt.h"
#include "unrealdisk/loaders/loader_pro.h"
#include "unrealdisk/loaders/loader_rawpc.h"
#include "unrealdisk/loaders/loader_scl.h"
#include "unrealdisk/loaders/loader_scp.h"
#include "unrealdisk/loaders/loader_td0.h"
#include "unrealdisk/loaders/loader_trd.h"
#include "unrealdisk/loaders/loader_udi.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

namespace unrealdisk::fuzz
{
namespace
{
// A file system on a damaged disk may list thousands of entries: reading a few hundred finds what reading all would,
// and a run stays within libFuzzer's time per input
constexpr size_t kMaxReads = 256;

/// The input as a hard disk: its 512-byte sectors, the last one padded with zeros
class MemoryDevice : public BlockDevice
{
public:
    MemoryDevice(const uint8_t* data, size_t size) : _bytes(data, data + size)
    {
        _bytes.resize((size + kSectorSize - 1) / kSectorSize * kSectorSize, 0);
    }
    uint64_t SectorCount() const override { return _bytes.size() / kSectorSize; }
    bool ReadSector(uint64_t lba, uint8_t* dst) override
    {
        if (lba >= SectorCount())
            return false;
        std::memcpy(dst, _bytes.data() + lba * kSectorSize, kSectorSize);
        return true;
    }
    bool WriteSector(uint64_t lba, const uint8_t* src) override
    {
        if (lba >= SectorCount())
            return false;
        std::memcpy(_bytes.data() + lba * kSectorSize, src, kSectorSize);
        return true;
    }
    bool IsWritable() const override { return true; }
    std::string Describe() const override { return "fuzz input"; }
    uint64_t ContentId() const override { return 0; }

private:
    std::vector<uint8_t> _bytes;
};

/// Every volume: listed whole, its files read, a file written and deleted where the volume takes one
void Browse(DiskFs& fs)
{
    std::vector<DiskFsVolume> volumes = fs.Volumes();
    for (const DiskFsVolume& volume : volumes)
    {
        std::vector<DiskFsEntry> entries;
        std::string listError;
        fs.List(volume.id, "", true, entries, listError);
        size_t reads = 0;
        for (const DiskFsEntry& entry : entries)
        {
            if (entry.directory || reads++ >= kMaxReads)
                continue;
            std::vector<uint8_t> data;
            std::vector<uint8_t> slack;
            std::string error;
            fs.Read(volume.id, entry.path, data, error, &slack);
            DiskFsEntry stat;
            fs.Stat(volume.id, entry.path, stat, error);
        }
        if (!volume.writable)
            continue;
        std::string error;
        const std::vector<uint8_t> file(700, 0x5A);  // two sectors and a bit: a chain, not one block
        if (fs.Write(volume.id, "FUZZ.C", file, DiskFsWriteOptions{}, error))
            fs.Delete(volume.id, "FUZZ.C", error);
    }
}

/// A floppy a driver built (the caller's to free), browsed
void Image(DiskImage* image)
{
    if (!image)
        return;
    std::unique_ptr<DiskImage> owned(image);
    DiskFs fs(*image);
    Browse(fs);
}

/// A driver that parses and writes back in memory: the image written back, then browsed
template <typename Loader>
void Parse(const uint8_t* data, size_t size, const char* name)
{
    Loader loader(LoaderOptions{}, name);
    std::vector<std::string> warnings;
    DiskImage* image = loader.parse(data, size, warnings);
    if (image)
    {
        std::vector<uint8_t> out;
        loader.serialize(image, out, warnings);
    }
    Image(image);
}
}  // namespace

const char* Name(Target target)
{
    switch (target)
    {
#define UNREAL_DISK_FUZZ_NAME(name) \
    case Target::name: return #name;
        UNREAL_DISK_FUZZ_TARGETS(UNREAL_DISK_FUZZ_NAME)
#undef UNREAL_DISK_FUZZ_NAME
    }
    return "";
}

bool FromName(const std::string& name, Target& target)
{
#define UNREAL_DISK_FUZZ_FROM(n)  \
    if (name == #n)               \
    {                             \
        target = Target::n;       \
        return true;              \
    }
    UNREAL_DISK_FUZZ_TARGETS(UNREAL_DISK_FUZZ_FROM)
#undef UNREAL_DISK_FUZZ_FROM
    return false;
}

void One(Target target, const uint8_t* data, size_t size)
{
    switch (target)
    {
    case Target::trd:  // TRD writes through its file only
    {
        LoaderTRD loader(LoaderOptions{}, "fuzz.trd");
        std::vector<std::string> warnings;
        Image(loader.parse(data, size, warnings));
        break;
    }
    case Target::scl:
    {
        LoaderSCL loader(LoaderOptions{}, "fuzz.scl");
        if (loader.loadData(data, size))
            Image(loader.getImage());
        break;
    }
    case Target::hobeta:
    {
        LoaderHobeta::detect(data, size);
        LoaderHobeta loader(LoaderOptions{}, "fuzz.$c");
        if (loader.loadData(data, size))
            Image(loader.getImage());
        break;
    }
    case Target::fdi: LoaderFDI::detect(data, size); Parse<LoaderFDI>(data, size, "fuzz.fdi"); break;
    case Target::udi: LoaderUDI::detect(data, size); Parse<LoaderUDI>(data, size, "fuzz.udi"); break;
    case Target::td0: LoaderTD0::detect(data, size); Parse<LoaderTD0>(data, size, "fuzz.td0"); break;
    case Target::dsk: LoaderDSK::detect(data, size); Parse<LoaderDSK>(data, size, "fuzz.dsk"); break;
    case Target::mgt:
    case Target::img:
    {
        // The two track orders of the same dump: .mgt cylinder-major, .img side-major
        LoaderMGT loader(LoaderOptions{}, target == Target::mgt ? "fuzz.mgt" : "fuzz.img");
        std::vector<std::string> warnings;
        const LoaderMGT::TrackOrder order =
            target == Target::mgt ? LoaderMGT::TrackOrder::CylinderMajor : LoaderMGT::TrackOrder::SideMajor;
        if (DiskImage* image = loader.parse(data, size, order, warnings))
        {
            std::unique_ptr<DiskImage> owned(image);
            std::vector<uint8_t> out;
            loader.serialize(image, order, out, warnings);
            DiskFs fs(*image);
            Browse(fs);
        }
        break;
    }
    case Target::rawpc: Parse<LoaderRawPcFloppy>(data, size, "fuzz.img"); break;
    case Target::pro: Parse<LoaderPRO>(data, size, "fuzz.pro"); break;
    case Target::mb02: LoaderMB02::detect(data, size, size); Parse<LoaderMB02>(data, size, "fuzz.mbd"); break;
    case Target::mdos: LoaderMDOS::detect(data, size, size); Parse<LoaderMDOS>(data, size, "fuzz.dsk"); break;
    case Target::hfe: LoaderHFE::detect(data, size); Parse<LoaderHFE>(data, size, "fuzz.hfe"); break;
    case Target::scp: LoaderSCP::detect(data, size); Parse<LoaderSCP>(data, size, "fuzz.scp"); break;
    case Target::hdd:
    {
        MemoryDevice device(data, size);
        DiskFs fs(device);
        Browse(fs);
        break;
    }
    }
}
}  // namespace unrealdisk::fuzz
