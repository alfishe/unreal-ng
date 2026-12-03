// The smaller painted panels around the timeline: the Program monitor (the machine's picture at the cursor), the
// inspector (the active branch, read only), the header strip (instance, state, connection) and the status line.
#pragma once

#include "widgets/theme.h"

#include <QWidget>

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

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Session& _session;
};

class HeaderStrip : public QWidget
{
    Q_OBJECT

public:
    HeaderStrip(Session& session, StudioConnection& connection, QWidget* parent = nullptr);
    [[nodiscard]] QSize sizeHint() const override;

signals:
    /// A press on the theme switch (system / light / dark)
    void themeRequested(theme::Mode mode);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    Session& _session;
    StudioConnection& _connection;
    QRectF _themeRects[3];  // system, light, dark (laid out by paintEvent)
    int _themeHover = -1;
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
    Session& _session;
    StudioConnection& _connection;
};

}  // namespace studio
