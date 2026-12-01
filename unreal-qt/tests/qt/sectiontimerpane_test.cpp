// The debugger's Section timer tab (marker profiling): the feature switch, the opcode markers and why not, the marker
// pairs added, edited and deleted through the core (its refusal shown, nothing changed), the passes paged one page a
// read (newest first, older on a scroll to the top), and a side zone that never widens

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QLineEdit>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "_helpers/testwaithelper.h"
#include "base/featuremanager.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "debugger/sectiontimerpane.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "widgets/tabscrollarrows.h"

namespace
{
/// The narrowest the debugger's side zone may need for the tab (DeviceTabs_Test's bound)
constexpr int kNarrowSideZone = 300;

/// DI, then loop: LD B,B (op1 start), 10 NOPs, LD C,C (op1 end), JR loop: about 1,200 passes of 44 T a frame
const uint8_t kLoop[] = {0xF3, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                         0x00, 0x00, 0x49, 0x18, 0xF2};

std::vector<std::string> PairTexts(SectionTimerAnalyzer* timer)
{
    std::vector<std::string> out;
    for (const SectionTimerAnalyzer::Section& s : timer->ListPairs())
        out.push_back(SectionTimerAnalyzer::PairText(s));
    return out;
}

int RowOf(const QTableWidget* table, const QString& section)
{
    for (int r = 0; r < table->rowCount(); r++)
        if (SectionTimerPane::Cell(table, r, "Section") == section)
            return r;
    return -1;
}
}  // namespace

class SectionTimerPane_Test : public ::testing::Test
{
protected:
    void TearDown() override
    {
        _group.reset();
        for (const std::shared_ptr<Emulator>& e : _emulators)
            EmulatorManager::GetInstance()->RemoveEmulator(e->GetUUID());
    }
    EmulatorContext* Create(const char* model)
    {
        std::shared_ptr<Emulator> e =
            EmulatorManager::GetInstance()->CreateEmulatorWithModel("section-timer-pane-test", model, LoggerLevel::LogError);
        if (!e)
            return nullptr;
        _emulators.push_back(e);
        return e->GetContext();
    }
    /// The side zone as the debugger builds it: a group box around document-mode tabs that scroll, a PC history
    /// stand-in, then the Section timer tab in front
    void BuildSideZone()
    {
        _group = std::make_unique<QGroupBox>("PC history");
        auto* layout = new QVBoxLayout(_group.get());
        _side = new QTabWidget(_group.get());
        _side->setDocumentMode(true);
        UseEndScrollArrows(_side->tabBar());
        _side->addTab(new QWidget(_side), "PC history");
        _pane = new SectionTimerPane(_side);
        _side->addTab(_pane, "Section timer");
        _side->setCurrentWidget(_pane);
        layout->addWidget(_side);
        // Shown (offscreen platform: nothing on screen) so that layouts and size hints are those of a real window
        _group->resize(320, 600);
        _group->show();
    }
    /// The machine runs the loop of kLoop at #8000 for `frames` frames
    void RunLoop(EmulatorContext* context, unsigned frames)
    {
        Z80* z80 = context->pCore->GetZ80();
        for (uint16_t i = 0; i < sizeof(kLoop); i++)
            z80->DirectWrite(static_cast<uint16_t>(0x8000 + i), kLoop[i]);
        z80->pc = 0x8000;
        z80->iff1 = z80->iff2 = 0;
        z80->halted = 0;
        context->pEmulator->RunNFrames(frames, /*skipBreakpoints=*/false);
    }
    bool Apply(EmulatorContext* context, const QString& text, QString* error = nullptr)
    {
        _pane->pairEdit()->setText(text);
        return _pane->runAction(context, "apply", error);
    }

    std::vector<std::shared_ptr<Emulator>> _emulators;
    std::unique_ptr<QGroupBox> _group;
    QTabWidget* _side = nullptr;
    SectionTimerPane* _pane = nullptr;
};

