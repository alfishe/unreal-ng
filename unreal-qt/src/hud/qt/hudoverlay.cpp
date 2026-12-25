#include <cstring>
#include "hudoverlay.h"

#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QWindow>
#include <algorithm>
#include <cmath>

#include "hudanimator.h"
#include "hudtiming.h"

namespace {
QFont resolveIndicatorFont(bool monospace, const std::string& defaultFamily, float fontSize, float uiScale)
{
    if (monospace)
    {
        QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        f.setPointSize(static_cast<int>(fontSize * uiScale));
        f.setBold(true);
        f.setStyleHint(QFont::Monospace);
        return f;
    }
    return QFont(QString::fromStdString(defaultFamily), static_cast<int>(fontSize * uiScale), QFont::Bold);
}
} // namespace

HudOverlay::HudOverlay(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setFocusPolicy(Qt::NoFocus);

    if (parent)
    {
        parent->installEventFilter(this);
        setGeometry(parent->rect());
    }

    _animTimer = new QTimer(this);
    _animTimer->setInterval(16); // ~60 FPS
    connect(_animTimer, &QTimer::timeout, this, &HudOverlay::onAnimationTick);
}

HudOverlay::~HudOverlay()
{
    if (_animTimer)
    {
        _animTimer->stop();
    }
}

void HudOverlay::setModel(std::shared_ptr<HudModel> model)
{
    if (_model == model)
        return;

    _model = model;
    if (_model)
    {
        _model->setChangedCallback([this]() {
            QMetaObject::invokeMethod(this, &HudOverlay::onModelChanged, Qt::QueuedConnection);
        });
    }
    onModelChanged();
}

void HudOverlay::setTheme(HudThemeId themeId)
{
    if (_themeId == themeId)
        return;

    _themeId = themeId;
    if (_model)
    {
        _model->setTheme(themeId);
    }
    update();
}

void HudOverlay::setScaleFactor(float factor)
{
    float clamped = std::clamp(factor, 0.5f, 5.0f);
    if (std::abs(_scaleFactor - clamped) < 1e-3f)
        return;

    _scaleFactor = clamped;
    if (_model)
    {
        _model->setScaleFactor(clamped);
    }
    update();
}

void HudOverlay::setToastPosition(HudTilePosition position)
{
    if (_toastPosition == position)
        return;
    _toastPosition = position;
    if (_model)
    {
        _model->setToastPosition(position);
    }
    update();
}

void HudOverlay::setIndicatorPosition(HudTilePosition position)
{
    if (_indicatorPosition == position)
        return;
    _indicatorPosition = position;
    if (_model)
    {
        _model->setIndicatorPosition(position);
    }
    update();
}

void HudOverlay::syncGeometryWithParent()
{
    if (parentWidget())
    {
        setGeometry(parentWidget()->rect());
        raise();
    }
}

bool HudOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize)
    {
        syncGeometryWithParent();
    }
    return QWidget::eventFilter(watched, event);
}

void HudOverlay::onModelChanged()
{
    // Turned off, the HUD still shows the always-shown elements (an automation session's): the snapshot holds only
    // what is to be drawn
    const auto published = _model ? _model->snapshot() : nullptr;
    if (!_model || !published || published->elements.empty())
    {
        if (_animTimer && _animTimer->isActive())
        {
            _animTimer->stop();
        }
        // Invalidate only the last known element bounds
        if (!_lastIndicatorBounds.isEmpty())
            update(_lastIndicatorBounds);
        if (!_lastToastBounds.isEmpty())
            update(_lastToastBounds);
        if (_lastIndicatorBounds.isEmpty() && _lastToastBounds.isEmpty())
            update();
        return;
    }

    auto snap = _model->snapshot();
    bool hasAnimations = false;
    bool hasBlinkingIndicators = false;
    if (snap)
    {
        for (const auto& el : snap->elements)
        {
            // Toasts and elements with TTL need animation timer
            if (el.kind == HudKind::Toast || el.ttl.count() > 0)
            {
                hasAnimations = true;
            }
            // Recording indicators need animation timer for blinking
            if (el.kind == HudKind::Indicator && el.styleId == "rec")
            {
                hasAnimations = true;
                hasBlinkingIndicators = true;
            }
        }
    }

    _hasActiveAnimations = hasAnimations;
    _hasBlinkingIndicators = hasBlinkingIndicators;
    if (_hasActiveAnimations && _animTimer && !_animTimer->isActive())
    {
        _animTimer->start();
    }
    else if (!_hasActiveAnimations && _animTimer && _animTimer->isActive())
    {
        _animTimer->stop();  // Stop timer when no animations needed
    }

    // Full update when indicators are present to ensure new ones are painted
    // (new indicators may be outside _lastIndicatorBounds)
    if (snap && !snap->elements.empty())
    {
        update();  // Full repaint for indicator changes
        if (_targetWindow)
            _targetWindow->requestUpdate();
    }
    else
    {
        // Targeted update for cleanup
        if (!_lastIndicatorBounds.isEmpty())
            update(_lastIndicatorBounds);
        if (!_lastToastBounds.isEmpty())
            update(_lastToastBounds);
        if (_targetWindow)
            _targetWindow->requestUpdate();
    }
}

void HudOverlay::onAnimationTick()
{
    if (!_model)
        return;

    size_t expiredCount = _model->expire(HudClock::now());
    auto snap = _model->snapshot();

    if (!snap || snap->elements.empty())
    {
        _hasActiveAnimations = false;
        _animTimer->stop();
        if (expiredCount > 0)
        {
            // Targeted update: only invalidate regions with elements
            if (!_lastIndicatorBounds.isEmpty())
                update(_lastIndicatorBounds);
            if (!_lastToastBounds.isEmpty())
                update(_lastToastBounds);
            if (_targetWindow)
                _targetWindow->requestUpdate();
        }
        return;
    }

    // Repaint when elements expired, or while a toast is in its enter/exit animation
    // (opacity / slide change every tick, and the slide moves the tile - and its shadow -
    // outside the bounds recorded at the previous paint)
    bool toastAnimating = false;
    auto now = HudClock::now();
    for (const auto& el : snap->elements)
    {
        if (el.kind != HudKind::Toast)
            continue;
        auto elapsed = now - el.created;
        if (elapsed < HudTiming::AnimEnter || (el.ttl.count() > 0 && elapsed > (el.ttl - HudTiming::AnimExit)))
        {
            toastAnimating = true;
            break;
        }
    }

    // Repaint for: expired elements, animating toasts, or blinking indicators
    if (expiredCount > 0 || toastAnimating || _hasBlinkingIndicators)
    {
        if (!_lastIndicatorBounds.isEmpty())
            update(_lastIndicatorBounds);
        if (!_lastToastBounds.isEmpty())
        {
            // Slide animations move toasts by up to 0.75em vertically between paints
            float uiScale = snap->scaleFactor > 0.0f ? snap->scaleFactor : _scaleFactor;
            int slide = static_cast<int>(16.0f * uiScale) + 1;
            update(_lastToastBounds.adjusted(0, -slide, 0, slide));
        }
        if (_targetWindow)
            _targetWindow->requestUpdate();
    }
}

