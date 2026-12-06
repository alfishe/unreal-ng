// The timeline: one QWidget painted with QPainter (no QGraphicsScene). Left the branch tree, right the ruler (its
// tick step picked for the zoom: frames, seconds, minutes), one lane per branch from its fork to its end, the playhead.
// Wheel / pinch zoom around the pointer, shift + wheel or a horizontal swipe pans, a middle or right drag pans, a press
// or drag scrubs (seeks, the newest frame winning), a press on another branch's lane switches to it at that frame,
// a double click fits the history. Under the lanes the filmstrip. Collapsed (the default) that is all; expanded, the
// blocks of tracks follow under the filmstrip (README §7.0), each optional and foldable: the input (read-only: one row
// per key or button the active lineage used, a clip per hold), the phases, find and why, the watches (a row per
// variable of the session's list), the counters, the memory activity map.
#pragma once

#include <QColor>
#include <QHash>
#include <QImage>
#include <QPair>
#include <QVector>

#include "model/finder.h"
#include "model/inputs.h"
#include <QWidget>

class QMenu;

namespace studio
{

class Activity;
class CauseChain;
class Finder;
class MemoryMap;
class Session;
class Thumbnails;
class Watches;

class TimelineView;

/// The timeline's horizontal scroll bar (under it, across the lanes): how much of the history the view shows and
/// where; a drag of the thumb or a press on the track moves the view, the wheel pans. Shown only while the history is
/// wider than the view (owner, 2026-12-04: a mouse without a horizontal wheel could not pan, and nothing told how long
/// the timeline is)
class TimelineScrollBar : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineScrollBar(TimelineView& timeline, QWidget* parent = nullptr);
    static constexpr int kHeight = 12;
    /// The thumb's rectangle (empty: no bar)
    [[nodiscard]] QRectF Thumb() const;
    /// Shown or hidden as the history fits the view or not
    void Sync();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    [[nodiscard]] QSize sizeHint() const override;

private:
    [[nodiscard]] QRectF Track() const;
    void MoveThumbTo(double thumbLeft);

    TimelineView& _timeline;
    bool _dragging = false;
    double _grab = 0;  // the press's x within the thumb
};

class TimelineView : public QWidget
{
    Q_OBJECT

public:
    /// thumbnails: the filmstrip's pictures (nullptr: no filmstrip); activity: the phases and counters (nullptr: no
    /// such blocks)
    explicit TimelineView(Session& session, Thumbnails* thumbnails = nullptr, Activity* activity = nullptr,
                          QWidget* parent = nullptr);

