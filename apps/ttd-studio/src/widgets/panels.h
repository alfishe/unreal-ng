// The smaller painted panels around the timeline: the Program monitor (the machine's picture at the cursor), the
// inspector (the active branch, read only), the header strip (instance, state, connection) and the status line.
#pragma once

#include "widgets/accessibility.h"
#include "widgets/theme.h"

#include <QWidget>

#include <utility>

namespace studio
{

class Session;
class StudioConnection;

class Monitor : public QWidget
{
    Q_OBJECT

public:
    explicit Monitor(Session& session, QWidget* parent = nullptr);
    [[nodiscard]] QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Session& _session;
};

class Inspector : public QWidget
{
    Q_OBJECT

public:
    explicit Inspector(Session& session, QWidget* parent = nullptr);
    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

    /// Collapsed: a narrow strip with the panel's name; the tab at the top right folds and unfolds it (remembered,
    /// the expanded width too). Expanded it never gets narrower than kMinWidth
    void SetCollapsed(bool collapsed);
    [[nodiscard]] bool Collapsed() const
    {
        return _collapsed;
    }

    static constexpr int kMinWidth = 260;
    static constexpr int kStripWidth = 30;

signals:
    /// A right click on the branch rows: the branch menu (rename, tags, note, color, pin, delete) of that branch
    void branchMenuRequested(int branchId, const QPoint& global);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    [[nodiscard]] QRectF TabRect() const;
    void PaintTab(QPainter& p);
    void PaintStrip(QPainter& p);

    Session& _session;
    bool _collapsed = false;
    bool _tabHover = false;
    int _expandedWidth = 520;
    double _branchRowsBottom = 0;  // the branch section's rows end here (painted)
    QRectF _tagsRow;               // the active branch's Tags row (painted): a click edits them
    bool _tagsHover = false;
};

class HeaderStrip : public QWidget, public PaintedControls
{
    Q_OBJECT

public:
    HeaderStrip(Session& session, StudioConnection& connection, QWidget* parent = nullptr);
    [[nodiscard]] QSize sizeHint() const override;
    /// The ? button and the theme switch for a screen reader
    [[nodiscard]] QVector<PaintedControl> AccessibleControls() const override;

signals:
    /// A press on the theme switch (system / light / dark)
    void themeRequested(theme::Mode mode);
    /// A press on the ? button (the keyboard and mouse card)
    void helpRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    bool event(QEvent* event) override;

private:
    Session& _session;
    StudioConnection& _connection;
    QRectF _themeRects[3];  // system, light, dark (laid out by paintEvent)
    int _themeHover = -1;
    QRectF _helpRect;       // the ? button left of the theme switch
    bool _helpHover = false;
};

class StatusLine : public QWidget
{
    Q_OBJECT

public:
    StatusLine(Session& session, StudioConnection& connection, QWidget* parent = nullptr);
    [[nodiscard]] QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    /// The position and the history (left)
    [[nodiscard]] QString LeftText() const;
    /// The connection or the last error (right), and whether all is well (the color)
    [[nodiscard]] std::pair<QString, bool> RightText() const;

    Session& _session;
    StudioConnection& _connection;
};

}  // namespace studio
