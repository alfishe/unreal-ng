#pragma once

#include "stdafx.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/io/keyboard/pckey.h"

#include <deque>
#include <memory>
#include <vector>
#include <queue>
#include <string>
#include <map>
#include <set>
#include <optional>
#include <mutex>

class EmulatorContext;
class Keyboard;
struct KeyboardGate;

/// region <Types>

/// Single keyboard event in a sequence
struct KeyboardSequenceEvent
{
    /// Action types for keyboard events
    enum class Action : uint8_t
    {
        PRESS,          ///< Press key(s), keep held. frames = wait after pressing
        RELEASE,        ///< Release key(s). frames = wait after releasing
        TAP,            ///< Press + hold + auto-release. frames = hold duration
        COMBO_PRESS,    ///< Press multiple keys simultaneously. frames = wait after pressing
        COMBO_RELEASE,  ///< Release multiple keys. frames = wait after releasing
        COMBO_TAP,      ///< Press multiple + hold + release. frames = hold duration
        WAIT,           ///< Pause for N frames (no key action)
        RELEASE_ALL,    ///< Release all currently pressed keys
        WAIT_UNTIL      ///< Wait, checked at every frame end, until `gate` opens (a key schedule's if(...) / bp(...))
    };

    Action action = Action::TAP;
    std::vector<ZXKeysEnum> keys;   ///< One or more keys
    uint16_t frames = 2;            ///< Duration/wait meaning depends on action
    /// Physical PC keys for a PS/2 keyboard controller (ZX-Evo), pressed with
    /// `keys` and released with them. Empty: derived from each ZX key
    /// (pckey::FromZxKey). Set when the ZX keys do not say which PC keys were
    /// meant: typed text ('&' is Symbol Shift + 6 on the ZX, Shift + 7 on a PC)
    std::vector<PcKey> pcKeys;
    /// WAIT_UNTIL: what it waits for (shared by the copies of the event)
    std::shared_ptr<KeyboardGate> gate;
    
    // Convenience constructors
    KeyboardSequenceEvent() = default;
    KeyboardSequenceEvent(Action a, std::vector<ZXKeysEnum> k, uint16_t f = 2)
        : action(a), keys(std::move(k)), frames(f) {}
    KeyboardSequenceEvent(Action a, ZXKeysEnum k, uint16_t f = 2)
        : action(a), keys({k}), frames(f) {}
};

/// A sequence of keyboard events with timing
struct KeyboardSequence
{
    std::string name;                               ///< Sequence identifier
    std::vector<KeyboardSequenceEvent> events;      ///< Events to execute
    uint16_t defaultGapFrames = 2;                  ///< Default gap between events (if not specified)
    
    KeyboardSequence() = default;
    KeyboardSequence(const std::string& n, std::vector<KeyboardSequenceEvent> e, uint16_t gap = 2)
        : name(n), events(std::move(e)), defaultGapFrames(gap) {}
};

/// endregion </Types>


/// DebugKeyboardManager: High-level orchestrator for keyboard injection
/// 
/// Provides three levels of abstraction:
/// 1. Single key operations: PressKey, ReleaseKey, TapKey
/// 2. Modifier+key combos: PressCombo, TapCombo (e.g., CAPS+5 for LEFT)
/// 3. Event sequences: Complex multi-event sequences with timing
/// 
/// Integrates with emulator frame loop via OnFrame() for timing-based release.
/// 
/// @see http://slady.net/Sinclair-ZX-Spectrum-keyboard/ for keyboard reference
class DebugKeyboardManager
{
    /// region <Constants>
public:
    /// Default hold duration for tapped keys (frames)
    static constexpr uint16_t DEFAULT_HOLD_FRAMES = 2;
    
    /// Default wait between sequence events (frames)
    static constexpr uint16_t DEFAULT_WAIT_FRAMES = 2;

    /// Frames a key must stay released before the ROM takes a press of the
    /// same key as a new key. The 48K ROM KEYBOARD routine (also run by the
    /// 128K, +3 and TR-DOS editors) keeps a released key in its KSTATE slot
    /// for 5 interrupts; a press seen while the slot still holds it is the
    /// held key repeating, and the character is not entered again. The 5th
    /// interrupt frees the slot and takes the new press, so 4 released frames
    /// is the exact minimum (measured: 3 loses the key on every editor of
    /// DebugKeyboardManagerRomEditor_Test); 5 keeps one frame of margin.
    static constexpr uint16_t REPRESS_RELEASED_FRAMES = 5;
    
