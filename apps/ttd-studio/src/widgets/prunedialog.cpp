#include "widgets/prunedialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>

namespace studio
{

PruneDialog::PruneDialog(const QVector<Branch>& branches, QWidget* parent) : QDialog(parent), _branches(branches)
{
    setWindowTitle(QStringLiteral("Prune branches"));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(QStringLiteral("Deletes the branches that match every field set. The active lineage and "
                                            "pinned branches always stay."),
                             this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* form = new QFormLayout();
    layout->addLayout(form);

    QStringList makers;
    QStringList tags;
    for (const Branch& b : branches)
    {
        if (b.parent < 0)
            continue;
        if (!b.createdBy.isEmpty() && !makers.contains(b.createdBy))
            makers.append(b.createdBy);
        for (const QString& t : b.tags)
            if (!tags.contains(t))
                tags.append(t);
    }
    makers.sort();
    tags.sort();
    createdBy = new QComboBox(this);
    createdBy->addItem(QStringLiteral("anyone"));
    createdBy->addItems(makers);
    form->addRow(QStringLiteral("Made by"), createdBy);
    tag = new QComboBox(this);
    tag->addItem(QStringLiteral("any"));
    tag->addItems(tags);
    form->addRow(QStringLiteral("Tagged"), tag);
    namePrefix = new QLineEdit(this);
    namePrefix->setPlaceholderText(QStringLiteral("any name"));
    form->addRow(QStringLiteral("Name starts with"), namePrefix);
    shorterThan = new QSpinBox(this);
    shorterThan->setRange(0, 100000000);
    shorterThan->setSpecialValueText(QStringLiteral("any length"));
    shorterThan->setSuffix(QStringLiteral(" frames"));
    form->addRow(QStringLiteral("Shorter than"), shorterThan);
    _count = new QLabel(this);
    layout->addWidget(_count);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Prune…"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(createdBy, &QComboBox::currentIndexChanged, this, &PruneDialog::Count);
    connect(tag, &QComboBox::currentIndexChanged, this, &PruneDialog::Count);
    connect(namePrefix, &QLineEdit::textChanged, this, &PruneDialog::Count);
    connect(shorterThan, &QSpinBox::valueChanged, this, &PruneDialog::Count);
    Count();
}

QJsonObject PruneDialog::Filter() const
{
    QJsonObject filter{{"pinned", false}};
    if (createdBy->currentIndex() > 0)
        filter.insert("created_by", createdBy->currentText());
    if (tag->currentIndex() > 0)
        filter.insert("tag", tag->currentText());
    if (!namePrefix->text().trimmed().isEmpty())
        filter.insert("name_prefix", namePrefix->text().trimmed());
    // max_length is inclusive: shorter than N is at most N - 1
    if (shorterThan->value() > 0)
        filter.insert("max_length", shorterThan->value() - 1);
    return filter;
}

int PruneDialog::Matching() const
{
    const QString prefix = namePrefix->text().trimmed();
    return static_cast<int>(std::count_if(_branches.begin(), _branches.end(), [&](const Branch& b) {
        if (b.parent < 0 || b.pinned || b.active || b.onLineage)
            return false;
        if (createdBy->currentIndex() > 0 && b.createdBy != createdBy->currentText())
            return false;
        if (tag->currentIndex() > 0 && !b.tags.contains(tag->currentText()))
            return false;
        if (!prefix.isEmpty() && !b.name.startsWith(prefix))
            return false;
        return shorterThan->value() == 0 || b.length < shorterThan->value();
    }));
}

void PruneDialog::Count()
{
    const int n = Matching();
    _count->setText(n == 0 ? QStringLiteral("No branch matches.")
                           : QStringLiteral("%1 branch%2 match%3 (and the forks of %4).")
                                 .arg(n)
                                 .arg(n == 1 ? "" : "es")
                                 .arg(n == 1 ? "es" : "")
                                 .arg(n == 1 ? "it" : "them"));
    if (auto* ok = findChild<QDialogButtonBox*>())
        ok->button(QDialogButtonBox::Ok)->setEnabled(n > 0);
}

QString PruneNames(const QJsonObject& answer, int limit)
{
    const QJsonArray list =
        answer.contains("would_delete") ? answer.value("would_delete").toArray() : answer.value("deleted").toArray();
    QStringList names;
    for (const QJsonValue& item : list)
    {
        if (names.size() == limit)
            break;
        const QJsonObject o = item.toObject();
        const QString name = o.value("name").toString();
        names.append(name.isEmpty() ? QStringLiteral("#%1").arg(o.value("id").toInt()) : name);
    }
    QString text = names.join(QStringLiteral(", "));
    if (list.size() > names.size())
        text += QStringLiteral(" +%1 more").arg(list.size() - names.size());
    return text;
}

}  // namespace studio
