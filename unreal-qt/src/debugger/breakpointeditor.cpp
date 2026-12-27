#include "breakpointeditor.h"

#include <algorithm>

#include "breakpointstopline.h"
#include "emulator/emulatorcontext.h"
#include "emulator/remotecontrolguard.h"
#include "emulator/sound/chips/gs/generalsoundcard.h"
#include "debugger/debuggercpu.h"
#include "debugger/debugmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QMessageBox>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QFontDatabase>
#include <QInputDialog>
#include <QSignalBlocker>
#include <QStandardItemModel>

namespace
{
QString Capitalized(QString text)
{
    if (!text.isEmpty())
        text[0] = text[0].toUpper();
    return text;
}
}  // namespace

BreakpointEditor::BreakpointEditor(std::shared_ptr<Emulator> emulator, Mode mode, QWidget* parent)
    : QDialog(parent), _emulator(emulator), _mode(mode), _breakpointId(BRK_INVALID)
{
    setWindowTitle(_mode == Add ? "Add Breakpoint" : "Edit Breakpoint");
    setupUI();
    
    // Initialize descriptor with defaults
    _descriptor.type = BRK_MEMORY;
    _descriptor.memoryType = BRK_MEM_EXECUTE;
    _descriptor.ioType = BRK_IO_IN | BRK_IO_OUT;
    _descriptor.active = true;
    _descriptor.group = "default";
    
    // Update UI with defaults
    selectType(BRK_MEMORY);
    _readCheck->setChecked(false);
    _writeCheck->setChecked(false);
    _executeCheck->setChecked(true);
    _inCheck->setChecked(true);
    _outCheck->setChecked(true);
    _activeCheck->setChecked(true);
    
    // Make sure address field is enabled for new breakpoints
    _addressEdit->setEnabled(true);
    
    // Set initial state based on type
    onTypeChanged(_typeCombo->currentIndex());
}

BreakpointEditor::BreakpointEditor(std::shared_ptr<Emulator> emulator, Mode mode, uint16_t breakpointId, QWidget* parent,
                                   DebugCpuId cpu)
    : QDialog(parent), _emulator(emulator), _mode(mode), _breakpointId(breakpointId), _editCpu(cpu)
{
    setWindowTitle(_mode == Add ? "Add Breakpoint" : "Edit Breakpoint");
    setupUI();
    
    // Load existing breakpoint data
    loadBreakpointData(breakpointId);
}

BreakpointEditor::~BreakpointEditor()
{
}

void BreakpointEditor::addNextTypes()
{
    if (_typeCombo->findData(static_cast<int>(BRK_NEXTREG)) >= 0)
        return;
    _typeCombo->addItem("NextREG (ZX Next)", static_cast<int>(BRK_NEXTREG));
    _typeCombo->addItem("Beam (ZX Next)", static_cast<int>(BRK_BEAM));
    _typeCombo->addItem("Copper (ZX Next)", static_cast<int>(BRK_COPPER));
    _typeCombo->addItem("Magic opcode (ZX Next)", static_cast<int>(BRK_MAGIC));
}

void BreakpointEditor::addEventKind(GSCardEvent kind)
{
    _eventCombo->addItem("  " + Capitalized(EventBreakpointWords(kind, 0, 0)), static_cast<int>(kind));
    _eventCombo->setItemData(_eventCombo->count() - 1, QString::fromLatin1(GSCardEventName(kind)), Qt::ToolTipRole);
}

void BreakpointEditor::addEventKinds()
{
    using E = GSCardEvent;
    const EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;  // lifetime-ok: the dialog holds the shared_ptr
    const MEM_MODEL model = context ? context->config.mem_model : MM_SPECTRUM48;
    const bool card = _cpus.size() > 1;
    std::vector<E> cardKinds;
    if (card)
    {
        cardKinds = {E::Int, E::Nmi, E::Reset, E::PageSwitch, E::DacFetch};
        if (_ngsFitted)
            cardKinds.insert(cardKinds.end(), {E::ClockChange, E::ConfigWrite, E::DmaStart, E::DmaDone});
    }
    std::vector<E> cardSide;
    std::vector<E> hostSide;
    if (card)
    {
        cardSide = {E::CardCommandRead, E::CardDataRead, E::CardReplyWrite};
        hostSide = {E::HostCommandWrite, E::HostDataWrite, E::HostReplyRead};
    }
    // The machine's: the ones its model tells, then every model's
    std::vector<E> machine;
    if (model == MM_NEXT)
        machine = {E::CpuInt, E::CpuReti, E::CpuNmi, E::CpuRetn, E::MachineReset, E::DivMmcMap, E::DivMmcUnmap,
                   E::EsxDosCall, E::ZxnDmaStart, E::ZxnDmaDone};
    else if (model == MM_TSL)
        machine = {E::CpuInt, E::TsDmaStart, E::TsDmaDone};
    else if (model == MM_SPRINTER)
        machine = {E::CpuInt, E::CpuReti, E::PldRead, E::PldWrite, E::PldEvent};
    machine.insert(machine.end(), {E::IntAccept, E::IntReturn, E::FdcCommand, E::FdcDone, E::FdcStep, E::FdcCrcError,
                                   E::FdcRecordNotFound, E::TapeBlockStart, E::TapeBlockEnd, E::TapeEnd,
                                   E::BorderChange, E::VideoModeChange, E::BusFinding});

    QStandardItemModel* items = qobject_cast<QStandardItemModel*>(_eventCombo->model());
    const auto addGroup = [&](const QString& title, const std::vector<E>& kinds) {
        if (kinds.empty())
            return;
        _eventCombo->addItem(title, -1);
        if (QStandardItem* item = items ? items->item(_eventCombo->count() - 1) : nullptr)
        {
            item->setFlags(item->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsEnabled));
            QFont font = item->font();
            font.setBold(true);
            item->setFont(font);
        }
        for (const E kind : kinds)
            addEventKind(kind);
    };
    addGroup("Card", cardKinds);
    addGroup("Protocol, card side", cardSide);
    addGroup("Protocol, host side", hostSide);
    addGroup("Machine", machine);
    // The first kind, not a title
    for (int i = 0; i < _eventCombo->count(); ++i)
        if (_eventCombo->itemData(i).toInt() >= 0)
        {
            _eventCombo->setCurrentIndex(i);
            break;
        }
}

BreakpointTypeEnum BreakpointEditor::selectedType() const
{
    return static_cast<BreakpointTypeEnum>(_typeCombo->currentData().toInt());
}

void BreakpointEditor::selectType(BreakpointTypeEnum type)
{
    // A ZX Next kind made elsewhere still edits as itself
    if (_typeCombo->findData(static_cast<int>(type)) < 0 && type >= BRK_NEXTREG && type <= BRK_MAGIC)
        addNextTypes();
    const int index = _typeCombo->findData(static_cast<int>(type));
    _typeCombo->setCurrentIndex(index >= 0 ? index : 0);
}

