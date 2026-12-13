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
    void Log(const std::string& line);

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
