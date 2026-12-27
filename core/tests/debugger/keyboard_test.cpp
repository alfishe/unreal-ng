#include "keyboard_test.h"
#include "pch.h"

#include "common/modulelogger.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/keyboard/keyboard.h"

void DebugKeyboardManager_test::SetUp()
{
    _context = new EmulatorContext(LoggerLevel::LogError);
    
    // Initialize keyboard in context
    _context->pKeyboard = new Keyboard(_context);
    
    // Create the keyboard manager directly for isolated unit testing
    // (In integration tests, this is owned by DebugManager instead)
    _keyboardManager = new DebugKeyboardManager(_context);
}

void DebugKeyboardManager_test::TearDown()
{
    if (_context)
    {
        // The manager caches the Keyboard pointer and resets the keyboard in its destructor,
        // so it must be destroyed before the Keyboard (reverse of SetUp order).
        delete _keyboardManager;
        _keyboardManager = nullptr;

        if (_context->pKeyboard)
        {
            delete _context->pKeyboard;
            _context->pKeyboard = nullptr;
        }
        
        delete _context;
        _context = nullptr;
    }
}

// ========================================================================
// Key Name Resolution Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, ResolveKeyName_SingleCharacter)
{
    // Test lowercase letters resolve correctly
    auto key = DebugKeyboardManager::ResolveKeyName("a");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_A);
    
    key = DebugKeyboardManager::ResolveKeyName("z");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_Z);
    
    key = DebugKeyboardManager::ResolveKeyName("p");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_P);
}

TEST_F(DebugKeyboardManager_test, ResolveKeyName_UppercaseLetters)
{
    // Uppercase letters should also resolve
    auto key = DebugKeyboardManager::ResolveKeyName("A");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_A);
}

TEST_F(DebugKeyboardManager_test, ResolveKeyName_Numbers)
{
    auto key = DebugKeyboardManager::ResolveKeyName("1");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_1);
    
    key = DebugKeyboardManager::ResolveKeyName("0");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_0);
    
    key = DebugKeyboardManager::ResolveKeyName("5");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_5);
}

TEST_F(DebugKeyboardManager_test, ResolveKeyName_SpecialKeys)
{
    // Test ENTER/RETURN
    auto key = DebugKeyboardManager::ResolveKeyName("enter");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_ENTER);
    
    // Test SPACE
    key = DebugKeyboardManager::ResolveKeyName("space");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_SPACE);
    
    // Test CAPS SHIFT alias
    key = DebugKeyboardManager::ResolveKeyName("cs");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_CAPS_SHIFT);
    
    // Test SYMBOL SHIFT alias
    key = DebugKeyboardManager::ResolveKeyName("ss");
    EXPECT_NE(key, ZXKEY_NONE);
    EXPECT_EQ(key, ZXKEY_SYM_SHIFT);
}

/// The long shift names come in pairs: a script that sends caps_shift may send symbol_shift too
TEST_F(DebugKeyboardManager_test, ResolveKeyName_ShiftNamePairs)
{
    EXPECT_EQ(DebugKeyboardManager::ResolveKeyName("caps_shift"), ZXKEY_CAPS_SHIFT);
    EXPECT_EQ(DebugKeyboardManager::ResolveKeyName("symbol_shift"), ZXKEY_SYM_SHIFT);
    EXPECT_EQ(DebugKeyboardManager::ResolveKeyName("SYMBOL_SHIFT"), ZXKEY_SYM_SHIFT);
    EXPECT_FALSE(DebugKeyboardManager::IsKnownKeyName("symbolshift_x")) << "an unknown name is refused, not dropped";
}

TEST_F(DebugKeyboardManager_test, ResolveKeyName_InvalidKey)
{
    auto key = DebugKeyboardManager::ResolveKeyName("invalid_key");
    EXPECT_EQ(key, ZXKEY_NONE);
    
    key = DebugKeyboardManager::ResolveKeyName("");
    EXPECT_EQ(key, ZXKEY_NONE);
}

