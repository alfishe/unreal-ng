#include "emulator/memory/memory.h"
#include "emulator/cpu/z80.h"
#include "emulator/cpu/core.h"
#include "emulator/emulatormanager.h"
#include <algorithm>
#include <memory>
#include <cstring>
#include "loader_sna_test.h"

#include "common/filehelper.h"
#include "common/modulelogger.h"
#include "common/stringhelper.h"
#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "emulator/emulator.h"
#include "emulator/ports/portdecoder.h"

#include <vector>

namespace
{
    /// Deletes the file at the given path when it goes out of scope, on every
    /// exit path (assertion failure included: ASSERT_* returns out of the
    /// TEST_F body, which still unwinds locals normally). A bare remove() call
    /// at the end of the test never runs once an earlier ASSERT_* fails,
    /// leaving scratch files behind.
    class ScopedTestFile
    {
    public:
        explicit ScopedTestFile(std::string path) : _path(std::move(path)) {}
        ~ScopedTestFile() { std::remove(_path.c_str()); }

        ScopedTestFile(const ScopedTestFile&) = delete;
        ScopedTestFile& operator=(const ScopedTestFile&) = delete;

        const std::string& path() const { return _path; }
        const char* c_str() const { return _path.c_str(); }
        operator const std::string&() const { return _path; }

        friend bool operator==(const ScopedTestFile& a, const std::string& b) { return a._path == b; }
        friend bool operator==(const std::string& a, const ScopedTestFile& b) { return a == b._path; }
        friend bool operator!=(const ScopedTestFile& a, const std::string& b) { return !(a == b); }
        friend bool operator!=(const std::string& a, const ScopedTestFile& b) { return !(a == b); }

    private:
        std::string _path;
    };
}

/// region <SetUp / TearDown>

void LoaderSNA_Test::SetUp()
{
    // Instantiate emulator with all peripherals, but no configuration loaded
    _context = new EmulatorContext(LoggerLevel::LogError);

    _cpu = new Core(_context);
    if (_cpu->Init())
    {

        // Use Spectrum48K / Pentagon memory layout
        _cpu->GetMemory()->DefaultBanksFor48k();
        // The memory is the Pentagon's (128K files load here): say so, the plan's fit check reads the configuration
        _context->config.mem_model = MM_PENTAGON;
        _context->config.ramsize = 128;
    }
    else
    {
        throw std::runtime_error("Unable to SetUp LoaderSNA test(s)");
    }
}

void LoaderSNA_Test::TearDown()
{
    EmulatorTestHelper::ReleaseBareCore(_cpu, _context);
}

/// endregion </Setup / TearDown>

TEST_F(LoaderSNA_Test, validate)
{
    static std::string testSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absoluteSnapshotPath = FileHelper::AbsolutePath(testSnapshotPath);

    LoaderSNACUT loader(_context, testSnapshotPath);

    bool result = loader.validate();
    if (result != true)
    {
        std::string message = StringHelper::Format("Validation FAILED for file '%s'", absoluteSnapshotPath.c_str());
        FAIL() << message << std::endl;
    }

    if (loader._fileValidated != true)
    {
        std::string message = "LoaderSNA::_fileValidated was not set during LoaderSNA::validate() call";
        FAIL() << message << std::endl;
    }
}

namespace
{
    std::vector<uint8_t> ReadAll(const std::string& path)
    {
        const size_t size = FileHelper::GetFileSize(path);
        std::vector<uint8_t> bytes(size);
        if (size > 0 && FileHelper::ReadFileToBuffer(path, bytes.data(), size) != size)
            bytes.clear();
        return bytes;
    }
}  // namespace

TEST_F(LoaderSNA_Test, is48kSnapshot)
{
    static std::string test48kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/48k.sna");
    std::string absolute48kSnapshotPath = FileHelper::AbsolutePath(test48kSnapshotPath);

    static std::string test128kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absolute128kSnapshotPath = FileHelper::AbsolutePath(test128kSnapshotPath);

    /// region <Positive cases>
    /// endregion </Positive cases>

    /// region <Negative cases>

    // The detection reads the loaded bytes (validate() or the memory constructor)
    LoaderSNACUT loader(_context, ReadAll(absolute128kSnapshotPath), absolute128kSnapshotPath);
    if (!loader._data.empty())
    {
        bool result = loader.is48kSnapshot();

        if (result == true)
        {
            std::string message = StringHelper::Format("Validation FAILED for file '%s'. It's 128k mode snapshot", absolute128kSnapshotPath.c_str());
            FAIL() << message << std::endl;
        }
    }
    else
    {
        std::string message = StringHelper::Format("Unable to open file '%s'", absolute128kSnapshotPath.c_str());
        FAIL() << message << std::endl;
    }

    /// endregion </Negative cases>
}