QImage HudOverlay::getImageFromBuffer(const std::shared_ptr<const HudImageBuffer>& buf)
{
    if (!buf)
        return QImage();

    auto it = _imageCache.find(buf.get());
    if (it != _imageCache.end())
    {
        return it->second.image;
    }

    QImage::Format qfmt = QImage::Format_RGBA8888;
    if (buf->format() == HudPixelFormat::BGRA8888)
    {
        qfmt = QImage::Format_ARGB32_Premultiplied;
    }

    QImage img(buf->data(), buf->width(), buf->height(), buf->stride(), qfmt);
    QImage copy = img.copy();
    if (_imageCache.size() >= kImageCacheMaxSize)
        _imageCache.clear();
    _imageCache[buf.get()] = CachedImage{buf, copy};
    return copy;
}

QPixmap HudOverlay::getCachedTileFrame(const QSize& size, const HudTileFrameStyle& frame, float uiScale)
{
    TileFrameCacheKey key{
        size.width(), size.height(),
        frame.backgroundColor, frame.backgroundGradientEnd,
        frame.borderColor, frame.shadowColor,
        frame.borderRadius * uiScale, frame.borderWidth * uiScale,
        frame.shadowBlur * uiScale, frame.glassEffect
    };

    auto it = _tileFrameCache.find(key);
    if (it != _tileFrameCache.end())
    {
        // Move to front of LRU list
        _tileFrameLruOrder.erase(it->second.second);
        _tileFrameLruOrder.push_front(key);
        it->second.second = _tileFrameLruOrder.begin();
        return it->second.first;
    }

    // Render new pixmap
    QPixmap pixmap(size);
    pixmap.fill(Qt::transparent);
    renderTileFrameToPixmap(pixmap, frame, uiScale);

    // Evict oldest if at capacity
    if (_tileFrameCache.size() >= kTileFrameCacheMaxSize)
    {
        auto& oldest = _tileFrameLruOrder.back();
        _tileFrameCache.erase(oldest);
        _tileFrameLruOrder.pop_back();
    }

    // Insert into cache
    _tileFrameLruOrder.push_front(key);
    _tileFrameCache[key] = {pixmap, _tileFrameLruOrder.begin()};
    return pixmap;
}

void HudOverlay::renderTileFrameToPixmap(QPixmap& pixmap, const HudTileFrameStyle& frame, float uiScale)
{
    int spread = static_cast<int>(std::max(1.0f, 2.0f * uiScale));
    QRect frameRect(spread, 0, pixmap.width() - spread * 2, pixmap.height() - spread * 3);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);

    if (frame.shadowBlur > 0.0f && frame.shadowColor != 0)
    {
        QColor shadowCol = QColor::fromRgba(frame.shadowColor);
        QRect shadowRect = frameRect.adjusted(-spread + 1, spread, spread - 1, spread * 2);

        QPainterPath shadowPath;
        shadowPath.addRoundedRect(shadowRect, frame.borderRadius * uiScale + 2.0, frame.borderRadius * uiScale + 2.0);
        painter.fillPath(shadowPath, shadowCol);
    }

    QPainterPath path;
    path.addRoundedRect(frameRect, frame.borderRadius * uiScale, frame.borderRadius * uiScale);

    if (frame.backgroundGradientEnd != 0)
    {
        QLinearGradient grad(frameRect.topLeft(), frameRect.bottomLeft());
        grad.setColorAt(0.0, QColor::fromRgba(frame.backgroundColor));
        grad.setColorAt(1.0, QColor::fromRgba(frame.backgroundGradientEnd));
        painter.fillPath(path, grad);
    }
    else if (frame.backgroundColor != 0)
    {
        painter.fillPath(path, QColor::fromRgba(frame.backgroundColor));
    }

    if (frame.borderWidth > 0.0f && frame.borderColor != 0)
    {
        QPen borderPen(QColor::fromRgba(frame.borderColor), frame.borderWidth * uiScale);
        painter.setPen(borderPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }
}

QRect HudOverlay::tileDirtyBounds(const QRect& rect, float uiScale)
{
    int spread = static_cast<int>(std::max(1.0f, 2.0f * uiScale));
    return rect.adjusted(-spread - 1, -1, spread + 1, spread * 3 + 1);
}

void HudOverlay::drawWholeTileFrame(QPainter& painter, const QRect& rect, const HudTileFrameStyle& frame, float uiScale)
{
    int spread = static_cast<int>(std::max(1.0f, 2.0f * uiScale));
    QSize cacheSize(rect.width() + spread * 2, rect.height() + spread * 3);
    QPixmap cached = getCachedTileFrame(cacheSize, frame, uiScale);
    painter.drawPixmap(rect.left() - spread, rect.top(), cached);
}

void HudOverlay::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);

    // Clear to transparent before drawing HUD elements
    QPainter painter(this);
    painter.fillRect(rect(), Qt::transparent);

    renderHUD(painter, width(), height(), devicePixelRatio());
}

bool HudOverlay::MovesWithTime(const HudSnapshot& snap)
{
    for (const auto& el : snap.elements)
        if (el.kind == HudKind::Toast || (el.kind == HudKind::Indicator && el.styleId == "rec"))
            return true;
    return false;
}

bool HudOverlay::HasPictureElements(const HudSnapshot& snap)
{
    for (const auto& el : snap.elements)
        if (el.kind != HudKind::Indicator && el.kind != HudKind::Toast)
            return true;
    return false;
}

QRect HudOverlay::DevicePixels(const QRect& logical, float dpr)
{
    if (logical.isEmpty())
        return QRect();
    // Antialiased edges may reach a pixel past the scaled rectangle
    constexpr int kEdge = 1;
    const int left = static_cast<int>(std::floor(logical.left() * dpr)) - kEdge;
    const int top = static_cast<int>(std::floor(logical.top() * dpr)) - kEdge;
    const int right = static_cast<int>(std::ceil((logical.right() + 1) * dpr)) + kEdge;
    const int bottom = static_cast<int>(std::ceil((logical.bottom() + 1) * dpr)) + kEdge;
    return QRect(QPoint(left, top), QPoint(right - 1, bottom - 1));
}

QRect HudOverlay::AlphaBounds(const QImage& image, const QRect& area)
{
    int left = area.right() + 1, top = area.bottom() + 1, right = -1, bottom = -1;
    for (int y = area.top(); y <= area.bottom(); ++y)
    {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        int first = area.left();
        while (first <= area.right() && qAlpha(row[first]) == 0)
            ++first;
        if (first > area.right())
            continue;
        int last = area.right();
        while (qAlpha(row[last]) == 0)
            --last;
        left = std::min(left, first);
        right = std::max(right, last);
        top = std::min(top, y);
        bottom = y;
    }
    return right < 0 ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
}

void HudOverlay::ClearPixels(QImage& image, const QRect& area)
{
    if (area.isEmpty())
        return;
    const size_t bytes = static_cast<size_t>(area.width()) * sizeof(QRgb);
    for (int y = area.top(); y <= area.bottom(); ++y)
        std::memset(reinterpret_cast<QRgb*>(image.scanLine(y)) + area.left(), 0, bytes);  // premultiplied: 0 = clear
}