// ========================================================================
// GetAllKeyNames Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, GetAllKeyNames_ContainsExpectedKeys)
{
    auto keyNames = DebugKeyboardManager::GetAllKeyNames();
    
    // Should contain at least all letters
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "a"), keyNames.end());
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "z"), keyNames.end());
    
    // Should contain numbers
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "0"), keyNames.end());
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "9"), keyNames.end());
    
    // Should contain special keys
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "enter"), keyNames.end());
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "space"), keyNames.end());
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "cs"), keyNames.end());
    EXPECT_NE(std::find(keyNames.begin(), keyNames.end(), "ss"), keyNames.end());
}

TEST_F(DebugKeyboardManager_test, GetAllKeyNames_NoDuplicates)
{
    auto keyNames = DebugKeyboardManager::GetAllKeyNames();
    std::set<std::string> uniqueNames(keyNames.begin(), keyNames.end());
    
    EXPECT_EQ(keyNames.size(), uniqueNames.size());
}

TEST_F(DebugKeyboardManager_test, GetAllKeyNames_NotEmpty)
{
    auto keyNames = DebugKeyboardManager::GetAllKeyNames();
    
    // Should have at least 40 keys (26 letters + 10 digits + 4 specials)
    EXPECT_GE(keyNames.size(), 40u);
}

// ========================================================================
// Key Press/Release Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, PressKey_SetsKey)
{
    // Initial state - release all keys
    _keyboardManager->ReleaseAllKeys();
    
    // Press a key
    _keyboardManager->PressKey("a");
    
    // Verify the key is registered as pressed
    EXPECT_TRUE(_keyboardManager->IsKeyPressed(ZXKEY_A));
}

TEST_F(DebugKeyboardManager_test, ReleaseKey_ClearsKey)
{
    _keyboardManager->ReleaseAllKeys();
    _keyboardManager->PressKey("a");
    EXPECT_TRUE(_keyboardManager->IsKeyPressed(ZXKEY_A));
    
    _keyboardManager->ReleaseKey("a");
    EXPECT_FALSE(_keyboardManager->IsKeyPressed(ZXKEY_A));
}

TEST_F(DebugKeyboardManager_test, ReleaseAllKeys_ClearsAllKeys)
{
    // Press several keys
    _keyboardManager->PressKey("a");
    _keyboardManager->PressKey("b");
    _keyboardManager->PressKey("c");
    _keyboardManager->PressKey("1");
    
    // Verify they're pressed
    EXPECT_TRUE(_keyboardManager->IsKeyPressed(ZXKEY_A));
    EXPECT_TRUE(_keyboardManager->IsKeyPressed(ZXKEY_B));
    EXPECT_TRUE(_keyboardManager->IsKeyPressed(ZXKEY_C));
    EXPECT_TRUE(_keyboardManager->IsKeyPressed(ZXKEY_1));
    
    // Release all
    _keyboardManager->ReleaseAllKeys();
    
    // Verify all released
    EXPECT_FALSE(_keyboardManager->IsKeyPressed(ZXKEY_A));
    EXPECT_FALSE(_keyboardManager->IsKeyPressed(ZXKEY_B));
    EXPECT_FALSE(_keyboardManager->IsKeyPressed(ZXKEY_C));
    EXPECT_FALSE(_keyboardManager->IsKeyPressed(ZXKEY_1));
}

TEST_F(DebugKeyboardManager_test, GetPressedKeys_ReturnsCorrectList)
{
    _keyboardManager->ReleaseAllKeys();
    
    // Press specific keys
    _keyboardManager->PressKey("a");
    _keyboardManager->PressKey("b");
    _keyboardManager->PressKey("enter");
    
    auto pressed = _keyboardManager->GetPressedKeys();
    
    // Should contain exactly the keys we pressed
    EXPECT_NE(std::find(pressed.begin(), pressed.end(), ZXKEY_A), pressed.end());
    EXPECT_NE(std::find(pressed.begin(), pressed.end(), ZXKEY_B), pressed.end());
    EXPECT_NE(std::find(pressed.begin(), pressed.end(), ZXKEY_ENTER), pressed.end());
    EXPECT_EQ(pressed.size(), 3u);
}

