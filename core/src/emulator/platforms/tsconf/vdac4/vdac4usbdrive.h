#pragma once

/// @file vdac4usbdrive.h
/// @brief The USB drive on the ESP32-S3's OTG port of the VDAC4 board: where the firmware finds the data files of
/// an app (0.1.175 AppDataFiles::findOnDrive) and reads them (AppDataFiles::read on a drive handle).
///
/// The board's firmware mounts the drive at /usb; the data files of app APP are searched in /usb/SYSTEM/CACHE/APP
/// first, then in /usb/SYSTEM/CACHE itself and every folder under it to kMaxScanDepth, in folder order (paths
/// case-insensitively, '/' before any character). The folder of the app's first file found is its home: the other
/// files are searched only there. Found and not found names are remembered until the app unloads (CloseAll), the
/// drive changes or ResetSearch. Here the drive is a FAT volume (FAT12/16/32) of the media slot "usb.esp"; the
/// timing of reads is the ESP host's (EspAppHost::kUsbDriveBytesPerSecond). Modules go to /usb/ELF (0.1.146):
/// written through unrealdisk::FatFs into the slot's session layer, the source image or folder never changes.
///
/// Thread-safe: the media slot attaches on the emulation thread, the ESP app reads from its own (the jobs too).

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "emulator/io/storage/fat/fatvolumereader.h"

class Vdac4UsbDrive
{
public:
    /// app_data_files.hpp: the search's folders (the app's folder too), depth below the root, path bytes, names
    static constexpr size_t kMaxScanDirs = 64;
    static constexpr int kMaxScanDepth = 8;
    static constexpr size_t kDirPath = 192;
    static constexpr size_t kMaxKnown = 32;
    /// Where the firmware mounts the drive, and the root of the data files on it
    static constexpr const char* kMount = "/usb";
    static constexpr const char* kRoot = "/usb/SYSTEM/CACHE";
    /// Files opened on the drive during an app's run (each found name once: at most kMaxKnown)
    static constexpr size_t kMaxFiles = kMaxKnown;

    Vdac4UsbDrive();
    ~Vdac4UsbDrive();
    Vdac4UsbDrive(const Vdac4UsbDrive&) = delete;
    Vdac4UsbDrive& operator=(const Vdac4UsbDrive&) = delete;

    /// The drive goes in (`device`) or out (nullptr). A device without a FAT volume is not mounted (the board's
    /// firmware does not read exFAT or NTFS drives either: usb_drive.cpp mounts FatFs)
    void Attach(IBlockDevice* device);
    /// A FAT volume is mounted
    bool Ready() const;
    /// The mount number (UsbDrive::generation): it changes on every insert and eject; 0 while none is mounted
    uint32_t Generation() const;
    /// Lines for the ESP log ("data files of Q2: USB drive folder /usb/SYSTEM/CACHE/Q2")
    void SetLog(std::function<void(const std::string&)> log);

    /// findOnDrive: the data file `name` of app `app` (both checked and upper-cased here). True with its path
    /// ("/usb/SYSTEM/CACHE/Q2/PAK0.PAK") and length; `fresh` when it was searched now, not remembered
    bool Find(const std::string& app, const std::string& name, std::string& path, uint32_t& length, bool& fresh);
    /// Forget what was found (a new file on the drive)
    void ResetSearch();

    /// A found file as a handle for Read: the same path gives the same number; -1 when the table is full
    int OpenFile(const std::string& path, uint32_t length);
    /// AppDataFiles::closeAll: the app unloads; the next run searches again (the drive may have new files)
    void CloseAll();
    /// Up to `count` bytes of file `file` from `offset` into `dst`; false when the drive is gone, the file no
    /// longer there or a sector fails. Past the end of the file nothing is read (true, `got` 0)
    bool Read(int file, uint32_t offset, uint8_t* dst, uint32_t count, uint32_t& got);
    size_t OpenFiles() const;

