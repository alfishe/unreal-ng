// Breakpoint import / export (breakpointio.h): the document every surface reads and writes. A Pentagon with the
// classic General Sound, so the card CPU (gs) is there and the MultiSound's (ms) is not.

#include <gtest/gtest.h>

#include <string>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/gsslot.h"
#include "_helpers/soundcardscope.h"
#include "debugger/breakpoints/breakpointio.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugerror.h"
#include "debugger/debugmanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/state/statenodejson.h"

namespace
{
class BreakpointIO_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _sound = std::make_unique<SoundCardScope>(TestSound::GeneralSound);
        _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        ASSERT_TRUE(FitGeneralSoundCard(_context->pSoundManager, GSTypeKind::Z80));
        _main = _context->pDebugManager->GetBreakpointsManager(DebugCpuId::Main);
        _gs = _context->pDebugManager->GetBreakpointsManager(DebugCpuId::GS);
        ASSERT_NE(_main, nullptr);
        ASSERT_NE(_gs, nullptr);
    }
    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    uint16_t Add(BreakpointManager& bpm, const BreakpointSpec& spec)
    {
        std::string error;
        const uint16_t id = bpm.AddBreakpoint(spec, error);
        EXPECT_NE(id, BRK_INVALID) << error;
        return id;
    }

    std::string ExportText(const BreakpointIO::Scope& scope = {})
    {
        const BreakpointIO::Reply reply = BreakpointIO::Export(_context, scope);
        EXPECT_TRUE(reply.ok) << reply.message;
        return BreakpointIO::DocumentText(reply.body);
    }

    std::unique_ptr<SoundCardScope> _sound;
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    BreakpointManager* _main = nullptr;
    BreakpointManager* _gs = nullptr;
};
}  // namespace

TEST_F(BreakpointIO_Test, ExportClearImportGivesTheSameList)
{
    BreakpointSpec exec;
    exec.address = 0x8000;
    exec.condition = "A == 7 && M(#5C3A) != 0";
    exec.group = "loop";
    exec.note = "main loop";
    Add(*_main, exec);

    BreakpointSpec read;
    read.access = BRK_MEM_READ | BRK_MEM_WRITE;
    read.address = 0xC000;
    read.hasEnd = true;
    read.addressEnd = 0xC0FF;
    std::string error;
    ASSERT_TRUE(BreakpointManager::ParsePageInto("ram5", read, error)) << error;
    read.hitMode = BRK_HIT_AT_LEAST;
    read.hitTarget = 3;
    Add(*_main, read);

    BreakpointSpec port;
    port.type = BRK_IO;
    port.access = BRK_IO_IN;
    port.address = 0x00FE;
    port.portMask = 0x00FF;
    const uint16_t portId = Add(*_main, port);
    ASSERT_TRUE(_main->DeactivateBreakpoint(portId));

    BreakpointSpec count;
    count.address = 0x0038;
    count.stop = false;
    count.hitLog = 10;
    count.hitLogKeep = BreakpointHitLogKeep::Last;
    Add(*_main, count);

    BreakpointSpec key;
    ASSERT_TRUE(BreakpointManager::ParseKeyboardInto("space", "both", key, error)) << error;
    Add(*_main, key);

    // The card CPU's: an execution breakpoint with a condition, a card event
    BreakpointSpec card;
    card.address = 0x4000;
    card.condition = "HL > 10";
    card.group = "card";
    Add(*_gs, card);
    BreakpointSpec event;
    event.type = BRK_EVENT;
    event.access = 0;
    event.address = static_cast<uint16_t>(GSCardEvent::CardCommandRead);
    event.nrValue = 0x23;
    event.nrMask = 0xFF;
    Add(*_gs, event);

    const std::string before = ExportText();
    _main->ClearUserBreakpoints();
    _gs->ClearUserBreakpoints();
    ASSERT_EQ(ExportText().find("\"cpu\""), std::string::npos);

    const BreakpointIO::Reply imported = BreakpointIO::ImportText(_context, before);
    ASSERT_TRUE(imported.ok) << imported.message;
    EXPECT_EQ(imported.body.find("imported")->i, 7);
    EXPECT_EQ(imported.body.find("ids")->size(), 7u);
    EXPECT_EQ(ExportText(), before);
    EXPECT_NE(before.find("\"cpu\":\"gs\""), std::string::npos) << before;
    EXPECT_NE(before.find("\"enabled\":false"), std::string::npos) << before;

    // Filtered: only the card CPU's; only a group
    const std::string gsOnly = ExportText({"gs", ""});
    EXPECT_EQ(gsOnly.find("\"cpu\":\"main\""), std::string::npos);
    EXPECT_NE(gsOnly.find("\"cpu\":\"gs\""), std::string::npos);
    const std::string loop = ExportText({"", "group:loop"});
    StateNode loopDoc;
    ASSERT_TRUE(StateNodeFromJsonText(loop, loopDoc));
    EXPECT_EQ(loopDoc.find("breakpoints")->size(), 1u);

    // replace in a group's scope: that group again, the rest stays
    const BreakpointIO::Reply replaced = BreakpointIO::ImportText(_context, loop, {"", "group:loop"}, true);
    ASSERT_TRUE(replaced.ok) << replaced.message;
    EXPECT_EQ(replaced.body.find("removed")->i, 1);
    EXPECT_EQ(_main->GetBreakpointsByGroup("loop").size(), 1u);
    StateNode after;
    ASSERT_TRUE(StateNodeFromJsonText(ExportText(), after));
    EXPECT_EQ(after.find("breakpoints")->size(), 7u);
}

