#include "debugkeyboardmanager.h"
#include "debugger/ttd/timetravelhooks.h"  // ITimeTravelHooks (input journal capture, Phase 2 Item 3)
#include "debugger/ttd/ttdinputjournal.h"
#include "common/stringhelper.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/watch/framewatch.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/keyboard/keyboard.h"

#include <algorithm>
#include <cctype>

/// A key schedule's gate (QueueSchedule): a frame-end condition, or a breakpoint's hits
struct KeyboardGate
{
    std::string text;                         ///< the item as written ("if(W(#8000)==3)", "bp(2)#5")
    std::unique_ptr<framewatch::Probe> probe;  ///< if(COND)
    uint16_t breakpointId = 0;                 ///< bp(ID)#N
    uint32_t hits = 1;
    uint32_t baseHits = 0;                     ///< the breakpoint's hits when the gate began to wait
    bool started = false;
};

/// region <Static Member Initialization>

std::map<std::string, KeyboardSequence> DebugKeyboardManager::_macroLibrary;
bool DebugKeyboardManager::_macrosInitialized = false;

std::map<std::string, ZXKeysEnum> DebugKeyboardManager::_keyNameMap;
bool DebugKeyboardManager::_keyNamesInitialized = false;

/// endregion </Static Member Initialization>


/// region <Constructors / Destructors>

DebugKeyboardManager::DebugKeyboardManager(EmulatorContext* context)
    : _context(context)
{
    if (_context)
    {
        _keyboard = _context->pKeyboard;
    }
    
    // Initialize static maps on first instance
    if (!_macrosInitialized)
    {
        InitializeMacroLibrary();
    }
    
    if (!_keyNamesInitialized)
    {
        InitializeKeyNameMap();
    }
}

DebugKeyboardManager::~DebugKeyboardManager()
{
    // Release any held keys on destruction
    ReleaseAllKeys();
}

/// endregion </Constructors / Destructors>


/// region <Journalled matrix mutation>

/// Live input is refused while the TTD journal owns input: a replay, or the machine
/// re-executing recorded history (TimeTravelController::OwnsInput)
bool DebugKeyboardManager::IsInputOwnedByJournal() const
{
    // An RZX playback owns input as well (its recording answers every IN)
    if (_context && _context->rzxPlayer)
        return true;
    return _context && _context->pTimeTravelHooks && _context->pTimeTravelHooks->OwnsInput();
}

/// The one place every automation path changes the matrix. With TTD present the change
/// goes through TimeTravelController::SubmitLiveInput: refused while the journal owns input,
/// applied on the machine's thread at an instruction boundary and journalled there while
/// recording. Timed operations (tap, combo, type, sequences) used to call Keyboard
/// directly and were missing from the journal.
bool DebugKeyboardManager::ApplyPcKey(PcKey key, bool pressed)
{
    if (key == PcKey::None || !_keyboard || !_keyboard->WantsPcKey(key))
        return false;

    if (_context && _context->pTimeTravelHooks)
    {
        ttd::TTDInputEvent ev;
        ev.kind = ttd::TTDInputKind::PcKey;
        ev.key = static_cast<uint8_t>(key);
        ev.pressed = pressed;
        return _context->pTimeTravelHooks->SubmitLiveInput(ev);
    }

    _keyboard->ApplyPcKey(key, pressed);
    return true;
}

bool DebugKeyboardManager::ApplyKey(ZXKeysEnum key, bool pressed, bool derivePcKeys)
{
    if (key == ZXKEY_NONE || !_keyboard)
        return false;

    // The PS/2 controller hears the PC keys the ZX key stands for (the ZX key as
    // given, before it is decomposed into matrix keys: Up is E0 75, not Shift + 7),
    // when the host keyboard's route includes it
    if (derivePcKeys && _keyboard->RoutesToPs2())
    {
        // The controller's own reverse map (Profi PROFI-XT: Caps Shift is Ctrl, Symbol Shift is Shift)
        const std::vector<PcKey> pcKeys = _keyboard->GetPs2Sink()->PcKeysForZxKey(key);
        if (pressed)
        {
            for (PcKey pc : pcKeys)
                SchedulePcKey(pc, true);
        }
        else
        {
            for (auto it = pcKeys.rbegin(); it != pcKeys.rend(); ++it)
                SchedulePcKey(*it, false);
        }
    }

    // The matrix side follows the route too (a release always gets through)
    if (pressed && !_keyboard->RoutesToMatrix())
        return true;

    if (!pressed)
    {
        const ZXKeysEnum matrixKey = _keyboard->GetMatrixKey(key);
        if (matrixKey != ZXKEY_NONE && matrixKey != ZXKEY_CAPS_SHIFT && matrixKey != ZXKEY_SYM_SHIFT)
            _lastReleaseFrame[matrixKey] = _frameIndex;
    }

    if (_context && _context->pTimeTravelHooks)
    {
        ttd::TTDInputEvent ev;
        ev.kind = ttd::TTDInputKind::Key;
        ev.key = static_cast<uint8_t>(key);
        ev.pressed = pressed;
        return _context->pTimeTravelHooks->SubmitLiveInput(ev);
    }

    if (pressed)
        _keyboard->PressKey(key);
    else
        _keyboard->ReleaseKey(key);
    return true;
}

/// endregion </Journalled matrix mutation>

/// region <Single Key Operations>

void DebugKeyboardManager::PressKey(ZXKeysEnum key)
{
    if (key == ZXKEY_NONE)
        return;

    // TTD input ownership (parent TDD §8.2 + Appendix C) and journal capture
    // (Phase 2 Item 3) both live in ApplyKey. Live input must not mutate the
    // matrix while the journal drives it.
    if (IsInputOwnedByJournal())
        return;

    // Track in our direct press set
    _directPressedKeys.insert(key);

    ApplyKey(key, /*pressed=*/true);
}

void DebugKeyboardManager::PressKey(const std::string& keyName)
{
    const ZXKeysEnum key = ResolveKeyName(keyName);
    const PcKey pcKey = key == ZXKEY_NONE ? pckey::FromName(keyName) : PcKey::None;
    if (pcKey != PcKey::None)
    {
        // A PC key with no ZX name (F1, Home, ...): only the PS/2 controller hears it
        if (IsInputOwnedByJournal())
            return;
        _directPressedPcKeys.insert(pcKey);
        ApplyPcKey(pcKey, /*pressed=*/true);
        return;
    }
    PressKey(key);
}

void DebugKeyboardManager::ReleaseKey(ZXKeysEnum key)
{
    if (key == ZXKEY_NONE)
        return;

    // TTD input ownership + journal capture: see ApplyKey
    if (IsInputOwnedByJournal())
        return;

    // Remove from our direct press set
    _directPressedKeys.erase(key);

    ApplyKey(key, /*pressed=*/false);
}

void DebugKeyboardManager::ReleaseKey(const std::string& keyName)
{
    const ZXKeysEnum key = ResolveKeyName(keyName);
    const PcKey pcKey = key == ZXKEY_NONE ? pckey::FromName(keyName) : PcKey::None;
    if (pcKey != PcKey::None)
    {
        if (IsInputOwnedByJournal())
            return;
        _directPressedPcKeys.erase(pcKey);
        ApplyPcKey(pcKey, /*pressed=*/false);
        return;
    }
    ReleaseKey(key);
}

void DebugKeyboardManager::TapKey(ZXKeysEnum key, uint16_t holdFrames)
{
    if (key == ZXKEY_NONE)
        return;
    
    // Queue as a sequence with TAP action
    KeyboardSequence seq;
    seq.name = "tap_single";
    seq.events.push_back({KeyboardSequenceEvent::Action::TAP, std::vector<ZXKeysEnum>{key}, holdFrames});
    
    QueueSequence(seq);
}

void DebugKeyboardManager::TapKey(const std::string& keyName, uint16_t holdFrames)
{
    const ZXKeysEnum key = ResolveKeyName(keyName);
    const PcKey pcKey = key == ZXKEY_NONE ? pckey::FromName(keyName) : PcKey::None;
    if (pcKey != PcKey::None)
    {
        KeyboardSequence seq;
        seq.name = "tap_single";
        KeyboardSequenceEvent event(KeyboardSequenceEvent::Action::TAP, std::vector<ZXKeysEnum>{}, holdFrames);
        event.pcKeys = {pcKey};
        seq.events.push_back(event);
        QueueSequence(seq);
        return;
    }
    TapKey(key, holdFrames);
}

bool DebugKeyboardManager::ReleaseAllKeys()
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);

    // A queued sequence (a key schedule, typed text) goes too: it would press its keys again in the next run
    const bool dropped = !_eventQueue.empty() || _frameCountdown > 0 || !_pcSchedule.empty();
    while (!_eventQueue.empty())
        _eventQueue.pop();
    _frameCountdown = 0;
    _gate.reset();
    _currentSequenceName.reset();
    ReleaseAllKeysKeepingSequence();
    return dropped;
}

void DebugKeyboardManager::ReleaseAllKeysKeepingSequence()
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);
    _sequenceHeldKeys.clear();  // the matrix reset below lets them go
    _sequenceHeldPcKeys.clear();

    // Clear direct pressed keys (the reset below releases them on the PS/2 side too)
    _pcSchedule.clear();
    _directPressedKeys.clear();
    _directPressedPcKeys.clear();
    
    // Release tap-held keys
    for (ZXKeysEnum key : _tapHeldKeys)
    {
        ApplyKey(key, /*pressed=*/false, _tapDerivesPcKeys);
    }
    _tapHeldKeys.clear();
    for (auto it = _tapHeldPcKeys.rbegin(); it != _tapHeldPcKeys.rend(); ++it)
        ApplyPcKey(*it, /*pressed=*/false);
    _tapHeldPcKeys.clear();
    _inTapHoldPhase = false;
    
    // Whole-matrix reset (also clears host press counters), journalled as one event so a
    // replay reaches the same all-released matrix
    if (_keyboard)
    {
        if (_context && _context->pTimeTravelHooks)
        {
            ttd::TTDInputEvent ev;
            ev.kind = ttd::TTDInputKind::KeyboardReset;
            _context->pTimeTravelHooks->SubmitLiveInput(ev);
        }
        else
        {
            _keyboard->Reset();
            _keyboard->ReleaseAllPcKeys();
        }
    }
}