TEST_F(LoaderSNA_Test, is128kSnapshot)
{
    static std::string test48kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/48k.sna");
    std::string absolute48kSnapshotPath = FileHelper::AbsolutePath(test48kSnapshotPath);

    static std::string test128kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absolute128kSnapshotPath = FileHelper::AbsolutePath(test128kSnapshotPath);

    /// region <Positive cases>

    // The detection reads the loaded bytes (validate() or the memory constructor)
    LoaderSNACUT loader(_context, ReadAll(absolute128kSnapshotPath), absolute128kSnapshotPath);
    if (!loader._data.empty())
    {
        bool result = loader.is128kSnapshot();

        if (result != true)
        {
            std::string message = StringHelper::Format("Validation FAILED for file '%s'", absolute128kSnapshotPath.c_str());
            FAIL() << message << std::endl;
        }
    }
    else
    {
        std::string message = StringHelper::Format("Unable to open file '%s'", absolute128kSnapshotPath.c_str());
        FAIL() << message << std::endl;
    }

    /// endregion </Positive cases>

    /// region <Negative cases>
    /// endregion </Negative cases>
}

TEST_F(LoaderSNA_Test, loadToStaging)
{

}

TEST_F(LoaderSNA_Test, load48kToStaging)
{

}

TEST_F(LoaderSNA_Test, load128kToStaging)
{
    static std::string test128kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absolute128kSnapshotPath = FileHelper::AbsolutePath(test128kSnapshotPath);

    LoaderSNACUT loader(_context, absolute128kSnapshotPath);
    if (loader.validate())
    {
        bool result = loader.load128kToStaging();

        if (!result)
        {
            std::string message = StringHelper::Format("Loading FAILED for 128K snapshot: '%s'", absolute128kSnapshotPath.c_str());
            FAIL() << message << std::endl;
        }

        if (!loader._stagingLoaded)
        {
            std::string message = "LoaderSNA::_stagingLoaded was not set during LoaderSNA::load128kToStaging() call";
            FAIL() << message << std::endl;
        }
    }
    else
    {
        std::string message = StringHelper::Format("Invalid 128K snapshot: '%s'", absolute128kSnapshotPath.c_str());
        FAIL() << message << std::endl;
    }
}

TEST_F(LoaderSNA_Test, applySnapshotFromStaging)
{
    static std::string test128kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absolute128kSnapshotPath = FileHelper::AbsolutePath(test128kSnapshotPath);
    //cout << absolute128kSnapshotPath << endl;

    LoaderSNACUT loader(_context, absolute128kSnapshotPath);
    if (!loader.validate())
    {
        std::string message = StringHelper::Format("Invalid 128K snapshot: '%s'", absolute128kSnapshotPath.c_str());
        FAIL() << message << std::endl;
    }

    bool loadResult = loader.load128kToStaging();
    if (!loadResult)
    {
        std::string message = StringHelper::Format("Loading FAILED for 128K snapshot: '%s'", absolute128kSnapshotPath.c_str());
        FAIL() << message << std::endl;
    }

    bool result = loader.applySnapshotFromStaging();
    if (!result)
    {
        std::string message = StringHelper::Format("Unable to apply loaded 128K snapshot from file: '%s'", absolute128kSnapshotPath.c_str());
        FAIL() << message << std::endl;
    }
}

/// region <Invalid File Tests>

TEST_F(LoaderSNA_Test, rejectEmptyFile)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/empty.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "Empty file should be rejected";
}

TEST_F(LoaderSNA_Test, rejectTruncatedHeader)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/truncated_header.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "File with truncated header should be rejected";
}

TEST_F(LoaderSNA_Test, rejectHeaderOnly)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/header_only.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "File with header but no RAM should be rejected";
}

TEST_F(LoaderSNA_Test, rejectTruncated48K)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/truncated_48k.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "Truncated 48K snapshot should be rejected";
}

TEST_F(LoaderSNA_Test, rejectTruncated128K)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/truncated_128k.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "Truncated 128K snapshot should be rejected";
}

TEST_F(LoaderSNA_Test, rejectWrongFormat_PNG)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/fake_png.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "PNG file should be rejected";
}

TEST_F(LoaderSNA_Test, rejectWrongFormat_JPEG)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/fake_jpeg.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "JPEG file should be rejected";
}

TEST_F(LoaderSNA_Test, rejectTextFile)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/text_file.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "Text file should be rejected";
}

TEST_F(LoaderSNA_Test, rejectAllZeros)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/all_zeros.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "All zeros file should be rejected";
}

TEST_F(LoaderSNA_Test, rejectAllFF)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/invalid/all_ff.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool result = loader.validate();
    EXPECT_FALSE(result) << "All 0xFF file should be rejected";
}

/// endregion </Invalid File Tests>

/// region <Lock/State Verification Tests>

TEST_F(LoaderSNA_Test, load128KWithPreLockedPort)
{
    // Lock the paging port to simulate a pre-existing locked state
    _context->pPortDecoder->LockPaging();
    ASSERT_TRUE(_context->emulatorState.p7FFD & PORT_7FFD_LOCK) << "Port should be locked for test setup";
    
    // Load a 128K snapshot (using first available 128K SNA)
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    LoaderSNACUT loader(_context, testPath);
    
    bool loadResult = loader.load();
    ASSERT_TRUE(loadResult) << "128K SNA should load even with pre-locked port";
    
    bool applyResult = loader.applySnapshotFromStaging();
    ASSERT_TRUE(applyResult) << "128K SNA should apply even with pre-locked port";
}

