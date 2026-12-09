#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QHexView/model/buffer/qmemorybuffer.h>
#include <QHexView/model/qhexdocument.h>
#include <QHexView/model/qhexcursor.h>
#include <QHexView/model/qhexutils.h>
#include <QHexView/qhexview.h>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextDocument>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QToolTip>
#include <QWheelEvent>
#include <QtGlobal>
#include <QtMath>
#include <limits>

#if defined(QHEXVIEW_ENABLE_DIALOGS)
#include <QHexView/dialogs/hexfinddialog.h>
#endif

#if defined(QHEXVIEW_DEBUG)
#include <QDebug>
#define qhexview_fmtprint(fmt, ...) qDebug("%s " fmt, __func__, __VA_ARGS__)
#else
#define qhexview_fmtprint(fmt, ...)
#endif

QHexView::QHexView(QWidget* parent)
    : QAbstractScrollArea(parent), m_fontmetrics(this->font()) {
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    if(f.styleHint() != QFont::TypeWriter) {
        f.setFamily("Monospace"); // Force Monospaced font
        f.setStyleHint(QFont::TypeWriter);
    }

    this->setFont(f);
    this->setMouseTracking(true);
    this->setFocusPolicy(Qt::StrongFocus);
    this->viewport()->setCursor(Qt::IBeamCursor);

    QPalette p = this->palette();
    p.setBrush(QPalette::Window, p.base());

    connect(this->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) { this->updateView(); });

    m_hexmetadata = new QHexMetadata(&m_options, this);
    connect(m_hexmetadata, &QHexMetadata::changed, this,
            [this]() { this->updateView(); });

    m_hexcursor = new QHexCursor(&m_options, this);
    this->setDocument(
        QHexDocument::fromMemory<QMemoryBuffer>(QByteArray(), this));
    this->checkState();

    connect(m_hexcursor, &QHexCursor::positionChanged, this, [this]() {
        m_writing = false;
        if(m_changes > 0)
            m_ensureVisiblePending = true;  // unreal-ng: scrolled once, to the cursor's last place (endChanges)
        else
            this->ensureVisible();
        Q_EMIT positionChanged();
    });

    connect(m_hexcursor, &QHexCursor::modeChanged, this, [this]() {
        m_writing = false;
        this->updateView();
        Q_EMIT modeChanged();
    });
}

QRectF QHexView::headerRect() const {
    if(m_options.hasFlag(QHexFlags::NoHeader))
        return QRectF();

    return QRectF(0, 0, this->endColumnX(), this->lineHeight());
}

QRectF QHexView::addressRect() const {
    qreal y = m_options.hasFlag(QHexFlags::NoHeader) ? 0 : this->lineHeight();

    return QRectF(0, y, this->endColumnX(), this->height() - y);
}

QRectF QHexView::hexRect() const {
    qreal y = m_options.hasFlag(QHexFlags::NoHeader) ? 0 : this->lineHeight();

    return QRectF(this->hexColumnX(), y,
                  this->asciiColumnX() - this->hexColumnX(),
                  this->height() - y);
}

QRectF QHexView::asciiRect() const {
    qreal y = m_options.hasFlag(QHexFlags::NoHeader) ? 0 : this->lineHeight();

    return QRectF(this->asciiColumnX(), y,
                  this->endColumnX() - this->asciiColumnX(),
                  this->height() - y);
}

QHexDocument* QHexView::hexDocument() const { return m_hexdocument; }
QHexCursor* QHexView::hexCursor() const {
    return m_hexdocument ? m_hexcursor : nullptr;
}
const QHexMetadata* QHexView::hexMetadata() const { return m_hexmetadata; }
QHexOptions QHexView::options() const { return m_options; }

void QHexView::setOptions(const QHexOptions& options) {
    auto oldlinelength = m_options.linelength;
    m_options = options;

    if(oldlinelength != m_options.linelength)
        m_hexmetadata->invalidate();

    this->checkAndUpdate();
}

void QHexView::setBaseAddress(quint64 baseaddress) {
    if(m_options.baseaddress == baseaddress)
        return;

    m_options.baseaddress = baseaddress;
    this->checkAndUpdate();
}

void QHexView::setDelegate(QHexDelegate* rd) {
    if(m_hexdelegate == rd)
        return;
    m_hexdelegate = rd;
    this->checkAndUpdate();
}

// unreal-ng: ~QWidget deletes the children (the document when the view owns it, the metadata, the cursor) after this
// view's own part is gone; the document emits modifiedChanged as its undo stack clears, and the slot ran on that
// half-destroyed view (UBSan: member call on an object of type QWidget). Only children: a document owned elsewhere
// may be gone already, and it is not deleted inside ~QWidget
QHexView::~QHexView() {
    for(QObject* child : this->children())
        QObject::disconnect(child, nullptr, this, nullptr);
}

void QHexView::setDocument(QHexDocument* doc) {
    if(!doc)
        doc = QHexDocument::fromMemory<QMemoryBuffer>(QByteArray(), this);
    if(!doc->parent())
        doc->setParent(this);

    m_writing = false;
    m_hexmetadata->clear();
    m_hexcursor->move(0);

    if(m_hexdocument) {
        disconnect(m_hexdocument, &QHexDocument::changed, this, nullptr);
        disconnect(m_hexdocument, &QHexDocument::dataChanged, this, nullptr);
        disconnect(m_hexdocument, &QHexDocument::reset, this, nullptr);
        disconnect(m_hexdocument, &QHexDocument::modifiedChanged, this,
                   nullptr);
    }

    m_hexdocument = doc;

    connect(m_hexdocument, &QHexDocument::reset, this, [this]() {
        m_writing = false;
        m_hexcursor->move(0);
        this->checkAndUpdate(true);
    });

    connect(m_hexdocument, &QHexDocument::dataChanged, this,
            &QHexView::dataChanged);

    connect(m_hexdocument, &QHexDocument::modifiedChanged, this,
            &QHexView::modifiedChanged);

    connect(m_hexdocument, &QHexDocument::changed, this,
            [this]() { this->checkAndUpdate(true); });

    this->checkAndUpdate(true);
}

void QHexView::setData(const QByteArray& ba) { m_hexdocument->setData(ba); }
void QHexView::setData(QHexBuffer* buffer) { m_hexdocument->setData(buffer); }

void QHexView::setCursorMode(QHexCursor::Mode mode) {
    m_hexcursor->setMode(mode);
}

void QHexView::setByteColor(quint8 b, QHexColor c) {
    m_options.bytecolors[b] = c;
    this->checkAndUpdate();
}

void QHexView::setByteForeground(quint8 b, QColor c) {
    m_options.bytecolors[b].foreground = c;
    this->checkAndUpdate();
}

void QHexView::setByteBackground(quint8 b, QColor c) {
    m_options.bytecolors[b].background = c;
    this->checkAndUpdate();
}

void QHexView::setMetadata(qint64 begin, qint64 end, const QColor& fgcolor,
                           const QColor& bgcolor, const QString& comment) {
    m_hexmetadata->setMetadata(begin, end, fgcolor, bgcolor, comment);
}
void QHexView::setForeground(qint64 begin, qint64 end, const QColor& fgcolor) {
    m_hexmetadata->setForeground(begin, end, fgcolor);
}
void QHexView::setBackground(qint64 begin, qint64 end, const QColor& bgcolor) {
    m_hexmetadata->setBackground(begin, end, bgcolor);
}
void QHexView::setComment(qint64 begin, qint64 end, const QString& comment) {
    m_hexmetadata->setComment(begin, end, comment);
}
void QHexView::setMetadataSize(qint64 begin, qint64 length,
                               const QColor& fgcolor, const QColor& bgcolor,
                               const QString& comment) {
    m_hexmetadata->setMetadataSize(begin, length, fgcolor, bgcolor, comment);
}
void QHexView::setForegroundSize(qint64 begin, qint64 length,
                                 const QColor& fgcolor) {
    m_hexmetadata->setForegroundSize(begin, length, fgcolor);
}
void QHexView::setBackgroundSize(qint64 begin, qint64 length,
                                 const QColor& bgcolor) {
    m_hexmetadata->setBackgroundSize(begin, length, bgcolor);
}
void QHexView::setCommentSize(qint64 begin, qint64 length,
                              const QString& comment) {
    m_hexmetadata->setCommentSize(begin, length, comment);
}
void QHexView::removeMetadata(qint64 line) {
    m_hexmetadata->removeMetadata(line);
}
void QHexView::removeBackground(qint64 line) {
    m_hexmetadata->removeBackground(line);
}
void QHexView::removeForeground(qint64 line) {
    m_hexmetadata->removeForeground(line);
}
void QHexView::removeComments(qint64 line) {
    m_hexmetadata->removeComments(line);
}
void QHexView::unhighlight(qint64 line) { m_hexmetadata->unhighlight(line); }
void QHexView::clearMetadata() { m_hexmetadata->clear(); }