GSCardEvent BreakpointEditor::selectedEvent() const
{
    const int kind = _eventCombo->currentData().toInt();
    return kind >= 0 && kind < static_cast<int>(GSCardEvent::Count) ? static_cast<GSCardEvent>(kind) : GSCardEvent::Count;
}

DebugCpuId BreakpointEditor::selectedCpu() const
{
    const BreakpointTypeEnum type = selectedType();
    if (type == BRK_EVENT)
    {
        const GSCardEvent kind = selectedEvent();
        if (kind == GSCardEvent::Count || GSCardEventIsHostSide(kind))
            return DebugCpuId::Main;
    }
    else if (type != BRK_MEMORY && type != BRK_IO)
        return DebugCpuId::Main;
    return _cpuCombo->count() > 0 ? static_cast<DebugCpuId>(_cpuCombo->currentData().toInt()) : DebugCpuId::Main;
}

BreakpointManager* BreakpointEditor::managerOf(DebugCpuId cpu) const
{
    DebugManager* debug = _emulator ? _emulator->GetDebugManager() : nullptr;
    return debug ? debug->GetBreakpointsManager(cpu) : nullptr;
}

void BreakpointEditor::updateCpuRow()
{
    const BreakpointTypeEnum type = selectedType();
    const bool cardEvent = type == BRK_EVENT && selectedEvent() != GSCardEvent::Count &&
                           !GSCardEventIsHostSide(selectedEvent());
    const bool anyCpu = type == BRK_MEMORY || type == BRK_IO;
    _cpuRow->setVisible(_cpus.size() > 1 && (anyCpu || cardEvent));
    // A card's event is a card CPU's: the main CPU is not offered for it
    QStandardItemModel* items = qobject_cast<QStandardItemModel*>(_cpuCombo->model());
    if (QStandardItem* main = items && _cpuCombo->count() > 0 ? items->item(0) : nullptr)
        main->setEnabled(!cardEvent);
    const QSignalBlocker blocker(_cpuCombo);
    if (cardEvent && _cpuCombo->currentIndex() <= 0 && _cpuCombo->count() > 1)
        _cpuCombo->setCurrentIndex(1);
    else if (!anyCpu && !cardEvent)
        _cpuCombo->setCurrentIndex(0);
    if (type == BRK_IO)
        _addressEdit->setPlaceholderText(IsCardCpu(selectedCpu()) ? "the card's ports #00..#0B, e.g. 0x01 (the command)"
                                                                  : "e.g. 0xFE, 0x7FFD; with a mask every port that matches");
}