TEST_F(BreakpointIO_Test, ARefusedEntryImportsNothing)
{
    BreakpointSpec exec;
    exec.address = 0x1234;
    Add(*_main, exec);
    const std::string before = ExportText();

    const struct
    {
        const char* entry;
        const char* code;  // nullptr: accepted
    } cases[] = {
        {R"({"cpu":"main","type":"memory","access":["exec"],"address":"0x8000"})", nullptr},
        {R"({"cpu":"main","type":"memory","access":["exec"],"address":"0x8000","address_end":"0x7000"})",
         DebugError::kInvalidArgument},
        {R"({"cpu":"ms","type":"memory","access":["exec"],"address":"0x4000"})", DebugError::kCpuUnavailable},
        {R"({"cpu":"main","type":"memory","access":["jump"],"address":1})", DebugError::kInvalidArgument},
        {R"({"cpu":"main","type":"port","access":["in"],"adress":254})", DebugError::kInvalidArgument},
        {R"({"cpu":"main","type":"memory","access":["exec"],"address":1,"condition":"A =="})",
         DebugError::kInvalidArgument},
        {R"({"cpu":"main","type":"memory","access":["read"],"address":1,"page":"ram999"})",
         DebugError::kInvalidArgument},
    };
    std::string list;
    for (const auto& c : cases)
        list += (list.empty() ? "" : ",") + std::string(c.entry);
    const std::string document = R"({"format":"unreal-ng-breakpoints","version":1,"breakpoints":[)" + list + "]}";

    const BreakpointIO::Reply reply = BreakpointIO::ImportText(_context, document, {}, true);
    EXPECT_FALSE(reply.ok);
    EXPECT_EQ(reply.code, DebugError::kInvalidArgument);  // mixed codes
    size_t refused = 0;
    for (size_t i = 0; i < std::size(cases); i++)
    {
        const BreakpointIO::EntryError* found = nullptr;
        for (const auto& e : reply.errors)
            if (e.index == i)
                found = &e;
        if (!cases[i].code)
        {
            EXPECT_EQ(found, nullptr) << i;
            continue;
        }
        refused++;
        ASSERT_NE(found, nullptr) << i;
        EXPECT_EQ(found->code, cases[i].code) << i << ": " << found->message;
    }
    EXPECT_EQ(reply.errors.size(), refused);
    EXPECT_EQ(ExportText(), before);  // replace removed nothing, nothing added

    // The document itself
    for (const char* bad : {R"({"format":"other","version":1,"breakpoints":[]})",
                            R"({"format":"unreal-ng-breakpoints","version":2,"breakpoints":[]})", "not json"})
    {
        const BreakpointIO::Reply r = BreakpointIO::ImportText(_context, bad);
        EXPECT_FALSE(r.ok) << bad;
        EXPECT_EQ(r.code, DebugError::kInvalidArgument) << bad;
    }
    EXPECT_EQ(ExportText(), before);
}