DebugKeyboardManager::SetHeldKeysStatus DebugKeyboardManager::SetHeldKeys(const std::vector<std::string>& keyNames,
                                                                          std::string& error,
                                                                          std::vector<std::string>* heldNames)
{
    // Every name is checked before anything changes
    std::vector<std::string> names;
    for (const std::string& item : keyNames)
    {
        if (!ParseKeyChord(item, names, error))
            return SetHeldKeysStatus::UnknownKey;
    }
    if (IsInputOwnedByJournal())
    {
        error = "Live key input is refused while a recording is replayed (TTD history or RZX playback)";
        return SetHeldKeysStatus::InputOwned;
    }

    // The wanted keys in the order given, without repeats: ZX keys and PC-only keys ("f1") apart
    std::vector<ZXKeysEnum> wantedKeys;
    std::vector<PcKey> wantedPcKeys;
    std::vector<std::string> wantedNames;
    for (const std::string& name : names)
    {
        const ZXKeysEnum key = ResolveKeyName(name);
        const PcKey pcKey = key == ZXKEY_NONE ? pckey::FromName(name) : PcKey::None;
        const bool repeated = key != ZXKEY_NONE
                                  ? std::find(wantedKeys.begin(), wantedKeys.end(), key) != wantedKeys.end()
                                  : std::find(wantedPcKeys.begin(), wantedPcKeys.end(), pcKey) != wantedPcKeys.end();
        if (repeated)
            continue;
        if (key != ZXKEY_NONE)
            wantedKeys.push_back(key);
        else
            wantedPcKeys.push_back(pcKey);
        wantedNames.push_back(name);
    }

    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);

    // A pending sequence would press keys of its own after this call. Dropping it releases the keys of its
    // tap in progress: such a key counts as released below, also when it was held by a press as well
    std::set<ZXKeysEnum> tapReleasedKeys(_tapHeldKeys.begin(), _tapHeldKeys.end());
    std::set<PcKey> tapReleasedPcKeys(_tapHeldPcKeys.begin(), _tapHeldPcKeys.end());
    for (const auto& held : _sequenceHeldKeys)  // a schedule's held keys go up with it too
        tapReleasedKeys.insert(held.first);
    tapReleasedPcKeys.insert(_sequenceHeldPcKeys.begin(), _sequenceHeldPcKeys.end());
    AbortSequence();

    const auto isWanted = [&wantedKeys](ZXKeysEnum key) {
        return std::find(wantedKeys.begin(), wantedKeys.end(), key) != wantedKeys.end();
    };
    const auto isShift = [](ZXKeysEnum key) { return key == ZXKEY_CAPS_SHIFT || key == ZXKEY_SYM_SHIFT; };

    // Release what is held and not wanted: PC keys first, then the matrix keys with the shifts last
    const std::set<PcKey> heldPcKeys = _directPressedPcKeys;
    for (PcKey pcKey : heldPcKeys)
    {
        if (std::find(wantedPcKeys.begin(), wantedPcKeys.end(), pcKey) != wantedPcKeys.end())
            continue;
        _directPressedPcKeys.erase(pcKey);
        ApplyPcKey(pcKey, /*pressed=*/false);
    }
    const std::set<ZXKeysEnum> heldKeys = _directPressedKeys;
    bool releasedMatrixKey = !tapReleasedKeys.empty();
    for (const bool shifts : {false, true})
    {
        for (ZXKeysEnum key : heldKeys)
        {
            if (isShift(key) != shifts || isWanted(key))
                continue;
            _directPressedKeys.erase(key);
            ApplyKey(key, /*pressed=*/false);
            releasedMatrixKey = true;
        }
    }

    // Press what is wanted and not held yet. A key that stays held is closed again on the matrix alone when
    // something was released: the matrix keeps no press counts, so the release of an extended key ("left" is
    // Caps Shift + 5) opens a shift that a wanted key still needs
    for (ZXKeysEnum key : wantedKeys)
    {
        if (_directPressedKeys.count(key) > 0 && tapReleasedKeys.count(key) == 0)
        {
            if (releasedMatrixKey)
                ApplyKey(key, /*pressed=*/true, /*derivePcKeys=*/false);
            continue;
        }
        _directPressedKeys.insert(key);
        ApplyKey(key, /*pressed=*/true);
    }
    for (PcKey pcKey : wantedPcKeys)
    {
        if (_directPressedPcKeys.count(pcKey) > 0 && tapReleasedPcKeys.count(pcKey) == 0)
            continue;
        _directPressedPcKeys.insert(pcKey);
        ApplyPcKey(pcKey, /*pressed=*/true);
    }

    if (heldNames)
        *heldNames = wantedNames;
    return SetHeldKeysStatus::Ok;
}

/// endregion </Single Key Operations>


/// region <Modifier + Key Combo Operations>

void DebugKeyboardManager::PressCombo(const std::vector<ZXKeysEnum>& keys)
{
    if (!_keyboard)
        return;

    // Held like the keys of PressKey: the status and SetHeldKeys see them
    const bool track = !IsInputOwnedByJournal();
    for (ZXKeysEnum key : keys)
    {
        if (track && key != ZXKEY_NONE)
            _directPressedKeys.insert(key);
        ApplyKey(key, /*pressed=*/true);
    }
}

void DebugKeyboardManager::PressCombo(const std::vector<std::string>& keyNames)
{
    // Split by name: a name that is not a ZX key (e.g. "f12", "rshift" - no ZX
    // Spectrum matrix equivalent at all) falls back to a pure PC key, exactly
    // like the single-key PressKey(string) overload already does. Without
    // this split, a PC-only name resolved to ZXKEY_NONE and ApplyKey silently
    // dropped it - a combo like {"rshift", "f12"} (TS-Conf's BIOS Setup entry)
    // pressed nothing at all.
    std::vector<ZXKeysEnum> keys;
    std::vector<PcKey> pcKeys;
    keys.reserve(keyNames.size());
    for (const auto& name : keyNames)
    {
        const ZXKeysEnum key = ResolveKeyName(name);
        if (key != ZXKEY_NONE)
        {
            keys.push_back(key);
            continue;
        }
        const PcKey pcKey = pckey::FromName(name);
        if (pcKey != PcKey::None)
            pcKeys.push_back(pcKey);
    }
    PressCombo(keys);
    const bool track = !IsInputOwnedByJournal();
    for (PcKey pcKey : pcKeys)
    {
        if (track)
            _directPressedPcKeys.insert(pcKey);
        ApplyPcKey(pcKey, /*pressed=*/true);
    }
}

void DebugKeyboardManager::ReleaseCombo(const std::vector<ZXKeysEnum>& keys)
{
    if (!_keyboard)
        return;
    
    // Release in reverse order (modifier last)
    const bool track = !IsInputOwnedByJournal();
    for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    {
        if (track)
            _directPressedKeys.erase(*it);
        ApplyKey(*it, /*pressed=*/false);
    }
}

void DebugKeyboardManager::ReleaseCombo(const std::vector<std::string>& keyNames)
{
    // Same ZX/PC split as PressCombo(vector<string>); PC keys release first,
    // in reverse name order, mirroring "modifier last" for the ZX half below
    std::vector<ZXKeysEnum> keys;
    std::vector<PcKey> pcKeys;
    keys.reserve(keyNames.size());
    for (const auto& name : keyNames)
    {
        const ZXKeysEnum key = ResolveKeyName(name);
        if (key != ZXKEY_NONE)
        {
            keys.push_back(key);
            continue;
        }
        const PcKey pcKey = pckey::FromName(name);
        if (pcKey != PcKey::None)
            pcKeys.push_back(pcKey);
    }
    const bool track = !IsInputOwnedByJournal();
    for (auto it = pcKeys.rbegin(); it != pcKeys.rend(); ++it)
    {
        if (track)
            _directPressedPcKeys.erase(*it);
        ApplyPcKey(*it, /*pressed=*/false);
    }
    ReleaseCombo(keys);
}

void DebugKeyboardManager::TapKeyRepeated(const std::string& keyName, uint16_t holdFrames, uint16_t count, uint16_t gapFrames)
{
    count = std::min(count, MAX_TAP_COUNT);
    for (uint16_t i = 0; i < count; i++)
    {
        if (i > 0 && gapFrames > 0)
            QueueSequence(KeyboardSequence("tap_gap", {KeyboardSequenceEvent(KeyboardSequenceEvent::Action::WAIT, std::vector<ZXKeysEnum>{}, gapFrames)}));
        TapKey(keyName, holdFrames);
    }
}

void DebugKeyboardManager::TapComboRepeated(const std::vector<std::string>& keyNames, uint16_t holdFrames, uint16_t count,
                                            uint16_t gapFrames)
{
    count = std::min(count, MAX_TAP_COUNT);
    for (uint16_t i = 0; i < count; i++)
    {
        if (i > 0 && gapFrames > 0)
            QueueSequence(KeyboardSequence("tap_gap", {KeyboardSequenceEvent(KeyboardSequenceEvent::Action::WAIT, std::vector<ZXKeysEnum>{}, gapFrames)}));
        TapCombo(keyNames, holdFrames);
    }
}

