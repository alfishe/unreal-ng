// The event-kind catalog (debug plugins): every GSCardEvent and SoundChipKind has a row, and "can fire here" follows
// the machine's devices

#include "debugger/breakpoints/eventkinds.h"

#include <gtest/gtest.h>

#include <set>
#include <string>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/gsslot.h"
#include "_helpers/soundcardscope.h"
#include "automation-lua.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/lua_emulator.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/state/statenodejson.h"

namespace
{
/// The catalog entry of an event kind by name; null when there is none
const StateNode* EventNamed(const StateNode& catalog, const std::string& name)
{
    for (const StateNode& e : catalog.find("events")->items)
        if (e.find("name")->s == name)
            return &e;
    return nullptr;
}

bool Fires(const StateNode& catalog, const std::string& name)
{
    const StateNode* e = EventNamed(catalog, name);
    EXPECT_NE(e, nullptr) << "no kind " << name;
    return e != nullptr && e->find("fires")->b;
}

bool Fitted(const StateNode& catalog, const std::string& chip)
{
    for (const StateNode& c : catalog.find("chips")->items)
        if (c.find("name")->s == chip)
            return c.find("fitted")->b;
    ADD_FAILURE() << "no chip " << chip;
    return false;
}

class EventKinds_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;

    EmulatorContext* Create(const char* model)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError);
        EXPECT_NE(_emulator, nullptr);
        return _emulator ? _emulator->GetContext() : nullptr;
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }
};

class BoundLua : public AutomationLua
{
public:
    void Bind(Emulator* emulator)
    {
        dispatchSync([this, emulator](sol::state&) { BindEmulator(emulator); });
    }

    StateNode Value(const std::string& expression)
    {
        return dispatchSync([&expression](sol::state& lua) {
            sol::protected_function_result result = lua.safe_script("return " + expression, sol::script_pass_on_error);
            if (!result.valid())
            {
                const sol::error error = result;
                StateNode failed = StateNode::Object();
                failed["lua_error"] = std::string(error.what());
                return failed;
            }
            return LuaToStateNode(result.get<sol::object>());
        });
    }
};
}  // namespace

/// A kind appended to GSCardEvent (or SoundChipKind) without its catalog row fails here: one row per kind, in order
TEST(EventKindsTable, EveryKindHasARow)
{
    constexpr size_t count = static_cast<size_t>(GSCardEvent::Count);
    ASSERT_EQ(EventKinds::EventRows().size(), count) << "a GSCardEvent without a row in eventkinds.cpp";
    std::set<std::string> names;
    for (size_t k = 0; k < count; k++)
    {
        const GSCardEvent kind = static_cast<GSCardEvent>(k);
        const EventKinds::EventKindRow* row = EventKinds::FindEvent(kind);
        ASSERT_NE(row, nullptr) << "no row for " << GSCardEventName(kind);
        EXPECT_EQ(EventKinds::EventRows()[k].kind, kind) << "the rows follow GSCardEvent's order at " << k;
        EXPECT_NE(std::string(row->description), "") << GSCardEventName(kind);
        EXPECT_NE(std::string(GSCardEventName(kind)), "unknown") << "kind " << k << " has no surface name";
        EXPECT_NE(std::string(EventKinds::ScopeText(row->scope)), "");
        names.insert(GSCardEventName(kind));
    }
    EXPECT_EQ(names.size(), count) << "the surface names are unique";

    ASSERT_EQ(EventKinds::ChipRows().size(), static_cast<size_t>(SoundChipKind::Count));
    for (size_t k = 0; k < EventKinds::ChipRows().size(); k++)
    {
        const EventKinds::ChipKindRow& row = EventKinds::ChipRows()[k];
        EXPECT_EQ(row.kind, static_cast<SoundChipKind>(k));
        EXPECT_LE(row.first, SoundChipLastRegister(row.kind));
        EXPECT_NE(std::string(row.description), "");
    }
}

/// Without a machine every kind is listed and none can fire
TEST(EventKindsTable, WithoutAMachineNothingFires)
{
    const StateNode catalog = EventKinds::Catalog(nullptr);
    EXPECT_FALSE(catalog.find("available")->b);
    ASSERT_EQ(catalog.find("events")->size(), static_cast<size_t>(GSCardEvent::Count));
    for (const StateNode& e : catalog.find("events")->items)
        EXPECT_FALSE(e.find("fires")->b) << e.find("name")->s;
    const StateNode* card = EventNamed(catalog, "card_command");
    ASSERT_NE(card, nullptr);
    EXPECT_EQ(card->find("cpu")->s, "gs");
    EXPECT_EQ(card->find("side")->s, "card");
    EXPECT_EQ(EventNamed(catalog, "host_command")->find("side")->s, "host");
    EXPECT_EQ(EventNamed(catalog, "fdc_command")->find("cpu")->s, "main");
    EXPECT_EQ(EventNamed(catalog, "fdc_command")->find("side")->s, "machine");
    EXPECT_NE(EventNamed(catalog, "fdc_command")->find("arg"), nullptr);
    EXPECT_EQ(EventNamed(catalog, "int")->find("value"), nullptr) << "a kind whose value carries nothing has none";
}

