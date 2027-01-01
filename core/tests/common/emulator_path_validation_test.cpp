#include <_helpers/emulatortesthelper.h>
#include <_helpers/testpathhelper.h>
#include <common/filehelper.h>
#include <emulator/emulator.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

/**
 * Tests for Emulator::LoadTape() and Emulator::LoadDisk() path validation
 */
class EmulatorPathValidationTest : public ::testing::Test
{
protected:
    std::shared_ptr<Emulator> emulator;
    Emulator* machine = nullptr;  // an initialized Pentagon: tapes go into its tape slot
    std::string testTapeFile;
    std::string testDiskFile;
    std::string invalidFile;

    void SetUp() override
    {
        // Create emulator instance with required logger level
        emulator = std::make_shared<Emulator>(LoggerLevel::LogError);

        // Use real test files from testdata folder with proper root path
        testTapeFile = TestPathHelper::GetTestDataPath("loaders/tap/AYtest_v0.2.tap");
        testDiskFile = TestPathHelper::GetTestDataPath("loaders/trd/EyeAche.trd");
        invalidFile = "/tmp/nonexistent.tap";
    }

    void TearDown() override
    {
        if (machine)
            EmulatorTestHelper::CleanupEmulator(machine);
    }

    Emulator& Machine()
    {
        if (!machine)
            machine = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
        return *machine;
    }
};

/// region <Tape Loading Tests>

TEST_F(EmulatorPathValidationTest, LoadTape_ValidFile_ReturnsTrue)
{
    // Given: a valid tape file exists
    ASSERT_TRUE(FileHelper::FileExists(testTapeFile));

    // When: loading the tape
    bool result = Machine().LoadTape(testTapeFile);

    // Then: operation succeeds
    EXPECT_TRUE(result);
}

TEST_F(EmulatorPathValidationTest, LoadTape_NonexistentFile_ReturnsFalse)
{
    // Given: a file that doesn't exist
    ASSERT_FALSE(FileHelper::FileExists(invalidFile));

    // When: attempting to load
    std::string reason;
    bool result = Machine().LoadTape(invalidFile, &reason);

    // Then: operation fails, and says why
    EXPECT_FALSE(result);
    EXPECT_NE(reason.find("file not found"), std::string::npos) << reason;
}

TEST_F(EmulatorPathValidationTest, LoadTape_InvalidExtension_ReturnsFalse)
{
    // Given: a file with wrong extension (.wav instead of .tap/.tzx)
    std::string wrongExt = TestPathHelper::GetUniqueTestScratchPath("test.wav");
    std::ofstream out(wrongExt, std::ios::binary);
    out << "AUDIO DATA";
    out.close();

    // When: attempting to load
    bool result = Machine().LoadTape(wrongExt);

    // Then: operation fails
    EXPECT_FALSE(result);

    // Cleanup
    std::remove(wrongExt.c_str());
}

TEST_F(EmulatorPathValidationTest, LoadTape_TZXFormat_ReturnsTrue)
{
    // Given: a valid .tzx file
    const std::string tzxFile = TestPathHelper::GetTestDataPath("loaders/tzx/bb-redux.tzx");
    ASSERT_TRUE(FileHelper::FileExists(tzxFile));

    // When / Then: it loads
    EXPECT_TRUE(Machine().LoadTape(tzxFile));
}

TEST_F(EmulatorPathValidationTest, LoadTape_NotATape_ReturnsFalse)
{
    // Given: a .tzx name on something no tape loader reads
    std::string tzxFile = TestPathHelper::GetUniqueTestScratchPath("test.tzx");
    std::ofstream out(tzxFile, std::ios::binary);
    out << "TZX DATA";
    out.close();

    // When / Then: the content decides, and the reason says so
    std::string reason;
    EXPECT_FALSE(Machine().LoadTape(tzxFile, &reason));
    EXPECT_FALSE(reason.empty());

    std::remove(tzxFile.c_str());
}

TEST_F(EmulatorPathValidationTest, LoadTape_WithoutAMachine_ReturnsFalse)
{
    // An emulator that was never initialized has no tape deck
    std::string reason;
    EXPECT_FALSE(emulator->LoadTape(testTapeFile, &reason));
    EXPECT_NE(reason.find("tape deck"), std::string::npos) << reason;
}

TEST_F(EmulatorPathValidationTest, LoadTape_RelativePath_ResolvesAndLoads)
{
    // Given: the test tape named relative to the working directory
    const std::filesystem::path relativePath =
        std::filesystem::path(testTapeFile).lexically_relative(std::filesystem::current_path());
    ASSERT_FALSE(relativePath.empty()) << "No relative path from " << std::filesystem::current_path() << " to "
                                       << testTapeFile;
    ASSERT_TRUE(relativePath.is_relative()) << relativePath;

    // When: loading it by the relative path
    std::string reason;
    const bool result = Machine().LoadTape(relativePath.string(), &reason);

    // Then: the path is resolved against the working directory and the tape loads
    EXPECT_TRUE(result) << relativePath << ": " << reason;
}