void BreakpointEditor::setupUI()
{
    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    
    // Type selection
    QHBoxLayout* typeLayout = new QHBoxLayout();
    QLabel* typeLabel = new QLabel("Type:");
    _typeCombo = new QComboBox();
    // The item data is the type. Events on every machine (the CPU's own, a card's when fitted); the ZX Next kinds
    // only on a ZX Next
    _typeCombo->addItem("Memory", static_cast<int>(BRK_MEMORY));
    _typeCombo->addItem("Port", static_cast<int>(BRK_IO));
    _typeCombo->addItem("Keyboard", static_cast<int>(BRK_KEYBOARD));
    _typeCombo->addItem("Event", static_cast<int>(BRK_EVENT));
    EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;  // lifetime-ok: the dialog holds the shared_ptr
    if (context && context->config.mem_model == MM_NEXT)
        addNextTypes();
    
    typeLayout->addWidget(typeLabel);
    typeLayout->addWidget(_typeCombo);
    mainLayout->addLayout(typeLayout);

    // Whose breakpoint: the main CPU or a card's (shown only with a card fitted)
    _cpus = debuggercpu::Fitted(context);
    _cpuRow = new QWidget();
    QHBoxLayout* cpuLayout = new QHBoxLayout(_cpuRow);
    cpuLayout->setContentsMargins(0, 0, 0, 0);
    cpuLayout->addWidget(new QLabel("CPU:"));
    _cpuCombo = new QComboBox();
    _cpuCombo->setToolTip("The CPU whose memory, ports or events it watches");
    for (const DebugCpuId cpu : _cpus)
    {
        _cpuCombo->addItem(debuggercpu::Title(context, cpu), static_cast<int>(cpu));
        GeneralSoundCard* card = debuggercpu::Card(context, cpu);
        _ngsFitted = _ngsFitted || (card && card->implementation() == GSCardImplementation::NGS);
    }
    cpuLayout->addWidget(_cpuCombo);
    cpuLayout->addStretch();
    mainLayout->addWidget(_cpuRow);

    // Event: the kind, grouped, and an optional value filter
    QRegularExpression eventByteRegex("^(0x[0-9A-Fa-f]{1,2}|\\$[0-9A-Fa-f]{1,2}|#[0-9A-Fa-f]{1,2}|[0-9]{1,3})$");
    _eventBox = new QGroupBox("Event");
    QGridLayout* eventLayout = new QGridLayout();
    _eventCombo = new QComboBox();
    _eventCombo->setToolTip("What happens: on the card, in the protocol between the host and the card, on the machine");
    addEventKinds();
    eventLayout->addWidget(new QLabel("When:"), 0, 0);
    eventLayout->addWidget(_eventCombo, 0, 1, 1, 3);
    eventLayout->addWidget(new QLabel("Value:"), 1, 0);
    _eventValueEdit = new QLineEdit();
    _eventValueEdit->setPlaceholderText("any");
    _eventValueEdit->setToolTip("Stop only on this byte (the command, the data byte, the page...), e.g. #30");
    _eventValueEdit->setValidator(new QRegularExpressionValidator(eventByteRegex, this));
    eventLayout->addWidget(_eventValueEdit, 1, 1);
    eventLayout->addWidget(new QLabel("Mask:"), 1, 2);
    _eventMaskEdit = new QLineEdit();
    _eventMaskEdit->setPlaceholderText("0xFF");
    _eventMaskEdit->setToolTip("Compare only these bits of the byte");
    _eventMaskEdit->setValidator(new QRegularExpressionValidator(eventByteRegex, this));
    eventLayout->addWidget(_eventMaskEdit, 1, 3);
    _eventBox->setLayout(eventLayout);
    mainLayout->addWidget(_eventBox);
    
    // Address input
    QHBoxLayout* addressLayout = new QHBoxLayout();
    _addressLabel = new QLabel("Address:");
    _addressEdit = new QLineEdit();
    _addressEdit->setPlaceholderText("Enter address (e.g., 0x1234, $1234, #1234, 4660)");
    
    // Create validator for hex and decimal addresses
    // A number, or (Keyboard) a key's name: space, enter, caps, symbol, a..z, 0..9, any
    QRegularExpression addressRegex("^(0x[0-9A-Fa-f]{1,4}|\\$[0-9A-Fa-f]{1,4}|#[0-9A-Fa-f]{1,4}|[0-9]{1,5}|[A-Za-z_]+)$");
    QValidator* addressValidator = new QRegularExpressionValidator(addressRegex, this);
    _addressEdit->setValidator(addressValidator);
    
    addressLayout->addWidget(_addressLabel);
    addressLayout->addWidget(_addressEdit);
    _endLabel = new QLabel("to:");
    _endEdit = new QLineEdit();
    _endEdit->setPlaceholderText("optional range end");
    _endEdit->setValidator(new QRegularExpressionValidator(addressRegex, this));
    addressLayout->addWidget(_endLabel);
    addressLayout->addWidget(_endEdit);
    mainLayout->addLayout(addressLayout);

    // Page: a physical breakpoint (that page, whatever slot shows it)
    _pageRow = new QWidget();
    QHBoxLayout* pageLayout = new QHBoxLayout(_pageRow);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    QLabel* pageLabel = new QLabel("Page:");
    _pageEdit = new QLineEdit();
    _pageEdit->setPlaceholderText("optional: ram5, rom1, cache0 - fires on that page in any slot");
    _slotOnlyCheck = new QCheckBox("This slot only");
    _slotOnlyCheck->setToolTip("Only through the slot of the address (#0000 / #4000 / #8000 / #C000)");
    pageLayout->addWidget(pageLabel);
    pageLayout->addWidget(_pageEdit);
    pageLayout->addWidget(_slotOnlyCheck);
    mainLayout->addWidget(_pageRow);
    
    // Access type group boxes
    _memoryAccessBox = new QGroupBox("Memory Access Type");
    QHBoxLayout* memoryAccessLayout = new QHBoxLayout();
    _readCheck = new QCheckBox("Read");
    _writeCheck = new QCheckBox("Write");
    _executeCheck = new QCheckBox("Execute");
    memoryAccessLayout->addWidget(_readCheck);
    memoryAccessLayout->addWidget(_writeCheck);
    memoryAccessLayout->addWidget(_executeCheck);
    _memoryAccessBox->setLayout(memoryAccessLayout);
    mainLayout->addWidget(_memoryAccessBox);
    
    _portAccessBox = new QGroupBox("Port Access Type");
    QHBoxLayout* portAccessLayout = new QHBoxLayout();
    _inCheck = new QCheckBox("In");
    _outCheck = new QCheckBox("Out");
    portAccessLayout->addWidget(_inCheck);
    portAccessLayout->addWidget(_outCheck);
    _maskEdit = new QLineEdit();
    _maskEdit->setPlaceholderText("mask, e.g. 0x00FF");
    _maskEdit->setToolTip("Matches every port where (port & mask) == (address & mask)");
    _maskEdit->setValidator(new QRegularExpressionValidator(addressRegex, this));
    portAccessLayout->addWidget(new QLabel("Mask:"));
    portAccessLayout->addWidget(_maskEdit);
    _portAccessBox->setLayout(portAccessLayout);
    mainLayout->addWidget(_portAccessBox);

    // Keyboard: the key's code in the address field
    _keyboardBox = new QGroupBox("Key Event");
    QHBoxLayout* keyboardLayout = new QHBoxLayout();
    _keyPressCheck = new QCheckBox("Press");
    _keyReleaseCheck = new QCheckBox("Release");
    _keyPressCheck->setChecked(true);
    keyboardLayout->addWidget(_keyPressCheck);
    keyboardLayout->addWidget(_keyReleaseCheck);
    _keyboardBox->setLayout(keyboardLayout);
    mainLayout->addWidget(_keyboardBox);

    // NextREG: the register (or a range) in the address fields
    QRegularExpression byteRegex("^(0x[0-9A-Fa-f]{1,2}|\\$[0-9A-Fa-f]{1,2}|#[0-9A-Fa-f]{1,2}|[0-9]{1,3})$");
    _nextRegBox = new QGroupBox("NextREG Access");
    QGridLayout* nextRegLayout = new QGridLayout();
    _nrReadCheck = new QCheckBox("Read (IN #253B)");
    _nrWriteCheck = new QCheckBox("Write");
    _nrWriteCheck->setChecked(true);
    nextRegLayout->addWidget(_nrReadCheck, 0, 0);
    nextRegLayout->addWidget(_nrWriteCheck, 0, 1);
    nextRegLayout->addWidget(new QLabel("Through:"), 1, 0);
    _doorNextRegCheck = new QCheckBox("NEXTREG");
    _doorNextRegCheck->setToolTip("The NEXTREG n,v / NEXTREG n,A instructions");
    _doorPortCheck = new QCheckBox("Port");
    _doorPortCheck->setToolTip("OUT (#253B) after OUT (#243B); a read always comes through IN (#253B)");
    _doorCopperCheck = new QCheckBox("Copper");
    _doorCopperCheck->setToolTip("A copper MOVE");
    for (QCheckBox* door : {_doorNextRegCheck, _doorPortCheck, _doorCopperCheck})
        door->setChecked(true);
    nextRegLayout->addWidget(_doorNextRegCheck, 1, 1);
    nextRegLayout->addWidget(_doorPortCheck, 1, 2);
    nextRegLayout->addWidget(_doorCopperCheck, 1, 3);
    nextRegLayout->addWidget(new QLabel("Value:"), 2, 0);
    _nrValueEdit = new QLineEdit();
    _nrValueEdit->setPlaceholderText("any");
    _nrValueEdit->setToolTip("Stop only when this value is written / read");
    _nrValueEdit->setValidator(new QRegularExpressionValidator(byteRegex, this));
    nextRegLayout->addWidget(_nrValueEdit, 2, 1);
    nextRegLayout->addWidget(new QLabel("Mask:"), 2, 2);
    _nrValueMaskEdit = new QLineEdit();
    _nrValueMaskEdit->setPlaceholderText("0xFF");
    _nrValueMaskEdit->setToolTip("Compare only these bits of the value");
    _nrValueMaskEdit->setValidator(new QRegularExpressionValidator(byteRegex, this));
    nextRegLayout->addWidget(_nrValueMaskEdit, 2, 3);
    _nextRegBox->setLayout(nextRegLayout);
    mainLayout->addWidget(_nextRegBox);

    // Beam: the line (the copper's counter) in the address field, the pixel clock here
    _beamBox = new QGroupBox("Beam Position");
    QHBoxLayout* beamLayout = new QHBoxLayout();
    beamLayout->addWidget(new QLabel("Pixel clock (hc):"));
    _hcEdit = new QLineEdit();
    _hcEdit->setPlaceholderText("0 (0..511)");
    _hcEdit->setValidator(new QRegularExpressionValidator(addressRegex, this));
    beamLayout->addWidget(_hcEdit);
    _beamBox->setLayout(beamLayout);
    mainLayout->addWidget(_beamBox);

    // Magic: the opcode is the breakpoint, no address
    _magicBox = new QGroupBox("Magic Opcode");
    QHBoxLayout* magicLayout = new QHBoxLayout();
    _magicCombo = new QComboBox();
    _magicCombo->addItem("ED FF (jnext, ZEsarUX)", static_cast<int>(BRK_MAGIC_ED_FF));
    _magicCombo->addItem("DD 01 (CSpect)", static_cast<int>(BRK_MAGIC_DD_01));
    _magicCombo->setToolTip("Stops after the CPU ran the opcode (a NOP on the hardware)");
    magicLayout->addWidget(_magicCombo);
    _magicBox->setLayout(magicLayout);
    mainLayout->addWidget(_magicBox);
    
    // Condition: the core's language, checked while typed
    _conditionRow = new QWidget();
    QVBoxLayout* conditionLayout = new QVBoxLayout(_conditionRow);
    conditionLayout->setContentsMargins(0, 0, 0, 0);
    conditionLayout->setSpacing(2);
    QHBoxLayout* conditionLine = new QHBoxLayout();
    conditionLine->addWidget(new QLabel("Condition:"));
    _conditionEdit = new QLineEdit();
    _conditionEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    _conditionEdit->setPlaceholderText("optional: stop only when it holds, e.g. A == 5 && HL >= #4000");
    _conditionEdit->setToolTip(
        "Stop only when the condition holds (empty: always).\n"
        "Registers: A F B C D E H L, AF BC DE HL IX IY SP PC, the ' set, I R IM\n"
        "Flags: Z NZ CY NC PE PO FM FP\n"
        "Memory: M(address) a byte, W(address) a word\n"
        "The access: VAL the value, ADDR the address or port, RD WR IN OUT\n"
        "The machine: T FRAME HITS FD (#7FFD) DOS PG0..PG3\n"
        "Operators: == != < > <= >=  && || !  & | ^ ~  + - * / %  << >>; x@prev the value at the last check\n"
        "Numbers are decimal: 16384; hex is #4000, $4000 or 0x4000");
    conditionLine->addWidget(_conditionEdit);
    conditionLayout->addLayout(conditionLine);
    _conditionStatus = new QLabel();
    _conditionStatus->setWordWrap(true);
    _conditionStatus->setTextFormat(Qt::RichText);
    _conditionStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    conditionLayout->addWidget(_conditionStatus);
    mainLayout->addWidget(_conditionRow);

    // Group selection
    QHBoxLayout* groupLayout = new QHBoxLayout();
    QLabel* groupLabel = new QLabel("Group:");
    _groupCombo = new QComboBox();
    _groupCombo->setEditable(true);
    populateGroupComboBox();
    
    groupLayout->addWidget(groupLabel);
    groupLayout->addWidget(_groupCombo);
    mainLayout->addLayout(groupLayout);

    // Hit policy
    QHBoxLayout* hitsLayout = new QHBoxLayout();
    QLabel* hitsLabel = new QLabel("Hits:");
    _hitsEdit = new QLineEdit();
    _hitsEdit->setPlaceholderText("every hit; or 5 (the 5th only), >=5 (from the 5th on), %5 (every 5th)");
    hitsLayout->addWidget(hitsLabel);
    hitsLayout->addWidget(_hitsEdit);
    mainLayout->addLayout(hitsLayout);
    
    // Note input
    QHBoxLayout* noteLayout = new QHBoxLayout();
    QLabel* noteLabel = new QLabel("Note:");
    _noteEdit = new QLineEdit();
    _noteEdit->setPlaceholderText("Optional note for this breakpoint");
    
    noteLayout->addWidget(noteLabel);
    noteLayout->addWidget(_noteEdit);
    mainLayout->addLayout(noteLayout);
    
    // Active checkbox
    _activeCheck = new QCheckBox("Active");
    mainLayout->addWidget(_activeCheck);

    // Count only: the hits are counted (the list shows them), the machine never stops
    _countOnlyCheck = new QCheckBox("Count only (never stops)");
    _countOnlyCheck->setToolTip("Memory, port, event and chip register breakpoints: count the hits without stopping");
    mainLayout->addWidget(_countOnlyCheck);

    // The per-hit record of a breakpoint that only counts (frame, T, PC, address, value of each hit; the list shows it
    // under the breakpoint): how many hits it keeps and which ones
    _hitLogRow = new QWidget();
    QHBoxLayout* hitLogLayout = new QHBoxLayout(_hitLogRow);
    hitLogLayout->setContentsMargins(20, 0, 0, 0);
    hitLogLayout->addWidget(new QLabel("Record hits:"));
    _hitLogSpin = new QSpinBox();
    _hitLogSpin->setRange(0, static_cast<int>(BreakpointHitLog::kMaxCapacity));
    _hitLogSpin->setValue(static_cast<int>(BreakpointHitLog::kDefaultCapacity));
    _hitLogSpin->setSpecialValueText("none");
    _hitLogSpin->setToolTip(QString("The hits recorded with their frame, T, PC, address and value (0: none, at most %1)")
                                .arg(BreakpointHitLog::kMaxCapacity));
    hitLogLayout->addWidget(_hitLogSpin);
    hitLogLayout->addWidget(new QLabel("keep:"));
    _hitLogKeepCombo = new QComboBox();
    _hitLogKeepCombo->addItem("the first", static_cast<int>(BreakpointHitLogKeep::First));
    _hitLogKeepCombo->addItem("the newest", static_cast<int>(BreakpointHitLogKeep::Last));
    _hitLogKeepCombo->setToolTip("The first: later hits are only counted. The newest: older ones are overwritten");
    hitLogLayout->addWidget(_hitLogKeepCombo);
    hitLogLayout->addStretch();
    mainLayout->addWidget(_hitLogRow);
    
    // Validation label
    _validationLabel = new QLabel();
    _validationLabel->setStyleSheet("color: red;");
    mainLayout->addWidget(_validationLabel);
    
    // Buttons
    QHBoxLayout* buttonLayout = new QHBoxLayout();
    _okButton = new QPushButton("OK");
    _cancelButton = new QPushButton("Cancel");
    
    _okButton->setDefault(true);
    
    buttonLayout->addStretch();
    buttonLayout->addWidget(_okButton);
    buttonLayout->addWidget(_cancelButton);
    mainLayout->addLayout(buttonLayout);
    
    // Connect signals
    connect(_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), 
            this, &BreakpointEditor::onTypeChanged);
    connect(_addressEdit, &QLineEdit::textChanged, 
            this, &BreakpointEditor::onAddressChanged);
    connect(_okButton, &QPushButton::clicked, 
            this, &BreakpointEditor::onAccept);
    connect(_eventCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
        updateCpuRow();
        validateInput();
    });
    connect(_cpuCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
        updateCpuRow();
        validateInput();
    });
    connect(_eventValueEdit, &QLineEdit::textChanged, this, &BreakpointEditor::validateInput);
    connect(_eventMaskEdit, &QLineEdit::textChanged, this, &BreakpointEditor::validateInput);
    connect(_conditionEdit, &QLineEdit::textChanged, this, &BreakpointEditor::validateInput);
    for (QCheckBox* check : {_readCheck, _writeCheck, _executeCheck, _inCheck, _outCheck, _keyPressCheck, _keyReleaseCheck,
                             _nrReadCheck, _nrWriteCheck, _doorNextRegCheck, _doorPortCheck, _doorCopperCheck})
        connect(check, &QCheckBox::toggled, this, &BreakpointEditor::validateInput);
    connect(_cancelButton, &QPushButton::clicked, 
            this, &QDialog::reject);
    connect(_countOnlyCheck, &QCheckBox::toggled, this, &BreakpointEditor::updateHitLogRow);
    connect(_countOnlyCheck, &QCheckBox::toggled, this, [this]() { checkCondition(); });
    connect(_hitLogSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, &BreakpointEditor::updateHitLogRow);
    updateHitLogRow();
    
    // Set initial size
    resize(460, 380);
}

