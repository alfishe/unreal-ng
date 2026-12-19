// The shared MC146818 / DS12887 clock chip (io/rtc/ds12887.h): registers,
// counting, flags, the hybrid time base, NVRAM image and TTD state.
//
// Most tests run the chip on a test-controlled emulated clock: EnterEmulatedTime()
// anchors at host time, and the guest-style set that follows (divider reset,
// SET, write the time registers, release) makes every later read independent
// of the host clock and its time zone. After the release the first update
// comes half a second later (datasheet), so a set clock reads its value until
// now + 0.5 s and ticks on every whole second after that.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <new>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "_helpers/testpathhelper.h"
#include "emulator/io/rtc/ds12887.h"

namespace
{
    constexpr uint64_t kSecond = 1000000;

    /// A chip on a test-driven emulated clock, set to a known instant
    class Rtc
    {
    public:
        explicit Rtc(size_t cells = 128) : chip(cells)
        {
            chip.SetEmulatedClock([this]() { return now; });
            // The session starts at the host's wall time on a whole second: its fraction of a second would put a read
            // before any Set into UIP's last 244 us once in about 4100 runs (PowerOnRegisters read A = 0xA6). Still
            // the host's time: leaving emulated time returns to the host clock
            const int64_t wall = Ds12887::HostCivilMicrosNow();
            chip.SetSessionWall([wall]() { return wall - wall % kSecond; });
            chip.EnterEmulatedTime();
        }

        uint8_t Read(uint8_t index)
        {
            chip.WriteAddress(index);
            return chip.ReadData();
        }

        void Write(uint8_t index, uint8_t value)
        {
            chip.WriteAddress(index);
            chip.WriteData(value);
        }

        /// Set the clock the way a guest does: divider reset, SET, write BCD
        /// registers, release SET, start the divider
        void Set(uint8_t year, uint8_t month, uint8_t day, uint8_t hours, uint8_t minutes, uint8_t seconds)
        {
            Write(Ds12887::kRegA, 0x76);
            Write(Ds12887::kRegB, static_cast<uint8_t>(Read(Ds12887::kRegB) | Ds12887::kBSet));
            Write(Ds12887::kYear, year);
            Write(Ds12887::kMonth, month);
            Write(Ds12887::kDay, day);
            Write(Ds12887::kHours, hours);
            Write(Ds12887::kMinutes, minutes);
            Write(Ds12887::kSeconds, seconds);
            Write(Ds12887::kRegB, static_cast<uint8_t>(Read(Ds12887::kRegB) & ~Ds12887::kBSet));
            Write(Ds12887::kRegA, 0x26);
        }

        Ds12887 chip;
        uint64_t now = 1000 * kSecond;
    };
}  // namespace

/// Regression for the ATM3 (ZX-Evo) non-determinism root cause: the old CMOS
/// class left its cells uninitialized, the BaseConf ROM probes them during
/// boot, and the boot path depended on process memory layout. Construct the
/// chip on top of poisoned storage: every RAM cell must read 0
TEST(Ds12887_Test, ConstructionOverwritesWhateverStorageHeld)
{
    alignas(Ds12887) uint8_t storage[sizeof(Ds12887)];
    std::memset(storage, 0xFF, sizeof(storage));

    Ds12887* chip = new (storage) Ds12887(256);
    for (unsigned index = Ds12887::kFirstRamCell; index < 256; ++index)
    {
        chip->WriteAddress(static_cast<uint8_t>(index));
        ASSERT_EQ(chip->ReadData(), 0) << "cell " << index;
    }
    chip->~Ds12887();
}

TEST(Ds12887_Test, PowerOnRegisters)
{
    Rtc rtc;
    EXPECT_EQ(rtc.Read(Ds12887::kRegA), 0x26) << "divider running, 1024 Hz";
    EXPECT_EQ(rtc.Read(Ds12887::kRegB), 0x02) << "BCD, 24-hour";
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x00);
    EXPECT_EQ(rtc.Read(Ds12887::kRegD), 0x80) << "VRT: battery good";
    rtc.Write(Ds12887::kRegD, 0x00);
    EXPECT_EQ(rtc.Read(Ds12887::kRegD), 0x80) << "D is read-only";
}