    /// endregion </Constants>
    
    /// region <Fields>
private:
    EmulatorContext* _context = nullptr;
    Keyboard* _keyboard = nullptr;
    
    /// Pending events queue for sequence execution
    std::queue<KeyboardSequenceEvent> _eventQueue;
    
    /// Frame countdown for current event timing
    uint16_t _frameCountdown = 0;

    /// The WAIT_UNTIL in progress: checked at every frame end (OnFrame), the countdown held at 1 meanwhile
    std::shared_ptr<KeyboardGate> _gate;
    /// The gate holds now (primes it first); a condition that fails at run time drops the rest of the queue
    bool GateOpen();
    /// A schedule item "if(COND)" / "bp(ID)[#N]" compiled; null with `error`
    std::shared_ptr<KeyboardGate> MakeGate(const std::string& entry, std::string& error) const;
    
    /// Keys currently held by pending tap operations (sequence based)
    std::vector<ZXKeysEnum> _tapHeldKeys;
    std::vector<PcKey> _tapHeldPcKeys;  ///< explicit PC keys of the tap in progress

    /// Keys a sequence's PRESS / COMBO_PRESS holds until its RELEASE / COMBO_RELEASE (a key schedule's): an aborted
    /// sequence lets them go. The flag: the PC keys derived from the ZX key (no explicit PC keys)
    std::vector<std::pair<ZXKeysEnum, bool>> _sequenceHeldKeys;
    std::vector<PcKey> _sequenceHeldPcKeys;

    /// ReleaseAllKeys without dropping the queued sequence (a sequence's own RELEASE_ALL event)
    void ReleaseAllKeysKeepingSequence();

    /// PC key changes go out one per frame, as fingers do: a PS/2 controller
    /// keeps one scan code at a time (the ATM Turbo 2+ firmware's INT0 handler
    /// stores into one register), so a modifier and its key sent in the same
    /// instant lose the modifier. Presses in order, releases in reverse
    std::deque<std::pair<PcKey, bool>> _pcSchedule;
    uint64_t _pcAppliedFrame = UINT64_MAX;
    void SchedulePcKey(PcKey key, bool pressed);
    bool _tapDerivesPcKeys = true;      ///< the tap's ZX keys stand for their PC keys
    
    /// Keys directly pressed via PressKey (not via sequences)
    std::set<ZXKeysEnum> _directPressedKeys;
    std::set<PcKey> _directPressedPcKeys;  ///< PC keys pressed by name ("f1", "pc.home")
    
    /// Whether we're in the "hold" phase of a tap (waiting to release)
    bool _inTapHoldPhase = false;

    /// Frames processed by OnFrame, and the frame each matrix key was last
    /// released on (shifts excluded: the ROM does not keep them in KSTATE)
    uint64_t _frameIndex = 0;
    std::map<ZXKeysEnum, uint64_t> _lastReleaseFrame;
    
    /// Sequence currently being executed
    std::optional<std::string> _currentSequenceName;
    
    /// Guards the sequence state (queue, countdown, held keys): automation threads queue and
    /// abort, the emulator thread advances it in OnFrame. Recursive: queueing starts the first
    /// event, which may release all keys.
    mutable std::recursive_mutex _sequenceMutex;

    /// Predefined macro library
    static std::map<std::string, KeyboardSequence> _macroLibrary;
    static bool _macrosInitialized;
    
    /// String-to-key mapping for string-based API
    static std::map<std::string, ZXKeysEnum> _keyNameMap;
    static bool _keyNamesInitialized;
    
    /// endregion </Fields>
    
    /// region <Constructors / Destructors>
public:
    DebugKeyboardManager() = delete;
    explicit DebugKeyboardManager(EmulatorContext* context);
    ~DebugKeyboardManager();
    
    /// endregion </Constructors / Destructors>
    
    /// region <Single Key Operations>
public:
    /// Press a single key (stays pressed until released)
    /// @param key Key to press
    void PressKey(ZXKeysEnum key);
    void PressKey(const std::string& keyName);
    
    /// Release a specific key
    /// @param key Key to release
    void ReleaseKey(ZXKeysEnum key);
    void ReleaseKey(const std::string& keyName);
    
    /// Tap a key (press, hold for N frames, then auto-release)
    /// @param key Key to tap
    /// @param holdFrames How many frames to hold (default: 2)
    void TapKey(ZXKeysEnum key, uint16_t holdFrames = DEFAULT_HOLD_FRAMES);
    void TapKey(const std::string& keyName, uint16_t holdFrames = DEFAULT_HOLD_FRAMES);