void BreakpointEditor::populateGroupComboBox()
{
    _groupCombo->clear();
    _groupCombo->addItem("default");
    
    // Every CPU's groups (a group may hold the main CPU's breakpoints and a card's)
    for (const DebugCpuId cpu : _cpus.empty() ? std::vector<DebugCpuId>{DebugCpuId::Main} : _cpus)
    {
        BreakpointManager* bpManager = managerOf(cpu);
        if (!bpManager)
            continue;
        for (const auto& group : bpManager->GetBreakpointGroups())
        {
            const QString name = QString::fromStdString(group);
            if (_groupCombo->findText(name) < 0) // "default" already added
                _groupCombo->addItem(name);
        }
    }
    
    _groupCombo->addItem("Create New Group...");
}

void BreakpointEditor::loadBreakpointData(uint16_t breakpointId)
{
    BreakpointManager* bpManager = managerOf(_editCpu);
    if (!bpManager)
        return;
        
    const BreakpointSnapshot bp = bpManager->GetBreakpointById(breakpointId);
    if (!bp)
        return;

    _descriptor = *bp;
    
    // Set type (a ZX Next kind made elsewhere still edits as itself)
    selectType(bp->type);
    const int cpuIndex = _cpuCombo->findData(static_cast<int>(_editCpu));
    if (cpuIndex >= 0)
        _cpuCombo->setCurrentIndex(cpuIndex);
    
    // Set address
    _addressEdit->setText(QString("0x%1").arg(bp->z80address, 4, 16, QChar('0')).toUpper());
    _endEdit->setText(bp->isRange ? QString("0x%1").arg(bp->z80addressEnd, 4, 16, QChar('0')).toUpper() : QString());
    _pageEdit->setText(QString::fromStdString(BreakpointManager::PageSpecName(*bp)));
    _slotOnlyCheck->setChecked(bp->slotOnly);
    _maskEdit->setText(bp->portMask != 0xFFFF ? QString("0x%1").arg(bp->portMask, 4, 16, QChar('0')).toUpper() : QString());
    _hitsEdit->setText(QString::fromStdString(BreakpointManager::HitSpecName(*bp)));
    
    // Set access type
    if (bp->type == BRK_MEMORY)
    {
        _readCheck->setChecked(bp->memoryType & BRK_MEM_READ);
        _writeCheck->setChecked(bp->memoryType & BRK_MEM_WRITE);
        _executeCheck->setChecked(bp->memoryType & BRK_MEM_EXECUTE);
    }
    else if (bp->type == BRK_IO)
    {
        _inCheck->setChecked(bp->ioType & BRK_IO_IN);
        _outCheck->setChecked(bp->ioType & BRK_IO_OUT);
    }
    else if (bp->type == BRK_KEYBOARD)
    {
        _addressEdit->setText(bp->z80address == BRK_KEY_ANY
                                  ? QString("any")
                                  : QString::fromStdString(DebugKeyboardManager::GetKeyDisplayName(
                                                               static_cast<ZXKeysEnum>(bp->z80address)))
                                        .toLower());
        _keyPressCheck->setChecked(bp->keyType & BRK_KEY_PRESS);
        _keyReleaseCheck->setChecked(bp->keyType & BRK_KEY_RELEASE);
    }
    else if (bp->type == BRK_NEXTREG)
    {
        _nrReadCheck->setChecked(bp->ioType & BRK_IO_IN);
        _nrWriteCheck->setChecked(bp->ioType & BRK_IO_OUT);
        _doorNextRegCheck->setChecked(bp->nrDoors & BRK_NR_DOOR_NEXTREG);
        _doorPortCheck->setChecked(bp->nrDoors & BRK_NR_DOOR_PORT);
        _doorCopperCheck->setChecked(bp->nrDoors & BRK_NR_DOOR_COPPER);
        _nrValueEdit->setText(bp->nrMask != 0 ? QString("0x%1").arg(bp->nrValue, 2, 16, QChar('0')).toUpper() : QString());
        _nrValueMaskEdit->setText(bp->nrMask != 0 && bp->nrMask != 0xFF
                                      ? QString("0x%1").arg(bp->nrMask, 2, 16, QChar('0')).toUpper()
                                      : QString());
        _addressEdit->setText(QString("0x%1").arg(bp->z80address, 2, 16, QChar('0')).toUpper());
        _endEdit->setText(bp->isRange ? QString("0x%1").arg(bp->z80addressEnd, 2, 16, QChar('0')).toUpper() : QString());
    }
    else if (bp->type == BRK_BEAM)
    {
        _addressEdit->setText(QString::number(bp->z80address));
        _hcEdit->setText(QString::number(bp->beamHc));
    }
    else if (bp->type == BRK_COPPER)
    {
        _addressEdit->setText(QString::number(bp->z80address));
        _endEdit->setText(bp->isRange ? QString::number(bp->z80addressEnd) : QString());
    }
    else if (bp->type == BRK_MAGIC)
    {
        const int index = _magicCombo->findData(static_cast<int>(bp->z80address));
        _magicCombo->setCurrentIndex(index >= 0 ? index : 0);
    }
    else if (bp->type == BRK_EVENT && bp->z80address < static_cast<uint16_t>(GSCardEvent::Count))
    {
        // A kind the list does not offer now (the card gone, another model's) still edits as itself
        if (_eventCombo->findData(static_cast<int>(bp->z80address)) < 0)
            addEventKind(static_cast<GSCardEvent>(bp->z80address));
        _eventCombo->setCurrentIndex(_eventCombo->findData(static_cast<int>(bp->z80address)));
        _eventValueEdit->setText(bp->nrMask != 0 ? "#" + QString("%1").arg(bp->nrValue, 2, 16, QChar('0')).toUpper() : QString());
        _eventMaskEdit->setText(bp->nrMask != 0 && bp->nrMask != 0xFF
                                    ? "#" + QString("%1").arg(bp->nrMask, 2, 16, QChar('0')).toUpper()
                                    : QString());
        _addressEdit->clear();
    }
    
    // Set group
    int groupIndex = _groupCombo->findText(QString::fromStdString(bp->group));
    if (groupIndex != -1)
        _groupCombo->setCurrentIndex(groupIndex);
    else
        _groupCombo->setEditText(QString::fromStdString(bp->group));
    
    // Set note
    _noteEdit->setText(QString::fromStdString(bp->note));
    _loadedCondition = bp->condition ? QString::fromStdString(bp->condition->Source()) : QString();
    if (bp->conditionFailed)
        _loadedConditionError = QString::fromStdString(bp->conditionError);
    _conditionEdit->setText(_loadedCondition);
    
    // Set active state
    _activeCheck->setChecked(bp->active);
    _countOnlyCheck->setChecked(bp->tapSink == BRK_COUNT_TAP);
    // The record as it is: a counting one keeps what it was given (0: none); a stopping one shows the default
    if (bp->tapSink == BRK_COUNT_TAP)
    {
        _hitLogSpin->setValue(static_cast<int>(bp->hitLogCapacity));
        _hitLogKeepCombo->setCurrentIndex(_hitLogKeepCombo->findData(static_cast<int>(bp->hitLogKeep)));
    }
    updateHitLogRow();
    
    // Update UI based on type
    onTypeChanged(_typeCombo->currentIndex());
}