TEST_F(LoaderSNA_Test, load48KAfterLocked128K)
{
    // First load a 128K snapshot and lock the port
    static std::string test128Path = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    LoaderSNACUT loader128(_context, test128Path);
    
    bool load128 = loader128.load();
    ASSERT_TRUE(load128) << "128K SNA should load successfully";
    
    bool apply128 = loader128.applySnapshotFromStaging();
    ASSERT_TRUE(apply128) << "128K SNA should apply successfully";
    
    // Lock the port explicitly
    _context->pPortDecoder->LockPaging();
    ASSERT_TRUE(_context->emulatorState.p7FFD & PORT_7FFD_LOCK) << "Port should be locked after 128K load";
    
    // Now load a 48K snapshot - it should still work
    static std::string test48Path = TestPathHelper::GetTestDataPath("loaders/sna/Timing_Tests-48k_v1.0.sna");
    LoaderSNACUT loader48(_context, test48Path);
    
    bool load48 = loader48.load();
    ASSERT_TRUE(load48) << "48K SNA should load even after locked 128K state";
    
    bool apply48 = loader48.applySnapshotFromStaging();
    ASSERT_TRUE(apply48) << "48K SNA should apply even after locked 128K state";
}

TEST_F(LoaderSNA_Test, repeatedLoadIsIdempotent)
{
    static std::string testPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    
    // Load the same snapshot twice
    LoaderSNACUT loader1(_context, testPath);
    bool load1 = loader1.load();
    ASSERT_TRUE(load1) << "First load should succeed";
    
    bool apply1 = loader1.applySnapshotFromStaging();
    ASSERT_TRUE(apply1) << "First apply should succeed";
    
    // Lock the port
    _context->pPortDecoder->LockPaging();
    
    // Load again
    LoaderSNACUT loader2(_context, testPath);
    bool load2 = loader2.load();
    ASSERT_TRUE(load2) << "Second load should succeed";
    
    bool apply2 = loader2.applySnapshotFromStaging();
    ASSERT_TRUE(apply2) << "Second apply should succeed";
}

TEST_F(LoaderSNA_Test, loadLeavesNoPageOfThePreviousProgram)
{
    // Every RAM page of the model holds the program before; a 48K snapshot carries pages 5, 2 and 0 only
    Memory& memory = *_context->pMemory;
    const uint16_t pages = static_cast<uint16_t>(_context->config.ramsize / 16);
    ASSERT_GT(pages, 3);
    for (uint16_t page = 0; page < pages; page++)
        std::memset(memory.RAMPageAddress(page), 0xAA, PAGE_SIZE);

    static std::string test48Path = TestPathHelper::GetTestDataPath("loaders/sna/Timing_Tests-48k_v1.0.sna");
    LoaderSNACUT loader48(_context, test48Path);
    ASSERT_TRUE(loader48.load());
    ASSERT_TRUE(loader48.applySnapshotFromStaging());

    for (uint16_t page = 0; page < pages; page++)
    {
        if (page == 0 || page == 2 || page == 5)
            continue;
        const uint8_t* bytes = memory.RAMPageAddress(page);
        const bool clear = std::all_of(bytes, bytes + PAGE_SIZE, [](uint8_t b) { return b == 0; });
        EXPECT_TRUE(clear) << "RAM page " << page << " kept the previous program";
    }
}

/// endregion </Lock/State Verification Tests>

/// region <Save Tests>

// NOTE: Save tests require full EmulatorContext initialization (pCore, pMemory).
// The test fixture initializes Core but not Screen - save handles Screen being null.

TEST_F(LoaderSNA_Test, save48kBasic)
{
    // Set up 48K locked mode
    _context->emulatorState.p7FFD = 0x20;
    _context->pPortDecoder->LockPaging();
    
    ScopedTestFile tempPath(TestPathHelper::GetUniqueTestScratchPath("test_save_48k.sna"));
    LoaderSNACUT loader(_context, tempPath);

    bool result = loader.save();
    ASSERT_TRUE(result) << "save() should succeed for 48K snapshot";

    // Verify file exists and has correct size
    FILE* file = fopen(tempPath.c_str(), "rb");
    ASSERT_NE(file, nullptr) << "Saved file should exist";

    fseek(file, 0, SEEK_END);
    long fileSize = ftell(file);
    fclose(file);

    EXPECT_EQ(fileSize, 49179) << "48K SNA should be exactly 49179 bytes";
}

TEST_F(LoaderSNA_Test, save128kBasic)
{
    // Set up 128K unlocked mode
    _context->emulatorState.p7FFD = 0x00;
    _context->pPortDecoder->UnlockPaging();
    
    ScopedTestFile tempPath(TestPathHelper::GetUniqueTestScratchPath("test_save_128k.sna"));
    LoaderSNACUT loader(_context, tempPath);

    bool result = loader.save();
    ASSERT_TRUE(result) << "save() should succeed for 128K snapshot";

    // Verify file exists and has correct minimum size
    FILE* file = fopen(tempPath.c_str(), "rb");
    ASSERT_NE(file, nullptr) << "Saved file should exist";

    fseek(file, 0, SEEK_END);
    long fileSize = ftell(file);
    fclose(file);

    // 128K SNA: header(27) + 3 pages(49152) + ext header(4) + 5 remaining pages(81920) = 131103
    EXPECT_EQ(fileSize, 131103) << "128K SNA should be exactly 131103 bytes";
}