/// Fixed time reads the host-local wall time of the instant, frozen
namespace
{
    /// Switch the process time zone for one scope (POSIX TZ string)
    class ScopedTimeZone
    {
    public:
        explicit ScopedTimeZone(const char* tz)
        {
            const char* old = std::getenv("TZ");
            _hadOld = old != nullptr;
            if (_hadOld)
                _old = old;
            Set(tz);
        }
        ~ScopedTimeZone() { Set(_hadOld ? _old.c_str() : nullptr); }

    private:
        static void Set(const char* tz)
        {
#ifdef _WIN32
            _putenv_s("TZ", tz ? tz : "");
            _tzset();
#else
            if (tz)
                setenv("TZ", tz, 1);
            else
                unsetenv("TZ");
            tzset();
#endif
        }
        bool _hadOld = false;
        std::string _old;
    };
}  // namespace

/// A frozen clock shows the instant's UTC wall time on every host: boot tests
/// that print the clock (Sprinter DSS, ZX-Evo BaseConf) must not depend on the
/// machine's time zone
TEST(Ds12887_Test, FixedTimeServesTheUtcInstantInEveryTimeZone)
{
    constexpr time_t kFrozen = 1767268830;  // Thursday 2026-01-01 12:00:30 UTC
    for (const char* tz : {"UTC0", "EST5EDT", "JST-9", "NZST-12NZDT"})
    {
        SCOPED_TRACE(tz);
        ScopedTimeZone zone(tz);
        Ds12887 chip;
        chip.SetFixedTime(kFrozen);
        auto read = [&](uint8_t index) {
            chip.WriteAddress(index);
            return chip.ReadData();
        };
        EXPECT_EQ(read(Ds12887::kSeconds), 0x30);
        EXPECT_EQ(read(Ds12887::kMinutes), 0x00);
        EXPECT_EQ(read(Ds12887::kHours), 0x12);
        EXPECT_EQ(read(Ds12887::kDay), 0x01);
        EXPECT_EQ(read(Ds12887::kMonth), 0x01) << "months count from 1 (the old SMUC read 0)";
        EXPECT_EQ(read(Ds12887::kYear), 0x26);
        EXPECT_EQ(read(Ds12887::kDayOfWeek), 5) << "1 = Sunday: Thursday is 5 (the old SMUC read wday + 2)";
        EXPECT_EQ(read(Ds12887::kRegC), 0x00) << "a frozen clock never raises UF";
        EXPECT_EQ(read(Ds12887::kRegA) & 0x80, 0x00) << "no UIP while frozen";
    }
}

/// Data mode (B bit 2) and hour format (B bit 1) only change how the same
/// time is presented
TEST(Ds12887_Test, BinaryAnd12HourModes)
{
    Rtc rtc;
    rtc.Set(0x26, 0x03, 0x15, 0x13, 0x05, 0x09);

    EXPECT_EQ(rtc.Read(Ds12887::kHours), 0x13);
    EXPECT_EQ(rtc.Read(Ds12887::kMinutes), 0x05);
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x15);

    rtc.Write(Ds12887::kRegB, 0x06);  // binary, 24-hour
    EXPECT_EQ(rtc.Read(Ds12887::kHours), 13);
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 15);
    EXPECT_EQ(rtc.Read(Ds12887::kYear), 26);

    rtc.Write(Ds12887::kRegB, 0x00);  // BCD, 12-hour
    EXPECT_EQ(rtc.Read(Ds12887::kHours), 0x81) << "1 PM";

    rtc.Write(Ds12887::kHours, 0x12);  // 12 AM = midnight
    rtc.Write(Ds12887::kRegB, 0x02);
    EXPECT_EQ(rtc.Read(Ds12887::kHours), 0x00);
    rtc.Write(Ds12887::kRegB, 0x00);
    rtc.Write(Ds12887::kHours, 0x92);  // 12 PM = noon
    rtc.Write(Ds12887::kRegB, 0x02);
    EXPECT_EQ(rtc.Read(Ds12887::kHours), 0x12);
}