void BreakpointEditor::onTypeChanged(int index)
{
    // Only the fields of the selected kind show
    Q_UNUSED(index);
    const BreakpointTypeEnum type = selectedType();
    _memoryAccessBox->setVisible(type == BRK_MEMORY);
    _portAccessBox->setVisible(type == BRK_IO);
    _keyboardBox->setVisible(type == BRK_KEYBOARD);
    _nextRegBox->setVisible(type == BRK_NEXTREG);
    _beamBox->setVisible(type == BRK_BEAM);
    _magicBox->setVisible(type == BRK_MAGIC);
    _eventBox->setVisible(type == BRK_EVENT);
    _pageRow->setVisible(type == BRK_MEMORY);
    _conditionRow->setVisible(type != BRK_KEYBOARD);
    // The kinds a tap watches (BreakpointManager::AddBreakpoint refuses the others)
    const bool countable = type == BRK_MEMORY || type == BRK_IO || type == BRK_EVENT || type == BRK_CHIPREG;
    _countOnlyCheck->setVisible(countable);
    _hitLogRow->setVisible(countable);
    if (!countable)
        _countOnlyCheck->setChecked(false);
    const bool ranged = type == BRK_MEMORY || type == BRK_NEXTREG || type == BRK_COPPER;
    _endLabel->setVisible(ranged);
    _endEdit->setVisible(ranged);
    _addressLabel->setVisible(type != BRK_MAGIC && type != BRK_EVENT);
    _addressEdit->setVisible(type != BRK_MAGIC && type != BRK_EVENT);
    switch (type)
    {
        case BRK_IO:
            _addressLabel->setText("Port:");
            _addressEdit->setPlaceholderText("e.g. 0xFE, 0x7FFD; with a mask every port that matches");
            break;
        case BRK_KEYBOARD:
            _addressLabel->setText("Key:");
            _addressEdit->setPlaceholderText("a key: space, enter, caps, symbol, a..z, 0..9, or any");
            break;
        case BRK_NEXTREG:
            _addressLabel->setText("Register:");
            _addressEdit->setPlaceholderText("0x00..0xFF, e.g. 0x07 (CPU speed)");
            break;
        case BRK_BEAM:
            _addressLabel->setText("Line:");
            _addressEdit->setPlaceholderText("the copper's line counter, 0..511");
            break;
        case BRK_COPPER:
            _addressLabel->setText("List index:");
            _addressEdit->setPlaceholderText("the copper instruction, 0..1023");
            break;
        default:
            _addressLabel->setText("Address:");
            _addressEdit->setPlaceholderText("Enter address (e.g., 0x1234, $1234, #1234, 4660)");
            break;
    }
    updateCpuRow();

    validateInput();
}

