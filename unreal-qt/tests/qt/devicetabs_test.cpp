// The debugger's Devices tab: a tab per device board the machine has (DebugBoards::List: the hand-written GS / NeoGS
// boards, then one per available device catalog report), each drawn by the board renderer (BoardPane) over the board
// read alone. The tabs never widen the side zone (the bar scrolls, a board's content scrolls), only the board in front
// is read, and the tabs follow the machine without rebuilding the panes that stay.

#include <QApplication>
#include <QGroupBox>
#include <QScrollArea>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "debugger/boardpane.h"
#include "debugger/devicetabs.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "widgets/tabscrollarrows.h"

namespace
{
/// The narrowest the debugger's side zone may need for the Devices tab: a few tab arrows and a pane's scroll area,
/// far under the width of one board's content
constexpr int kNarrowSideZone = 300;

bool Listed(const std::vector<DeviceTabs::Board>& boards, const char* id)
{
    return std::any_of(boards.begin(), boards.end(), [id](const DeviceTabs::Board& b) { return b.id == id; });
}
}  // namespace

class DeviceTabs_Test : public ::testing::Test
{
protected:
    void TearDown() override
    {
        for (const std::shared_ptr<Emulator>& e : _emulators)
            EmulatorManager::GetInstance()->RemoveEmulator(e->GetUUID());
    }
    EmulatorContext* Create(const char* model)
    {
        std::shared_ptr<Emulator> e = EmulatorManager::GetInstance()->CreateEmulatorWithModel("device-tabs-test", model, LoggerLevel::LogError);
        if (!e)
            return nullptr;
        _emulators.push_back(e);
        return e->GetContext();
    }
    /// The side zone as the debugger builds it: a group box around document-mode tabs that scroll, a PC history
    /// stand-in, then the Devices tab
    void BuildSideZone()
    {
        _group = std::make_unique<QGroupBox>("PC history");
        auto* layout = new QVBoxLayout(_group.get());
        _side = new QTabWidget(_group.get());
        _side->setDocumentMode(true);
        UseEndScrollArrows(_side->tabBar());
        _side->addTab(new QWidget(_side), "PC history");
        _devices = new DeviceTabs(_side);
        _side->addTab(_devices, "Devices");
        _side->setCurrentWidget(_devices);
        layout->addWidget(_side);
        // Shown (offscreen platform: nothing on screen) so that layouts and size hints are those of a real window
        _group->resize(320, 600);
        _group->show();
    }
    std::vector<std::shared_ptr<Emulator>> _emulators;
    std::unique_ptr<QGroupBox> _group;
    QTabWidget* _side = nullptr;
    DeviceTabs* _devices = nullptr;
};

TEST_F(DeviceTabs_Test, ShortTitlesKeepTheFullNameOut)
{
    EXPECT_EQ(ShortTabTitle("Screen"), "Screen");
    EXPECT_EQ(ShortTabTitle("MultiSound GS card CPU profiler"), QString("MultiSound GS c") + QChar(0x2026));
    EXPECT_LE(ShortTabTitle("MultiSound GS card CPU profiler").size(), 16);
}

TEST_F(DeviceTabs_Test, ANextListsItsBoardsAsTabsWithShortTitles)
{
    EmulatorContext* next = Create("NEXT");
    ASSERT_NE(next, nullptr);
    const std::vector<DeviceTabs::Board> boards = DeviceTabs::List(next);
    EXPECT_TRUE(Listed(boards, "screen"));
    EXPECT_TRUE(Listed(boards, "next-regs"));
    EXPECT_TRUE(Listed(boards, "next-mmu"));
    EXPECT_FALSE(Listed(boards, "sprinter"));  // only the reports this machine has

    BuildSideZone();
    EXPECT_TRUE(_devices->setBoards(boards));
    ASSERT_EQ(_devices->count(), static_cast<int>(boards.size()));
    for (int i = 0; i < _devices->count(); i++)
    {
        EXPECT_LE(_devices->tabs()->tabText(i).size(), 16) << _devices->tabs()->tabText(i).toStdString();
        EXPECT_TRUE(_devices->tabs()->tabToolTip(i).startsWith(boards[static_cast<size_t>(i)].title));
    }
    // The bar scrolls instead of growing, names are not cut to three letters by the style
    EXPECT_TRUE(_devices->tabs()->tabBar()->usesScrollButtons());
}