std::string DebugKeyboardManager::QueueSchedule(const std::vector<std::string>& items)
{
    using Action = KeyboardSequenceEvent::Action;

    // Split at commas and blanks outside parentheses: "10:p*20, 40:o" and {"10:p*20", "40:o"} are the same schedule,
    // "if(PW(5, #100) == 3)" one item, also when a command line split it into several words
    std::string all;
    for (const std::string& item : items)
        all += item + " ";
    std::vector<std::string> entries;
    std::string current;
    int depth = 0;
    for (const char c : all)
    {
        if (depth == 0 && (c == ',' || c == ' ' || c == '\t' || c == ';'))
        {
            if (!current.empty())
                entries.push_back(current);
            current.clear();
            continue;
        }
        depth += c == '(' ? 1 : c == ')' && depth > 0 ? -1 : 0;
        current += c;
    }
    if (depth != 0)
        return "'" + std::string(StringHelper::Trim(current)) + "': a parenthesis is not closed";
    if (entries.empty())
        return "an empty schedule: give items like \"10:p*20\" (press p after 10 frames, hold it 20)";
    if (entries.size() > MAX_SCHEDULE_ITEMS)
        return "at most " + std::to_string(MAX_SCHEDULE_ITEMS) + " items, not " + std::to_string(entries.size());

    const auto number = [](const std::string& text, uint32_t& value) {
        if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos)
            return false;
        value = static_cast<uint32_t>(std::stoul(text));
        return true;
    };

    // Each key's press and release on the frame axis of its segment (the schedule's start, or the gate before it)
    struct Change
    {
        uint32_t frame;
        bool press;
        ZXKeysEnum key;
    };
    struct Segment
    {
        std::shared_ptr<KeyboardGate> gate;  ///< null: the schedule's start
        std::vector<Change> changes;
        std::map<ZXKeysEnum, std::vector<std::pair<uint32_t, uint32_t>>> held;  // per key: [press, release) windows
    };
    std::vector<Segment> segments(1);
    for (const std::string& entry : entries)
    {
        const std::string lower = StringHelper::ToLower(entry);
        if (lower.rfind("if(", 0) == 0 || lower.rfind("bp(", 0) == 0)
        {
            if (segments.size() > MAX_SCHEDULE_GATES)
                return "at most " + std::to_string(MAX_SCHEDULE_GATES) + " gates (if(...) / bp(...)) in a schedule";
            std::string error;
            std::shared_ptr<KeyboardGate> gate = MakeGate(entry, error);
            if (!gate)
                return "'" + entry + "': " + error;
            segments.push_back(Segment{std::move(gate), {}, {}});
            continue;
        }

        const size_t colon = entry.find(':');
        const size_t star = entry.find('*');
        const std::string usage = "'" + entry + "': write F:KEY[+KEY][*H], e.g. 10:p*20 (after 10 frames, held 20), or a "
                                  "gate if(COND) / bp(ID)#N";
        if (colon == std::string::npos || (star != std::string::npos && star < colon))
            return usage;
        uint32_t start = 0;
        uint32_t hold = DEFAULT_HOLD_FRAMES;
        if (!number(entry.substr(0, colon), start))
            return usage;
        const std::string keyText = entry.substr(colon + 1, star == std::string::npos ? std::string::npos : star - colon - 1);
        if (star != std::string::npos && (!number(entry.substr(star + 1), hold) || hold == 0))
            return "'" + entry + "': the hold after * is a frame count, 1 or more";
        if (static_cast<uint64_t>(start) + hold > MAX_SCHEDULE_FRAMES)
            return "'" + entry + "': the schedule reaches at most frame " + std::to_string(MAX_SCHEDULE_FRAMES);

        std::vector<ZXKeysEnum> keys;
        size_t from = 0;
        while (from <= keyText.size())
        {
            const size_t plus = keyText.find('+', from);
            const std::string name = keyText.substr(from, plus == std::string::npos ? std::string::npos : plus - from);
            const ZXKeysEnum key = ResolveKeyName(name);
            if (key == ZXKEY_NONE)
                return "'" + entry + "': no ZX key named '" + name + "' (keyboard keys lists them)";
            keys.push_back(key);
            if (plus == std::string::npos)
                break;
            from = plus + 1;
        }
        Segment& segment = segments.back();
        for (ZXKeysEnum key : keys)
        {
            for (const auto& [pressAt, releaseAt] : segment.held[key])
            {
                if (start < releaseAt && pressAt < start + hold)
                    return "'" + entry + "': that key is already held then (frames " + std::to_string(pressAt) + ".." +
                           std::to_string(releaseAt) + ")";
            }
            segment.held[key].emplace_back(start, start + hold);
            segment.changes.push_back({start, true, key});
            segment.changes.push_back({start + hold, false, key});
        }
    }
    // The schedule's start may have no keys (it begins with a gate); a gate must be followed by some
    if (segments.front().changes.empty())
        segments.erase(segments.begin());
    for (const Segment& segment : segments)
    {
        if (segment.changes.empty())
            return "'" + segment.gate->text + "': no keys after the gate";
    }

    KeyboardSequence sequence;
    sequence.name = "schedule";
    const auto wait = [&sequence](uint32_t frames) {
        while (frames > 0)
        {
            const uint16_t chunk = static_cast<uint16_t>(std::min<uint32_t>(frames, UINT16_MAX));
            sequence.events.emplace_back(Action::WAIT, std::vector<ZXKeysEnum>{}, chunk);
            frames -= chunk;
        }
    };
    for (Segment& segment : segments)
    {
        if (segment.gate)
        {
            KeyboardSequenceEvent gate(Action::WAIT_UNTIL, std::vector<ZXKeysEnum>{}, 0);
            gate.gate = segment.gate;
            sequence.events.push_back(std::move(gate));
        }
        // In frame order, releases of a frame before its presses; each group of one frame is one event that waits
        // the frames up to the next group (a sequence event with 0 frames would never be followed)
        std::vector<Change>& changes = segment.changes;
        std::stable_sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) {
            return a.frame != b.frame ? a.frame < b.frame : (!a.press && b.press);
        });
        wait(changes.front().frame);
        for (size_t i = 0; i < changes.size();)
        {
            const uint32_t frame = changes[i].frame;
            std::vector<ZXKeysEnum> released;
            std::vector<ZXKeysEnum> pressed;
            for (; i < changes.size() && changes[i].frame == frame; i++)
                (changes[i].press ? pressed : released).push_back(changes[i].key);
            const uint32_t next = i < changes.size() ? changes[i].frame : frame + 1;
            // The group's events: a release and a press in the same frame are one frame apart (the press after it)
            const uint32_t gap = next - frame;
            if (!released.empty())
            {
                const uint32_t after = pressed.empty() ? gap : 1;
                sequence.events.emplace_back(Action::COMBO_RELEASE, released,
                                             static_cast<uint16_t>(std::min<uint32_t>(after, UINT16_MAX)));
                if (pressed.empty())
                    wait(after > UINT16_MAX ? after - UINT16_MAX : 0);
            }
            if (!pressed.empty())
            {
                const uint32_t after = released.empty() ? gap : (gap > 1 ? gap - 1 : 1);
                sequence.events.emplace_back(Action::COMBO_PRESS, pressed,
                                             static_cast<uint16_t>(std::min<uint32_t>(after, UINT16_MAX)));
                wait(after > UINT16_MAX ? after - UINT16_MAX : 0);
            }
        }
    }
    QueueSequence(sequence);
    return {};
}

std::shared_ptr<KeyboardGate> DebugKeyboardManager::MakeGate(const std::string& entry, std::string& error) const
{
    auto gate = std::make_shared<KeyboardGate>();
    gate->text = entry;
    const size_t close = entry.rfind(')');
    const std::string inside = close == std::string::npos ? std::string() : entry.substr(3, close - 3);
    const std::string tail = close == std::string::npos ? std::string() : entry.substr(close + 1);
    if (StringHelper::ToLower(entry.substr(0, 3)) == "if(")
    {
        if (inside.empty() || !tail.empty())
        {
            error = "write if(COND), e.g. if(PW(5,#100)==3)";
            return nullptr;
        }
        framewatch::Spec spec;
        spec.condition = inside;
        gate->probe = framewatch::Probe::Create(_context, spec, /*dryRun=*/false, error);
        if (!gate->probe)
            return nullptr;
        return gate;
    }
    // bp(ID)[#N]
    const auto number = [](const std::string& text, uint32_t& value) {
        if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos)
            return false;
        value = static_cast<uint32_t>(std::stoul(text));
        return true;
    };
    uint32_t id = 0;
    uint32_t hits = 1;
    if (!number(inside, id) || id == 0 || id >= BRK_INVALID ||
        !(tail.empty() || (tail[0] == '#' && number(tail.substr(1), hits) && hits > 0)))
    {
        error = "write bp(ID) or bp(ID)#N: N more hits of breakpoint ID (a counting one: bp ADDR --count)";
        return nullptr;
    }
    BreakpointManager* breakpoints = _context && _context->pDebugManager ? _context->pDebugManager->GetBreakpointsManager() : nullptr;
    if (!breakpoints || !breakpoints->GetBreakpointById(static_cast<uint16_t>(id)))
    {
        error = "no breakpoint " + std::to_string(id) + " (set one first, e.g. bp 0x8000 --count)";
        return nullptr;
    }
    gate->breakpointId = static_cast<uint16_t>(id);
    gate->hits = hits;
    return gate;
}