    /// The blocks under the filmstrip, in their order top to bottom
    enum class Block
    {
        Input,
        Phases,
        Find,
        Watches,
        Counters,
        Memory,
    };
    static constexpr int kBlockCount = 6;
    /// The Find block's rows (README §7.2, 7.3): the hits of the search and the links of the cause chain (nullptr: no
    /// such block); set once, after construction. Drawn while a search or a chain is open
    void SetFind(Finder* finder, CauseChain* why);
    /// The Find block's row and item under a point: row 0 the Found row (a hit), 1 the Why row (a link); {-1, -1} none
    [[nodiscard]] QPair<int, int> FindHit(const QPointF& at) const;
    /// The Memory block's grid (nullptr: no such block); set once, after construction
    void SetMemoryMap(MemoryMap* memory);
    /// The Watches block's list and values (nullptr: no such block); set once, after construction. Drawn while the
    /// list is not empty
    void SetWatches(Watches* watches);
    /// The watch row under a point and the change pointed at: {watch, index into its series (>= 1)}; {watch, -1} on
    /// the row away from a change (or on its name); {-1, -1} none
    [[nodiscard]] QPair<int, int> WatchHit(const QPointF& at) const;
    /// A click on a change: the playhead goes to the frame before it and Find *Memory changed* (exact) lands on the
    /// write itself (a cpu watch with a finder); another space: to the frame the value is new in
    void GoToWrite(int watch, int change);
    /// The add (watch -1) or edit form; the edit goes to the emulator (G5). Adding: the address (a number) and the
    /// space ("" cpu) and page the form starts with
    void EditWatch(int watch, const QString& address = QString(), const QString& space = QString(), int page = -1);
    /// The Memory block's cell menu (a right click on the grid): *Watch this band…* (its first byte)
    void MemoryCellMenu(const QPoint& global, int row);
    void InputHoldMenu(const QPoint& global, const QPointF& at);
    /// Dragging a watch's name: the row it would land on (-1: no drag)
    [[nodiscard]] int WatchDropTarget() const
    {
        return _drag == Drag::Watch ? _dropWatch : -1;
    }
    /// A watch name's menu: edit, the form, remove, move up / down
    void WatchMenu(const QPoint& global, int watch);
    /// Expanded: the blocks show under a smaller filmstrip; collapsed: lanes and a larger filmstrip only (remembered)
    void SetExpanded(bool expanded);
    /// The blocks drawn again at the next repaint (their pictures are kept between repaints): after a theme change
    void InvalidateBlocks()
    {
        BlocksChanged();
    }
    [[nodiscard]] bool Expanded() const
    {
        return _expanded;
    }
    /// A block shown when expanded (the Tracks menu; remembered)
    void SetBlockShown(Block block, bool shown);
    [[nodiscard]] bool BlockShown(Block block) const;
    /// A shown block folded to its title row (a click on the title; remembered)
    void SetBlockFolded(Block block, bool folded);
    [[nodiscard]] bool BlockFolded(Block block) const;
    /// Where a block is drawn, its title row included (empty: not drawn)
    [[nodiscard]] QRectF BlockRect(Block block) const;
    [[nodiscard]] static QString BlockName(Block block);
    /// The counters the Counters block draws (ids of CounterCatalog); empty: the default set of the answer
    void SetCounters(const QStringList& ids);
    [[nodiscard]] QStringList Counters() const;
    /// The Tracks menu: expanded, and a check per block
    void TracksMenu(const QPoint& global);

    /// Keep the playhead in view while it moves
    void SetFollow(bool follow);
    [[nodiscard]] bool Follow() const
    {
        return _follow;
    }
    /// The whole history in view; it stays fitted (as the history grows, the window resizes) until a zoom or a pan
    void FitAll();
    /// The whole history in view (FitAll, until a zoom or a pan): the fit button is lit
    [[nodiscard]] bool Fitted() const
    {
        return _autoFit;
    }
    /// Zoom by a factor around the playhead (> 1 zooms in)
    void ZoomBy(double factor);

    /// The branch last picked by a click in the tree or on a lane (-1: none); framed in the tree
    [[nodiscard]] int SelectedBranch() const
    {
        return _selectedBranch;
    }
    void SelectBranch(int branchId);
    /// What Delete acts on: the selected branch, else the active one (-1: no history)
    [[nodiscard]] int DeleteTarget() const;
    /// Delete / Backspace: asks, then deletes DeleteTarget() with its descendants (the trunk: the whole history)
    void DeleteSelectedBranch();
    /// The branch menu (a right click on its name in the tree, or on the inspector): switch, rename, tags, note,
    /// color, pin, delete
    void BranchMenu(const QPoint& global, int branchId);
    /// B: asks a name, then a new branch at the playhead on the active lineage (the machine stands on it)
    void NewBranchHere();
    /// The prune form, then a dry run's list to confirm, then the prune
    void PruneBranches();
    /// A save dialog, then the history to that .ttd file (the emulator writes it): lineage the active branch's
    /// lineage as one linear history, else every branch
    void SaveHistoryAs(bool lineage);
    /// The confirmation's text for deleting a branch: what goes, and what happens to the machine
    [[nodiscard]] QString DeleteQuestion(int branchId) const;

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

    /// What the ruler labels its ticks with: the timecode, the frame number or both (two checkboxes in the ruler's
    /// context menu, at least one on; remembered)
    void SetRulerLabels(bool timecode, bool frames);
    [[nodiscard]] bool RulerTimecode() const
    {
        return _rulerTimecode;
    }
    [[nodiscard]] bool RulerFrames() const
    {
        return _rulerFrames;
    }