/// The clock counts with the time base, across a year boundary
TEST(Ds12887_Test, EmulatedTimeCountsAcrossNewYear)
{
    Rtc rtc;
    rtc.Set(0x99, 0x12, 0x31, 0x23, 0x59, 0x59);
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x59);

    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x00);
    EXPECT_EQ(rtc.Read(Ds12887::kMinutes), 0x00);
    EXPECT_EQ(rtc.Read(Ds12887::kHours), 0x00);
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x01);
    EXPECT_EQ(rtc.Read(Ds12887::kMonth), 0x01);
    EXPECT_EQ(rtc.Read(Ds12887::kYear), 0x00);
}

/// A divider reset (A = 11x) holds the clock at a whole second
TEST(Ds12887_Test, DividerResetHoldsTheClock)
{
    Rtc rtc;
    rtc.Set(0x26, 0x01, 0x01, 0x10, 0x00, 0x00);
    rtc.Write(Ds12887::kRegA, 0x66);
    rtc.now += 10 * kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x00);
    rtc.Write(Ds12887::kRegA, 0x26);
    rtc.now += kSecond / 2;
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x01);
}

/// SET (B bit 7) holds the clock; counting resumes from the written time
TEST(Ds12887_Test, SetBitHoldsTheClock)
{
    Rtc rtc;
    rtc.Set(0x26, 0x01, 0x01, 0x10, 0x00, 0x00);
    rtc.Write(Ds12887::kRegB, 0x92);  // SET + UIE
    EXPECT_EQ(rtc.Read(Ds12887::kRegB) & 0x10, 0x00) << "SET clears UIE";

    rtc.now += 5 * kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x00) << "held";
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x00) << "no update while held";

    rtc.Write(Ds12887::kRegB, 0x02);
    rtc.now += 2 * kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x02);
}

/// UF rises once per update and the read of C clears it; IRQF follows the enables
TEST(Ds12887_Test, UpdateEndedFlagOncePerSecond)
{
    Rtc rtc;
    rtc.Set(0x26, 0x01, 0x01, 0x10, 0x00, 0x00);
    rtc.Write(Ds12887::kRegA, 0x20);  // no periodic rate: PF stays out of C
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x00);

    rtc.now += kSecond / 2 - 1;
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x00) << "the first update comes half a second after the divider starts";

    rtc.now += 1;
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x10);
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x01);
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x00) << "cleared by the read";

    rtc.Write(Ds12887::kRegB, 0x12);  // UIE
    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x90) << "IRQF with UIE";
}

/// UIP (A bit 7) is high for the last 244 us before each update
TEST(Ds12887_Test, UpdateInProgressWindow)
{
    Rtc rtc;
    rtc.Set(0x26, 0x01, 0x01, 0x10, 0x00, 0x00);

    rtc.now += kSecond / 2 - 245;
    EXPECT_EQ(rtc.Read(Ds12887::kRegA), 0x26);
    rtc.now += 2;
    EXPECT_EQ(rtc.Read(Ds12887::kRegA), 0xA6);
    rtc.now += 243;
    EXPECT_EQ(rtc.Read(Ds12887::kRegA), 0x26) << "the update has happened";
    rtc.Write(Ds12887::kRegA, 0xAF);
    EXPECT_EQ(rtc.Read(Ds12887::kRegA) & 0x7F, 0x2F) << "UIP is read-only, bits 6-0 stored";
}