    /// Tap a key `count` times in a row (a menu cursor moved N rows in one call)
    /// @param gapFrames Frames to wait after each release before the next tap; 0 = none beyond the
    ///        REPRESS_RELEASED_FRAMES a press of the same key always waits for (enough for the ROM; a program
    ///        with its own slower keyboard scan may need more)
    void TapKeyRepeated(const std::string& keyName, uint16_t holdFrames, uint16_t count, uint16_t gapFrames);

    /// Most taps one call queues (TapKeyRepeated / TapComboRepeated)
    static constexpr uint16_t MAX_TAP_COUNT = 100;

    /// Queues a timed key schedule the frames that run next play (run_frames, run_until, resume): each item is
    /// "F:KEY[+KEY...][*H]", the key(s) pressed F frames from the start of the schedule and held H frames (default
    /// DEFAULT_HOLD_FRAMES), e.g. {"10:p*20", "40:o*30", "80:caps+1"}. An item may hold several items separated by
    /// commas or blanks (not inside parentheses). A press may wait a few frames for the ROM's key rules
    /// (REPRESS_RELEASED_FRAMES, two KSTATE slots); keys queued before start first.
    /// A gate waits for the machine instead of a frame number, checked at every frame end; the items after it count
    /// their frames from the frame end where it opened:
    ///   - "if(COND)": a frame-end condition (the conditional-breakpoint language: W(x), PW(p, o), registers, FRAME,
    ///     labels), e.g. "if(PW(5,#100)==3), 0:space*4, 30:enter";
    ///   - "bp(ID)[#N]": breakpoint ID got N more hits (default 1) since the gate began to wait; a counting
    ///     breakpoint (`--count`: no stop) is "the PC got there the N-th time", e.g. "bp(3)#5, 2:fire".
    /// A gate never met waits until the schedule is dropped (ReleaseAllKeys, the end of run_until); a condition that
    /// fails at run time drops the rest.
    /// @return "" when queued; otherwise what is wrong, and nothing was queued
    std::string QueueSchedule(const std::vector<std::string>& items);

    /// Most items a schedule takes, and the furthest frame it reaches
    static constexpr size_t MAX_SCHEDULE_ITEMS = 256;
    static constexpr size_t MAX_SCHEDULE_GATES = 16;
    static constexpr uint32_t MAX_SCHEDULE_FRAMES = 200000;
    
    /// Release all currently pressed keys and drop a queued sequence (a key schedule, typed text, taps): it would
    /// press keys of its own in the next run
    /// @return true when a queued sequence was dropped
    bool ReleaseAllKeys();

    /// Sets the complete held-key state in one call: the keys given are held, every other injected key is
    /// released (the keys of PressKey / PressCombo and of a tap in progress; a pending sequence - taps, typed
    /// text - is dropped, it would press keys of its own afterwards). A key that is already held stays down
    /// with no release in between. An empty list releases every injected key; the host's own keys are not
    /// touched (ReleaseAllKeys resets the whole matrix).
    /// @param keyNames One name per item, or chords ("w+o", ParseKeyChord); ZX names and PC names ("f1")
    /// @param error Why it was refused: DescribeUnknownKey of the first unknown name, or the journal owns input
    /// @param heldNames When given: the names now held, as parsed, in order, without repeats
    /// @return Ok, or the refusal; nothing has changed then
    enum class SetHeldKeysStatus : uint8_t
    {
        Ok,
        UnknownKey,   ///< a name no key has (a caller's mistake: WebAPI 400)
        InputOwned    ///< a TTD replay or an RZX playback drives the input (WebAPI 409)
    };
    SetHeldKeysStatus SetHeldKeys(const std::vector<std::string>& keyNames, std::string& error,
                                  std::vector<std::string>* heldNames = nullptr);
    
    /// endregion </Single Key Operations>
    
    /// region <Modifier + Key Combo Operations>
public:
    /// Press multiple keys simultaneously (e.g., CAPS+5 for LEFT arrow)
    /// @param keys Keys to press
    void PressCombo(const std::vector<ZXKeysEnum>& keys);
    void PressCombo(const std::vector<std::string>& keyNames);
    
    /// Release multiple keys simultaneously
    /// @param keys Keys to release
    void ReleaseCombo(const std::vector<ZXKeysEnum>& keys);
    void ReleaseCombo(const std::vector<std::string>& keyNames);
    