// ========================================================================
// Sequence Queue Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, TapKey_QueuesSequence)
{
    _keyboardManager->TapKey("a", 2);
    
    // Sequence should be running
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, TapCombo_QueuesMultipleKeys)
{
    std::vector<std::string> keys = {"cs", "a"};
    _keyboardManager->TapCombo(keys, 2);
    
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, TypeText_QueuesCharacterSequence)
{
    _keyboardManager->TypeText("HELLO", 2);
    
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, AbortSequence_StopsRunning)
{
    _keyboardManager->TypeText("HELLO WORLD THIS IS A LONG TEXT", 2);
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
    
    _keyboardManager->AbortSequence();
    
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
}

// ========================================================================
// Named Sequence Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, ExecuteNamedSequence_EMode)
{
    bool result = _keyboardManager->ExecuteNamedSequence("e_mode");
    EXPECT_TRUE(result);
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, ExecuteNamedSequence_Format)
{
    bool result = _keyboardManager->ExecuteNamedSequence("format");
    EXPECT_TRUE(result);
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, ExecuteNamedSequence_Cat)
{
    bool result = _keyboardManager->ExecuteNamedSequence("cat");
    EXPECT_TRUE(result);
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, ExecuteNamedSequence_Unknown)
{
    bool result = _keyboardManager->ExecuteNamedSequence("unknown_macro");
    EXPECT_FALSE(result);
}

// ========================================================================
// GetKeyDisplayName Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, GetKeyDisplayName_Returns_NonEmpty)
{
    std::string name = DebugKeyboardManager::GetKeyDisplayName(ZXKEY_A);
    EXPECT_FALSE(name.empty());
    
    name = DebugKeyboardManager::GetKeyDisplayName(ZXKEY_ENTER);
    EXPECT_FALSE(name.empty());
    
    name = DebugKeyboardManager::GetKeyDisplayName(ZXKEY_CAPS_SHIFT);
    EXPECT_FALSE(name.empty());
}

// ========================================================================
// Frame Processing Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, OnFrame_ProcessesKeyActions)
{
    // Queue a tap with 2-frame hold
    _keyboardManager->TapKey("a", 2);
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
    
    // Process frames until sequence completes
    // Tap consists of: press, hold for N frames, release
    for (int i = 0; i < 20 && _keyboardManager->IsSequenceRunning(); i++)
    {
        _keyboardManager->OnFrame();
    }
    
    // After enough frames, sequence should complete
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, OnFrame_HandlesEmptyQueue)
{
    // Ensure no crash when processing empty queue
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
    _keyboardManager->OnFrame();
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, OnFrame_TypeTextCompletes)
{
    _keyboardManager->TypeText("AB", 1);
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
    
    // Process enough frames for short text
    for (int i = 0; i < 50 && _keyboardManager->IsSequenceRunning(); i++)
    {
        _keyboardManager->OnFrame();
    }
    
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
}

namespace
{
    // Runs the queued sequence to its end; counts the frames ENTER goes down
    int CountEnterPresses(DebugKeyboardManager* keys)
    {
        int presses = 0;
        bool wasDown = false;
        for (int i = 0; i < 200 && keys->IsSequenceRunning(); i++)
        {
            keys->OnFrame();
            const bool down = keys->IsKeyPressed(ZXKEY_ENTER);
            if (down && !wasDown)
                presses++;
            wasDown = down;
        }
        return presses;
    }
}