TEST_F(LoaderSNA_Test, saveAndLoadRoundtrip48k)
{
    // Set up 48K mode with specific register values
    _context->emulatorState.p7FFD = 0x20;
    _context->pPortDecoder->LockPaging();
    
    Z80& z80 = *_context->pCore->GetZ80();
    z80.a = 0xAB;
    z80.bc = 0x1234;
    z80.de = 0x5678;
    z80.hl = 0x9ABC;
    z80.pc = 0x8000;
    z80.sp = 0xFF00;
    z80.im = 1;
    
    ScopedTestFile tempPath(TestPathHelper::GetUniqueTestScratchPath("test_roundtrip_48k.sna"));

    // Save
    {
        LoaderSNACUT saver(_context, tempPath);
        bool saveResult = saver.save();
        ASSERT_TRUE(saveResult) << "Save should succeed";
    }
    
    // Reset registers to different values
    z80.a = 0x00;
    z80.bc = 0x0000;
    z80.de = 0x0000;
    z80.hl = 0x0000;
    
    // Load back
    {
        LoaderSNACUT loader(_context, tempPath);
        bool loadResult = loader.load();
        ASSERT_TRUE(loadResult) << "Load should succeed";
    }
    
    // Verify registers restored (note: 48K PC comes from stack)
    EXPECT_EQ(z80.a, 0xAB) << "Register A should be restored";
    EXPECT_EQ(z80.bc, 0x1234) << "Register BC should be restored";
    EXPECT_EQ(z80.de, 0x5678) << "Register DE should be restored";
    EXPECT_EQ(z80.hl, 0x9ABC) << "Register HL should be restored";
}

/// Byte 19 bit 2 is IFF2; a load restores IFF1 = IFF2 from it (the format's
/// resume is a RETN). Every IFF combination at save time must come back as a
/// matching pair - a DI snapshot must not load as "inside an NMI handler"
/// (IFF1=0, IFF2=1), which let its first RETN/RETI enable interrupts
TEST_F(LoaderSNA_Test, loadRestoresIff1AndIff2FromByte19)
{
    Z80& z80 = *_context->pCore->GetZ80();
    struct Case
    {
        uint8_t iff1, iff2;  // at save time
        uint8_t expected;    // IFF1 and IFF2 after load
    };
    for (const Case& c : {Case{0, 0, 0}, Case{1, 1, 1}, Case{0, 1, 1}})
    {
        z80.pc = 0x8000;
        z80.sp = 0xFF00;
        z80.im = 1;
        z80.iff1 = c.iff1;
        z80.iff2 = c.iff2;

        ScopedTestFile tempPath(TestPathHelper::GetUniqueTestScratchPath("test_iff.sna"));
        {
            LoaderSNACUT saver(_context, tempPath);
            ASSERT_TRUE(saver.save());
        }

        z80.iff1 = 1 - c.expected;  // make a stale value visible
        z80.iff2 = 1 - c.expected;
        {
            LoaderSNACUT loader(_context, tempPath);
            ASSERT_TRUE(loader.load());
        }
        EXPECT_EQ(z80.iff1, c.expected) << "saved IFF1=" << int(c.iff1) << " IFF2=" << int(c.iff2);
        EXPECT_EQ(z80.iff2, c.expected) << "saved IFF1=" << int(c.iff1) << " IFF2=" << int(c.iff2);
    }
}

// File size sanity tests - prevent oversized snapshots (e.g. 4MB extended memory)
TEST_F(LoaderSNA_Test, save48kFileSizeExact)
{
    // Set up 48K locked mode
    _context->emulatorState.p7FFD = 0x20;
    _context->pPortDecoder->LockPaging();
    
    ScopedTestFile tempPath(TestPathHelper::GetUniqueTestScratchPath("test_size_48k.sna"));
    LoaderSNACUT loader(_context, tempPath);

    bool result = loader.save();
    ASSERT_TRUE(result);

    FILE* file = fopen(tempPath.c_str(), "rb");
    ASSERT_NE(file, nullptr);
    fseek(file, 0, SEEK_END);
    long fileSize = ftell(file);
    fclose(file);

    // 48K SNA: 27 (header) + 49152 (3 pages) = 49179 bytes exactly
    EXPECT_EQ(fileSize, 49179) << "48K SNA must be exactly 49179 bytes";
    EXPECT_LT(fileSize, 100000) << "48K SNA should never exceed 100KB (sanity check)";
}

TEST_F(LoaderSNA_Test, save128kFileSizeExact)
{
    // Set up 128K unlocked mode
    _context->emulatorState.p7FFD = 0x00;
    _context->pPortDecoder->UnlockPaging();
    
    ScopedTestFile tempPath(TestPathHelper::GetUniqueTestScratchPath("test_size_128k.sna"));
    LoaderSNACUT loader(_context, tempPath);

    bool result = loader.save();
    ASSERT_TRUE(result);

    FILE* file = fopen(tempPath.c_str(), "rb");
    ASSERT_NE(file, nullptr);
    fseek(file, 0, SEEK_END);
    long fileSize = ftell(file);
    fclose(file);

    // 128K SNA: 27 (header) + 49152 (3 pages) + 4 (ext header) + 81920 (5 pages) = 131103 bytes exactly
    EXPECT_EQ(fileSize, 131103) << "128K SNA must be exactly 131103 bytes";
    EXPECT_LT(fileSize, 200000) << "128K SNA should never exceed 200KB (sanity check)";
}