TEST_F(SectionTimerPane_Test, TheFeatureSwitchReflectsInTheView)
{
    EmulatorContext* context = Create("48K");
    ASSERT_NE(context, nullptr);
    BuildSideZone();
    _pane->refresh(context, false);
    EXPECT_FALSE(_pane->featureBox()->isChecked());
    EXPECT_TRUE(_pane->statusText().contains("off")) << _pane->statusText().toStdString();
    EXPECT_FALSE(_pane->button("start")->isEnabled());
    EXPECT_FALSE(_pane->button("add")->isEnabled());
    EXPECT_FALSE(_pane->opcodesBox()->isEnabled());
    EXPECT_EQ(_pane->sections()->rowCount(), 0);

    // On: the timer runs with the default opcode markers, the view says so
    ASSERT_TRUE(_pane->runAction(context, "feature_on"));
    EXPECT_TRUE(context->pFeatureManager->isEnabled(Features::kSectionTimer));
    _pane->refresh(context, false);
    EXPECT_TRUE(_pane->featureBox()->isChecked());
    EXPECT_TRUE(_pane->statusText().startsWith("Running")) << _pane->statusText().toStdString();
    EXPECT_TRUE(_pane->opcodesBox()->isChecked());
    EXPECT_TRUE(_pane->opcodeText().startsWith("opcode markers on")) << _pane->opcodeText().toStdString();
    ASSERT_EQ(_pane->sections()->rowCount(), 2);
    EXPECT_EQ(SectionTimerPane::Cell(_pane->sections(), 0, "Section"), "op1");
    EXPECT_EQ(SectionTimerPane::Cell(_pane->sections(), 1, "Section"), "op2");

    // The opcode markers off and on again: the same pairs come back
    ASSERT_TRUE(_pane->runAction(context, "opcodes_off"));
    _pane->refresh(context, false);
    EXPECT_FALSE(_pane->opcodesBox()->isChecked());
    EXPECT_EQ(_pane->sections()->rowCount(), 0);
    ASSERT_TRUE(_pane->runAction(context, "opcodes_on"));
    _pane->refresh(context, false);
    EXPECT_EQ(_pane->sections()->rowCount(), 2);

    // Stop keeps the results readable, Off frees everything
    ASSERT_TRUE(_pane->runAction(context, "stop"));
    _pane->refresh(context, false);
    EXPECT_TRUE(_pane->statusText().startsWith("Stopped"));
    EXPECT_FALSE(_pane->button("stop")->isEnabled());
    ASSERT_TRUE(_pane->runAction(context, "feature_off"));
    _pane->refresh(context, false);
    EXPECT_FALSE(_pane->featureBox()->isChecked());
    EXPECT_EQ(_pane->sections()->rowCount(), 0);
    EXPECT_EQ(SectionTimerAnalyzer::Find(context)->AllocatedBytes(), 0u);
}

TEST_F(SectionTimerPane_Test, AddEditDeleteRoundTripToTheCore)
{
    EmulatorContext* context = Create("48K");
    ASSERT_NE(context, nullptr);
    BuildSideZone();
    SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(context);
    ASSERT_TRUE(_pane->runAction(context, "feature_on"));
    _pane->refresh(context, false);

    // Add: an address pair in the editor row, numbers in any form
    _pane->beginAdd();
    EXPECT_TRUE(_pane->editor()->isVisibleTo(_pane));
    _pane->kindBox()->setCurrentIndex(0);
    QString error;
    ASSERT_TRUE(Apply(context, "nops=0x8002:0x800C", &error)) << error.toStdString();
    EXPECT_FALSE(_pane->editor()->isVisibleTo(_pane));
    EXPECT_EQ(PairTexts(timer), (std::vector<std::string>{"op1=#40:#49", "op2=#52:#5B", "nops=#8002:#800C"}));
    _pane->refresh(context, false);
    const int row = RowOf(_pane->sections(), "nops");
    ASSERT_GE(row, 0);
    EXPECT_EQ(SectionTimerPane::Cell(_pane->sections(), row, "Markers"),
              QStringLiteral("#8002 ") + QChar(0x2192) + QStringLiteral(" #800C"));

    // Edit: the pair's text in the editor, its kind fixed
    ASSERT_TRUE(_pane->beginEdit(row));
    EXPECT_EQ(_pane->pairEdit()->text(), "nops=#8002:#800C");
    EXPECT_FALSE(_pane->kindBox()->isEnabled());
    ASSERT_TRUE(Apply(context, "nops=#8003:#800C,#800D", &error)) << error.toStdString();
    EXPECT_EQ(PairTexts(timer).back(), "nops=#8003:#800C,#800D");

    // An opcode pair of free opcodes
    _pane->beginAdd();
    _pane->kindBox()->setCurrentIndex(1);
    ASSERT_TRUE(Apply(context, "inner=h:l", &error)) << error.toStdString();
    EXPECT_EQ(PairTexts(timer).back(), "inner=#64:#6D");

    // Delete: the selected row
    _pane->refresh(context, false);
    _pane->sections()->selectRow(RowOf(_pane->sections(), "nops"));
    ASSERT_TRUE(_pane->runAction(context, "remove", &error)) << error.toStdString();
    EXPECT_EQ(PairTexts(timer), (std::vector<std::string>{"op1=#40:#49", "op2=#52:#5B", "inner=#64:#6D"}));
    _pane->refresh(context, false);
    EXPECT_EQ(RowOf(_pane->sections(), "nops"), -1);
    EXPECT_TRUE(_pane->errorText().isEmpty());
}