void BreakpointEditor::validateInput()
{
    bool isValid = true;
    QString errorMessage;
    const BreakpointTypeEnum type = selectedType();

    // The magic opcode is the breakpoint, an event its kind: no address
    uint16_t address;
    if (type == BRK_EVENT)
    {
        if (selectedEvent() == GSCardEvent::Count)
        {
            isValid = false;
            errorMessage = "Pick what happens.";
        }
        else if ((!_eventValueEdit->text().isEmpty() && !_eventValueEdit->hasAcceptableInput()) ||
                 (!_eventMaskEdit->text().isEmpty() && !_eventMaskEdit->hasAcceptableInput()) ||
                 (validateAddress(_eventValueEdit->text(), address) && address > 0xFF) ||
                 (validateAddress(_eventMaskEdit->text(), address) && address > 0xFF))
        {
            isValid = false;
            errorMessage = "The value and the mask are bytes (0..255).";
        }
    }
    else if (type != BRK_MAGIC && !(type == BRK_KEYBOARD ? keyAddress(_addressEdit->text(), address)
                                                         : validateAddress(_addressEdit->text(), address)))
    {
        isValid = false;
        // Nothing typed yet is not a mistake: OK waits for it, no reproach
        if (!_addressEdit->text().trimmed().isEmpty())
            errorMessage = "Invalid address format. Use 0xNNNN, $NNNN, #NNNN, or decimal.";
    }
    else if (type == BRK_MEMORY && !(_readCheck->isChecked() || _writeCheck->isChecked() || _executeCheck->isChecked()))
    {
        isValid = false;
        errorMessage = "At least one memory access type must be selected.";
    }
    else if (type == BRK_IO && !(_inCheck->isChecked() || _outCheck->isChecked()))
    {
        isValid = false;
        errorMessage = "At least one port access type must be selected.";
    }
    else if (type == BRK_KEYBOARD && !(_keyPressCheck->isChecked() || _keyReleaseCheck->isChecked()))
    {
        isValid = false;
        errorMessage = "Press, release or both must be selected.";
    }
    else if (type == BRK_NEXTREG && !(_nrReadCheck->isChecked() || _nrWriteCheck->isChecked()))
    {
        isValid = false;
        errorMessage = "Read, write or both must be selected.";
    }
    else if (type == BRK_NEXTREG &&
             !(_doorNextRegCheck->isChecked() || _doorPortCheck->isChecked() || _doorCopperCheck->isChecked()))
    {
        isValid = false;
        errorMessage = "At least one door (NEXTREG, port, copper) must be selected.";
    }

    // The condition last: a kind or access change can make it refused (RD on an execution breakpoint)
    if (!checkCondition())
        isValid = false;  // the reason is under the field

    // Update validation label and OK button state
    _validationLabel->setText(errorMessage);
    _okButton->setEnabled(isValid);
}