void QHexView::reset()
{
    setDocument(QHexDocument::create(this));
}

#if defined(QHEXVIEW_ENABLE_DIALOGS)
void QHexView::showFind() {
    if(!m_hexdlgfind)
        m_hexdlgfind = new HexFindDialog(HexFindDialog::Type::Find, this);
    m_hexdlgfind->show();
}

void QHexView::showReplace() {
    if(!m_hexdlgreplace)
        m_hexdlgreplace = new HexFindDialog(HexFindDialog::Type::Replace, this);
    m_hexdlgreplace->show();
}
#endif

void QHexView::undo() {
    if(m_hexdocument)
        m_hexdocument->undo();
}
void QHexView::redo() {
    if(m_hexdocument)
        m_hexdocument->redo();
}

void QHexView::cut(bool hex) {
    this->copy(hex);
    if(m_readonly)
        return;

    if(m_hexcursor->hasSelection())
        this->removeSelection();
    else
        m_hexdocument->remove(m_hexcursor->offset(), 1);
}

void QHexView::copyAs(CopyMode mode) const {
    QClipboard* c = qApp->clipboard();

    QByteArray bytes = m_hexcursor->hasSelection()
                           ? m_hexcursor->selectedBytes()
                           : m_hexdocument->read(m_hexcursor->offset(), 1);

    switch(mode) {
        case CopyMode::HexArrayCurly:
        case CopyMode::HexArraySquare: {
            QString hexchar;
            int i = 0;

            for(char b : bytes) {
                if(!hexchar.isEmpty()) {
                    hexchar += ", ";
                    if(m_options.copybreak && !(++i % m_options.linelength))
                        hexchar += "\n";
                }

                hexchar +=
                    "0x" + QString::number(static_cast<uint>(b), 16).toUpper();
            }

            c->setText(
                QString(mode == CopyMode::HexArraySquare ? "[%1]" : "{%1}")
                    .arg(hexchar));
            break;
        }

        case CopyMode::HexArrayChar: {
            QString hexchar;

            for(char b : bytes)
                hexchar +=
                    "\\x" + QString::number(static_cast<uint>(b), 16).toUpper();

            c->setText(QString("\"%1\"").arg(hexchar));
            break;
        }

        default: {
            QString hexchar;

            for(int i = 0; i < bytes.size(); i++) {
                if(!(i % m_options.grouplength)) {
                    if(!hexchar.isEmpty()) {
                        hexchar += ", ";
                        if(m_options.copybreak && !(i % m_options.linelength))
                            hexchar += "\n";
                    }

                    hexchar += "0x";
                }

                hexchar += QString("%1")
                               .arg(static_cast<uint>(bytes[i]), 2, 16,
                                    QLatin1Char('0'))
                               .toUpper();
            }

            c->setText(hexchar);
            break;
        }
    }
}

void QHexView::copy(bool hex) const {
    QClipboard* c = qApp->clipboard();

    QByteArray bytes = m_hexcursor->hasSelection()
                           ? m_hexcursor->selectedBytes()
                           : m_hexdocument->read(m_hexcursor->offset(), 1);

    if(hex)
        bytes = QHexUtils::toHex(bytes, ' ').toUpper();
    c->setText(bytes);
}

void QHexView::paste(bool hex) {
    if(m_readonly)
        return;

    QClipboard* c = qApp->clipboard();
    QByteArray pastedata = c->text().toUtf8();
    if(pastedata.isEmpty())
        return;

    this->removeSelection();
    if(hex)
        pastedata = QByteArray::fromHex(pastedata);

    if(m_hexcursor->mode() == QHexCursor::Mode::Insert)
        m_hexdocument->insert(m_hexcursor->offset(), pastedata);
    else
        m_hexdocument->replace(m_hexcursor->offset(), pastedata);
}

void QHexView::clearModified() {
    if(m_hexdocument)
        m_hexdocument->clearModified();
}

void QHexView::selectAll() {
    m_hexcursor->move(0);
    m_hexcursor->select(m_hexdocument->length());
}

void QHexView::removeSelection() {
    if(!m_hexcursor->hasSelection())
        return;
    if(!m_readonly)
        m_hexdocument->remove(m_hexcursor->selectionStartOffset(),
                              m_hexcursor->selectionLength() - 1);
    m_hexcursor->clearSelection();
}

void QHexView::switchMode() { m_hexcursor->switchMode(); }

void QHexView::setAddressWidth(unsigned int w) {
    if(w == m_options.addresswidth)
        return;
    m_options.addresswidth = w;
    this->checkState();
}

void QHexView::setScrollSteps(int scrollsteps) {
    m_options.scrollsteps = scrollsteps;
}

void QHexView::setReadOnly(bool r) { m_readonly = r; }

void QHexView::setAutoWidth(bool r) {
    if(m_autowidth == r)
        return;
    m_autowidth = r;
    this->checkState();
}

namespace {
/// unreal-ng: the rows drawHeader / drawDocument make, as texts with their format ranges (what a QTextDocument block
/// holds): insertText as QTextCursor's, a row ends at insertBlock
class QHexRowSink {
public:
    struct Row {
        QString text;
        QList<QTextLayout::FormatRange> formats;
    };

    void insertText(const QString& s, const QTextCharFormat& format = QTextCharFormat()) {
        if(s.isEmpty())
            return;
        if(!m_row.formats.isEmpty() && m_row.formats.back().format == format)
            m_row.formats.back().length += static_cast<int>(s.size());
        else
            m_row.formats.append({static_cast<int>(m_row.text.size()), static_cast<int>(s.size()), format});
        m_row.text += s;
    }
    void setBlockFormat(const QTextBlockFormat& format) { m_block = format; }
    void insertBlock(const QTextBlockFormat& next = QTextBlockFormat()) {
        if(m_block.background().style() != Qt::NoBrush)
            m_blockBackground = true;
        rows.push_back(std::move(m_row));
        m_row = Row();
        m_block = next;
    }
    bool hadBlockBackground() const { return m_blockBackground; }

    std::vector<Row> rows;

private:
    Row m_row;
    QTextBlockFormat m_block;
    bool m_blockBackground{false};
};
} // namespace

bool QHexView::rowPixmapsDrawLikeTheWidget() {
#if defined(Q_OS_APPLE)
    return true;  // CoreText, whatever the platform plugin
#elif defined(Q_OS_WIN)
    // Windows' own font engines unless FreeType was asked for (-platform windows:fontengine=freetype); the offscreen
    // platform draws with FreeType
    static const bool alike = [] {
        if(QGuiApplication::platformName() != QLatin1String("windows"))
            return false;
        const QString spec = qEnvironmentVariable("QT_QPA_PLATFORM") + QLatin1Char(' ') +
                             QCoreApplication::arguments().join(QLatin1Char(' '));
        return !spec.contains(QLatin1String("fontengine=freetype"), Qt::CaseInsensitive);
    }();
    return alike;
#else
    return false;  // FreeType
#endif
}