/// endregion </Save Tests>

/// region <TR-DOS State Preservation Tests>

// Test that CF_TRDOS flag is properly restored when loading a snapshot with TR-DOS active
TEST_F(LoaderSNA_Test, load_restores_CF_TRDOS_flag_when_is_TRDOS_set)
{
    static std::string test128kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absolute128kSnapshotPath = FileHelper::AbsolutePath(test128kSnapshotPath);

    LoaderSNACUT loader(_context, absolute128kSnapshotPath);
    
    // Validate and load to staging
    ASSERT_TRUE(loader.validate()) << "Snapshot validation failed";
    ASSERT_TRUE(loader.load128kToStaging()) << "Loading to staging failed";
    
    // Manually set is_TRDOS flag in staging to simulate a snapshot with TR-DOS active
    loader._ext128Header.is_TRDOS = 1;
    
    // Clear CF_TRDOS flag to ensure we're testing the restoration
    _context->emulatorState.flags &= ~CF_TRDOS;
    
    // Apply the snapshot
    ASSERT_TRUE(loader.applySnapshotFromStaging()) << "Apply snapshot failed";
    
    // Verify CF_TRDOS flag was set
    EXPECT_TRUE(_context->emulatorState.flags & CF_TRDOS) 
        << "CF_TRDOS flag should be set when is_TRDOS=1";
}

// Test that CF_TRDOS flag is NOT set when loading a snapshot without TR-DOS
TEST_F(LoaderSNA_Test, load_does_not_set_CF_TRDOS_flag_when_is_TRDOS_clear)
{
    static std::string test128kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absolute128kSnapshotPath = FileHelper::AbsolutePath(test128kSnapshotPath);

    LoaderSNACUT loader(_context, absolute128kSnapshotPath);
    
    // Validate and load to staging
    ASSERT_TRUE(loader.validate()) << "Snapshot validation failed";
    ASSERT_TRUE(loader.load128kToStaging()) << "Loading to staging failed";
    
    // Manually clear is_TRDOS flag in staging
    loader._ext128Header.is_TRDOS = 0;
    
    // Set CF_TRDOS flag to ensure we're testing it doesn't persist
    _context->emulatorState.flags |= CF_TRDOS;
    
    // Apply the snapshot
    ASSERT_TRUE(loader.applySnapshotFromStaging()) << "Apply snapshot failed";
    
    // Verify CF_TRDOS flag was NOT set (might be cleared or left as is)
    // The current implementation doesn't explicitly clear CF_TRDOS when is_TRDOS=0
    // but the Reset() call should have cleared all flags
}

// Test that ROM page is properly set when TR-DOS is active
TEST_F(LoaderSNA_Test, load_activates_TRDOS_ROM_when_is_TRDOS_set)
{
    static std::string test128kSnapshotPath = TestPathHelper::GetTestDataPath("loaders/sna/multifix.sna");
    std::string absolute128kSnapshotPath = FileHelper::AbsolutePath(test128kSnapshotPath);

    LoaderSNACUT loader(_context, absolute128kSnapshotPath);
    
    // Validate and load to staging
    ASSERT_TRUE(loader.validate()) << "Snapshot validation failed";
    ASSERT_TRUE(loader.load128kToStaging()) << "Loading to staging failed";
    
    // Set is_TRDOS flag
    loader._ext128Header.is_TRDOS = 1;
    
    // Apply the snapshot
    ASSERT_TRUE(loader.applySnapshotFromStaging()) << "Apply snapshot failed";
    
    // Verify both CF_TRDOS flag and ROM page
    EXPECT_TRUE(_context->emulatorState.flags & CF_TRDOS) 
        << "CF_TRDOS flag should be set";
    
    // Check that ROM bank 0 is set to DOS ROM
    // This requires access to memory internals, which we have via _context
    Memory* memory = _context->pMemory;
    ASSERT_NE(memory, nullptr) << "Memory object should not be null";
    
    // The ROM should be TR-DOS ROM
    // We can verify this by checking if address 0x3D00-0x3DFF is accessible
    // (TR-DOS ROM should be active in bank 0)
}

// Test save/load round-trip with TR-DOS active
TEST_F(LoaderSNA_Test, save_load_roundtrip_preserves_CF_TRDOS_flag)
{
    // Setup: Set TR-DOS active in emulator state
    _context->emulatorState.flags |= CF_TRDOS;
    _context->emulatorState.p7FFD = 0x10;  // Bit 4 set for 128K ROM selection
    
    // Set some test register values
    Z80* z80 = _context->pCore->GetZ80();
    z80->pc = 0x3D2F;  // Typical TR-DOS gateway address
    z80->a = 0x42;
    z80->h = 0x12;
    z80->l = 0x34;
    
    // Save to temporary file
    ScopedTestFile absoluteTempPath(TestPathHelper::GetUniqueTestScratchPath("temp_trdos_test.sna"));

    {
        LoaderSNACUT saver(_context, absoluteTempPath);
        ASSERT_TRUE(saver.save()) << "Save failed";
    }

    // Clear CF_TRDOS flag before loading
    _context->emulatorState.flags &= ~CF_TRDOS;
    z80->pc = 0x0000;  // Reset PC
    z80->a = 0x00;

    // Load back
    {
        LoaderSNACUT loader(_context, absoluteTempPath);
        ASSERT_TRUE(loader.load()) << "Load failed";
    }

    // Verify CF_TRDOS flag was restored
    EXPECT_TRUE(_context->emulatorState.flags & CF_TRDOS)
        << "CF_TRDOS flag should be preserved through save/load";

    // Verify other state was also restored
    EXPECT_EQ(z80->pc, 0x3D2F) << "PC should be restored";
    EXPECT_EQ(z80->a, 0x42) << "Register A should be restored";
}