QString BreakpointEditor::SplitConditionError(const QString& error, int& column)
{
    QString message = error;
    if (message.startsWith("condition: "))
        message = message.mid(11);
    column = 0;
    static const QRegularExpression kColumn(" at column (\\d+)$");
    const QRegularExpressionMatch match = kColumn.match(message);
    if (match.hasMatch())
    {
        column = match.captured(1).toInt();
        message.truncate(match.capturedStart());
    }
    if (!message.isEmpty())
        message[0] = message[0].toUpper();
    return message;
}

bool BreakpointEditor::checkCondition()
{
    const BreakpointTypeEnum type = selectedType();
    const QString text = _conditionEdit->text();
    if (type == BRK_KEYBOARD || text.trimmed().isEmpty())
    {
        const bool counting = _countOnlyCheck && _countOnlyCheck->isChecked();
        _conditionStatus->setText(type == BRK_KEYBOARD ? QString()
                                  : counting ? "<span style='color:gray'>No condition: every hit is counted.</span>"
                                             : "<span style='color:gray'>No condition: every hit stops.</span>");
        _conditionEdit->setStyleSheet(QString());
        return true;
    }
    BreakpointManager* bpManager = managerOf(selectedCpu());
    if (!bpManager)
        return true;
    std::string error;
    const BreakpointConditionPtr program = bpManager->CompileCondition(type, selectedAccess(type), text.toStdString(),
                                                                       BreakpointConditionDialect::Unreal, error);
    if (program)
    {
        // The canonical form shows how the operators bind (Unreal: comparisons before & | ^)
        QString status = "<span style='color:green'>&#10003;</span> Stops when: <code>" +
                         QString::fromStdString(program->Canonical()).toHtmlEscaped() + "</code>";
        if (!_loadedConditionError.isEmpty() && text == _loadedCondition)
            status += "<br><span style='color:#b06000'>It failed while running: " + _loadedConditionError.toHtmlEscaped() +
                      ". OK sets it again.</span>";
        _conditionStatus->setText(status);
        _conditionEdit->setStyleSheet(QString());
        return true;
    }
    int column = 0;
    const QString message = SplitConditionError(QString::fromStdString(error), column);
    QString html = "<span style='color:#c00000'>" + message.toHtmlEscaped() + "</span>";
    if (column > 0)
    {
        // The text with the place marked: the word there (a name, a number), one character, or the end
        const int at = std::min(column - 1, static_cast<int>(text.size()));
        auto wordChar = [](QChar ch) { return ch.isLetterOrNumber() || ch == '_' || ch == '.' || ch == '#' || ch == '$'; };
        int end = at < text.size() ? at + 1 : at;
        if (at < text.size() && wordChar(text[at]))
            while (end < text.size() && (wordChar(text[end]) || text[end] == '\''))
                end++;
        const QString mark = end > at ? text.mid(at, end - at) : QString(" ");
        html += "<br><code>" + text.left(at).toHtmlEscaped() +
                "<span style='background:#ffb0b0;color:#900000'><u>" + mark.toHtmlEscaped() + "</u></span>" +
                text.mid(end).toHtmlEscaped() + "</code>";
    }
    _conditionStatus->setText(html);
    _conditionEdit->setStyleSheet("QLineEdit { border: 1px solid #c00000; }");
    return false;
}

void BreakpointEditor::updateHitLogRow()
{
    const bool counting = _countOnlyCheck->isChecked();
    _hitLogSpin->setEnabled(counting);
    _hitLogKeepCombo->setEnabled(counting && _hitLogSpin->value() > 0);
}

uint8_t BreakpointEditor::selectedAccess(BreakpointTypeEnum type) const
{
    uint8_t access = 0;
    switch (type)
    {
        case BRK_MEMORY:
            if (_readCheck->isChecked()) access |= BRK_MEM_READ;
            if (_writeCheck->isChecked()) access |= BRK_MEM_WRITE;
            if (_executeCheck->isChecked()) access |= BRK_MEM_EXECUTE;
            break;
        case BRK_IO:
            if (_inCheck->isChecked()) access |= BRK_IO_IN;
            if (_outCheck->isChecked()) access |= BRK_IO_OUT;
            break;
        case BRK_KEYBOARD:
            if (_keyPressCheck->isChecked()) access |= BRK_KEY_PRESS;
            if (_keyReleaseCheck->isChecked()) access |= BRK_KEY_RELEASE;
            break;
        case BRK_NEXTREG:
            if (_nrReadCheck->isChecked()) access |= BRK_IO_IN;
            if (_nrWriteCheck->isChecked()) access |= BRK_IO_OUT;
            break;
        case BRK_EVENT:
            access = 0;  // as the other surfaces add them
            break;
        default:
            access = BRK_IO_OUT;  // beam, copper, magic: as the other surfaces add them
            break;
    }
    return access;
}

void BreakpointEditor::onAddressChanged(const QString& /*text*/)
{
    validateInput();
}

bool BreakpointEditor::keyAddress(const QString& text, uint16_t& address)
{
    // A keyboard breakpoint's key by name (the core's names), or any key
    if (text.compare("any", Qt::CaseInsensitive) == 0)
    {
        address = BRK_KEY_ANY;
        return true;
    }
    const ZXKeysEnum key = DebugKeyboardManager::ResolveKeyName(text.toStdString());
    if (key == ZXKEY_NONE)
        return false;
    address = static_cast<uint16_t>(key);
    return true;
}

bool BreakpointEditor::validateAddress(const QString& text, uint16_t& address)
{
    if (text.isEmpty())
        return false;
        
    bool ok = false;
    unsigned value = 0;  // parsed wider than the address, so 0x10000 and up fail instead of wrapping
    
    if (text.startsWith("0x", Qt::CaseInsensitive))
    {
        // Hex format with 0x prefix
        value = text.mid(2).toUInt(&ok, 16);
    }
    else if (text.startsWith("$"))
    {
        // Hex format with $ prefix
        value = text.mid(1).toUInt(&ok, 16);
    }
    else if (text.startsWith("#"))
    {
        // Hex format with # prefix
        value = text.mid(1).toUInt(&ok, 16);
    }
    else
    {
        // Decimal format
        value = text.toUInt(&ok, 10);
    }
    
    address = static_cast<uint16_t>(value);
    return ok && value <= 0xFFFF;
}