TEST_F(SectionTimerPane_Test, AnInvalidPairShowsTheCoresErrorAndChangesNothing)
{
    EmulatorContext* context = Create("48K");
    ASSERT_NE(context, nullptr);
    BuildSideZone();
    SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(context);

    // The feature off: the core's refusal names it
    _pane->beginAdd();
    QString error;
    EXPECT_FALSE(Apply(context, "nops=#8002:#800C", &error));
    EXPECT_TRUE(error.contains("sectiontimer")) << error.toStdString();
    EXPECT_EQ(_pane->errorText(), error);

    ASSERT_TRUE(_pane->runAction(context, "feature_on"));
    _pane->refresh(context, false);
    const std::vector<std::string> before = PairTexts(timer);
    for (const char* bad : {"nops=#8002", "nops=nowhere:#800C", "op1=#9000:#9001"})
    {
        _pane->beginAdd();
        _pane->kindBox()->setCurrentIndex(0);
        EXPECT_FALSE(Apply(context, bad, &error)) << bad;
        EXPECT_FALSE(error.isEmpty()) << bad;
        EXPECT_EQ(_pane->errorText(), error) << bad;
        EXPECT_TRUE(_pane->editor()->isVisibleTo(_pane)) << "the editor stays for a fix: " << bad;
        EXPECT_EQ(PairTexts(timer), before) << bad;
    }
    // An opcode another pair uses
    _pane->kindBox()->setCurrentIndex(1);
    EXPECT_FALSE(Apply(context, "again=#40:#7F", &error));
    EXPECT_FALSE(error.isEmpty());
    EXPECT_EQ(PairTexts(timer), before);
    // An edit that does not parse keeps the old pair
    _pane->refresh(context, false);
    ASSERT_TRUE(_pane->beginEdit(0));
    EXPECT_FALSE(Apply(context, "op1=#40:#00", &error));
    EXPECT_EQ(PairTexts(timer), before);
    // Fixed: the error goes
    _pane->cancelEdit();
    EXPECT_TRUE(_pane->errorText().isEmpty());
}

TEST_F(SectionTimerPane_Test, TheOpcodeMarkersSayWhyNotOnSprinterAndNext)
{
    EmulatorContext* zx48 = Create("48K");
    EmulatorContext* sprinter = Create("SPRINTER");
    EmulatorContext* next = Create("NEXT");
    ASSERT_NE(zx48, nullptr);
    ASSERT_NE(sprinter, nullptr);
    ASSERT_NE(next, nullptr);
    BuildSideZone();

    ASSERT_TRUE(_pane->runAction(zx48, "feature_on"));
    _pane->refresh(zx48, false);
    EXPECT_TRUE(_pane->opcodeText().startsWith("opcode markers on")) << _pane->opcodeText().toStdString();
    EXPECT_TRUE(_pane->opcodesBox()->isEnabled());

    for (EmulatorContext* context : {sprinter, next})
    {
        ASSERT_TRUE(_pane->runAction(context, "feature_on"));
        _pane->refresh(context, false);
        const std::string reason = SectionTimerAnalyzer::Find(context)->OpcodeMarkersRefusal();
        ASSERT_FALSE(reason.empty());
        EXPECT_TRUE(_pane->opcodeText().startsWith("opcode markers off")) << _pane->opcodeText().toStdString();
        EXPECT_TRUE(_pane->opcodeText().contains(QString::fromStdString(reason))) << _pane->opcodeText().toStdString();
        EXPECT_FALSE(_pane->opcodesBox()->isChecked());
        EXPECT_FALSE(_pane->opcodesBox()->isEnabled());
        EXPECT_TRUE(_pane->opcodesBox()->toolTip().contains(QString::fromStdString(reason)));
        // Asked anyway (another client's view of the switch): the core's reason comes back
        QString error;
        EXPECT_FALSE(_pane->runAction(context, "opcodes_on", &error));
        EXPECT_TRUE(error.contains(QString::fromStdString(reason))) << error.toStdString();
        // Address pairs work there
        _pane->beginAdd();
        _pane->kindBox()->setCurrentIndex(0);
        EXPECT_TRUE(Apply(context, "work=#8002:#800C", &error)) << error.toStdString();
    }
    EXPECT_TRUE(_pane->opcodeText().contains("Next")) << _pane->opcodeText().toStdString();
}