    static constexpr int kHeader = 320;  // the widest the branch tree gets
    static constexpr int kRuler = 30;
    static constexpr int kLaneHeight = 26;
    static constexpr int kFilmHeight = 58;      // the filmstrip band under the lanes, expanded
    static constexpr int kThumbHeight = 48;     // a thumbnail in it
    static constexpr int kFilmBig = 104;        // collapsed
    static constexpr int kThumbBig = 92;
    static constexpr int kMaxLanesExpanded = 5; // expanded, more lanes scroll
    static constexpr int kBlockTitle = 20;      // a block's title row
    static constexpr int kBlockEmpty = 18;      // a block with nothing to draw: one line that says why
    static constexpr int kPhaseRow = 20;
    static constexpr int kCounterRow = 24;
    static constexpr int kFindRow = 18;         // the Found row and the Why row
    static constexpr int kMemoryHeight = 160;   // the Memory block's grid aims at this height
    static constexpr int kBlockHeader = 176;    // the header column is at least this wide when expanded
    static constexpr int kInputRow = 16;        // a control's row in it
    static constexpr int kInputRows = 8;        // at most; more devices share the last row
    static constexpr int kWatchRow = 22;        // a watch's row

    static constexpr double kBarrierSize = 4.5;  // a barrier diamond's half width on the ruler

    /// The barrier diamond under a point of the ruler (index into Session::Barriers), -1 none
    [[nodiscard]] int BarrierHit(const QPointF& at) const;
    /// What the hover over a barrier says: its kind, the emulator's reason, its moment
    [[nodiscard]] QString BarrierText(int barrier) const;
    /// The playhead to the next / previous barrier of the active lineage (] / [); false when there is none
    bool GoToBarrier(bool forward);

    /// The input track's rows as drawn (empty: no hold recorded, no track)
    [[nodiscard]] const QVector<InputRow>& InputTrackRows() const
    {
        return _inputRows;
    }
    /// The hold under a point of the track (index into Session::InputSpans), -1 none
    [[nodiscard]] int InputHit(const QPointF& at) const;
    /// What the hover over a hold says: the control, its press and release, its length
    [[nodiscard]] QString InputHoldText(int span) const;
    /// What the hover over the input block says: every hold of the pointed row under the pointer, one per line
    [[nodiscard]] QString InputTextAt(const QPointF& at) const;
    /// Every hold of the pointed row under a point (indexes into Session::InputSpans)
    [[nodiscard]] QVector<int> InputHoldsAt(const QPointF& at) const;
    /// *When was it read?* on a ZX key's hold: the playhead just before the press, Find Key pressed from there (the
    /// hit says when the program read it), the find bar filled; false for another device's hold
    bool FindKeyRead(int span);
    /// *Why is lives = 0 here?* on a watch: the cause chain of its byte (0 low, 1 high) at the playhead; false for a
    /// memory page's watch (the chain names a byte by its CPU address) or no Why
    bool AskWhyWatch(int watch, int byte = 0);
    /// Ctrl+wheel over the Memory block: the bands doubled (steps > 0) or halved per step, within the bounds; false
    /// when nothing changed
    bool StepMemoryBands(int steps);
    static constexpr int kMinBands = 16;  // over the CPU's 64 KB
    static constexpr int kMaxBands = 256;
    static constexpr int kMinPageBands = 2;  // per 16 KB page
    static constexpr int kMaxPageBands = 32;
    /// The phase under a point of the Phases block (index into the phases), -1 none
    [[nodiscard]] int PhaseHit(const QPointF& at) const;
    /// What the hover over a phase says
    [[nodiscard]] QString PhaseText(int phase) const;
    /// The counter row and bucket under a point of the Counters block ({-1, -1}: none)
    [[nodiscard]] QPair<int, int> CounterHit(const QPointF& at) const;
    /// The Memory block's grid row and column under a point ({-1, -1}: none)
    [[nodiscard]] QPair<int, int> MemoryHit(const QPointF& at) const;
    /// The searches a band of the Memory block offers (its menu): its first byte changing (not ROM), code run in it
    /// (not a RAM page's band, code is found by the CPU address)
    [[nodiscard]] QVector<FindQuery> BandSearches(int row) const;
    /// The Memory block's kinds drawn: a bit per MemoryGrid::Kind (the block's menu; remembered)
    void SetMemoryKinds(unsigned kinds);
    [[nodiscard]] unsigned MemoryKinds() const
    {
        return _memoryKinds;
    }