/// MCP-04 (ZF6 mastering): count taps in a row, gap_frames released frames added after each release
TEST_F(DebugKeyboardManager_test, TapKeyRepeated_CountAndGap)
{
    auto run = [this](uint16_t count, uint16_t gap, int& frames) {
        int presses = 0;
        bool wasDown = false;
        frames = 0;
        _keyboardManager->TapKeyRepeated("enter", 2, count, gap);
        for (int i = 0; i < 2000 && _keyboardManager->IsSequenceRunning(); i++, frames++)
        {
            _keyboardManager->OnFrame();
            const bool down = _keyboardManager->IsKeyPressed(ZXKEY_ENTER);
            if (down && !wasDown)
                presses++;
            wasDown = down;
        }
        return presses;
    };
    int plain = 0, spaced = 0, single = 0;
    EXPECT_EQ(run(4, 0, plain), 4);
    EXPECT_EQ(run(4, 20, spaced), 4);
    EXPECT_GE(spaced - plain, 3 * 20 - 3 * DebugKeyboardManager::REPRESS_RELEASED_FRAMES) << "the gaps add up";
    EXPECT_EQ(run(1, 50, single), 1) << "no gap after the last tap";
    EXPECT_LT(single, 20);
    int capped = 0;
    EXPECT_EQ(run(1000, 0, capped), DebugKeyboardManager::MAX_TAP_COUNT);
}

TEST_F(DebugKeyboardManager_test, TypeText_LineEndPressesEnter)
{
    EXPECT_TRUE(_keyboardManager->TypeText("G,,1:TEST\n", 1).empty());
    EXPECT_EQ(CountEnterPresses(_keyboardManager), 1);
}

TEST_F(DebugKeyboardManager_test, TypeText_CrLfIsOneEnter)
{
    EXPECT_TRUE(_keyboardManager->TypeText("A\r\nB\rC\n", 1).empty());
    EXPECT_EQ(CountEnterPresses(_keyboardManager), 3);
}

TEST_F(DebugKeyboardManager_test, TypeText_UntypeableCharacterRefusesTheWholeText)
{
    const std::string untypeable = _keyboardManager->TypeText("A\tB~", 1);

    EXPECT_EQ(untypeable, std::string("\t~"));
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
}

// ========================================================================
// TR-DOS Command Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, TypeTRDOSCommand_Simple)
{
    _keyboardManager->TypeTRDOSCommand("cat", "");
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, TypeTRDOSCommand_WithArgument)
{
    _keyboardManager->TypeTRDOSCommand("run", "game");
    EXPECT_TRUE(_keyboardManager->IsSequenceRunning());
}

// ========================================================================
// Edge Cases
// ========================================================================

TEST_F(DebugKeyboardManager_test, PressKey_InvalidKey_NoEffect)
{
    _keyboardManager->ReleaseAllKeys();
    
    // Should not crash or throw
    _keyboardManager->PressKey("invalid_key");
    
    // No keys should be pressed
    auto pressed = _keyboardManager->GetPressedKeys();
    EXPECT_TRUE(pressed.empty());
}

TEST_F(DebugKeyboardManager_test, ReleaseKey_NotPressed_NoEffect)
{
    _keyboardManager->ReleaseAllKeys();
    
    // Releasing a key that wasn't pressed should be harmless
    _keyboardManager->ReleaseKey("a");
    
    // No crash, state unchanged
    auto pressed = _keyboardManager->GetPressedKeys();
    EXPECT_TRUE(pressed.empty());
}

TEST_F(DebugKeyboardManager_test, TypeText_EmptyString_NoSequence)
{
    _keyboardManager->TypeText("", 2);
    
    // Empty text should not start a sequence
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
}

TEST_F(DebugKeyboardManager_test, TapCombo_EmptyVector_NoSequence)
{
    std::vector<std::string> empty;
    _keyboardManager->TapCombo(empty, 2);
    
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
}

// ========================================================================
// Matrix State Tests
// ========================================================================

TEST_F(DebugKeyboardManager_test, GetMatrixState_ReturnsValidArray)
{
    auto matrix = _keyboardManager->GetMatrixState();
    
    // Should return 8 bytes
    EXPECT_EQ(matrix.size(), 8u);
    
    // With no keys pressed, all bytes should be 0xFF (active low)
    _keyboardManager->ReleaseAllKeys();
    matrix = _keyboardManager->GetMatrixState();
    for (int i = 0; i < 8; i++)
    {
        EXPECT_EQ(matrix[i], 0xFF);
    }
}

