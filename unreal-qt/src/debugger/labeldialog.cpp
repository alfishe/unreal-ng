#include "labeldialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QTextEdit>
#include <QVBoxLayout>

#include "debugger/labels/labelmanager.h"

// Constructor for Add mode
LabelDialog::LabelDialog(LabelManager* labelManager, QWidget* parent)
    : QDialog(parent),
      _labelManager(labelManager),
      _mode(Mode::Add),
      _originalLabel(nullptr)  // No original label in add mode
{
    setupUI();
    setWindowTitle(tr("Add Label"));
    _activeCheck->setChecked(true);  // Default to active for new labels
    _nameEdit->setFocus();
    validateInput();  // Initial validation state for buttons
}

// Constructor for Edit mode
LabelDialog::LabelDialog(const Label& labelToEdit, LabelManager* labelManager, QWidget* parent)
    : QDialog(parent),
      _labelManager(labelManager),
      _mode(Mode::Edit),
      _label(labelToEdit),          // Make a copy of the label to edit
      _originalLabel(&labelToEdit)  // Store const pointer to original
{
    setupUI();
    setWindowTitle(tr("Edit Label"));
    loadLabelData();
    _nameEdit->setFocus();
    validateInput();  // Initial validation state for buttons
}

LabelDialog::~LabelDialog()
{
    // Qt handles child widget deletion
}

Label LabelDialog::getLabel() const
{
    // Return a copy of our local _label which has been updated with UI data
    return _label;
}

void LabelDialog::setupUI()
{
    _nameEdit = new QLineEdit(this);
    _addressEdit = new QLineEdit(this);
    _bankEdit = new QLineEdit(this);
    _bankAddressEdit = new QLineEdit(this);
    _bankTypeCombo = new QComboBox(this);
    _typeCombo = new QComboBox(this);
    _moduleEdit = new QLineEdit(this);
    _commentEdit = new QTextEdit(this);
    _activeCheck = new QCheckBox(tr("Enabled"), this);
    _commentEdit->setAcceptRichText(false);
    _commentEdit->setFixedHeight(60);  // Sensible default height for a few lines

    // Populate bank type combo
    _bankTypeCombo->addItem("RAM", QVariant(static_cast<int>(BANK_RAM)));
    _bankTypeCombo->addItem("ROM", QVariant(static_cast<int>(BANK_ROM)));
    _bankTypeCombo->setToolTip(tr("Type of memory bank (RAM or ROM)"));

    _validationLabel = new QLabel(this);
    _validationLabel->setStyleSheet("QLabel { color : red; }");

    // Populate type combo box (example types, can be expanded)
    _typeCombo->addItems({"code", "data", "text", "port", "constant", "local"});

    // Validators
    _addressEdit->setPlaceholderText(tr("0x1234, $1234, #1234 or decimal"));
    _addressEdit->setToolTip(tr("Z80 address (0x1234, $1234, #1234 or decimal)"));

    _bankEdit->setPlaceholderText(tr("0-254, FFFF"));
    _bankEdit->setToolTip(tr("Bank number (0-254 decimal, or FFFF for any bank)"));

    _bankAddressEdit->setPlaceholderText(tr("0000-3FFF, FFFF"));
    _bankAddressEdit->setToolTip(tr("Address within bank (0000-3FFF hex if banked, FFFF for any offset)"));
    // _bankAddressEdit->setValidator(hexValidator4); // Manual validation

    QFormLayout* formLayout = new QFormLayout;
    formLayout->addRow(tr("&Name:"), _nameEdit);
    formLayout->addRow(tr("&Address (Z80):"), _addressEdit);
    formLayout->addRow(tr("&Bank:"), _bankEdit);
    formLayout->addRow(tr("B&ank Offset:"), _bankAddressEdit);
    formLayout->addRow(tr("Bank T&ype:"), _bankTypeCombo);
    formLayout->addRow(tr("&Type:"), _typeCombo);
    formLayout->addRow(tr("&Module:"), _moduleEdit);
    formLayout->addRow(tr("C&omment:"), _commentEdit);
    formLayout->addRow(_activeCheck);  // Add checkbox for active status

    _okButton = new QPushButton(tr("OK"));
    _cancelButton = new QPushButton(tr("Cancel"));

    // Set default button
    _okButton->setDefault(true);

    connect(_okButton, &QPushButton::clicked, this, &LabelDialog::onAccept);
    connect(_cancelButton, &QPushButton::clicked, this, &QDialog::reject);

    // Connect input fields to validateInput slot
    connect(_nameEdit, &QLineEdit::textChanged, this, &LabelDialog::validateInput);
    connect(_addressEdit, &QLineEdit::textChanged, this, &LabelDialog::validateInput);
    connect(_bankEdit, &QLineEdit::textChanged, this, &LabelDialog::validateInput);
    connect(_bankAddressEdit, &QLineEdit::textChanged, this, &LabelDialog::validateInput);
    // Type, Module, Comment changes don't usually invalidate, but can be added if needed

    QDialogButtonBox* buttonBox = new QDialogButtonBox();
    buttonBox->addButton(_okButton, QDialogButtonBox::AcceptRole);
    buttonBox->addButton(_cancelButton, QDialogButtonBox::RejectRole);

    // Create status label for showing label count
    _statusLabel = new QLabel(this);
    _statusLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _statusLabel->setStyleSheet("color: #666666; font-style: italic;");
    updateStatusLabel(0);

    // Create a container for the status label
    QHBoxLayout* statusLayout = new QHBoxLayout();
    statusLayout->addStretch();
    statusLayout->addWidget(_statusLabel);

    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->addLayout(formLayout);
    mainLayout->addWidget(_validationLabel);
    mainLayout->addLayout(statusLayout);
    mainLayout->addWidget(buttonBox);

    setLayout(mainLayout);
    setMinimumWidth(400);
}

