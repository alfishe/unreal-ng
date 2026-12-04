#include "widgets/theme.h"

#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHash>
#include <QPainter>
#include <QRectF>
#include <QStyleHints>
#include <QSvgRenderer>

#include <cmath>
#include <cstdlib>

// The resources live in the static library: registered by hand (outside any namespace, as Q_INIT_RESOURCE wants)
static void InitStudioResources()
{
    static const bool done = [] {
        Q_INIT_RESOURCE(studio);
        return true;
    }();
    (void)done;
}

namespace studio::theme
{
namespace
{
QString UiFamily()
{
    static QString family = QStringLiteral("Inter");
    return family;
}
QString MonoFamily()
{
    static QString family = QStringLiteral("JetBrains Mono");
    return family;
}

Mode g_mode = Mode::Dark;
bool g_dark = true;
bool g_applied = false;

void SetDark()
{
    kCanvas = QColor(0x0a, 0x0b, 0x0c);
    kBg = QColor(0x10, 0x11, 0x13);
    kPanel = QColor(0x16, 0x18, 0x1a);
    kPanel2 = QColor(0x1b, 0x1e, 0x21);
    kSunk = QColor(0x0d, 0x0e, 0x10);
    kLine = QColor(0x26, 0x29, 0x2d);
    kLine2 = QColor(0x34, 0x38, 0x3d);
    kText = QColor(0xe9, 0xe7, 0xe4);
    kDim = QColor(0x9b, 0x99, 0x95);
    kDim2 = QColor(0x6a, 0x69, 0x66);
    kAccent = QColor(0xf0, 0xa8, 0x44);
    kAccentTop = QColor(0xf6, 0xbe, 0x66);
    kOnAccent = QColor(0x1a, 0x12, 0x06);
    kButton = QColor(0x1e, 0x21, 0x24);
    kButtonHover = QColor(0x28, 0x2c, 0x30);
    kIcon = QColor(0xc9, 0xc6, 0xc1);
    kIconOff = QColor(0x4a, 0x4c, 0x4f);
    kOffFill = QColor(0x3a, 0x3d, 0x41);
    kOffFill2 = QColor(0x2a, 0x2d, 0x31);
    kWell = QColor(0x0c, 0x0d, 0x0f);
    kWellLine = QColor(0x23, 0x26, 0x2a);
    kSelection = QColor(0x1f, 0x22, 0x26);
    kLane = QColor(0x4a, 0x55, 0x68);
    kLaneLineage = QColor(0x6b, 0x7a, 0x93);
    kBranchMain = QColor(0x41, 0x67, 0xc4);  // navy, lifted to read on the dark background
    kBranchFork = QColor(0x5a, 0x60, 0x69);  // dark gray
    kGrid = QColor(255, 255, 255, 9);
    kRecord = QColor(0xe5, 0x48, 0x3a);
    kRecordOff = QColor(0x5a, 0x34, 0x30);
    kRecordText = QColor(0xff, 0xb3, 0xa7);
    kRecordLine = QColor(0x6a, 0x2c, 0x26);
    kOk = QColor(0x7f, 0xd3, 0x9b);
    kWarn = QColor(0xe8, 0x80, 0x70);
}

// Neutral near-white panels, a deep blue accent (the record red stays apart from it)
void SetLight()
{
    kCanvas = QColor(0xee, 0xee, 0xed);
    kBg = QColor(0xf7, 0xf7, 0xf6);
    kPanel = QColor(0xfb, 0xfb, 0xfa);
    kPanel2 = QColor(0xff, 0xff, 0xff);
    kSunk = QColor(0xec, 0xec, 0xea);
    kLine = QColor(0xde, 0xdd, 0xdb);
    kLine2 = QColor(0xcb, 0xca, 0xc7);
    kText = QColor(0x1c, 0x1d, 0x1f);
    kDim = QColor(0x5e, 0x5c, 0x58);
    kDim2 = QColor(0x8e, 0x8b, 0x86);
    kAccent = QColor(0x25, 0x63, 0xd9);
    kAccentTop = QColor(0x4f, 0x88, 0xf0);
    kOnAccent = QColor(0xff, 0xff, 0xff);
    kButton = QColor(0xec, 0xeb, 0xe7);
    kButtonHover = QColor(0xe6, 0xe6, 0xe4);
    kIcon = QColor(0x3a, 0x3b, 0x3e);
    kIconOff = QColor(0xb4, 0xb1, 0xac);
    kOffFill = QColor(0xd9, 0xd7, 0xd2);
    kOffFill2 = QColor(0xc9, 0xc6, 0xc0);
    kWell = QColor(0xf1, 0xf1, 0xf0);
    kWellLine = QColor(0xd9, 0xd8, 0xd5);
    kSelection = QColor(0xec, 0xec, 0xea);
    kLane = QColor(0xb9, 0xc6, 0xdb);
    kLaneLineage = QColor(0x7d, 0x95, 0xbf);
    kBranchMain = QColor(0x2a, 0x4a, 0xa0);  // navy, a little lighter
    kBranchFork = QColor(0x4b, 0x55, 0x63);  // dark gray
    kGrid = QColor(0, 0, 0, 12);
    kRecord = QColor(0xd4, 0x2f, 0x22);
    kRecordOff = QColor(0xe6, 0xb9, 0xb3);
    kRecordText = QColor(0xa4, 0x22, 0x17);
    kRecordLine = QColor(0xe8, 0xa6, 0x9d);
    kOk = QColor(0x2c, 0x96, 0x55);
    kWarn = QColor(0xc2, 0x4e, 0x3c);
}

bool SystemIsDark()
{
    if (qGuiApp == nullptr)
        return true;
    const Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme != Qt::ColorScheme::Light;  // Unknown (no OS setting): the studio's own default, dark
}
}  // namespace

QString ModeName(Mode mode)
{
    switch (mode)
    {
        case Mode::Light:
            return QStringLiteral("light");
        case Mode::Dark:
            return QStringLiteral("dark");
        case Mode::System:
            break;
    }
    return QStringLiteral("system");
}

Mode ModeOf(const QString& name)
{
    if (name.compare(QLatin1String("light"), Qt::CaseInsensitive) == 0)
        return Mode::Light;
    if (name.compare(QLatin1String("dark"), Qt::CaseInsensitive) == 0)
        return Mode::Dark;
    return Mode::System;
}

void ApplyTheme(Mode mode)
{
    g_mode = mode;
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    // The native parts (the title bar, menus, dialogs) follow the same choice; Unknown hands it back to the OS
    if (qGuiApp != nullptr)
        QGuiApplication::styleHints()->setColorScheme(mode == Mode::Light  ? Qt::ColorScheme::Light
                                                      : mode == Mode::Dark ? Qt::ColorScheme::Dark
                                                                           : Qt::ColorScheme::Unknown);
#endif
    g_dark = mode == Mode::Dark || (mode == Mode::System && SystemIsDark());
    g_applied = true;
    if (g_dark)
        SetDark();
    else
        SetLight();
}

Mode CurrentMode()
{
    return g_mode;
}

bool IsDark()
{
    return g_dark;
}

QColor TagColor(int index)
{
    static constexpr QRgb kPalette[kTagColors] = {
        // soft
        0xfca5a5, 0xfdba74, 0xfcd34d, 0x86efac, 0x5eead4, 0x93c5fd, 0xc4b5fd, 0xf9a8d4,
        // light
        0xf87171, 0xfb923c, 0xfbbf24, 0x4ade80, 0x2dd4bf, 0x60a5fa, 0xa78bfa, 0xf472b6,
        // strong
        0xdc2626, 0xea580c, 0xd97706, 0x16a34a, 0x0d9488, 0x2563eb, 0x7c3aed, 0xdb2777,
        // deep
        0x991b1b, 0x9a3412, 0x92400e, 0x166534, 0x115e59, 0x1e40af, 0x5b21b6, 0x9d174d,
    };
    if (index < 0 || index >= kTagColors)
        return {};
    return QColor::fromRgb(kPalette[index]);
}

QColor BranchColor(int index, bool main)
{
    if (index >= 0 && index < kTagColors)
        return TagColor(index);
    return main ? kBranchMain : kBranchFork;
}

QString TagColorName(int index)
{
    static const char* const kHues[kTagColumns] = {"red", "orange", "amber", "green", "teal", "blue", "violet", "pink"};
    static const char* const kTones[kTagColors / kTagColumns] = {"soft", "light", "strong", "deep"};
    if (index < 0 || index >= kTagColors)
        return QStringLiteral("no color");
    return QStringLiteral("%1 %2").arg(QLatin1String(kTones[index / kTagColumns]),
                                       QLatin1String(kHues[index % kTagColumns]));
}

QColor Alpha(const QColor& color, int alpha)
{
    QColor c = color;
    c.setAlpha(alpha);
    return c;
}

void LoadFonts()
{
    static bool loaded = false;
    if (loaded)
        return;
    loaded = true;
    if (!g_applied)
        ApplyTheme(Mode::Dark);
    InitStudioResources();
    for (const char* file : {"Inter-Regular", "Inter-Medium", "Inter-SemiBold", "JetBrainsMono-Regular",
                             "JetBrainsMono-Medium", "JetBrainsMono-Bold"})
        QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(QLatin1String(file)));
}