bool DebugKeyboardManager::GateOpen()
{
    KeyboardGate& gate = *_gate;
    if (gate.probe)
    {
        framewatch::Hit hit;
        if (gate.probe->Check(hit))
            return true;
        if (gate.probe->Failed())
        {
            LOGWARNING("Key schedule: the gate '%s' failed (%s): the rest of the schedule is dropped", gate.text.c_str(),
                       gate.probe->Failure().c_str());
            _gate.reset();
            AbortSequence();
        }
        return false;
    }
    BreakpointManager* breakpoints = _context && _context->pDebugManager ? _context->pDebugManager->GetBreakpointsManager() : nullptr;
    const BreakpointSnapshot bp = breakpoints ? breakpoints->GetBreakpointById(gate.breakpointId) : nullptr;
    if (!bp)
    {
        LOGWARNING("Key schedule: breakpoint %u of the gate '%s' is gone: the rest of the schedule is dropped",
                   gate.breakpointId, gate.text.c_str());
        _gate.reset();
        AbortSequence();
        return false;
    }
    if (!gate.started)
    {
        gate.started = true;
        gate.baseHits = bp->hitCount;
    }
    const uint32_t hitsNow = bp->hitCount;
    return hitsNow - gate.baseHits >= gate.hits;
}

void DebugKeyboardManager::TapCombo(const std::vector<ZXKeysEnum>& keys, uint16_t holdFrames)
{
    if (keys.empty())
        return;
    
    KeyboardSequence seq;
    seq.name = "tap_combo";
    seq.events.push_back({KeyboardSequenceEvent::Action::COMBO_TAP, keys, holdFrames});
    
    QueueSequence(seq);
}

void DebugKeyboardManager::TapCombo(const std::vector<std::string>& keyNames, uint16_t holdFrames)
{
    // Same ZX/PC split as PressCombo(vector<string>). A combo made entirely of
    // PC-only names (e.g. {"rshift", "f12"} - TS-Conf's BIOS Setup entry) still
    // queues a single COMBO_TAP event with an empty ZX key list and a
    // populated pcKeys list; ExecuteEvent/OnFrame already presses, holds and
    // releases pcKeys exactly like the ZX half (see pressPcKeys() and the
    // reverse-order release in OnFrame)
    std::vector<ZXKeysEnum> keys;
    std::vector<PcKey> pcKeys;
    keys.reserve(keyNames.size());
    for (const auto& name : keyNames)
    {
        const ZXKeysEnum key = ResolveKeyName(name);
        if (key != ZXKEY_NONE)
        {
            keys.push_back(key);
            continue;
        }
        const PcKey pcKey = pckey::FromName(name);
        if (pcKey != PcKey::None)
            pcKeys.push_back(pcKey);
    }

    if (keys.empty() && pcKeys.empty())
        return;

    KeyboardSequence seq;
    seq.name = "tap_combo";
    KeyboardSequenceEvent event(KeyboardSequenceEvent::Action::COMBO_TAP, keys, holdFrames);
    event.pcKeys = std::move(pcKeys);
    seq.events.push_back(std::move(event));

    QueueSequence(seq);
}

/// endregion </Modifier + Key Combo Operations>


/// region <Sequence Operations>

void DebugKeyboardManager::ExecuteSequence(const KeyboardSequence& sequence)
{
    // Appends like QueueSequence: dropping pending input here made a `type`
    // silently cancel a `tap` sent just before it
    QueueSequence(sequence);
}

bool DebugKeyboardManager::ExecuteNamedSequence(const std::string& name)
{
    auto it = _macroLibrary.find(name);
    if (it != _macroLibrary.end())
    {
        ExecuteSequence(it->second);
        return true;
    }
    return false;
}

void DebugKeyboardManager::QueueSequence(const KeyboardSequence& sequence)
{
    // Automation thread queues, the emulator thread consumes in OnFrame
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);

    // Add events to existing queue
    if (!_currentSequenceName.has_value())
    {
        _currentSequenceName = sequence.name;
    }
    
    for (const auto& event : sequence.events)
    {
        _eventQueue.push(event);
    }
    
    // Start processing if not already running
    if (_frameCountdown == 0 && !_inTapHoldPhase && !_eventQueue.empty())
    {
        ProcessNextEvent();
    }
}

bool DebugKeyboardManager::IsSequenceRunning() const
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);
    return !_eventQueue.empty() || _inTapHoldPhase || _frameCountdown > 0 || !_pcSchedule.empty();
}

bool DebugKeyboardManager::AbortSequence()
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);
    const bool pending = !_eventQueue.empty() || _inTapHoldPhase || _frameCountdown > 0 || !_pcSchedule.empty() ||
                         !_sequenceHeldKeys.empty();

    // The keys a sequence pressed and had not released yet (a schedule cut mid-hold) go up, in reverse
    for (auto it = _sequenceHeldKeys.rbegin(); it != _sequenceHeldKeys.rend(); ++it)
        ApplyKey(it->first, /*pressed=*/false, it->second);
    _sequenceHeldKeys.clear();
    for (auto it = _sequenceHeldPcKeys.rbegin(); it != _sequenceHeldPcKeys.rend(); ++it)
        ApplyPcKey(*it, /*pressed=*/false);
    _sequenceHeldPcKeys.clear();

    // Clear queue
    while (!_eventQueue.empty())
    {
        _eventQueue.pop();
    }
    _pcSchedule.clear();
    
    // Release any held keys
    for (ZXKeysEnum key : _tapHeldKeys)
    {
        ApplyKey(key, /*pressed=*/false, _tapDerivesPcKeys);
    }
    _tapHeldKeys.clear();
    for (auto it = _tapHeldPcKeys.rbegin(); it != _tapHeldPcKeys.rend(); ++it)
        ApplyPcKey(*it, /*pressed=*/false);
    _tapHeldPcKeys.clear();
    
    _frameCountdown = 0;
    _gate.reset();
    _inTapHoldPhase = false;
    _currentSequenceName.reset();
    return pending;
}

std::string DebugKeyboardManager::GetCurrentSequenceName() const
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);
    return _currentSequenceName.value_or("");
}

/// endregion </Sequence Operations>


/// region <High-Level Helpers>

void DebugKeyboardManager::EnterExtendedMode()
{
    ExecuteNamedSequence("e_mode");
}

void DebugKeyboardManager::EnterGraphicsMode()
{
    ExecuteNamedSequence("g_mode");
}

bool DebugKeyboardManager::TypeTRDOSKeyword(const std::string& keyword)
{
    // Convert to uppercase
    std::string upper = keyword;
    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
    
    ZXKeysEnum keywordKey = GetTRDOSKeywordKey(upper);
    if (keywordKey == ZXKEY_NONE)
    {
        return false;
    }
    
    // Build sequence: E-mode + keyword key
    KeyboardSequence seq;
    seq.name = "trdos_" + keyword;
    seq.events = {
        // Enter E-mode: CAPS+SYMBOL
        {KeyboardSequenceEvent::Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_SYM_SHIFT}, DEFAULT_HOLD_FRAMES},
        {KeyboardSequenceEvent::Action::WAIT, {}, DEFAULT_WAIT_FRAMES},
        // Press keyword key
        {KeyboardSequenceEvent::Action::TAP, std::vector<ZXKeysEnum>{keywordKey}, DEFAULT_HOLD_FRAMES}
    };
    
    ExecuteSequence(seq);
    return true;
}

void DebugKeyboardManager::TypeTRDOSCommand(const std::string& keyword, const std::string& argument)
{
    KeyboardSequence seq;
    seq.name = "trdos_command";
    
    // 1. Enter E-mode and type keyword
    ZXKeysEnum keywordKey = GetTRDOSKeywordKey(keyword);
    if (keywordKey != ZXKEY_NONE)
    {
        // E-mode entry
        seq.events.push_back({KeyboardSequenceEvent::Action::COMBO_TAP, 
                              {ZXKEY_CAPS_SHIFT, ZXKEY_SYM_SHIFT}, DEFAULT_HOLD_FRAMES});
        seq.events.push_back({KeyboardSequenceEvent::Action::WAIT, {}, DEFAULT_WAIT_FRAMES});
        
        // Keyword key
        seq.events.push_back({KeyboardSequenceEvent::Action::TAP, std::vector<ZXKeysEnum>{keywordKey}, DEFAULT_HOLD_FRAMES});
        seq.events.push_back({KeyboardSequenceEvent::Action::WAIT, {}, DEFAULT_WAIT_FRAMES});
    }
    
    // 2. Opening quote: SYMBOL+P
    seq.events.push_back({KeyboardSequenceEvent::Action::COMBO_TAP, 
                          {ZXKEY_SYM_SHIFT, ZXKEY_P}, DEFAULT_HOLD_FRAMES});
    seq.events.push_back({KeyboardSequenceEvent::Action::WAIT, {}, DEFAULT_WAIT_FRAMES});
    
    // 3. Type argument characters
    for (char c : argument)
    {
        std::vector<ZXKeysEnum> keys = CharToKeys(c);
        if (!keys.empty())
        {
            if (keys.size() == 1)
            {
                seq.events.push_back({KeyboardSequenceEvent::Action::TAP, keys, DEFAULT_HOLD_FRAMES});
            }
            else
            {
                seq.events.push_back({KeyboardSequenceEvent::Action::COMBO_TAP, keys, DEFAULT_HOLD_FRAMES});
            }
        }
    }
    seq.events.push_back({KeyboardSequenceEvent::Action::WAIT, {}, DEFAULT_WAIT_FRAMES});
    
    // 4. Closing quote: SYMBOL+P
    seq.events.push_back({KeyboardSequenceEvent::Action::COMBO_TAP, 
                          {ZXKEY_SYM_SHIFT, ZXKEY_P}, DEFAULT_HOLD_FRAMES});
    
    ExecuteSequence(seq);
}