/// endregion </Tape Loading Tests>

/// region <Disk Loading Tests>

TEST_F(EmulatorPathValidationTest, LoadDisk_ValidTRDFile_Succeeds)
{
    // Given: a valid .trd disk image
    const std::string file = testDiskFile;
    ASSERT_TRUE(FileHelper::FileExists(file)) << file;

    // When: loading it into drive A of a Pentagon
    std::string reason;
    const bool result = Machine().LoadDisk(file, 0, &reason);

    // Then: the disk is in
    EXPECT_TRUE(result) << file << ": " << reason;
}

TEST_F(EmulatorPathValidationTest, LoadDisk_NonexistentFile_ReturnsFalse)
{
    // Given: a file that doesn't exist
    std::string nonexistent = "/tmp/nonexistent_disk.trd";
    ASSERT_FALSE(FileHelper::FileExists(nonexistent));

    // When: attempting to load it into a Pentagon's drive A
    std::string reason;
    bool result = Machine().LoadDisk(nonexistent, 0, &reason);

    // Then: operation fails, and says why
    EXPECT_FALSE(result);
    EXPECT_NE(reason.find("file not found"), std::string::npos) << reason;
}

TEST_F(EmulatorPathValidationTest, LoadDisk_InvalidExtension_ReturnsFalse)
{
    // Given: a file with wrong extension (.iso instead of .trd/.scl)
    std::string wrongExt = TestPathHelper::GetUniqueTestScratchPath("test.iso");
    std::ofstream out(wrongExt, std::ios::binary);
    out << "ISO DATA";
    out.close();

    // When: attempting to load it into a Pentagon's drive A
    std::string reason;
    bool result = Machine().LoadDisk(wrongExt, 0, &reason);

    // Then: operation fails at the image, not before it (the drive is there, the file exists)
    EXPECT_FALSE(result);
    EXPECT_FALSE(reason.empty());
    EXPECT_EQ(reason.find("is not present"), std::string::npos) << reason;
    EXPECT_EQ(reason.find("file not found"), std::string::npos) << reason;

    // Cleanup
    std::remove(wrongExt.c_str());
}

TEST_F(EmulatorPathValidationTest, LoadDisk_SCLFormat_Succeeds)
{
    // Given: a valid .scl disk image
    const std::string file = TestPathHelper::GetTestDataPath("loaders/scl/eyeache2.scl");
    ASSERT_TRUE(FileHelper::FileExists(file)) << file;

    // When: loading it into drive A of a Pentagon
    std::string reason;
    const bool result = Machine().LoadDisk(file, 0, &reason);

    // Then: the disk is in
    EXPECT_TRUE(result) << file << ": " << reason;
}

TEST_F(EmulatorPathValidationTest, LoadDisk_FDIFormat_Accepted)
{
    // Given: a valid .fdi disk image
    const std::string file = TestPathHelper::GetTestDataPath("loaders/fdi/VORON1.FDI");
    ASSERT_TRUE(FileHelper::FileExists(file)) << file;

    // When: loading it into drive A of a Pentagon
    std::string reason;
    const bool result = Machine().LoadDisk(file, 0, &reason);

    // Then: the disk is in
    EXPECT_TRUE(result) << file << ": " << reason;
}

TEST_F(EmulatorPathValidationTest, LoadDisk_UDIFormat_Accepted)
{
    // Given: a valid .udi disk image
    const std::string file = TestPathHelper::GetTestDataPath("loaders/udi/VORON1.UDI");
    ASSERT_TRUE(FileHelper::FileExists(file)) << file;

    // When: loading it into drive A of a Pentagon
    std::string reason;
    const bool result = Machine().LoadDisk(file, 0, &reason);

    // Then: the disk is in
    EXPECT_TRUE(result) << file << ": " << reason;
}

/// endregion </Disk Loading Tests>

/// region <Path Resolution Tests>

TEST_F(EmulatorPathValidationTest, PathResolution_AbsolutePath_Used)
{
    // Given: an absolute path
    std::string absPath = testTapeFile;

    // When: loading tape
    bool result = Machine().LoadTape(absPath);

    // Then: succeeds
    EXPECT_TRUE(result);
}

// "~/" expansion: FileHelper_Test (filehelper_test.cpp)

/// endregion </Path Resolution Tests>