/// PF follows the rate select in emulated time, with or without PIE; /IRQ is low while a flag with its enable is
/// set and rises when C is read. 1024 Hz (A = #26) is 32 ticks of the 32.768 kHz crystal: 976.5625 us
TEST(Ds12887_Test, PeriodicFlagAndIrqPin)
{
    Rtc rtc;
    rtc.Set(0x26, 0x01, 0x01, 0x10, 0x00, 0x00);
    rtc.Read(Ds12887::kRegC);
    rtc.now = rtc.now / 15625 * 15625 + 15625 + 1;   // 1 us past a periodic edge (16 periods = 15625 us)
    EXPECT_EQ(rtc.Read(Ds12887::kRegC) & 0x40, 0x40) << "PF without PIE";
    EXPECT_FALSE(rtc.chip.IsIrqAsserted()) << "PIE off: no IRQ";
    EXPECT_FALSE(rtc.chip.IrqMayAssert());

    rtc.Write(Ds12887::kRegB, 0x42);  // PIE
    EXPECT_TRUE(rtc.chip.IrqMayAssert());
    rtc.now += 900;
    EXPECT_FALSE(rtc.chip.IsIrqAsserted()) << "less than one period later";
    rtc.now += 100;
    EXPECT_TRUE(rtc.chip.IsIrqAsserted()) << "the next edge pulls /IRQ low";
    EXPECT_TRUE(rtc.chip.IsIrqAsserted()) << "held until C is read";
    EXPECT_EQ(rtc.Read(Ds12887::kRegC) & 0xC0, 0xC0) << "IRQF + PF";
    EXPECT_FALSE(rtc.chip.IsIrqAsserted()) << "the read releases it";

    rtc.Write(Ds12887::kRegA, 0x66);  // divider reset: no periodic output
    rtc.now += 10 * 977;
    EXPECT_FALSE(rtc.chip.IsIrqAsserted());
}

/// AF rises when seconds / minutes / hours match; 11xxxxxx is don't-care
TEST(Ds12887_Test, AlarmFlag)
{
    Rtc rtc;
    rtc.Set(0x26, 0x01, 0x01, 0x10, 0x00, 0x00);
    rtc.Write(Ds12887::kRegA, 0x20);  // no periodic rate: PF stays out of C
    rtc.Write(Ds12887::kSecondsAlarm, 0x02);
    rtc.Write(Ds12887::kMinutesAlarm, 0xC0);
    rtc.Write(Ds12887::kHoursAlarm, 0xFF);

    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x10) << "update only";
    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0x30) << "update + alarm at :02";

    rtc.Write(Ds12887::kRegB, 0x22);  // AIE
    rtc.now += 60 * kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kRegC), 0xB0) << "every minute at :02, IRQF with AIE";
}

/// The day-of-week register is a counter of its own: a date set leaves it,
/// midnight advances it, 7 wraps to 1
TEST(Ds12887_Test, DayOfWeekIsAnIndependentCounter)
{
    Rtc rtc;
    rtc.Set(0x26, 0x01, 0x01, 0x23, 0x59, 0x59);
    rtc.Write(Ds12887::kDayOfWeek, 5);  // the guest sets it: 2026-01-01 is a Thursday
    EXPECT_EQ(rtc.Read(Ds12887::kDayOfWeek), 5);

    rtc.Write(Ds12887::kDayOfWeek, 7);
    rtc.Write(Ds12887::kDay, 0x02);
    rtc.Write(Ds12887::kSeconds, 0x59);
    EXPECT_EQ(rtc.Read(Ds12887::kDayOfWeek), 7) << "a date set does not touch the counter";

    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x03);
    EXPECT_EQ(rtc.Read(Ds12887::kDayOfWeek), 1) << "7 wraps to 1 at midnight";
}

