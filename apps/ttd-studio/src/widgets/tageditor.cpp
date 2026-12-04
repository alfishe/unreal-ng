#include "widgets/tageditor.h"

#include "widgets/theme.h"

#include <QFontMetricsF>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpressionValidator>
#include <QScreen>

#include <algorithm>
#include <utility>

namespace studio
{

namespace
{
constexpr qreal kChipRadius = 5;
constexpr qreal kInset = 6;           // the editor's box to its chips
constexpr qreal kRowGap = 4;
constexpr qreal kMinInput = 90;       // narrower than this, the input goes to the next row
constexpr int kPopupWidth = 340;
constexpr int kPopupPad = 10;
constexpr int kPopupTitle = 26;
constexpr int kPopupHint = 22;

QFont ChipFont()
{
    return theme::Mono(11.5);
}
}  // namespace

/// region <TagChips>

bool TagChips::Valid(const QString& tag)
{
    if (tag.isEmpty() || tag.size() > kMaxLength)
        return false;
    for (const QChar c : tag)
        if (!(c.unicode() < 128 && (c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-') ||
                                    c == QLatin1Char('.'))))
            return false;
    return true;
}

qreal TagChips::Width(const QFontMetricsF& metrics, const QString& tag, bool removable)
{
    return kPad * 2 + metrics.horizontalAdvance(tag) + (removable ? kCross : 0);
}

QRectF TagChips::CrossRect(const QRectF& box)
{
    return QRectF(box.right() - kPad / 2 - kCross, box.top(), kCross, box.height());
}

void TagChips::Paint(QPainter& p, const QRectF& box, const QString& tag, bool removable, bool hot)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF frame = box.adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(theme::kLine2, 1));
    p.setBrush(theme::kButton);
    p.drawRoundedRect(frame, kChipRadius, kChipRadius);
    p.setFont(ChipFont());
    p.setPen(theme::kText);
    const qreal textRight = removable ? CrossRect(box).left() : box.right() - kPad;
    p.drawText(QRectF(box.left() + kPad, box.top(), textRight - box.left() - kPad, box.height()),
               Qt::AlignVCenter | Qt::AlignLeft, tag);
    if (removable)
    {
        const QRectF cell = CrossRect(box);
        const QPointF c = cell.center();
        if (hot)
        {
            p.setPen(Qt::NoPen);
            p.setBrush(theme::kButtonHover);
            p.drawEllipse(c, 6.5, 6.5);
        }
        p.setPen(QPen(hot ? theme::kText : theme::kDim, 1.3, Qt::SolidLine, Qt::RoundCap));
        const qreal r = 3;
        p.drawLine(c + QPointF(-r, -r), c + QPointF(r, r));
        p.drawLine(c + QPointF(-r, r), c + QPointF(r, -r));
    }
    p.restore();
}

qreal TagChips::PaintRow(QPainter& p, const QStringList& tags, qreal left, qreal right, qreal y)
{
    const QFontMetricsF metrics(ChipFont());
    qreal x = left;
    for (qsizetype i = 0; i < tags.size(); ++i)
    {
        const qreal w = Width(metrics, tags[i], false);
        const qsizetype rest = tags.size() - i - 1;
        // Room for this one, and for the "+N" after it when more follow
        const qreal more = rest > 0 ? kGap + Width(metrics, QStringLiteral("+%1").arg(rest), false) : 0;
        if (x + w + more > right)
        {
            const QString plus = QStringLiteral("+%1").arg(tags.size() - i);
            const qreal pw = Width(metrics, plus, false);
            if (x + pw <= right)
            {
                Paint(p, QRectF(x, y - kHeight / 2, pw, kHeight), plus, false);
                x += pw + kGap;
            }
            break;
        }
        Paint(p, QRectF(x, y - kHeight / 2, w, kHeight), tags[i], false);
        x += w + kGap;
    }
    return x;
}

/// endregion </TagChips>

/// region <TagEditor>

