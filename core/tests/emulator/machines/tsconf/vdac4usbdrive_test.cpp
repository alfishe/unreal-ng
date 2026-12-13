// The VDAC4 ESP's USB drive (firmware 0.1.175 AppDataFiles::findOnDrive and drive reads): where the data files of
// an app are found on a FAT volume and what a read gives. Volumes are host folders laid out by FatSynthVolume.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "_helpers/fatsourceimage.h"
#include "_helpers/scratchfolder.h"
#include "emulator/platforms/tsconf/vdac4/vdac4usbdrive.h"
#include "unrealdisk/fatfs.h"

namespace
{

std::string Pattern(size_t size, uint8_t seed)
{
    std::string bytes(size, '\0');
    for (size_t i = 0; i < size; ++i)
        bytes[i] = static_cast<char>(static_cast<uint8_t>(i * 7 + seed + (i >> 9)));
    return bytes;
}

class Vdac4UsbDrive_Test : public ::testing::Test
{
protected:
    void Mount(const ScratchFolder& folder)
    {
        _image = FolderToFatDisk(folder.Path(), FatType::Fat16);
        ASSERT_TRUE(_image.ok()) << _image.error;
        _drive.SetLog([this](const std::string& line) { _log += line + "\n"; });
        _drive.Attach(_image.disk.get());
        ASSERT_TRUE(_drive.Ready());
    }

    std::string Find(const std::string& app, const std::string& name, uint32_t* length = nullptr,
                     bool* fresh = nullptr)
    {
        std::string path;
        uint32_t bytes = 0;
        bool searched = false;
        const bool found = _drive.Find(app, name, path, bytes, searched);
        if (length != nullptr)
            *length = bytes;
        if (fresh != nullptr)
            *fresh = searched;
        return found ? path : std::string();
    }

    FatSourceImage _image;
    Vdac4UsbDrive _drive;
    std::string _log;
};

}  // namespace

/// The app's own folder goes first, whatever else holds the same name
TEST_F(Vdac4UsbDrive_Test, AppFolderGoesFirst)
{
    ScratchFolder folder("vdac4usb-appfirst");
    folder.File("SYSTEM/CACHE/A/PAK0.PAK", "other");
    folder.File("SYSTEM/CACHE/Q2/PAK0.PAK", "mine!!");
    Mount(folder);
    uint32_t length = 0;
    EXPECT_EQ(Find("q2", "pak0.pak", &length), "/usb/SYSTEM/CACHE/Q2/PAK0.PAK");
    EXPECT_EQ(length, 6u);
    EXPECT_NE(_log.find("data files of Q2: USB drive folder /usb/SYSTEM/CACHE/Q2"), std::string::npos) << _log;
}

/// Elsewhere: the root itself and every folder under it, paths case-insensitively with a folder right after its
/// parent (A, A/SUB, A B, b); the first folder found is the app's home for its other files
TEST_F(Vdac4UsbDrive_Test, NestedFoldersInFolderOrderThenHomeOnly)
{
    ScratchFolder folder("vdac4usb-order");
    folder.File("SYSTEM/CACHE/b/PAK0.PAK", "b");
    folder.File("SYSTEM/CACHE/A B/PAK0.PAK", "ab");
    folder.File("SYSTEM/CACHE/A/SUB/PAK0.PAK", "asub");
    folder.File("SYSTEM/CACHE/b/PAK1.PAK", "b1");
    Mount(folder);
    EXPECT_EQ(Find("Q2", "PAK0.PAK"), "/usb/SYSTEM/CACHE/A/SUB/PAK0.PAK");
    EXPECT_EQ(Find("Q2", "PAK1.PAK"), "") << "only the home folder is searched (demo and full PAKs must not mix)";

    // A file in the root itself is found too
    ScratchFolder root("vdac4usb-root");
    root.File("SYSTEM/CACHE/PAK0.PAK", "root");
    root.File("SYSTEM/CACHE/Z/PAK0.PAK", "z");
    Mount(root);
    EXPECT_EQ(Find("Q2", "PAK0.PAK"), "/usb/SYSTEM/CACHE/PAK0.PAK");
}