TEST_F(SectionTimerPane_Test, PassesArePagedNewestFirstOnePageARead)
{
    EmulatorContext* context = Create("48K");
    ASSERT_NE(context, nullptr);
    BuildSideZone();
    ASSERT_TRUE(_pane->runAction(context, "feature_on"));
    _pane->stackBox()->setChecked(true);
    ASSERT_TRUE(_pane->runAction(context, "start"));  // again, with the stack words
    RunLoop(context, 1);
    const SectionTimerAnalyzer::Result all = SectionTimerAnalyzer::Find(context)->GetResult(0, 0);
    ASSERT_GT(all.passesTotal, 3 * SectionTimerPane::kPageRows);
    ASSERT_TRUE(all.stack);

    // The newest page, following
    _pane->refresh(context, false);
    QTableWidget* passes = _pane->passes();
    ASSERT_EQ(passes->rowCount(), static_cast<int>(SectionTimerPane::kPageRows));
    EXPECT_EQ(_pane->lastPageRead(), SectionTimerPane::kPageRows);
    EXPECT_TRUE(_pane->following());
    EXPECT_EQ(SectionTimerPane::Cell(passes, passes->rowCount() - 1, "#"), QString::number(all.passesTotal - 1));
    EXPECT_EQ(SectionTimerPane::Cell(passes, 0, "Section"), "op1");
    EXPECT_EQ(SectionTimerPane::Cell(passes, 0, "T"), "44");
    EXPECT_EQ(SectionTimerPane::Cell(passes, 0, "T no INT"), "44");
    EXPECT_EQ(SectionTimerPane::Cell(passes, 0, "Stack top").count('#'), 1);
    EXPECT_EQ(SectionTimerPane::Cell(passes, 0, "At PC"), "#8001");
    ASSERT_NE(passes->item(0, 9), nullptr);
    EXPECT_EQ(passes->item(0, 9)->toolTip().count('#'), 8);
    const int op1 = RowOf(_pane->sections(), "op1");
    ASSERT_GE(op1, 0);
    EXPECT_EQ(SectionTimerPane::Cell(_pane->sections(), op1, "Passes"), QString::number(all.passesTotal));
    EXPECT_EQ(SectionTimerPane::Cell(_pane->sections(), op1, "Max T"), "44");

    // Nothing new: nothing read again
    _pane->refresh(context, false);
    EXPECT_EQ(_pane->lastPageRead(), 0u);

    // The scroll to the top: the page before, one page, prepended
    const uint64_t first = _pane->firstPass();
    _pane->requestOlder();
    _pane->refresh(context, false);
    EXPECT_FALSE(_pane->following());
    EXPECT_LE(_pane->lastPageRead(), SectionTimerPane::kPageRows);
    EXPECT_EQ(_pane->firstPass(), first - SectionTimerPane::kPageRows);
    EXPECT_EQ(passes->rowCount(), static_cast<int>(2 * SectionTimerPane::kPageRows));
    EXPECT_EQ(SectionTimerPane::Cell(passes, 0, "#"), QString::number(first - SectionTimerPane::kPageRows));

    // Held: the machine runs on, the rows stay, no page read
    RunLoop(context, 1);
    _pane->refresh(context, true);
    EXPECT_EQ(_pane->lastPageRead(), 0u);
    EXPECT_EQ(_pane->firstPass(), first - SectionTimerPane::kPageRows);

    // Newest: the newest page again
    _pane->followNewest();
    _pane->refresh(context, true);
    EXPECT_TRUE(_pane->following());
    EXPECT_EQ(passes->rowCount(), static_cast<int>(SectionTimerPane::kPageRows));
    const SectionTimerAnalyzer::Result now = SectionTimerAnalyzer::Find(context)->GetResult(0, 0);
    EXPECT_EQ(SectionTimerPane::Cell(passes, passes->rowCount() - 1, "#"), QString::number(now.passesTotal - 1));

    // Clear: the rows go
    ASSERT_TRUE(_pane->runAction(context, "clear"));
    _pane->refresh(context, false);
    EXPECT_EQ(passes->rowCount(), 0);
}