TEST_F(DebugKeyboardManager_test, GetMatrixState_ReflectsPressedKeys)
{
    // Note: GetMatrixState currently returns default state (TODO in implementation)
    // This test verifies the function doesn't crash and returns valid data
    _keyboardManager->ReleaseAllKeys();
    _keyboardManager->PressKey("a");
    
    auto matrix = _keyboardManager->GetMatrixState();
    
    // Just verify we get 8 bytes (actual matrix state not yet implemented)
    EXPECT_EQ(matrix.size(), 8u);
}

/// region <Key chords (E6)>

TEST_F(DebugKeyboardManager_test, SplitKeyChord_PlusJoinsKeysHeldTogether)
{
    using Keys = std::vector<std::string>;
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("W+O"), (Keys{"W", "O"}));
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord(" caps + 1 "), (Keys{"caps", "1"}));
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("enter"), (Keys{"enter"}));
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("rshift+f12"), (Keys{"rshift", "f12"})) << "PC key names too";
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("w+"), (Keys{"w"})) << "a '+' with nothing after it adds no key";
    EXPECT_TRUE(DebugKeyboardManager::SplitKeyChord("").empty());
    EXPECT_TRUE(DebugKeyboardManager::SplitKeyChord("  ").empty());

    // The names are not checked: the caller refuses the unknown one by name
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("W O"), (Keys{"W O"})) << "a space does not separate keys";
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("w+nosuchkey"), (Keys{"w", "nosuchkey"}));
}

TEST_F(DebugKeyboardManager_test, SplitKeyChord_TheKeyPlusStaysAKey)
{
    using Keys = std::vector<std::string>;
    ASSERT_TRUE(DebugKeyboardManager::IsKnownKeyName("+"));
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("+"), (Keys{"+"}));
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("ss++"), (Keys{"ss", "+"})) << "a '+' where a name starts is the key";
    EXPECT_EQ(DebugKeyboardManager::SplitKeyChord("++ss"), (Keys{"+", "ss"}));
}

TEST_F(DebugKeyboardManager_test, DescribeUnknownKey_SaysHowKeysAreWritten)
{
    const std::string names = ". " + DebugKeyboardManager::KnownKeyNamesText();
    EXPECT_EQ(DebugKeyboardManager::DescribeUnknownKey("nosuchkey"),
              "Unknown key 'nosuchkey': a key is one name (a, enter, caps); keys held together are joined with '+' (w+o)" +
                  names);
    EXPECT_EQ(DebugKeyboardManager::DescribeUnknownKey("W O"),
              "Unknown key 'W O': a key is one name (a, enter, caps); keys held together are joined with '+' (w+o); "
              "a space or a comma does not separate keys" + names);
}

// The refusal lists the names and guesses a near one; every listed ZX name resolves, the PC aliases too
TEST_F(DebugKeyboardManager_test, DescribeUnknownKey_ListsTheNamesAndGuesses)
{
    const std::string names = DebugKeyboardManager::KnownKeyNamesText();
    EXPECT_EQ(names.rfind("ZX keys: a..z, 0..9, caps, symbol, enter", 0), 0u) << names;
    EXPECT_NE(names.find("PC keys: f1..f12, esc"), std::string::npos) << names;
    EXPECT_NE(names.find("ralt"), std::string::npos) << names;
    EXPECT_NE(names.find("escape, alt, altgr"), std::string::npos) << names;
    for (const std::string& name : DebugKeyboardManager::ZxKeyNames())
        EXPECT_NE(DebugKeyboardManager::ResolveKeyName(name), ZXKEY_NONE) << name;

    EXPECT_NE(DebugKeyboardManager::DescribeUnknownKey("entr").find("did you mean 'enter'? ZX keys:"), std::string::npos);
    EXPECT_NE(DebugKeyboardManager::DescribeUnknownKey("Simbol").find("did you mean 'symbol'?"), std::string::npos);
    EXPECT_EQ(DebugKeyboardManager::DescribeUnknownKey("nosuchkey").find("did you mean"), std::string::npos)
        << "nothing near";

    for (const char* alias : {"escape", "Escape", "alt", "altgr", "ctrl"})
        EXPECT_TRUE(DebugKeyboardManager::IsKnownKeyName(alias)) << alias;
    EXPECT_EQ(pckey::FromName("escape"), PcKey::Escape);
    EXPECT_EQ(pckey::FromName("alt"), PcKey::LeftAlt);
    EXPECT_EQ(pckey::FromName("altgr"), PcKey::RightAlt);
    EXPECT_EQ(pckey::FromName("ctrl"), PcKey::LeftCtrl);
}