bool QHexView::paintRows(QPainter* painter, const std::vector<std::pair<qint64, qint64>>& runs, qint64 rows,
                         int headerrows, const QByteArray& key) const {
    // The rows drawn once into pixmaps over the viewport's background, then copied (a QTextLayout's draw of a row of
    // coloured bytes cost more than its making); drawn directly when a pixmap could not match: a background that is
    // no plain color, a row height in fractions of a pixel, a scaled painter, glyphs a pixmap gets otherwise than the
    // widget (rowPixmapsDrawLikeTheWidget)
    const QBrush background = this->viewport()->palette().brush(this->viewport()->backgroundRole());
    const qreal dpr = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
    const QColor text = QPalette().color(QPalette::Text);
    QByteArray layoutsKey = key;
    layoutsKey += QByteArray::number(dpr) + ' ' + QByteArray::number(background.color().rgba()) + ' ' +
                  QByteArray::number(text.rgba());
    if(layoutsKey != m_rowLayoutsKey || m_rowLayouts.size() > 512) {
        m_rowLayouts.clear();
        m_rowPixmaps.clear();
        m_rowLayoutsKey = layoutsKey;
    }
    if(m_rowPixmaps.size() > 96)  // a few views' rows (a pixmap holds a row's pixels)
        m_rowPixmaps.clear();
    const quint64 top = static_cast<quint64>(this->verticalScrollBar()->value());
    // Each view row's layout: kept, or made from its text as the document would lay out its block
    struct Laid {
        qint64 row;
        std::shared_ptr<QTextLayout> layout;
        QByteArray key;
    };
    std::vector<Laid> layouts;
    for(const auto& run : runs)
        for(qint64 row = run.first; row <= run.second; row++) {
            const bool isheader = headerrows != 0 && row == 0;
            const qint64 line = row - headerrows;
            if(!isheader && (line < 0 || line >= rows || top + static_cast<quint64>(line) >= this->lines()))
                continue;
            const QByteArray rowkey = isheader ? QByteArray("H") + this->headerKey()
                                               : this->lineKey(static_cast<qint64>(top) + line);
            std::shared_ptr<QTextLayout>& layout = m_rowLayouts[rowkey];
            if(!layout) {
                QHexRowSink sink;
                if(isheader)
                    this->drawHeader(sink);
                else
                    this->drawDocument(sink, line, line);
                if(sink.hadBlockBackground() || sink.rows.size() != 1) {
                    m_rowLayouts.remove(rowkey);
                    return false;
                }
                auto made = std::make_shared<QTextLayout>(sink.rows.front().text, this->font());
                QTextOption option;
                option.setWrapMode(QTextOption::NoWrap);
                made->setTextOption(option);
                made->setFormats(sink.rows.front().formats);
                made->beginLayout();
                QTextLine textline = made->createLine();
                if(textline.isValid())
                    textline.setPosition(QPointF(0, 0));
                made->endLayout();
                layout = std::move(made);
            }
            layouts.push_back({row, layout, rowkey});
        }
    // A row's height: its line's (the document stacks its blocks so)
    for(const auto& [row, layout, rowkey] : layouts)
        if(layout->lineCount() > 0) {
            m_blockHeight = layout->lineAt(0).height();
            break;
        }
    const qreal x = -this->horizontalScrollBar()->value();
    const bool pixmaps = rowPixmapsDrawLikeTheWidget() && background.style() == Qt::SolidPattern &&
                         background.color().alpha() == 255 &&
                         m_blockHeight > 0 && qFuzzyCompare(m_blockHeight, qRound(m_blockHeight)) &&
                         painter->transform().type() <= QTransform::TxTranslate;
    if(!pixmaps) {
        painter->save();
        painter->setPen(text);  // as QTextDocument::drawContents: the default text colour
        for(const auto& [row, layout, rowkey] : layouts)
            layout->draw(painter, QPointF(x, row * m_blockHeight));
        painter->restore();
        return true;
    }
    const int height = qRound(m_blockHeight);
    for(const auto& [row, layout, rowkey] : layouts) {
        QPixmap& pixmap = m_rowPixmaps[rowkey];
        if(pixmap.isNull()) {
            // As wide as the row's text and a few pixels for a glyph reaching past its advance
            const int width = qCeil(layout->lineCount() > 0 ? layout->lineAt(0).naturalTextWidth() : 0) + 4;
            pixmap = QPixmap(qCeil(width * dpr), qCeil(height * dpr));
            pixmap.setDevicePixelRatio(dpr);
            pixmap.fill(background.color());
            QPainter p(&pixmap);
            p.setRenderHints(painter->renderHints());
            p.setPen(text);
            layout->draw(&p, QPointF(0, 0));
        }
        painter->drawPixmap(QPointF(x, row * height), pixmap);
    }
    return true;
}

void QHexView::paint(QPainter* painter, const QRegion& exposed) const {
    // unreal-ng: a paint of some rows only (endChanges repaints the rows that changed) lays out and draws only them;
    // the rows have one height (one font), so a row's place is its index times that height
    const int headerrows = m_options.hasFlag(QHexFlags::NoHeader) ? 0 : 1;
    const qint64 rows = m_hexdocument->isEmpty() ? 0 : this->visibleLines();
    const QByteArray key = this->paintKey();
    const quint64 top = static_cast<quint64>(this->verticalScrollBar()->value());
    const bool partial = m_blockHeight > 0 && rows > 0 && key == m_paintedKey && top == m_paintedTop &&
                         m_paintedLines.size() == static_cast<size_t>(rows) && !exposed.isEmpty() &&
                         !(QRegion(this->viewport()->rect()) - exposed).isEmpty();
    // The view rows to paint (the header is row 0), as runs of neighbours: [first, last]
    std::vector<std::pair<qint64, qint64>> runs;
    if(partial) {
        std::vector<bool> wanted(static_cast<size_t>(rows + headerrows), false);
        for(const QRect& r : exposed) {
            const qint64 from = qMax<qint64>(0, qFloor(r.top() / m_blockHeight));
            const qint64 to = qMin<qint64>(rows + headerrows - 1, qFloor(r.bottom() / m_blockHeight));
            for(qint64 row = from; row <= to; row++)
                wanted[static_cast<size_t>(row)] = true;
        }
        for(qint64 row = 0; row < rows + headerrows; row++)
            if(wanted[static_cast<size_t>(row)]) {
                if(!runs.empty() && runs.back().second == row - 1)
                    runs.back().second = row;
                else
                    runs.push_back({row, row});
            }
    }
    else
        runs.push_back({0, rows + headerrows - 1});

    bool header = false;
    // unreal-ng: the rows as kept QTextLayouts (paintRows); the document path when a row needs it or the rows have
    // no height yet
    const bool rowpaint = m_rowLayoutsOn && rows > 0 && this->paintRows(painter, runs, rows, headerrows, key);
    if(rowpaint)
        for(const auto& run : runs)
            header = header || (headerrows != 0 && run.first == 0);
    for(const auto& run : runs) {
        if(rowpaint)
            break;
        QTextDocument doc;
        doc.setDocumentMargin(0);
        doc.setUndoRedoEnabled(false);
        doc.setDefaultFont(this->font());

        QTextCursor c(&doc);
        const bool withheader = headerrows != 0 && run.first == 0;
        if(withheader)
            this->drawHeader(c);
        header = header || withheader;
        const qint64 first = qMax<qint64>(0, run.first - headerrows), last = run.second - headerrows;
        if(!partial)
            this->drawDocument(c);
        else if(first <= last)
            this->drawDocument(c, first, last);

        const qreal y = partial ? run.first * m_blockHeight : 0;
        painter->translate(-this->horizontalScrollBar()->value(), y);
        doc.drawContents(painter);
        painter->translate(this->horizontalScrollBar()->value(), -y);

        if(!partial) {
            // The rows' height, when every row has the one height; else every paint stays a whole one
            m_blockHeight = 0;
            QAbstractTextDocumentLayout* layout = doc.documentLayout();
            const QTextBlock firstblock = doc.begin();
            if(firstblock.isValid() && firstblock.next().isValid()) {
                const qreal h = layout->blockBoundingRect(firstblock).height();
                bool uniform = h > 0;
                int n = 0;
                for(QTextBlock b = firstblock; uniform && b.isValid() && n <= rows; b = b.next(), n++)
                    uniform = b.length() <= 1 || qFuzzyCompare(layout->blockBoundingRect(b).height(), h);
                if(uniform)
                    m_blockHeight = h;
            }
        }
    }
    painter->translate(-this->horizontalScrollBar()->value(), 0);
    this->drawSeparators(painter);

    if(header)
        m_paintedHeader = this->headerKey();
    if(!partial) {
        m_paintedKey = key;
        m_paintedTop = top;
        m_paintedLines.assign(static_cast<size_t>(rows), QByteArray());
        for(qint64 r = 0; r < rows; r++)
            m_paintedLines[static_cast<size_t>(r)] = this->lineKey(static_cast<qint64>(top) + r);
    }
    else
        for(const auto& run : runs)
            for(qint64 r = qMax<qint64>(0, run.first - headerrows); r <= run.second - headerrows; r++)
                m_paintedLines[static_cast<size_t>(r)] = this->lineKey(static_cast<qint64>(top) + r);
}

void QHexView::scrollContentsBy(int, int) {
    this->updateView();  // unreal-ng: as QAbstractScrollArea's (a whole repaint), deferred in a batch of changes
}

void QHexView::updateView() {
    if(m_changes > 0)
        m_changesPending = true;
    else
        this->viewport()->update();
}

void QHexView::beginChanges() { m_changes++; }

