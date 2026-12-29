#include "emulator/io/fdc/diskimage.h"
#include "emulator/io/fdc/wd1793.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "_helpers/testtiminghelper.h"
#include "_helpers/wd1793testcut.h"
#include "common/modulelogger.h"
#include "common/stringhelper.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/flakysectoremulator.h"
#include "unrealdisk/floppyformats.h"

/// WD1793 on the universal track model
/// (docs/inprogress/2026-09-02-universal-track-model/test-plan.md, section 3):
/// non-TR-DOS geometries, ID-only sectors, CRC regeneration on write, variable track length,
/// clock marks written by WRITE TRACK, datasheet READ ADDRESS behaviour.

static constexpr size_t const Z80_FREQUENCY = 3.5 * 1'000'000;

using Spec = DiskImage::TrackFormatSpec;

class WD1793_UniversalTrack_Test : public ::testing::Test
{
protected:
    EmulatorContext* _context = nullptr;
    CoreCUT* _core = nullptr;
    Z80* _z80 = nullptr;

    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 3;  // 3 seconds max per command
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

protected:
    void SetUp() override
    {
        _context = new EmulatorContext(LoggerLevel::LogError);
        _context->pModuleLogger->TurnOffLoggingForAll();

        _core = new CoreCUT(_context);
        _z80 = new Z80(_context);
        _core->_z80 = _z80;
        _context->pCore = _core;
    }

    void TearDown() override
    {
        if (_context)
        {
            if (_context->pCore)
            {
                _core->_z80 = nullptr;
                delete _z80;
                _context->pCore = nullptr;
                delete _core;
            }
            delete _context;
        }
    }

    /// Bring the controller into the state the other FDC tests use: drive A, motor on, head on track.
    /// Beta-128 port #FF bit 6 selects the density: clear = MFM (double), set = FM (single).
    void prepare(WD1793CUT& fdc, DiskImage& image, uint8_t track, bool sideUp = false, bool fm = false)
    {
        fdc.getDrive()->insertDisk(&image);
        fdc._beta128Register = WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET |
                               (fm ? WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_DENSITY : 0);
        fdc._drive = 0;
        fdc.wakeUp();
        fdc._time = 1000;
        fdc.prolongFDDMotorRotation();
        fdc._trackRegister = track;
        fdc._selectedDrive->setTrack(track);
        fdc._sideUp = sideUp;
    }

    /// Issue a command the way processWD93Command does: set command / decoded-command registers, then dispatch
    void issue(WD1793CUT& fdc, uint8_t command)
    {
        WD1793CUT::WD_COMMANDS decoded = WD1793CUT::decodeWD93Command(command);
        uint8_t value = WD1793CUT::getWD93CommandValue(decoded, command);
        fdc._commandRegister = command;
        fdc._lastDecodedCmd = decoded;

        switch (decoded)
        {
            case WD1793::WD_CMD_READ_SECTOR:  fdc.cmdReadSector(value);  break;
            case WD1793::WD_CMD_WRITE_SECTOR: fdc.cmdWriteSector(value); break;
            case WD1793::WD_CMD_READ_ADDRESS: fdc.cmdReadAddress(value); break;
            case WD1793::WD_CMD_READ_TRACK:   fdc.cmdReadTrack(value);   break;
            case WD1793::WD_CMD_WRITE_TRACK:  fdc.cmdWriteTrack(value);  break;
            default: FAIL() << "unexpected command"; break;
        }
    }

    /// Run the FSM until the command finishes, collecting every byte the controller offers through DRQ
    std::vector<uint8_t> runReadUntilIdle(WD1793CUT& fdc, size_t startClk = 0)
    {
        std::vector<uint8_t> bytes;
        for (size_t clk = startClk; clk < startClk + TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            fdc._time = clk;
            fdc.process();

            if (fdc._beta128status & WD1793::DRQ)
            {
                bytes.push_back(fdc.readDataRegister());
            }

            if (fdc._state == WD1793::S_IDLE)
            {
                break;
            }
        }
        return bytes;
    }

    /// Feed data on every DRQ until the command finishes or the source is exhausted; returns bytes accepted
    size_t runWriteUntilIdle(WD1793CUT& fdc, const std::vector<uint8_t>& source, size_t startClk = 0)
    {
        size_t written = 0;
        for (size_t clk = startClk; clk < startClk + TEST_DURATION_TSTATES && written < source.size(); clk += TEST_INCREMENT_TSTATES)
        {
            fdc._time = clk;
            fdc.process();

            if (fdc._beta128status & WD1793::DRQ)
            {
                fdc.writeDataRegister(source[written++]);
            }

            if (fdc._state == WD1793::S_IDLE)
            {
                break;
            }
        }
        return written;
    }

    void waitIdle(WD1793CUT& fdc)
    {
        size_t guard = 0;
        while (fdc._state != WD1793::S_IDLE && guard++ < 1'000'000)
        {
            fdc._time += TEST_INCREMENT_TSTATES;
            fdc.process();
        }
    }

    /// Byte stream a CPU would feed to WRITE TRACK in FM (single density): no F5/F6, marks carry their own clocks
    static std::vector<uint8_t> formatStreamFM(const Spec& spec, uint8_t cylinder, uint8_t side, uint8_t dataFill)
    {
        std::vector<uint8_t> out;
        auto fill = [&](size_t n, uint8_t v) { out.insert(out.end(), n, v); };

        if (spec.indexMark)
        {
            fill(spec.gapIndex, spec.gapFill);
            fill(spec.syncLength, 0x00);
            out.push_back(0xFC);
            fill(spec.gapPostIndex, spec.gapFill);
        }

        for (size_t i = 0; i < spec.sectorNumbers.size(); i++)
        {
            fill(spec.gapPreID, spec.gapFill);
            fill(spec.syncLength, 0x00);
            out.push_back(0xFE);
            out.push_back(cylinder);
            out.push_back(side);
            out.push_back(spec.sectorNumbers[i]);
            out.push_back(spec.sizeCodeFor(i));
            out.push_back(0xF7);
            fill(spec.gapPostID, spec.gapFill);
            fill(spec.syncLength, 0x00);
            out.push_back(spec.dataMark);
            fill(128u << (spec.sizeCodeFor(i) & 3), dataFill);
            out.push_back(0xF7);
            fill(spec.gapPostData, spec.gapFill);
        }

        while (out.size() < spec.trackLength) out.push_back(spec.gapFill);
        return out;
    }

    /// Byte stream a CPU would feed to WRITE TRACK to format one track with the given spec (MFM control bytes)
    static std::vector<uint8_t> formatStream(const Spec& spec, uint8_t cylinder, uint8_t side, uint8_t dataFill)
    {
        std::vector<uint8_t> out;
        auto fill = [&](size_t n, uint8_t v) { out.insert(out.end(), n, v); };

        if (spec.indexMark)
        {
            fill(spec.gapIndex, spec.gapFill);
            fill(spec.syncLength, 0x00);
            fill(3, 0xF6);
            out.push_back(0xFC);
            fill(spec.gapPostIndex, spec.gapFill);
        }

        for (size_t i = 0; i < spec.sectorNumbers.size(); i++)
        {
            fill(spec.gapPreID, spec.gapFill);
            fill(spec.syncLength, 0x00);
            fill(3, 0xF5);
            out.push_back(0xFE);
            out.push_back(cylinder);
            out.push_back(side);
            out.push_back(spec.sectorNumbers[i]);
            out.push_back(spec.sizeCodeFor(i));
            out.push_back(0xF7);
            fill(spec.gapPostID, spec.gapFill);
            fill(spec.syncLength, 0x00);
            fill(3, 0xF5);
            out.push_back(spec.dataMark);
            fill(128u << (spec.sizeCodeFor(i) & 3), dataFill);
            out.push_back(0xF7);
            fill(spec.gapPostData, spec.gapFill);
        }

        while (out.size() < spec.trackLength) out.push_back(spec.gapFill);
        return out;
    }
};

/// region <READ SECTOR with non-TR-DOS geometries>

/// W1: 9 x 512 (+3 layout) - READ SECTOR transfers 512 bytes
TEST_F(WD1793_UniversalTrack_Test, ReadSector_512Bytes)
{
    DiskImage image(2, 1, Spec::plus3());
    DiskImage::Track* track = image.getTrackForCylinderAndSide(1, 0);
    ASSERT_EQ(track->sectorCount(), 9u);

    std::vector<uint8_t> pattern(512);
    for (size_t i = 0; i < 512; i++) pattern[i] = static_cast<uint8_t>(i * 7);
    track->writeSectorData(4, pattern.data(), pattern.size());  // sector 5

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 1);
    fdc._sectorRegister = 5;
    issue(fdc, 0x80);

    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);

    EXPECT_EQ(read.size(), 512u);
    EXPECT_EQ(read, pattern);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
    EXPECT_EQ(fdc._sectorSize, 512);
}

/// W2: mixed sizes on one track - each sector transfers its own size
TEST_F(WD1793_UniversalTrack_Test, ReadSector_MixedSizes_128_1024)
{
    Spec spec = Spec::trdos(nullptr, 4);
    spec.sectorSizeCodes = { 1, 2, 0, 3 };
    DiskImage image(1, 1, spec);
    DiskImage::Track* track = image.getTrack(0);
    ASSERT_EQ(track->sectorCount(), 4u);

    std::vector<uint8_t> small(128, 0x33);
    std::vector<uint8_t> big(1024);
    for (size_t i = 0; i < 1024; i++) big[i] = static_cast<uint8_t>(i);
    track->writeSectorData(2, small.data(), small.size());
    track->writeSectorData(3, big.data(), big.size());

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);

    fdc._sectorRegister = 3;
    issue(fdc, 0x80);
    EXPECT_EQ(runReadUntilIdle(fdc, 1000), small);

    fdc._sectorRegister = 4;
    issue(fdc, 0x80);
    EXPECT_EQ(runReadUntilIdle(fdc, fdc._time + 1000), big);
}

