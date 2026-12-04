// Tags as chips, one look on every platform: a rounded box per tag painted with the studio's tokens (TagChips), an
// editor that turns typed words into chips and drops them by their cross or by Backspace (TagEditor), and the popup
// that hosts it from a menu or the inspector (TagPopup). Branches and marks use it; a tag is 1..31 of [A-Za-z0-9_.-],
// the core's rule.
#pragma once

#include <QFrame>
#include <QStringList>
#include <QWidget>

#include <functional>

class QFontMetricsF;
class QLineEdit;
class QPainter;

namespace studio
{

namespace TagChips
{
constexpr int kMaxLength = 31;
constexpr qreal kHeight = 20;
constexpr qreal kGap = 4;
constexpr qreal kPad = 7;     // box edge to the text
constexpr qreal kCross = 14;  // the remove cross's cell, right of the text

/// A tag the core accepts: 1..kMaxLength of letters, digits, '_', '-', '.'
[[nodiscard]] bool Valid(const QString& tag);
/// The box width of @p tag, its cross included when @p removable
[[nodiscard]] qreal Width(const QFontMetricsF& metrics, const QString& tag, bool removable);
/// One chip in @p box: @p hot lights its cross (removable chips only)
void Paint(QPainter& p, const QRectF& box, const QString& tag, bool removable, bool hot = false);
/// The cross cell of a removable chip in @p box
[[nodiscard]] QRectF CrossRect(const QRectF& box);
/// Chips on one line from @p left, vertically centred on @p y: those that do not fit before @p right become a "+N"
/// chip; returns the x after the last one painted
qreal PaintRow(QPainter& p, const QStringList& tags, qreal left, qreal right, qreal y);
}  // namespace TagChips

class TagEditor : public QWidget
{
    Q_OBJECT

public:
    /// @p maxTags: 0 no limit
    explicit TagEditor(const QStringList& tags, int maxTags = 0, QWidget* parent = nullptr);

    [[nodiscard]] QStringList Tags() const { return _tags; }
    /// Adds what is typed in the input (if valid and new); true when a chip was added
    bool Commit();
    void Remove(int index);
    [[nodiscard]] QLineEdit* Input() const { return _input; }

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] bool hasHeightForWidth() const override { return true; }
    [[nodiscard]] int heightForWidth(int width) const override;

signals:
    void changed();
    void accepted();  // Enter with nothing typed
    void canceled();  // Escape

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /// The chips' boxes at @p width, and the input's rect after them
    [[nodiscard]] QVector<QRectF> Layout(int width, QRectF* input) const;
    void Relayout();

    QStringList _tags;
    int _maxTags = 0;
    QLineEdit* _input = nullptr;
    QVector<QRectF> _boxes;
    int _hot = -1;  // the chip whose cross is under the pointer
};

class TagPopup : public QFrame
{
    Q_OBJECT

public:
    /// Opens the editor at @p global; @p apply gets the list when it closes changed (Enter, or a click outside);
    /// Escape drops the edits
    static TagPopup* Open(QWidget* parent, const QPoint& global, const QString& title, const QStringList& tags,
                          int maxTags, std::function<void(const QStringList&)> apply);

    [[nodiscard]] TagEditor* Editor() const { return _editor; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    TagPopup(QWidget* parent, const QString& title, const QStringList& tags, int maxTags,
             std::function<void(const QStringList&)> apply);

    QString _title;
    QStringList _initial;
    TagEditor* _editor = nullptr;
    std::function<void(const QStringList&)> _apply;
    bool _canceled = false;
    bool _done = false;
};

}  // namespace studio