/// Century register (DS12887A / DS12C887, used by the Sprinter at 0x32)
TEST(Ds12887_Test, CenturyRegister)
{
    Rtc rtc;
    rtc.chip.SetCenturyRegister(0x32);
    rtc.Set(0x99, 0x12, 0x31, 0x23, 0x59, 0x59);
    rtc.Write(0x32, 0x19);
    EXPECT_EQ(rtc.Read(0x32), 0x19);
    EXPECT_EQ(rtc.Read(Ds12887::kYear), 0x99);

    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(0x32), 0x20) << "1999 -> 2000";
    EXPECT_EQ(rtc.Read(Ds12887::kYear), 0x00);
}

/// The address decode follows the part size: 64 cells mirror every 0x40
TEST(Ds12887_Test, CellCountMasksTheAddress)
{
    Rtc rtc(64);
    rtc.Write(0x0E, 0x5A);
    EXPECT_EQ(rtc.Read(0x4E), 0x5A);
    EXPECT_EQ(rtc.Read(0x8E), 0x5A);

    Rtc large(256);
    large.Write(0x8E, 0xA5);
    EXPECT_EQ(large.Read(0x0E), 0x00);
    EXPECT_EQ(large.Read(0x8E), 0xA5);
}

/// Leaving emulated time (recording stops) returns to the host clock with the
/// guest's offset kept: a guest that set 1999 still reads 1999
TEST(Ds12887_Test, LeavingEmulatedTimeKeepsTheGuestOffset)
{
    Rtc rtc;
    rtc.Set(0x99, 0x06, 0x15, 0x12, 0x00, 0x00);
    rtc.chip.LeaveEmulatedTime();
    EXPECT_EQ(rtc.chip.GetTimeMode(), Ds12887::TimeMode::Host);
    EXPECT_EQ(rtc.Read(Ds12887::kYear), 0x99);
    EXPECT_EQ(rtc.Read(Ds12887::kMonth), 0x06);

    rtc.chip.SetFixedTime(1767268830);
    rtc.chip.EnterEmulatedTime();
    EXPECT_EQ(rtc.chip.GetTimeMode(), Ds12887::TimeMode::Fixed) << "a fixed clock stays fixed while recording";
}

/// A reset zeroes the emulated clock, not the battery clock: rebased, the chip reads on from where it was
TEST(Ds12887_Test, RebaseKeepsTheTimeAcrossTheEmulatedClockJump)
{
    Rtc rtc;
    rtc.Set(0x26, 0x10, 0x19, 0x12, 0x00, 0x00);
    rtc.now += 10 * kSecond;
    ASSERT_EQ(rtc.Read(Ds12887::kSeconds), 0x10);

    rtc.chip.RebaseEmulatedTime(rtc.now, 0);
    rtc.now = 0;
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x10) << "not back to the time of the old clock's zero";
    EXPECT_EQ(rtc.Read(Ds12887::kMinutes), 0x00);
    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x11) << "and it counts on";

    rtc.chip.SetFixedTime(1767268830);
    rtc.chip.RebaseEmulatedTime(rtc.now, 5 * kSecond);
    EXPECT_EQ(rtc.chip.GetTimeMode(), Ds12887::TimeMode::Fixed) << "only an emulated clock rebases";
}

/// One fixed start makes two chips read the same time, whenever and at whatever emulated time each was anchored
TEST(Ds12887_Test, AnchorStartsEveryChipAtTheSameInstant)
{
    const int64_t wall = Ds12887::ToMicros({2026, 1, 1, 12, 0, 0});
    Rtc a;
    Rtc b;
    b.now = 77 * kSecond;
    a.chip.AnchorEmulatedTime(wall);
    b.chip.AnchorEmulatedTime(wall);
    EXPECT_EQ(a.chip.GetTimeMode(), Ds12887::TimeMode::Emulated);
    for (int step = 0; step < 3; ++step)
    {
        for (uint8_t index : {Ds12887::kSeconds, Ds12887::kMinutes, Ds12887::kHours, Ds12887::kDay, Ds12887::kMonth,
                              Ds12887::kYear})
            EXPECT_EQ(a.Read(index), b.Read(index)) << "register " << int(index) << " step " << step;
        a.now += kSecond / 3;
        b.now += kSecond / 3;
    }
    EXPECT_EQ(a.Read(Ds12887::kHours), 0x12);
    EXPECT_EQ(a.Read(Ds12887::kYear), 0x26);

    a.chip.LeaveEmulatedTime();
    EXPECT_EQ(a.chip.GetTimeMode(), Ds12887::TimeMode::Emulated) << "a recording's stop keeps the tests' start";
}

