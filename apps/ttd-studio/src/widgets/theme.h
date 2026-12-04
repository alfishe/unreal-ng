// The studio's look: color tokens (dark: the mockup, docs/inprogress/2026-12-02-ttd-studio/mockups; light; or the
// system's choice),
// the two bundled faces (Inter for text, JetBrains Mono with tabular digits for every number) and the icon set
// (resources/icons, 24 x 24 SVG drawn in currentColor), rasterised once per size, color and pixel ratio.
#pragma once

#include <QColor>
#include <QFont>
#include <QPixmap>
#include <QString>

class QPainter;
class QRectF;

namespace studio::theme
{

// The color tokens of the current theme. Not constants: ApplyTheme() rewrites them all when the mode or the system
// scheme changes, then every widget repaints (widgets read them in paintEvent, never keep a copy).
inline QColor kCanvas;
inline QColor kBg;
inline QColor kPanel;
inline QColor kPanel2;
inline QColor kSunk;
inline QColor kLine;
inline QColor kLine2;
inline QColor kText;
inline QColor kDim;
inline QColor kDim2;
inline QColor kAccent;
inline QColor kAccentTop;   // the light top of the play button's gradient
inline QColor kOnAccent;    // ink on an accent fill (the play icon, the playhead flag)
inline QColor kButton;
inline QColor kButtonHover;
inline QColor kIcon;        // a transport icon at rest
inline QColor kIconOff;     // a disabled one
inline QColor kOffFill;     // a disabled play button
inline QColor kOffFill2;
inline QColor kWell;        // the sunk pills the buttons sit in, the shuttle track
inline QColor kWellLine;
inline QColor kSelection;
inline QColor kLane;
inline QColor kLaneLineage;
inline QColor kBranchMain;  // the default color of main (no color set)
inline QColor kBranchFork;  // the default color of every other branch
inline QColor kGrid;        // the faint lane separators
inline QColor kRecord;
inline QColor kRecordOff;   // the record icon disabled
inline QColor kRecordText;  // text on a record-tinted chip
inline QColor kRecordLine;  // its border
inline QColor kOk;
inline QColor kWarn;

enum class Mode
{
    System,  // follows the OS light / dark setting, live
    Light,
    Dark,
};
/// "system" / "light" / "dark"
[[nodiscard]] QString ModeName(Mode mode);
/// The mode of a name; an unknown name gives System
[[nodiscard]] Mode ModeOf(const QString& name);
/// Sets the tokens for a mode (System: the OS scheme now; call again when it changes)
void ApplyTheme(Mode mode);
[[nodiscard]] Mode CurrentMode();
/// The tokens in use are the dark ones (System resolved)
[[nodiscard]] bool IsDark();
/// A token with an alpha (0..255)
[[nodiscard]] QColor Alpha(const QColor& color, int alpha);

/// The tag palette: 32 fixed colors, the same in both themes (a mark's color is an index into it, kept by the
/// emulator). 8 hues (red, orange, amber, green, teal, blue, violet, pink) in columns, 4 tones in rows: soft, light,
/// strong, deep; index = row * kTagColumns + column
constexpr int kTagColors = 32;
constexpr int kTagColumns = 8;
[[nodiscard]] QColor TagColor(int index);
/// A branch's color: its palette index when set, else main's or the forks' default
[[nodiscard]] QColor BranchColor(int index, bool main);
[[nodiscard]] QString TagColorName(int index);

/// Registers the bundled faces (once, before the first window)
void LoadFonts();
/// Inter at a pixel size
QFont Ui(qreal px, int weight = QFont::Normal);
/// JetBrains Mono at a pixel size (every glyph one width: digits line up)
QFont Mono(qreal px, int weight = QFont::Normal);
/// An icon of the set in a color, size x size logical pixels at the pixel ratio (cached)
QPixmap Icon(const QString& name, int size, const QColor& color, qreal dpr);
/// Draws it centred in a rectangle
void DrawIcon(QPainter& p, const QString& name, const QRectF& rect, int size, const QColor& color);

/// hh:mm:ss.mmm (the frame's start; the milliseconds step by 1000 / fps) or hh:mm:ss
QString Time(qint64 frame, double fps, bool withMilliseconds = true);
/// 1 234 567: digits grouped by a thin space
QString Grouped(qint64 value);

}  // namespace studio::theme