QFont Ui(qreal px, int weight)
{
    QFont font(UiFamily());
    font.setPixelSize(std::max(1, static_cast<int>(std::lround(px))));
    font.setWeight(static_cast<QFont::Weight>(weight));
    font.setHintingPreference(QFont::PreferNoHinting);
    return font;
}

QFont Mono(qreal px, int weight)
{
    QFont font(MonoFamily());
    font.setPixelSize(std::max(1, static_cast<int>(std::lround(px))));
    font.setWeight(static_cast<QFont::Weight>(weight));
    font.setStyleHint(QFont::Monospace);
    font.setHintingPreference(QFont::PreferNoHinting);  // the same glyph shapes on every platform
    return font;
}

QPixmap Icon(const QString& name, int size, const QColor& color, qreal dpr)
{
    static QHash<QString, QByteArray> sources;
    static QHash<QString, QPixmap> cache;
    const QString key = QStringLiteral("%1/%2/%3/%4").arg(name).arg(size).arg(color.rgba()).arg(dpr);
    auto hit = cache.constFind(key);
    if (hit != cache.constEnd())
        return *hit;
    if (!sources.contains(name))
    {
        InitStudioResources();
        QFile file(QStringLiteral(":/icons/%1.svg").arg(name));
        sources.insert(name, file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray());
    }
    QByteArray svg = sources.value(name);
    svg.replace("currentColor", color.name(QColor::HexRgb).toLatin1());
    const int px = std::max(1, static_cast<int>(std::lround(size * dpr)));
    QPixmap pixmap(px, px);
    pixmap.fill(Qt::transparent);
    {
        QSvgRenderer renderer(svg);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setOpacity(color.alphaF());
        renderer.render(&painter, QRectF(0, 0, px, px));
    }
    pixmap.setDevicePixelRatio(dpr);
    cache.insert(key, pixmap);
    return pixmap;
}