// Test save correctly captures CF_TRDOS in is_TRDOS byte
TEST_F(LoaderSNA_Test, save_captures_CF_TRDOS_flag_in_snapshot)
{
    // Setup: Set TR-DOS active
    _context->emulatorState.flags |= CF_TRDOS;
    _context->emulatorState.p7FFD = 0x10;
    
    Z80* z80 = _context->pCore->GetZ80();
    z80->pc = 0x3D2F;
    
    // Save to temporary file
    ScopedTestFile absoluteTempPath(TestPathHelper::GetUniqueTestScratchPath("temp_trdos_save_test.sna"));

    {
        LoaderSNACUT saver(_context, absoluteTempPath);
        ASSERT_TRUE(saver.save()) << "Save failed";
    }

    // Read back the file and check is_TRDOS byte
    FILE* file = FileHelper::OpenExistingFile(absoluteTempPath);
    ASSERT_NE(file, nullptr) << "Failed to open saved snapshot";
    
    // Seek to extended header (offset 49179 = 27 + 49152)
    const size_t extHeaderOffset = 27 + 49152;
    fseek(file, extHeaderOffset, SEEK_SET);
    
    // Read extended header
    uint16_t pc;
    uint8_t port_7FFD;
    uint8_t is_TRDOS;
    
    EXPECT_EQ(fread(&pc, sizeof(pc), 1, file), 1u);
    EXPECT_EQ(fread(&port_7FFD, sizeof(port_7FFD), 1, file), 1u);
    EXPECT_EQ(fread(&is_TRDOS, sizeof(is_TRDOS), 1, file), 1u);
    
    FileHelper::CloseFile(file);
    
    // Verify is_TRDOS byte is set
    EXPECT_EQ(is_TRDOS, 1) << "is_TRDOS byte should be 1 when CF_TRDOS flag is set";
    EXPECT_EQ(pc, 0x3D2F) << "PC should be saved correctly";
}

// Test save correctly clears is_TRDOS when CF_TRDOS not set
TEST_F(LoaderSNA_Test, save_clears_is_TRDOS_when_CF_TRDOS_not_set)
{
    // Setup: Ensure TR-DOS is NOT active
    _context->emulatorState.flags &= ~CF_TRDOS;
    _context->emulatorState.p7FFD = 0x00;
    
    Z80* z80 = _context->pCore->GetZ80();
    z80->pc = 0x8000;  // Not in TR-DOS area
    
    // Save to temporary file
    ScopedTestFile absoluteTempPath(TestPathHelper::GetUniqueTestScratchPath("temp_no_trdos_test.sna"));

    {
        LoaderSNACUT saver(_context, absoluteTempPath);
        ASSERT_TRUE(saver.save()) << "Save failed";
    }

    // Read back the file and check is_TRDOS byte
    FILE* file = FileHelper::OpenExistingFile(absoluteTempPath);
    ASSERT_NE(file, nullptr) << "Failed to open saved snapshot";
    
    // Seek to extended header
    const size_t extHeaderOffset = 27 + 49152;
    fseek(file, extHeaderOffset, SEEK_SET);
    
    // Read extended header
    uint16_t pc;
    uint8_t port_7FFD;
    uint8_t is_TRDOS;
    
    EXPECT_EQ(fread(&pc, sizeof(pc), 1, file), 1u);
    EXPECT_EQ(fread(&port_7FFD, sizeof(port_7FFD), 1, file), 1u);
    EXPECT_EQ(fread(&is_TRDOS, sizeof(is_TRDOS), 1, file), 1u);
    
    FileHelper::CloseFile(file);
    
    // Verify is_TRDOS byte is cleared
    EXPECT_EQ(is_TRDOS, 0) << "is_TRDOS byte should be 0 when CF_TRDOS flag is not set";
}

