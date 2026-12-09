// The find bar (README §7.2): one line over the timeline. Find mode: a kind and its fields as find-event takes them,
// Previous / Next / All, Stop, the last ten searches; Why mode (§7.3): a byte or a register, asked at the playhead.
// The results go to the Found and Why tabs (FindPanel) and the timeline's Find block.
#pragma once

#include "model/finder.h"
#include "model/watches.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QStringListModel;
class QToolButton;

namespace studio
{

class CauseChain;
struct WhyTarget;

class FindBar : public QWidget
{
    Q_OBJECT

public:
    FindBar(Finder& finder, CauseChain& why, QWidget* parent = nullptr);

    /// Shows the bar in Find mode, the first field focused
    void OpenFind();
    /// Shows it in Why mode
    void OpenWhy();
    /// Esc: a walk on stops after its window; else the bar hides
    void Escape();
    /// The fields as a query
    [[nodiscard]] FindQuery Query() const;
    /// Fills the fields (the history, a search from elsewhere)
    void SetQuery(const FindQuery& query);
    /// Find mode: Next / Previous / All with the fields; Why mode: asks
    void Run(Finder::Mode mode);
    [[nodiscard]] bool WhyMode() const;
    /// The Why field as a target: an address (#5C78, $5C78, 0x5C78, decimal), a register or a label; false when it is
    /// none of them
    static bool ParseWhyTarget(const QString& text, WhyTarget& target, const QVector<WatchLabel>& labels = {});
    /// An address field as the verb takes it: a number as typed, a label as its address ("#5C78"); anything else as
    /// typed (the query says what is wrong)
    [[nodiscard]] static QString ResolveAddress(const QString& text, const QVector<WatchLabel>& labels);
    /// The labels the address fields complete and resolve (read again each time the bar opens; nullptr none)
    void SetLabelSource(Watches* source);

signals:
    void closed();

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void SyncMode();
    void SyncKind();
    void SyncStatus();
    void ShowHistory();
    void SyncLabels();
    void ReadLabels();
    /// The query's address fields as typed, before the labels are resolved
    [[nodiscard]] FindQuery TypedQuery() const;

    Finder& _finder;
    CauseChain& _why;
    QComboBox* _mode = nullptr;
    QComboBox* _kind = nullptr;
    QStackedWidget* _fields = nullptr;
    // mem
    QLineEdit* _memAddr = nullptr;
    QLineEdit* _memPage = nullptr;
    QComboBox* _memSize = nullptr;
    QComboBox* _memCond = nullptr;
    QLineEdit* _memValue = nullptr;
    QSpinBox* _memBit = nullptr;
    QCheckBox* _memExact = nullptr;
    // exec
    QLineEdit* _execFrom = nullptr;
    QLineEdit* _execTo = nullptr;
    QLineEdit* _execPage = nullptr;
    // port
    QComboBox* _portDir = nullptr;
    QLineEdit* _port = nullptr;
    QLineEdit* _portMask = nullptr;
    QLineEdit* _portValue = nullptr;
    // border
    QLineEdit* _border = nullptr;
    // key
    QLineEdit* _key = nullptr;
    QComboBox* _keyPressed = nullptr;
    // screen
    QComboBox* _screenCond = nullptr;
    QSpinBox* _screenMin = nullptr;
    // why
    QLineEdit* _whyTarget = nullptr;

    QPushButton* _previous = nullptr;
    QPushButton* _next = nullptr;
    QPushButton* _all = nullptr;
    QPushButton* _ask = nullptr;
    QPushButton* _stop = nullptr;
    QToolButton* _history = nullptr;
    QLabel* _status = nullptr;
    QToolButton* _close = nullptr;

    Watches* _labelSource = nullptr;
    QStringListModel* _labelNames = nullptr;  // every address field's completer
};

}  // namespace studio
