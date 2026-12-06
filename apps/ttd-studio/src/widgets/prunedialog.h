// The prune form (POST /ttd/branches/prune): which branches go - made by whom, with a tag, a name starting with,
// shorter than N frames. The emulator always keeps the active lineage and pinned branches; the form adds pinned=false
// so a prune with no field set still has a filter (every unpinned branch off the lineage). The studio asks a dry run
// first and shows what would go before anything is deleted.
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QVector>

#include "model/branches.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace studio
{

class PruneDialog : public QDialog
{
    Q_OBJECT

public:
    /// branches: the table (the made-by and tag choices come from it)
    explicit PruneDialog(const QVector<Branch>& branches, QWidget* parent = nullptr);

    /// The filter the fields say (the prune request's body without dry_run)
    [[nodiscard]] QJsonObject Filter() const;
    /// The branches of the table the filter would pick before the emulator's own rules (the trunk, the active
    /// lineage and pinned branches stay): the form's count line
    [[nodiscard]] int Matching() const;

    // The fields (tests fill them); index 0 of the combos: any
    QComboBox* createdBy = nullptr;
    QComboBox* tag = nullptr;
    QLineEdit* namePrefix = nullptr;
    QSpinBox* shorterThan = nullptr;  // frames, 0: any length

private:
    void Count();

    QVector<Branch> _branches;
    QLabel* _count = nullptr;
};

/// The names of a prune answer's list ("would_delete" or "deleted"), at most `limit`, "+N more" after them
QString PruneNames(const QJsonObject& answer, int limit);

}  // namespace studio