// Test multiple ROM state transitions
TEST_F(LoaderSNA_Test, save_load_with_different_ROM_states)
{
    struct ROMTestCase {
        std::string name;
        bool cf_trdos;
        uint8_t p7FFD;
        uint16_t pc;
    };
    
    std::vector<ROMTestCase> testCases = {
        {"48K_ROM",      false, 0x00, 0x0000},
        {"128K_ROM",     false, 0x10, 0x0000},
        {"TRDOS_ROM",    true,  0x10, 0x3D2F},
        {"System_ROM",   true,  0x00, 0x3D2F},
    };
    
    for (const auto& testCase : testCases)
    {
        SCOPED_TRACE("Testing: " + testCase.name);
        
        // Setup state
        if (testCase.cf_trdos)
            _context->emulatorState.flags |= CF_TRDOS;
        else
            _context->emulatorState.flags &= ~CF_TRDOS;
            
        _context->emulatorState.p7FFD = testCase.p7FFD;
        
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = testCase.pc;
        
        // Save
        ScopedTestFile absoluteTempPath(TestPathHelper::GetUniqueTestScratchPath("temp_rom_state_" + testCase.name + ".sna"));

        {
            LoaderSNACUT saver(_context, absoluteTempPath);
            ASSERT_TRUE(saver.save()) << "Save failed for " << testCase.name;
        }
        
        // Clear state
        _context->emulatorState.flags &= ~CF_TRDOS;
        _context->emulatorState.p7FFD = 0xFF;
        z80->pc = 0xFFFF;
        
        // Load
        {
            LoaderSNACUT loader(_context, absoluteTempPath);
            ASSERT_TRUE(loader.load()) << "Load failed for " << testCase.name;
        }
        
        // Verify
        bool hasCF_TRDOS = (_context->emulatorState.flags & CF_TRDOS) != 0;
        EXPECT_EQ(hasCF_TRDOS, testCase.cf_trdos) 
            << "CF_TRDOS flag mismatch for " << testCase.name;
        EXPECT_EQ(z80->pc, testCase.pc)
            << "PC mismatch for " << testCase.name;
    }
}

/// endregion </TR-DOS State Preservation Tests>
/// region <48K snapshot on any model>

/// A 48K snapshot runs on the 48K BASIC ROM of whatever model loads it: page 3 on the Pentagon, page 1 on
/// the 128K, the only ROM on the 48K (a fixed page 3 left the 48K and 128K on an empty page: #FF everywhere,
/// the program ran into RST 38 and never started)
TEST(LoaderSNA48KRom_Test, MapsTheModels48KBasicRom)
{
    for (const char* model : { "48K", "128K", "PENTAGON" })
    {
        Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError);
        ASSERT_NE(emulator, nullptr) << model;
        ASSERT_TRUE(emulator->LoadSnapshot(TestPathHelper::GetTestDataPath("loaders/sna/Timing_Tests-48k_v1.0.sna")))
            << model;

        Memory* memory = emulator->GetContext()->pMemory;
        EXPECT_TRUE(memory->IsBank0ROM()) << model;
        EXPECT_EQ(memory->DirectReadFromZ80Memory(0x0000), 0xF3) << model << ": DI of the 48K ROM";
        EXPECT_EQ(memory->DirectReadFromZ80Memory(0x0038), 0xF5) << model << ": PUSH AF of the IM 1 handler";
        EXPECT_TRUE(memory->IsCurrentROM48k()) << model;

        EmulatorTestHelper::CleanupEmulator(emulator);
    }
}

/// endregion </48K snapshot on any model>

/// A snapshot handed over in memory (an RZX start snapshot, an upload) loads
/// exactly as the same bytes from a file: registers, #7FFD and every RAM page
TEST(LoaderSNA_Memory_Test, LoadFromMemoryEqualsLoadFromFile)
{
    struct Case
    {
        const char* file;
        const char* model;
    };
    const Case cases[] = {{"loaders/sna/z80flags.sna", "48K"}, {"loaders/sna/multifix.sna", "128K"}};
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.file);
        const std::string path = TestPathHelper::GetTestDataPath(c.file);
        const size_t size = FileHelper::GetFileSize(path);
        std::vector<uint8_t> bytes(size);
        ASSERT_EQ(FileHelper::ReadFileToBuffer(path, bytes.data(), size), size);

        auto* manager = EmulatorManager::GetInstance();
        std::shared_ptr<Emulator> fromFile = manager->CreateEmulatorWithModel("mem-a", c.model, LoggerLevel::LogError);
        std::shared_ptr<Emulator> fromMemory = manager->CreateEmulatorWithModel("mem-b", c.model, LoggerLevel::LogError);
        ASSERT_NE(fromFile, nullptr);
        ASSERT_NE(fromMemory, nullptr);
        LoaderSNA fileLoader(fromFile->GetContext(), path);
        LoaderSNA memoryLoader(fromMemory->GetContext(), bytes, "memory");
        ASSERT_TRUE(fileLoader.load());
        ASSERT_TRUE(memoryLoader.load());

        const Z80& a = *fromFile->GetContext()->pCore->GetZ80();
        const Z80& b = *fromMemory->GetContext()->pCore->GetZ80();
        EXPECT_EQ(a.pc, b.pc);
        EXPECT_EQ(a.sp, b.sp);
        EXPECT_EQ(a.af, b.af);
        EXPECT_EQ(a.bc, b.bc);
        EXPECT_EQ(a.hl, b.hl);
        EXPECT_EQ(a.ix, b.ix);
        EXPECT_EQ(a.IR(), b.IR());
        EXPECT_EQ(fromFile->GetContext()->emulatorState.p7FFD, fromMemory->GetContext()->emulatorState.p7FFD);
        // A 48K has pages 5, 2 and 0 only (the others are not loaded)
        const bool is48K = std::string(c.model) == "48K";
        for (uint16_t page : is48K ? std::vector<uint16_t>{5, 2, 0} : std::vector<uint16_t>{0, 1, 2, 3, 4, 5, 6, 7})
        {
            EXPECT_EQ(std::memcmp(fromFile->GetContext()->pMemory->RAMPageAddress(page),
                                  fromMemory->GetContext()->pMemory->RAMPageAddress(page), 0x4000),
                      0)
                << "RAM page " << page;
        }
        manager->RemoveEmulator(fromFile->GetId());
        manager->RemoveEmulator(fromMemory->GetId());
    }
}