/// W3: ID field without data field -> Record Not Found, no data transferred
TEST_F(WD1793_UniversalTrack_Test, ReadSector_IdOnly_ReturnsRNF)
{
    Spec spec = Spec::trdos();
    spec.idOnly.assign(16, 0);
    spec.idOnly[1] = 1;  // sector 2 has no data field
    DiskImage image(1, 1, spec);
    ASSERT_FALSE(image.getTrack(0)->getSector(1)->hasData);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 2;
    issue(fdc, 0x80);

    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);

    EXPECT_TRUE(read.empty());
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_EQ(fdc._state, WD1793::S_IDLE);

    // Neighbouring sectors are unaffected
    fdc._sectorRegister = 3;
    issue(fdc, 0x80);
    EXPECT_EQ(runReadUntilIdle(fdc, fdc._time + 1000).size(), 256u);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
}

/// W5: multi-sector read walks consecutive numbers; running past the last sector number on the track
/// ends the command with Record Not Found, the sector register at the missing number (FD1793 die model)
TEST_F(WD1793_UniversalTrack_Test, ReadSector_Multi_StopsAtFirstMissingNumber)
{
    DiskImage image(1, 1, Spec::plus3());  // sectors 1..9
    DiskImage::Track* track = image.getTrack(0);
    for (uint8_t s = 0; s < 9; s++)
    {
        std::vector<uint8_t> data(512, static_cast<uint8_t>(0xA0 + s));
        track->writeSectorData(s, data.data(), data.size());
    }

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 7;
    issue(fdc, 0x80 | WD1793::CMD_MULTIPLE);

    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);

    ASSERT_EQ(read.size(), 3u * 512u) << "sectors 7, 8, 9";
    EXPECT_EQ(read[0], 0xA6);
    EXPECT_EQ(read[512], 0xA7);
    EXPECT_EQ(read[1024], 0xA8);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_EQ(fdc._sectorRegister, 10) << "the missing number";
}

/// The same for a multi-sector write: sectors 8 and 9 are written, 10 is not found
TEST_F(WD1793_UniversalTrack_Test, WriteSector_Multi_StopsAtFirstMissingNumber)
{
    DiskImage image(1, 1, Spec::plus3());  // sectors 1..9
    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 8;
    issue(fdc, 0xA0 | WD1793::CMD_MULTIPLE);

    for (size_t clk = 1000; clk < 1000 + 10 * WD1793::DISK_ROTATION_PERIOD_TSTATES && fdc._state != WD1793::S_IDLE; clk += 50)
    {
        fdc._time = clk;
        fdc.process();
        if (fdc._drq_out)
            fdc.writeDataRegister(0x5A);
    }

    EXPECT_EQ(fdc._state, WD1793::S_IDLE);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_LOSTDATA);
    EXPECT_EQ(fdc._sectorRegister, 10);
    DiskImage::Track* track = image.getTrack(0);
    EXPECT_EQ(track->getSector(7)->data[0], 0x5A);
    EXPECT_EQ(track->getSector(8)->data[511], 0x5A);
}

/// W5: a deleted data mark does not end a multi-sector read: the chip reads on, and status bit 5 once set by the
/// deleted sector stays set to the end of the command (FD1793 die model, microcode words 215-229)
TEST_F(WD1793_UniversalTrack_Test, ReadSector_Multi_ReadsOnPastADeletedMark)
{
    DiskImage image(1, 1, Spec::plus3());  // sectors 1..9
    DiskImage::Track* track = image.getTrack(0);
    for (uint8_t s = 0; s < 9; s++)
    {
        std::vector<uint8_t> data(512, static_cast<uint8_t>(0xA0 + s));
        track->writeSectorData(s, data.data(), data.size());
    }
    DiskImage::Sector* deleted = track->getSector(6);  // number 7
    deleted->setDataAddressMark(0xF8);
    deleted->recalculateDataCRC();

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 7;
    issue(fdc, 0x80 | WD1793::CMD_MULTIPLE);

    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);

    ASSERT_EQ(read.size(), 3u * 512u) << "sectors 7 (deleted), 8, 9";
    EXPECT_EQ(read[512], 0xA7);
    EXPECT_EQ(read[1024], 0xA8);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_RECORDTYPE) << "bit 5 stays set after the normal sectors 8 and 9";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
}

/// The chip tells the data marks by bit 1: F8 and F9 are deleted (status bit 5 = 1), FA and FB normal (FD1793 die
/// model, data sheet: "status bit 5 = 1 for F8 / F9")
TEST_F(WD1793_UniversalTrack_Test, ReadSector_F9IsADeletedMarkAndFANormal)
{
    DiskImage image(1, 1, Spec::plus3());  // sectors 1..9
    DiskImage::Track* track = image.getTrack(0);
    const std::pair<uint8_t, uint8_t> marks[] = {{0, 0xF9}, {1, 0xFA}, {2, 0xF8}, {3, 0xFB}};  // index, mark
    for (const auto& [index, mark] : marks)
    {
        track->getSector(index)->setDataAddressMark(mark);
        track->getSector(index)->recalculateDataCRC();
    }

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    size_t clk = 1000;
    const std::pair<uint8_t, bool> expected[] = {{1, true}, {2, false}, {3, true}, {4, false}};  // number, deleted
    for (const auto& [number, deleted] : expected)
    {
        fdc._sectorRegister = number;
        issue(fdc, 0x80);
        EXPECT_EQ(runReadUntilIdle(fdc, clk).size(), 512u) << "sector " << int(number);
        clk = fdc._time + 1000;
        EXPECT_EQ((fdc._statusRegister & WD1793::WDS_RECORDTYPE) != 0, deleted) << "sector " << int(number);
        EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR) << "sector " << int(number);
    }
}

/// W5: a missing sector number inside the track (a gap below the last number) is a genuine
/// Record Not Found - the chip keeps searching for the absent ID
TEST_F(WD1793_UniversalTrack_Test, ReadSector_Multi_MissingNumberInsideTrack_ReturnsRNF)
{
    DiskImage image(1, 1, Spec::plus3());  // sectors 1..9, number 3 removed below
    DiskImage::Track* track = image.getTrack(0);
    for (uint8_t s = 0; s < 9; s++)
    {
        std::vector<uint8_t> data(512, static_cast<uint8_t>(0xA0 + s));
        track->writeSectorData(s, data.data(), data.size());
    }

    // Remove the ID of sector number 3 - a genuine gap inside the track
    // (the ibm() format pre-fills every data field, so the entry itself must go)
    auto& sectors = track->sectors();
    for (auto it = sectors.begin(); it != sectors.end(); ++it)
    {
        if (it->number() == 3)
        {
            sectors.erase(it);
            break;
        }
    }

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 1;
    issue(fdc, 0x80 | WD1793::CMD_MULTIPLE);

    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);

    ASSERT_EQ(read.size(), 2u * 512u) << "sectors 1, 2";
    EXPECT_EQ(read[0], 0xA0);
    EXPECT_EQ(read[512], 0xA1);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND) << "sector 3 is a gap inside the track";
}

/// Cylinder in the ID field must match the track register (datasheet), otherwise RNF
TEST_F(WD1793_UniversalTrack_Test, ReadSector_CylinderMismatch_ReturnsRNF)
{
    DiskImage image(2, 1);
    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 1);
    fdc._trackRegister = 0;  // head is on cylinder 1, register says 0
    fdc._sectorRegister = 1;
    issue(fdc, 0x80);

    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);
    EXPECT_TRUE(read.empty());
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
}

/// endregion </READ SECTOR>

/// region <WRITE SECTOR>

/// W6: WRITE SECTOR regenerates the data CRC; a subsequent READ SECTOR has no CRC error
TEST_F(WD1793_UniversalTrack_Test, WriteSector_RecomputesDataCrc)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    std::vector<uint8_t> data(256);
    for (size_t i = 0; i < 256; i++) data[i] = static_cast<uint8_t>(0x5A ^ i);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 5;
    issue(fdc, 0xA0);
    EXPECT_EQ(runWriteUntilIdle(fdc, data, 1000), 256u);
    waitIdle(fdc);

    DiskImage::Sector* sector = track->getSector(4);
    ASSERT_NE(sector, nullptr);
    EXPECT_EQ(std::memcmp(sector->data, data.data(), 256), 0);
    EXPECT_TRUE(sector->isDataCRCValid()) << "CRC must be regenerated by the controller";
    EXPECT_TRUE(sector->dirty);
    EXPECT_TRUE(track->isDirty());
    EXPECT_FALSE(track->isRawTrackDirty());
    EXPECT_TRUE(image.isDirty());
    EXPECT_EQ(sector->dataAddressMark(), 0xFB);

    fdc._sectorRegister = 5;
    issue(fdc, 0x80);
    std::vector<uint8_t> read = runReadUntilIdle(fdc, fdc._time + 1000);
    EXPECT_EQ(read, data);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
}

/// W7: WRITE SECTOR with a0 = 1 writes a deleted data mark; READ SECTOR reports it in status bit 5 (the write's own
/// bit 5 is Write Fault and stays clear)
TEST_F(WD1793_UniversalTrack_Test, WriteSector_DeletedFlag_WritesF8)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);
    std::vector<uint8_t> data(256, 0x11);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 3;
    issue(fdc, 0xA1);  // deleted data mark
    EXPECT_EQ(runWriteUntilIdle(fdc, data, 1000), 256u);
    waitIdle(fdc);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_WRITEFAULT) << "no write fault after writing a deleted data mark";

    DiskImage::Sector* sector = track->getSector(2);
    EXPECT_EQ(sector->dataAddressMark(), 0xF8);
    EXPECT_TRUE(sector->deleted);
    EXPECT_TRUE(sector->isDataCRCValid());

    fdc._sectorRegister = 3;
    issue(fdc, 0x80);
    runReadUntilIdle(fdc, fdc._time + 1000);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_RECORDTYPE);
}

/// endregion </WRITE SECTOR>