void DrawIcon(QPainter& p, const QString& name, const QRectF& rect, int size, const QColor& color)
{
    const qreal dpr = p.device() ? p.device()->devicePixelRatioF() : 1.0;
    const QPixmap pixmap = Icon(name, size, color, dpr);
    p.drawPixmap(QPointF(std::round(rect.center().x() - size / 2.0), std::round(rect.center().y() - size / 2.0)),
                 pixmap);
}

QString Time(qint64 frame, double fps, bool withMilliseconds)
{
    // The frame's start time; its milliseconds step by 1000 / fps (20 at 50 Hz, 20.48 at 48.83): the frame rate shows
    if (fps <= 0)
        fps = 50.0;
    const bool negative = frame < 0;
    const auto ms = static_cast<qint64>(std::floor(static_cast<double>(std::llabs(frame)) * 1000.0 / fps + 1e-6));
    const qint64 whole = ms / 1000;
    QString text = QStringLiteral("%1%2:%3:%4")
                       .arg(negative ? QStringLiteral("-") : QString())
                       .arg(whole / 3600, 2, 10, QLatin1Char('0'))
                       .arg(whole / 60 % 60, 2, 10, QLatin1Char('0'))
                       .arg(whole % 60, 2, 10, QLatin1Char('0'));
    if (withMilliseconds)
        text += QStringLiteral(".%1").arg(ms % 1000, 3, 10, QLatin1Char('0'));
    return text;
}

QString Grouped(qint64 value)
{
    QString digits = QString::number(std::llabs(value));
    for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3)
        digits.insert(i, QChar(0x2009));
    return value < 0 ? QStringLiteral("-") + digits : digits;
}

}  // namespace studio::theme
