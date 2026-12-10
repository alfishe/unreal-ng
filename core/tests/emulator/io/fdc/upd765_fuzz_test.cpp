#include "emulator/io/fdc/upd765.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "_helpers/testtier.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/diskimage.h"
#include "emulator/io/fdc/fdd.h"

/// uPD765A fuzzing, the +3 controller's counterpart of wd1793_fuzz_test.cpp (long tier: UNREAL_LONG_TESTS=1; seeds,
/// replay and tracing: UNREAL_FDC_FUZZ_*, docs/emulator/environment-variables.md).
///
/// Drives the controller only through what a Z80 program can do - #2FFD (main status), #3FFD (data), the motor bit of
/// #1FFD - with random command bytes and whole commands of every kind (parameters biased towards what a disk holds),
/// execution-phase bytes served or left waiting (FORMAT TRACK fed random ID fields), result bytes read or not, the time
/// between accesses random from one byte cell to several revolutions. Mixed in: TTD state round trips in the middle of
/// a command, a disk swap in either drive with the old image freed (as the media manager frees it), a reset, host
/// writes into the image under a running command. Every 64 steps every image must be consistent: each indexed ID and
/// data field inside its own track stream, at most 86 cylinders. Run it in an ASan build (tools/sanitize/configure.sh
/// asan): a stray access then stops the run with a report.

namespace
{
/// A disk of one of the layouts a +3 meets: +3DOS, a TR-DOS image, a mixed / unformatted one
std::unique_ptr<DiskImage> MakeImage(std::mt19937& rng)
{
    const uint8_t cylinders = static_cast<uint8_t>(rng() % 2 ? 40 : 30 + rng() % 57);
    const uint8_t sides = static_cast<uint8_t>(1 + rng() % 2);
    std::unique_ptr<DiskImage> image;
    switch (rng() % 4)
    {
        case 0:
            image = std::make_unique<DiskImage>(cylinders, sides);  // TR-DOS layout
            break;
        case 1:
            image = std::make_unique<DiskImage>(cylinders, sides, DiskImage::TrackFormatSpec::plusD());
            break;
        default:
            image = std::make_unique<DiskImage>(cylinders, sides, DiskImage::TrackFormatSpec::plus3());
            break;
    }
    if (rng() % 8 == 0)
        image->eraseAll();  // unformatted: no address marks
    return image;
}

/// The action of a fuzz step from a roll 0..99 (weights: the upper bounds below; the rest is the last action)
int Action(uint32_t roll)
{
    static const uint32_t upper[] = {4, 19, 54, 64, 84, 88, 90, 92, 94};
    int action = 0;
    while (action < static_cast<int>(sizeof(upper) / sizeof(upper[0])) && roll > upper[action]) action++;
    return action;
}
}  // namespace

class UPD765_Fuzz_Test : public ::testing::Test
{
protected:
    EmulatorContext* _context = nullptr;
    FDD* _drives[UPD765::DRIVES] = {};

    void SetUp() override
    {
        _context = new EmulatorContext(LoggerLevel::LogError);
        _context->pModuleLogger->TurnOffLoggingForAll();
        _context->emulatorState.base_z80_frequency = 3'500'000;
        for (uint8_t i = 0; i < UPD765::DRIVES; i++)
        {
            _drives[i] = new FDD(_context);
            _context->coreState.diskDrives[i] = _drives[i];
        }
    }

    void TearDown() override
    {
        for (uint8_t i = 0; i < UPD765::DRIVES; i++)
        {
            _context->coreState.diskDrives[i] = nullptr;
            delete _drives[i];
            _drives[i] = nullptr;
        }
        delete _context;
        MessageCenter::DisposeDefaultMessageCenter();
    }

    /// Every sector index entry points inside its own track stream; the image stays within the drive's 86 cylinders
    static ::testing::AssertionResult ImageConsistent(DiskImage& image)
    {
        if (image.getCylinders() > MAX_CYLINDERS)
            return ::testing::AssertionFailure() << "image grew to " << int(image.getCylinders()) << " cylinders";
        for (uint8_t c = 0; c < image.getCylinders(); c++)
            for (uint8_t s = 0; s < image.getSides(); s++)
            {
                DiskImage::Track* track = image.getTrackForCylinderAndSide(c, s);
                if (!track)
                    continue;
                const uint8_t* begin = track->rawData();
                const uint8_t* end = begin + track->rawSize();
                for (const DiskImage::Sector& sector : track->sectors())
                {
                    const uint8_t* id = reinterpret_cast<const uint8_t*>(sector.id);
                    if (id < begin || id + 7 > end)
                        return ::testing::AssertionFailure() << "ID field outside track " << int(c) << "/" << int(s);
                    if (sector.hasData && (sector.data < begin || sector.data + sector.dataSize + 2 > end))
                        return ::testing::AssertionFailure() << "data field outside track " << int(c) << "/" << int(s);
                }
            }
        return ::testing::AssertionSuccess();
    }