void LabelDialog::loadLabelData()
{
    _nameEdit->setText(QString::fromStdString(_label.name));
    _addressEdit->setText(QString("%1").arg(_label.address, 4, 16, QChar('0')).toUpper());
    _bankEdit->setText(_label.bank == UINT16_MAX ? "" : QString::number(_label.bank));
    _bankAddressEdit->setText(
        _label.bankOffset == UINT16_MAX ? "" : QString("%1").arg(_label.bankOffset, 4, 16, QChar('0')).toUpper());

    // Set bank type (default to RAM if not set)
    int bankTypeIndex = _bankTypeCombo->findData(static_cast<int>(_label.bankType));
    if (bankTypeIndex >= 0)
    {
        _bankTypeCombo->setCurrentIndex(bankTypeIndex);
    }
    else
    {
        _bankTypeCombo->setCurrentIndex(0);  // Default to RAM
    }

    _typeCombo->setCurrentText(QString::fromStdString(_label.type));
    _moduleEdit->setText(QString::fromStdString(_label.module));
    _commentEdit->setText(QString::fromStdString(_label.comment));
    _activeCheck->setChecked(_label.active);
}

void LabelDialog::applyUIDataToLabel()
{
    _label.name = _nameEdit->text().toStdString();
    _label.type = _typeCombo->currentText().toStdString();
    _label.module = _moduleEdit->text().toStdString();
    _label.comment = _commentEdit->toPlainText().toStdString();

    bool ok;
    // Address (Z80)
    _label.address = _addressEdit->text().toUShort(&ok, 16);

    // Bank - support hex with 0x, $, # prefixes or decimal
    QString bankStr = _bankEdit->text().trimmed().toUpper();
    if (bankStr.isEmpty() || bankStr == "*" || bankStr == "N/A")
    {
        _label.bank = UINT16_MAX;  // Any bank
    }
    else
    {
        bool ok = false;
        uint16_t bank = 0;

        // Try hex if has prefix or hex chars
        if (bankStr.startsWith("0X") || bankStr.startsWith("$") || bankStr.startsWith("#") ||
            bankStr.contains(QRegularExpression("[A-F]")))
        {
            // Remove prefixes
            if (bankStr.startsWith("0X"))
                bankStr = bankStr.mid(2);
            else if (bankStr.startsWith("$") || bankStr.startsWith("#"))
                bankStr = bankStr.mid(1);

            if (!bankStr.isEmpty())
            {
                bank = bankStr.toUShort(&ok, 16);
            }
        }
        // Try decimal
        if (!ok)
        {
            bank = bankStr.toUShort(&ok, 10);
        }

        if (ok && bank < 256)
        {
            // 256 is MAX_RAM_PAGES
            _label.bank = bank;
        }
        else
        {
            _label.bank = UINT16_MAX;  // Default to any bank on error
        }
    }

    // Bank offset
    QString bankOffsetStr = _bankAddressEdit->text().trimmed().toUpper();
    if (bankOffsetStr.isEmpty() || bankOffsetStr == "FFFF")
    {
        _label.bankOffset = UINT16_MAX;  // Any offset
    }
    else
    {
        bool ok;
        _label.bankOffset = bankOffsetStr.toUShort(&ok, 16);
        if (!ok)
            _label.bankOffset = UINT16_MAX;  // Default to any offset on error
    }

    // Bank Address
    QString bankAddrStr = _bankAddressEdit->text().trimmed();
    if (bankAddrStr.isEmpty() || bankAddrStr == "FFFF")
    {
        _label.bankOffset = UINT16_MAX;  // Any offset
    }
    else if (bankStr == "FFFF")
    {
        // If bank is "any", default to any offset as well
        _label.bankOffset = UINT16_MAX;
    }
    else if (_label.bank == 0xFF)
    {
        // If no bank is specified, use any offset
        _label.bankOffset = UINT16_MAX;
    }
    else
    {
        _label.bankOffset = bankAddrStr.toUShort(&ok, 16);
    }
    _label.active = _activeCheck->isChecked();
    // Physical address will be recalculated by LabelManager if necessary upon adding/updating.
}