bool HudOverlay::prepareLayer(int width, int height, float dpr)
{
    const std::shared_ptr<const HudSnapshot> snap = _model ? _model->snapshot() : nullptr;
    if (!snap || snap->elements.empty())
    {
        // Nothing to draw: an empty layer (the last element bounds stay, onModelChanged clears them on screen)
        if (_layerSnapshot || !_layer.isNull())
        {
            _layerSnapshot.reset();
            _layer = QImage();
            _canvas = QImage();
            _layerRect = QRect();
            ++_layerSerial;
        }
        return true;
    }
    if (MovesWithTime(*snap))
        return false;

    const LayerKey key{width, height, dpr, _themeId, _scaleFactor, _toastPosition, _indicatorPosition};
    if (snap == _layerSnapshot && key == _layerKey)
        return true;

    // Drawn at the surface's size, then cut to the pixels drawn: a paint blends only those. The canvas stays between
    // builds, transparent outside what is being drawn: a change costs the elements' area, not the surface's
    const int pixelWidth = std::max(1, static_cast<int>(std::ceil(width * dpr)));
    const int pixelHeight = std::max(1, static_cast<int>(std::ceil(height * dpr)));
    if (_canvas.width() != pixelWidth || _canvas.height() != pixelHeight)
    {
        _canvas = QImage(pixelWidth, pixelHeight, QImage::Format_ARGB32_Premultiplied);
        _canvas.fill(Qt::transparent);
    }
    _canvas.setDevicePixelRatio(dpr);
    {
        QPainter painter(&_canvas);
        drawElements(painter, *snap, width, height, dpr);
    }
    // Tiles draw within their bounds (frame shadow included, tileDirtyBounds); a picture element anywhere
    const QRect surface(0, 0, pixelWidth, pixelHeight);
    const QRect drawn = HasPictureElements(*snap)
                            ? surface
                            : DevicePixels(_lastIndicatorBounds.united(_lastToastBounds), dpr).intersected(surface);
    _layerRect = AlphaBounds(_canvas, drawn);
    _layer = _layerRect.isEmpty() ? QImage() : _canvas.copy(_layerRect);
    _layer.setDevicePixelRatio(dpr);
    ClearPixels(_canvas, drawn);
    _layerSnapshot = snap;
    _layerKey = key;
    ++_layerSerial;
    return true;
}

void HudOverlay::renderHUD(QPainter& painter, int width, int height, float dpr)
{
    if (!_model)
        return;

    if (prepareLayer(width, height, dpr))
    {
        if (_layer.isNull())
            return;
        // 1:1 at device pixels: no filtering, the pixels as drawn
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(QPointF(_layerRect.x() / static_cast<qreal>(dpr), _layerRect.y() / static_cast<qreal>(dpr)),
                          _layer);
        painter.restore();
        return;
    }

    const auto snap = _model->snapshot();
    if (!snap || snap->elements.empty())
        return;
    drawElements(painter, *snap, width, height, dpr);
}

void HudOverlay::drawElements(QPainter& painter, const HudSnapshot& snapshot, int width, int height, float dpr)
{
    const HudSnapshot* snap = &snapshot;

    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    HudSurface surface;
    surface.outputRect = HudRect{0, 0, width, height};
    surface.imageRect = HudRect{0, 0, width, height};
    surface.dpr = dpr;

    // Determine scale factor: at least twice bigger (default 2.0x)
    float uiScale = _scaleFactor;
    if (snap->scaleFactor > 0.0f)
    {
        uiScale = snap->scaleFactor;
    }

    // Resolve active theme
    HudThemeId activeThemeId = (_themeId != HudThemeId::DarkGlass) ? _themeId : snap->themeId;
    const HudTheme& theme = HudTheme::FromId(activeThemeId);

    auto now = HudClock::now();

    // Collect elements by category
    std::vector<const HudElement*> augmentations;
    std::vector<const HudElement*> indicators;
    std::vector<const HudElement*> toasts;

    for (const auto& el : snap->elements)
    {
        if (el.kind == HudKind::Indicator)
        {
            indicators.push_back(&el);
        }
        else if (el.kind == HudKind::Toast)
        {
            toasts.push_back(&el);
        }
        else
        {
            augmentations.push_back(&el);
        }
    }

    // 1. Draw picture augmentations (tiles, tilemaps, images, text)
    for (const auto* el : augmentations)
    {
        drawAugmentation(painter, *el, surface, theme, uiScale);
    }

    // 2. Draw persistent indicators with predefined display positions
    if (!indicators.empty())
    {
        HudTilePosition indPos = (_indicatorPosition != HudTilePosition::TopRight) ? _indicatorPosition : snap->indicatorPosition;
        int rightMargin = static_cast<int>(16 * uiScale);
        int leftMargin = static_cast<int>(16 * uiScale);
        int topMargin = static_cast<int>(14 * uiScale);
        int bottomMargin = static_cast<int>(14 * uiScale);
        int boxHeight = static_cast<int>(20 * uiScale);
        int gap = static_cast<int>(8 * uiScale);

        float pulseAlpha = HudAnimator::EvaluatePulse(now.time_since_epoch(), HudTiming::AnimPulse);

        struct PreparedIndicator {
            const HudElement* element;
            int width;
        };
        std::vector<PreparedIndicator> prepared;
        int totalWidth = 0;
        for (const auto* ind : indicators)
        {
            QFont indFont = resolveIndicatorFont(ind->monospace, theme.indicator.content.fontFamily,
                                                 theme.indicator.content.titleFontSize, uiScale);
            QFontMetrics fm(indFont);

            QString displayText;
            if (ind->styleId == "rec")
            {
                displayText = QString("[ %1 ]").arg(QString::fromStdString(ind->value));
            }
            else if (!ind->title.empty() && !ind->value.empty())
            {
                displayText = QString("%1: %2").arg(QString::fromStdString(ind->title), QString::fromStdString(ind->value));
            }
            else if (!ind->value.empty())
            {
                displayText = QString::fromStdString(ind->value);
            }
            else
            {
                displayText = QString::fromStdString(ind->title);
            }
            int textAdvance = fm.horizontalAdvance(displayText);
            int iconOrDotWidth = !ind->icon.empty() ? static_cast<int>(14 * uiScale) : static_cast<int>(8 * uiScale);
            int boxWidth = textAdvance + iconOrDotWidth + static_cast<int>(28 * uiScale);
            prepared.push_back({ind, boxWidth});
            totalWidth += boxWidth + gap;
        }
        if (!prepared.empty()) totalWidth -= gap;

        int currentX = width - rightMargin;
        int currentY = topMargin;
        bool stackRightToLeft = true;

        switch (indPos)
        {
            case HudTilePosition::TopLeft:
                currentX = leftMargin;
                currentY = topMargin;
                stackRightToLeft = false;
                break;
            case HudTilePosition::BottomLeft:
                currentX = leftMargin;
                currentY = height - bottomMargin - boxHeight;
                stackRightToLeft = false;
                break;
            case HudTilePosition::BottomRight:
                currentX = width - rightMargin;
                currentY = height - bottomMargin - boxHeight;
                stackRightToLeft = true;
                break;
            case HudTilePosition::MidTop:
                currentX = (width - totalWidth) / 2;
                currentY = topMargin;
                stackRightToLeft = false;
                break;
            case HudTilePosition::MidBottom:
                currentX = (width - totalWidth) / 2;
                currentY = height - bottomMargin - boxHeight;
                stackRightToLeft = false;
                break;
            case HudTilePosition::Center:
                currentX = (width - totalWidth) / 2;
                currentY = (height - boxHeight) / 2;
                stackRightToLeft = false;
                break;
            case HudTilePosition::TopRight:
            default:
                currentX = width - rightMargin;
                currentY = topMargin;
                stackRightToLeft = true;
                break;
        }

        QRect indicatorBounds;
        for (const auto& prep : prepared)
        {
            QRect indRect;
            if (stackRightToLeft)
            {
                currentX -= prep.width;
                indRect = QRect(currentX, currentY, prep.width, boxHeight);
                currentX -= gap;
            }
            else
            {
                indRect = QRect(currentX, currentY, prep.width, boxHeight);
                currentX += prep.width + gap;
            }

            drawIndicator(painter, *prep.element, indRect, pulseAlpha, theme, uiScale);

            // Track bounds (including frame shadow) for targeted updates
            indicatorBounds = indicatorBounds.united(tileDirtyBounds(indRect, uiScale));
        }
        _lastIndicatorBounds = indicatorBounds;
    }
    else
    {
        _lastIndicatorBounds = QRect();
    }

    // 3. Draw transient toasts with predefined display positions
    if (!toasts.empty())
    {
        HudTilePosition toastPos = (_toastPosition != HudTilePosition::MidBottom) ? _toastPosition : snap->toastPosition;
        int maxAvailableWidth = width - static_cast<int>(40 * uiScale);
        int toastWidth = std::min(maxAvailableWidth, static_cast<int>(360 * uiScale));
        int toastHeight = static_cast<int>(56 * uiScale);
        int marginX = static_cast<int>(20 * uiScale);
        int marginY = static_cast<int>(24 * uiScale);
        int gap = static_cast<int>(10 * uiScale);

        int startX = (width - toastWidth) / 2;
        int startY = height - marginY - toastHeight;
        int stepY = -(toastHeight + gap);

        switch (toastPos)
        {
            case HudTilePosition::TopLeft:
                startX = marginX;
                startY = marginY;
                stepY = (toastHeight + gap);
                break;
            case HudTilePosition::TopRight:
                startX = width - toastWidth - marginX;
                startY = marginY;
                stepY = (toastHeight + gap);
                break;
            case HudTilePosition::BottomLeft:
                startX = marginX;
                startY = height - marginY - toastHeight;
                stepY = -(toastHeight + gap);
                break;
            case HudTilePosition::BottomRight:
                startX = width - toastWidth - marginX;
                startY = height - marginY - toastHeight;
                stepY = -(toastHeight + gap);
                break;
            case HudTilePosition::MidTop:
                startX = (width - toastWidth) / 2;
                startY = marginY;
                stepY = (toastHeight + gap);
                break;
            case HudTilePosition::Center:
                startX = (width - toastWidth) / 2;
                startY = (height - toastHeight) / 2;
                stepY = (toastHeight + gap);
                break;
            case HudTilePosition::MidBottom:
            default:
                startX = (width - toastWidth) / 2;
                startY = height - marginY - toastHeight;
                stepY = -(toastHeight + gap);
                break;
        }

        int currentY = startY;
        int currentX = startX;

        QRect toastBounds;
        for (const auto* toast : toasts)
        {
            auto elapsed = now - toast->created;
            float opacity = 1.0f;
            float scale = 1.0f;
            float slideY = 0.0f;

            if (toast->ttl.count() > 0 && elapsed > (toast->ttl - HudTiming::AnimExit))
            {
                auto exitElapsed = elapsed - (toast->ttl - HudTiming::AnimExit);
                auto exitState = HudAnimator::EvaluateExit(exitElapsed, toast->exit);
                opacity = exitState.opacity;
                slideY = exitState.slideOffsetEm * 16.0f * uiScale;
            }
            else
            {
                auto enterState = HudAnimator::EvaluateEnter(elapsed, toast->enter);
                opacity = enterState.opacity;
                scale = enterState.scale;
                slideY = enterState.slideOffsetEm * 16.0f * uiScale;
            }

            QRect toastRect(currentX, currentY + static_cast<int>(slideY), toastWidth, toastHeight);

            drawToast(painter, *toast, toastRect, opacity, scale, theme, uiScale);

            // Track bounds (including frame shadow) for targeted updates
            toastBounds = toastBounds.united(tileDirtyBounds(toastRect, uiScale));

            currentY += stepY;
        }
        _lastToastBounds = toastBounds;
    }
    else
    {
        _lastToastBounds = QRect();
    }
}

