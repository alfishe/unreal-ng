#include "stdafx.h"
#include "pch.h"

#include <algorithm>
#include <string>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "debugger/debugmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/io/keyboard/pckey.h"
#include "emulator/memory/atm/evoavr.h"
#include "emulator/ports/models/portdecoder_atm3.h"

/// PressCombo/ReleaseCombo/TapCombo(vector<string>) used to resolve every name
/// through ResolveKeyName (ZX-only) and silently drop names with no ZX matrix
/// equivalent at all (e.g. "f12", "rshift" - TS-Conf's BIOS Setup entry is
/// Right Shift + F12, neither half a ZX Spectrum key). A name ResolveKeyName
/// can't place now falls back to pckey::FromName, same as the single-key
/// PressKey(string)/TapKey(string) overloads already did.

TEST(DebugKeyboardManagerPcKey_Test, ComboOfTwoPcOnlyNamesReachesThePs2Controller)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM3", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    auto* atm3 = dynamic_cast<PortDecoder_ATM3*>(context->pPortDecoder);
    ASSERT_NE(atm3, nullptr);
    EvoAvr& avr = atm3->GetEvoAvr();
    ASSERT_EQ(context->pKeyboard->GetPs2Sink(), &avr) << "the ZX-Evo decoder attaches its AVR";

    DebugKeyboardManager* keys = emulator->GetDebugManager()->GetKeyboardManager();
    ASSERT_NE(keys, nullptr);

    // Both names resolve to ZXKEY_NONE - before the fix, PressCombo/ReleaseCombo
    // pushed ZXKEY_NONE into the ZX key list and ApplyKey silently no-op'd it,
    // so the AVR's PS/2 log never grew at all
    // The combo overloads (vector<ZXKeysEnum> / vector<std::string>) can't take
    // a braced list of names directly: gcc calls it ambiguous (clang picks the
    // string overload), so the vector is spelled out to pin the overload
    const std::vector<std::string> tsconfSetup = {"rshift", "f12"};
    keys->PressCombo(tsconfSetup);
    EXPECT_EQ(avr.GetPs2LogCount(), 2u) << "RightShift (0x59) + F12 (0x07) make codes, 1 byte each";

    keys->ReleaseCombo(tsconfSetup);
    EXPECT_EQ(avr.GetPs2LogCount(), 6u) << "+ 2 break codes (F0 + code), 2 bytes each, cumulative";

    EmulatorTestHelper::CleanupEmulator(emulator);
}

TEST(DebugKeyboardManagerPcKey_Test, TapComboOfTwoPcOnlyNamesPressesAndReleases)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM3", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    auto* atm3 = dynamic_cast<PortDecoder_ATM3*>(context->pPortDecoder);
    ASSERT_NE(atm3, nullptr);
    EvoAvr& avr = atm3->GetEvoAvr();

    DebugKeyboardManager* keys = emulator->GetDebugManager()->GetKeyboardManager();
    ASSERT_NE(keys, nullptr);

    const std::vector<std::string> tsconfSetup = {"rshift", "f12"};
    keys->TapCombo(tsconfSetup, 2);
    emulator->RunNFrames(5);  // comfortably past the tap's 2-frame hold: queued release fires
    EXPECT_EQ(avr.GetPs2LogCount(), 6u) << "2 make + 2 break bytes (RightShift) + 2 break... "
                                           "same totals as the immediate Press/ReleaseCombo test";

    EmulatorTestHelper::CleanupEmulator(emulator);
}

TEST(DebugKeyboardManagerPcKey_Test, AllKeyNamesAdvertisesPcOnlyNames)
{
    const std::vector<std::string> names = DebugKeyboardManager::GetAllKeyNames();
    EXPECT_NE(std::find(names.begin(), names.end(), "f12"), names.end())
        << "a PC-only key (no ZX equivalent) must be discoverable, not just silently accepted";
    EXPECT_NE(std::find(names.begin(), names.end(), "rshift"), names.end());
}

namespace
{
/// The key is down in the machine's own matrix (what the Z80 reads at port #FE)
bool MatrixDown(EmulatorContext* context, ZXKeysEnum key)
{
    uint8_t row = 0;
    uint8_t bit = 0;
    return Keyboard::MatrixPosition(key, row, bit) && (context->pKeyboard->MatrixRow(row) & (1u << bit)) == 0;
}
}  // namespace