    struct Stats
    {
        uint64_t reads = 0;       ///< Read calls served
        uint64_t bytes = 0;       ///< bytes they gave
        uint64_t failures = 0;    ///< Read calls refused
        uint64_t searches = 0;    ///< names searched on the drive (not remembered)
    };
    Stats GetStats() const;

    /// The firmware's folder of modules on the drive (0.1.146 ResourceDiskCache(UsbDrive::kElfFolder)): with a drive
    /// in, a module sent from the Evo card is written there instead of the ESP's module cache and runs from there
    static constexpr const char* kElfFolder = "/usb/ELF";
    /// ResourceDiskCache::kTempName: a copy is written under this name, then renamed
    static constexpr const char* kElfTemp = "WRITING.TMP";
    /// ResourceDiskCache::fresh: /usb/ELF/`name` is there with length `size` and its FAT time (date << 16 | time) is
    /// not older than `stamp`
    bool ElfFresh(const std::string& name, uint32_t size, uint32_t stamp);
    /// ResourceDiskCache::write: /usb/ELF made when missing, the bytes written as WRITING.TMP, an older copy
    /// removed, the file renamed and given the time `stamp` (when its date has a month and a day). `now` (FAT date
    /// << 16 | time, 0: none) dates what is written. False when the drive is out, takes no writes or is full
    bool ElfWrite(const std::string& name, const uint8_t* data, uint32_t size, uint32_t stamp, uint32_t now);
    /// ResourceDiskCache::read: exactly `size` bytes of /usb/ELF/`name` (false when it is gone or of another length)
    bool ElfRead(const std::string& name, std::vector<uint8_t>& out, uint32_t size);
    /// Delete /usb/ELF/`name` (a copy that is not a loadable ELF)
    void ElfRemove(const std::string& name);

    /// The open files (the ESP app's handles name them by number) for the firmware's state: path and length each
    struct OpenEntry
    {
        std::string path;
        uint32_t length = 0;
    };
    std::vector<OpenEntry> FileTable() const;
    /// A state's table back (resolved again on the first read, on whatever drive is in then); the search restarts
    void RestoreFiles(const std::vector<OpenEntry>& files);

    /// region <The app's own cache (0.1.193 AppCacheFiles, ABI 1.23 cache_*)>

    /// The folder /usb/SYSTEM/CACHE/<APP>/ (the app's ELF name without ".ELF") holds files an app keeps between runs
    /// (DOOM: its WADs and settings; TSafari: pages). Names are relative to it, with sub-folders: kCacheMaxDepth parts
    /// of 1..kCacheMaxPart characters of A-Z a-z 0-9 _ - . $ (not "." or ".."), kCacheMaxName in all. A write goes to
    /// "<name>.$$$" (missing folders made) and takes the real name only at CacheClose with keep. At most kCacheMaxOpen
    /// handles; a drive change drops them. Results are zm codes (kZmOk 0, kZmError -1, kZmNotFound -3)
    static constexpr size_t kCacheMaxOpen = 4;
    static constexpr size_t kCacheMaxName = 96;
    static constexpr size_t kCacheMaxPart = 32;
    static constexpr int kCacheMaxDepth = 4;
    static constexpr const char* kCacheTempSuffix = ".$$$";
    static constexpr int kCacheOk = 0;
    static constexpr int kCacheError = -1;
    static constexpr int kCacheNotFound = -3;

    /// AppCacheFiles::validName
    static bool CacheNameValid(const std::string& name);
    /// open: `write` false reads (`size` its length), true writes anew. kCacheNotFound: no such file (read) or no
    /// drive; kCacheError: a bad name, no free handle, or the drive refused. `handle` 0..kCacheMaxOpen-1
    int CacheOpen(const std::string& app, const std::string& name, bool write, int& handle, uint32_t& size);
    /// Up to `count` bytes from `offset` (fewer only at the end of the file)
    int CacheRead(int handle, uint32_t offset, uint8_t* dst, uint32_t count, uint32_t& got);
    /// Append to a file open for writing; kCacheError when the drive is full or takes no writes
    int CacheWrite(int handle, const uint8_t* data, uint32_t count);
    /// Close; a write with `keep` replaces the real file (kCacheError when that fails), without it is deleted
    int CacheClose(int handle, bool keep);
    /// Delete a file of the app: kCacheNotFound when there is none, kCacheError when it is open
    int CacheRemove(const std::string& app, const std::string& name);
    /// The regular files of folder `dir` of the app ("" the app's folder): name, length, FAT time (date << 16 | time)
    struct CacheEntry
    {
        std::string name;
        uint32_t size = 0;
        uint32_t stamp = 0;
    };
    int CacheList(const std::string& app, const std::string& dir, std::vector<CacheEntry>& out);
    /// The app unloads: every handle closed, writes without replacing (their temporary files deleted)
    void CacheCloseAll();
    size_t CacheOpenFiles() const;

