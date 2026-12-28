#include "stdafx.h"

#include "emulator/platforms/tsconf/vdac4/vdac4usbdrive.h"

#include <algorithm>
#include <cstring>

#include "unrealdisk/fatfs.h"

namespace
{

constexpr uint32_t kSectorBytes = 512;

/// app_data_files.cpp nameChar / validApp / validName
bool NameChar(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool ValidApp(const std::string& app)
{
    return !app.empty() && app.size() <= 8 && std::all_of(app.begin(), app.end(), NameChar);
}

bool ValidName(const std::string& name)
{
    size_t base = 0, ext = 0;
    bool dot = false;
    for (char c : name)
    {
        if (c == '.')
        {
            if (dot || base == 0)
                return false;
            dot = true;
        }
        else if (!NameChar(c))
            return false;
        else if (dot)
            ++ext;
        else
            ++base;
    }
    return base >= 1 && base <= 8 && ext <= 3 && name != "WRITING.TMP";
}

std::string Upper(std::string text)
{
    for (char& c : text)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    return text;
}

/// folderOrder: paths case-insensitively, '/' below any character (a folder right after its parent, before its
/// neighbours: A, A/B, A B)
int FolderOrder(const std::string& a, const std::string& b)
{
    const auto* x = reinterpret_cast<const unsigned char*>(a.c_str());
    const auto* y = reinterpret_cast<const unsigned char*>(b.c_str());
    for (;; ++x, ++y)
    {
        const unsigned cx = *x == '/' ? 1u : (*x >= 'a' && *x <= 'z' ? *x - 'a' + 'A' : *x);
        const unsigned cy = *y == '/' ? 1u : (*y >= 'a' && *y <= 'z' ? *y - 'a' + 'A' : *y);
        if (cx != cy || cx == 0)
            return static_cast<int>(cx) - static_cast<int>(cy);
    }
}

/// A firmware path ("/usb/SYSTEM/CACHE") on the volume ("/SYSTEM/CACHE")
std::string VolumePath(const std::string& path)
{
    const size_t mount = std::strlen(Vdac4UsbDrive::kMount);
    if (path.compare(0, mount, Vdac4UsbDrive::kMount) != 0)
        return {};
    const std::string rest = path.substr(mount);
    return rest.empty() ? std::string("/") : rest;
}

}  // namespace

Vdac4UsbDrive::Vdac4UsbDrive() = default;
Vdac4UsbDrive::~Vdac4UsbDrive() = default;

void Vdac4UsbDrive::Attach(IBlockDevice* device)
{
    std::lock_guard<std::mutex> guard(_lock);
    _device = device;
    _reader.reset();
    _ready = false;
    ++_generation;  // in or out: what was found is forgotten, the open files resolve again
    if (_generation == 0)
        _generation = 1;
    if (device != nullptr)
    {
        auto reader = std::make_unique<FatVolumeReader>();
        if (reader->Open(*device))
        {
            _reader = std::move(reader);
            _ready = true;
        }
    }
    for (File& file : _files)
        file.generation = 0;
    // AppCacheFiles::usable: another mount closes every handle (their files were on the drive before)
    for (CacheHandle& handle : _cache)
        handle = CacheHandle{};
}

bool Vdac4UsbDrive::Ready() const
{
    std::lock_guard<std::mutex> guard(_lock);
    return _ready;
}

uint32_t Vdac4UsbDrive::Generation() const
{
    std::lock_guard<std::mutex> guard(_lock);
    return _ready ? _generation : 0;
}

void Vdac4UsbDrive::SetLog(std::function<void(const std::string&)> log)
{
    std::lock_guard<std::mutex> guard(_lock);
    _log = std::move(log);
}

void Vdac4UsbDrive::Log(const std::string& line)
{
    if (_log)
        _log(line);
}

void Vdac4UsbDrive::ResetSearch()
{
    std::lock_guard<std::mutex> guard(_lock);
    ResetSearchLocked();
}

void Vdac4UsbDrive::ResetSearchLocked()
{
    _searching = false;
    _searchApp.clear();
    _dirs.clear();
    _dirsListed = false;
    _home = -1;
    _known.clear();
}

bool Vdac4UsbDrive::PrepareSearchLocked(const std::string& upperApp)
{
    const uint32_t volume = _ready ? _generation : 0;
    if (_searching && _searchVolume == volume && _searchApp == upperApp)
        return true;
    ResetSearchLocked();
    const std::string appDir = std::string(kRoot) + "/" + upperApp;
    if (appDir.size() >= kDirPath)
        return false;
    _dirs.push_back(appDir);
    _searchApp = upperApp;
    _searchVolume = volume;
    _searching = true;
    return true;
}

void Vdac4UsbDrive::ListDirsLocked()
{
    if (_dirsListed)
        return;
    _dirsListed = true;
    const std::string root = kRoot;
    const size_t first = _dirs.size();
    _dirs.push_back(root);
    for (size_t i = first; i < _dirs.size(); ++i)
    {
        const std::string parent = _dirs[i];
        const int depth = static_cast<int>(std::count(parent.begin() + static_cast<std::ptrdiff_t>(root.size()),
                                                      parent.end(), '/'));
        if (depth >= kMaxScanDepth || _reader == nullptr)
            continue;
        std::vector<FatDirEntryInfo> entries;
        if (!_reader->List(VolumePath(parent), entries))
            continue;
        // forEachSubdir: the folders in directory order (FatFs readdir gives the long names)
        for (const FatDirEntryInfo& entry : entries)
        {
            if (_dirs.size() >= kMaxScanDirs)
                break;
            if (!entry.isDirectory || entry.name == "." || entry.name == "..")
                continue;
            const std::string child = parent + "/" + entry.name;
            if (child.size() >= kDirPath || FolderOrder(child, _dirs[0]) == 0)
                continue;  // a long path is not taken; the app's folder is already first
            _dirs.push_back(child);
        }
    }
    std::sort(_dirs.begin() + static_cast<std::ptrdiff_t>(first), _dirs.end(),
              [](const std::string& a, const std::string& b) { return FolderOrder(a, b) < 0; });
}

bool Vdac4UsbDrive::FileSizeLocked(const std::string& path, uint32_t& length)
{
    if (_reader == nullptr)
        return false;
    FatDirEntryInfo entry;
    if (!_reader->Stat(VolumePath(path), entry) || entry.isDirectory)
        return false;  // a folder named PAK0.PAK is not the file
    length = entry.size;
    return true;
}

bool Vdac4UsbDrive::Find(const std::string& app, const std::string& name, std::string& path, uint32_t& length,
                         bool& fresh)
{
    fresh = false;
    if (!ValidApp(app) || !ValidName(name))
        return false;
    const std::string upperApp = Upper(app);
    const std::string upperName = Upper(name);
    std::lock_guard<std::mutex> guard(_lock);
    if (!PrepareSearchLocked(upperApp))
        return false;
    const Known* known = nullptr;
    for (const Known& k : _known)
    {
        if (k.name == upperName)
        {
            known = &k;
            break;
        }
    }
    Known found;
    if (known == nullptr)
    {
        found.name = upperName;
        if (_searchVolume != 0)
        {
            ++_stats.searches;
            auto tryDir = [&](size_t dir) {
                uint32_t bytes = 0;
                if (!FileSizeLocked(_dirs[dir] + "/" + upperName, bytes))
                    return false;
                found.dir = static_cast<int>(dir);
                found.length = bytes;
                return true;
            };
            if (_home >= 0)
                tryDir(static_cast<size_t>(_home));  // the home folder is known: only there
            else if (!tryDir(0))
            {
                ListDirsLocked();
                for (size_t dir = 1; dir < _dirs.size() && !tryDir(dir); ++dir)
                {
                }
            }
            if (found.dir >= 0 && _home < 0)
            {
                _home = found.dir;
                Log("data files of " + upperApp + ": USB drive folder " + _dirs[static_cast<size_t>(_home)]);
            }
        }
        if (_known.size() < kMaxKnown)
            _known.push_back(found);
        known = &found;
        fresh = true;
    }
    if (known->dir < 0)
        return false;
    path = _dirs[static_cast<size_t>(known->dir)] + "/" + upperName;
    length = known->length;
    return true;
}

int Vdac4UsbDrive::OpenFile(const std::string& path, uint32_t length)
{
    std::lock_guard<std::mutex> guard(_lock);
    for (size_t i = 0; i < _files.size(); ++i)
    {
        if (_files[i].path == path)
        {
            if (_files[i].length != length)
            {
                _files[i].length = length;
                _files[i].generation = 0;
            }
            return static_cast<int>(i);
        }
    }
    if (_files.size() >= kMaxFiles)
        return -1;
    File file;
    file.path = path;
    file.length = length;
    _files.push_back(std::move(file));
    return static_cast<int>(_files.size() - 1);
}

void Vdac4UsbDrive::CloseAll()
{
    std::lock_guard<std::mutex> guard(_lock);
    _files.clear();
    ResetSearchLocked();
}

size_t Vdac4UsbDrive::OpenFiles() const
{
    std::lock_guard<std::mutex> guard(_lock);
    return _files.size();
}

bool Vdac4UsbDrive::ResolveLocked(File& file)
{
    if (!_ready || _reader == nullptr)
        return false;
    if (file.generation == _generation)
        return true;
    // AppDataFiles::read opens the path again: another drive with the same file reads on, a missing one fails
    FatDirEntryInfo entry;
    if (!_reader->Stat(VolumePath(file.path), entry) || entry.isDirectory || entry.size < file.length)
        return false;
    file.extents.clear();
    if (file.length != 0 && !_reader->ChainExtents(entry.firstCluster, file.length, file.extents))
        return false;
    file.generation = _generation;
    return true;
}

bool Vdac4UsbDrive::Read(int index, uint32_t offset, uint8_t* dst, uint32_t count, uint32_t& got)
{
    got = 0;
    std::lock_guard<std::mutex> guard(_lock);
    if (index < 0 || static_cast<size_t>(index) >= _files.size() || (dst == nullptr && count != 0))
    {
        ++_stats.failures;
        return false;
    }
    File& file = _files[static_cast<size_t>(index)];
    if (offset >= file.length || count == 0)
        return true;
    if (!ReadLocked(file, offset, dst, count, got))
    {
        ++_stats.failures;
        return false;
    }
    ++_stats.reads;
    _stats.bytes += got;
    return true;
}

bool Vdac4UsbDrive::ReadLocked(File& file, uint32_t offset, uint8_t* dst, uint32_t count, uint32_t& got)
{
    got = 0;
    if (offset >= file.length || count == 0)
        return true;
    count = std::min(count, file.length - offset);
    if (!ResolveLocked(file) || _device == nullptr)
        return false;
    uint8_t sector[kSectorBytes];
    uint64_t base = 0;  // the file offset at the start of the extent
    for (const FatChainExtent& extent : file.extents)
    {
        const uint64_t bytes = static_cast<uint64_t>(extent.sectors) * kSectorBytes;
        while (got < count && offset + got < base + bytes)
        {
            const uint64_t at = offset + got - base;
            const uint64_t lba = extent.lba + at / kSectorBytes;
            const uint32_t within = static_cast<uint32_t>(at % kSectorBytes);
            const uint32_t n = std::min<uint32_t>(kSectorBytes - within, count - got);
            if (within == 0 && n == kSectorBytes)
            {
                if (!_device->ReadSector(lba, dst + got))
                    return false;
            }
            else
            {
                if (!_device->ReadSector(lba, sector))
                    return false;
                std::memcpy(dst + got, sector + within, n);
            }
            got += n;
        }
        base += bytes;
        if (got >= count)
            break;
    }
    return got == count;
}

Vdac4UsbDrive::Stats Vdac4UsbDrive::GetStats() const
{
    std::lock_guard<std::mutex> guard(_lock);
    return _stats;
}

std::vector<Vdac4UsbDrive::OpenEntry> Vdac4UsbDrive::FileTable() const
{
    std::lock_guard<std::mutex> guard(_lock);
    std::vector<OpenEntry> table;
    for (const File& file : _files)
        table.push_back({file.path, file.length});
    return table;
}

void Vdac4UsbDrive::RestoreFiles(const std::vector<OpenEntry>& files)
{
    std::lock_guard<std::mutex> guard(_lock);
    _files.clear();
    for (const OpenEntry& entry : files)
    {
        if (_files.size() >= kMaxFiles)
            break;
        File file;
        file.path = entry.path;
        file.length = entry.length;
        _files.push_back(std::move(file));
    }
    ResetSearchLocked();
}

// --- /usb/ELF (0.1.146 ResourceDiskCache(UsbDrive::kElfFolder)) ---------------------------------------------------

namespace
{

/// The FAT time of an entry as the firmware's stamps (ResourceDiskCache::stampOf of what stat gives)
uint32_t StampOf(const unrealdisk::FatNode& node)
{
    return (static_cast<uint32_t>(node.date) << 16) | node.time;
}

/// /ELF/`name` on the volume: a regular file
bool FindElf(unrealdisk::FatFs& fs, const std::string& name, unrealdisk::FatNode& out)
{
    return fs.Resolve(std::string("/ELF/") + name, out) && !out.IsDirectory();
}

}  // namespace

bool Vdac4UsbDrive::ElfFresh(const std::string& name, uint32_t size, uint32_t stamp)
{
    std::lock_guard<std::mutex> guard(_lock);
    if (!_ready || _device == nullptr)
        return false;
    unrealdisk::FatFs fs(*_device);
    unrealdisk::FatNode node;
    if (!fs.Open() || !FindElf(fs, name, node))
        return false;
    return node.size == size && StampOf(node) >= stamp;
}

bool Vdac4UsbDrive::ElfWrite(const std::string& name, const uint8_t* data, uint32_t size, uint32_t stamp, uint32_t now)
{
    std::lock_guard<std::mutex> guard(_lock);
    if (!_ready || _device == nullptr || !_device->IsWritable())
        return false;
    unrealdisk::FatFs fs(*_device);
    if (!fs.Open())
        return false;
    if (now != 0)
        fs.SetClock(static_cast<uint16_t>(now >> 16), static_cast<uint16_t>(now));
    bool ok = false;
    unrealdisk::FatNode dir;
    // mkdir(kElfFolder): the folder may have been deleted on a PC
    if (fs.Find(fs.Root(), "ELF", dir) ? dir.IsDirectory() : fs.Create(fs.Root(), "ELF", true, dir))
    {
        unrealdisk::FatNode temp;
        if (fs.Find(dir, kElfTemp, temp))
            fs.Remove(temp);
        if (fs.Create(dir, kElfTemp, false, temp))
        {
            size_t written = 0;
            if (fs.Write(temp, 0, data, size, written) && written == size)
            {
                // FatFs does not rename over an existing file: the old copy goes first
                unrealdisk::FatNode old;
                if (fs.Find(dir, name, old))
                    fs.Remove(old);
                unrealdisk::FatNode file;
                if (fs.Rename(temp, dir, name, file))
                {
                    // A FAT date without a month or a day (a file written without a time) is no time: the copy
                    // keeps the time it was written at, no older than the file on the card anyway
                    const uint32_t date = stamp >> 16;
                    ok = ((date >> 5) & 0x0F) == 0 || (date & 0x1F) == 0 ||
                         fs.SetTime(file, static_cast<uint16_t>(date), static_cast<uint16_t>(stamp));
                }
                else
                    fs.Remove(temp);
            }
            else
                fs.Remove(temp);
        }
    }
    // The reader keeps a window of the FAT: open it again over what was written
    auto reader = std::make_unique<FatVolumeReader>();
    if (reader->Open(*_device))
        _reader = std::move(reader);
    return ok;
}

bool Vdac4UsbDrive::ElfRead(const std::string& name, std::vector<uint8_t>& out, uint32_t size)
{
    std::lock_guard<std::mutex> guard(_lock);
    out.clear();
    if (!_ready || _device == nullptr)
        return false;
    unrealdisk::FatFs fs(*_device);
    unrealdisk::FatNode node;
    if (!fs.Open() || !FindElf(fs, name, node) || node.size != size)
        return false;
    out.resize(size);
    if (fs.Read(node, 0, out.data(), size) != size)
    {
        out.clear();
        return false;
    }
    return true;
}

void Vdac4UsbDrive::ElfRemove(const std::string& name)
{
    std::lock_guard<std::mutex> guard(_lock);
    if (!_ready || _device == nullptr || !_device->IsWritable())
        return;
    unrealdisk::FatFs fs(*_device);
    unrealdisk::FatNode node;
    if (fs.Open() && FindElf(fs, name, node) && fs.Remove(node))
    {
        auto reader = std::make_unique<FatVolumeReader>();
        if (reader->Open(*_device))
            _reader = std::move(reader);
    }
}

// --- The app's own cache (0.1.193 AppCacheFiles, ABI 1.23) ---------------------------------------------------------

namespace
{

/// app_cache_files.cpp nameChar
bool CacheChar(char c)
{
    return NameChar(c) || c == '.' || c == '$';
}

/// The last part of a path and the folder before it ("/A/B/C.TXT" -> "/A/B", "C.TXT")
void SplitPath(const std::string& path, std::string& dir, std::string& name)
{
    const size_t slash = path.rfind('/');
    dir = slash == 0 ? std::string("/") : path.substr(0, slash);
    name = path.substr(slash + 1);
}

/// The folder at volume path `path`, made with its missing parents (the board's firmware makes /SYSTEM/CACHE at
/// mount, AppCacheFiles::makeParents the app's folders)
bool MakeFolders(unrealdisk::FatFs& fs, const std::string& path, unrealdisk::FatNode& out)
{
    out = fs.Root();
    size_t at = 1;
    while (at < path.size())
    {
        const size_t slash = path.find('/', at);
        const std::string part = path.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        unrealdisk::FatNode next;
        if (fs.Find(out, part, next))
        {
            if (!next.IsDirectory())
                return false;
        }
        else if (!fs.Create(out, part, true, next))
            return false;
        out = next;
        if (slash == std::string::npos)
            break;
        at = slash + 1;
    }
    return true;
}

}  // namespace

bool Vdac4UsbDrive::CacheNameValid(const std::string& name)
{
    if (name.empty() || name.front() == '/' || name.size() > kCacheMaxName)
        return false;
    size_t part = 0;
    int depth = 1;
    bool dotsOnly = true;
    for (size_t i = 0; i <= name.size(); ++i)
    {
        const char c = i < name.size() ? name[i] : '/';
        if (c == '/')
        {
            if (part == 0 || (dotsOnly && part <= 2))
                return false;
            if (i < name.size() && ++depth > kCacheMaxDepth)
                return false;
            part = 0;
            dotsOnly = true;
        }
        else
        {
            if (!CacheChar(c) || ++part > kCacheMaxPart)
                return false;
            if (c != '.')
                dotsOnly = false;
        }
    }
    return true;
}

std::string Vdac4UsbDrive::CachePath(const std::string& app, const std::string& name)
{
    if (!ValidApp(app) || !CacheNameValid(name))
        return {};
    return std::string(kRoot) + "/" + Upper(app) + "/" + name;
}

void Vdac4UsbDrive::ReopenReaderLocked()
{
    auto reader = std::make_unique<FatVolumeReader>();
    if (_device != nullptr && reader->Open(*_device))
        _reader = std::move(reader);
    for (File& file : _files)
        file.generation = 0;  // resolve again: the reader's extents were of the old one
}

int Vdac4UsbDrive::CacheOpen(const std::string& app, const std::string& name, bool write, int& handle, uint32_t& size)
{
    handle = -1;
    size = 0;
    std::lock_guard<std::mutex> guard(_lock);
    if (!CacheUsableLocked())
        return kCacheNotFound;
    const std::string path = CachePath(app, name);
    int slot = -1;
    for (size_t i = 0; i < kCacheMaxOpen && slot < 0; ++i)
        if (!_cache[i].used)
            slot = static_cast<int>(i);
    if (path.empty() || slot < 0)
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    CacheHandle entry;
    entry.used = true;
    entry.write = write;
    entry.file.path = path;
    if (!write)
    {
        FatDirEntryInfo info;
        if (_reader == nullptr || !_reader->Stat(VolumePath(path), info) || info.isDirectory)
            return kCacheNotFound;
        entry.file.length = info.size;
    }
    else
    {
        // fopen("<name>.$$$", "wb"): the folders made, an unfinished copy cut to nothing
        if (!_device->IsWritable())
        {
            ++_cacheStats.failures;
            return kCacheError;
        }
        unrealdisk::FatFs fs(*_device);
        std::string dirPath, base;
        SplitPath(VolumePath(path), dirPath, base);
        unrealdisk::FatNode dir, temp;
        bool ok = fs.Open() && MakeFolders(fs, dirPath, dir);
        if (ok)
            ok = fs.Find(dir, base + kCacheTempSuffix, temp) ? !temp.IsDirectory() && fs.Resize(temp, 0)
                                                             : fs.Create(dir, base + kCacheTempSuffix, false, temp);
        if (!ok)
        {
            ++_cacheStats.failures;
            return kCacheError;
        }
    }
    _cache[slot] = std::move(entry);
    handle = slot;
    size = _cache[slot].file.length;
    return kCacheOk;
}

int Vdac4UsbDrive::CacheRead(int handle, uint32_t offset, uint8_t* dst, uint32_t count, uint32_t& got)
{
    got = 0;
    std::lock_guard<std::mutex> guard(_lock);
    const bool usable = CacheUsableLocked();
    if (!usable || handle < 0 || handle >= static_cast<int>(kCacheMaxOpen) || !_cache[handle].used ||
        _cache[handle].write || (count != 0 && dst == nullptr))
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    File& file = _cache[handle].file;
    if (offset >= file.length || count == 0)
        return kCacheOk;
    if (!ReadLocked(file, offset, dst, count, got))
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    ++_cacheStats.reads;
    _cacheStats.readBytes += got;
    return kCacheOk;
}

int Vdac4UsbDrive::CacheWrite(int handle, const uint8_t* data, uint32_t count)
{
    std::lock_guard<std::mutex> guard(_lock);
    const bool usable = CacheUsableLocked();
    if (!usable || handle < 0 || handle >= static_cast<int>(kCacheMaxOpen) || !_cache[handle].used ||
        !_cache[handle].write || _cache[handle].broken || (count != 0 && data == nullptr))
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    if (count == 0)
        return kCacheOk;
    File& file = _cache[handle].file;
    unrealdisk::FatFs fs(*_device);
    unrealdisk::FatNode temp;
    size_t written = 0;
    if (!fs.Open() || !fs.Resolve(VolumePath(file.path + kCacheTempSuffix), temp) || temp.IsDirectory() ||
        !fs.Write(temp, file.length, data, count, written) || written != count)
    {
        file.length = temp.size;  // what went in before the volume filled up
        ++_cacheStats.failures;
        return kCacheError;
    }
    file.length += count;
    ++_cacheStats.writes;
    _cacheStats.writeBytes += count;
    return kCacheOk;
}

void Vdac4UsbDrive::CacheDropLocked(CacheHandle& handle, bool keep, int& result)
{
    if (handle.write && CacheUsableLocked())
    {
        unrealdisk::FatFs fs(*_device);
        std::string dirPath, base;
        SplitPath(VolumePath(handle.file.path), dirPath, base);
        unrealdisk::FatNode dir, temp;
        const bool found = fs.Open() && fs.Resolve(dirPath, dir) && fs.Find(dir, base + kCacheTempSuffix, temp);
        if (keep && found && !handle.broken)
        {
            // FatFs renames over no existing file: the old copy goes first
            unrealdisk::FatNode old, renamed;
            if (fs.Find(dir, base, old))
                fs.Remove(old);
            if (fs.Rename(temp, dir, base, renamed))
                ++_cacheStats.kept;
            else
            {
                fs.Remove(temp);
                result = kCacheError;
            }
        }
        else
        {
            if (found)
                fs.Remove(temp);
            if (keep)
                result = kCacheError;
        }
        ReopenReaderLocked();
    }
    else if (handle.write && keep)
        result = kCacheError;
    handle = CacheHandle{};
}

int Vdac4UsbDrive::CacheClose(int handle, bool keep)
{
    std::lock_guard<std::mutex> guard(_lock);
    if (handle < 0 || handle >= static_cast<int>(kCacheMaxOpen) || !_cache[handle].used)
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    int result = kCacheOk;
    CacheDropLocked(_cache[handle], keep, result);
    if (result != kCacheOk)
        ++_cacheStats.failures;
    return result;
}

int Vdac4UsbDrive::CacheRemove(const std::string& app, const std::string& name)
{
    std::lock_guard<std::mutex> guard(_lock);
    if (!CacheUsableLocked())
        return kCacheNotFound;
    const std::string path = CachePath(app, name);
    bool open = false;
    for (const CacheHandle& handle : _cache)
        open = open || (handle.used && handle.file.path == path);
    if (path.empty() || open || !_device->IsWritable())
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    unrealdisk::FatFs fs(*_device);
    unrealdisk::FatNode node;
    if (!fs.Open() || !fs.Resolve(VolumePath(path), node) || node.IsDirectory())
        return kCacheNotFound;
    if (!fs.Remove(node))
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    ReopenReaderLocked();
    return kCacheOk;
}

int Vdac4UsbDrive::CacheList(const std::string& app, const std::string& dir, std::vector<CacheEntry>& out)
{
    out.clear();
    std::lock_guard<std::mutex> guard(_lock);
    if (!CacheUsableLocked())
        return kCacheNotFound;
    if (!ValidApp(app) || (!dir.empty() && !CacheNameValid(dir)))
    {
        ++_cacheStats.failures;
        return kCacheError;
    }
    const std::string path = std::string(kRoot) + "/" + Upper(app) + (dir.empty() ? "" : "/" + dir);
    unrealdisk::FatFs fs(*_device);
    unrealdisk::FatNode folder;
    std::vector<unrealdisk::FatNode> nodes;
    if (!fs.Open() || !fs.Resolve(VolumePath(path), folder) || !folder.IsDirectory() || !fs.List(folder, nodes))
        return kCacheNotFound;
    for (const unrealdisk::FatNode& node : nodes)
        if (!node.IsDirectory())
            out.push_back({node.name, node.size, (static_cast<uint32_t>(node.date) << 16) | node.time});
    return kCacheOk;
}

void Vdac4UsbDrive::CacheCloseAll()
{
    std::lock_guard<std::mutex> guard(_lock);
    for (CacheHandle& handle : _cache)
    {
        if (!handle.used)
            continue;
        int ignored = kCacheOk;
        CacheDropLocked(handle, false, ignored);
    }
}

size_t Vdac4UsbDrive::CacheOpenFiles() const
{
    std::lock_guard<std::mutex> guard(_lock);
    return static_cast<size_t>(std::count_if(std::begin(_cache), std::end(_cache),
                                             [](const CacheHandle& handle) { return handle.used; }));
}

Vdac4UsbDrive::CacheStats Vdac4UsbDrive::GetCacheStats() const
{
    std::lock_guard<std::mutex> guard(_lock);
    return _cacheStats;
}

std::vector<Vdac4UsbDrive::CacheOpenEntry> Vdac4UsbDrive::CacheTable() const
{
    std::lock_guard<std::mutex> guard(_lock);
    std::vector<CacheOpenEntry> table;
    for (size_t i = 0; i < kCacheMaxOpen; ++i)
        if (_cache[i].used)
            table.push_back({static_cast<uint8_t>(i), _cache[i].write, _cache[i].file.path, _cache[i].file.length});
    return table;
}

void Vdac4UsbDrive::RestoreCache(const std::vector<CacheOpenEntry>& handles)
{
    std::lock_guard<std::mutex> guard(_lock);
    for (CacheHandle& handle : _cache)
        handle = CacheHandle{};
    for (const CacheOpenEntry& entry : handles)
    {
        if (entry.slot >= kCacheMaxOpen)
            continue;
        CacheHandle& handle = _cache[entry.slot];
        handle.used = true;
        handle.write = entry.write;
        handle.file.path = entry.path;
        handle.file.length = entry.size;
        if (entry.write)
        {
            // The drive is not part of a state: a write goes on only over the same unfinished copy
            FatDirEntryInfo info;
            handle.broken = !CacheUsableLocked() || _reader == nullptr ||
                            !_reader->Stat(VolumePath(entry.path + kCacheTempSuffix), info) || info.isDirectory ||
                            info.size != entry.size;
        }
    }
}