    /// One fuzz run: steps of random port traffic from a fixed seed (reproducible: the seed is in the failure)
    void RunSeed(uint32_t seed, size_t steps)
    {
        std::mt19937 rng(seed);
        // UNREAL_FDC_FUZZ_TRACE=1: every step on stderr (a sanitizer report then follows the step that caused it)
        static const bool trace = std::getenv("UNREAL_FDC_FUZZ_TRACE") != nullptr;
        if (trace)
            fprintf(stderr, "seed %u\n", seed);
        auto pick = [&rng](uint32_t n) { return static_cast<uint32_t>(rng() % n); };

        std::vector<std::unique_ptr<DiskImage>> images;
        for (uint8_t d = 0; d < UPD765::DRIVES; d++)
        {
            images.push_back(MakeImage(rng));
            _drives[d]->insertDisk(images[d].get());
        }

        UPD765CUT fdc(_context);
        fdc._time = 1000;
        fdc.setMotor(true);
        std::vector<uint8_t> ttdBlob(fdc.TTDStateSize());
        size_t executionReads = 0, executionWrites = 0, results = 0;  // what the traffic reached (shown with TRACE)

        // A parameter byte as a program would send it: mostly what a disk holds (the cylinder the head is on, a sector
        // the layouts have), sometimes any byte
        uint8_t unit = 0;
        auto parameter = [&](size_t index, uint8_t code) -> uint8_t {
            if (pick(5) == 0)
                return static_cast<uint8_t>(rng());
            if (index == 0)  // HD US1 US0
            {
                const uint8_t byte = static_cast<uint8_t>(pick(4) ? (pick(2) << 2) | pick(2) : pick(8));
                unit = byte & 0x03;
                return byte;
            }
            if (code == UPD765::CMD_FORMAT_TRACK)
            {
                static const uint8_t format[] = {2, 9, 0x52, 0xE5};  // N, SC, GPL, D
                const uint8_t typical = format[(index - 1) & 3];
                return pick(2) ? typical : static_cast<uint8_t>(index == 2 ? pick(20) : index == 1 ? pick(4) : rng());
            }
            if (code == UPD765::CMD_SPECIFY)
                return static_cast<uint8_t>(rng());
            switch (index)  // C H R N EOT GPL DTL
            {
                case 1: return pick(4) ? fdc.getPresentCylinder(unit) : static_cast<uint8_t>(pick(45));
                case 2: return static_cast<uint8_t>(pick(4) ? 0 : pick(2));
                case 3: return static_cast<uint8_t>(1 + pick(pick(4) ? 9 : 18));
                case 4: return static_cast<uint8_t>(pick(2) ? 2 : pick(4));
                case 5: return static_cast<uint8_t>(1 + pick(pick(4) ? 9 : 18));
                case 6: return pick(2) ? 0x2A : static_cast<uint8_t>(rng());
                default: return pick(2) ? 0xFF : static_cast<uint8_t>(rng());
            }
        };

        for (size_t step = 0; step < steps; step++)
        {
            SCOPED_TRACE("seed " + std::to_string(seed) + " step " + std::to_string(step));

            const int action = Action(pick(100));
            if (trace)
                fprintf(stderr, "step %zu action %d phase %d state %d msr %02X\n", step, action, int(fdc._phase),
                        int(fdc._state), fdc.readMainStatus());
            switch (action)
            {
                case 0:  // Any byte to the data register, whatever phase
                    fdc.writeData(static_cast<uint8_t>(rng()));
                    break;
                case 1:  // A whole command: a code of every kind, random flags, its parameter bytes
                {
                    static const uint8_t codes[] = {
                        UPD765::CMD_READ_TRACK,         UPD765::CMD_SPECIFY,           UPD765::CMD_SENSE_DRIVE_STATUS,
                        UPD765::CMD_WRITE_DATA,         UPD765::CMD_READ_DATA,         UPD765::CMD_RECALIBRATE,
                        UPD765::CMD_SENSE_INTERRUPT_STATUS, UPD765::CMD_WRITE_DELETED_DATA, UPD765::CMD_READ_ID,
                        UPD765::CMD_READ_DELETED_DATA,  UPD765::CMD_FORMAT_TRACK,      UPD765::CMD_SEEK,
                        UPD765::CMD_SCAN_EQUAL,         UPD765::CMD_SCAN_LOW_OR_EQUAL, UPD765::CMD_SCAN_HIGH_OR_EQUAL};
                    const uint8_t code = codes[pick(sizeof(codes))];
                    const uint8_t flags = static_cast<uint8_t>(pick(3) ? UPD765::CMD_FLAG_MF | (rng() & 0xA0) : rng() & 0xE0);
                    fdc.writeData(static_cast<uint8_t>(code | flags));
                    for (size_t i = 0; i < 8 && (fdc.readMainStatus() & (UPD765::MSR_RQM | UPD765::MSR_DIO)) == UPD765::MSR_RQM &&
                                       fdc.getPhase() == UPD765::PHASE_COMMAND;
                         i++)
                        fdc.writeData(parameter(i, code));
                    break;
                }
                case 2:  // Execution / result phase served as a fast CPU loop serves it
                {
                    const size_t bytes = 1 + pick(pick(2) ? 16 : 2500);  // a few bytes, or whole sectors (each byte cell ~112 T)
                    for (size_t i = 0; i < bytes; i++)
                    {
                        const uint8_t msr = fdc.readMainStatus();
                        if ((msr & UPD765::MSR_RQM) == 0)
                        {
                            fdc._time += 1 + pick(120);
                            fdc.process();
                            continue;
                        }
                        if (msr & UPD765::MSR_DIO)
                        {
                            (msr & UPD765::MSR_EXM ? executionReads : results)++;
                            fdc.readData();
                        }
                        else if ((msr & UPD765::MSR_EXM) && ++executionWrites)
                            fdc.writeData(pick(4) ? static_cast<uint8_t>(pick(pick(2) ? 45 : 10)) : static_cast<uint8_t>(rng()));
                        else
                            break;  // waiting for a command byte
                        fdc._time += 1 + pick(60);
                    }
                    break;
                }
                case 3:  // Status reads and result bytes
                    fdc.readMainStatus();
                    if (fdc.readMainStatus() & UPD765::MSR_DIO)
                        fdc.readData();
                    break;
                case 4:  // Time passes: one byte cell .. 3 revolutions
                {
                    const size_t span = pick(4) ? 1 + pick(400) : 1 + pick(3 * 70000);
                    for (size_t t = 0; t < span; t += 50)
                    {
                        fdc._time += 50;
                        fdc.process();
                    }
                    break;
                }
                case 5:  // TTD: save, run on, restore in the middle of whatever runs
                {
                    fdc.TTDSaveState(ttdBlob.data());
                    const size_t span = pick(3000);
                    for (size_t t = 0; t < span; t += 50)
                    {
                        fdc._time += 50;
                        fdc.process();
                    }
                    fdc.TTDLoadState(ttdBlob.data());
                    break;
                }
                case 6:  // A disk swap in either drive, selected or not: the old image is freed as the emulator frees it
                {
                    const size_t d = pick(UPD765::DRIVES);
                    auto fresh = MakeImage(rng);
                    _drives[d]->insertDisk(fresh.get());
                    images[d] = std::move(fresh);
                    break;
                }
                case 7:  // Motor off / on (#1FFD bit 3)
                    fdc.setMotor(pick(3) != 0);
                    break;
                case 8:  // Reset
                    fdc.reset();
                    fdc.setMotor(true);
                    break;
                default:  // Host side: a sector written into the image, or a track laid out anew, under a running command
                {
                    DiskImage* image = _drives[pick(UPD765::DRIVES)]->getDiskImage();
                    if (!image || image->getCylinders() == 0)
                        break;
                    const uint8_t c = static_cast<uint8_t>(pick(image->getCylinders()));
                    const uint8_t s = static_cast<uint8_t>(pick(image->getSides()));
                    DiskImage::Track* track = image->getTrackForCylinderAndSide(c, s);
                    if (!track)
                        break;
                    if (pick(2))
                    {
                        const std::vector<uint8_t> data(512, static_cast<uint8_t>(rng()));
                        track->writeSectorData(static_cast<uint8_t>(pick(10)), data.data(), data.size());
                    }
                    else
                    {
                        track->formatTrack(c, s, pick(2) ? DiskImage::TrackFormatSpec::plus3() : DiskImage::TrackFormatSpec::trdos());
                    }
                    break;
                }
            }

            if (step % 64 == 0 || step + 1 == steps)
            {
                for (uint8_t d = 0; d < UPD765::DRIVES; d++)
                {
                    DiskImage* image = _drives[d]->getDiskImage();
                    if (image)
                        ASSERT_TRUE(ImageConsistent(*image)) << "drive " << int(d);
                }
            }
        }

        if (trace)
            fprintf(stderr, "seed %u: %zu execution bytes read, %zu written, %zu result bytes\n", seed, executionReads,
                    executionWrites, results);
        for (uint8_t d = 0; d < UPD765::DRIVES; d++)
            _drives[d]->ejectDisk();
    }
};

/// Random port traffic over many seeds; a crash or an inconsistent image names its seed and step
TEST_F(UPD765_Fuzz_Test, PortTrafficKeepsImagesConsistent)
{
    if (!TestTier::Long())
        GTEST_SKIP() << "long tier: set UNREAL_LONG_TESTS=1";

    const char* seedsEnv = std::getenv("UNREAL_FDC_FUZZ_SEEDS");
    // Single-threaded like the WD1793 fuzz: TSan has no race to find in it, 15 seeds there still run the code instrumented
    const uint32_t seeds = seedsEnv ? static_cast<uint32_t>(std::strtoul(seedsEnv, nullptr, 10))
                                    : (TestTier::ThreadSanitizer() ? 15 : 200);
    const char* firstEnv = std::getenv("UNREAL_FDC_FUZZ_FIRST");
    const uint32_t first = firstEnv ? static_cast<uint32_t>(std::strtoul(firstEnv, nullptr, 10)) : 1;
    for (uint32_t seed = first; seed <= seeds; seed++)
    {
        RunSeed(seed, 20000);
        if (HasFatalFailure())
            return;
    }
}