std::string DebugKeyboardManager::TypeText(const std::string& text, uint16_t charDelayFrames)
{
    KeyboardSequence seq;
    seq.name = "type_text";

    // A PS/2 keyboard (ZX-Evo, ATM Turbo 2+) gets the PC keys that type each character, not
    // the ones behind its ZX key combination ('&' is Symbol Shift + 6 on the ZX,
    // Shift + 7 on a PC). A controller that only translates PC keys into matrix
    // positions (Profi PROFI-XT) gets the ZX combination in PC keys instead: the
    // controller decides (IPs2KeySink::PcKeysForCharacter)
    const bool ps2 = _keyboard && _keyboard->RoutesToPs2();
    std::string untypeable;
    
    for (size_t i = 0; i < text.size(); i++)
    {
        const char c = text[i];

        // "\r\n" is one line end: one ENTER
        if (c == '\n' && i > 0 && text[i - 1] == '\r')
            continue;

        std::vector<ZXKeysEnum> keys = CharToKeys(c);
        std::vector<PcKey> pcKeys = ps2 ? _keyboard->GetPs2Sink()->PcKeysForCharacter(c, keys) : std::vector<PcKey>{};
        if (keys.empty() && pcKeys.empty())
        {
            untypeable.push_back(c);
        }
        else
        {
            const auto action = keys.size() > 1 || pcKeys.size() > 1 ? KeyboardSequenceEvent::Action::COMBO_TAP
                                                                      : KeyboardSequenceEvent::Action::TAP;
            KeyboardSequenceEvent event(action, keys, DEFAULT_HOLD_FRAMES);
            event.pcKeys = std::move(pcKeys);
            seq.events.push_back(event);
            
            if (charDelayFrames > 0)
            {
                seq.events.push_back({KeyboardSequenceEvent::Action::WAIT, {}, charDelayFrames});
            }
        }
    }

    // A text with a character no key types is refused as a whole: the rest typed
    // without it is a different command (a lost ENTER joined two lines)
    if (untypeable.empty())
        ExecuteSequence(seq);

    return untypeable;
}

/// endregion </High-Level Helpers>


/// region <State Queries>

bool DebugKeyboardManager::IsKeyPressed(ZXKeysEnum key) const
{
    // _tapHeldKeys is mutated by OnFrame on the emulator thread
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);

    // Check in directly pressed keys
    if (_directPressedKeys.count(key) > 0)
        return true;
    
    // Check in tap held keys (sequence-based)
    auto it = std::find(_tapHeldKeys.begin(), _tapHeldKeys.end(), key);
    return it != _tapHeldKeys.end();
}

std::vector<ZXKeysEnum> DebugKeyboardManager::GetPressedKeys() const
{
    // _tapHeldKeys is mutated by OnFrame on the emulator thread
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);

    // Combine direct pressed keys and tap held keys
    std::vector<ZXKeysEnum> result;
    result.reserve(_directPressedKeys.size() + _tapHeldKeys.size());
    
    // Add direct pressed keys
    for (ZXKeysEnum key : _directPressedKeys)
    {
        result.push_back(key);
    }
    
    // Add tap held keys (avoid duplicates)
    for (ZXKeysEnum key : _tapHeldKeys)
    {
        if (_directPressedKeys.count(key) == 0)
        {
            result.push_back(key);
        }
    }
    
    return result;
}

std::array<uint8_t, 8> DebugKeyboardManager::GetMatrixState() const
{
    std::array<uint8_t, 8> state = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    
    // TODO: Access keyboard matrix state through _keyboard
    // For now return default (all keys released)
    
    return state;
}

/// endregion </State Queries>


/// region <Key Name Resolution>

bool DebugKeyboardManager::IsKnownKeyName(const std::string& name)
{
    return ResolveKeyName(name) != ZXKEY_NONE || pckey::FromName(name) != PcKey::None;
}

std::vector<std::string> DebugKeyboardManager::SplitKeyChord(const std::string& text)
{
    const auto trim = [](const std::string& part) {
        const size_t first = part.find_first_not_of(" \t");
        if (first == std::string::npos)
            return std::string();
        return part.substr(first, part.find_last_not_of(" \t") - first + 1);
    };

    std::vector<std::string> keys;
    const std::string whole = trim(text);
    if (whole.empty())
        return keys;
    if (IsKnownKeyName(whole))
    {
        keys.push_back(whole);  // a name of its own, the key "+" among them
        return keys;
    }

    size_t pos = 0;
    while (pos < whole.size())
    {
        // A '+' where a name starts is the key itself, not a separator
        size_t stop = whole[pos] == '+' ? pos + 1 : whole.find('+', pos);
        if (stop == std::string::npos)
            stop = whole.size();
        const std::string part = trim(whole.substr(pos, stop - pos));
        if (!part.empty())
            keys.push_back(part);
        pos = stop + 1;  // past the separator
    }
    return keys;
}

bool DebugKeyboardManager::ParseKeyChord(const std::string& text, std::vector<std::string>& keys, std::string& error)
{
    const std::vector<std::string> names = SplitKeyChord(text);
    if (names.empty())
    {
        error = DescribeUnknownKey(text);
        return false;
    }
    for (const std::string& name : names)
    {
        if (!IsKnownKeyName(name))
        {
            error = DescribeUnknownKey(name);
            return false;
        }
    }
    keys.insert(keys.end(), names.begin(), names.end());
    return true;
}

namespace
{
/// Edits (insert, delete, replace) from one name to the other
size_t EditDistance(const std::string& a, const std::string& b)
{
    std::vector<size_t> row(b.size() + 1);
    for (size_t j = 0; j <= b.size(); j++)
        row[j] = j;
    for (size_t i = 1; i <= a.size(); i++)
    {
        size_t diagonal = row[0];
        row[0] = i;
        for (size_t j = 1; j <= b.size(); j++)
        {
            const size_t above = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diagonal = above;
        }
    }
    return row[b.size()];
}
}  // namespace

const std::vector<std::string>& DebugKeyboardManager::ZxKeyNames()
{
    // One name per key (the aliases resolve too: cs, ss, return, ...); a..z and 0..9 are written as ranges
    static const std::vector<std::string> kNames = {
        "caps",  "symbol",   "enter",    "space",     "up",       "down",  "left",  "right",    "delete",
        "break", "edit",     "extend",   "graph",     "capslock", "truevideo", "invvideo", "dot", "comma",
        "plus",  "minus",    "multiply", "divide",    "equal",    "quote", "semicolon", "apostrophe", "colon",
        "question", "less",  "greater",  "underscore"};
    return kNames;
}

std::string DebugKeyboardManager::KnownKeyNamesText()
{
    std::string text = "ZX keys: a..z, 0..9";
    for (const std::string& name : ZxKeyNames())
        text += ", " + name;
    // The PC keys a machine's PS/2 controller gets (ZX-Evo), those a ZX name does not already take; f1..f12 a range
    text += "; PC keys: ";
    bool first = true;
    bool functionKeys = false;
    for (const std::string& name : pckey::AllNames())
    {
        if (ResolveKeyName(name) != ZXKEY_NONE)
            continue;
        const bool function = name.size() >= 2 && name[0] == 'f' && std::isdigit(static_cast<unsigned char>(name[1]));
        if (function && functionKeys)
            continue;
        text += (first ? "" : ", ") + (function ? std::string("f1..f12") : name);
        functionKeys = functionKeys || function;
        first = false;
    }
    for (const std::string& alias : pckey::Aliases())
        text += ", " + alias;
    return text;
}

std::string DebugKeyboardManager::DescribeUnknownKey(const std::string& name)
{
    std::string text = "Unknown key '" + name + "': a key is one name (a, enter, caps); keys held together are joined with '+' (w+o)";
    if (name.find_first_of(" ,") != std::string::npos)
        text += "; a space or a comma does not separate keys";

    // The nearest known name, when it is close (a typo, another emulator's name for the key)
    if (!_keyNamesInitialized)
        InitializeKeyNameMap();
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string nearest;
    size_t best = 3;
    auto consider = [&](const std::string& candidate) {
        if (candidate.size() < 2)
            return;
        const size_t distance = EditDistance(lower, candidate);
        if (distance < best)
        {
            best = distance;
            nearest = candidate;
        }
    };
    for (const auto& [candidate, key] : _keyNameMap)
        consider(candidate);
    for (const std::string& candidate : pckey::AllNames())
        consider(candidate);
    for (const std::string& candidate : pckey::Aliases())
        consider(candidate);
    const bool guessed = !nearest.empty() && lower.size() > best;
    if (guessed)
        text += "; did you mean '" + nearest + "'?";
    text += (guessed ? " " : ". ") + KnownKeyNamesText();
    return text;
}

ZXKeysEnum DebugKeyboardManager::ResolveKeyName(const std::string& name)
{
    if (!_keyNamesInitialized)
    {
        InitializeKeyNameMap();
    }
    
    // Convert to lowercase for lookup
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    
    auto it = _keyNameMap.find(lower);
    if (it != _keyNameMap.end())
    {
        return it->second;
    }
    
    return ZXKEY_NONE;
}

