// The VDAC4 ESP's USB drive (firmware 0.1.175 AppDataFiles::findOnDrive and drive reads): where the data files of
// an app are found on a FAT volume and what a read gives. Volumes are host folders laid out by FatSynthVolume.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "_helpers/fatsourceimage.h"
#include "_helpers/scratchfolder.h"
#include "emulator/platforms/tsconf/vdac4/vdac4usbdrive.h"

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