/// A Pentagon: the CPU's kinds and the Beta Disk's fire; the Next's, TS-Conf's, the Sprinter's and the card's do not
TEST_F(EventKinds_Test, APentagonFiresTheCpuAndDiskKinds)
{
    EmulatorContext* context = Create("PENTAGON");
    ASSERT_NE(context, nullptr);
    const StateNode catalog = EventKinds::Catalog(context);
    EXPECT_TRUE(catalog.find("available")->b);
    EXPECT_TRUE(Fires(catalog, "int_accept"));
    EXPECT_TRUE(Fires(catalog, "int_return"));
    EXPECT_TRUE(Fires(catalog, "fdc_command"));
    EXPECT_FALSE(Fires(catalog, "cpu_nmi"));
    EXPECT_FALSE(Fires(catalog, "cpu_int"));
    EXPECT_FALSE(Fires(catalog, "tsdma_start"));
    EXPECT_FALSE(Fires(catalog, "pld_write"));
    EXPECT_FALSE(Fires(catalog, "card_command")) << "the test runner fits no GS";
    EXPECT_FALSE(Fires(catalog, "host_command"));
    EXPECT_FALSE(Fitted(catalog, "cbl"));
    EXPECT_FALSE(Fitted(catalog, "opl4"));

    const std::string text = EventKinds::CatalogText(catalog);
    EXPECT_NE(text.find("+ int_accept"), std::string::npos) << text;
    EXPECT_NE(text.find("- cpu_nmi"), std::string::npos) << text;
    EXPECT_NE(text.find("[needs the ZX Spectrum Next]"), std::string::npos) << text;
    EXPECT_NE(text.find("opl4"), std::string::npos) << text;
}

/// A General Sound card running its Z80: the card's and the host's kinds fire, the NeoGS hardware's do not
TEST_F(EventKinds_Test, AGeneralSoundCardFiresTheCardKinds)
{
    SoundCardScope gs{TestSound::GeneralSound};
    EmulatorContext* context = Create("ATM710");
    ASSERT_NE(context, nullptr);
    ASSERT_TRUE(FitGeneralSoundCard(context->pSoundManager, GSTypeKind::Z80));
    const StateNode catalog = EventKinds::Catalog(context);
    EXPECT_TRUE(Fires(catalog, "card_command"));
    EXPECT_TRUE(Fires(catalog, "dac_fetch"));
    EXPECT_TRUE(Fires(catalog, "host_command"));
    EXPECT_FALSE(Fires(catalog, "dma_start")) << "NeoGS only";
    EXPECT_FALSE(Fires(catalog, "gscfg0")) << "NeoGS only";
}

/// The Next: its machine kinds fire, the AYs are there
TEST_F(EventKinds_Test, TheNextFiresItsMachineKinds)
{
    EmulatorContext* context = Create("NEXT");
    ASSERT_NE(context, nullptr);
    const StateNode catalog = EventKinds::Catalog(context);
    for (const char* kind : {"cpu_int", "cpu_reti", "cpu_nmi", "cpu_retn", "machine_reset", "divmmc_map", "esxdos_call",
                             "zxndma_start", "int_accept"})
        EXPECT_TRUE(Fires(catalog, kind)) << kind;
    EXPECT_FALSE(Fires(catalog, "tsdma_start"));
    EXPECT_FALSE(Fires(catalog, "pld_read"));
    EXPECT_TRUE(Fitted(catalog, "ay"));
}

/// The +3: its uPD765 fires the floppy kinds (no Beta Disk there)
TEST_F(EventKinds_Test, ThePlus3FiresTheFloppyKinds)
{
    EmulatorContext* context = Create("PLUS3");
    ASSERT_NE(context, nullptr);
    ASSERT_NE(context->pUPD765, nullptr);
    const StateNode catalog = EventKinds::Catalog(context);
    for (const char* kind : {"fdc_command", "fdc_done", "fdc_step", "fdc_crc_error", "fdc_rnf", "border_change", "video_mode"})
        EXPECT_TRUE(Fires(catalog, kind)) << kind;
    EXPECT_NE(EventNamed(catalog, "fdc_step")->find("requires")->s.find("uPD765"), std::string::npos);
    EXPECT_FALSE(Fires(catalog, "cpu_int"));
}

/// TS-Conf, the Next and the Sprinter: the border and the video mode fire on each (their own register / code)
TEST_F(EventKinds_Test, TsConfNextAndSprinterFireTheBorderAndTheVideoMode)
{
    for (const char* model : {"TSL", "NEXT", "SPRINTER"})
    {
        EmulatorContext* context = Create(model);
        ASSERT_NE(context, nullptr) << model;
        const StateNode catalog = EventKinds::Catalog(context);
        EXPECT_TRUE(Fires(catalog, "border_change")) << model;
        EXPECT_TRUE(Fires(catalog, "video_mode")) << model;
        EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = nullptr;
    }
}

/// Lua's event_kinds() is the core catalog
TEST_F(EventKinds_Test, LuaEventKindsIsTheCatalog)
{
    ASSERT_NE(Create("PENTAGON"), nullptr);
    BoundLua lua;
    lua.start();
    lua.Bind(_emulator);
    EXPECT_EQ(lua.Value("#event_kinds().events").i, static_cast<int64_t>(GSCardEvent::Count));
    EXPECT_EQ(lua.Value("event_kinds().events[1].name").s, "int");
    EXPECT_EQ(lua.Value("#event_kinds().chips").i, static_cast<int64_t>(SoundChipKind::Count));
    lua.stop();
}