std::string DebugKeyboardManager::GetKeyDisplayName(ZXKeysEnum key)
{
    switch (key)
    {
        case ZXKEY_NONE: return "NONE";
        case ZXKEY_CAPS_SHIFT: return "CAPS";
        case ZXKEY_SYM_SHIFT: return "SYMBOL";
        case ZXKEY_ENTER: return "ENTER";
        case ZXKEY_SPACE: return "SPACE";
        case ZXKEY_0: return "0";
        case ZXKEY_1: return "1";
        case ZXKEY_2: return "2";
        case ZXKEY_3: return "3";
        case ZXKEY_4: return "4";
        case ZXKEY_5: return "5";
        case ZXKEY_6: return "6";
        case ZXKEY_7: return "7";
        case ZXKEY_8: return "8";
        case ZXKEY_9: return "9";
        case ZXKEY_A: return "A";
        case ZXKEY_B: return "B";
        case ZXKEY_C: return "C";
        case ZXKEY_D: return "D";
        case ZXKEY_E: return "E";
        case ZXKEY_F: return "F";
        case ZXKEY_G: return "G";
        case ZXKEY_H: return "H";
        case ZXKEY_I: return "I";
        case ZXKEY_J: return "J";
        case ZXKEY_K: return "K";
        case ZXKEY_L: return "L";
        case ZXKEY_M: return "M";
        case ZXKEY_N: return "N";
        case ZXKEY_O: return "O";
        case ZXKEY_P: return "P";
        case ZXKEY_Q: return "Q";
        case ZXKEY_R: return "R";
        case ZXKEY_S: return "S";
        case ZXKEY_T: return "T";
        case ZXKEY_U: return "U";
        case ZXKEY_V: return "V";
        case ZXKEY_W: return "W";
        case ZXKEY_X: return "X";
        case ZXKEY_Y: return "Y";
        case ZXKEY_Z: return "Z";
        case ZXKEY_EXT_UP: return "UP";
        case ZXKEY_EXT_DOWN: return "DOWN";
        case ZXKEY_EXT_LEFT: return "LEFT";
        case ZXKEY_EXT_RIGHT: return "RIGHT";
        case ZXKEY_EXT_DELETE: return "DELETE";
        case ZXKEY_EXT_BREAK: return "BREAK";
        case ZXKEY_EXT_EDIT: return "EDIT";
        case ZXKEY_EXT_CAPSLOCK: return "CAPSLOCK";
        case ZXKEY_EXT_EXTEND: return "EXTEND";
        case ZXKEY_EXT_GRAPH: return "GRAPH";
        case ZXKEY_EXT_TRUEVIDEO: return "TRUEVIDEO";
        case ZXKEY_EXT_INVVIDEO: return "INVVIDEO";
        case ZXKEY_EXT_SEMICOLON: return "SEMICOLON";
        case ZXKEY_EXT_APOSTROPHE: return "APOSTROPHE";
        case ZXKEY_EXT_COLON: return "COLON";
        case ZXKEY_EXT_QUESTION: return "QUESTION";
        case ZXKEY_EXT_LESS: return "LESS";
        case ZXKEY_EXT_GREATER: return "GREATER";
        case ZXKEY_EXT_UNDERSCORE: return "UNDERSCORE";
        case ZXKEY_BK08_RUS: return "BK08_RUS";
        case ZXKEY_BK08_SHIFT: return "BK08_SHIFT";
        case ZXKEY_BK08_BACKSLASH: return "BK08_BACKSLASH";
        case ZXKEY_BK08_SLASH: return "BK08_SLASH";
        case ZXKEY_BK08_COMMA: return "BK08_COMMA";
        case ZXKEY_BK08_PERIOD: return "BK08_PERIOD";
        case ZXKEY_BK08_TILDE: return "BK08_TILDE";
        case ZXKEY_BK08_TAB: return "BK08_TAB";
        case ZXKEY_BK08_MINUS: return "BK08_MINUS";
        case ZXKEY_BK08_EQUALS: return "BK08_EQUALS";
        case ZXKEY_BK08_LBRACKET: return "BK08_LBRACKET";
        case ZXKEY_BK08_RBRACKET: return "BK08_RBRACKET";
        case ZXKEY_BK08_SEMICOLON: return "BK08_SEMICOLON";
        case ZXKEY_BK08_QUOTE: return "BK08_QUOTE";
        case ZXKEY_BK08_RA: return "BK08_RA";
        case ZXKEY_BK08_CAPS: return "BK08_CAPS";
        default: return "UNKNOWN";
    }
}

std::vector<std::string> DebugKeyboardManager::GetAllKeyNames()
{
    if (!_keyNamesInitialized)
    {
        InitializeKeyNameMap();
    }
    
    std::vector<std::string> names;
    names.reserve(_keyNameMap.size());
    for (const auto& pair : _keyNameMap)
    {
        names.push_back(pair.first);
    }

    // PC-only names (no ZX matrix equivalent at all, e.g. "f12", "rshift",
    // "home") are already fully accepted by PressKey/TapKey/PressCombo/etc.
    // (pckey::FromName fallback) but were missing from this discovery list.
    // A name that collides with a ZX name keeps ZX priority in ResolveKeyName,
    // so it is not duplicated here - only genuinely PC-only names are added
    for (const std::string& pcName : pckey::AllNames())
    {
        if (_keyNameMap.find(pcName) == _keyNameMap.end())
            names.push_back(pcName);
    }

    std::sort(names.begin(), names.end());
    return names;
}

/// endregion </Key Name Resolution>


/// region <Frame Processing>

void DebugKeyboardManager::OnFrame()
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);

    _frameIndex++;

    // One PC key change per frame (SchedulePcKey); the sequence waits for them
    if (!_pcSchedule.empty())
    {
        const auto [key, pressed] = _pcSchedule.front();
        _pcSchedule.pop_front();
        ApplyPcKey(key, pressed);
        _pcAppliedFrame = _frameIndex;
        return;
    }

    // A schedule's gate: the next event waits until it opens (the countdown stays at 1 meanwhile)
    if (_gate)
    {
        if (!GateOpen())
            return;
        _gate.reset();
        _frameCountdown = 0;
        ProcessNextEvent();
        return;
    }

    // Decrement countdown if active
    if (_frameCountdown > 0)
    {
        _frameCountdown--;
        
        // Countdown finished?
        if (_frameCountdown == 0)
        {
            // If we were in tap hold phase, release the keys
            if (_inTapHoldPhase && (!_tapHeldKeys.empty() || !_tapHeldPcKeys.empty()))
            {
                // Release in REVERSE order to avoid ghost keypresses
                // For combo SS+P: release P first, then SS
                // This prevents the lone P from being seen without modifier
                for (auto it = _tapHeldKeys.rbegin(); it != _tapHeldKeys.rend(); ++it)
                {
                    ApplyKey(*it, /*pressed=*/false, _tapDerivesPcKeys);
                }
                _tapHeldKeys.clear();
                for (auto it = _tapHeldPcKeys.rbegin(); it != _tapHeldPcKeys.rend(); ++it)
                    SchedulePcKey(*it, /*pressed=*/false);
                _tapHeldPcKeys.clear();
                _inTapHoldPhase = false;
                
                // Add 1-frame debounce delay after release before next event
                // This ensures the keyboard matrix is scanned with all keys released
                _frameCountdown = 1;
                return;  // Don't process next event this frame
            }
            
            // Process next event in queue
            if (!_eventQueue.empty())
            {
                ProcessNextEvent();
            }
            else
            {
                _currentSequenceName.reset();
            }
        }
    }
}

/// endregion </Frame Processing>


/// region <Private Methods>

void DebugKeyboardManager::InitializeMacroLibrary()
{
    using Action = KeyboardSequenceEvent::Action;
    
    // E-mode: CAPS + SYMBOL SHIFT
    _macroLibrary["e_mode"] = {
        "e_mode",
        {
            {Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_SYM_SHIFT}, 2},
            {Action::WAIT, {}, 2}
        }
    };
    
    // G-mode (Graphics): CAPS + 9
    _macroLibrary["g_mode"] = {
        "g_mode",
        {
            {Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_9}, 2},
            {Action::WAIT, {}, 2}
        }
    };
    
    // FORMAT: E-mode + 0
    _macroLibrary["format"] = {
        "format",
        {
            {Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_SYM_SHIFT}, 2},
            {Action::WAIT, {}, 2},
            {Action::TAP, std::vector<ZXKeysEnum>{ZXKEY_0}, 2}
        }
    };
    
    // CAT: E-mode + 9
    _macroLibrary["cat"] = {
        "cat",
        {
            {Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_SYM_SHIFT}, 2},
            {Action::WAIT, {}, 2},
            {Action::TAP, std::vector<ZXKeysEnum>{ZXKEY_9}, 2}
        }
    };
    
    // ERASE: E-mode + 7
    _macroLibrary["erase"] = {
        "erase",
        {
            {Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_SYM_SHIFT}, 2},
            {Action::WAIT, {}, 2},
            {Action::TAP, std::vector<ZXKeysEnum>{ZXKEY_7}, 2}
        }
    };
    
    // MOVE: E-mode + 6
    _macroLibrary["move"] = {
        "move",
        {
            {Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_SYM_SHIFT}, 2},
            {Action::WAIT, {}, 2},
            {Action::TAP, std::vector<ZXKeysEnum>{ZXKEY_6}, 2}
        }
    };
    
    // BREAK: CAPS + SPACE
    _macroLibrary["break"] = {
        "break",
        {
            {Action::COMBO_TAP, {ZXKEY_CAPS_SHIFT, ZXKEY_SPACE}, 3}
        }
    };
    
    _macrosInitialized = true;
}

