#include "stdafx.h"

#include "emulator/platforms/tsconf/vdac4/vdac4usbdrive.h"

#include <algorithm>
#include <cstring>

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
    count = std::min(count, file.length - offset);
    if (!ResolveLocked(file) || _device == nullptr)
    {
        ++_stats.failures;
        return false;
    }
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
                {
                    ++_stats.failures;
                    return false;
                }
            }
            else
            {
                if (!_device->ReadSector(lba, sector))
                {
                    ++_stats.failures;
                    return false;
                }
                std::memcpy(dst + got, sector + within, n);
            }
            got += n;
        }
        base += bytes;
        if (got >= count)
            break;
    }
    if (got < count)
    {
        ++_stats.failures;
        return false;
    }
    ++_stats.reads;
    _stats.bytes += got;
    return true;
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