TEST_F(DeviceTabs_Test, ManyBoardsDoNotWidenTheSideZone)
{
    BuildSideZone();
    const int empty = _group->minimumSizeHint().width();  // no machine: no boards
    EXPECT_LE(empty, kNarrowSideZone);

    // A Pentagon's few boards, the screen drawn
    EmulatorContext* pentagon = Create("PENTAGON");
    ASSERT_NE(pentagon, nullptr);
    _devices->setBoards(DeviceTabs::List(pentagon));
    _devices->tabs()->setCurrentWidget(_devices->pane("screen"));
    _devices->refresh(pentagon, false);
    QApplication::processEvents();
    const int few = _group->minimumSizeHint().width();
    EXPECT_LE(few, kNarrowSideZone);

    // A Next's many boards, the widest drawn: the registers (hundreds of controls), the screen, the sprites
    EmulatorContext* next = Create("NEXT");
    ASSERT_NE(next, nullptr);
    _devices->setBoards(DeviceTabs::List(next));
    ASSERT_GT(_devices->count(), 15);
    int widestContent = 0;
    for (const char* id : {"next-regs", "screen", "next-sprites"})
    {
        BoardPane* pane = _devices->pane(id);
        ASSERT_NE(pane, nullptr) << id;
        _devices->tabs()->setCurrentWidget(pane);
        _devices->refresh(next, false);
        QApplication::processEvents();  // the new rows show and lay out as in the running window
        EXPECT_TRUE(pane->status().isEmpty()) << id << ": " << pane->status().toStdString();
        EXPECT_FALSE(pane->groupTitles(id).isEmpty()) << id;
        EXPECT_LE(_group->minimumSizeHint().width(), few) << id << " (no machine: " << empty << ")";
        // The content is wider than the zone may be: it scrolls inside the pane
        QScrollArea* scroll = pane->findChild<QScrollArea*>();
        ASSERT_NE(scroll, nullptr);
        EXPECT_TRUE(scroll->widgetResizable());
        widestContent = std::max(widestContent, scroll->widget()->minimumSizeHint().width());
    }
    // A board needs more than the zone: without its scroll area it would have widened the window
    EXPECT_GT(widestContent, few);
}

TEST_F(DeviceTabs_Test, OnlyTheBoardInFrontIsRead)
{
    EmulatorContext* context = Create("SPRINTER");
    ASSERT_NE(context, nullptr);
    BuildSideZone();
    const std::vector<DeviceTabs::Board> boards = DeviceTabs::List(context);
    ASSERT_TRUE(Listed(boards, "sprinter"));
    _devices->setBoards(boards);
    ASSERT_GT(_devices->count(), 2);
    for (int i = 0; i < 3; i++)
        _devices->refresh(context, i % 2 == 1);
    BoardPane* front = _devices->currentPane();
    ASSERT_NE(front, nullptr);
    EXPECT_EQ(front->reads(), 3);
    for (int i = 0; i < _devices->count(); i++)
        if (_devices->tabs()->widget(i) != front)
        {
            EXPECT_EQ(qobject_cast<BoardPane*>(_devices->tabs()->widget(i))->reads(), 0) << i;
        }

    BoardPane* sprinter = _devices->pane("sprinter");
    _devices->tabs()->setCurrentWidget(sprinter);
    _devices->refresh(context, false);
    EXPECT_EQ(sprinter->reads(), 1);
    EXPECT_EQ(front->reads(), 3);
    EXPECT_TRUE(sprinter->status().isEmpty()) << sprinter->status().toStdString();
}

TEST_F(DeviceTabs_Test, TheTabsFollowTheMachineAndKeepThePanesThatStay)
{
    EmulatorContext* pentagon = Create("PENTAGON");
    EmulatorContext* next = Create("NEXT");
    ASSERT_NE(pentagon, nullptr);
    ASSERT_NE(next, nullptr);
    BuildSideZone();
    const std::vector<DeviceTabs::Board> first = DeviceTabs::List(pentagon);
    ASSERT_TRUE(_devices->setBoards(first));
    BoardPane* screen = _devices->pane("screen");
    ASSERT_NE(screen, nullptr);
    _devices->tabs()->setCurrentWidget(screen);
    EXPECT_EQ(_devices->pane("next-regs"), nullptr);

    // The same list again (a refresh, the tab brought to the front): nothing rebuilt
    EXPECT_FALSE(_devices->setBoards(first));
    EXPECT_EQ(_devices->pane("screen"), screen);

    // Another machine: its boards come, the gone ones go, the screen's pane stays in front
    ASSERT_TRUE(_devices->setBoards(DeviceTabs::List(next)));
    EXPECT_NE(_devices->pane("next-regs"), nullptr);
    EXPECT_EQ(_devices->pane("screen"), screen);
    EXPECT_EQ(_devices->currentPane(), screen);

    // No machine: no tabs
    ASSERT_TRUE(_devices->setBoards(DeviceTabs::List(nullptr)));
    EXPECT_EQ(_devices->count(), 0);
}

TEST_F(DeviceTabs_Test, ABoardGoneSaysWhy)
{
    EmulatorContext* pentagon = Create("PENTAGON");
    ASSERT_NE(pentagon, nullptr);
    BuildSideZone();
    // A Next's board listed, read on a Pentagon (the machine changed under the tab): the core's words, no content
    _devices->setBoards({DeviceTabs::Board{"next-regs", "Next registers", "", "catalog", "main"}});
    _devices->refresh(pentagon, false);
    EXPECT_FALSE(_devices->currentPane()->status().isEmpty());
    EXPECT_TRUE(_devices->currentPane()->groupTitles("next-regs").isEmpty());
}