/// region <READ TRACK / WRITE TRACK>

/// W8: READ TRACK returns the whole stream of a non-nominal track length
TEST_F(WD1793_UniversalTrack_Test, ReadTrack_VariableLength)
{
    Spec spec = Spec::trdos();
    spec.trackLength = 6300;
    DiskImage image(1, 1, spec);
    DiskImage::Track* track = image.getTrack(0);
    ASSERT_EQ(track->rawSize(), 6300u);
    track->rawData()[6290] = 0x77;

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xE0);

    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);

    // 16 sectors: the bytes of the track and, at every group of sync marks, the junk of a cut byte (FD1793 die model)
    EXPECT_NEAR(static_cast<double>(read.size()), 6300.0, 40.0);
    EXPECT_EQ(read.front(), 0x4E);
    EXPECT_NE(std::find(read.end() - 20, read.end(), 0x77), read.end()) << "read up to the end of the longer track";
}

/// W10 + W11 + W13: a CPU-side 9 x 512 format through WRITE TRACK is indexed, clock-marked, dirty and readable
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_9x512_Then_ReadSector)
{
    DiskImage image(1, 1);                       // Starts life as a TR-DOS track
    DiskImage::Track* track = image.getTrack(0);
    ASSERT_EQ(track->sectorCount(), 16u);

    Spec spec = Spec::plus3();
    std::vector<uint8_t> stream = formatStream(spec, 0, 0, 0xE5);
    ASSERT_EQ(stream.size(), 6250u);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);

    size_t written = runWriteUntilIdle(fdc, stream, 1000);
    waitIdle(fdc);

    // The format control bytes (F5/F6/F7) expand to A1/C2/CRC pairs, so fewer source bytes than track bytes are consumed
    EXPECT_GT(written, 5000u);
    EXPECT_EQ(fdc._state, WD1793::S_IDLE);

    ASSERT_EQ(track->sectorCount(), 9u) << "index rebuilt from the written stream";
    EXPECT_TRUE(track->isRawTrackDirty());
    EXPECT_TRUE(track->isDirty());
    EXPECT_NE(track->indexMarkOffset(), DiskImage::Sector::NO_OFFSET) << "C2 C2 C2 FC written with F6 F6 F6 FC";

    for (size_t i = 0; i < 9; i++)
    {
        DiskImage::Sector* sector = track->getRawSector(i);
        EXPECT_EQ(sector->number(), i + 1);
        EXPECT_EQ(sector->dataSize, 512);
        EXPECT_TRUE(sector->hasData);
        EXPECT_TRUE(sector->idCrcValid) << "ID CRC generated by F7 must verify";
        EXPECT_TRUE(sector->dataCrcValid) << "data CRC generated by F7 must verify";
        EXPECT_TRUE(track->clockMark(sector->idamOffset - 1));
        EXPECT_TRUE(track->clockMark(sector->idamOffset - 3));
        EXPECT_FALSE(track->clockMark(sector->idamOffset));
        EXPECT_TRUE(track->clockMark(sector->damOffset - 1));
        EXPECT_FALSE(track->clockMark(sector->dataOffset));
    }

    // Read sector 5 back through the controller
    fdc._sectorRegister = 5;
    issue(fdc, 0x80);
    std::vector<uint8_t> read = runReadUntilIdle(fdc, fdc._time + 1000);
    EXPECT_EQ(read.size(), 512u);
    EXPECT_TRUE(std::all_of(read.begin(), read.end(), [](uint8_t b) { return b == 0xE5; }));
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
}

/// W12: WRITE TRACK writes exactly rawSize() bytes of a shorter track (and asks for one more, see the die model)
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_StopsAtTrackLength)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);
    track->resizeRaw(6208);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);

    std::vector<uint8_t> source(7000, 0x4E);
    size_t written = runWriteUntilIdle(fdc, source, 1000);
    waitIdle(fdc);

    EXPECT_EQ(written, 6209u);
    EXPECT_EQ(track->rawSize(), 6208u);
    EXPECT_EQ(track->sectorCount(), 0u);
    EXPECT_FALSE(track->hasClockMarks());
}

/// endregion </READ TRACK / WRITE TRACK>

/// region <WRITE TRACK control-byte language: the byte after F7 (ZF6 mastering, FDC-01)>
/// WD177x / WD179x write the byte that follows an F7 literally: no A1 / C2 translation, no clock mark, no CRC
/// preset, and it joins the running CRC. "F7 F7 F7" after an ID field start therefore gives CRC, literal F7, CRC:
/// ID C=#A4 H=#42 R=#F7 N=#F7 with a valid CRC (the ZF6 / ZF7 key track 119, reference ZXF61_O.FDI).

namespace
{
    /// Gap, sync and the three F5 that start an address field
    void appendFieldStart(std::vector<uint8_t>& out, size_t gap)
    {
        out.insert(out.end(), gap, 0x4E);
        out.insert(out.end(), 12, 0x00);
        out.insert(out.end(), 3, 0xF5);
    }

    /// Pad a WRITE TRACK source past the end of the revolution (the controller stops at the track length)
    void padTrack(std::vector<uint8_t>& out)
    {
        while (out.size() < 6400) out.push_back(0x4E);
    }

    /// Offset of the first ID address mark byte (FE) in the streams below: 80 gap + 12 sync + 3 A1
    constexpr size_t kFirstIdam = 95;

    /// The ZF6 key track: "FE A4 F7 F7 F7", then a 1K data field
    std::vector<uint8_t> f7TrickStream(uint8_t fill)
    {
        std::vector<uint8_t> out;
        appendFieldStart(out, 80);
        out.insert(out.end(), {0xFE, 0xA4, 0xF7, 0xF7, 0xF7});
        appendFieldStart(out, 22);
        out.push_back(0xFB);
        out.insert(out.end(), 1024, fill);
        out.push_back(0xF7);
        padTrack(out);
        return out;
    }
}

/// WT-02: "FE A4 F7 F7 F7" writes FE A4 42 F7 F7 9F F8 - a readable ID with N = #F7 and a valid CRC
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_F7F7_WritesLiteralF7_AndValidIdCrc)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, f7TrickStream(0x5A), 1000);
    waitIdle(fdc);
    ASSERT_EQ(fdc._state, WD1793::S_IDLE);

    const uint8_t expected[] = {0xFE, 0xA4, 0x42, 0xF7, 0xF7, 0x9F, 0xF8};
    EXPECT_EQ(std::memcmp(track->rawData() + kFirstIdam, expected, sizeof(expected)), 0)
        << "raw ID field: " << StringHelper::Format("%02X %02X %02X %02X %02X %02X %02X", track->rawData()[95],
                                                    track->rawData()[96], track->rawData()[97], track->rawData()[98],
                                                    track->rawData()[99], track->rawData()[100], track->rawData()[101]);
    for (size_t i = kFirstIdam; i < kFirstIdam + sizeof(expected); i++)
        EXPECT_FALSE(track->clockMark(i)) << "no missing clock inside the ID field at " << i;

    ASSERT_EQ(track->sectorCount(), 1u);
    DiskImage::Sector* sector = track->getRawSector(0);
    EXPECT_EQ(sector->cylinder(), 0xA4);
    EXPECT_EQ(sector->head(), 0x42);
    EXPECT_EQ(sector->number(), 0xF7);
    EXPECT_EQ(sector->sizeCode(), 0xF7) << "the raw N stays in the ID field";
    EXPECT_TRUE(sector->idCrcValid);
    EXPECT_EQ(sector->dataSize, 1024) << "data length 128 << (N & 3)";
    EXPECT_TRUE(sector->hasData);
    EXPECT_TRUE(sector->dataCrcValid);
}

/// WT-02 / WT-14 / WT-15: the key sector reads back through the controller - READ ADDRESS returns the raw ID
/// without CRC ERROR; READ SECTOR finds it only with the track register at #A4 (not the physical cylinder)
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_F7F7_SectorReadsBack)
{
    DiskImage image(1, 1);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, f7TrickStream(0x5A), 1000);
    waitIdle(fdc);

    issue(fdc, 0xC0);
    std::vector<uint8_t> id = runReadUntilIdle(fdc, fdc._time + 100);
    ASSERT_EQ(id.size(), 6u);
    EXPECT_EQ(id, (std::vector<uint8_t>{0xA4, 0x42, 0xF7, 0xF7, 0x9F, 0xF8}));
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND);

    // Track register on the physical cylinder: the ID says #A4, so the sector is not found
    fdc._trackRegister = 0;
    fdc._sectorRegister = 0xF7;
    issue(fdc, 0x80);
    std::vector<uint8_t> miss = runReadUntilIdle(fdc, fdc._time + 100);
    EXPECT_TRUE(miss.empty());
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);

    // Track register loaded with #A4 (no seek): found, 1024 bytes, no CRC error
    fdc._trackRegister = 0xA4;
    fdc._sectorRegister = 0xF7;
    issue(fdc, 0x80);
    std::vector<uint8_t> data = runReadUntilIdle(fdc, fdc._time + 100);
    ASSERT_EQ(data.size(), 1024u);
    EXPECT_TRUE(std::all_of(data.begin(), data.end(), [](uint8_t b) { return b == 0x5A; }));
    EXPECT_FALSE(fdc._statusRegister & (WD1793::WDS_CRCERR | WD1793::WDS_NOTFOUND));

    // WRITE SECTOR into it: 1024 bytes and a valid data CRC; a second read returns them
    fdc._sectorRegister = 0xF7;
    issue(fdc, 0xA0);
    std::vector<uint8_t> payload(1024);
    for (size_t i = 0; i < payload.size(); i++) payload[i] = static_cast<uint8_t>(i * 7);
    EXPECT_EQ(runWriteUntilIdle(fdc, payload, fdc._time + 100), 1024u);
    waitIdle(fdc);
    EXPECT_TRUE(image.getTrack(0)->getRawSector(0)->dataCrcValid);

    fdc._sectorRegister = 0xF7;
    issue(fdc, 0x80);
    std::vector<uint8_t> again = runReadUntilIdle(fdc, fdc._time + 100);
    EXPECT_EQ(again, payload);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
}

