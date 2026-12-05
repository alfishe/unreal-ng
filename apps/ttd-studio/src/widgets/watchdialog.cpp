#include "widgets/watchdialog.h"

#include "model/finder.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace studio
{
namespace
{
void Select(QComboBox* box, const QString& data)
{
    const int i = box->findData(data);
    box->setCurrentIndex(i >= 0 ? i : 0);
}
}  // namespace

WatchDialog::WatchDialog(const WatchDef& watch, const QStringList& taken, bool adding, QWidget* parent)
    : QDialog(parent), _taken(taken)
{
    setWindowTitle(adding ? QStringLiteral("Add watch") : QStringLiteral("Edit watch"));
    auto* form = new QFormLayout;
    address = new QLineEdit(adding && watch.address == 0 ? QString() : QStringLiteral("#%1").arg(watch.address, 4, 16, QLatin1Char('0')).toUpper(), this);
    address->setPlaceholderText(QStringLiteral("#5C3A, $5C3A, 0x5C3A or 23610"));
    form->addRow(QStringLiteral("Address"), address);

    space = new QComboBox(this);
    space->setEditable(true);
    space->addItem(QStringLiteral("CPU (the paging of each moment)"), QStringLiteral("cpu"));
    space->addItem(QStringLiteral("RAM page"), QStringLiteral("ram"));
    space->addItem(QStringLiteral("ROM page"), QStringLiteral("rom"));
    if (space->findData(watch.space) < 0)
        space->addItem(watch.space, watch.space);
    Select(space, watch.space);
    page = new QSpinBox(this);
    page->setRange(-1, 255);
    page->setSpecialValueText(QStringLiteral("none"));
    page->setValue(watch.page);
    form->addRow(QStringLiteral("Space"), space);
    form->addRow(QStringLiteral("Page"), page);

    size = new QComboBox(this);
    size->addItem(QStringLiteral("Byte"), 1);
    size->addItem(QStringLiteral("Word (little endian)"), 2);
    size->setCurrentIndex(watch.size == 2 ? 1 : 0);
    form->addRow(QStringLiteral("Size"), size);
    isSigned = new QCheckBox(QStringLiteral("Signed"), this);
    isSigned->setChecked(watch.isSigned);
    form->addRow(QString(), isSigned);

    format = new QComboBox(this);
    format->addItem(QStringLiteral("Decimal"), QStringLiteral("dec"));
    format->addItem(QStringLiteral("Hex"), QStringLiteral("hex"));
    format->addItem(QStringLiteral("Binary"), QStringLiteral("bin"));
    Select(format, watch.format);
    form->addRow(QStringLiteral("Format"), format);
    view = new QComboBox(this);
    view->addItem(QStringLiteral("Values (a segment per value)"), QStringLiteral("values"));
    view->addItem(QStringLiteral("Graph (a step line)"), QStringLiteral("graph"));
    Select(view, watch.view);
    form->addRow(QStringLiteral("Show as"), view);

    name = new QLineEdit(watch.name, this);
    name->setMaxLength(64);
    form->addRow(QStringLiteral("Name"), name);
    if (adding && watch.name.isEmpty())
    {
        _defaultName = Result().Where();
        name->setText(address->text().isEmpty() ? QString() : _defaultName);
    }

    _problem = new QLabel(this);
    _problem->setWordWrap(true);
    _problem->setStyleSheet(QStringLiteral("color: #e8806f"));
    _buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(_problem);
    layout->addWidget(_buttons);

    // The default name follows the place until typed over
    const auto placeChanged = [this] {
        const bool cpu = space->currentData().toString() == QLatin1String("cpu") &&
                         space->currentText() == space->itemText(space->currentIndex());
        page->setEnabled(!cpu);
        if (cpu)
            page->setValue(-1);
        if (!_defaultName.isNull() && (name->text().isEmpty() || name->text() == _defaultName))
        {
            _defaultName = Result().Where();
            name->setText(_defaultName);
        }
        Check();
    };
    connect(address, &QLineEdit::textChanged, this, placeChanged);
    connect(space, &QComboBox::currentTextChanged, this, placeChanged);
    connect(page, qOverload<int>(&QSpinBox::valueChanged), this, placeChanged);
    connect(size, qOverload<int>(&QComboBox::currentIndexChanged), this, &WatchDialog::Check);
    connect(name, &QLineEdit::textChanged, this, &WatchDialog::Check);
    page->setEnabled(watch.space != QLatin1String("cpu"));
    Check();
}

WatchDef WatchDialog::Result() const
{
    WatchDef w;
    w.name = name != nullptr ? name->text().trimmed() : QString();
    qint64 a = 0;
    w.address = ParseNumber(address->text().trimmed(), a) ? static_cast<int>(a) : -1;
    // A typed space is a memory's name (lower case); a listed one its data
    const bool listed = space->currentIndex() >= 0 && space->currentText() == space->itemText(space->currentIndex());
    w.space = listed ? space->currentData().toString() : space->currentText().trimmed().toLower();
    w.page = w.space == QLatin1String("cpu") ? -1 : page->value();
    w.size = size->currentData().toInt();
    w.isSigned = isSigned->isChecked();
    w.format = format->currentData().toString();
    w.view = view->currentData().toString();
    return w;
}

QString WatchDialog::Problem() const
{
    const WatchDef w = Result();
    if (address->text().trimmed().isEmpty())
        return QStringLiteral("Type an address.");
    if (w.address < 0)
        return QStringLiteral("The address is a number: decimal, or hex as #.., $.. or 0x...");
    if (w.space == QLatin1String("cpu") && w.address + w.size > 0x10000)
        return QStringLiteral("A Z80 address is #0000..#FFFF (the word's second byte too).");
    if (w.address > 0xFFFFFF)
        return QStringLiteral("The offset is at most #FFFFFF.");
    if (w.space.isEmpty())
        return QStringLiteral("Pick a space.");
    if (w.name.isEmpty())
        return QStringLiteral("Give it a name.");
    if (_taken.contains(w.name))
        return QStringLiteral("Another watch is named '%1'.").arg(w.name);
    return {};
}

void WatchDialog::Check()
{
    const QString problem = Problem();
    _problem->setText(problem);
    _problem->setVisible(!problem.isEmpty());
    _buttons->button(QDialogButtonBox::Ok)->setEnabled(problem.isEmpty());
}

bool WatchDialog::Ask(QWidget* parent, WatchDef& watch, const QStringList& taken, bool adding)
{
    WatchDialog dialog(watch, taken, adding, parent);
    if (dialog.exec() != QDialog::Accepted || !dialog.Problem().isEmpty())
        return false;
    watch = dialog.Result();
    return true;
}

}  // namespace studio
