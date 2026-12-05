// The add / edit form of a watch (README §7.4): the address (decimal, or hex as #.., $.., 0x..), the space (cpu, or a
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

    /// Shows the form over `parent`; true with `watch` updated on OK
    static bool Ask(QWidget* parent, WatchDef& watch, const QStringList& taken, bool adding);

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

    QStringList _taken;
    QString _defaultName;  // the name the form put in (follows the address until typed over)
    QLabel* _problem = nullptr;
    QDialogButtonBox* _buttons = nullptr;
};

}  // namespace studio