/// WT-03: an F5 right after F7 is a literal F5 - no A1, no clock mark, the CRC start does not move
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_F5AfterF7_IsLiteral)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    std::vector<uint8_t> stream;
    appendFieldStart(stream, 80);
    stream.insert(stream.end(), {0xFE, 0x01, 0x00, 0x01, 0x01, 0xF7, 0xF5, 0xF7});
    padTrack(stream);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, stream, 1000);
    waitIdle(fdc);

    const uint8_t* raw = track->rawData();
    const size_t literal = kFirstIdam + 7;  // FE C H R N + 2 CRC bytes
    EXPECT_EQ(raw[kFirstIdam + 5], 0x8C);
    EXPECT_EQ(raw[kFirstIdam + 6], 0xB8);
    EXPECT_EQ(raw[literal], 0xF5) << "F5 after F7 is written as is";
    EXPECT_FALSE(track->clockMark(literal));

    // The second F7 covers FE..CRC..F5: the CRC start stayed at the FE
    const uint16_t crc = CRCHelper::crcWD1793(const_cast<uint8_t*>(raw + kFirstIdam), 8);
    EXPECT_EQ(raw[literal + 1], static_cast<uint8_t>(crc & 0xFF));
    EXPECT_EQ(raw[literal + 2], static_cast<uint8_t>(crc >> 8));
    EXPECT_EQ(track->sectorCount(), 1u);
    EXPECT_TRUE(track->getRawSector(0)->idCrcValid);
}

/// WT-04: FE / FB right after F7 are plain bytes - they still look like marks to a parser that only reads bytes,
/// but here no A1 sync precedes them, so the index gains no phantom sector
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_MarksAfterF7_AddNoSectors)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    std::vector<uint8_t> stream;
    appendFieldStart(stream, 80);
    stream.insert(stream.end(), {0xFE, 0x01, 0x00, 0x01, 0x01, 0xF7, 0xFE});
    appendFieldStart(stream, 22);
    stream.push_back(0xFB);
    stream.insert(stream.end(), 256, 0xE5);
    stream.insert(stream.end(), {0xF7, 0xFB});
    padTrack(stream);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, stream, 1000);
    waitIdle(fdc);

    EXPECT_EQ(track->rawData()[kFirstIdam + 7], 0xFE);
    ASSERT_EQ(track->sectorCount(), 1u);
    EXPECT_TRUE(track->getRawSector(0)->idCrcValid);
    EXPECT_TRUE(track->getRawSector(0)->dataCrcValid);
}

/// WT-05: F7 x 4 alternates - CRC, literal F7, CRC (covering the literal), literal F7
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_F7x4_Alternates)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    std::vector<uint8_t> stream;
    appendFieldStart(stream, 80);
    stream.insert(stream.end(), {0xFE, 0xA4, 0xF7, 0xF7, 0xF7, 0xF7, 0x4E});
    padTrack(stream);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, stream, 1000);
    waitIdle(fdc);

    const uint8_t expected[] = {0xFE, 0xA4, 0x42, 0xF7, 0xF7, 0x9F, 0xF8, 0xF7, 0x4E};
    EXPECT_EQ(std::memcmp(track->rawData() + kFirstIdam, expected, sizeof(expected)), 0);
}

/// WT-06: the escape does not outlive its command - a new WRITE TRACK starts with F5 translated to A1;
/// the transfer context (TTD) carries the flag between F7 and the next byte
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_EscapeState_ResetAndSaved)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);

    // Escape pending, as after an F7 when a Force Interrupt stopped the command
    fdc._writeTrackEscapeNext = true;
    issue(fdc, 0xF0);
    EXPECT_FALSE(fdc._writeTrackEscapeNext) << "a new WRITE TRACK starts with the control language active";

    std::vector<uint8_t> stream = {0xF5, 0xF5, 0xF5, 0xFE, 0x00, 0x00, 0x01, 0x01, 0xF7};
    padTrack(stream);
    runWriteUntilIdle(fdc, stream, 1000);
    waitIdle(fdc);
    EXPECT_EQ(track->rawData()[0], 0xA1);
    EXPECT_TRUE(track->clockMark(0));
    EXPECT_FALSE(fdc._writeTrackEscapeNext) << "cleared at the end of the command";

    std::vector<uint8_t> context(WD1793::kTransferContextSize, 0);
    fdc._writeTrackEscapeNext = true;
    fdc.SaveTransferContext(context.data());
    fdc._writeTrackEscapeNext = false;
    fdc.LoadTransferContext(context.data());
    EXPECT_TRUE(fdc._writeTrackEscapeNext);

    // A context saved before the flag existed has 0 there
    std::fill(context.begin() + 99, context.end(), 0);
    fdc.LoadTransferContext(context.data());
    EXPECT_FALSE(fdc._writeTrackEscapeNext);
}

/// WT-07: the CRC is preset by the last F5 - one, three or five F5 give the same ID CRC
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_CrcPresetByLastF5)
{
    std::vector<uint16_t> crcs;
    for (size_t syncCount : {1u, 3u, 5u})
    {
        DiskImage image(1, 1);
        // 80 x 4E then 12 x 00, built in place: gcc 16 flags an insert of the zeros here (-Wstringop-overflow)
        std::vector<uint8_t> stream(80 + 12, 0x00);
        std::fill_n(stream.begin(), 80, uint8_t{0x4E});
        stream.insert(stream.end(), syncCount, 0xF5);
        stream.insert(stream.end(), {0xFE, 0x01, 0x00, 0x01, 0x01, 0xF7});
        padTrack(stream);

        WD1793TestCUT fdc(_context);
        prepare(fdc, image, 0);
        fdc.getDrive()->setMotor(true);
        issue(fdc, 0xF0);
        runWriteUntilIdle(fdc, stream, 1000);
        waitIdle(fdc);

        const uint8_t* crc = image.getTrack(0)->rawData() + 92 + syncCount + 5;
        crcs.push_back(static_cast<uint16_t>((crc[0] << 8) | crc[1]));
    }
    EXPECT_EQ(crcs[0], 0x8CB8);
    EXPECT_EQ(crcs[1], 0x8CB8);
    EXPECT_EQ(crcs[2], 0x8CB8);
}

/// WT-12: READ TRACK after the trick returns the written stream - A1 for F5, the CRC pairs, the literal F7
TEST_F(WD1793_UniversalTrack_Test, ReadTrack_AfterF7Trick_ReturnsWrittenStream)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, f7TrickStream(0x5A), 1000);
    waitIdle(fdc);

    issue(fdc, 0xE0);
    std::vector<uint8_t> read = runReadUntilIdle(fdc, fdc._time + 100);
    EXPECT_GE(read.size(), track->rawSize() - 1) << "every sync mark starts a new byte";
    // The first A1 of the three comes out as junk (the C2 pattern in 00 A1), the rest as written
    const uint8_t expected[] = {0xA1, 0xA1, 0xFE, 0xA4, 0x42, 0xF7, 0xF7, 0x9F, 0xF8};
    EXPECT_NE(std::search(read.begin(), read.end(), std::begin(expected), std::end(expected)), read.end());
}

/// WT-09 (FDC-02): an F7 puts two CRC bytes on the disk, two byte cells: the host bytes of a TR-DOS track
/// (32 F7) are spread over the whole revolution - 6250 - 32 DRQs and one the index pulse cuts off
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_F7TakesTwoByteCells)
{
    DiskImage image(1, 1);
    const std::vector<uint8_t> stream = formatStream(Spec::trdos(), 0, 0, 0x00);
    ASSERT_EQ(std::count(stream.begin(), stream.end(), 0xF7), 32);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);

    // One t-state steps: a coarser poll rounds every byte's DRQ up to the next poll and stretches the span
    std::vector<size_t> served;
    for (size_t clk = 1000; clk < 1000 + TEST_DURATION_TSTATES && fdc._state != WD1793::S_IDLE; clk++)
    {
        fdc._time = clk;
        fdc.process();
        if ((fdc._beta128status & WD1793::DRQ) && served.size() < stream.size())
        {
            fdc.writeDataRegister(stream[served.size()]);
            served.push_back(clk);
        }
    }
    ASSERT_EQ(fdc._state, WD1793::S_IDLE);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_LOSTDATA);
    ASSERT_EQ(served.size(), 6250u - 32u + 1u);
    served.pop_back();

    // served[0] is the byte loaded before the index; served[1] follows raw byte 0, the last one raw byte 6248
    const size_t cell = fdc._tstatesPerByte;
    const double span = static_cast<double>(served.back() - served[1]);
    EXPECT_NEAR(span, 6248.0 * cell, 3.0 * cell);
}

/// An F7 before any F5 starts its CRC at the index, not where the previous WRITE TRACK left it: an MFM format ends
/// with its last F5 near byte 6000, then an FM format of a 3125-byte track sends F7 first. The old start lay past
/// the new stream (an out-of-bounds read of up to 64K), the CRC now covers the bytes written so far
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_F7BeforeF5_StartsCrcAtIndex)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);

    // MFM format whose last F5 sits at byte 6000
    std::vector<uint8_t> mfm(6000, 0x4E);
    mfm.insert(mfm.end(), {0xF5, 0xF5, 0xF5, 0xFE, 0x00, 0x00, 0x01, 0x01, 0xF7});
    padTrack(mfm);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, mfm, 1000);
    waitIdle(fdc);
    ASSERT_GT(fdc._crcStartPosition, 3125u);

    // FM (single density) format: a few gap bytes, then F7 without any mark before it
    fdc._beta128Register |= WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_DENSITY;
    std::vector<uint8_t> fm = {0xFF, 0xFF, 0xFF, 0xF7};
    fm.resize(3300, 0xFF);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, fm, fdc._time + 100);
    waitIdle(fdc);
    ASSERT_EQ(fdc._state, WD1793::S_IDLE);
    ASSERT_EQ(track->rawSize(), 3125u);

    const uint16_t crc = CRCHelper::crcWD1793FM(const_cast<uint8_t*>(track->rawData()), 3);
    EXPECT_EQ(track->rawData()[3], static_cast<uint8_t>(crc & 0xFF));
    EXPECT_EQ(track->rawData()[4], static_cast<uint8_t>(crc >> 8));
}