void LabelDialog::updateStatusLabel(int count)
{
    if (!_statusLabel)
        return;
        
    _statusLabel->setText(tr("Total labels: %1").arg(count));
}

void LabelDialog::validateInput()
{
    QString errorMsg;
    bool isValid = true;

    // Name validation
    if (_nameEdit->text().trimmed().isEmpty())
    {
        errorMsg += tr("Name cannot be empty.\n");
        isValid = false;
    }
    // TODO: Check if name already exists in Add mode, or if new name conflicts in Edit mode (if name is key)
    // This requires access to LabelManager: if (_labelManager && _mode == Mode::Add &&
    // _labelManager->GetLabelByName(...)) ...

    // Address validation
    uint16_t addrVal;
    if (!isAddressValid(_addressEdit->text(), addrVal))
    {
        errorMsg += tr("Invalid Z80 Address. Must be hex 0000-FFFF.\n");
        isValid = false;
    }

    // Bank and Bank Address validation
    uint16_t bankVal = UINT16_MAX;
    QString bankStr = _bankEdit->text().trimmed().toUpper();
    bool bankSpecified = !bankStr.isEmpty() && bankStr != "FFFF" && bankStr != "FF" && bankStr != "255";

    if (bankSpecified && !isBankValid(_bankEdit->text(), bankVal))
    {
        errorMsg += tr("Invalid Bank. Must be 0-254, FF/255 for none, or FFFF for any bank.\n");
        isValid = false;
    }

    uint16_t bankAddrVal;
    if (bankVal != UINT16_MAX && bankVal != 0xFF)  // Bank is specified and valid (0-254)
    {
        if (!isBankAddressValid(_bankAddressEdit->text(), bankAddrVal, bankVal == 0xFFFF))
        {
            errorMsg += tr("Invalid Bank Address. Must be hex 0000-3FFF for banked labels.\n");
            isValid = false;
        }
    }
    else if (!_bankAddressEdit->text().trimmed().isEmpty() && bankVal == 0xFF)
    // Bank not specified, but bank address is given
    {
        errorMsg += tr("Bank Address should be empty if no bank is specified.\n");
        isValid = false;
    }

    _validationLabel->setText(errorMsg);
    _okButton->setEnabled(isValid);
}