void DebugKeyboardManager::InitializeKeyNameMap()
{
    // Letters
    _keyNameMap["a"] = ZXKEY_A;
    _keyNameMap["b"] = ZXKEY_B;
    _keyNameMap["c"] = ZXKEY_C;
    _keyNameMap["d"] = ZXKEY_D;
    _keyNameMap["e"] = ZXKEY_E;
    _keyNameMap["f"] = ZXKEY_F;
    _keyNameMap["g"] = ZXKEY_G;
    _keyNameMap["h"] = ZXKEY_H;
    _keyNameMap["i"] = ZXKEY_I;
    _keyNameMap["j"] = ZXKEY_J;
    _keyNameMap["k"] = ZXKEY_K;
    _keyNameMap["l"] = ZXKEY_L;
    _keyNameMap["m"] = ZXKEY_M;
    _keyNameMap["n"] = ZXKEY_N;
    _keyNameMap["o"] = ZXKEY_O;
    _keyNameMap["p"] = ZXKEY_P;
    _keyNameMap["q"] = ZXKEY_Q;
    _keyNameMap["r"] = ZXKEY_R;
    _keyNameMap["s"] = ZXKEY_S;
    _keyNameMap["t"] = ZXKEY_T;
    _keyNameMap["u"] = ZXKEY_U;
    _keyNameMap["v"] = ZXKEY_V;
    _keyNameMap["w"] = ZXKEY_W;
    _keyNameMap["x"] = ZXKEY_X;
    _keyNameMap["y"] = ZXKEY_Y;
    _keyNameMap["z"] = ZXKEY_Z;
    
    // Numbers
    _keyNameMap["0"] = ZXKEY_0;
    _keyNameMap["1"] = ZXKEY_1;
    _keyNameMap["2"] = ZXKEY_2;
    _keyNameMap["3"] = ZXKEY_3;
    _keyNameMap["4"] = ZXKEY_4;
    _keyNameMap["5"] = ZXKEY_5;
    _keyNameMap["6"] = ZXKEY_6;
    _keyNameMap["7"] = ZXKEY_7;
    _keyNameMap["8"] = ZXKEY_8;
    _keyNameMap["9"] = ZXKEY_9;
    
    // Modifiers
    _keyNameMap["caps"] = ZXKEY_CAPS_SHIFT;
    _keyNameMap["shift"] = ZXKEY_CAPS_SHIFT;
    _keyNameMap["capsshift"] = ZXKEY_CAPS_SHIFT;
    _keyNameMap["caps_shift"] = ZXKEY_CAPS_SHIFT;
    _keyNameMap["cs"] = ZXKEY_CAPS_SHIFT;  // Shorthand alias
    _keyNameMap["symbol"] = ZXKEY_SYM_SHIFT;
    _keyNameMap["sym"] = ZXKEY_SYM_SHIFT;
    _keyNameMap["symshift"] = ZXKEY_SYM_SHIFT;
    _keyNameMap["sym_shift"] = ZXKEY_SYM_SHIFT;
    _keyNameMap["symbol_shift"] = ZXKEY_SYM_SHIFT;  // the pair of caps_shift
    _keyNameMap["ss"] = ZXKEY_SYM_SHIFT;   // Shorthand alias
    
    // Special keys
    _keyNameMap["enter"] = ZXKEY_ENTER;
    _keyNameMap["return"] = ZXKEY_ENTER;
    _keyNameMap["space"] = ZXKEY_SPACE;
    _keyNameMap[" "] = ZXKEY_SPACE;
    
    // Extended keys (cursor)
    _keyNameMap["up"] = ZXKEY_EXT_UP;
    _keyNameMap["down"] = ZXKEY_EXT_DOWN;
    _keyNameMap["left"] = ZXKEY_EXT_LEFT;
    _keyNameMap["right"] = ZXKEY_EXT_RIGHT;
    
    // Extended keys (editing)
    _keyNameMap["delete"] = ZXKEY_EXT_DELETE;
    _keyNameMap["backspace"] = ZXKEY_EXT_DELETE;
    _keyNameMap["del"] = ZXKEY_EXT_DELETE;
    _keyNameMap["break"] = ZXKEY_EXT_BREAK;
    _keyNameMap["edit"] = ZXKEY_EXT_EDIT;
    _keyNameMap["capslock"] = ZXKEY_EXT_CAPSLOCK;
    _keyNameMap["caps_lock"] = ZXKEY_EXT_CAPSLOCK;

    // Extended keys (the ZX Next's own: EXTEND MODE, GRAPH, TRUE VIDEO, INV VIDEO)
    _keyNameMap["extend"] = ZXKEY_EXT_EXTEND;
    _keyNameMap["graph"] = ZXKEY_EXT_GRAPH;
    _keyNameMap["truevideo"] = ZXKEY_EXT_TRUEVIDEO;
    _keyNameMap["true_video"] = ZXKEY_EXT_TRUEVIDEO;
    _keyNameMap["invvideo"] = ZXKEY_EXT_INVVIDEO;
    _keyNameMap["inv_video"] = ZXKEY_EXT_INVVIDEO;
    
    // Extended keys (symbols)
    _keyNameMap["."] = ZXKEY_EXT_DOT;
    _keyNameMap["dot"] = ZXKEY_EXT_DOT;
    _keyNameMap[","] = ZXKEY_EXT_COMMA;
    _keyNameMap["comma"] = ZXKEY_EXT_COMMA;
    _keyNameMap["+"] = ZXKEY_EXT_PLUS;
    _keyNameMap["plus"] = ZXKEY_EXT_PLUS;
    _keyNameMap["-"] = ZXKEY_EXT_MINUS;
    _keyNameMap["minus"] = ZXKEY_EXT_MINUS;
    _keyNameMap["*"] = ZXKEY_EXT_MULTIPLY;
    _keyNameMap["multiply"] = ZXKEY_EXT_MULTIPLY;
    _keyNameMap["/"] = ZXKEY_EXT_DIVIDE;
    _keyNameMap["divide"] = ZXKEY_EXT_DIVIDE;
    _keyNameMap["="] = ZXKEY_EXT_EQUAL;
    _keyNameMap["equal"] = ZXKEY_EXT_EQUAL;
    _keyNameMap["equals"] = ZXKEY_EXT_EQUAL;
    _keyNameMap["\""] = ZXKEY_EXT_DBLQUOTE;
    _keyNameMap["quote"] = ZXKEY_EXT_DBLQUOTE;
    _keyNameMap["dblquote"] = ZXKEY_EXT_DBLQUOTE;
    _keyNameMap[";"] = ZXKEY_EXT_SEMICOLON;
    _keyNameMap["semicolon"] = ZXKEY_EXT_SEMICOLON;
    _keyNameMap["'"] = ZXKEY_EXT_APOSTROPHE;
    _keyNameMap["apostrophe"] = ZXKEY_EXT_APOSTROPHE;
    _keyNameMap[":"] = ZXKEY_EXT_COLON;
    _keyNameMap["colon"] = ZXKEY_EXT_COLON;
    _keyNameMap["?"] = ZXKEY_EXT_QUESTION;
    _keyNameMap["question"] = ZXKEY_EXT_QUESTION;
    _keyNameMap["<"] = ZXKEY_EXT_LESS;
    _keyNameMap["less"] = ZXKEY_EXT_LESS;
    _keyNameMap[">"] = ZXKEY_EXT_GREATER;
    _keyNameMap["greater"] = ZXKEY_EXT_GREATER;
    _keyNameMap["_"] = ZXKEY_EXT_UNDERSCORE;
    _keyNameMap["underscore"] = ZXKEY_EXT_UNDERSCORE;

    // The Orel BK-08's own matrix keys (bits 5 and 7 of #FE; LSY256 only)
    _keyNameMap["bk08_rus"] = ZXKEY_BK08_RUS;
    _keyNameMap["bk08_shift"] = ZXKEY_BK08_SHIFT;
    _keyNameMap["bk08_backslash"] = ZXKEY_BK08_BACKSLASH;
    _keyNameMap["bk08_slash"] = ZXKEY_BK08_SLASH;
    _keyNameMap["bk08_comma"] = ZXKEY_BK08_COMMA;
    _keyNameMap["bk08_period"] = ZXKEY_BK08_PERIOD;
    _keyNameMap["bk08_tilde"] = ZXKEY_BK08_TILDE;
    _keyNameMap["bk08_tab"] = ZXKEY_BK08_TAB;
    _keyNameMap["bk08_minus"] = ZXKEY_BK08_MINUS;
    _keyNameMap["bk08_equals"] = ZXKEY_BK08_EQUALS;
    _keyNameMap["bk08_lbracket"] = ZXKEY_BK08_LBRACKET;
    _keyNameMap["bk08_rbracket"] = ZXKEY_BK08_RBRACKET;
    _keyNameMap["bk08_semicolon"] = ZXKEY_BK08_SEMICOLON;
    _keyNameMap["bk08_quote"] = ZXKEY_BK08_QUOTE;
    _keyNameMap["bk08_ra"] = ZXKEY_BK08_RA;
    _keyNameMap["bk08_caps"] = ZXKEY_BK08_CAPS;
    
    _keyNamesInitialized = true;
}

void DebugKeyboardManager::ProcessNextEvent()
{
    if (_eventQueue.empty())
    {
        _currentSequenceName.reset();
        return;
    }
    
    // A key pressed again too soon after its release is not entered again by
    // the ROM: hold the event until the key has been released long enough
    const uint16_t wait = FramesUntilKeysReleasedLongEnough(_eventQueue.front());
    if (wait > 0)
    {
        _frameCountdown = wait;
        return;
    }

    KeyboardSequenceEvent event = _eventQueue.front();
    _eventQueue.pop();
    
    ExecuteEvent(event);
}

uint64_t DebugKeyboardManager::FramesSinceReleased(ZXKeysEnum key) const
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);
    if (!_keyboard)
        return UINT64_MAX;
    const auto it = _lastReleaseFrame.find(_keyboard->GetMatrixKey(key));
    return it == _lastReleaseFrame.end() ? UINT64_MAX : _frameIndex - it->second;
}

uint16_t DebugKeyboardManager::FramesUntilKeysReleasedLongEnough(const KeyboardSequenceEvent& event) const
{
    using Action = KeyboardSequenceEvent::Action;
    if (!_keyboard || (event.action != Action::PRESS && event.action != Action::TAP &&
                       event.action != Action::COMBO_PRESS && event.action != Action::COMBO_TAP))
        return 0;

    uint64_t wait = 0;
    std::vector<ZXKeysEnum> own;
    for (ZXKeysEnum key : event.keys)
    {
        own.push_back(_keyboard->GetMatrixKey(key));
        const auto it = _lastReleaseFrame.find(own.back());
        if (it == _lastReleaseFrame.end())
            continue;

        const uint64_t readyAt = it->second + REPRESS_RELEASED_FRAMES;
        if (readyAt > _frameIndex)
            wait = std::max(wait, readyAt - _frameIndex);
    }

    // The ROM keeps the last two keys (KSTATE) for as long after their release and takes a new key only into a free
    // slot: with two other keys released that recently (typed text just before a tap ENTER) the new key waits until
    // the older of them is gone, or a short tap is never entered
    std::vector<uint64_t> recent;
    for (const auto& [key, frame] : _lastReleaseFrame)
    {
        if (std::find(own.begin(), own.end(), key) == own.end() && frame + REPRESS_RELEASED_FRAMES > _frameIndex)
            recent.push_back(frame);
    }
    if (recent.size() >= 2)
    {
        std::sort(recent.begin(), recent.end(), std::greater<uint64_t>());
        wait = std::max(wait, recent[1] + REPRESS_RELEASED_FRAMES - _frameIndex);
    }
    return static_cast<uint16_t>(wait);
}

