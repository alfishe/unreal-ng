/// @file ttdactivity_test.cpp
/// @brief ttd activity (TTD Studio G4): the address x time grid of memory activity from the coverage index. A guest
/// loop runs at #8000, writes #9000 and reads #A000; each band lights where it should, in the CPU's view and per page.

#include <gtest/gtest.h>

#include <cstdint>
#include <numeric>

#include "base/featuremanager.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdcontrol.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

namespace
{
class TTDActivity_Test : public ::testing::Test
{
protected:
    Emulator _emulator{LoggerLevel::LogError};
    EmulatorContext* _context = nullptr;
    ttd::TimeTravelController* _ttd = nullptr;

    void SetUp() override
    {
        ASSERT_TRUE(_emulator.Init());
        _context = _emulator.GetContext();
        _ttd = _context->pTimeTravelController;
        FeatureManager* fm = _emulator.GetFeatureManager();
        fm->setFeature(Features::kDebugMode, true);
        fm->setFeature(Features::kTimeTravel, true);
        _context->pMemory->UpdateFeatureCache();
        _emulator.EnableTurboMode();
        // DI; loop: LD HL,#9000; LD (HL),A; LD A,(#A000); JR loop
        const uint8_t program[] = {0xF3, 0x21, 0x00, 0x90, 0x77, 0x3A, 0x00, 0xA0, 0x18, 0xF7};
        for (size_t i = 0; i < sizeof(program); ++i)
            _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), program[i]);
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = 0x8000;
        z80->sp = 0xBFF0;
        ASSERT_TRUE(_ttd->StartRecording());
        _emulator.RunNFrames(6, /*skipBreakpoints=*/true);
        _ttd->StopRecording();
    }

    /// The sum of a row's cells of kind @p k
    static uint64_t RowTotal(const ttd::TTDActivityResult& r, int k, size_t row)
    {
        const uint32_t* cells = r.cells[k].data() + row * r.columnCount;
        return std::accumulate(cells, cells + r.columnCount, uint64_t{0});
    }

    /// The rows of kind @p k with anything in them
    static std::vector<size_t> LitRows(const ttd::TTDActivityResult& r, int k)
    {
        std::vector<size_t> rows;
        for (size_t row = 0; row < r.rows.size(); ++row)
            if (RowTotal(r, k, row) > 0)
                rows.push_back(row);
        return rows;
    }
};

constexpr int kExecuted = 0, kWritten = 1, kRead = 2;
}  // namespace

TEST_F(TTDActivity_Test, TheCpuViewLightsTheBandsTheLoopTouchedEveryFrame)
{
    ttd::TTDActivityQuery q;  // the whole history, the CPU's view by itself (a live recording keeps the mapping)
    const ttd::TTDActivityResult r = _ttd->QueryActivity(q);
    ASSERT_TRUE(r.error.empty()) << r.error;
    ASSERT_EQ(r.space, ttd::TTDActivitySpace::Cpu);
    ASSERT_TRUE(r.covered);
    EXPECT_EQ(r.unmappedFrames, 0u);
    ASSERT_EQ(r.rows.size(), 32u);
    ASSERT_EQ(r.bucketSize, 1u) << "fewer frames than columns: a column per frame";
    ASSERT_EQ(r.columnCount, r.toFrame - r.fromFrame + 1);
    // 2 KB bands: #8000 is row 16, #9000 row 18, #A000 row 20
    EXPECT_EQ(r.rows[18].from, 0x9000u);
    EXPECT_EQ(r.rows[18].to, 0x97FFu);
    EXPECT_EQ(LitRows(r, kExecuted), std::vector<size_t>{16});
    EXPECT_EQ(LitRows(r, kWritten), std::vector<size_t>{18});
    EXPECT_EQ(LitRows(r, kRead), std::vector<size_t>{20});
    // One byte written: one distinct address in every frame the index covers
    for (size_t c = 0; c < r.columnCount; ++c)
    {
        const uint64_t frame = r.fromFrame + c;
        if (frame >= r.coveredFrom && frame <= r.coveredTo)
        {
            EXPECT_EQ(r.cells[kWritten][18 * r.columnCount + c], 1u) << "frame " << frame;
        }
    }
    EXPECT_EQ(r.max[kWritten], 1u);
    // The loop's four instructions every frame, and DI with them in the first
    EXPECT_EQ(r.max[kExecuted], 5u);
    if (r.coveredTo == r.toFrame)
    {
        EXPECT_EQ(r.cells[kExecuted][16 * r.columnCount + r.columnCount - 1], 4u) << "the loop in the last frame";
    }

    // Fewer columns than frames: a column counts an address once however many of its frames touched it
    q.columns = 2;
    q.kinds = 1u << kWritten;
    const ttd::TTDActivityResult coarse = _ttd->QueryActivity(q);
    ASSERT_EQ(coarse.columnCount, 2u);
    EXPECT_GT(coarse.bucketSize, 1u);
    EXPECT_TRUE(coarse.cells[kExecuted].empty()) << "a kind not asked is not answered";
    EXPECT_EQ(coarse.cells[kWritten][18 * 2 + 0], 1u);
    EXPECT_EQ(coarse.max[kWritten], 1u);
}