    /// Tap a combo (press all, hold for N frames, then release all)
    /// @param keys Keys to tap simultaneously
    /// @param holdFrames How many frames to hold (default: 2)
    void TapCombo(const std::vector<ZXKeysEnum>& keys, uint16_t holdFrames = DEFAULT_HOLD_FRAMES);
    void TapCombo(const std::vector<std::string>& keyNames, uint16_t holdFrames = DEFAULT_HOLD_FRAMES);

    /// TapCombo `count` times in a row; gapFrames as for TapKeyRepeated
    void TapComboRepeated(const std::vector<std::string>& keyNames, uint16_t holdFrames, uint16_t count, uint16_t gapFrames);
    
    /// endregion </Modifier + Key Combo Operations>
    
    /// region <Sequence Operations>
public:
    /// Execute a sequence of events with timing. Appended after anything
    /// already queued, like QueueSequence: calls made one after another are
    /// typed one after another (use AbortSequence to drop pending input)
    /// @param sequence Sequence to execute
    void ExecuteSequence(const KeyboardSequence& sequence);
    
    /// Execute a named predefined sequence from macro library
    /// @param name Macro name (e.g., "e_mode", "format", "cat", "break")
    /// @return true if macro exists and was queued
    bool ExecuteNamedSequence(const std::string& name);
    
    /// Queue a sequence for asynchronous execution
    /// @param sequence Sequence to queue
    void QueueSequence(const KeyboardSequence& sequence);
    
    /// Check if any sequence is currently executing
    /// @return true if sequence in progress
    bool IsSequenceRunning() const;
    
    /// Abort current sequence execution (the machine's reset and a snapshot load do it too)
    /// @return true when a sequence was queued or running
    bool AbortSequence();
    
    /// Get name of currently running sequence (if any)
    /// @return Sequence name or empty string
    std::string GetCurrentSequenceName() const;
    
    /// endregion </Sequence Operations>
    
    /// region <High-Level Helpers>
public:
    /// Enter Extended mode (CAPS + SYMBOL SHIFT)
    /// Produces E cursor in ZX Spectrum
    void EnterExtendedMode();
    
    /// Enter Graphics mode (CAPS + 9)
    void EnterGraphicsMode();
    
    /// Type a TR-DOS keyword (handles E-mode entry automatically)
    /// @param keyword Keyword name (e.g., "FORMAT", "CAT", "ERASE")
    /// @return true if keyword recognized and queued
    bool TypeTRDOSKeyword(const std::string& keyword);
    
    /// Type a complete TR-DOS command with argument
    /// e.g., TypeTRDOSCommand("FORMAT", "test") produces FORMAT"test"
    /// @param keyword TR-DOS keyword
    /// @param argument Command argument (disk name, file name, etc.)
    void TypeTRDOSCommand(const std::string& keyword, const std::string& argument);
    
    /// Type text string with automatic modifier handling
    /// Handles uppercase (CAPS+letter), symbols (SYM+key) and line ends
    /// ('\n', '\r' and "\r\n" press ENTER once)
    /// @param text ASCII text to type
    /// @param charDelayFrames Frames between each character
    /// @return The characters no key types, in order; when there are any, nothing is queued
    std::string TypeText(const std::string& text, uint16_t charDelayFrames = DEFAULT_WAIT_FRAMES);
    
    /// BASIC commands are typed by CommandTyper (debugger/analyzers/basic-lang),
    /// which knows the editor's mode and proves every key on the ROM
    
    /// endregion </High-Level Helpers>
    
    /// region <State Queries>
public:
    /// Check if specific key is currently pressed
    /// @param key Key to check
    /// @return true if pressed
    bool IsKeyPressed(ZXKeysEnum key) const;
    
    /// Get list of all currently pressed keys
    /// @return Vector of pressed keys
    std::vector<ZXKeysEnum> GetPressedKeys() const;
    
    /// Frames since the matrix key behind `key` was last released (shifts map
    /// to themselves, extended keys to their base key); UINT64_MAX if never.
    /// A press of the same key is taken as new only after
    /// REPRESS_RELEASED_FRAMES.
    uint64_t FramesSinceReleased(ZXKeysEnum key) const;

    /// Get raw matrix state (for debugging)
    /// @return Array of 8 bytes representing keyboard matrix
    std::array<uint8_t, 8> GetMatrixState() const;
    
    /// endregion </State Queries>
    
