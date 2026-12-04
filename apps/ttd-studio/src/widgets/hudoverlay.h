// The keyboard and mouse card (? or F1): a dimmed layer over the whole window with the studio's keys and gestures in
// groups, laid out in columns. The keys come from the same table that binds them (MainWindow::AddShortcuts), so the
// card never lists a key that does nothing. Esc, ?, F1 or a click closes it.
#pragma once

#include <QKeySequence>
#include <QString>
#include <QVector>
#include <QWidget>

namespace studio
{

struct KeyHint
{
    QString group;  // "Playback", "Navigate", "Timeline", "Mouse", "Help"
    QString keys;   // as shown on the keycap, in the platform's notation ("⇧←" on macOS, "Shift+Left" elsewhere)
    QString what;
};

class HudOverlay : public QWidget
{
    Q_OBJECT

public:
    /// Covers its parent (follows its size); hidden until Toggle()
    explicit HudOverlay(QWidget* parent);

    /// A key as the card writes it: the platform's notation, except Home / End on macOS (its "↖" / "↘" few know)
    [[nodiscard]] static QString KeyText(const QKeySequence& key);

    void SetHints(QVector<KeyHint> hints);
    [[nodiscard]] const QVector<KeyHint>& Hints() const
    {
        return _hints;
    }
    /// Shows the card over everything, or hides it
    void Toggle();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QVector<KeyHint> _hints;
};

}  // namespace studio