    struct CacheStats
    {
        uint64_t reads = 0;        ///< CacheRead calls that gave bytes
        uint64_t readBytes = 0;
        uint64_t writes = 0;       ///< CacheWrite calls that took bytes
        uint64_t writeBytes = 0;
        uint64_t kept = 0;         ///< writes closed with keep that took the real name
        uint64_t failures = 0;     ///< calls answered kCacheError
    };
    CacheStats GetCacheStats() const;

    /// The open handles for the firmware's state: slot, write or read, firmware path, length so far
    struct CacheOpenEntry
    {
        uint8_t slot = 0;
        bool write = false;
        std::string path;
        uint32_t size = 0;
    };
    std::vector<CacheOpenEntry> CacheTable() const;
    /// A state's handles back: reads resolve again on whatever drive is in; a write goes on only when its temporary
    /// file is there with the length the state says, else the handle refuses writes (its close then fails)
    void RestoreCache(const std::vector<CacheOpenEntry>& handles);

    /// endregion

private:
    struct Known
    {
        std::string name;
        int dir = -1;              ///< index in _dirs, -1: not on the drive
        uint32_t length = 0;
    };
    struct File
    {
        std::string path;
        uint32_t length = 0;
        uint32_t generation = 0;   ///< the mount the extents are for (0: not resolved)
        std::vector<FatChainExtent> extents;
    };

    bool PrepareSearchLocked(const std::string& upperApp);
    void ResetSearchLocked();
    void ListDirsLocked();
    /// A regular file at a firmware path ("/usb/..."), its length
    bool FileSizeLocked(const std::string& path, uint32_t& length);
    bool ResolveLocked(File& file);
    /// Up to `count` bytes of a resolved file from `offset` (clamped to its length) through its extents
    bool ReadLocked(File& file, uint32_t offset, uint8_t* dst, uint32_t count, uint32_t& got);
    void Log(const std::string& line);

    struct CacheHandle
    {
        bool used = false;
        bool write = false;
        bool broken = false;       ///< a write whose temporary file did not come back with a restored state
        File file;                 ///< the real path and its length (a write: bytes written so far)
    };
    /// usable(): false without a drive
    bool CacheUsableLocked() const { return _ready && _device != nullptr; }
    /// The firmware path of `name` of `app`; empty for a bad app or name
    static std::string CachePath(const std::string& app, const std::string& name);
    /// The reader again over what FatFs changed (it keeps a window of the FAT and directories)
    void ReopenReaderLocked();
    void CacheDropLocked(CacheHandle& handle, bool keep, int& result);

    CacheHandle _cache[kCacheMaxOpen];
    CacheStats _cacheStats;

    mutable std::mutex _lock;
    IBlockDevice* _device = nullptr;
    std::unique_ptr<FatVolumeReader> _reader;
    uint32_t _generation = 0;      ///< mounts so far; the current one while Ready
    bool _ready = false;
    std::function<void(const std::string&)> _log;

    // The search (AppDataFiles: searchApp_, dirs_, home_, known_)
    bool _searching = false;
    uint32_t _searchVolume = 0;
    std::string _searchApp;
    std::vector<std::string> _dirs;  ///< [0]: the app's folder
    bool _dirsListed = false;
    int _home = -1;
    std::vector<Known> _known;

    std::vector<File> _files;
    Stats _stats;
};