/// Folders kMaxScanDepth below the root are searched, their subfolders not; outside /SYSTEM/CACHE nothing
TEST_F(Vdac4UsbDrive_Test, DepthAndRootBound)
{
    ScratchFolder folder("vdac4usb-depth");
    folder.File("SYSTEM/CACHE/1/2/3/4/5/6/7/8/9/PAK0.PAK", "deep");
    folder.File("SYSTEM/CACHE/1/2/3/4/5/6/7/8/PAK1.PAK", "ok");
    folder.File("GAMES/QUAKE2/PAK2.PAK", "outside");
    Mount(folder);
    EXPECT_EQ(Find("Q2", "PAK0.PAK"), "");
    _drive.ResetSearch();
    EXPECT_EQ(Find("Q2", "PAK1.PAK"), "/usb/SYSTEM/CACHE/1/2/3/4/5/6/7/8/PAK1.PAK");
    EXPECT_EQ(Find("Q2", "PAK2.PAK"), "");
}

/// Found and missing names are remembered until the drive changes or the app unloads
TEST_F(Vdac4UsbDrive_Test, ResultsAreRememberedUntilTheDriveChanges)
{
    ScratchFolder folder("vdac4usb-known");
    folder.File("SYSTEM/CACHE/Q2/PAK0.PAK", "x");
    Mount(folder);
    bool fresh = false;
    EXPECT_EQ(Find("Q2", "PAK3.PAK", nullptr, &fresh), "");
    EXPECT_TRUE(fresh);
    EXPECT_EQ(Find("Q2", "PAK3.PAK", nullptr, &fresh), "");
    EXPECT_FALSE(fresh) << "Quake II asks for pak3..pak9 on every file: no walk each time";
    EXPECT_EQ(_drive.GetStats().searches, 1u);

    folder.File("SYSTEM/CACHE/Q2/PAK3.PAK", "new");
    Mount(folder);  // another drive: forgotten
    EXPECT_EQ(Find("Q2", "PAK3.PAK", nullptr, &fresh), "/usb/SYSTEM/CACHE/Q2/PAK3.PAK");
    EXPECT_TRUE(fresh);
    EXPECT_EQ(Find("Q2", "PAK3.PAK", nullptr, &fresh), "/usb/SYSTEM/CACHE/Q2/PAK3.PAK");
    EXPECT_FALSE(fresh);
    _drive.CloseAll();
    EXPECT_EQ(Find("Q2", "PAK3.PAK", nullptr, &fresh), "/usb/SYSTEM/CACHE/Q2/PAK3.PAK");
    EXPECT_TRUE(fresh);
    EXPECT_EQ(Find("Q2", "WRITING.TMP"), "");
    EXPECT_EQ(Find("TOOLONGAPP", "PAK0.PAK"), "");
}