/// endregion </WRITE TRACK control-byte language>

/// region <Pointers into a stream a command replaces (found by WD1793_Fuzz_Test)>

/// READ ADDRESS leaves its sector in hand; a WRITE TRACK in the other density replaces the stream and empties the
/// index. The sector must not survive into the new command: a TTD save in the middle of the format followed it
/// (container-overflow under ASan, a crash on a freed index in a release build)
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_OtherDensity_DropsPreviousSector)
{
    DiskImage image(1, 1);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xC0);
    ASSERT_EQ(runReadUntilIdle(fdc, 1000).size(), 6u);
    ASSERT_NE(fdc._currentSector, nullptr);

    // FM format: the MFM stream is replaced (3125 bytes), the index rebuilt only when the format ends
    fdc._beta128Register |= WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_DENSITY;
    issue(fdc, 0xF0);
    std::vector<uint8_t> fm(40, 0xFF);
    runWriteUntilIdle(fdc, fm, fdc._time + 100);
    ASSERT_NE(fdc._state, WD1793::S_IDLE) << "the format is still running";
    EXPECT_EQ(image.getTrack(0)->sectorCount(), 0u);
    EXPECT_EQ(fdc._currentSector, nullptr);

    std::vector<uint8_t> context(WD1793::kTransferContextSize);
    fdc.SaveTransferContext(context.data());
    EXPECT_EQ(context[23], 0xFF) << "no sector in the saved context (byte 23: its drive)";
}

/// Force Interrupt in the middle of WRITE TRACK: what was written stays on the disk and is indexed (the index no
/// longer describes the old layout), the track is dirty, the controller holds no pointer into it
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_ForceInterrupt_KeepsAndIndexesWrittenPart)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);
    track->markClean();

    // One 256-byte sector numbered #42, then gap: the interrupt comes after it
    std::vector<uint8_t> stream;
    appendFieldStart(stream, 80);
    stream.insert(stream.end(), {0xFE, 0x00, 0x00, 0x42, 0x01, 0xF7});
    appendFieldStart(stream, 22);
    stream.push_back(0xFB);
    stream.insert(stream.end(), 256, 0x77);
    stream.push_back(0xF7);
    stream.insert(stream.end(), 40, 0x4E);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, stream, 1000);
    ASSERT_NE(fdc._state, WD1793::S_IDLE);

    fdc.cmdForceInterrupt(0xD0);

    EXPECT_EQ(fdc._state, WD1793::S_IDLE);
    EXPECT_EQ(fdc._writeTrackTarget, nullptr);
    EXPECT_EQ(fdc._rawDataBuffer, nullptr);
    EXPECT_TRUE(track->isDirty());
    ASSERT_GE(track->sectorCount(), 1u);
    EXPECT_EQ(track->getRawSector(0)->number(), 0x42) << "the index describes the written part";
    EXPECT_TRUE(track->getRawSector(0)->dataCrcValid);
}

/// Force Interrupt in the middle of WRITE SECTOR: the bytes written so far are on the disk without their CRC
TEST_F(WD1793_UniversalTrack_Test, WriteSector_ForceInterrupt_LeavesDataCrcError)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);
    track->markClean();

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    fdc._sectorRegister = 1;
    issue(fdc, 0xA0);
    runWriteUntilIdle(fdc, std::vector<uint8_t>(100, 0x99), 1000);
    ASSERT_NE(fdc._state, WD1793::S_IDLE) << "the sector is half written";

    DiskImage::Sector* sector = fdc._currentSector;
    ASSERT_NE(sector, nullptr);
    fdc.cmdForceInterrupt(0xD0);

    EXPECT_EQ(fdc._currentSector, nullptr);
    EXPECT_FALSE(sector->dataCrcValid) << "the CRC was never written";
    EXPECT_EQ(sector->data[0], 0x99);
    EXPECT_TRUE(track->isDirty());
}

/// A format runs on drive A, the program selects drive B, the disk in A is replaced and freed (a media change lands
/// at a frame boundary whatever the controller does). The controller must let go of A's stream: the format went on
/// writing into the freed image (heap use after free; on Windows a heap fail-fast kills the process without a dump)
TEST_F(WD1793_UniversalTrack_Test, DiskChange_InCommandDrive_NotSelected_DropsPointers)
{
    auto first = std::make_unique<DiskImage>(1, 1);
    DiskImage second(1, 1);

    WD1793TestCUT fdc(_context);
    prepare(fdc, *first, 0);
    fdc.getDrive()->setMotor(true);
    fdc.processWD93Command(0xF0);  // through the dispatcher: it notes the command's drive
    std::vector<uint8_t> gap(40, 0x4E);
    runWriteUntilIdle(fdc, gap, 1000);
    ASSERT_NE(fdc._state, WD1793::S_IDLE);
    ASSERT_NE(fdc._rawDataBuffer, nullptr);

    fdc.selectDrive(1);
    FDD* driveA = _context->coreState.diskDrives[0];
    driveA->insertDisk(&second);
    first.reset();

    EXPECT_EQ(fdc._rawDataBuffer, nullptr);
    EXPECT_EQ(fdc._writeTrackTarget, nullptr);
    EXPECT_EQ(fdc._currentSector, nullptr);

    // The command ends on its next steps without touching the freed stream
    waitIdle(fdc);
    EXPECT_EQ(fdc._state, WD1793::S_IDLE);
}

/// A change in a drive no command used keeps the running command's pointers
TEST_F(WD1793_UniversalTrack_Test, DiskChange_InOtherDrive_KeepsRunningCommand)
{
    DiskImage image(1, 1);
    DiskImage other(1, 1);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);
    fdc.processWD93Command(0xF0);
    std::vector<uint8_t> gap(40, 0x4E);
    runWriteUntilIdle(fdc, gap, 1000);
    ASSERT_NE(fdc._rawDataBuffer, nullptr);

    _context->coreState.diskDrives[2]->insertDisk(&other);
    EXPECT_NE(fdc._rawDataBuffer, nullptr);
    _context->coreState.diskDrives[2]->ejectDisk();
}

/// endregion </Pointers into a stream a command replaces>

/// region <WRITE TRACK past the image geometry (ZF6 mastering, FDC-03)>

/// WT-11: WRITE TRACK on a cylinder the image does not have grows the image instead of reporting Record Not Found
/// (bit 4 is always 0 for WRITE TRACK; a real disk has a track there). Tracks in between come out erased,
/// existing tracks keep their address, and the drive's mechanical end (86) is the limit
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_PastLastCylinder_GrowsImage)
{
    DiskImage image(80, 2);
    DiskImage::Track* first = image.getTrack(0);
    const std::vector<uint8_t> stream = formatStream(Spec::trdos(), 80, 0, 0x00);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 80);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, stream, 1000);
    waitIdle(fdc);

    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTRDY);
    EXPECT_EQ(image.getCylinders(), 81);
    EXPECT_TRUE(image.isDirty());
    EXPECT_EQ(image.getTrack(0), first) << "existing tracks do not move";
    ASSERT_NE(image.getTrackForCylinderAndSide(80, 0), nullptr);
    EXPECT_EQ(image.getTrackForCylinderAndSide(80, 0)->sectorCount(), 16u);
    EXPECT_EQ(image.getTrackForCylinderAndSide(80, 1)->sectorCount(), 0u) << "the other side is erased";

    // Cylinder 85: 81..84 come out erased - READ ADDRESS on 83 finds nothing
    fdc._selectedDrive->setTrack(85);
    fdc._trackRegister = 85;
    issue(fdc, 0xF0);
    runWriteUntilIdle(fdc, formatStream(Spec::trdos(), 85, 0, 0x00), fdc._time + 100);
    waitIdle(fdc);
    EXPECT_EQ(image.getCylinders(), 86);
    EXPECT_EQ(image.getTrackForCylinderAndSide(85, 0)->sectorCount(), 16u);
    for (uint8_t c = 81; c < 85; c++)
        EXPECT_EQ(image.getTrackForCylinderAndSide(c, 0)->sectorCount(), 0u) << int(c);

    fdc._selectedDrive->setTrack(83);
    fdc._trackRegister = 83;
    issue(fdc, 0xC0);
    EXPECT_TRUE(runReadUntilIdle(fdc, fdc._time + 100).empty());
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);

    // Position 86 is the drive's mechanical end, past any cylinder: no track, the image stays at 86
    fdc._selectedDrive->setTrack(86);
    fdc._trackRegister = 86;
    issue(fdc, 0xF0);
    waitIdle(fdc);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTRDY);
    EXPECT_EQ(image.getCylinders(), 86);
}

/// endregion </WRITE TRACK past the image geometry>


/// region <READ ADDRESS>