void HudOverlay::drawAugmentation(QPainter& painter, const HudElement& el, const HudSurface& surface, const HudTheme& theme, float uiScale)
{
    HudRect mapped = MapToDeviceRect(el.rect, el.coordSpace, el.referenceSize, surface, el.position, el.margins, uiScale);
    QRect targetRect(mapped.x, mapped.y, mapped.w, mapped.h);

    painter.save();
    painter.setOpacity(el.opacity);

    const HudTileStyle& tileStyle = theme.resolveStyle(el.styleId);

    if (el.kind == HudKind::Tile)
    {
        // Whole tile framing
        drawWholeTileFrame(painter, targetRect, tileStyle.frame, uiScale);

        // Content area inset by tile padding
        int padL = static_cast<int>(tileStyle.frame.padding.left * uiScale);
        int padT = static_cast<int>(tileStyle.frame.padding.top * uiScale);
        int padR = static_cast<int>(tileStyle.frame.padding.right * uiScale);
        int padB = static_cast<int>(tileStyle.frame.padding.bottom * uiScale);
        QRect contentRect = targetRect.adjusted(padL, padT, -padR, -padB);

        if (el.image)
        {
            QImage qimg = getImageFromBuffer(el.image);
            if (!qimg.isNull())
            {
                if (!el.srcRect.empty())
                {
                    QRect src(el.srcRect.x, el.srcRect.y, el.srcRect.w, el.srcRect.h);
                    painter.drawImage(contentRect, qimg, src);
                }
                else
                {
                    painter.drawImage(contentRect, qimg);
                }
            }
        }
    }
    else if (el.kind == HudKind::Image && el.image)
    {
        if (!el.styleId.empty())
        {
            drawWholeTileFrame(painter, targetRect, tileStyle.frame, uiScale);
        }

        QImage qimg = getImageFromBuffer(el.image);
        if (!qimg.isNull())
        {
            if (!el.srcRect.empty())
            {
                QRect src(el.srcRect.x, el.srcRect.y, el.srcRect.w, el.srcRect.h);
                painter.drawImage(targetRect, qimg, src);
            }
            else
            {
                painter.drawImage(targetRect, qimg);
            }
        }
    }
    else if (el.kind == HudKind::Tilemap && el.tilemap && el.tilemap->tileset)
    {
        QImage tilesetImg = getImageFromBuffer(el.tilemap->tileset);
        if (!tilesetImg.isNull() && el.tilemap->cols > 0 && el.tilemap->rows > 0)
        {
            int tw = el.tilemap->tileWidth;
            int th = el.tilemap->tileHeight;
            int cellW = mapped.w / el.tilemap->cols;
            int cellH = mapped.h / el.tilemap->rows;

            int tilesPerRow = tilesetImg.width() / tw;

            for (int r = 0; r < el.tilemap->rows; ++r)
            {
                for (int c = 0; c < el.tilemap->cols; ++c)
                {
                    size_t idx = r * el.tilemap->cols + c;
                    if (idx < el.tilemap->tileIndices.size())
                    {
                        uint16_t tileId = el.tilemap->tileIndices[idx];
                        if (tileId != 0xFFFF)
                        {
                            int sx = (tileId % tilesPerRow) * tw;
                            int sy = (tileId / tilesPerRow) * th;
                            QRect src(sx, sy, tw, th);
                            QRect dst(mapped.x + c * cellW, mapped.y + r * cellH, cellW, cellH);
                            painter.drawImage(dst, tilesetImg, src);
                        }
                    }
                }
            }
        }
    }
    else if (el.kind == HudKind::Text && !el.title.empty())
    {
        // Render whole tile frame if style or background requested
        if (!el.styleId.empty() || el.bgColor != 0)
        {
            HudTileFrameStyle customFrame = tileStyle.frame;
            if (el.bgColor != 0)
            {
                customFrame.backgroundColor = el.bgColor;
                customFrame.backgroundGradientEnd = 0;
            }
            drawWholeTileFrame(painter, targetRect, customFrame, uiScale);
        }

        int padL = static_cast<int>(tileStyle.frame.padding.left * uiScale);
        int padR = static_cast<int>(tileStyle.frame.padding.right * uiScale);
        QRect textRect = targetRect.adjusted(padL, 0, -padR, 0);

        QFont font(QString::fromStdString(tileStyle.content.fontFamily));
        float baseSize = (el.fontSize > 0.0f) ? el.fontSize : tileStyle.content.titleFontSize;
        font.setPointSizeF(baseSize * uiScale);
        painter.setFont(font);

        uint32_t textColor = (el.color != 0xFFFFFFFF) ? el.color : tileStyle.content.titleColor;
        painter.setPen(QColor::fromRgba(textColor));

        int flags = Qt::AlignVCenter;
        if (el.textAlign == HudTextAlign::Center) flags |= Qt::AlignHCenter;
        else if (el.textAlign == HudTextAlign::Right) flags |= Qt::AlignRight;
        else flags |= Qt::AlignLeft;

        painter.drawText(textRect, flags, QString::fromStdString(el.title));
    }

    painter.restore();
}