/// TTD: a restored state replays the same reads, whatever the host clock does
TEST(Ds12887_Test, StateRoundTripReplaysIdentically)
{
    Rtc rtc(256);
    rtc.Set(0x26, 0x02, 0x28, 0x23, 0x59, 0x58);
    rtc.Write(0x40, 0x77);
    rtc.Write(Ds12887::kDayOfWeek, 3);
    rtc.now += kSecond;
    rtc.chip.WriteAddress(0x2E);

    std::vector<uint8_t> state(Ds12887::kStateSize);
    rtc.chip.SaveState(state.data());
    const uint64_t savedNow = rtc.now;

    auto sample = [&]() {
        std::vector<uint8_t> reads;
        for (int step = 0; step < 4; ++step)
        {
            rtc.now += kSecond / 2 + 1;
            for (uint8_t index : {Ds12887::kSeconds, Ds12887::kMinutes, Ds12887::kHours, Ds12887::kDay,
                                  Ds12887::kMonth, Ds12887::kDayOfWeek, Ds12887::kRegC})
                reads.push_back(rtc.Read(index));
        }
        return reads;
    };
    const std::vector<uint8_t> first = sample();

    // Scramble everything, then restore
    rtc.Set(0x10, 0x10, 0x10, 0x10, 0x10, 0x10);
    rtc.Write(0x40, 0x00);
    rtc.Write(Ds12887::kRegB, 0x06);
    rtc.chip.LoadState(state.data());
    rtc.now = savedNow;

    EXPECT_EQ(rtc.chip.GetAddress(), 0x2E) << "address latch";
    EXPECT_EQ(sample(), first);
    EXPECT_EQ(rtc.Read(0x40), 0x77);
    EXPECT_EQ(rtc.chip.GetTimeMode(), Ds12887::TimeMode::Emulated);
}

/// A blob from a different part size is refused rather than scrambling the map
TEST(Ds12887_Test, StateFromAnotherPartSizeIsRefused)
{
    Rtc small(64);
    small.Write(0x0E, 0x11);
    std::vector<uint8_t> state(Ds12887::kStateSize);
    small.chip.SaveState(state.data());

    Rtc large(256);
    large.Write(0x0E, 0x22);
    large.chip.LoadState(state.data());
    EXPECT_EQ(large.Read(0x0E), 0x22);
}

/// NVRAM image: A, B, the alarms and the RAM cells survive; the time does not
/// (it comes from the time base), a short file leaves the power-on contents
TEST(Ds12887_Test, NvramFileRoundTrip)
{
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("ds12887-nvram.bin");

    {
        Rtc rtc;
        rtc.Write(Ds12887::kRegA, 0x2F);
        rtc.Write(Ds12887::kRegB, 0x06);
        rtc.Write(Ds12887::kSecondsAlarm, 0x30);
        rtc.Write(0x0E, 0x5A);
        rtc.Write(0x7F, 0xA5);
        ASSERT_TRUE(rtc.chip.SaveNvram(path));
    }

    Rtc restored;
    ASSERT_TRUE(restored.chip.LoadNvram(path));
    EXPECT_EQ(restored.Read(Ds12887::kRegA) & 0x7F, 0x2F);
    EXPECT_EQ(restored.Read(Ds12887::kRegB), 0x06);
    EXPECT_EQ(restored.Read(Ds12887::kSecondsAlarm), 0x30);
    EXPECT_EQ(restored.Read(0x0E), 0x5A);
    EXPECT_EQ(restored.Read(0x7F), 0xA5);

    {
        std::ofstream truncated(path, std::ios::binary | std::ios::trunc);
        truncated << "short";
    }
    Rtc rejected;
    EXPECT_FALSE(rejected.chip.LoadNvram(path));
    EXPECT_EQ(rejected.Read(0x0E), 0x00);
    EXPECT_FALSE(rejected.chip.LoadNvram(path + ".missing"));

    std::remove(path.c_str());
}