/// READ ADDRESS returns the next ID field under the head (rotational position) and copies its
/// cylinder into the sector register; consecutive calls walk the physical (interleave) order
TEST_F(WD1793_UniversalTrack_Test, ReadAddress_ReturnsNextIdUnderHead_AndCopiesCylinder)
{
    const uint8_t interleave[16] = {1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15, 8, 16};
    DiskImage image(10, 1);
    DiskImage::Track* track = image.getTrackForCylinderAndSide(7, 0);
    track->formatTrack(7, 0, Spec::trdos(interleave, 16));

    // Head position 500 bytes past the index: physical sectors 0 (IDAM @25) and 1 (@413) are behind the head,
    // the next ID field is physical sector 2 (@801) which carries number 2 in the 1:2 interleave
    const size_t period = WD1793::DISK_ROTATION_PERIOD_TSTATES;
    const size_t startClk = period * 10 + (period * 500) / 6250;

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 7);
    fdc._time = startClk;
    fdc.prolongFDDMotorRotation();
    fdc._sectorRegister = 0xEE;
    issue(fdc, 0xC0);

    std::vector<uint8_t> id = runReadUntilIdle(fdc, startClk);

    ASSERT_EQ(id.size(), 6u) << "C H R N CRC1 CRC2";
    EXPECT_EQ(id[0], 7) << "cylinder";
    EXPECT_EQ(id[1], 0) << "head";
    EXPECT_EQ(id[2], 2) << "sector number of the next ID field under the head";
    EXPECT_EQ(id[3], 1) << "size code";
    DiskImage::Sector* expected = track->getRawSector(2);
    EXPECT_EQ(id[4], track->rawData()[expected->idamOffset + 5]);
    EXPECT_EQ(id[5], track->rawData()[expected->idamOffset + 6]);
    EXPECT_EQ(fdc._sectorRegister, 7) << "track address of the ID field is written into the sector register";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND);

    // The command took at least the rotational distance to the ID field (801 - 500 = 301 byte cells)
    const size_t elapsed = fdc._time - startClk;
    EXPECT_GE(elapsed, 301 * WD1793::WD93_TSTATES_PER_FDC_BYTE);
}

/// READ ADDRESS with a bad ID CRC still transfers the bytes and sets CRC ERROR
TEST_F(WD1793_UniversalTrack_Test, ReadAddress_BadIdCrc_SetsCrcError)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);
    track->getRawSector(0)->id->id_crc ^= 0xFFFF;
    track->reindex();

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    const size_t startClk = WD1793::DISK_ROTATION_PERIOD_TSTATES * 3;  // head at the index -> first ID field
    fdc._time = startClk;
    fdc.prolongFDDMotorRotation();
    issue(fdc, 0xC0);

    std::vector<uint8_t> id = runReadUntilIdle(fdc, startClk);
    ASSERT_EQ(id.size(), 6u);
    EXPECT_EQ(id[2], 1);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_CRCERR);
}

/// READ ADDRESS on an unformatted track ends with Record Not Found
TEST_F(WD1793_UniversalTrack_Test, ReadAddress_UnformattedTrack_ReturnsRNF)
{
    DiskImage image(1, 1);
    image.getTrack(0)->resizeRaw(6250);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    issue(fdc, 0xC0);

    std::vector<uint8_t> id = runReadUntilIdle(fdc, 1000);
    EXPECT_TRUE(id.empty());
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_EQ(fdc._state, WD1793::S_IDLE);
}

/// endregion </READ ADDRESS>

/// region <Rotational latency (Type II)>

/// A Type II command waits for the data field to pass under the head before the first byte is transferred.
/// The test loop steps in 100 T-state increments, so per-byte quantisation is the same for both measurements
/// and cancels out in the difference.
TEST_F(WD1793_UniversalTrack_Test, ReadSector_ChargesRotationalLatency)
{
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);
    const size_t period = WD1793::DISK_ROTATION_PERIOD_TSTATES;
    const size_t startClk = period * 4;  // Head at the index (start of a revolution)

    auto timeRead = [&](uint8_t sectorNo) -> size_t
    {
        WD1793TestCUT fdc(_context);
        prepare(fdc, image, 0);
        fdc._time = startClk;
        fdc.prolongFDDMotorRotation();
        fdc._sectorRegister = sectorNo;
        issue(fdc, 0x80);
        std::vector<uint8_t> read = runReadUntilIdle(fdc, startClk);
        EXPECT_EQ(read.size(), 256u);
        size_t elapsed = fdc._time - startClk;
        fdc.getDrive()->ejectDisk();
        return elapsed;
    };

    const size_t t1 = timeRead(1);
    const size_t t12 = timeRead(12);

    const size_t latencyBytes = track->getSector(11)->dataOffset - track->getSector(0)->dataOffset;  // 11 x 388
    const size_t expected = latencyBytes * WD1793::WD93_TSTATES_PER_FDC_BYTE;
    EXPECT_GE(t12, t1 + expected - 200);
    EXPECT_LE(t12, t1 + expected + 200);

    // Sector 1 itself starts after its own data offset (70 bytes) plus the byte cell quantisation of the loop
    EXPECT_GE(t1, (70 + 256) * WD1793::WD93_TSTATES_PER_FDC_BYTE);
    EXPECT_LT(t1, (70 + 256 + 2) * 3 * 100 + 70 * WD1793::WD93_TSTATES_PER_FDC_BYTE);
}

/// Record Not Found comes at the 6th index pulse, and the status bit is not visible before it
TEST_F(WD1793_UniversalTrack_Test, ReadSector_NotFound_TakesSearchRevolutions)
{
    DiskImage image(1, 1);
    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc._sectorRegister = 20;
    issue(fdc, 0x80);

    const size_t sixthIndex = 6 * WD1793::DISK_ROTATION_PERIOD_TSTATES;
    size_t clk = 1000;
    for (; clk < sixthIndex - 1000; clk += 1000)
    {
        fdc._time = clk;
        fdc.process();
    }
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_BUSY);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND) << "still searching";

    std::vector<uint8_t> read = runReadUntilIdle(fdc, clk);
    EXPECT_TRUE(read.empty());
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_NEAR(static_cast<double>(fdc._time), static_cast<double>(sixthIndex), 2000.0);
}

/// endregion </Rotational latency>

/// region <FM (single density)>

/// F3: FM track read with the controller in single density: 128-byte sector, 64 us byte cell
TEST_F(WD1793_UniversalTrack_Test, ReadSector_Fm)
{
    DiskImage image(1, 1, Spec::ibm3740());
    DiskImage::Track* track = image.getTrack(0);
    ASSERT_EQ(track->encoding(), DiskImage::Encoding::FM);
    ASSERT_EQ(track->sectorCount(), 16u);

    std::vector<uint8_t> pattern(128);
    for (size_t i = 0; i < 128; i++) pattern[i] = static_cast<uint8_t>(0x80 + i);
    track->writeSectorData(6, pattern.data(), pattern.size());  // sector 7

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0, false, true);
    EXPECT_EQ(fdc.controllerEncoding(), DiskImage::Encoding::FM);
    EXPECT_EQ(fdc.byteCellTStates(*track), 2u * WD1793::WD93_TSTATES_PER_FDC_BYTE);

    fdc._sectorRegister = 7;
    issue(fdc, 0x80);
    std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);

    EXPECT_EQ(read, pattern);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
    EXPECT_EQ(fdc._tstatesPerByte, 2u * WD1793::WD93_TSTATES_PER_FDC_BYTE);
}

/// F4: a density mismatch between controller and track means no address mark is recognised => RNF
TEST_F(WD1793_UniversalTrack_Test, DensityMismatch_ReturnsRNF)
{
    DiskImage image(2, 1);
    image.getTrack(1)->formatTrack(1, 0, Spec::ibm3740());  // cylinder 1 is FM, cylinder 0 is MFM

    // MFM controller on the FM track
    {
        WD1793TestCUT fdc(_context);
        prepare(fdc, image, 1, false, false);
        fdc._sectorRegister = 1;
        issue(fdc, 0x80);
        std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);
        EXPECT_TRUE(read.empty());
        EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);

        // READ ADDRESS sees nothing either
        issue(fdc, 0xC0);
        read = runReadUntilIdle(fdc, fdc._time + 1000);
        EXPECT_TRUE(read.empty());
        EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
        fdc.getDrive()->ejectDisk();
    }

    // FM controller on the MFM track
    {
        WD1793TestCUT fdc(_context);
        prepare(fdc, image, 0, false, true);
        fdc._sectorRegister = 1;
        issue(fdc, 0x80);
        std::vector<uint8_t> read = runReadUntilIdle(fdc, 1000);
        EXPECT_TRUE(read.empty());
        EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_NOTFOUND);
        fdc.getDrive()->ejectDisk();
    }
}

/// F5: a CPU-side single density format through WRITE TRACK equals the model's FM formatter byte for byte
TEST_F(WD1793_UniversalTrack_Test, WriteTrack_Fm_MatchesFormatter)
{
    DiskImage image(1, 1);                       // Starts as an MFM TR-DOS track
    DiskImage::Track* track = image.getTrack(0);

    Spec spec = Spec::ibm3740();
    std::vector<uint8_t> stream = formatStreamFM(spec, 0, 0, 0xE5);
    ASSERT_EQ(stream.size(), 3125u);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0, false, true);
    fdc.getDrive()->setMotor(true);
    issue(fdc, 0xF0);

    size_t written = runWriteUntilIdle(fdc, stream, 1000);
    waitIdle(fdc);
    EXPECT_GT(written, 3000u);

    EXPECT_EQ(track->encoding(), DiskImage::Encoding::FM) << "track re-formatted in single density";
    EXPECT_EQ(track->rawSize(), 3125u);
    ASSERT_EQ(track->sectorCount(), 16u);
    EXPECT_NE(track->indexMarkOffset(), DiskImage::Sector::NO_OFFSET);
    EXPECT_TRUE(track->isRawTrackDirty());

    // Reference: the formatter's own FM layout
    DiskImage reference(1, 1, spec);
    DiskImage::Track* ref = reference.getTrack(0);
    ASSERT_EQ(ref->rawSize(), track->rawSize());
    EXPECT_EQ(std::memcmp(ref->rawData(), track->rawData(), track->rawSize()), 0) << "stream differs from formatter";
    EXPECT_EQ(ref->clockBitmap(), track->clockBitmap()) << "clock marks differ from formatter";

    for (size_t i = 0; i < 16; i++)
    {
        DiskImage::Sector* sector = track->getRawSector(i);
        EXPECT_EQ(sector->dataSize, 128);
        EXPECT_TRUE(sector->idCrcValid) << "F7 in FM presets 0xFFFF at the mark";
        EXPECT_TRUE(sector->dataCrcValid);
        EXPECT_TRUE(track->clockMark(sector->idamOffset));
        EXPECT_TRUE(track->clockMark(sector->damOffset));
    }

    // Read one sector back in single density
    fdc._sectorRegister = 9;
    issue(fdc, 0x80);
    std::vector<uint8_t> read = runReadUntilIdle(fdc, fdc._time + 1000);
    EXPECT_EQ(read.size(), 128u);
    EXPECT_TRUE(std::all_of(read.begin(), read.end(), [](uint8_t b) { return b == 0xE5; }));
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
}