TEST_F(TTDActivity_Test, ThePageViewNamesThePageAndTheOffsetsInIt)
{
    ttd::TTDActivityQuery q;
    q.space = ttd::TTDActivitySpace::Ram;
    q.pageRows = 8;  // 2 KB bands of each page touched
    q.kinds = 1u << kWritten | 1u << kRead;
    const ttd::TTDActivityResult r = _ttd->QueryActivity(q);
    ASSERT_TRUE(r.error.empty()) << r.error;
    ASSERT_EQ(r.space, ttd::TTDActivitySpace::Ram);
    // #8000-#BFFF is RAM page 2 on the 128K machines: the only page touched by data
    ASSERT_EQ(r.rows.size(), 8u);
    EXPECT_EQ(r.rows[0].pageField, 2u);
    // #9000 is +#1000 in the page (row 2), #A000 +#2000 (row 4)
    EXPECT_EQ(LitRows(r, kWritten), std::vector<size_t>{2});
    EXPECT_EQ(LitRows(r, kRead), std::vector<size_t>{4});
    EXPECT_EQ(r.rows[2].from, 0x1000u);
}

TEST_F(TTDActivity_Test, TheVerbAnswersTheGridAndRefusesBadOptions)
{
    ttd::TTDControl control(_context);
    const ttd::TTDReply reply =
        control.Execute({"activity", {{"kinds", "written"}, {"rows", "32"}, {"space", "cpu"}, {"text", "true"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const StateNode& grid = *reply.body.find("grid");
    ASSERT_NE(grid.find("written"), nullptr);
    EXPECT_EQ(grid.find("read"), nullptr) << "only the kinds asked";
    const StateNode& written = *grid.find("written");
    ASSERT_EQ(written.size(), 32u);
    EXPECT_EQ(written.items[0].size(), 0u) << "a row with nothing is an empty list";
    EXPECT_GT(written.items[18].size(), 0u);
    EXPECT_EQ(reply.body.find("rows")->items[18].find("label")->s, "#9000-#97FF");
    EXPECT_NE(reply.body.find("text")->s.find("written: 1 band(s) active"), std::string::npos)
        << reply.body.find("text")->s;

    EXPECT_EQ(control.Execute({"activity", {{"rows", "24"}}}).error, ttd::TTDControlError::BadRequest)
        << "rows: a power of two";
    EXPECT_EQ(control.Execute({"activity", {{"page_rows", "3"}}}).error, ttd::TTDControlError::BadRequest);
    const ttd::TTDReply pages = control.Execute({"activity", {{"space", "ram"}, {"page_rows", "4"}, {"kinds", "written"}}});
    ASSERT_TRUE(pages.Ok()) << pages.message;
    EXPECT_EQ(pages.body.find("rows")->size(), 4u) << "page 2 in 4 KB bands";
    EXPECT_EQ(control.Execute({"activity", {{"space", "vram"}}}).error, ttd::TTDControlError::BadRequest);
    EXPECT_EQ(control.Execute({"activity", {{"kinds", "fetched"}}}).error, ttd::TTDControlError::BadRequest);
    EXPECT_EQ(control.Execute({"activity", {{"columns", "0"}}}).error, ttd::TTDControlError::BadRequest);
}