/// A key schedule (agent efficiency R4): each key down from its frame for its hold, keys of one frame together,
/// the frames counted by the frames that run (a direct run_frames here)
TEST(DebugKeyboardManagerSchedule_Test, KeysGoDownAndUpOnTheirFrames)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    DebugKeyboardManager* keys = emulator->GetDebugManager()->GetKeyboardManager();
    ASSERT_NE(keys, nullptr);

    ASSERT_EQ(keys->QueueSchedule({"3:p*4, 5:o*2", "12:caps+1"}), "");
    std::string p, o, caps, one;
    for (int frame = 1; frame <= 16; frame++)
    {
        emulator->RunNFrames(1);
        p += MatrixDown(context, ZXKEY_P) ? 'P' : '.';
        o += MatrixDown(context, ZXKEY_O) ? 'O' : '.';
        caps += MatrixDown(context, ZXKEY_CAPS_SHIFT) ? 'C' : '.';
        one += MatrixDown(context, ZXKEY_1) ? '1' : '.';
    }
    // After frame N has run the key pressed "at N" is down; it stays down for its hold
    EXPECT_EQ(p, "..PPPP..........");
    EXPECT_EQ(o, "....OO..........");
    EXPECT_EQ(caps, "...........CC...");
    EXPECT_EQ(one, "...........11...");
    EXPECT_FALSE(keys->IsSequenceRunning());

    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// A queued schedule goes with release_all, a host reset and a snapshot load: left queued it pressed its keys in a later
/// run (an agent's next run_frames played a schedule it had queued for the program before)
TEST(DebugKeyboardManagerSchedule_Test, ReleaseAllResetAndLoadDropAQueuedSchedule)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    DebugKeyboardManager* keys = emulator->GetDebugManager()->GetKeyboardManager();
    ASSERT_NE(keys, nullptr);
    const auto pressedInNextFrames = [&]() {
        for (int frame = 0; frame < 8; frame++)
        {
            emulator->RunNFrames(1);
            if (MatrixDown(context, ZXKEY_P))
                return true;
        }
        return false;
    };

    ASSERT_EQ(keys->QueueSchedule({"2:p*3"}), "");
    EXPECT_TRUE(keys->ReleaseAllKeys()) << "release_all says it dropped a schedule";
    EXPECT_FALSE(keys->IsSequenceRunning());
    EXPECT_FALSE(pressedInNextFrames());
    EXPECT_FALSE(keys->ReleaseAllKeys()) << "nothing queued: nothing dropped";

    ASSERT_EQ(keys->QueueSchedule({"2:p*3"}), "");
    emulator->ResetFromHost();
    EXPECT_FALSE(keys->IsSequenceRunning()) << "a reset leaves the program the schedule was for";
    EXPECT_FALSE(pressedInNextFrames());

    ASSERT_EQ(keys->QueueSchedule({"2:p*3"}), "");
    ASSERT_TRUE(emulator->LoadSnapshot(TestPathHelper::GetTestDataPath("loaders/sna/z80flags.sna")));
    EXPECT_FALSE(keys->IsSequenceRunning()) << "so does a snapshot load";
    EXPECT_FALSE(pressedInNextFrames());

    EmulatorTestHelper::CleanupEmulator(emulator);
}

TEST(DebugKeyboardManagerSchedule_Test, ABadItemQueuesNothingAndSaysWhy)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    DebugKeyboardManager* keys = emulator->GetDebugManager()->GetKeyboardManager();
    ASSERT_NE(keys, nullptr);

    EXPECT_NE(keys->QueueSchedule({"10:p*20", "p*5"}).find("write F:KEY"), std::string::npos);
    EXPECT_NE(keys->QueueSchedule({"10:nokey"}).find("no ZX key named 'nokey'"), std::string::npos);
    EXPECT_NE(keys->QueueSchedule({"10:p*0"}).find("1 or more"), std::string::npos);
    EXPECT_NE(keys->QueueSchedule({"10:p*20", "15:p"}).find("already held"), std::string::npos);
    EXPECT_NE(keys->QueueSchedule({" , "}).find("empty schedule"), std::string::npos);
    EXPECT_FALSE(keys->IsSequenceRunning()) << "a refused schedule queues nothing";

    EmulatorTestHelper::CleanupEmulator(emulator);
}