TEST_F(DebugKeyboardManager_test, ParseKeyChord_ChecksEveryName)
{
    using Keys = std::vector<std::string>;
    Keys keys;
    std::string error;
    EXPECT_TRUE(DebugKeyboardManager::ParseKeyChord("enter", keys, error));
    EXPECT_EQ(keys, (Keys{"enter"}));
    EXPECT_TRUE(DebugKeyboardManager::ParseKeyChord("W+O", keys, error)) << "added after the keys already there";
    EXPECT_EQ(keys, (Keys{"enter", "W", "O"}));
    EXPECT_TRUE(error.empty());

    EXPECT_FALSE(DebugKeyboardManager::ParseKeyChord("w+nosuchkey", keys, error));
    EXPECT_EQ(error, DebugKeyboardManager::DescribeUnknownKey("nosuchkey")) << "the unknown name, not the whole text";
    EXPECT_EQ(keys.size(), 3u) << "a refused chord adds no key";
    EXPECT_FALSE(DebugKeyboardManager::ParseKeyChord("W O", keys, error));
    EXPECT_EQ(error, DebugKeyboardManager::DescribeUnknownKey("W O"));
    EXPECT_FALSE(DebugKeyboardManager::ParseKeyChord("  ", keys, error)) << "no name at all";
    EXPECT_EQ(keys.size(), 3u);
}

/// endregion </Key chords (E6)>

/// region <SetHeldKeys: the complete held-key state in one call>

namespace
{
/// The half-row of the matrix as the ULA returns it: a cleared bit is a closed key
uint8_t HalfRow(EmulatorContext* context, uint16_t port)
{
    return static_cast<uint8_t>(context->pKeyboard->HandlePortIn(port) & 0x1F);
}

std::vector<ZXKeysEnum> Sorted(std::vector<ZXKeysEnum> keys)
{
    std::sort(keys.begin(), keys.end());
    return keys;
}
}  // namespace

TEST_F(DebugKeyboardManager_test, SetHeldKeys_HoldsExactlyTheGivenKeys)
{
    using Status = DebugKeyboardManager::SetHeldKeysStatus;
    // Held before: a key by PressKey, a chord by PressCombo
    _keyboardManager->PressKey("a");
    _keyboardManager->PressCombo(std::vector<std::string>{"q", "p"});
    ASSERT_EQ(Sorted(_keyboardManager->GetPressedKeys()), Sorted({ZXKEY_A, ZXKEY_Q, ZXKEY_P}));

    std::string error;
    std::vector<std::string> held;
    ASSERT_EQ(_keyboardManager->SetHeldKeys({"q", "w+o", "Q"}, error, &held), Status::Ok) << error;
    EXPECT_EQ(held, (std::vector<std::string>{"q", "w", "o"})) << "chords are split, a repeated key is named once";
    EXPECT_EQ(Sorted(_keyboardManager->GetPressedKeys()), Sorted({ZXKEY_Q, ZXKEY_W, ZXKEY_O}));

    // The matrix: Q and W down in #FBFE, O down and P up in #DFFE, A up in #FDFE
    EXPECT_EQ(HalfRow(_context, 0xFBFE), 0x1F & ~0x03);
    EXPECT_EQ(HalfRow(_context, 0xDFFE), 0x1F & ~0x02);
    EXPECT_EQ(HalfRow(_context, 0xFDFE), 0x1F);

    // An empty list releases every injected key
    ASSERT_EQ(_keyboardManager->SetHeldKeys({}, error, &held), Status::Ok);
    EXPECT_TRUE(held.empty());
    EXPECT_TRUE(_keyboardManager->GetPressedKeys().empty());
    EXPECT_EQ(HalfRow(_context, 0xFBFE), 0x1F);
    EXPECT_EQ(HalfRow(_context, 0xDFFE), 0x1F);
}

