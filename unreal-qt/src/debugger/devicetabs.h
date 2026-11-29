#pragma once

#include <QString>
#include <QWidget>

#include <string>
#include <vector>

class BoardPane;
class EmulatorContext;
class QTabWidget;

/// @file devicetabs.h
/// @brief The debugger's Devices side tab: every device board the machine has (DebugBoards::List: the hand-written
/// GS / NeoGS boards, `source` "device", then a board for every available DeviceState catalog report, `source`
/// "catalog": screen, ay, fdc, next-regs, sprinter, ...), one inner tab per board, each a BoardPane over that board read
/// alone (DebugBoards::Read), the generic renderer of the card panes. No per-device widget.
///
/// Layout rules (owner, 2026-11-28): the tabs never widen the window. The inner bar scrolls (arrows at both ends, the
/// wheel switches tabs) instead of growing, a tab's text is short (ShortTabTitle) with the full title, id and the
/// device's summary in its tooltip; a board's content scrolls inside the pane's scroll area.
///
/// Reads: only the board in front, at the owner's refresh (a stop, the live cadence of the side tabs); a board in the
/// back costs nothing. The list follows the machine: the owner gives it (List) when the machine changes and when the
/// tab comes to the front; the same ids keep every pane (no rebuild, no flicker), only tooltips follow.
class DeviceTabs : public QWidget
{
    Q_OBJECT

public:
    struct Board
    {
        std::string id;   ///< the board's id ("screen", "next-regs", "neogs")
        QString title;    ///< its full title ("Next registers")
        QString device;   ///< the device's one-line summary ("" none)
        QString source;   ///< "device" (hand-written) or "catalog"
        QString cpu;      ///< the CPU the board belongs to ("main", "gs", "ms")
    };

    explicit DeviceTabs(QWidget* parent = nullptr);

    /// Every board the machine has now (DebugBoards::List); `context` under the caller's lease. Empty: no machine
    static std::vector<Board> List(EmulatorContext* context);

    /// Show `boards`, in order: panes of ids kept stay as they are (with their change marks), the board in front stays
    /// in front while it is listed. True when the tabs changed (ids added, removed or moved)
    bool setBoards(const std::vector<Board>& boards);
    /// Read and show the board in front on `context` (under the caller's lease); `live`: the machine runs
    void refresh(EmulatorContext* context, bool live);
    /// Forget every pane's last stop (another machine)
    void clearMarks();

    int count() const;
    QTabWidget* tabs() const { return _tabs; }
    /// The pane of board `id` (null: not listed)
    BoardPane* pane(const QString& id) const;
    BoardPane* currentPane() const;
    /// The listed ids, in tab order
    const std::vector<std::string>& ids() const { return _ids; }

signals:
    /// Another board came to the front: the owner refreshes (it holds the lease)
    void currentChanged();
    /// A board's action (a hand-written board's button: NeoGS SD insert / eject, flash save): the owner runs it on
    /// `pane` under its lease (BoardPane::runAction)
    void actionRequested(BoardPane* pane, const QString& board, const QString& action, const QString& arg);

private:
    static QString Tooltip(const Board& board);

    QTabWidget* _tabs = nullptr;
    std::vector<std::string> _ids;
};