TagEditor::TagEditor(const QStringList& tags, int maxTags, QWidget* parent)
    : QWidget(parent)
    , _maxTags(maxTags)
{
    for (const QString& tag : tags)
        if (TagChips::Valid(tag) && !_tags.contains(tag))
            _tags.append(tag);
    setMouseTracking(true);
    setAccessibleName(QStringLiteral("Tags"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    _input = new QLineEdit(this);
    _input->setFrame(false);
    _input->setAttribute(Qt::WA_MacShowFocusRect, false);
    _input->setFont(ChipFont());
    _input->setAccessibleName(QStringLiteral("New tag"));
    _input->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[A-Za-z0-9_.\\-]{0,%1}").arg(TagChips::kMaxLength)), _input));
    QPalette palette = _input->palette();
    palette.setColor(QPalette::Base, Qt::transparent);
    palette.setColor(QPalette::Text, theme::kText);
    palette.setColor(QPalette::PlaceholderText, theme::kDim2);
    palette.setColor(QPalette::Highlight, theme::Alpha(theme::kAccent, 90));
    palette.setColor(QPalette::HighlightedText, theme::kText);
    _input->setPalette(palette);
    _input->installEventFilter(this);
    Relayout();
}

bool TagEditor::Commit()
{
    const QString tag = _input->text().trimmed();
    if (!TagChips::Valid(tag))
        return false;
    _input->clear();
    if (_tags.contains(tag) || (_maxTags > 0 && _tags.size() >= _maxTags))
        return false;
    _tags.append(tag);
    Relayout();
    emit changed();
    return true;
}

void TagEditor::Remove(int index)
{
    if (index < 0 || index >= _tags.size())
        return;
    _tags.removeAt(index);
    _hot = -1;
    Relayout();
    emit changed();
}

QVector<QRectF> TagEditor::Layout(int width, QRectF* input) const
{
    const QFontMetricsF metrics(ChipFont());
    const qreal right = width - kInset;
    QVector<QRectF> boxes;
    qreal x = kInset;
    qreal y = kInset;
    for (const QString& tag : _tags)
    {
        const qreal w = std::min(TagChips::Width(metrics, tag, true), right - kInset);
        if (x > kInset && x + w > right)
        {
            x = kInset;
            y += TagChips::kHeight + kRowGap;
        }
        boxes.append(QRectF(x, y, w, TagChips::kHeight));
        x += w + TagChips::kGap;
    }
    if (x > kInset && right - x < kMinInput)
    {
        x = kInset;
        y += TagChips::kHeight + kRowGap;
    }
    if (input)
        *input = QRectF(x + 2, y, right - x - 2, TagChips::kHeight);
    return boxes;
}

int TagEditor::heightForWidth(int width) const
{
    QRectF input;
    static_cast<void>(Layout(width, &input));  // only where the input lands
    return static_cast<int>(input.bottom() + kInset);
}

QSize TagEditor::sizeHint() const
{
    return {300, heightForWidth(300)};
}

void TagEditor::Relayout()
{
    QRectF input;
    _boxes = Layout(width(), &input);
    _input->setGeometry(input.toAlignedRect());
    const bool full = _maxTags > 0 && _tags.size() >= _maxTags;
    _input->setPlaceholderText(full ? QStringLiteral("%1 tags at most").arg(_maxTags)
                                    : (_tags.isEmpty() ? QStringLiteral("type a tag, Enter adds it")
                                                       : QStringLiteral("add a tag")));
    if (heightForWidth(width()) != height())
        updateGeometry();
    update();
}

void TagEditor::resizeEvent(QResizeEvent*)
{
    Relayout();
}

void TagEditor::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(_input->hasFocus() ? theme::Alpha(theme::kAccent, 160) : theme::kWellLine, 1));
    p.setBrush(theme::kWell);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
    for (int i = 0; i < _boxes.size(); ++i)
        TagChips::Paint(p, _boxes[i], _tags[i], true, i == _hot);
}

void TagEditor::mouseMoveEvent(QMouseEvent* event)
{
    int hot = -1;
    for (int i = 0; i < _boxes.size(); ++i)
        if (TagChips::CrossRect(_boxes[i]).contains(event->position()))
            hot = i;
    if (hot != _hot)
    {
        _hot = hot;
        setCursor(hot >= 0 ? Qt::PointingHandCursor : Qt::IBeamCursor);
        update();
    }
}

