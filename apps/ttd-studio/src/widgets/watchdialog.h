// The add / edit form of a watch (README §7.4): the address (decimal, or hex as #.., $.., 0x.., or a label of the
// emulator's symbols, completed as it is typed), the space (cpu, or a
// memory with its page), byte or word, signed, decimal / hex / binary, Values or Graph, the name (default: where it
// is). OK stays off while a field is bad, the reason under the fields.
#pragma once

#include <QDialog>
#include <QStringList>

#include "model/watches.h"

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QSpinBox;
class QStringListModel;

namespace studio
{

class WatchDialog : public QDialog
{
    Q_OBJECT

public:
    /// taken: the other watches' names (a name is unique)
    WatchDialog(const WatchDef& watch, const QStringList& taken, bool adding, QWidget* parent = nullptr);

    /// The watch as the fields say (valid when Problem() is empty)
    [[nodiscard]] WatchDef Result() const;
    /// What is wrong with the fields ("" nothing)
    [[nodiscard]] QString Problem() const;

    /// The labels the address field completes and takes (a label's Z80 address; the name defaults to the label)
    void SetLabels(const QVector<WatchLabel>& labels);

    /// Shows the form over `parent`; true with `watch` updated on OK. source: the labels (read again as the form
    /// opens, the completion follows when they come); nullptr none
    static bool Ask(QWidget* parent, WatchDef& watch, const QStringList& taken, bool adding, Watches* source = nullptr);

    // The fields (tests fill them)
    QLineEdit* name = nullptr;
    QLineEdit* address = nullptr;
    QComboBox* space = nullptr;
    QSpinBox* page = nullptr;
    QComboBox* size = nullptr;
    QCheckBox* isSigned = nullptr;
    QComboBox* format = nullptr;
    QComboBox* view = nullptr;

private:
    void Check();
    /// What the name defaults to: the label typed or at the address, else where it is
    [[nodiscard]] QString DefaultName() const;

    QStringList _taken;
    QVector<WatchLabel> _labels;
    QStringListModel* _completions = nullptr;
    QString _defaultName;  // the name the form put in (follows the address until typed over)
    QLabel* _problem = nullptr;
    QDialogButtonBox* _buttons = nullptr;
};

}  // namespace studio