void QHexView::endChanges() {
    if(m_changes <= 0 || --m_changes > 0)
        return;
    if(m_ensureVisiblePending) {
        m_ensureVisiblePending = false;
        m_changes++;  // the scroll it may make is one of the changes
        this->ensureVisible();
        m_changes--;
    }
    if(!m_changesPending)
        return;
    m_changesPending = false;
    const qint64 rows = m_hexdocument && !m_hexdocument->isEmpty() ? this->visibleLines() : 0;
    if(m_blockHeight <= 0 || rows <= 0 || m_paintedLines.size() != static_cast<size_t>(rows) ||
       this->paintKey() != m_paintedKey) {
        this->viewport()->update();
        return;
    }
    const int headerrows = m_options.hasFlag(QHexFlags::NoHeader) ? 0 : 1;
    const int width = this->viewport()->width();
    const auto rowRect = [&](qint64 row) {
        return QRectF(0, row * m_blockHeight, width, m_blockHeight).toAlignedRect();
    };
    if(headerrows && this->headerKey() != m_paintedHeader)
        this->viewport()->update(rowRect(0));
    const qint64 top = this->verticalScrollBar()->value();
    const qint64 delta = top - static_cast<qint64>(m_paintedTop);
    if(delta != 0) {
        // Scrolled (the cursor's line moved off the middle): the rows on screen move as pixels, below the header
        if(qAbs(delta) >= rows || qAbs(delta) * m_blockHeight != qRound(qAbs(delta) * m_blockHeight)) {
            this->viewport()->update();
            return;
        }
        const int y = qRound(headerrows * m_blockHeight);
        this->viewport()->scroll(0, -qRound(delta * m_blockHeight),
                                 QRect(0, y, width, qMax(0, this->viewport()->height() - y)));
        std::vector<QByteArray> moved(static_cast<size_t>(rows));
        for(qint64 r = 0; r < rows; r++)
            if(r + delta >= 0 && r + delta < rows)
                moved[static_cast<size_t>(r)] = std::move(m_paintedLines[static_cast<size_t>(r + delta)]);
        m_paintedLines = std::move(moved);  // the rows scrolled in are empty: painted again below
        m_paintedTop = static_cast<quint64>(top);
    }
    for(qint64 r = 0; r < rows; r++)
        if(this->lineKey(top + r) != m_paintedLines[static_cast<size_t>(r)])
            this->viewport()->update(rowRect(r + headerrows));
}