// A pass goes to its moment (frame, TTD time) and its start marker; an opcode pair's section to where its passes
// start; the disassembly gets the section's average on that row
TEST_F(SectionTimerPane_Test, PassesAndSectionsLeadToTheirMomentAndCode)
{
    EmulatorContext* context = Create("48K");
    ASSERT_NE(context, nullptr);
    BuildSideZone();
    ASSERT_TRUE(_pane->runAction(context, "feature_on"));
    int notesChanged = 0;
    QObject::connect(_pane, &SectionTimerPane::codeNotesChanged, [&]() { notesChanged++; });
    RunLoop(context, 1);
    _pane->refresh(context, false);
    QTableWidget* passes = _pane->passes();
    ASSERT_GT(passes->rowCount(), 0);

    struct Picked
    {
        uint64_t frame = ~0ull;
        uint32_t tinframe = ~0u;
        int pc = -1;
    } picked;
    QObject::connect(_pane, &SectionTimerPane::passPicked, [&](uint64_t frame, uint32_t tinframe, uint16_t pc) {
        picked = {frame, tinframe, pc};
    });
    int address = -1;
    QObject::connect(_pane, &SectionTimerPane::addressPicked, [&](uint16_t a) { address = a; });

    const int last = passes->rowCount() - 1;
    emit passes->cellDoubleClicked(last, 0);
    EXPECT_EQ(picked.pc, 0x8001);
    EXPECT_EQ(QString::number(picked.frame), SectionTimerPane::Cell(passes, last, "Frame"));
    EXPECT_EQ(QString::number(picked.tinframe), SectionTimerPane::Cell(passes, last, "At T")) << "48K: TTD time is T";
    EXPECT_EQ(address, -1) << "a pass asks for its moment, the owner falls back to the code";

    const int op1 = RowOf(_pane->sections(), "op1");
    ASSERT_GE(op1, 0);
    emit _pane->sections()->cellDoubleClicked(op1, 0);
    EXPECT_EQ(address, 0x8001) << "an opcode pair goes to where its passes start";

    EXPECT_GE(notesChanged, 1);
    ASSERT_TRUE(_pane->codeNotes().contains(0x8001));
    EXPECT_EQ(_pane->codeNotes().value(0x8001), "op1: start, avg 44 T");

    // The feature off: no notes left in the disassembly
    ASSERT_TRUE(_pane->runAction(context, "feature_off"));
    _pane->refresh(context, false);
    EXPECT_TRUE(_pane->codeNotes().isEmpty());
}

TEST_F(SectionTimerPane_Test, TheCoresWordThatTheTimerChangedAsksForARead)
{
    EmulatorContext* context = Create("48K");
    ASSERT_NE(context, nullptr);
    BuildSideZone();
    int asked = 0;
    QObject::connect(_pane, &SectionTimerPane::refreshRequested, _pane, [&asked]() { asked++; });
    // Another client switches it on (the feature starts the timer: NC_SECTION_TIMER "started")
    ASSERT_TRUE(context->pFeatureManager->setFeature(Features::kSectionTimer, true));
    EXPECT_TRUE(TestWait::For([&] {
        QCoreApplication::processEvents();
        return asked > 0;
    }));
}

TEST_F(SectionTimerPane_Test, LongNamesAndManyPassesDoNotWidenTheSideZone)
{
    BuildSideZone();
    QApplication::processEvents();
    const int empty = _group->minimumSizeHint().width();  // no machine
    EXPECT_LE(empty, kNarrowSideZone);

    EmulatorContext* context = Create("48K");
    ASSERT_NE(context, nullptr);
    ASSERT_TRUE(_pane->runAction(context, "feature_on"));
    _pane->beginAdd();  // the editor row shown
    _pane->refresh(context, false);
    QApplication::processEvents();
    const int on = _group->minimumSizeHint().width();
    EXPECT_LE(on, kNarrowSideZone);

    // A pair with a long name, a long refusal under the editor, stack words, many passes
    const QString longName = QString("a_section_with_a_rather_long_name_for_the_routine_that_draws_the_sprites");
    ASSERT_TRUE(Apply(context, longName + "=#8002:#800C"));
    _pane->stackBox()->setChecked(true);
    ASSERT_TRUE(_pane->runAction(context, "start"));
    RunLoop(context, 2);
    _pane->beginAdd();
    EXPECT_FALSE(Apply(context, longName + "_and_its_twin=" + longName + "_that_is_not_a_label:#800C"));
    _pane->refresh(context, false);
    QApplication::processEvents();
    ASSERT_GT(_pane->passes()->rowCount(), 100);
    EXPECT_FALSE(_pane->errorText().isEmpty());
    EXPECT_GE(RowOf(_pane->sections(), longName), 0);
    EXPECT_LE(_group->minimumSizeHint().width(), on) << "no machine: " << empty;
    // The texts are there in full (tooltips), drawn elided
    EXPECT_TRUE(_pane->statusText().size() > 40);
}