void DebugKeyboardManager::ExecuteEvent(const KeyboardSequenceEvent& event)
{
    if (!_keyboard)
        return;

    // Explicit PC keys replace the ones derived from the ZX keys
    const bool derive = event.pcKeys.empty();
    auto pressPcKeys = [this, &event]() {
        for (PcKey pc : event.pcKeys)
            SchedulePcKey(pc, /*pressed=*/true);
    };
    auto releasePcKeys = [this, &event]() {
        for (auto it = event.pcKeys.rbegin(); it != event.pcKeys.rend(); ++it)
            SchedulePcKey(*it, /*pressed=*/false);
    };
    // What a PRESS holds until its RELEASE, so an abort lets it go (a TAP keeps its own list)
    auto holdBySequence = [this, derive, &event](ZXKeysEnum key) {
        const auto same = [key](const std::pair<ZXKeysEnum, bool>& held) { return held.first == key; };
        if (std::find_if(_sequenceHeldKeys.begin(), _sequenceHeldKeys.end(), same) == _sequenceHeldKeys.end())
            _sequenceHeldKeys.emplace_back(key, derive);
        for (PcKey pc : event.pcKeys)
            if (std::find(_sequenceHeldPcKeys.begin(), _sequenceHeldPcKeys.end(), pc) == _sequenceHeldPcKeys.end())
                _sequenceHeldPcKeys.push_back(pc);
    };
    auto letGoBySequence = [this, &event](ZXKeysEnum key) {
        _sequenceHeldKeys.erase(std::remove_if(_sequenceHeldKeys.begin(), _sequenceHeldKeys.end(),
                                               [key](const std::pair<ZXKeysEnum, bool>& held) { return held.first == key; }),
                                _sequenceHeldKeys.end());
        for (PcKey pc : event.pcKeys)
            _sequenceHeldPcKeys.erase(std::remove(_sequenceHeldPcKeys.begin(), _sequenceHeldPcKeys.end(), pc),
                                      _sequenceHeldPcKeys.end());
    };
    
    switch (event.action)
    {
        case KeyboardSequenceEvent::Action::PRESS:
            for (ZXKeysEnum key : event.keys)
            {
                ApplyKey(key, /*pressed=*/true, derive);
                holdBySequence(key);
            }
            pressPcKeys();
            _frameCountdown = event.frames;
            break;
            
        case KeyboardSequenceEvent::Action::RELEASE:
            releasePcKeys();
            for (ZXKeysEnum key : event.keys)
            {
                ApplyKey(key, /*pressed=*/false, derive);
                letGoBySequence(key);
            }
            _frameCountdown = event.frames;
            break;
            
        case KeyboardSequenceEvent::Action::TAP:
        case KeyboardSequenceEvent::Action::COMBO_TAP:
            // Press all keys
            _tapDerivesPcKeys = derive;
            for (ZXKeysEnum key : event.keys)
            {
                ApplyKey(key, /*pressed=*/true, derive);
                _tapHeldKeys.push_back(key);
            }
            pressPcKeys();
            _tapHeldPcKeys = event.pcKeys;
            _inTapHoldPhase = true;
            _frameCountdown = event.frames;
            break;
            
        case KeyboardSequenceEvent::Action::COMBO_PRESS:
            for (ZXKeysEnum key : event.keys)
            {
                ApplyKey(key, /*pressed=*/true, derive);
                holdBySequence(key);
            }
            pressPcKeys();
            _frameCountdown = event.frames;
            break;
            
        case KeyboardSequenceEvent::Action::COMBO_RELEASE:
            // Release in reverse order
            releasePcKeys();
            for (auto it = event.keys.rbegin(); it != event.keys.rend(); ++it)
            {
                ApplyKey(*it, /*pressed=*/false, derive);
                letGoBySequence(*it);
            }
            _frameCountdown = event.frames;
            break;
            
        case KeyboardSequenceEvent::Action::WAIT:
            _frameCountdown = event.frames;
            break;
            
        case KeyboardSequenceEvent::Action::RELEASE_ALL:
            ReleaseAllKeysKeepingSequence();
            _frameCountdown = event.frames;
            break;

        case KeyboardSequenceEvent::Action::WAIT_UNTIL:
            _gate = event.gate;
            _frameCountdown = 1;  // the sequence runs; OnFrame checks the gate instead of counting
            // The baseline now: x@prev of the condition, the breakpoint's hits so far
            if (_gate->probe)
                _gate->probe->Prime();
            else if (BreakpointManager* breakpoints = _context && _context->pDebugManager ? _context->pDebugManager->GetBreakpointsManager() : nullptr)
            {
                if (const BreakpointSnapshot bp = breakpoints->GetBreakpointById(_gate->breakpointId))
                {
                    _gate->baseHits = bp->hitCount;
                    _gate->started = true;
                }
            }
            break;
    }
}

ZXKeysEnum DebugKeyboardManager::GetTRDOSKeywordKey(const std::string& keyword)
{
    // TR-DOS E-mode keywords (key to press in E-mode)
    // Reference: http://slady.net/Sinclair-ZX-Spectrum-keyboard/
    static const std::map<std::string, ZXKeysEnum> trdosKeywords = {
        {"FORMAT", ZXKEY_0},
        {"CAT", ZXKEY_9},
        {"ERASE", ZXKEY_7},
        {"MOVE", ZXKEY_6},
        {"CLOSE #", ZXKEY_5},
        {"OPEN #", ZXKEY_4},
        {"LINE", ZXKEY_3},
        {"FN", ZXKEY_2},
        {"DEF FN", ZXKEY_1},
    };
    
    auto it = trdosKeywords.find(keyword);
    return (it != trdosKeywords.end()) ? it->second : ZXKEY_NONE;
}

std::vector<ZXKeysEnum> DebugKeyboardManager::CharToKeys(char c)
{
    // Uppercase letters: need CAPS_SHIFT + letter combo
    if (c >= 'A' && c <= 'Z')
    {
        std::string keyName(1, static_cast<char>(std::tolower(c)));
        ZXKeysEnum key = ResolveKeyName(keyName);
        if (key != ZXKEY_NONE)
            return {ZXKEY_CAPS_SHIFT, key};  // CAPS + letter for uppercase
    }
    
    // Lowercase letters: ZX Spectrum default (just the letter key)
    if (c >= 'a' && c <= 'z')
    {
        std::string keyName(1, c);
        ZXKeysEnum key = ResolveKeyName(keyName);
        if (key != ZXKEY_NONE)
            return {key};
    }
    
    // Numbers
    if (c >= '0' && c <= '9')
    {
        return {static_cast<ZXKeysEnum>(c)};
    }
    
    // Space
    if (c == ' ')
    {
        return {ZXKEY_SPACE};
    }

    // Line end
    if (c == '\n' || c == '\r')
    {
        return {ZXKEY_ENTER};
    }
    
    // Common symbols (SYMBOL + key)
    switch (c)
    {
        case '"': return {ZXKEY_SYM_SHIFT, ZXKEY_P};
        case '.': return {ZXKEY_SYM_SHIFT, ZXKEY_M};
        case ',': return {ZXKEY_SYM_SHIFT, ZXKEY_N};
        case '+': return {ZXKEY_SYM_SHIFT, ZXKEY_K};
        case '-': return {ZXKEY_SYM_SHIFT, ZXKEY_J};
        case '*': return {ZXKEY_SYM_SHIFT, ZXKEY_B};
        case '/': return {ZXKEY_SYM_SHIFT, ZXKEY_V};
        case '=': return {ZXKEY_SYM_SHIFT, ZXKEY_L};
        case '!': return {ZXKEY_SYM_SHIFT, ZXKEY_1};
        case '@': return {ZXKEY_SYM_SHIFT, ZXKEY_2};
        case '#': return {ZXKEY_SYM_SHIFT, ZXKEY_3};
        case '$': return {ZXKEY_SYM_SHIFT, ZXKEY_4};
        case '%': return {ZXKEY_SYM_SHIFT, ZXKEY_5};
        case '&': return {ZXKEY_SYM_SHIFT, ZXKEY_6};
        case '\'': return {ZXKEY_SYM_SHIFT, ZXKEY_7};
        case '(': return {ZXKEY_SYM_SHIFT, ZXKEY_8};
        case ')': return {ZXKEY_SYM_SHIFT, ZXKEY_9};
        case '<': return {ZXKEY_SYM_SHIFT, ZXKEY_R};
        case '>': return {ZXKEY_SYM_SHIFT, ZXKEY_T};
        case ';': return {ZXKEY_SYM_SHIFT, ZXKEY_O};
        case ':': return {ZXKEY_SYM_SHIFT, ZXKEY_Z};
        case '?': return {ZXKEY_SYM_SHIFT, ZXKEY_C};
        case '_': return {ZXKEY_SYM_SHIFT, ZXKEY_0};
        case '^': return {ZXKEY_SYM_SHIFT, ZXKEY_H};
        default: return {}; // Unknown character
    }
}

/// endregion </Private Methods>

void DebugKeyboardManager::SchedulePcKey(PcKey key, bool pressed)
{
    std::lock_guard<std::recursive_mutex> lock(_sequenceMutex);
    if (_pcSchedule.empty() && _pcAppliedFrame != _frameIndex)
    {
        ApplyPcKey(key, pressed);
        _pcAppliedFrame = _frameIndex;
        return;
    }
    _pcSchedule.emplace_back(key, pressed);
}