void BreakpointEditor::onAccept()
{
    if (RemoteControlGuard::Refuse(this))  // an automation session holds the machine
        return;
    // Validate input
    validateInput();
    if (!_okButton->isEnabled())
        return;
        
    const BreakpointTypeEnum type = selectedType();

    // Parse address (the magic opcode is its own address, an event's kind is)
    uint16_t address = 0;
    if (type == BRK_MAGIC)
        address = static_cast<uint16_t>(_magicCombo->currentData().toInt());
    else if (type == BRK_EVENT)
        address = static_cast<uint16_t>(selectedEvent());
    else if (!(type == BRK_KEYBOARD ? keyAddress(_addressEdit->text(), address)
                                    : validateAddress(_addressEdit->text(), address)))
        return;
        
    // The manager of the CPU it watches: a card's events, memory and ports on the card's
    const DebugCpuId cpu = selectedCpu();
    BreakpointManager* bpManager = managerOf(cpu);
    if (!bpManager)
        return;
        
    // Handle "Create New Group..." option
    QString groupName = _groupCombo->currentText();
    if (groupName == "Create New Group...")
    {
        bool ok;
        groupName = QInputDialog::getText(this, "New Group", 
                                         "Enter new group name:", 
                                         QLineEdit::Normal, 
                                         "", &ok);
        if (!ok || groupName.isEmpty())
        {
            groupName = "default";
        }
    }
    
    // Update descriptor
    _descriptor.type = type;
    _descriptor.z80address = address;
    _descriptor.active = _activeCheck->isChecked();
    _descriptor.note = _noteEdit->text().toStdString();
    _descriptor.group = groupName.toStdString();
    const uint8_t access = selectedAccess(type);
    if (type == BRK_MEMORY)
        _descriptor.memoryType = access;
    else if (type == BRK_KEYBOARD)
        _descriptor.keyType = access;
    else
        _descriptor.ioType = access;

    // Everything the manager validates (range, page, mask, doors, value, position, hit policy) goes through one spec;
    // the manager refuses a kind it does not take (keyboard) with the reason
    BreakpointSpec spec;
    spec.type = type;
    spec.access = access;
    spec.address = address;
    spec.note = _descriptor.note;
    spec.group = _descriptor.group;
    spec.stop = !_countOnlyCheck->isChecked();
    if (!spec.stop)
    {
        spec.hitLog = static_cast<uint32_t>(_hitLogSpin->value());
        spec.hitLogKeep = static_cast<BreakpointHitLogKeep>(_hitLogKeepCombo->currentData().toInt());
    }
    if (type != BRK_KEYBOARD)
        spec.condition = _conditionEdit->text().trimmed().toStdString();
    std::string error;
    uint16_t value = 0;
    const bool ranged = type == BRK_MEMORY || type == BRK_NEXTREG || type == BRK_COPPER;
    if (ranged && !_endEdit->text().trimmed().isEmpty())
    {
        if (!validateAddress(_endEdit->text(), value))
        {
            QMessageBox::warning(this, "Error", "The range end is not an address.");
            return;
        }
        spec.hasEnd = true;
        spec.addressEnd = value;
    }
    if (!_pageEdit->text().trimmed().isEmpty() && type == BRK_MEMORY)
    {
        if (!BreakpointManager::ParsePageInto(_pageEdit->text().trimmed().toStdString(), spec, error))
        {
            QMessageBox::warning(this, "Error", QString::fromStdString(error));
            return;
        }
        spec.slotOnly = _slotOnlyCheck->isChecked();
    }
    if (!_maskEdit->text().trimmed().isEmpty() && type == BRK_IO)
    {
        if (!validateAddress(_maskEdit->text(), value))
        {
            QMessageBox::warning(this, "Error", "The mask is not a 16-bit value.");
            return;
        }
        spec.portMask = value;
    }
    if (type == BRK_NEXTREG)
    {
        spec.nrDoors = 0;
        if (_doorNextRegCheck->isChecked()) spec.nrDoors |= BRK_NR_DOOR_NEXTREG;
        if (_doorPortCheck->isChecked()) spec.nrDoors |= BRK_NR_DOOR_PORT;
        if (_doorCopperCheck->isChecked()) spec.nrDoors |= BRK_NR_DOOR_COPPER;
        // A read comes through the port only: the other doors do not apply to it
        if (spec.access == BRK_IO_IN)
            spec.nrDoors = BRK_NR_DOOR_PORT;
        if (!_nrValueEdit->text().trimmed().isEmpty())
        {
            if (!validateAddress(_nrValueEdit->text(), value) || value > 0xFF)
            {
                QMessageBox::warning(this, "Error", "The value is not a byte (0..255).");
                return;
            }
            spec.nrValue = static_cast<uint8_t>(value);
            spec.nrMask = 0xFF;
        }
        if (!_nrValueMaskEdit->text().trimmed().isEmpty())
        {
            if (!validateAddress(_nrValueMaskEdit->text(), value) || value > 0xFF)
            {
                QMessageBox::warning(this, "Error", "The value mask is not a byte (0..255).");
                return;
            }
            spec.nrMask = static_cast<uint8_t>(value);
        }
    }
    if (type == BRK_EVENT)
    {
        if (validateAddress(_eventValueEdit->text().trimmed(), value))
        {
            spec.nrValue = static_cast<uint8_t>(value);
            spec.nrMask = 0xFF;
        }
        if (validateAddress(_eventMaskEdit->text().trimmed(), value))
            spec.nrMask = static_cast<uint8_t>(value);
    }
    if (type == BRK_BEAM && !_hcEdit->text().trimmed().isEmpty())
    {
        if (!validateAddress(_hcEdit->text(), value) || value > BRK_BEAM_MAX_HC)
        {
            QMessageBox::warning(this, "Error", "The pixel clock is 0..511.");
            return;
        }
        spec.beamHc = value;
    }
    if (!BreakpointManager::ParseHitSpec(_hitsEdit->text().trimmed().toStdString(), spec.hitMode, spec.hitTarget, error))
    {
        QMessageBox::warning(this, "Error", QString::fromStdString(error));
        return;
    }

    // An edit replaces the breakpoint (a new id) once the new one is in: a refused edit keeps the old one. The same
    // plain breakpoint comes back with the old id (its note and group updated): nothing to remove then
    const uint16_t newId = bpManager->AddBreakpoint(spec, error);
    if (newId == BRK_INVALID)
    {
        QMessageBox::warning(this, "Error", QString::fromStdString(error));
        return;
    }
    if (_mode != Add && (newId != _breakpointId || cpu != _editCpu))
        if (BreakpointManager* old = managerOf(_editCpu))
            old->RemoveBreakpointByID(_breakpointId);
    if (!_descriptor.active)
        bpManager->DeactivateBreakpoint(newId);
    else
        bpManager->ActivateBreakpoint(newId);
    accept();
}

BreakpointDescriptor BreakpointEditor::getBreakpointDescriptor() const
{
    return _descriptor;
}

#include "moc_breakpointeditor.cpp"