/// Without SET (the ZX-Evo AVR ignores it) a guest writes the date one field
/// at a time: every field reads back as written until the next update, in
/// any order - "day 31" while the month is still a 30-day one is not folded
/// into the 1st of the next month
TEST(Ds12887_Test, LiveFieldWritesHoldUntilTheNextUpdate)
{
    Rtc rtc;
    rtc.Set(0x26, 0x09, 0x29, 0x10, 0x00, 0x00);  // 29 September, the update comes 0.5 s later

    rtc.Write(Ds12887::kDay, 0x31);
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x31) << "as written, even for September";
    rtc.Write(Ds12887::kMonth, 0x12);
    rtc.Write(Ds12887::kYear, 0x99);
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x31);
    EXPECT_EQ(rtc.Read(Ds12887::kMonth), 0x12);
    EXPECT_EQ(rtc.Read(Ds12887::kYear), 0x99);

    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x31) << "a valid date keeps counting";
    EXPECT_EQ(rtc.Read(Ds12887::kMonth), 0x12);
    EXPECT_EQ(rtc.Read(Ds12887::kSeconds), 0x01);

    // An impossible date shows as written, then counts on from the next day
    rtc.Write(Ds12887::kMonth, 0x09);
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x31);
    EXPECT_EQ(rtc.Read(Ds12887::kMonth), 0x09);
    rtc.now += kSecond;
    EXPECT_EQ(rtc.Read(Ds12887::kDay), 0x01);
    EXPECT_EQ(rtc.Read(Ds12887::kMonth), 0x10);
}

/// Phase 3, Step 5: one time base per TTD session. With the session's wall
/// time set, every chip of the machine anchors its emulated time at that one
/// instant (two chips entering emulated time at different host moments still
/// read the same time); without it a chip anchors at the host clock
TEST(Ds12887_Test, ChipsAnchorAtTheSessionWallTime)
{
    const int64_t wall = (3600 + 60 + 1) * int64_t(kSecond);   // 01:01:01 civil
    uint64_t now = 500 * kSecond;
    Ds12887 a, b;
    for (Ds12887* chip : {&a, &b})
    {
        chip->SetEmulatedClock([&now]() { return now; });
        chip->SetSessionWall([wall]() { return wall; });
    }
    auto read = [](Ds12887& chip, uint8_t index) {
        chip.WriteAddress(index);
        return chip.ReadData();
    };
    a.EnterEmulatedTime();
    b.EnterEmulatedTime();   // later on the host: the same anchor
    for (Ds12887* chip : {&a, &b})
    {
        EXPECT_EQ(read(*chip, Ds12887::kHours), 0x01);
        EXPECT_EQ(read(*chip, Ds12887::kMinutes), 0x01);
        EXPECT_EQ(read(*chip, Ds12887::kSeconds), 0x01);
    }
    now += kSecond;
    EXPECT_EQ(read(a, Ds12887::kSeconds), 0x02);
    EXPECT_EQ(read(b, Ds12887::kSeconds), 0x02);

    Ds12887 host;   // no session wall: the host clock, as before
    host.SetEmulatedClock([&now]() { return now; });
    host.SetSessionWall([]() { return Ds12887::kNoSessionWall; });
    host.EnterEmulatedTime();
    EXPECT_EQ(host.GetTimeMode(), Ds12887::TimeMode::Emulated);
}