bool LabelDialog::isAddressValid(const QString& addressStr, uint16_t& addressValue)
{
    QString cleanStr = addressStr.trimmed();
    if (cleanStr.isEmpty())
    {
        return false;
    }

    // Handle hex prefixes
    bool isHex = false;
    if (cleanStr.startsWith("0x", Qt::CaseInsensitive))
    {
        cleanStr = cleanStr.mid(2);
        isHex = true;
    }
    else if (cleanStr.startsWith('$'))
    {
        cleanStr = cleanStr.mid(1);
        isHex = true;
    }
    else if (cleanStr.startsWith('#'))
    {
        cleanStr = cleanStr.mid(1);
        isHex = true;
    }

    // If empty after removing prefix
    if (cleanStr.isEmpty())
    {
        return false;
    }

    // Check for valid hex characters
    const QRegularExpression hexRegex("^[0-9A-Fa-f]+$");
    if (isHex || hexRegex.match(cleanStr).hasMatch())
    {
        bool ok;
        uint value = cleanStr.toUInt(&ok, 16);
        if (ok && value <= 0xFFFF)
        {
            addressValue = static_cast<uint16_t>(value);
            return true;
        }
    }

    // Try decimal parsing if hex parsing failed or no hex indicator
    bool ok;
    uint value = cleanStr.toUInt(&ok, 10);
    if (ok && value <= 0xFFFF)
    {
        addressValue = static_cast<uint16_t>(value);
        return true;
    }

    return false;
}

bool LabelDialog::isBankValid(const QString& bankStr, uint16_t& bankValue)
{
    if (bankStr.isEmpty() || bankStr == "*" || bankStr == "N/A")
    {
        bankValue = UINT16_MAX;  // Any bank
        return true;
    }

    bool ok;
    uint16_t bank = bankStr.toUShort(&ok);

    // Bank is valid if it's a number between 0 and MAX_RAM_PAGES-1 (255 or 0xFF)
    // Note: MAX_RAM_PAGES is 256 (0x100) as defined in platform.h
    if (ok && bank < 256)
    {
        bankValue = bank;
        return true;
    }
    return false;
}

bool LabelDialog::isBankAddressValid(const QString& bankAddrStr, uint16_t& bankAddrValue, bool anyBank)
{
    if (bankAddrStr.isEmpty() || bankAddrStr.toUpper() == "FFFF")
    {
        bankAddrValue = UINT16_MAX;  // Any bank offset
        return true;
    }
    bool ok;
    bankAddrValue = bankAddrStr.toUShort(&ok, 16);
    // If bank is "any" (0xFFFF), any offset is valid, otherwise it must be 0x0000-0x3FFF
    return ok && (anyBank || bankAddrValue <= 0x3FFF);
}

void LabelDialog::onAccept()
{
    // Final validation check
    validateInput();
    if (!_okButton->isEnabled())
    {
        QMessageBox::warning(this, tr("Invalid Input"), tr("Please correct the errors before proceeding."));
        return;
    }

    // Apply UI data to our label copy
    applyUIDataToLabel();

    if (_mode == Mode::Add)
    {
        // In add mode, check for duplicate names
        if (_labelManager && _labelManager->GetLabelByName(_label.name))
        {
            QMessageBox::warning(
                this, tr("Add Label Failed"),
                tr("A label with the name '%1' already exists.").arg(QString::fromStdString(_label.name)));
            return;
        }
    }

    // In edit mode, the original label is updated by the caller using getLabel()
    // We don't modify the original here since we're using a const pointer

    QDialog::accept();  // Close dialog and signal acceptance
}

#include "moc_labeldialog.cpp"