namespace {
void appendInt(QByteArray& key, qint64 value) {
    key.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void appendColor(QByteArray& key, const QColor& color) {
    appendInt(key, color.isValid() ? static_cast<qint64>(color.rgba64()) : -1);
}
void appendString(QByteArray& key, const QString& text) {
    appendInt(key, text.size());
    key.append(text.toUtf8());
}
} // namespace

QByteArray QHexView::paintKey() const {
    QByteArray key;  // the vertical scroll is m_paintedTop: endChanges scrolls the rows painted
    appendInt(key, this->horizontalScrollBar()->value());
    appendInt(key, this->viewport()->width());
    appendInt(key, this->viewport()->height());
    appendString(key, this->font().key());
    appendInt(key, static_cast<qint64>(this->palette().cacheKey()));
    appendInt(key, this->hasFocus());
    appendInt(key, static_cast<qint64>(m_hexcursor->mode()));
    appendInt(key, static_cast<qint64>(m_currentarea));
    appendInt(key, m_writing);
    appendInt(key, m_hexdocument ? m_hexdocument->length() : -1);
    appendInt(key, m_hexdocument ? m_hexdocument->isEmpty() : 1);
    appendInt(key, reinterpret_cast<qintptr>(m_hexdelegate));
    appendString(key, m_options.unprintablechar);
    appendString(key, m_options.invalidchar);
    appendString(key, m_options.addresslabel);
    appendString(key, m_options.hexlabel);
    appendInt(key, m_options.hexlabel.isNull());
    appendString(key, m_options.asciilabel);
    appendInt(key, m_options.asciilabel.isNull());
    appendInt(key, static_cast<qint64>(m_options.baseaddress));
    appendInt(key, m_options.flags);
    appendInt(key, m_options.linelength);
    appendInt(key, this->addressWidth());
    appendInt(key, m_options.grouplength);
    for(auto it = m_options.bytecolors.cbegin(); it != m_options.bytecolors.cend(); ++it) {
        appendInt(key, it.key());
        appendColor(key, it->foreground);
        appendColor(key, it->background);
    }
    appendColor(key, m_options.linealternatebackground);
    appendColor(key, m_options.linebackground);
    appendColor(key, m_options.headercolor);
    appendColor(key, m_options.commentcolor);
    appendColor(key, m_options.separatorcolor);
    return key;
}

QByteArray QHexView::headerKey() const {
    QByteArray key;
    appendInt(key, m_hexcursor->column());
    return key;
}

QByteArray QHexView::lineKey(qint64 line) const {
    QByteArray key = this->getLine(line);
    appendInt(key, line);
    if(const QHexMetadataLine* metadata = m_hexmetadata->find(line))
        for(const QHexMetadataItem& item : *metadata) {
            appendInt(key, item.begin);
            appendInt(key, item.end);
            appendColor(key, item.foreground);
            appendColor(key, item.background);
            appendInt(key, item.comment.isEmpty());
        }
    appendInt(key, m_hexcursor->line() == line ? m_hexcursor->column() : -1);
    if(m_hexcursor->hasSelection() && line >= m_hexcursor->selectionStart().line &&
       line <= m_hexcursor->selectionEnd().line) {
        appendInt(key, m_hexcursor->selectionStartOffset());
        appendInt(key, m_hexcursor->selectionEndOffset());
    }
    return key;
}

void QHexView::checkOptions() {
    if(m_options.grouplength > m_options.linelength)
        m_options.grouplength = m_options.linelength;
    
    if(m_options.addresswidth == 0) {  // Only auto-calculate if not manually set
        m_options.addresswidth = this->calcAddressWidth();
    }

    // Round to nearest multiple of 2
    m_options.grouplength =
        1u << (static_cast<unsigned int>(qFloor(m_options.grouplength / 2.0)));

    if(m_options.grouplength <= 1)
        m_options.grouplength = 1;

    if(!m_options.headercolor.isValid())
        m_options.headercolor =
            this->palette().color(QPalette::Normal, QPalette::Highlight);
}

void QHexView::setLineLength(unsigned int l) {
    if(l == m_options.linelength)
        return;
    m_options.linelength = l;
    m_hexmetadata->invalidate();
    this->checkAndUpdate(true);
}

void QHexView::setGroupLength(unsigned int l) {
    if(l == m_options.grouplength)
        return;
    m_options.grouplength = l;
    this->checkAndUpdate(true);
}

void QHexView::checkState() {
    if(!m_hexdocument)
        return;
    this->checkOptions();

    int doclines = static_cast<int>(this->lines()),
        vislines = this->visibleLines(true);
    qint64 vscrollmax = doclines - vislines;
    if(doclines >= vislines)
        vscrollmax++;

    this->verticalScrollBar()->setRange(0, qMax<qint64>(0, vscrollmax));
    this->verticalScrollBar()->setPageStep(vislines - 1);
    this->verticalScrollBar()->setSingleStep(m_options.scrollsteps);

    int vw = this->verticalScrollBar()->isVisible()
                 ? this->verticalScrollBar()->width()
                 : 0;

    static int oldmw = 0;
    if(!oldmw)
        oldmw = this->maximumWidth();
    this->setMaximumWidth(m_autowidth ? qCeil(this->endColumnX() + vw + 3)
                                      : oldmw);

    this->horizontalScrollBar()->setRange(
        0, qMax<int>(0, this->endColumnX() - this->width() + vw + 3));
    this->horizontalScrollBar()->setPageStep(this->width());
}

void QHexView::checkAndUpdate(bool calccolumns) {
    this->checkState();
    if(calccolumns)
        this->calcColumns();
    this->updateView();
}

void QHexView::calcColumns() {
    if(!m_hexdocument)
        return;

    m_hexcolumns.clear();
    m_hexcolumns.reserve(m_options.linelength);

    auto x = this->hexColumnX(), cw = this->cellWidth() * 2;

    for(auto i = 0u; i < m_options.linelength; i++) {
        for(auto j = 0u; j < m_options.grouplength; j++, x += cw)
            m_hexcolumns.push_back(QRect(x, 0, cw, 0));

        x += this->cellWidth();
    }
}

void QHexView::ensureVisible() {
    if(!m_hexdocument)
        return;

    auto pos = m_hexcursor->position();
    auto vlines = this->visibleLines();
    auto scrollValue = this->verticalScrollBar()->value();

    // Calculate target scroll position to center the cursor
    auto targetScroll = pos.line - (vlines / 2);

    // Ensure we don't scroll past the beginning or end
    if (targetScroll < 0) {
        targetScroll = 0;
    } else if (targetScroll > this->lines() - vlines) {
        targetScroll = this->lines() - vlines;
    }

    if (scrollValue != targetScroll) {
        this->verticalScrollBar()->setValue(targetScroll);
    } else {
        this->updateView();
    }
}

void QHexView::drawSeparators(QPainter* p) const {
    if(!m_options.hasFlag(QHexFlags::Separators))
        return;

    auto oldpen = p->pen();
    p->setPen(m_options.separatorcolor.isValid()
                  ? m_options.separatorcolor
                  : this->palette().color(QPalette::Dark));

    if(m_options.hasFlag(QHexFlags::HSeparator)) {
        QLineF l(0, m_fontmetrics.lineSpacing(), this->endColumnX(),
                 m_fontmetrics.lineSpacing());
        if(!m_hexdelegate || !m_hexdelegate->paintSeparator(p, l, this))
            p->drawLine(l);
    }

    if(m_options.hasFlag(QHexFlags::VSeparator)) {
        QLineF l1(this->hexColumnX(), 0, this->hexColumnX(), this->height());
        QLineF l2(this->asciiColumnX(), 0, this->asciiColumnX(),
                  this->height());

        if(!m_hexdelegate ||
           (m_hexdelegate && !m_hexdelegate->paintSeparator(p, l1, this)))
            p->drawLine(l1);

        if(!m_hexdelegate ||
           (m_hexdelegate && !m_hexdelegate->paintSeparator(p, l2, this)))
            p->drawLine(l2);
    }

    p->setPen(oldpen);
}

template<typename Sink>
void QHexView::drawHeader(Sink& c) const {
    if(m_options.hasFlag(QHexFlags::NoHeader))
        return;

    static const auto RESET_FORMAT = [](const QHexOptions& options,
                                        QTextCharFormat& cf) {
        cf = {};
        cf.setForeground(options.headercolor);
    };

    QString addresslabel;
    if(m_hexdelegate)
        addresslabel = m_hexdelegate->addressHeader(this);
    if(addresslabel.isEmpty() && !m_options.addresslabel.isEmpty())
        addresslabel = m_options.addresslabel;

    QTextCharFormat cf;
    RESET_FORMAT(m_options, cf);
    if(m_hexdelegate)
        m_hexdelegate->renderHeaderPart(addresslabel, QHexArea::Address, cf,
                                        this);
    c.insertText(
        " " + QHexView::reduced(addresslabel, this->addressWidth()) + " ", cf);

    if(m_hexdelegate)
        RESET_FORMAT(m_options, cf);

    QString hexlabel;
    if(m_hexdelegate)
        hexlabel = m_hexdelegate->hexHeader(this);
    if(hexlabel.isEmpty())
        hexlabel = m_options.hexlabel;

    if(hexlabel.isNull()) {
        c.insertText(" ", {});

        for(auto i = 0u; i < m_options.linelength; i += m_options.grouplength) {
            QString h = QString::number(i, 16)
                            .rightJustified(m_options.grouplength * 2, '0')
                            .toUpper();

            if(m_hexdelegate) {
                RESET_FORMAT(m_options, cf);
                m_hexdelegate->renderHeaderPart(h, QHexArea::Hex, cf, this);
            }

            if(m_hexcursor->column() == static_cast<qint64>(i) &&
               m_options.hasFlag(QHexFlags::HighlightColumn)) {
                cf.setBackground(this->palette().color(QPalette::Highlight));
                cf.setForeground(
                    this->palette().color(QPalette::HighlightedText));
            }

            c.insertText(h, cf);
            c.insertText(" ", {});
            RESET_FORMAT(m_options, cf);
        }
    }
    else {
        if(m_hexdelegate)
            m_hexdelegate->renderHeaderPart(hexlabel, QHexArea::Hex, cf, this);
        c.insertText(
            " " +
            QHexView::reduced(
                hexlabel, (this->hexColumnWidth() / this->cellWidth()) - 1) +
            " ");
    }

    if(m_hexdelegate)
        RESET_FORMAT(m_options, cf);

    QString asciilabel;
    if(m_hexdelegate)
        asciilabel = m_hexdelegate->asciiHeader(this);
    if(asciilabel.isEmpty())
        asciilabel = m_options.asciilabel;

    if(asciilabel.isNull()) {
        c.insertText(" ", {});

        for(unsigned int i = 0; i < m_options.linelength; i++) {
            QString a = QString::number(i, 16).toUpper();

            if(m_hexdelegate) {
                RESET_FORMAT(m_options, cf);
                m_hexdelegate->renderHeaderPart(a, QHexArea::Ascii, cf, this);
            }

            if(m_hexcursor->column() == static_cast<qint64>(i) &&
               m_options.hasFlag(QHexFlags::HighlightColumn)) {
                cf.setBackground(this->palette().color(QPalette::Highlight));
                cf.setForeground(
                    this->palette().color(QPalette::HighlightedText));
            }

            c.insertText(a, cf);
            RESET_FORMAT(m_options, cf);
        }

        c.insertText(" ", {});
    }
    else {
        if(m_hexdelegate)
            m_hexdelegate->renderHeaderPart(asciilabel, QHexArea::Ascii, cf,
                                            this);
        c.insertText(" " +
                     QHexView::reduced(asciilabel, ((this->endColumnX() -
                                                     this->asciiColumnX() -
                                                     this->cellWidth()) /
                                                    this->cellWidth()) -
                                                       1) +
                     " ");
    }

    QTextBlockFormat bf;
    if(m_options.hasFlag(QHexFlags::StyledHeader))
        bf.setBackground(this->palette().color(QPalette::Window));
    if(m_hexdelegate)
        m_hexdelegate->renderHeader(bf, this);
    c.setBlockFormat(bf);
    c.insertBlock();
}

template<typename Sink>
void QHexView::drawDocument(Sink& c, qint64 first, qint64 last) const {
    if(!m_hexdocument)
        return;

    qreal y = !m_options.hasFlag(QHexFlags::NoHeader) ? this->lineHeight() : 0;
    quint64 line = static_cast<quint64>(this->verticalScrollBar()->value()) + static_cast<quint64>(first);

    QTextCharFormat addrformat;
    addrformat.setForeground(
        this->palette().color(QPalette::Normal, QPalette::Highlight));

    for(qint64 l = first; m_hexdocument->isEmpty() ||
                      (line < this->lines() && l < this->visibleLines() && l <= last);
        l++, line++, y += this->lineHeight()) {
        quint64 address = line * m_options.linelength + this->baseAddress();
        QString addrstr = QString::number(address, 16)
                              .rightJustified(this->addressWidth(), '0')
                              .toUpper();

        // Address Part
        QTextCharFormat acf;
        acf.setForeground(m_options.headercolor);

        if(m_options.hasFlag(QHexFlags::StyledAddress))
            acf.setBackground(this->palette().color(QPalette::Window));

        if(m_hexdelegate)
            m_hexdelegate->renderAddress(address, acf, this);

        if(m_hexcursor->line() == static_cast<qint64>(line) &&
           m_options.hasFlag(QHexFlags::HighlightAddress)) {
            acf.setBackground(this->palette().color(QPalette::Highlight));
            acf.setForeground(this->palette().color(QPalette::HighlightedText));
        }

        c.insertText(" " + addrstr + " ", acf);

        QByteArray linebytes = this->getLine(line);
        c.insertText(" ", {});

        // Hex Part
        for(unsigned int column = 0u; column < m_options.linelength;) {
            QTextCharFormat cf;

            for(unsigned int byteidx = 0u; byteidx < m_options.grouplength;
                byteidx++, column++) {
                QString s;
                quint8 b{};

                if(m_hexdocument->accept(
                       this->positionFromLineCol(line, column))) {
                    s = linebytes.isEmpty() ||
                                column >= static_cast<qint64>(linebytes.size())
                            ? "  "
                            : QString(QHexUtils::toHex(linebytes.mid(column, 1))
                                          .toUpper());
                    b = static_cast<int>(column) < linebytes.size()
                            ? linebytes.at(column)
                            : 0x00;
                }
                else
                    s = QString(m_options.invalidchar).repeated(2);

                cf = this->drawFormat(c, b, s, QHexArea::Hex, line, column,
                                      static_cast<int>(column) <
                                          linebytes.size());
            }

            c.insertText(" ", cf);
        }

        c.insertText(" ", {});

        // Ascii Part
        for(unsigned int column = 0u; column < m_options.linelength; column++) {
            QString s;
            quint8 b{};

            if(m_hexdocument->accept(this->positionFromLineCol(line, column))) {
                s = linebytes.isEmpty() ||
                            column >= static_cast<qint64>(linebytes.size())
                        ? QChar(' ')
                        : (QChar::isPrint(linebytes.at(column))
                               ? QChar(linebytes.at(column))
                               : m_options.unprintablechar);

                b = static_cast<int>(column) < linebytes.size()
                        ? linebytes.at(column)
                        : 0x00;
            }
            else
                s = m_options.invalidchar;

            this->drawFormat(c, b, s, QHexArea::Ascii, line, column,
                             static_cast<int>(column) < linebytes.size());
        }

        QTextBlockFormat bf;

        if(m_options.linealternatebackground.isValid() && line % 2)
            bf.setBackground(m_options.linealternatebackground);
        else if(m_options.linebackground.isValid() && !(line % 2))
            bf.setBackground(m_options.linebackground);

        c.setBlockFormat(bf);
        c.insertBlock({});
        if(m_hexdocument->isEmpty())
            break;
    }
}

unsigned int QHexView::calcAddressWidth() const {
    if(!m_hexdocument)
        return 0;

    auto maxaddr =
        static_cast<quint64>(m_options.baseaddress + m_hexdocument->length());
    if(maxaddr <= std::numeric_limits<quint32>::max())
        return 8;
    return QString::number(maxaddr, 16).size();
}

int QHexView::visibleLines(bool absolute) const {
    int vl = static_cast<int>(
        qCeil(this->viewport()->height() / this->lineHeight()));
    if(!m_options.hasFlag(QHexFlags::NoHeader))
        vl--;
    return absolute ? vl : qMin<int>(this->lines(), vl);
}

qint64 QHexView::getLastColumn(qint64 line) const {
    return this->getLine(line).size() - 1;
}
qint64 QHexView::lastLine() const { return qMax<qint64>(0, this->lines() - 1); }

qreal QHexView::hexColumnWidth() const {
    int l = 0;

    for(auto i = 0u; i < m_options.linelength; i += m_options.grouplength)
        l += (2 * m_options.grouplength) + 1;

    return this->getNCellsWidth(l);
}

unsigned int QHexView::addressWidth() const {
    if(!m_hexdocument || m_options.addresswidth)
        return m_options.addresswidth;
    return this->calcAddressWidth();
}

unsigned int QHexView::lineLength() const { return m_options.linelength; }

bool QHexView::isModified() const {
    return m_hexdocument && m_hexdocument->isModified();
}

bool QHexView::canUndo() const {
    return m_hexdocument && m_hexdocument->canUndo();
}

bool QHexView::canRedo() const {
    return m_hexdocument && m_hexdocument->canRedo();
}

quint64 QHexView::offset() const { return m_hexcursor->offset(); }
quint64 QHexView::address() const { return m_hexcursor->address(); }

QHexPosition QHexView::positionFromOffset(quint64 offset) const {
    QHexPosition opt = QHexPosition::invalid();

    if(offset < static_cast<quint64>(m_hexdocument->length())) {
        opt.line = offset / m_options.linelength;
        opt.column = offset % m_options.linelength;
    }

    return opt;
}

QHexPosition QHexView::positionFromAddress(quint64 address) const {
    return this->positionFromOffset(address - m_options.baseaddress);
}

QHexPosition QHexView::position() const { return m_hexcursor->position(); }

QHexPosition QHexView::selectionStart() const {
    return m_hexcursor->selectionStart();
}

QHexPosition QHexView::selectionEnd() const {
    return m_hexcursor->selectionEnd();
}

quint64 QHexView::selectionStartOffset() const {
    return m_hexcursor->selectionStartOffset();
}

quint64 QHexView::selectionEndOffset() const {
    return m_hexcursor->selectionEndOffset();
}

quint64 QHexView::baseAddress() const { return m_options.baseaddress; }

quint64 QHexView::lines() const {
    if(!m_hexdocument)
        return 0;

    auto lines = static_cast<quint64>(qCeil(
        m_hexdocument->length() / static_cast<double>(m_options.linelength)));
    return !m_hexdocument->isEmpty() && !lines ? 1 : lines;
}

qint64 QHexView::replace(const QVariant& oldvalue, const QVariant& newvalue,
                         qint64 offset, QHexFindMode mode, unsigned int options,
                         QHexFindDirection fd) const {
    auto res =
        QHexUtils::replace(this, oldvalue, newvalue, offset, mode, options, fd);

    if(res.first > -1) {
        m_hexcursor->move(res.first);
        m_hexcursor->selectSize(res.second);
    }

    return res.first;
}

qint64 QHexView::find(const QVariant& value, qint64 offset, QHexFindMode mode,
                      unsigned int options, QHexFindDirection fd) const {
    auto res = QHexUtils::find(this, value, offset, mode, options, fd);

    if(res.first > -1) {
        m_hexcursor->move(res.first);
        m_hexcursor->selectSize(res.second);
    }

    return res.first;
}

// Programmatic navigation with visual position update
void QHexView::gotoOffset(quint64 offset) const
{
    // Ensure that the offset is within the document bounds
    quint64 jumpOffset = offset;
    quint64 dataLength = (quint64)m_hexdocument->length();
    if (jumpOffset > dataLength)
    {
        jumpOffset = dataLength - 1;
    }

    // Clear previous selection
    m_hexcursor->clearSelection();

    QHexPosition newPosition;
    uint8_t lineWidth = options().linelength;
    newPosition.line = jumpOffset / lineWidth;
    newPosition.column = jumpOffset % lineWidth;
    m_hexcursor->move(newPosition);
}

qreal QHexView::hexColumnX() const {
    return this->getNCellsWidth(this->addressWidth() + 2);
}
qreal QHexView::asciiColumnX() const {
    return this->hexColumnX() + this->hexColumnWidth() + this->cellWidth();
}
qreal QHexView::endColumnX() const {
    return this->asciiColumnX() +
           this->getNCellsWidth(m_options.linelength + 1) + this->cellWidth();
}
qreal QHexView::getNCellsWidth(int n) const { return n * this->cellWidth(); }

qreal QHexView::cellWidth() const {
#if QT_VERSION >= QT_VERSION_CHECK(5, 11, 0)
    return m_fontmetrics.horizontalAdvance(" ");
#else
    return m_fontmetrics.width(" ");
#endif
}

qreal QHexView::lineHeight() const { return m_fontmetrics.height(); }

qint64 QHexView::positionFromLineCol(qint64 line, qint64 col) const {
    if(m_hexdocument) {
        return qMin((line * m_options.linelength) + col,
                    m_hexdocument->length());
    }

    return 0;
}

QHexPosition QHexView::positionFromPoint(QPoint pt) const {
    QHexPosition pos = QHexPosition::invalid();
    auto abspt = this->absolutePoint(pt);

    switch(this->areaFromPoint(pt)) {
        case QHexArea::Hex: {
            pos.column = -1;

            for(qint64 i = 0; i < m_hexcolumns.size(); i++) {
                if(m_hexcolumns.at(i).left() > abspt.x())
                    break;
                pos.column = i;
            }

            break;
        }

        case QHexArea::Ascii:
            pos.column = qMax<qint64>(
                qFloor((abspt.x() - this->asciiColumnX()) / this->cellWidth()) -
                    1,
                0);
            break;
        case QHexArea::Address: pos.column = 0; break;
        case QHexArea::Header: return QHexPosition::invalid();
        default: break;
    }

    pos.line = qMin<qint64>(this->verticalScrollBar()->value() +
                                (abspt.y() / this->lineHeight()),
                            this->lines());
    if(!m_options.hasFlag(QHexFlags::NoHeader))
        pos.line = qMax<qint64>(0, pos.line - 1);

    auto docline = this->getLine(pos.line);
    pos.column =
        qMin<qint64>(pos.column, docline.isEmpty() ? 0 : docline.size());

    qhexview_fmtprint("line: %lld, col: %lld", pos.line, pos.column);
    return pos;
}

QPoint QHexView::absolutePoint(QPoint pt) const {
    return pt + QPoint(this->horizontalScrollBar()->value(), 0);
}

QHexArea QHexView::areaFromPoint(QPoint pt) const {
    pt = this->absolutePoint(pt);
    qreal line =
        this->verticalScrollBar()->value() + pt.y() / this->lineHeight();

    if(!m_options.hasFlag(QHexFlags::NoHeader) && !qFloor(line))
        return QHexArea::Header;
    if(pt.x() < this->hexColumnX())
        return QHexArea::Address;
    if(pt.x() < this->asciiColumnX())
        return QHexArea::Hex;
    if(pt.x() < this->endColumnX())
        return QHexArea::Ascii;
    return QHexArea::Extra;
}

template<typename Sink>
QTextCharFormat QHexView::drawFormat(Sink& c, quint8 b, const QString& s,
                                     QHexArea area, qint64 line, qint64 column,
                                     bool applyformat) const {
    QTextCharFormat cf, selcf;
    QHexPosition pos{line, column};

    if(applyformat) {
        auto offset = m_hexcursor->positionToOffset(pos);
        bool hasdelegate =
            m_hexdelegate && m_hexdelegate->render(offset, b, cf, this);

        if(!hasdelegate) {
            auto it = m_options.bytecolors.find(b);

            if(it != m_options.bytecolors.end()) {
                if(it->background.isValid())
                    cf.setBackground(it->background);
                if(it->foreground.isValid())
                    cf.setForeground(it->foreground);
            }
        }

        const auto* metadataline = m_hexmetadata->find(line);

        if(metadataline) {
            for(const auto& metadata : *metadataline) {
                if(offset < metadata.begin || offset >= metadata.end)
                    continue;

                if(!hasdelegate) {
                    if(metadata.foreground.isValid())
                        cf.setForeground(metadata.foreground);

                    if(metadata.background.isValid()) {
                        cf.setBackground(metadata.background);

                        if(!metadata.foreground.isValid())
                            cf.setForeground(
                                this->getReadableColor(metadata.background));
                    }
                }

                if(!metadata.comment.isEmpty()) {
                    cf.setUnderlineColor(
                        m_options.commentcolor.isValid()
                            ? m_options.commentcolor
                            : this->palette().color(QPalette::WindowText));
                    cf.setUnderlineStyle(
                        QTextCharFormat::UnderlineStyle::SingleUnderline);
                }

                if(offset == metadata.begin) // Remove previous metadata's
                                             // style, if needed
                {
                    if(metadata.comment.isEmpty())
                        selcf.setUnderlineStyle(
                            QTextCharFormat::UnderlineStyle::NoUnderline);
                    if(!metadata.foreground.isValid())
                        selcf.setForeground(Qt::color1);
                    if(!metadata.background.isValid())
                        selcf.setBackground(Qt::transparent);
                }

                if(offset < metadata.end - 1 &&
                   column < this->getLastColumn(line))
                    selcf = cf;
            }
        }

        if(hasdelegate && column < this->getLastColumn(line))
            selcf = cf;
    }

    if(this->hexCursor()->isSelected(line, column)) {
        auto offset = this->hexCursor()->positionToOffset(pos);
        auto selend = this->hexCursor()->selectionEndOffset();

        cf.setBackground(
            this->palette().color(QPalette::Normal, QPalette::Highlight));
        cf.setForeground(
            this->palette().color(QPalette::Normal, QPalette::HighlightedText));
        if(offset < selend && column < this->getLastColumn(line))
            selcf = cf;
    }

    if(this->hexCursor()->position() == pos) {
        auto cursorbg = this->palette().color(
            this->hasFocus() ? QPalette::Normal : QPalette::Disabled,
            QPalette::WindowText);
        auto cursorfg = this->palette().color(
            this->hasFocus() ? QPalette::Normal : QPalette::Disabled,
            QPalette::Base);
        auto discursorbg =
            this->palette().color(QPalette::Disabled, QPalette::WindowText);
        auto discursorfg =
            this->palette().color(QPalette::Disabled, QPalette::Base);

        switch(m_hexcursor->mode()) {
            case QHexCursor::Mode::Insert:
                cf.setUnderlineColor(m_currentarea == area ? cursorbg
                                                           : discursorbg);
                cf.setUnderlineStyle(
                    QTextCharFormat::UnderlineStyle::SingleUnderline);
                break;

            case QHexCursor::Mode::Overwrite:
                cf.setBackground(m_currentarea == area ? cursorbg
                                                       : discursorbg);
                cf.setForeground(m_currentarea == area ? cursorfg
                                                       : discursorfg);
                break;
        }
    }

    c.insertText(s, cf);
    return selcf;
}

void QHexView::moveNext(bool select) {
    auto line = this->hexCursor()->line(), column = this->hexCursor()->column();

    if(column >= m_options.linelength - 1) {
        line++;
        column = 0;
    }
    else
        column++;

    qint64 offset =
        this->hexCursor()->mode() == QHexCursor::Mode::Insert ? 1 : 0;
    if(select)
        this->hexCursor()->select(
            qMin<qint64>(line, this->lines()),
            qMin<qint64>(column, this->getLastColumn(line) + offset));
    else
        this->hexCursor()->move(
            qMin<qint64>(line, this->lines()),
            qMin<qint64>(column, this->getLastColumn(line) + offset));
}

void QHexView::movePrevious(bool select) {
    auto line = this->hexCursor()->line(), column = this->hexCursor()->column();

    if(column <= 0) {
        if(!line)
            return;
        column = this->getLine(--line).size() - 1;
    }
    else
        column--;

    if(select)
        this->hexCursor()->select(
            qMin<qint64>(line, this->lines()),
            qMin<qint64>(column, this->getLastColumn(line)));
    else
        this->hexCursor()->move(
            qMin<qint64>(line, this->lines()),
            qMin<qint64>(column, this->getLastColumn(line)));
}

bool QHexView::keyPressMove(QKeyEvent* e) {
    if(e->matches(QKeySequence::MoveToNextChar) ||
       e->matches(QKeySequence::SelectNextChar))
        this->moveNext(e->matches(QKeySequence::SelectNextChar));
    else if(e->matches(QKeySequence::MoveToPreviousChar) ||
            e->matches(QKeySequence::SelectPreviousChar))
        this->movePrevious(e->matches(QKeySequence::SelectPreviousChar));
    else if(e->matches(QKeySequence::MoveToNextLine) ||
            e->matches(QKeySequence::SelectNextLine)) {
        if(this->hexCursor()->line() == this->lastLine())
            return true;
        auto nextline = this->hexCursor()->line() + 1;
        if(e->matches(QKeySequence::MoveToNextLine))
            this->hexCursor()->move(nextline, this->hexCursor()->column());
        else
            this->hexCursor()->select(nextline, this->hexCursor()->column());
    }
    else if(e->matches(QKeySequence::MoveToPreviousLine) ||
            e->matches(QKeySequence::SelectPreviousLine)) {
        if(!this->hexCursor()->line())
            return true;
        auto prevline = this->hexCursor()->line() - 1;
        if(e->matches(QKeySequence::MoveToPreviousLine))
            this->hexCursor()->move(prevline, this->hexCursor()->column());
        else
            this->hexCursor()->select(prevline, this->hexCursor()->column());
    }
    else if(e->matches(QKeySequence::MoveToNextPage) ||
            e->matches(QKeySequence::SelectNextPage)) {
        if(this->lastLine() == this->hexCursor()->line())
            return true;
        auto pageline = qMin(this->lastLine(),
                             this->hexCursor()->line() + this->visibleLines());
        if(e->matches(QKeySequence::MoveToNextPage))
            this->hexCursor()->move(pageline, this->hexCursor()->column());
        else
            this->hexCursor()->select(pageline, this->hexCursor()->column());
    }
    else if(e->matches(QKeySequence::MoveToPreviousPage) ||
            e->matches(QKeySequence::SelectPreviousPage)) {
        if(!this->hexCursor()->line())
            return true;
        auto pageline =
            qMax<qint64>(0, this->hexCursor()->line() - this->visibleLines());
        if(e->matches(QKeySequence::MoveToPreviousPage))
            this->hexCursor()->move(pageline, this->hexCursor()->column());
        else
            this->hexCursor()->select(pageline, this->hexCursor()->column());
    }
    else if(e->matches(QKeySequence::MoveToStartOfDocument) ||
            e->matches(QKeySequence::SelectStartOfDocument)) {
        if(!this->hexCursor()->line())
            return true;
        if(e->matches(QKeySequence::MoveToStartOfDocument))
            this->hexCursor()->move(0, 0);
        else
            this->hexCursor()->select(0, 0);
    }
    else if(e->matches(QKeySequence::MoveToEndOfDocument) ||
            e->matches(QKeySequence::SelectEndOfDocument)) {
        if(this->lastLine() == this->hexCursor()->line())
            return true;
        if(e->matches(QKeySequence::MoveToEndOfDocument))
            this->hexCursor()->move(
                this->lastLine(),
                this->getLastColumn(this->hexCursor()->line()));
        else
            this->hexCursor()->select(this->lastLine(),
                                      this->getLastColumn(this->lastLine()));
    }
    else if(e->matches(QKeySequence::MoveToStartOfLine) ||
            e->matches(QKeySequence::SelectStartOfLine)) {
        auto offset =
            this->hexCursor()->positionToOffset({this->hexCursor()->line(), 0});
        if(e->matches(QKeySequence::MoveToStartOfLine))
            this->hexCursor()->move(offset);
        else
            this->hexCursor()->select(offset);
    }
    else if(e->matches(QKeySequence::SelectEndOfLine) ||
            e->matches(QKeySequence::MoveToEndOfLine)) {
        auto offset = this->hexCursor()->positionToOffset(
            {this->hexCursor()->line(),
             this->getLastColumn(this->hexCursor()->line())});
        if(e->matches(QKeySequence::SelectEndOfLine))
            this->hexCursor()->select(offset);
        else
            this->hexCursor()->move(offset);
    }
    else
        return false;

    return true;
}

bool QHexView::keyPressTextInput(QKeyEvent* e) {
    if(m_readonly || e->text().isEmpty() ||
       (e->modifiers() & Qt::ControlModifier))
        return false;

    bool atend = m_hexcursor->offset() >= m_hexdocument->length();
    if(atend && m_hexcursor->mode() == QHexCursor::Mode::Overwrite)
        return false;

    char key = e->text().at(0).toLatin1();

    switch(m_currentarea) {
        case QHexArea::Hex: {
            if(!QHexUtils::isHex(key))
                return false;

            bool ok = false;
            auto val = static_cast<quint8>(QString(key).toUInt(&ok, 16));
            if(!ok)
                return false;
            m_hexcursor->removeSelection();

            quint8 ch = m_hexdocument->isEmpty() ||
                                m_hexcursor->offset() >= m_hexdocument->length()
                            ? '\x00'
                            : m_hexdocument->at(m_hexcursor->offset());
            ch = m_writing ? (ch << 4) | val : val;

            if(!m_writing && (m_hexcursor->mode() == QHexCursor::Mode::Insert))
                m_hexdocument->insert(m_hexcursor->offset(), val);
            else
                m_hexdocument->replace(m_hexcursor->offset(), ch);

            m_writing = !m_writing;
            if(!m_writing)
                this->moveNext();

            break;
        }

        case QHexArea::Ascii: {
            if(!QChar::isPrint(key))
                return false;
            m_hexcursor->removeSelection();
            if(m_hexcursor->mode() == QHexCursor::Mode::Insert)
                m_hexdocument->insert(m_hexcursor->offset(), key);
            else
                m_hexdocument->replace(m_hexcursor->offset(), key);
            this->moveNext();
            break;
        }

        default: return false;
    }

    return true;
}

bool QHexView::keyPressAction(QKeyEvent* e) {
    if(e->modifiers() != Qt::NoModifier) {
        if(e->matches(QKeySequence::SelectAll))
            this->selectAll();
        else if(!m_readonly && e->matches(QKeySequence::Undo))
            this->undo();
        else if(!m_readonly && e->matches(QKeySequence::Redo))
            this->redo();
        else if(!m_readonly && e->matches(QKeySequence::Cut))
            this->cut(m_currentarea != QHexArea::Ascii);
        else if(e->matches(QKeySequence::Copy))
            this->copy(m_currentarea != QHexArea::Ascii);
        else if(!m_readonly && e->matches(QKeySequence::Paste))
            this->paste(m_currentarea != QHexArea::Ascii);
        else
            return false;

        return true;
    }

    if(m_readonly)
        return false;

    switch(e->key()) {
        case Qt::Key_Backspace:
        case Qt::Key_Delete: {
            if(!m_hexcursor->hasSelection()) {
                auto offset = m_hexcursor->offset();
                if(offset <= 0)
                    return true;

                if(e->key() == Qt::Key_Backspace)
                    m_hexdocument->remove(offset - 1, 1);
                else
                    m_hexdocument->remove(offset, 1);
            }
            else {
                auto oldpos = m_hexcursor->selectionStart();
                m_hexcursor->removeSelection();
                m_hexcursor->move(oldpos);
            }

            if(e->key() == Qt::Key_Backspace)
                this->movePrevious();
            m_writing = false;
            break;
        }

        case Qt::Key_Insert:
            m_writing = false;
            m_hexcursor->switchMode();
            break;

        default: return false;
    }

    return true;
}

bool QHexView::event(QEvent* e) {
    switch(e->type()) {
        case QEvent::FontChange:
            m_fontmetrics = QFontMetricsF(this->font());
            this->checkAndUpdate(true);
            return true;

        case QEvent::ToolTip: {
            if(m_hexdocument && (m_currentarea == QHexArea::Hex ||
                                 m_currentarea == QHexArea::Ascii)) {
                auto* helpevent = static_cast<QHelpEvent*>(e);
                auto pos = this->positionFromPoint(helpevent->pos());
                auto comment = m_tooltipprovider && pos.isValid()
                                   ? m_tooltipprovider(m_hexcursor->positionToOffset(pos))
                                   : m_hexmetadata->getComment(pos.line, pos.column);
                if(!comment.isEmpty())
                    QToolTip::showText(helpevent->globalPos(), comment);
                else
                    QToolTip::hideText();
                return true;
            }

            break;
        }

        default: break;
    }

    return QAbstractScrollArea::event(e);
}

void QHexView::showEvent(QShowEvent* e) {
    QAbstractScrollArea::showEvent(e);
    this->checkAndUpdate(true);
}

void QHexView::paintEvent(QPaintEvent* e) {
    if(!m_hexdocument)
        return;

    QPainter painter(this->viewport());
    if(m_hexdelegate)
        m_hexdelegate->paint(&painter, this);
    else
        this->paint(&painter, e->region());
}

void QHexView::resizeEvent(QResizeEvent* e) {
    this->checkState();
    QAbstractScrollArea::resizeEvent(e);
}

void QHexView::focusInEvent(QFocusEvent* e) {
    QAbstractScrollArea::focusInEvent(e);
    if(m_hexdocument)
        this->updateView();
}

void QHexView::focusOutEvent(QFocusEvent* e) {
    QAbstractScrollArea::focusOutEvent(e);
    if(m_hexdocument)
        this->updateView();
}

void QHexView::mousePressEvent(QMouseEvent* e) {
    QAbstractScrollArea::mousePressEvent(e);
    if(!m_hexdocument || e->button() != Qt::LeftButton)
        return;

    auto pos = this->positionFromPoint(e->pos());
    if(!pos.isValid())
        return;

    auto area = this->areaFromPoint(e->pos());
    qhexview_fmtprint("%d", static_cast<int>(area));

    switch(area) {
        case QHexArea::Address: this->hexCursor()->move(pos.line, 0); break;
        case QHexArea::Hex:
            m_currentarea = area;
            this->hexCursor()->move(pos);
            break;
        case QHexArea::Ascii:
            m_currentarea = area;
            this->hexCursor()->move(pos.line, pos.column);
            break;
        default: return;
    }

    this->updateView();
}

void QHexView::mouseMoveEvent(QMouseEvent* e) {
    QAbstractScrollArea::mouseMoveEvent(e);
    if(!this->hexCursor())
        return;

    e->accept();
    auto area = this->areaFromPoint(e->pos());

    switch(area) {
        case QHexArea::Header:
            this->viewport()->setCursor(Qt::ArrowCursor);
            return;
        case QHexArea::Address:
            this->viewport()->setCursor(Qt::ArrowCursor);
            break;
        default: this->viewport()->setCursor(Qt::IBeamCursor); break;
    }

    if(e->buttons() == Qt::LeftButton) {
        auto pos = this->positionFromPoint(e->pos());
        if(!pos.isValid())
            return;
        if(area == QHexArea::Ascii || area == QHexArea::Hex)
            m_currentarea = area;
        this->hexCursor()->select(pos);
    }
}

void QHexView::wheelEvent(QWheelEvent* e) {
    e->ignore();

#if defined(Q_OS_MACOS)
    // In macOS scrollbar invisibility should not prevent scrolling from working
    if(!m_hexdocument)
        return;
#else
    if(!m_hexdocument || !this->verticalScrollBar()->isVisible())
        return;
#endif

    // https://doc.qt.io/qt-6/qwheelevent.html
    // "Returns the relative amount that the wheel was rotated, in eighths of a
    // degree." "Most mouse types work in steps of 15 degrees, in which case the
    // delta value is a multiple of 120; i.e., 120 units * 1/8 = 15 degrees."
    int const ydelta = e->angleDelta().y();
    if(0 != ydelta) {
        int const ydeltaAbsolute = qAbs(ydelta);
        int const numberOfLinesToMove =
            (ydeltaAbsolute * m_options.scrollsteps + 119) /
            120; // always move at least 1 line
        int const ydeltaSign = ydelta / ydeltaAbsolute;

        int const oldValue = this->verticalScrollBar()->value();
        int const newValue = oldValue - ydeltaSign * numberOfLinesToMove;
        this->verticalScrollBar()->setValue(newValue);
    }
}

void QHexView::keyPressEvent(QKeyEvent* e) {
    bool handled = false;

    if(this->hexCursor()) {
        handled = this->keyPressMove(e);
        if(!handled)
            handled = this->keyPressAction(e);
        if(!handled)
            handled = this->keyPressTextInput(e);
    }

    if(handled)
        e->accept();
    else
        QAbstractScrollArea::keyPressEvent(e);
}

QString QHexView::reduced(const QString& s, int maxlen) {
    if(s.length() <= maxlen)
        return s.leftJustified(maxlen);
    return s.mid(0, maxlen - 1) + "\u2026";
}

bool QHexView::isColorLight(QColor c) {
    return std::sqrt(0.299 * std::pow(c.red(), 2) +
                     0.587 * std::pow(c.green(), 2) +
                     0.114 * std::pow(c.blue(), 2)) > 127.5;
}

QColor QHexView::getReadableColor(QColor c) const {
    QPalette palette = this->palette();
    return QHexView::isColorLight(c)
               ? palette.color(QPalette::Normal, QPalette::WindowText)
               : palette.color(QPalette::Normal, QPalette::HighlightedText);
}

QByteArray QHexView::selectedBytes() const {
    return m_hexcursor->hasSelection()
               ? m_hexdocument->read(m_hexcursor->selectionStartOffset(),
                                     m_hexcursor->selectionLength())
               : QByteArray{};
}
QByteArray QHexView::getLine(qint64 line) const {
    return m_hexdocument ? m_hexdocument->read(line * m_options.linelength,
                                               m_options.linelength)
                         : QByteArray{};
}