void HudOverlay::drawIndicator(QPainter& painter, const HudElement& el, const QRect& rect, float /*pulseAlpha*/, const HudTheme& theme, float uiScale)
{
    painter.save();

    // Custom frameless recording indicator: white brackets + 1Hz blinking icon
    if (el.styleId == "rec")
    {
        const HudTileStyle& recStyle = theme.resolveStyle("rec");

        // Calculate 1Hz blink using recording-specific timing
        float recPulse = HudAnimator::EvaluatePulse(HudClock::now().time_since_epoch(),
                                                     HudTiming::AnimRecordingBlink);
        bool blinkOn = recPulse > 0.5f;

        // Colors: white for text and pause icon, red for recording icon
        QColor textColor = QColor::fromRgba(recStyle.content.titleColor);  // White
        bool isPaused = (el.icon == "pause");
        QColor iconColor = isPaused ? textColor : QColor::fromRgba(recStyle.content.accentColor);

        // Set up font first to get proper text metrics for alignment
        QFont labelFont = resolveIndicatorFont(false, recStyle.content.fontFamily,
                                                recStyle.content.titleFontSize, uiScale);
        painter.setFont(labelFont);
        QFontMetrics fm(labelFont);

        // Align icon center with the cap-height visual center of uppercase text / brackets
        int capHeight = fm.capHeight();
        int baseline = rect.top() + (rect.height() + fm.ascent() - fm.descent()) / 2;
        int capCenterY = baseline - capHeight / 2;

        // Draw icon (blinking) - 14px base size (~15% bigger), aligned with text cap-center
        int leftOffset = rect.left() + static_cast<int>(8 * uiScale);
        int iconSize = static_cast<int>(14 * uiScale);

        if (blinkOn)
        {
            QRect iconRect(leftOffset, capCenterY - iconSize / 2, iconSize, iconSize);
            drawIcon(painter, QString::fromStdString(el.icon), iconRect, iconColor, 1.5f * uiScale);
        }
        leftOffset += iconSize + static_cast<int>(6 * uiScale);

        // Draw brackets and label
        painter.setPen(textColor);
        QString label = QString("[ %1 ]").arg(QString::fromStdString(el.value));
        int textW = rect.width() - (leftOffset - rect.left()) - static_cast<int>(6 * uiScale);
        QRect textRect(leftOffset, rect.top(), textW, rect.height());
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, label);

        painter.restore();
        return;
    }

    // Standard indicator rendering
    const HudTileStyle& style = (el.state == HudState::Alert) ? theme.alert : theme.indicator;
    drawWholeTileFrame(painter, rect, style.frame, uiScale);

    QColor itemColor(100, 110, 125);
    if (el.state == HudState::Active)
    {
        if (el.id == "ind/pause")
        {
            if (el.value == "EXECUTE")
            {
                itemColor = QColor(50, 220, 110);
            }
            else if (el.value == "BREAKPOINT")
            {
                itemColor = QColor(255, 50, 60);
            }
            else
            {
                itemColor = QColor(255, 190, 45);
            }
        }
        else if (el.id.find("fdd") != std::string::npos)
        {
            itemColor = QColor(50, 220, 110);
        }
        else
        {
            itemColor = QColor::fromRgba(style.content.accentColor);
        }
    }
    else if (el.state == HudState::Alert)
    {
        itemColor = QColor(255, 50, 60);
    }

    QFont font = resolveIndicatorFont(el.monospace, style.content.fontFamily,
                                      style.content.titleFontSize, uiScale);
    painter.setFont(font);

    // Use rect center + offset to compensate for bottom shadow visual weight
    int centerY = rect.center().y() + 2;
    int leftOffset = rect.left() + static_cast<int>(10 * uiScale);

    if (!el.icon.empty())
    {
        int iconSize = static_cast<int>(14 * uiScale);
        QRect iconRect(leftOffset, centerY - iconSize / 2, iconSize, iconSize);
        drawIcon(painter, QString::fromStdString(el.icon), iconRect, itemColor, 1.5f * uiScale);
        leftOffset += iconSize + static_cast<int>(8 * uiScale);
    }
    else
    {
        int dotDiameter = static_cast<int>(8 * uiScale);
        int dotY = centerY - dotDiameter / 2;
        painter.setBrush(itemColor);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(leftOffset, dotY, dotDiameter, dotDiameter);
        leftOffset += dotDiameter + static_cast<int>(8 * uiScale);
    }

    // Text label
    painter.setPen(QColor::fromRgba(style.content.titleColor));

    QString displayText;
    if (!el.title.empty() && !el.value.empty())
    {
        displayText = QString("%1: %2").arg(QString::fromStdString(el.title), QString::fromStdString(el.value));
    }
    else if (!el.value.empty())
    {
        displayText = QString::fromStdString(el.value);
    }
    else
    {
        displayText = QString::fromStdString(el.title);
    }

    int textW = rect.width() - (leftOffset - rect.left()) - static_cast<int>(8 * uiScale);
    QRect textRect(leftOffset, rect.top() + 2, textW, rect.height());
    painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, displayText);

    painter.restore();
}