/// Reads give the file's bytes at any offset (sector-crossing, unaligned, the tail), nothing past the end; a drive
/// taken out fails them, the same file on another drive reads on
TEST_F(Vdac4UsbDrive_Test, ReadsGiveTheFileBytes)
{
    ScratchFolder folder("vdac4usb-read");
    const std::string data = Pattern(70'001, 3);
    folder.File("SYSTEM/CACHE/Q2/PAK0.PAK", data);
    Mount(folder);
    uint32_t length = 0;
    const std::string path = Find("Q2", "PAK0.PAK", &length);
    ASSERT_EQ(length, data.size());
    const int file = _drive.OpenFile(path, length);
    ASSERT_GE(file, 0);
    EXPECT_EQ(_drive.OpenFile(path, length), file) << "the same path, the same number";

    struct Case
    {
        uint32_t offset, count;
    };
    for (const Case c : {Case{0, 12}, Case{0, 512}, Case{500, 40}, Case{511, 1027}, Case{4096, 32768},
                         Case{69'990, 11}, Case{1, 70'000}})
    {
        std::vector<uint8_t> out(c.count, 0xEE);
        uint32_t got = 0;
        ASSERT_TRUE(_drive.Read(file, c.offset, out.data(), c.count, got)) << c.offset;
        ASSERT_EQ(got, c.count) << c.offset;
        EXPECT_EQ(std::string(out.begin(), out.end()), data.substr(c.offset, c.count)) << c.offset;
    }
    std::vector<uint8_t> out(64);
    uint32_t got = 7;
    EXPECT_TRUE(_drive.Read(file, 69'995, out.data(), 64, got));
    EXPECT_EQ(got, 6u) << "cut at the end";
    EXPECT_TRUE(_drive.Read(file, 70'001, out.data(), 64, got));
    EXPECT_EQ(got, 0u);

    _drive.Attach(nullptr);
    EXPECT_FALSE(_drive.Ready());
    EXPECT_EQ(_drive.Generation(), 0u);
    EXPECT_FALSE(_drive.Read(file, 0, out.data(), 64, got));
    Mount(folder);
    EXPECT_TRUE(_drive.Read(file, 100, out.data(), 64, got));
    EXPECT_EQ(std::string(out.begin(), out.begin() + 64), data.substr(100, 64));
    EXPECT_FALSE(_drive.Read(file + 1, 0, out.data(), 64, got)) << "no such file";

    // The open files go into a state and come back
    const std::vector<Vdac4UsbDrive::OpenEntry> table = _drive.FileTable();
    ASSERT_EQ(table.size(), 1u);
    Vdac4UsbDrive other;
    other.RestoreFiles(table);
    other.Attach(_image.disk.get());
    EXPECT_TRUE(other.Read(file, 4000, out.data(), 64, got));
    EXPECT_EQ(std::string(out.begin(), out.begin() + 64), data.substr(4000, 64));
}

/// A device with no FAT volume (exFAT, NTFS, blank) is not mounted: nothing is found
TEST_F(Vdac4UsbDrive_Test, NoFatVolumeIsNoDrive)
{
    SparseDisk blank(65536);
    _drive.Attach(&blank);
    EXPECT_FALSE(_drive.Ready());
    EXPECT_EQ(Find("Q2", "PAK0.PAK"), "");
}

/// /usb/ELF (0.1.146 ResourceDiskCache): a module written there reads back; a copy is fresh only with the same length
/// and a time not older than the card's; a new copy replaces it; the data files are still found after the writes
TEST_F(Vdac4UsbDrive_Test, ElfFolderWriteReadFreshRemove)
{
    ScratchFolder folder("vdac4usb-elf");
    folder.File("SYSTEM/CACHE/HMM2/HMM2.DAT", "data");
    _image = FolderToFatDisk(folder.Path(), FatType::Fat16, CodePage::Cp866, true, 512 * 1024);
    ASSERT_TRUE(_image.ok()) << _image.error;
    _drive.Attach(_image.disk.get());
    ASSERT_TRUE(_drive.Ready());

    const std::string first = Pattern(70'001, 5);
    const uint32_t stamp = 0x5B8C6A00;  // 2025-12-12 13:16:00
    EXPECT_FALSE(_drive.ElfFresh("HMM2.ELF", 70'001, stamp)) << "nothing there yet";
    ASSERT_TRUE(_drive.ElfWrite("HMM2.ELF", reinterpret_cast<const uint8_t*>(first.data()), 70'001, stamp, 0));
    EXPECT_TRUE(_drive.ElfFresh("HMM2.ELF", 70'001, stamp));
    EXPECT_TRUE(_drive.ElfFresh("HMM2.ELF", 70'001, stamp - 1)) << "the card's file is older";
    EXPECT_FALSE(_drive.ElfFresh("HMM2.ELF", 70'001, stamp + 1)) << "the card's file is newer";
    EXPECT_FALSE(_drive.ElfFresh("HMM2.ELF", 70'000, stamp)) << "another length";
    std::vector<uint8_t> out;
    ASSERT_TRUE(_drive.ElfRead("HMM2.ELF", out, 70'001));
    EXPECT_EQ(std::string(out.begin(), out.end()), first);
    EXPECT_FALSE(_drive.ElfRead("HMM2.ELF", out, 70'000));

    // A new copy replaces the old one; no temporary file is left
    const std::string second = Pattern(1'000, 9);
    ASSERT_TRUE(_drive.ElfWrite("HMM2.ELF", reinterpret_cast<const uint8_t*>(second.data()), 1'000, stamp + 2, 0));
    ASSERT_TRUE(_drive.ElfRead("HMM2.ELF", out, 1'000));
    EXPECT_EQ(std::string(out.begin(), out.end()), second);
    unrealdisk::FatFs fs(*_image.disk);
    ASSERT_TRUE(fs.Open());
    unrealdisk::FatNode node;
    EXPECT_FALSE(fs.Resolve("/ELF/WRITING.TMP", node));
    ASSERT_TRUE(fs.Resolve("/ELF/HMM2.ELF", node));
    EXPECT_EQ((static_cast<uint32_t>(node.date) << 16) | node.time, stamp + 2) << "the card file's time";

    EXPECT_EQ(Find("HMM2", "HMM2.DAT"), "/usb/SYSTEM/CACHE/HMM2/HMM2.DAT");
    _drive.ElfRemove("HMM2.ELF");
    EXPECT_FALSE(_drive.ElfRead("HMM2.ELF", out, 1'000));

    // A drive out takes nothing
    _drive.Attach(nullptr);
    EXPECT_FALSE(_drive.ElfWrite("A.ELF", reinterpret_cast<const uint8_t*>(second.data()), 1'000, stamp, 0));
}