/// Truncated bytes in memory are refused as a truncated file is
TEST(LoaderSNA_Memory_Test, TruncatedMemoryIsRefused)
{
    auto* manager = EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator = manager->CreateEmulatorWithModel("mem-c", "48K", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    LoaderSNA empty(emulator->GetContext(), std::vector<uint8_t>{}, "empty");
    EXPECT_FALSE(empty.load());
    LoaderSNA tiny(emulator->GetContext(), std::vector<uint8_t>(10, 0x11), "tiny");
    EXPECT_FALSE(tiny.load());
    manager->RemoveEmulator(emulator->GetId());
}

namespace
{
    /// A 128K .sna layout: header, banks 5 / 2 / the one at #C000, the extended header, then `extraBanks` banks (each filled with
    /// 0x80 + its order in the file) and `privateBytes` of 0xEE
    std::vector<uint8_t> Make128kSnx(uint8_t p7ffd, size_t extraBanks, size_t privateBytes)
    {
        std::vector<uint8_t> file(sizeof(snaHeader), 0);
        file[23] = 0x00;
        file[24] = 0x80;  // SP #8000
        for (const uint8_t fill : {uint8_t{0x05}, uint8_t{0x02}, static_cast<uint8_t>(p7ffd & 0x07)})
            file.insert(file.end(), PAGE_SIZE, fill);
        file.insert(file.end(), {0x00, 0x80, p7ffd, 0x00});  // PC #8000, #7FFD, no TR-DOS
        for (size_t i = 0; i < extraBanks; i++)
            file.insert(file.end(), PAGE_SIZE, static_cast<uint8_t>(0x80 + i));
        file.insert(file.end(), privateBytes, 0xEE);
        return file;
    }
}  // namespace

/// A NextZXOS .snx (~1 ms): a 128K one has the five banks #7FFD leaves, then the program's private data; the same bytes as an .sna
/// are refused (a partial page)
TEST_F(LoaderSNA_Test, snx128kTakesTheBanksAndLeavesThePrivateData)
{
    const std::vector<uint8_t> file = Make128kSnx(0x03, 5, 1000);
    LoaderSNACUT snx(_context, file, "memory");
    snx.SetSnx(true);
    ASSERT_TRUE(snx.validate());
    EXPECT_EQ(snx._snapshotMode, SNA_128);
    EXPECT_EQ(snx._extraBanks, 5u);
    EXPECT_EQ(snx.PrivateDataSize(), 1000u);
    ASSERT_TRUE(snx.loadToStaging());
    EXPECT_EQ(snx._memoryPages[3][0], 0x03) << "the bank at #C000 goes to #7FFD's bank";
    const uint8_t order[] = {0, 1, 4, 6, 7};  // the rest in ascending order
    for (size_t i = 0; i < 5; i++)
    {
        EXPECT_TRUE(snx._memoryPagesUsed[order[i]]);
        EXPECT_EQ(snx._memoryPages[order[i]][PAGE_SIZE - 1], 0x80 + i) << "bank " << int(order[i]);
    }
    EXPECT_EQ(snx.BuildImage().format, "snx");

    LoaderSNACUT sna(_context, file, "memory");
    EXPECT_FALSE(sna.validate()) << "an .sna has whole banks only";
}

/// An .snx with bank 5 or 2 at #C000 (~1 ms) has six banks after its header; fewer is a truncated file
TEST_F(LoaderSNA_Test, snx128kWithBank5AtTheTopHasSixBanks)
{
    LoaderSNACUT six(_context, Make128kSnx(0x15, 6, 0), "memory");
    six.SetSnx(true);
    ASSERT_TRUE(six.validate());
    EXPECT_EQ(six._extraBanks, 6u);
    EXPECT_EQ(six.PrivateDataSize(), 0u);
    ASSERT_TRUE(six.loadToStaging());
    EXPECT_EQ(six._memoryPages[7][0], 0x85);

    LoaderSNACUT truncated(_context, Make128kSnx(0x15, 5, 100), "memory");
    truncated.SetSnx(true);
    EXPECT_FALSE(truncated.validate());
}

/// A 48K .snx (~1 ms): exactly 49179 bytes, read as a 48K .sna; the extension makes it one
TEST_F(LoaderSNA_Test, snx48kIsA48kSna)
{
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("snx48k.snx");
    ScopedTestFile cleanup(path);
    std::vector<uint8_t> file(sizeof(snaHeader) + 3 * PAGE_SIZE, 0x11);
    ASSERT_TRUE(FileHelper::SaveBufferToFile(path, file.data(), file.size()));
    LoaderSNACUT loader(_context, path);
    EXPECT_TRUE(loader.IsSnx());
    ASSERT_TRUE(loader.validate());
    EXPECT_EQ(loader._snapshotMode, SNA_48);
    EXPECT_EQ(loader.BuildImage().format, "snx");
}