void HudOverlay::drawToast(QPainter& painter, const HudElement& el, const QRect& rect, float opacity, float scale, const HudTheme& theme, float uiScale)
{
    painter.save();
    painter.setOpacity(std::clamp(opacity, 0.0f, 1.0f));

    if (scale != 1.0f)
    {
        painter.translate(rect.center());
        painter.scale(scale, scale);
        painter.translate(-rect.center());
    }

    // Whole tile framing using theme
    const HudTileStyle& style = (el.priority == HudPriority::High || el.priority == HudPriority::Critical) ? theme.alert : theme.toast;
    drawWholeTileFrame(painter, rect, style.frame, uiScale);

    // Icon area
    int iconSize = static_cast<int>(28 * uiScale);
    int padX = static_cast<int>(14 * uiScale);
    QRect iconRect(rect.left() + padX, rect.center().y() - iconSize / 2, iconSize, iconSize);

    QColor iconColor = QColor::fromRgba(style.content.iconColor);
    if (el.priority == HudPriority::High || el.priority == HudPriority::Critical)
    {
        iconColor = QColor::fromRgba(theme.alert.content.iconColor);
    }
    drawIcon(painter, QString::fromStdString(el.icon), iconRect, iconColor, std::max(1.8f, 1.8f * uiScale));

    // Text content
    int textLeft = iconRect.right() + static_cast<int>(14 * uiScale);
    int textWidth = rect.width() - (textLeft - rect.left()) - padX;

    QFont titleFont(QString::fromStdString(style.content.fontFamily),
                    static_cast<int>(style.content.titleFontSize * uiScale),
                    QFont::DemiBold);
    painter.setFont(titleFont);
    painter.setPen(QColor::fromRgba(style.content.titleColor));

    if (el.body.empty())
    {
        QRect singleLineRect(textLeft, rect.top(), textWidth, rect.height());
        painter.drawText(singleLineRect, Qt::AlignVCenter | Qt::AlignLeft, QString::fromStdString(el.title));
    }
    else
    {
        int titleHeight = static_cast<int>(22 * uiScale);
        QRect titleRect(textLeft, rect.top() + static_cast<int>(7 * uiScale), textWidth, titleHeight);
        painter.drawText(titleRect, Qt::AlignVCenter | Qt::AlignLeft, QString::fromStdString(el.title));

        QFont bodyFont(QString::fromStdString(style.content.fontFamily),
                       static_cast<int>(style.content.bodyFontSize * uiScale),
                       QFont::Normal);
        painter.setFont(bodyFont);
        painter.setPen(QColor::fromRgba(style.content.bodyColor));

        QRect bodyRect(textLeft, rect.top() + static_cast<int>(27 * uiScale), textWidth, titleHeight);
        painter.drawText(bodyRect, Qt::AlignVCenter | Qt::AlignLeft, QString::fromStdString(el.body));
    }

    // Coalesced counter badge e.g. "x3"
    if (el.coalesced > 1)
    {
        QString badge = QString("x%1").arg(el.coalesced);
        QFont badgeFont(QString::fromStdString(style.content.fontFamily),
                        static_cast<int>(8.5f * uiScale),
                        QFont::Bold);
        painter.setFont(badgeFont);

        QFontMetrics fm(badgeFont);
        int bw = fm.horizontalAdvance(badge) + static_cast<int>(12 * uiScale);
        int bh = static_cast<int>(18 * uiScale);
        QRect badgeRect(rect.right() - bw - static_cast<int>(10 * uiScale), rect.top() + static_cast<int>(10 * uiScale), bw, bh);

        QPainterPath badgePath;
        badgePath.addRoundedRect(badgeRect, bh / 2.0, bh / 2.0);
        painter.fillPath(badgePath, QColor::fromRgba(style.content.badgeBgColor));
        painter.setPen(QColor::fromRgba(style.content.badgeTextColor));
        painter.drawText(badgeRect, Qt::AlignCenter, badge);
    }

    painter.restore();
}