    /// The horizontal scroll: the frame at the lanes' left edge between lo and hi (the history's span with the
    /// overscroll), `visible` frames shown of first..end, the lanes from x `header`
    struct HorizontalScroll
    {
        double lo = 0;
        double hi = 0;
        double start = 0;
        double visible = 0;
        double first = 0;
        double end = 0;
        double header = 0;
        /// The history is wider than the view: a scroll bar has something to move
        [[nodiscard]] bool Needed() const
        {
            return end - first > visible + 0.5;
        }
    };
    [[nodiscard]] HorizontalScroll GetHorizontalScroll() const;
    /// The frame at the lanes' left edge (a scroll bar's drag): clamped like a pan, ends the auto fit
    void ScrollToFrame(double start);

signals:
    void viewChanged();
    /// Expanded or collapsed, a block shown, hidden, folded or unfolded: the height it wants (sizeHint) changed
    void heightWanted();
    /// A search asked from the timeline (a cell of the Memory block): the find bar takes it
    void findRequested(const studio::FindQuery& query);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    bool event(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    [[nodiscard]] double XOf(double frame) const;
    [[nodiscard]] double FrameAt(double x) const;
    [[nodiscard]] int LaneAt(double y) const;
    [[nodiscard]] double LaneY(int lane) const;
    /// The lanes scroll up and down when there are more than fit (wheel over the tree, Alt + wheel, the scroll bar)
    [[nodiscard]] double MaxScrollY() const;
    void ScrollTo(double y);
    void RevealActiveLane();
    [[nodiscard]] QRectF ScrollTrack() const;
    [[nodiscard]] QRectF ScrollThumb() const;
    /// Lanes scrolled out of view above and below
    [[nodiscard]] QPair<int, int> HiddenLanes() const;
    void PaintScrollBar(QPainter& p);
    [[nodiscard]] double TimelineWidth() const;
    void ZoomAround(double x, double factor);
    void PanBy(double pixels);
    void ClampView();
    void Refit();
    /// The frames the view may show: the history's first frame to the end of its longest lane
    [[nodiscard]] QPair<double, double> HistorySpan() const;
    /// Zoom out stops where the history fills kMinFill of the lanes
    [[nodiscard]] double MaxFramesPerPx() const;
    [[nodiscard]] double HeaderWidth() const;
    void UpdateHeader();
    [[nodiscard]] QRectF FlagRect(QPainter& p) const;
    void OnPosition();
    void OnBranches();
    void PaintRuler(QPainter& p);
    void PaintLanes(QPainter& p);
    void PaintHeader(QPainter& p);
    void PaintPlayhead(QPainter& p);
    void PaintEmpty(QPainter& p, const QString& text);
    /// The filmstrip: the active lineage's frames on a grid of thumbnails, the hover position
    void PaintFilmstrip(QPainter& p);
    void PaintHoverCard(QPainter& p);
    /// Where the lanes end (the filmstrip and the blocks below them)
    [[nodiscard]] double LanesBottom() const;
    [[nodiscard]] double FilmTop() const;
    [[nodiscard]] double FilmHeight() const;
    [[nodiscard]] double ThumbHeight() const;
    /// A thumbnail's width in the strip: the picture's display shape at ThumbHeight
    [[nodiscard]] double SlotWidth() const;
    /// The blocks: where they start, a block's content height (title row excluded), the blocks' scroll
    [[nodiscard]] double BlocksTop() const;
    [[nodiscard]] double BlockContentHeight(Block block) const;
    [[nodiscard]] double BlocksContentHeight() const;
    [[nodiscard]] double MaxBlocksScroll() const;
    void ScrollBlocksTo(double y);
    [[nodiscard]] bool BlockDrawn(Block block) const;
    /// The block whose title row is under the point (-1 none)
    [[nodiscard]] int BlockTitleAt(const QPointF& at) const;
    void BlockMenu(const QPoint& global, Block block);
    void LoadBlockSettings();
    /// What the blocks shown need from Activity: the phases, the counters' window
    void WantActivity();
    [[nodiscard]] QRectF TracksButton() const;
    [[nodiscard]] QRectF Disclosure() const;
    /// The "Blocks" button under the filmstrip's name: expands / collapses like E
    [[nodiscard]] QRectF BlocksButton() const;
    /// A small square button with a chevron (open: down, accent)
    void PaintToggle(QPainter& p, const QRectF& r, bool open);
    void NoteBlocksHeight();
    void PaintBlocks(QPainter& p);
    /// One block: its title and content from the block's layer, redrawn into the layer when the block's key changed
    void PaintBlockLayer(QPainter& p, Block block, const QRectF& r);
    /// One block drawn straight: its title, then its content unless folded
    void PaintBlock(QPainter& p, Block block, const QRectF& r);
    /// Something the blocks draw changed (a model's answer, a setting, the session): every layer is drawn again
    void BlocksChanged()
    {
        ++_blocksRevision;
        update();
    }
    void PaintBlockTitle(QPainter& p, Block block, const QRectF& row);
    void PaintBlockNote(QPainter& p, const QRectF& content, const QString& text);
    void PaintInputs(QPainter& p, const QRectF& content);
    void PaintPhases(QPainter& p, const QRectF& content);
    void PaintCounters(QPainter& p, const QRectF& content);
    void PaintMemory(QPainter& p, const QRectF& content);
    void PaintFind(QPainter& p, const QRectF& content);
    void PaintWatches(QPainter& p, const QRectF& content);
    void PaintWatchValues(QPainter& p, int watch, const QRectF& track, qint64 end);
    void PaintWatchGraph(QPainter& p, int watch, const QRectF& track, qint64 end);
    /// What the hover over a watch row says (change -1: the value under the pointer)
    [[nodiscard]] QString WatchText(int watch, int change, double frame) const;
    /// Where the watches' values end: the frame after the last one read (-1: nothing read)
    [[nodiscard]] qint64 WatchesEnd() const;
    /// A Why link's dot on its row (no moment: none)
    [[nodiscard]] bool WhyDot(int link, QPointF& at, const QRectF& content) const;
    /// What the hover over a hit or a link says
    [[nodiscard]] QString FindText(int row, int index) const;
    /// A grid row's height in the Memory block (px)
    [[nodiscard]] double MemoryRowHeight() const;
    void MemoryMenu(QMenu& menu);
    /// The pointer at a point: over the strip the hover card shows the cell's thumbnail enlarged
    void HoverAt(const QPointF& at);
    void RulerMenu(const QPoint& at);
    /// Barriers (Session::Barriers): a diamond on the ruler in its kind's color, a faint guide down the lanes
    void PaintBarriers(QPainter& p);
    [[nodiscard]] static QColor BarrierColor(const QString& kind);
    /// Marks: a flag on its branch's lane at its frame, its name beside it when there is room
    void PaintMarks(QPainter& p);
    /// The lane of the branch (-1: not shown)
    [[nodiscard]] int LaneOfBranch(int branchId) const;
    /// The mark under the point (index into Session::Marks), -1 none
    [[nodiscard]] int MarkHit(const QPointF& at) const;
    /// The lanes' context menu: the mark under the pointer (rename, tags, color, delete) and the playhead's mark
    void MarkMenu(const QPoint& global, int mark);
    /// Asks (a yes / no box), then deletes
    void ConfirmDelete(int branchId);

    Session& _session;
    Activity* _activity = nullptr;
    bool _expanded = false;
    bool _blockShown[kBlockCount] = {true, false, true, true, true, true};  // Phases (coarse regimes) on request
    bool _blockFolded[kBlockCount] = {false, false, false, false, false, false};
    Finder* _finder = nullptr;
    CauseChain* _why = nullptr;
    MemoryMap* _memory = nullptr;
    Watches* _watches = nullptr;
    unsigned _memoryKinds = 0x7;
    struct ScaledThumb
    {
        qint64 source = 0;  // the cached picture's QImage::cacheKey
        QImage image;       // scaled to its cell in device pixels
    };
    QHash<qint64, ScaledThumb> _filmScaled;  // the filmstrip's pictures as last drawn, by frame
    QImage _memoryScaled;              // _memoryImage at the last target's device pixels
    qint64 _memoryScaledSource = 0;    // the cacheKey of the _memoryImage it was scaled from
    QImage _memoryImage;           // the grid as pixels, a pixel a cell (rebuilt when the grid or the kinds change)
    int _memoryImageAnswers = -1;
    unsigned _memoryImageKinds = 0;
    bool _memoryImageDark = false;
    /// What a block's picture was drawn from (R7a: a repaint draws the blocks again only when this changes). The
    /// models' answers, the settings and the session's lists are in `revision` (BlocksChanged); the view's geometry
    /// and the few things that change on every frame or pointer move (the playhead under the Watches block, the
    /// history's end, the hold under the pointer, a watch dragged) are fields of their own
    struct BlockKey
    {
        quint64 revision = 0;
        int width = 0;
        qreal dpr = 0;
        double height = 0;
        double header = 0;
        double viewStart = 0;
        double framesPerPx = 0;
        bool dark = false;
        bool folded = false;
        qint64 first = 0;
        qint64 end = 0;
        quint64 values = 0;  // the Watches header's values at the playhead (not the frame: a play redraws on a change)
        bool history = false;
        int hover = 0;
        int drag = 0;
        int dragFrom = 0;
        int dragTo = 0;
        bool operator==(const BlockKey&) const = default;
    };
    struct BlockLayer
    {
        BlockKey key;
        QImage image;  // the block's rectangle in device pixels; null: not drawn yet
    };
    BlockLayer _blockLayers[kBlockCount];
    quint64 _blocksRevision = 1;
    QStringList _counters;      // chosen ids; empty: the default set
    double _blocksScroll = 0;
    int _blocksHeightNoted = -1;  // the content height heightWanted last told
    QVector<InputRow> _inputRows;
    int _inputHover = -1;       // the hold under the pointer
    Thumbnails* _thumbnails = nullptr;
    double _hoverX = -1;        // the pointer's x over the strip (-1: elsewhere)
    qint64 _cardFrame = -1;     // the hover card's frame (-1: no card)
    double _header = 0;
    int _bandWheel = 0;  // Ctrl+wheel over the Memory block: the angle not yet a notch        // the branch tree's width (0: one branch, no tree)
    double _scrollY = 0;       // the lanes scrolled up by this many pixels
    double _viewStart = 0;     // the frame at the left edge of the lanes
    double _framesPerPx = 1;   // zoom
    bool _autoFit = true;  // refit on every change of the span or the size until the user zooms or pans
    bool _follow = true;
    enum class Drag
    {
        None,
        Scrub,
        Pan,
        Scroll,  // the lanes' scroll bar
        Watch,   // a watch's name, to another row of the header
    } _drag = Drag::None;
    int _dragWatch = -1;  // the watch dragged
    int _dropWatch = -1;  // the row it lands on
    double _dragX = 0;
    QPointF _pressAt;
    bool _panMoved = false;  // a right press that moved pans, one that did not opens the ruler's menu
    bool _rulerTimecode = true;
    bool _rulerFrames = true;
    int _hoverLane = -1;
    int _selectedBranch = -1;  // a branch id
    int _revealedBranch = -1;  // the active branch last brought into view
};

}  // namespace studio