/// endregion </FM>

/// region <Flaky sectors (FlakySectorEmulator)>

TEST_F(WD1793_UniversalTrack_Test, FlakySector_WeakIdamVisibleExactlyOneInFourRevolutions)
{
    // A weak ID Address Mark: the sector appears on exactly one revolution in every window of four
    // (the WD1793 datasheet ID-search window), with a phase fixed by the sector's position
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrackForCylinderAndSide(0, 0);
    track->formatTrack(0, 0, Spec::trdos());

    const DiskImage::Sector* sector = track->findSector(5);  // ID number 5 (getSector() is 0-based logical!)
    ASSERT_NE(sector, nullptr);
    for (size_t i = 0; i < 6; i++) track->setWeakByte(sector->idamOffset + i, true);

    size_t visibleTotal = 0;
    for (size_t revolution = 0; revolution < 16; revolution++)
    {
        const bool visible = FlakySectorEmulator::findSector(*track, 0, 0, 5, 0, revolution) != nullptr;
        if (visible) visibleTotal++;
        EXPECT_EQ(visible, FlakySectorEmulator::isIdamVisible(*track, *sector, revolution)) << "revolution " << revolution;
    }
    EXPECT_EQ(visibleTotal, 4u) << "exactly one visible revolution per four";

    // Every window of 4 consecutive revolutions contains exactly one hit: a search that keeps
    // retrying cannot miss within the datasheet window
    for (size_t start = 0; start + 4 <= 16; start++)
    {
        size_t windowHits = 0;
        for (size_t revolution = start; revolution < start + 4; revolution++)
        {
            if (FlakySectorEmulator::findSector(*track, 0, 0, 5, 0, revolution) != nullptr) windowHits++;
        }
        EXPECT_EQ(windowHits, 1u) << "window starting at revolution " << start;
    }

    // Solid sectors ignore the revolution counter entirely
    for (size_t revolution = 0; revolution < 8; revolution++)
    {
        EXPECT_NE(FlakySectorEmulator::findSector(*track, 0, 0, 6, 0, revolution), nullptr) << "revolution " << revolution;
    }
}

TEST_F(WD1793_UniversalTrack_Test, FlakySector_WeakDataMutatesPerRead)
{
    // Weak data byte: deterministic per clock (TTD replay), different across clocks
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrackForCylinderAndSide(0, 0);
    track->formatTrack(0, 0, Spec::trdos());

    const DiskImage::Sector* sector = track->findSector(7);
    ASSERT_NE(sector, nullptr);

    // Solid byte: never touched
    uint8_t solid = sector->data[0];
    FlakySectorEmulator::mutateWeakDataByte(*track, sector->dataOffset, 12345, solid);
    EXPECT_EQ(solid, sector->data[0]);

    // Weak byte: same clock repeats, different clock gives different garbage
    track->setWeakByte(sector->dataOffset, true);
    uint8_t a = 0, b = 0, c = 0;
    FlakySectorEmulator::mutateWeakDataByte(*track, sector->dataOffset, 1000, a);
    FlakySectorEmulator::mutateWeakDataByte(*track, sector->dataOffset, 1000, b);
    FlakySectorEmulator::mutateWeakDataByte(*track, sector->dataOffset, 1100, c);
    EXPECT_EQ(a, b) << "same clock, same result (TTD replay)";
    EXPECT_NE(a, c) << "different clock, different garbage";
    EXPECT_NE(a, sector->data[0]);
}

TEST_F(WD1793_UniversalTrack_Test, FlakySector_ReadThroughController_BytesDifferAndCrcErr)
{
    // End to end through the FDC: a weak-marked, CRC-bad data field delivers different bytes on
    // every read and raises CRCERR - the fuzzy-data (acetone spot) shape of the VORON1 protection
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrackForCylinderAndSide(0, 0);
    track->formatTrack(0, 0, Spec::trdos());

    track->findSector(3)->data[7] ^= 0xFF;  // stored data no longer matches its CRC
    track->reindex();
    const DiskImage::Sector* damaged = track->findSector(3);  // reindex rebuilds the sector index
    ASSERT_NE(damaged, nullptr);
    EXPECT_FALSE(damaged->dataCrcValid);
    for (size_t i = 0; i < damaged->dataSize; i++) track->setWeakByte(damaged->dataOffset + i, true);

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);

    fdc._sectorRegister = 3;
    issue(fdc, 0x80);  // Read Sector
    std::vector<uint8_t> first = runReadUntilIdle(fdc, fdc._time + 1000);
    EXPECT_EQ(first.size(), 256u);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_CRCERR) << "stored data CRC is wrong";

    fdc._sectorRegister = 3;
    issue(fdc, 0x80);
    std::vector<uint8_t> second = runReadUntilIdle(fdc, fdc._time + 1000);
    EXPECT_EQ(second.size(), 256u);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_CRCERR);
    EXPECT_NE(first, second) << "weak data must read differently on the next pass";

    // A solid neighbour sector on the same (weak-carrying) track still reads its exact stored bytes
    const DiskImage::Sector* solidSector = track->findSector(4);
    fdc._sectorRegister = 4;
    issue(fdc, 0x80);
    std::vector<uint8_t> solid = runReadUntilIdle(fdc, fdc._time + 1000);
    EXPECT_EQ(solid.size(), 256u);
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_CRCERR);
    EXPECT_EQ(solid, std::vector<uint8_t>(solidSector->data, solidSector->data + solidSector->dataSize));
}

/// endregion </Flaky sectors (FlakySectorEmulator)>



/// region <ZX Format 6 mastering, end to end (R-06)>
/// The mastering programs (FORMATZF, F43, F1, PF7) are not available: the test replays what they leave on the disk,
/// command by command through the controller, and checks the result against the sector tables of the original
/// diskette dump ZXF61_O.FDI (not in the repository; its figures are below). The layout of every track there:
/// 10 x 4E, then per sector 12 x 00, A1 A1 A1 (F5), the ID field, 22 x 4E, 12 x 00, A1 A1 A1, FB, data, CRC,
/// 70 x 4E; 6250 bytes per revolution. Track 0: TR-DOS 16 x 256. Tracks 2..118: 5 x 1K, R = 0..4 (some rotated).
/// Tracks 1 and 119: 4 x 1K, R = 0..3, then the key sector C=#A4 H=#42 R=#F7 N=#F7 written by "FE A4 F7 F7 F7"
/// (CRC, literal F7, CRC). The dump's tracks 120..159 repeat track 119 (the dumper ran past the laid-out part).

namespace
{
    constexpr size_t kZxfTracks = 120;                            // Physical tracks the mastering lays out
    constexpr uint8_t kZxfCylinders = 83;                         // Geometry of the original dump
    constexpr size_t kZxfIdam1K[5] = {25, 1181, 2337, 3493, 4649};
    constexpr uint8_t kZxfKeyFill = 0xAA;                         // The key sector's data on track 119

    /// First sector number on the 5 x 1K tracks whose order is rotated in ZXF61_O.FDI (0 elsewhere)
    uint8_t ZxfFirstSector(size_t track)
    {
        switch (track)
        {
            case 3: case 24: case 28: case 38: case 39: case 59: case 63: case 64: case 72: case 75: case 100: case 108:
                return 1;
            case 30: return 2;
            case 90: return 3;
            default: return 0;
        }
    }

    bool ZxfKeyTrack(size_t track) { return track == 1 || track == kZxfTracks - 1; }

    /// One sector the way the mastering stream writes it: sync, ID (or the raw key ID bytes), gap 2, data, gap 3
    void ZxfAppendSector(std::vector<uint8_t>& out, const std::vector<uint8_t>& id, size_t size, uint8_t fill)
    {
        out.insert(out.end(), 12, 0x00);
        out.insert(out.end(), 3, 0xF5);
        out.insert(out.end(), id.begin(), id.end());
        out.insert(out.end(), 22, 0x4E);
        out.insert(out.end(), 12, 0x00);
        out.insert(out.end(), 3, 0xF5);
        out.push_back(0xFB);
        out.insert(out.end(), size, fill);
        out.push_back(0xF7);
        out.insert(out.end(), 70, 0x4E);
    }

    /// WRITE TRACK source of physical track @p track (cylinder track / 2, side track % 2)
    std::vector<uint8_t> ZxfTrackStream(size_t track)
    {
        const uint8_t c = static_cast<uint8_t>(track / 2);
        const uint8_t h = static_cast<uint8_t>(track % 2);
        const uint8_t fill = track == kZxfTracks - 1 ? 0x00 : static_cast<uint8_t>(track);
        std::vector<uint8_t> out(10, 0x4E);
        if (track == 0)
        {
            for (uint8_t r = 1; r <= 16; r++)
                ZxfAppendSector(out, {0xFE, c, h, r, 0x01, 0xF7}, 256, 0x00);
        }
        else if (ZxfKeyTrack(track))
        {
            for (uint8_t r = 0; r < 4; r++)
                ZxfAppendSector(out, {0xFE, c, h, r, 0x03, 0xF7}, 1024, fill);
            ZxfAppendSector(out, {0xFE, 0xA4, 0xF7, 0xF7, 0xF7}, 1024, track == 1 ? fill : kZxfKeyFill);
        }
        else
        {
            for (uint8_t i = 0; i < 5; i++)
                ZxfAppendSector(out, {0xFE, c, h, static_cast<uint8_t>((ZxfFirstSector(track) + i) % 5), 0x03, 0xF7},
                                1024, fill);
        }
        while (out.size() < 6400) out.push_back(0x4E);
        return out;
    }