    /// region <Key Name Resolution>
public:
    /// Convert string key name to enum
    /// Supports: "a"-"z", "0"-"9", "caps", "symbol", "enter", "space",
    ///           "left", "right", "up", "down", etc.
    /// @param name Key name (case-insensitive)
    /// @return ZXKeysEnum value, or ZXKEY_NONE if not found
    static ZXKeysEnum ResolveKeyName(const std::string& name);

    /// A ZX key name, or a physical PC key name ("f1", "home", "pc.up"; pckey.h)
    /// that reaches a machine's PS/2 keyboard controller (ZX-Evo)
    static bool IsKnownKeyName(const std::string& name);

    /// The keys of a chord written as one text: names held together joined with '+' ("w+o", "caps+1"), spaces
    /// around a name dropped. A text that is a key name of its own stays one key (the key "+"), and a '+' where
    /// a name starts is that key ("ss++": symbol shift and "+"). The names are not checked here
    static std::vector<std::string> SplitKeyChord(const std::string& text);

    /// The keys of a `key` argument, checked: one name or a chord (SplitKeyChord) into `keys`. False with `error`
    /// (DescribeUnknownKey of the first unknown name, or of the text when it holds no name) and `keys` untouched
    static bool ParseKeyChord(const std::string& text, std::vector<std::string>& keys, std::string& error);

    /// The refusal of a key name: what was refused and how keys are written - one name per key, '+' between keys
    /// held together; a name with a space or a comma in it gets the note that those do not separate keys, a name
    /// near a known one (two edits at most) the guess, and then the names (KnownKeyNamesText). The caller adds
    /// where its plane lists the names
    static std::string DescribeUnknownKey(const std::string& name);
    /// The valid names in one line: the ZX keys (ZxKeyNames, a..z and 0..9 as ranges) and the PC keys no ZX name
    /// takes, with the PC aliases (pckey::Aliases)
    static std::string KnownKeyNamesText();
    /// One name per ZX key besides a..z and 0..9 (each resolves with ResolveKeyName; the aliases left out)
    static const std::vector<std::string>& ZxKeyNames();
    
    /// Convert enum to display name
    /// @param key Key enum
    /// @return Human-readable key name
    static std::string GetKeyDisplayName(ZXKeysEnum key);
    
    /// Get list of all recognized key names
    /// @return Vector of key name strings
    static std::vector<std::string> GetAllKeyNames();
    
    /// endregion </Key Name Resolution>
    
    /// region <Frame Processing>
public:
    /// Called every frame by emulator to process pending events
    /// Must be called from EmulatorContext frame loop
    void OnFrame();
    
    /// endregion </Frame Processing>
    
    /// region <Private Methods>
private:
    /// Initialize predefined macro library
    static void InitializeMacroLibrary();
    
    /// Initialize key name mapping
    static void InitializeKeyNameMap();
    
    /// Process the next event from queue
    void ProcessNextEvent();

    /// Frames to wait before `event` can press its keys so the ROM sees each
    /// repeated key as a new press (REPRESS_RELEASED_FRAMES); 0 if none
    uint16_t FramesUntilKeysReleasedLongEnough(const KeyboardSequenceEvent& event) const;
    
    /// Execute a single event immediately
    void ExecuteEvent(const KeyboardSequenceEvent& event);

    /// Journalled matrix mutation shared by every path (replay guard + TTD journal + apply).
    /// On a machine with a PS/2 controller the ZX key's PC keys go too, unless
    /// `derivePcKeys` is false (the caller sends explicit PC keys)
    /// @return false when refused (replay active, no keyboard, ZXKEY_NONE)
    bool ApplyKey(ZXKeysEnum key, bool pressed, bool derivePcKeys = true);

    /// Journalled physical key for the PS/2 controller; false without one
    bool ApplyPcKey(PcKey key, bool pressed);

    /// Live input refused while the TTD journal owns input (TimeTravelController::OwnsInput)
    /// or an RZX recording plays
    bool IsInputOwnedByJournal() const;
    
    /// Get TR-DOS E-mode key for a keyword
    /// @param keyword Keyword name (uppercase)
    /// @return Key to press in E-mode, or ZXKEY_NONE if not recognized
    static ZXKeysEnum GetTRDOSKeywordKey(const std::string& keyword);
    
    /// Convert ASCII character to key sequence
    /// @param c ASCII character
    /// @return Keys needed to produce character (may be empty, single, or modifier+key)
    static std::vector<ZXKeysEnum> CharToKeys(char c);
    
    /// endregion </Private Methods>
};