void TagEditor::mousePressEvent(QMouseEvent* event)
{
    for (int i = 0; i < _boxes.size(); ++i)
        if (TagChips::CrossRect(_boxes[i]).contains(event->position()))
        {
            Remove(i);
            break;
        }
    _input->setFocus();
}

void TagEditor::leaveEvent(QEvent*)
{
    if (_hot >= 0)
    {
        _hot = -1;
        update();
    }
}

bool TagEditor::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == _input && (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut))
        update();
    if (watched != _input || event->type() != QEvent::KeyPress)
        return QWidget::eventFilter(watched, event);
    const auto* key = static_cast<QKeyEvent*>(event);
    switch (key->key())
    {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (_input->text().trimmed().isEmpty())
            emit accepted();
        else
            Commit();
        return true;
    case Qt::Key_Comma:
    case Qt::Key_Space:
    case Qt::Key_Semicolon:
        Commit();
        return true;
    case Qt::Key_Backspace:
        if (_input->text().isEmpty() && !_tags.isEmpty())
        {
            Remove(static_cast<int>(_tags.size()) - 1);
            return true;
        }
        break;
    case Qt::Key_Escape:
        emit canceled();
        return true;
    default:
        break;
    }
    return QWidget::eventFilter(watched, event);
}

/// endregion </TagEditor>

/// region <TagPopup>

TagPopup::TagPopup(QWidget* parent, const QString& title, const QStringList& tags, int maxTags,
                   std::function<void(const QStringList&)> apply)
    : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
    , _title(title)
    , _initial(tags)
    , _apply(std::move(apply))
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_DeleteOnClose);
    setAccessibleName(title);
    _editor = new TagEditor(tags, maxTags, this);
    _initial = _editor->Tags();
    connect(_editor, &TagEditor::accepted, this, &QWidget::close);
    connect(_editor, &TagEditor::canceled, this, [this] {
        _canceled = true;
        close();
    });
    auto place = [this] {
        const int w = kPopupWidth - kPopupPad * 2;
        const int h = _editor->heightForWidth(w);
        _editor->setGeometry(kPopupPad, kPopupTitle + 2, w, h);
        resize(kPopupWidth, kPopupTitle + 2 + h + kPopupHint + 4);
    };
    connect(_editor, &TagEditor::changed, this, place);
    place();
}

TagPopup* TagPopup::Open(QWidget* parent, const QPoint& global, const QString& title, const QStringList& tags,
                         int maxTags, std::function<void(const QStringList&)> apply)
{
    auto* popup = new TagPopup(parent, title, tags, maxTags, std::move(apply));
    QPoint at = global;
    if (const QScreen* screen = QGuiApplication::screenAt(global))
    {
        const QRect area = screen->availableGeometry();
        at.setX(std::clamp(at.x(), area.left(), std::max(area.left(), area.right() - popup->width())));
        at.setY(std::clamp(at.y(), area.top(), std::max(area.top(), area.bottom() - popup->height() - 60)));
    }
    popup->move(at);
    popup->show();
    popup->_editor->Input()->setFocus();
    return popup;
}

void TagPopup::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(theme::kLine2, 1));
    p.setBrush(theme::kPanel);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
    p.setFont(theme::Ui(12.5, QFont::DemiBold));
    p.setPen(theme::kText);
    p.drawText(QRectF(kPopupPad + 2, 0, width() - kPopupPad * 2, kPopupTitle), Qt::AlignVCenter | Qt::AlignLeft,
               _title);
    p.setFont(theme::Ui(11.5));
    p.setPen(theme::kDim2);
    p.drawText(QRectF(kPopupPad + 2, height() - kPopupHint - 4, width() - kPopupPad * 2, kPopupHint),
               Qt::AlignVCenter | Qt::AlignLeft,
               QStringLiteral("Enter adds · Backspace or × removes · Esc cancels"));
}

void TagPopup::hideEvent(QHideEvent* event)
{
    QFrame::hideEvent(event);
    if (_done)
        return;
    _done = true;
    if (_canceled)
        return;
    _editor->Commit();  // a word typed but not yet added counts
    if (_editor->Tags() != _initial && _apply)
        _apply(_editor->Tags());
}

/// endregion </TagPopup>

}  // namespace studio
