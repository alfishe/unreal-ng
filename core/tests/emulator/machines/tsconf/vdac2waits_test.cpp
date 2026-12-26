// The wait accounting's VDAC sources (debugger/waits/pollmonitor.h): the FT812 register reads the card decodes from
// its SPI (EveHostCard) and the VDAC4 ESP link's buffer reads (Vdac4EspSpi RDBUF)

#ifdef ENABLE_VDAC2

#include "vdac2cardfixture.h"

#include "debugger/waits/pollmonitor.h"
#include "emulator/platforms/tsconf/vdac4/vdac4espspi.h"

using namespace Vdac2Test;

namespace
{

/// A pointer into a snapshot the caller keeps: Find of a temporary would dangle
const PollMonitor::KeyView* Find(const PollMonitor::Snapshot&& s, PollSource source, uint32_t address) = delete;
const PollMonitor::KeyView* Find(const PollMonitor::Snapshot& s, PollSource source, uint32_t address)
{
    for (const PollMonitor::KeyView& key : s.keys)
        if (key.source == source && key.address == address)
            return &key;
    return nullptr;
}

/// What the monitor holds, for a failure's message
std::string Dump(const PollMonitor::Snapshot& s)
{
    std::string text;
    for (const PollMonitor::KeyView& key : s.keys)
        text += std::string(PollSourceName(key.source)) + " " + std::to_string(key.address) + ": reads " +
                std::to_string(key.reads) + " wait " + std::to_string(key.waitIntervals) + " value " +
                std::to_string(key.lastValue) + "\n";
    return text;
}

class Vdac2Waits_Test : public Vdac2CardFixture
{
protected:
    void SetUp() override
    {
        Vdac2CardFixture::SetUp();
        PollMonitor::Settings settings;
        settings.maxGap = 1u << 20;
        _monitor.Start(settings);
        _context->pPollMonitor = &_monitor;
    }

    void TearDown() override
    {
        _context->pPollMonitor = nullptr;
        Vdac2CardFixture::TearDown();
    }

    PollMonitor _monitor;
};

}  // namespace

// The boot polls REG_ID and REG_CPURESET; a swap poll on REG_DLSWAP is wait until it reads 0; writes are not reads
TEST_F(Vdac2Waits_Test, Ft812RegisterReadsAreDecoded)
{
    Boot();
    if (HasFatalFailure())
        return;
    PollMonitor::Snapshot s = _monitor.GetSnapshot();
    const PollMonitor::KeyView* id = Find(s, PollSource::Ft812Register, kRegId);
    ASSERT_NE(id, nullptr) << "the boot read REG_ID";
    EXPECT_GE(id->reads, 1u);
    EXPECT_EQ(id->lastValue & 0xFF, kRegIdValue);
    EXPECT_NE(Find(s, PollSource::Ft812Register, kRegCpuReset), nullptr);

    Tick(TsConfEngine::kFrameTacts - _position);  // a fresh frame: the polls below do not cross its end
    StartSmallScanWithSwapInterrupt();
    {
        const PollMonitor::Snapshot now = _monitor.GetSnapshot();
        EXPECT_EQ(Find(now, PollSource::Ft812Register, kRegDlswap), nullptr) << "a write is no read";
    }
    int polls = 0;
    while ((Read32(kRegDlswap) & 3) != 0 && polls++ < kMaxPolls)
        Tick(10);
    ASSERT_LT(polls, kMaxPolls) << "the swap was taken";
    ASSERT_GE(polls, 2) << "the swap took a while (it waits for the frame end)";
    s = _monitor.GetSnapshot();
    const PollMonitor::KeyView* swap = Find(s, PollSource::Ft812Register, kRegDlswap);
    ASSERT_NE(swap, nullptr);
    EXPECT_EQ(swap->reads, static_cast<uint64_t>(polls) + 1);
    EXPECT_EQ(swap->waitIntervals, static_cast<uint64_t>(polls)) << "every interval up to the read of 0";
    EXPECT_EQ(swap->lastValue & 3, 0u);

    // RAM_DL is no register: a read of it is not counted
    Read32(kRamDl);
    {
        const PollMonitor::Snapshot now = _monitor.GetSnapshot();
        EXPECT_EQ(Find(now, PollSource::Ft812Register, kRamDl), nullptr);
    }
}

// The VDAC4 Z80 polls the ESP link's buffer (RDBUF) for the answer's marker: the first byte read is the value
TEST_F(Vdac2Waits_Test, Vdac4LinkBufferReadsAreCounted)
{
    Vdac4EspSpi spi(nullptr);
    spi.SetPowered(true);
    spi.SetPollContext(_context);
    auto readBuffer = [&spi](uint8_t address) {
        spi.select(true);
        spi.exchange(Vdac4EspSpi::kCmdReadBuffer);
        spi.exchange(address);
        spi.exchange(0x00);  // dummy
        const uint8_t value = spi.exchange(0x00);
        spi.exchange(0x00);
        spi.select(false);
        return value;
    };
    const uint8_t pending = 0xC3, answered = 0x3C;
    spi.WriteBuffer(0, &pending, 1);
    for (int i = 0; i < 3; i++)
    {
        EXPECT_EQ(readBuffer(0), pending);
        Tick(10);
    }
    spi.WriteBuffer(0, &answered, 1);
    EXPECT_EQ(readBuffer(0), answered);
    const PollMonitor::Snapshot s = _monitor.GetSnapshot();
    const PollMonitor::KeyView* link = Find(s, PollSource::Vdac4Link, 0);
    ASSERT_NE(link, nullptr) << Dump(s);
    SCOPED_TRACE(Dump(s));
    EXPECT_EQ(link->reads, 4u);
    EXPECT_EQ(link->waitIntervals, 3u);
    EXPECT_EQ(link->lastValue, answered);

    // A window with no data byte (the command and address only) is no read
    spi.select(true);
    spi.exchange(Vdac4EspSpi::kCmdReadBuffer);
    spi.exchange(60);
    spi.select(false);
    {
        const PollMonitor::Snapshot now = _monitor.GetSnapshot();
        EXPECT_EQ(Find(now, PollSource::Vdac4Link, 60), nullptr);
    }
}

#endif  // ENABLE_VDAC2