    /// The sector table of a track as the dump comparison sees it
    struct ZxfSector
    {
        uint8_t c, h, r, n;
        size_t idam;
        size_t size;
        bool idCrcValid, dataCrcValid, deleted;
        uint16_t dataCrc;
        bool operator==(const ZxfSector&) const = default;
    };

    std::vector<ZxfSector> ZxfTable(DiskImage::Track* track)
    {
        std::vector<ZxfSector> table;
        for (size_t i = 0; track && i < track->sectorCount(); i++)
        {
            const DiskImage::Sector* s = track->getRawSector(i);
            table.push_back({s->cylinder(), s->head(), s->number(), s->sizeCode(), s->idamOffset, s->dataSize,
                             s->idCrcValid, s->dataCrcValid, s->deleted, s->dataCRC()});
        }
        return table;
    }

    /// ZXF61_O.FDI's layout of physical track @p track: C H R raw-N, IDAM offset, size, both CRCs valid
    void ExpectZxfReferenceLayout(DiskImage& image, size_t track, const char* where)
    {
        const uint8_t c = static_cast<uint8_t>(track / 2);
        const uint8_t h = static_cast<uint8_t>(track % 2);
        const std::vector<ZxfSector> table = ZxfTable(image.getTrackForCylinderAndSide(c, h));
        SCOPED_TRACE(StringHelper::Format("%s, track %zu", where, track));
        ASSERT_EQ(table.size(), track == 0 ? 16u : 5u);
        for (size_t i = 0; i < table.size(); i++)
        {
            const ZxfSector& s = table[i];
            const bool key = ZxfKeyTrack(track) && i == 4;
            EXPECT_EQ(s.c, key ? 0xA4 : c) << i;
            EXPECT_EQ(s.h, key ? 0x42 : h) << i;
            EXPECT_EQ(s.r, track == 0 ? i + 1 : key ? 0xF7 : ZxfKeyTrack(track) ? i : (ZxfFirstSector(track) + i) % 5) << i;
            EXPECT_EQ(s.n, track == 0 ? 0x01 : key ? 0xF7 : 0x03) << i;
            EXPECT_EQ(s.idam, track == 0 ? 25 + 388 * i : kZxfIdam1K[i]) << i;
            EXPECT_EQ(s.size, track == 0 ? 256u : 1024u) << i;
            EXPECT_TRUE(s.idCrcValid) << i;
            EXPECT_TRUE(s.dataCrcValid) << i;
            EXPECT_FALSE(s.deleted) << i;
        }
    }
}

/// E2E-01: an unformatted 83-cylinder disk, every track laid out through WRITE TRACK (FORMATZF + F43), the disk
/// exported to UDI and FDI and read back; then F1 (track 1 rewritten) and PF7 (WRITE SECTOR into the key sector
/// and READ SECTOR back). Each step's sector tables equal the original dump's
TEST_F(WD1793_UniversalTrack_Test, ZxFormat6Mastering_EndToEnd_MatchesOriginalDump)
{
    unrealdisk::BlankFloppySpec blank;
    blank.format = "unformatted";
    blank.cylinders = kZxfCylinders;
    blank.sides = 2;
    std::unique_ptr<DiskImage> created;
    ASSERT_TRUE(unrealdisk::FloppyFormats::CreateBlank(false, blank, created).Ok());
    DiskImage& image = *created;

    WD1793TestCUT fdc(_context);
    prepare(fdc, image, 0);
    fdc.getDrive()->setMotor(true);

    auto seek = [&](size_t track) {
        const uint8_t cylinder = static_cast<uint8_t>(track / 2);
        fdc._selectedDrive->setTrack(cylinder);
        fdc._trackRegister = cylinder;
        fdc._sideUp = (track % 2) != 0;
    };
    auto writeTrack = [&](size_t track) {
        seek(track);
        issue(fdc, 0xF0);
        runWriteUntilIdle(fdc, ZxfTrackStream(track), fdc._time + 100);
        waitIdle(fdc);
        EXPECT_FALSE(fdc._statusRegister & (WD1793::WDS_NOTRDY | WD1793::WDS_WRITEPROTECTED)) << track;
    };

    // FORMATZF + F43: the whole laid-out part in the long tier; otherwise the system track, both key tracks, the
    // rotated orders and the neighbours of the key track
    std::vector<size_t> tracks;
    for (size_t track = 0; track < kZxfTracks; track++)
        if (TestTier::Long() || track <= 3 || track == 30 || track == 90 || track >= kZxfTracks - 2)
            tracks.push_back(track);
    for (size_t track : tracks)
        writeTrack(track);
    ASSERT_EQ(image.getCylinders(), kZxfCylinders);
    for (size_t track : tracks)
    {
        ExpectZxfReferenceLayout(image, track, "after WRITE TRACK");
        EXPECT_EQ(image.getTrackForCylinderAndSide(static_cast<uint8_t>(track / 2), track % 2)->rawSize(), 6250u);
    }
    for (uint8_t c = kZxfTracks / 2; c < kZxfCylinders; c++)
        for (uint8_t h = 0; h < 2; h++)
            EXPECT_EQ(image.getTrackForCylinderAndSide(c, h)->sectorCount(), 0u) << "unformatted past the layout";

    // Track 119 as dumped: raw key ID bytes, data CRCs of the zero sectors and of the key sector
    {
        DiskImage::Track* key = image.getTrackForCylinderAndSide(59, 1);
        const uint8_t expected[] = {0xFE, 0xA4, 0x42, 0xF7, 0xF7, 0x9F, 0xF8};
        EXPECT_EQ(std::memcmp(key->rawData() + kZxfIdam1K[4], expected, sizeof(expected)), 0);
        for (size_t i = 0; i < 4; i++)
            EXPECT_EQ(key->getRawSector(i)->dataCRC(), 0x2227) << i;
        EXPECT_EQ(key->getRawSector(4)->dataCRC(), 0xDAA7);
    }

    // Export and read back: UDI keeps the stream, FDI the sector tables
    for (const char* name : {"zxf6-mastering.udi", "zxf6-mastering.fdi"})
    {
        const std::string path = TestPathHelper::GetUniqueTestScratchPath(name);
        const unrealdisk::FloppySaveResult saved = unrealdisk::FloppyFormats::Save({}, image, path, false);
        ASSERT_TRUE(saved.saved) << name << ": " << saved.reason;
        EXPECT_FALSE(saved.retargeted) << name;
        std::unique_ptr<DiskImage> loaded;
        std::string format;
        ASSERT_TRUE(unrealdisk::FloppyFormats::Load({}, path, loaded, format).Ok()) << name;
        EXPECT_EQ(loaded->getCylinders(), kZxfCylinders) << name;
        for (size_t track = 0; track < kZxfCylinders * 2u; track++)
        {
            const uint8_t c = static_cast<uint8_t>(track / 2);
            const uint8_t h = static_cast<uint8_t>(track % 2);
            EXPECT_EQ(ZxfTable(loaded->getTrackForCylinderAndSide(c, h)), ZxfTable(image.getTrackForCylinderAndSide(c, h)))
                << name << ", track " << track;
        }
        ExpectZxfReferenceLayout(*loaded, kZxfTracks - 1, name);
    }

    // F1: track 1 laid out again, then its four 1K sectors written through WRITE SECTOR
    writeTrack(1);
    for (uint8_t r = 0; r < 4; r++)
    {
        fdc._trackRegister = 0;
        fdc._sectorRegister = r;
        issue(fdc, 0xA0);
        std::vector<uint8_t> payload(1024);
        for (size_t i = 0; i < payload.size(); i++) payload[i] = static_cast<uint8_t>(i * 13 + r);
        EXPECT_EQ(runWriteUntilIdle(fdc, payload, fdc._time + 100), 1024u) << int(r);
        waitIdle(fdc);
        EXPECT_FALSE(fdc._statusRegister & (WD1793::WDS_NOTFOUND | WD1793::WDS_CRCERR)) << int(r);
    }
    ExpectZxfReferenceLayout(image, 1, "after F1");

    // PF7 on track 119: READ ADDRESS sees the key ID; WRITE SECTOR with the track register at #A4, READ SECTOR back
    seek(kZxfTracks - 1);
    bool keyIdSeen = false;
    for (size_t i = 0; i < 5 && !keyIdSeen; i++)
    {
        issue(fdc, 0xC0);
        const std::vector<uint8_t> id = runReadUntilIdle(fdc, fdc._time + 100);
        EXPECT_FALSE(fdc._statusRegister & (WD1793::WDS_CRCERR | WD1793::WDS_NOTFOUND));
        keyIdSeen = id == std::vector<uint8_t>{0xA4, 0x42, 0xF7, 0xF7, 0x9F, 0xF8};
    }
    EXPECT_TRUE(keyIdSeen) << "READ ADDRESS over one revolution returns the key ID with its CRC";

    fdc._trackRegister = 0xA4;
    fdc._sectorRegister = 0xF7;
    issue(fdc, 0xA0);
    std::vector<uint8_t> payload(1024);
    for (size_t i = 0; i < payload.size(); i++) payload[i] = static_cast<uint8_t>(i ^ 0x5A);
    EXPECT_EQ(runWriteUntilIdle(fdc, payload, fdc._time + 100), 1024u);
    waitIdle(fdc);
    EXPECT_FALSE(fdc._statusRegister & (WD1793::WDS_NOTFOUND | WD1793::WDS_CRCERR));

    fdc._sectorRegister = 0xF7;
    issue(fdc, 0x80);
    EXPECT_EQ(runReadUntilIdle(fdc, fdc._time + 100), payload);
    EXPECT_FALSE(fdc._statusRegister & (WD1793::WDS_NOTFOUND | WD1793::WDS_CRCERR));
    ExpectZxfReferenceLayout(image, kZxfTracks - 1, "after PF7");
}

/// endregion </ZX Format 6 mastering, end to end (R-06)>