void HudOverlay::drawIcon(QPainter& painter, const QString& iconName, const QRect& r, const QColor& color, float strokeWidth)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(color, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    if (iconName == "floppy")
    {
        QRect disk = r.adjusted(2, 2, -2, -2);
        painter.drawRoundedRect(disk, 3, 3);
        int shutterH = std::max(4, disk.height() / 4);
        painter.fillRect(QRect(disk.left() + 4, disk.top() + 2, disk.width() - 8, shutterH), color);
        painter.drawRect(QRect(disk.left() + 5, disk.bottom() - shutterH, disk.width() - 10, shutterH - 1));
    }
    else if (iconName == "tape")
    {
        QRect tape = r.adjusted(1, 3, -1, -3);
        painter.drawRoundedRect(tape, 3, 3);
        int spoolRadius = std::max(2, tape.height() / 6);
        int spoolY = tape.center().y();
        painter.drawEllipse(QPoint(tape.left() + 7, spoolY), spoolRadius, spoolRadius);
        painter.drawEllipse(QPoint(tape.right() - 7, spoolY), spoolRadius, spoolRadius);
        int winW = tape.width() / 2;
        painter.drawRect(QRect(tape.center().x() - winW / 2, spoolY - 3, winW, 6));
    }
    else if (iconName == "breakpoint")
    {
        // Octagonal stop-sign badge with pause symbol
        QRectF oct = QRectF(r).adjusted(2, 2, -2, -2);
        painter.setBrush(QColor(color.red(), color.green(), color.blue(), 50));
        painter.drawEllipse(oct);

        qreal cy = oct.center().y();
        qreal cx = oct.center().x();
        qreal barW = std::max(2.0, oct.width() / 8.0);
        qreal barH = oct.height() * 0.5;
        qreal barY = cy - barH / 2.0;
        qreal gap = std::max(2.0, barW);

        painter.fillRect(QRectF(cx - barW - gap / 2.0, barY, barW, barH), color);
        painter.fillRect(QRectF(cx + gap / 2.0, barY, barW, barH), color);
    }
    else if (iconName == "pause")
    {
        qreal cy = r.top() + r.height() / 2.0;
        qreal cx = r.left() + r.width() / 2.0;
        qreal barW = std::max(3.0, std::round(r.width() / 7.0));
        qreal barH = std::round(r.height() * 0.6);
        qreal barY = cy - barH / 2.0;
        qreal gap = std::max(3.0, barW);

        painter.fillRect(QRectF(cx - barW - gap / 2.0, barY, barW, barH), color);
        painter.fillRect(QRectF(cx + gap / 2.0, barY, barW, barH), color);
    }
    else if (iconName == "turbo")
    {
        // Lightning bolt icon
        QPainterPath bolt;
        qreal cx = r.left() + r.width() / 2.0;
        qreal top = r.top() + 2;
        qreal bot = r.bottom() - 2;
        qreal midY = r.top() + r.height() / 2.0;
        qreal w = r.width() / 3.0;

        bolt.moveTo(cx + 2, top);
        bolt.lineTo(cx - w, midY + 1);
        bolt.lineTo(cx, midY + 1);
        bolt.lineTo(cx - 2, bot);
        bolt.lineTo(cx + w, midY - 1);
        bolt.lineTo(cx, midY - 1);
        bolt.closeSubpath();

        painter.setBrush(color);
        painter.drawPath(bolt);
    }
    else if (iconName == "remote")
    {
        // An antenna: a dot with two arcs on each side (an automation session controls the machine)
        const QRectF box = QRectF(r).adjusted(1, 1, -1, -1);
        const QPointF c = box.center();
        painter.setBrush(color);
        painter.drawEllipse(c, box.width() / 10.0, box.width() / 10.0);
        painter.setBrush(Qt::NoBrush);
        for (const qreal k : {0.28, 0.46})
        {
            const qreal rad = box.width() * k;
            const QRectF arc(c.x() - rad, c.y() - rad, 2 * rad, 2 * rad);
            painter.drawArc(arc, -45 * 16, 90 * 16);
            painter.drawArc(arc, 135 * 16, 90 * 16);
        }
    }
    else if (iconName == "rec")
    {
        QRectF circle = QRectF(r).adjusted(3, 3, -3, -3);
        painter.setBrush(color);
        painter.drawEllipse(circle);
    }
    else if (iconName == "audio-rec")
    {
        // Audio waveform icon: vertical bars of varying heights
        painter.setBrush(color);
        qreal cy = r.top() + r.height() / 2.0;
        qreal barW = std::max(2.0, std::round(r.width() / 7.0));
        qreal gap = std::max(1.0, std::round(barW / 2.0));
        qreal heights[] = {0.40, 0.70, 0.55, 0.80, 0.55, 0.70, 0.40};  // Percentage of height
        qreal x = r.left() + (r.width() - (7 * barW + 6 * gap)) / 2.0;
        for (int i = 0; i < 7; ++i)
        {
            qreal barH = std::round(r.height() * heights[i]);
            qreal barY = cy - barH / 2.0;
            painter.fillRect(QRectF(x, barY, barW, barH), color);
            x += barW + gap;
        }
    }
    else if (iconName == "ram")
    {
        // Memory chip icon: rectangle with pins and memory grid, vertically centered
        int chipH = r.height() - 4;
        int chipW = r.width() - 8;  // Leave room for pins
        QRect chip(r.left() + 4, r.center().y() - chipH / 2, chipW, chipH);
        painter.drawRoundedRect(chip, 2, 2);
        // Draw pins on sides
        int pinLen = 3;
        int pinCount = 3;
        int pinStep = chip.height() / (pinCount + 1);
        for (int i = 1; i <= pinCount; ++i)
        {
            int y = chip.top() + i * pinStep;
            painter.drawLine(chip.left() - pinLen, y, chip.left(), y);
            painter.drawLine(chip.right(), y, chip.right() + pinLen, y);
        }
        // Draw memory grid inside (2x2)
        int gridSize = std::min(6, chip.width() / 2);
        int gridX = chip.center().x() - gridSize / 2;
        int gridY = chip.center().y() - gridSize / 2;
        painter.drawRect(QRect(gridX, gridY, gridSize, gridSize));
        painter.drawLine(gridX + gridSize / 2, gridY, gridX + gridSize / 2, gridY + gridSize);
        painter.drawLine(gridX, gridY + gridSize / 2, gridX + gridSize, gridY + gridSize / 2);
    }
    else if (iconName == "rom")
    {
        // ROM chip icon: rectangle with notch and pins, vertically centered
        int chipH = r.height() - 4;
        int chipW = r.width() - 8;
        QRect chip(r.left() + 4, r.center().y() - chipH / 2, chipW, chipH);
        // Draw chip body with notch at top
        QPainterPath chipPath;
        int notchR = std::min(3, chip.width() / 4);
        chipPath.moveTo(chip.left() + 2, chip.top());
        chipPath.lineTo(chip.center().x() - notchR, chip.top());
        chipPath.arcTo(chip.center().x() - notchR, chip.top() - notchR / 2, notchR * 2, notchR, 180, -180);
        chipPath.lineTo(chip.right() - 2, chip.top());
        chipPath.lineTo(chip.right(), chip.top() + 2);
        chipPath.lineTo(chip.right(), chip.bottom() - 2);
        chipPath.lineTo(chip.right() - 2, chip.bottom());
        chipPath.lineTo(chip.left() + 2, chip.bottom());
        chipPath.lineTo(chip.left(), chip.bottom() - 2);
        chipPath.lineTo(chip.left(), chip.top() + 2);
        chipPath.closeSubpath();
        painter.drawPath(chipPath);
        // Draw pins on sides
        int pinLen = 3;
        int pinCount = 3;
        int pinStep = chip.height() / (pinCount + 1);
        for (int i = 1; i <= pinCount; ++i)
        {
            int y = chip.top() + i * pinStep;
            painter.drawLine(chip.left() - pinLen, y, chip.left(), y);
            painter.drawLine(chip.right(), y, chip.right() + pinLen, y);
        }
    }
    else if (iconName == "screen")
    {
        // Monitor/screen icon
        QRect monitor = r.adjusted(2, 3, -2, -5);
        painter.drawRoundedRect(monitor, 2, 2);
        // Stand
        int standW = monitor.width() / 3;
        int standH = 3;
        painter.drawLine(monitor.center().x(), monitor.bottom(), monitor.center().x(), monitor.bottom() + standH);
        painter.drawLine(monitor.center().x() - standW / 2, r.bottom() - 1,
                         monitor.center().x() + standW / 2, r.bottom() - 1);
        // Screen content lines
        int lineY = monitor.top() + monitor.height() / 3;
        painter.drawLine(monitor.left() + 3, lineY, monitor.right() - 3, lineY);
        lineY += monitor.height() / 4;
        painter.drawLine(monitor.left() + 3, lineY, monitor.center().x(), lineY);
    }
    else if (iconName == "speaker")
    {
        // Speaker/beeper icon: speaker cone shape
        int cx = r.center().x();
        int cy = r.center().y();
        int h = r.height() - 4;
        int w = r.width() - 4;
        // Speaker body (trapezoid)
        QPainterPath speaker;
        speaker.moveTo(cx - w / 3, cy - h / 4);
        speaker.lineTo(cx - w / 3, cy + h / 4);
        speaker.lineTo(cx + w / 3, cy + h / 2);
        speaker.lineTo(cx + w / 3, cy - h / 2);
        speaker.closeSubpath();
        painter.drawPath(speaker);
        // Sound waves
        int waveX = cx + w / 3 + 3;
        painter.drawArc(QRect(waveX, cy - h / 4, 4, h / 2), -60 * 16, 120 * 16);
    }
    else if (iconName == "covox")
    {
        // DAC/Covox icon: audio waveform shape
        int cx = r.center().x();
        int cy = r.center().y();
        int w = r.width() - 6;
        int h = r.height() - 6;
        // Draw stepped waveform
        QPainterPath wave;
        wave.moveTo(cx - w / 2, cy);
        wave.lineTo(cx - w / 3, cy);
        wave.lineTo(cx - w / 3, cy - h / 3);
        wave.lineTo(cx - w / 6, cy - h / 3);
        wave.lineTo(cx - w / 6, cy + h / 3);
        wave.lineTo(cx + w / 6, cy + h / 3);
        wave.lineTo(cx + w / 6, cy - h / 4);
        wave.lineTo(cx + w / 3, cy - h / 4);
        wave.lineTo(cx + w / 3, cy);
        wave.lineTo(cx + w / 2, cy);
        painter.drawPath(wave);
    }
    else if (iconName == "ay")
    {
        // AY icon: _|‾|_|‾ two square wave cycles
        int cx = r.center().x();
        int cy = r.center().y();
        int w = r.width() - 4;
        int h = r.height() - 4;
        QPainterPath wave;
        wave.moveTo(cx - w / 2, cy + h / 3);       // start low
        wave.lineTo(cx - w / 4, cy + h / 3);       // _
        wave.lineTo(cx - w / 4, cy - h / 3);       // |
        wave.lineTo(cx, cy - h / 3);               // ‾
        wave.lineTo(cx, cy + h / 3);               // |
        wave.lineTo(cx + w / 4, cy + h / 3);       // _
        wave.lineTo(cx + w / 4, cy - h / 3);       // |
        wave.lineTo(cx + w / 2, cy - h / 3);       // ‾
        painter.drawPath(wave);
    }
    else if (iconName == "turbosound")
    {
        // TurboSound icon: two parallel _|‾|_|‾ waves (dual AY)
        int cx = r.center().x();
        int cy = r.center().y();
        int w = r.width() - 4;
        int waveH = 6;  // height per wave
        int gap = 4;    // gap between waves
        // Top wave
        int y1 = cy - gap / 2 - waveH / 2;
        QPainterPath wave1;
        wave1.moveTo(cx - w / 2, y1 + waveH / 2);
        wave1.lineTo(cx - w / 4, y1 + waveH / 2);
        wave1.lineTo(cx - w / 4, y1 - waveH / 2);
        wave1.lineTo(cx, y1 - waveH / 2);
        wave1.lineTo(cx, y1 + waveH / 2);
        wave1.lineTo(cx + w / 4, y1 + waveH / 2);
        wave1.lineTo(cx + w / 4, y1 - waveH / 2);
        wave1.lineTo(cx + w / 2, y1 - waveH / 2);
        painter.drawPath(wave1);
        // Bottom wave
        int y2 = cy + gap / 2 + waveH / 2;
        QPainterPath wave2;
        wave2.moveTo(cx - w / 2, y2 + waveH / 2);
        wave2.lineTo(cx - w / 4, y2 + waveH / 2);
        wave2.lineTo(cx - w / 4, y2 - waveH / 2);
        wave2.lineTo(cx, y2 - waveH / 2);
        wave2.lineTo(cx, y2 + waveH / 2);
        wave2.lineTo(cx + w / 4, y2 + waveH / 2);
        wave2.lineTo(cx + w / 4, y2 - waveH / 2);
        wave2.lineTo(cx + w / 2, y2 - waveH / 2);
        painter.drawPath(wave2);
    }
    else if (iconName == "multisound")
    {
        // ZX-MultiSound icon: the card's sources stacked - a square wave (the YM2203 / SAA tone generators) over a
        // sine (the General Sound's samples and the MIDI synthesizer), with a divider like a card edge between them
        int cx = r.center().x();
        int cy = r.center().y();
        int w = r.width() - 4;
        int h = r.height() - 4;
        int top = cy - h / 4;
        QPainterPath square;
        square.moveTo(cx - w / 2, top + h / 8);
        square.lineTo(cx - w / 4, top + h / 8);
        square.lineTo(cx - w / 4, top - h / 8);
        square.lineTo(cx, top - h / 8);
        square.lineTo(cx, top + h / 8);
        square.lineTo(cx + w / 4, top + h / 8);
        square.lineTo(cx + w / 4, top - h / 8);
        square.lineTo(cx + w / 2, top - h / 8);
        painter.drawPath(square);
        int bottom = cy + h / 4;
        QPainterPath sine;
        sine.moveTo(cx - w / 2, bottom);
        sine.cubicTo(cx - w / 4, bottom - h / 4, cx - w / 8, bottom - h / 4, cx, bottom);
        sine.cubicTo(cx + w / 8, bottom + h / 4, cx + w / 4, bottom + h / 4, cx + w / 2, bottom);
        painter.drawPath(sine);
    }
    else if (iconName == "generalsound")
    {
        // General Sound icon: smooth sine curve, distinct from AY's square
        // wave and Covox's stepped wave - the GS card is a sampled/DAC
        // playback engine (ProTracker-style modules), not a tone generator
        int cx = r.center().x();
        int cy = r.center().y();
        int w = r.width() - 4;
        int h = r.height() - 4;
        QPainterPath wave;
        wave.moveTo(cx - w / 2, cy);
        wave.cubicTo(cx - w / 4, cy - h / 2, cx - w / 8, cy - h / 2, cx, cy);
        wave.cubicTo(cx + w / 8, cy + h / 2, cx + w / 4, cy + h / 2, cx + w / 2, cy);
        painter.drawPath(wave);
    }
    else if (iconName == "cdaudio")
    {
        // CD audio icon: a disc with its centre hole and a music note beside it
        qreal cy = r.center().y();
        qreal discR = r.height() / 2.0 - 2.0;
        QPointF discC(r.left() + 1.0 + discR, cy);
        painter.drawEllipse(discC, discR, discR);
        painter.drawEllipse(discC, discR / 4.0, discR / 4.0);
        qreal noteX = discC.x() + discR + 3.0;
        if (noteX + 3.0 < r.right())
        {
            painter.drawLine(QPointF(noteX + 2.0, cy - discR), QPointF(noteX + 2.0, cy + discR / 2.0));
            painter.setBrush(color);
            painter.drawEllipse(QPointF(noteX, cy + discR / 2.0), 2.0, 1.5);
            painter.setBrush(Qt::NoBrush);
        }
    }
    else if (iconName == "moonsound")
    {
        // MoonSound icon: crescent moon with sound-wave arcs (OPL4 FM + PCM).
        // The crescent is a boolean subtract (disc minus an upper-right bite
        // disc of the same radius), so the shape stays clean where the bite
        // crosses the rim - even-odd fill alone would leave a stray lens.
        qreal cy = r.center().y();
        qreal moonR = r.height() / 4.0;
        QPointF moonC(r.left() + 1.0 + moonR, cy);

        QPainterPath disc;
        disc.addEllipse(moonC, moonR, moonR);
        QPainterPath bite;
        bite.addEllipse(QPointF(moonC.x() + moonR * 0.55, moonC.y() - moonR * 0.35), moonR, moonR);
        painter.setBrush(color);
        painter.drawPath(disc.subtracted(bite));

        // Sound waves in the crescent's opening (the speaker icon's arc idiom)
        painter.setBrush(Qt::NoBrush);
        int arcH = static_cast<int>(moonR * 2);
        int arcY = static_cast<int>(cy) - arcH / 2;
        int x0 = static_cast<int>(moonC.x() + moonR);
        int arcW = std::max(2, (r.right() - x0 - 1) / 2);
        painter.drawArc(QRect(x0, arcY, arcW, arcH), -60 * 16, 120 * 16);
        painter.drawArc(QRect(x0 + arcW + 1, arcY, arcW, arcH), -60 * 16, 120 * 16);
    }
    else
    {
        // Generic document file shape
        QRect doc = r.adjusted(4, 2, -4, -2);
        painter.drawRoundedRect(doc, 2, 2);
        painter.drawLine(doc.left() + 4, doc.top() + 6, doc.right() - 4, doc.top() + 6);
        painter.drawLine(doc.left() + 4, doc.top() + 11, doc.right() - 4, doc.top() + 11);
        painter.drawLine(doc.left() + 4, doc.top() + 16, doc.center().x(), doc.top() + 16);
    }

    painter.restore();
}

#include "moc_hudoverlay.cpp"