TEST_F(DebugKeyboardManager_test, SetHeldKeys_UnknownNameChangesNothing)
{
    using Status = DebugKeyboardManager::SetHeldKeysStatus;
    _keyboardManager->PressKey("a");

    std::string error;
    std::vector<std::string> held{"untouched"};
    EXPECT_EQ(_keyboardManager->SetHeldKeys({"w", "nosuchkey"}, error, &held), Status::UnknownKey);
    EXPECT_EQ(error, DebugKeyboardManager::DescribeUnknownKey("nosuchkey"));
    EXPECT_EQ(held, (std::vector<std::string>{"untouched"}));
    EXPECT_EQ(_keyboardManager->GetPressedKeys(), (std::vector<ZXKeysEnum>{ZXKEY_A})) << "A still held, W not pressed";
    EXPECT_EQ(HalfRow(_context, 0xFDFE), 0x1F & ~0x01);
    EXPECT_EQ(HalfRow(_context, 0xFBFE), 0x1F);

    EXPECT_EQ(_keyboardManager->SetHeldKeys({"w o"}, error), Status::UnknownKey) << "a space does not separate keys";
    EXPECT_EQ(_keyboardManager->GetPressedKeys(), (std::vector<ZXKeysEnum>{ZXKEY_A}));
}

TEST_F(DebugKeyboardManager_test, SetHeldKeys_DropsAPendingSequenceAndItsTap)
{
    // A tap in progress holds its key; text queued behind it would press more keys later
    _keyboardManager->TapKey("z", 10);
    _keyboardManager->TypeText("AB");
    ASSERT_TRUE(_keyboardManager->IsSequenceRunning());
    ASSERT_TRUE(_keyboardManager->IsKeyPressed(ZXKEY_Z));

    std::string error;
    ASSERT_EQ(_keyboardManager->SetHeldKeys({"m"}, error), DebugKeyboardManager::SetHeldKeysStatus::Ok) << error;
    EXPECT_FALSE(_keyboardManager->IsSequenceRunning());
    EXPECT_EQ(_keyboardManager->GetPressedKeys(), (std::vector<ZXKeysEnum>{ZXKEY_M}));
    EXPECT_EQ(HalfRow(_context, 0xFEFE), 0x1F) << "Z released";

    // The frames go by: nothing of the dropped sequence comes back
    for (int frame = 0; frame < 20; ++frame)
        _keyboardManager->OnFrame();
    EXPECT_EQ(_keyboardManager->GetPressedKeys(), (std::vector<ZXKeysEnum>{ZXKEY_M}));
    EXPECT_EQ(HalfRow(_context, 0x7FFE), 0x1F & ~0x04) << "M still down";
}

TEST_F(DebugKeyboardManager_test, SetHeldKeys_AShiftSharedWithAReleasedExtendedKeyStaysDown)
{
    // "left" is Caps Shift + 5 on the matrix, which keeps no press counts: letting it go opens Caps Shift
    std::string error;
    ASSERT_EQ(_keyboardManager->SetHeldKeys({"caps", "left"}, error), DebugKeyboardManager::SetHeldKeysStatus::Ok);
    ASSERT_EQ(HalfRow(_context, 0xF7FE), 0x1F & ~0x10) << "5 down";

    ASSERT_EQ(_keyboardManager->SetHeldKeys({"caps"}, error), DebugKeyboardManager::SetHeldKeysStatus::Ok);
    EXPECT_EQ(HalfRow(_context, 0xF7FE), 0x1F) << "5 up";
    EXPECT_EQ(HalfRow(_context, 0xFEFE), 0x1F & ~0x01) << "Caps Shift still down: it is in the wanted set";
}

/// endregion </SetHeldKeys>
