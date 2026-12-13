/// @file peephole_test.cpp
/// @brief Peephole hints from executed code (PeepholeAnalyzer + peephole::Execute, docs/emulator/analysis/peephole.md)
/// on a 48K running small programs at $8000: every rule with its saving, the consistency ratio, pair links (adj /
/// path/N), self-modifying code left out, TTD replay passes, a full site table and the verb's checks.

#include "pch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>

#include "debugger/analyzers/analyzermanager.h"
#include "debugger/analyzers/peephole/peepholeanalyzer.h"
#include "debugger/analyzers/peephole/peepholecontrol.h"
#include "debugger/debugmanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/state/statenodejson.h"

namespace
{

class Peephole_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModel("peephole-test", "48K", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _manager = _context->pDebugManager->GetAnalyzerManager();
        _analyzer = _manager->getAnalyzer<peephole::PeepholeAnalyzer>(peephole::PeepholeAnalyzer::kId);
        ASSERT_NE(_analyzer, nullptr);
        _z80 = _context->pCore->GetZ80();
    }
    void TearDown() override
    {
        if (_emulator)
            EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetUUID());
    }

    void Poke(uint16_t address, std::initializer_list<uint8_t> bytes)
    {
        for (uint8_t b : bytes)
            _context->pMemory->DirectWriteToZ80Memory(address++, b);
    }
    /// PC at $8000, the code there first: DI; LD SP,$FF00
    void Origin()
    {
        Poke(0x8000, {0xF3, 0x31, 0x00, 0xFF});
        _z80->pc = 0x8000;
    }
    void Steps(int count)
    {
        for (int i = 0; i < count; ++i)
            _emulator->RunSingleCPUCycle(true);
    }
    peephole::Reply Op(const std::string& op, const peephole::Options& options = {})
    {
        return peephole::Execute(*_emulator, op, options);
    }
    void Start(const peephole::Options& options = {})
    {
        const peephole::Reply reply = Op("start", options);
        ASSERT_TRUE(reply.Ok()) << reply.message;
    }
    /// The report's findings
    StateNode Findings(const peephole::Options& options = {{"top", "100"}})
    {
        const peephole::Reply reply = Op("report", options);
        EXPECT_TRUE(reply.Ok()) << reply.message;
        const StateNode* list = reply.body.find("findings");
        return list ? *list : StateNode::Array();
    }
    /// The finding of `rule` at `address`, or nullptr
    static const StateNode* At(const StateNode& findings, const std::string& address, const std::string& rule)
    {
        for (const StateNode& f : findings.items)
            if (f.find("address")->s == address && f.find("rule")->s == rule)
                return &f;
        return nullptr;
    }

    /// One routine per rule, looped 100 times (17 instructions a pass)
    void RulesProgram()
    {
        Origin();
        Poke(0x8004, {0x06, 0x05,               // ld b,$05      B already $05; with the next: ld bc,$0507
                      0x0E, 0x07,               // ld c,$07      C already $07
                      0xAF,                     // xor a         A = 0, carry clear
                      0x3E, 0x05,               // ld a,$05      B held $05: ld a,b
                      0xB7,                     // or a          the carry already clear
                      0x16, 0x01,               // ld d,$01      D was 0: inc d
                      0xDD, 0x21, 0x00, 0xA0,   // ld ix,$A000   IX already $A000
                      0x21, 0x01, 0x90,         // ld hl,$9001   H already $90: ld l,$01
                      0x23,                     // inc hl        L never wraps: inc l
                      0x2D, 0x2D,               // dec l; dec l  HL back to $9000
                      0xCD, 0x00, 0x81,         // call $8100
                      0x15,                     // dec d         D back to 0
                      0x18, 0xE6});             // jr $8004
        Poke(0x8100, {0xCD, 0x00, 0x82, 0xC9});  // call $8200 : ret   -> jp $8200
        Poke(0x8200, {0xC9});
        _z80->b = 0x05;
        _z80->c = 0x07;
        _z80->d = 0x00;
        _z80->e = 0x33;
        _z80->hl = 0x9000;
        _z80->ix = 0xA000;
        _z80->sp = 0x1234;  // the start's LD SP,$FF00 does work on every pass
    }

    std::shared_ptr<Emulator> _emulator;
    EmulatorContext* _context = nullptr;
    AnalyzerManager* _manager = nullptr;
    peephole::PeepholeAnalyzer* _analyzer = nullptr;
    Z80* _z80 = nullptr;
};

}  // namespace

/// Off costs nothing: no CPU step subscriber until start, none after stop; the sites stay readable
TEST_F(Peephole_Test, OffHasNoStepSubscriber)
{
    EXPECT_FALSE(_manager->hasCPUStepSubscribers());
    Start();
    EXPECT_TRUE(_manager->hasCPUStepSubscribers());
    EXPECT_FALSE(_manager->hasIdleStepSubscribers()) << "idle fetches are no instructions: a halted CPU idles in one go";
    RulesProgram();
    Steps(2 + 17 * 3);
    ASSERT_TRUE(Op("stop").Ok());
    EXPECT_FALSE(_manager->hasCPUStepSubscribers());
    const peephole::Totals t = _analyzer->ReadTotals();
    EXPECT_FALSE(t.active);
    EXPECT_EQ(t.instructions, 2u + 17 * 3);
    EXPECT_GT(t.sites, 10u);
}

/// Each rule fires on its routine with the saving of every execution
TEST_F(Peephole_Test, EachRuleFiresWithItsSaving)
{
    RulesProgram();
    Start();
    constexpr int n = 100;
    Steps(2 + 17 * n);
    const StateNode findings = Findings();
    struct Expect
    {
        const char* address;
        const char* rule;
        const char* suggestion;
        uint64_t savedT;
        uint64_t bytes;
    };
    for (const Expect& e : {Expect{"$8004", "redundant_load", "drop it", 7 * n, 2},
                            Expect{"$8004", "ld_pair", "ld bc,$0507", 4 * n, 1},
                            Expect{"$8006", "redundant_load", "drop it", 7 * n, 2},
                            Expect{"$8009", "load_from_register", "ld a,b", 3 * n, 1},
                            Expect{"$800B", "carry_already_clear", "drop it", 4 * n, 1},
                            Expect{"$800C", "inc_dec", "inc d", 3 * n, 1},
                            Expect{"$800E", "redundant_load", "drop it", 14 * n, 4},
                            Expect{"$8012", "ld_half", "ld l,$01", 3 * n, 1},
                            Expect{"$8015", "rr_no_carry", "inc l", 2 * n, 0},
                            Expect{"$8100", "call_ret", "jp $8200", 17 * n, 1}})
    {
        const StateNode* f = At(findings, e.address, e.rule);
        ASSERT_NE(f, nullptr) << e.address << " " << e.rule << "\n" << StateNodeToJsonText(findings);
        EXPECT_EQ(f->find("suggestion")->s, e.suggestion) << e.address;
        EXPECT_EQ(f->find("executions")->i, static_cast<int64_t>(n)) << e.address;
        EXPECT_EQ(f->find("held")->i, static_cast<int64_t>(n)) << e.address;
        EXPECT_EQ(f->find("saved_t")->i, static_cast<int64_t>(e.savedT)) << e.address;
        EXPECT_EQ(f->find("saved_bytes")->i, static_cast<int64_t>(e.bytes)) << e.address;
    }
    EXPECT_EQ(At(findings, "$8004", "ld_pair")->find("link")->s, "adj");
    EXPECT_EQ(At(findings, "$8100", "call_ret")->find("link")->s, "path/1");
    EXPECT_EQ(At(findings, "$8009", "redundant_load"), nullptr) << "A was 0 before ld a,$05";
    ASSERT_FALSE(findings.items.empty());
    EXPECT_EQ(findings.items[0].find("rule")->s, "call_ret") << "ranked by T-states saved";

    // size: what saves no byte is left out
    const StateNode size = Findings({{"profile", "size"}, {"top", "100"}});
    EXPECT_EQ(At(size, "$8015", "rr_no_carry"), nullptr);
    EXPECT_EQ(size.items[0].find("address")->s, "$800E") << "ranked by bytes: ld ix,nn saves 4";
}

/// min_ratio: a pattern that held on 99 of 100 executions shows at 0.9, not at the default 1.0
TEST_F(Peephole_Test, MinRatioDecidesConsistency)
{
    Origin();
    Poke(0x8004, {0x06, 0x05, 0x18, 0xFC});  // ld b,$05; jr $8004
    _z80->b = 0;
    Start();
    Steps(2 + 2 * 100);
    EXPECT_EQ(At(Findings(), "$8004", "redundant_load"), nullptr);
    const StateNode loose = Findings({{"min_ratio", "0.9"}});
    const StateNode* f = At(loose, "$8004", "redundant_load");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(f->find("held")->i, 99);
    EXPECT_EQ(f->find("executions")->i, 100);
    EXPECT_EQ(f->find("saved_t")->i, 7 * 99);
}

/// A pair's second instruction reached from elsewhere too: path/2, not adj
TEST_F(Peephole_Test, PairReachedFromTwoPlacesIsPath)
{
    Origin();
    Poke(0x8004, {0x06, 0x05,    // ld b,$05
                  0x0E, 0x07,    // ld c,$07   <- also from $800D
                  0x3D,          // dec a
                  0x20, 0xF9,    // jr nz,$8004
                  0x3E, 0x02,    // ld a,2
                  0x18, 0xF7});  // jr $8006
    _z80->a = 2;
    Start();
    Steps(2 + 60);
    const StateNode findings = Findings();
    const StateNode* f = At(findings, "$8004", "ld_pair");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(f->find("link")->s, "path/2");
}

/// Code rewritten as it runs: its site is flagged and left out unless smc=true
TEST_F(Peephole_Test, SelfModifiedSiteIsLeftOut)
{
    Origin();
    Poke(0x8004, {0x06, 0x00,          // ld b,n     n rewritten each pass
                  0x3C,                // inc a
                  0x32, 0x05, 0x80,    // ld ($8005),a
                  0x18, 0xF8});        // jr $8004
    _z80->a = 0;
    _z80->b = 0xFF;
    Start();
    Steps(2 + 4 * 50);
    const peephole::Reply report = Op("report");
    ASSERT_TRUE(report.Ok());
    EXPECT_EQ(report.body.find("smc_sites")->i, 1);
    EXPECT_EQ(At(*report.body.find("findings"), "$8004", "load_from_register"), nullptr);
    const StateNode all = Findings({{"smc", "true"}});
    const StateNode* f = At(all, "$8004", "load_from_register");
    ASSERT_NE(f, nullptr) << "n is always A here: a hint only self-modifying code makes";
    EXPECT_EQ(f->find("suggestion")->s, "ld b,a");
    EXPECT_TRUE(f->find("smc")->b);
}

/// A TTD replay pass counts nothing by default; with replay=true it gives the live run's findings
TEST_F(Peephole_Test, ReplayPassesGiveTheLiveFindings)
{
    RulesProgram();
    Start();
    Steps(2 + 17 * 20);
    const std::string live = StateNodeToJsonText(Findings());
    ASSERT_TRUE(Op("stop").Ok());

    RulesProgram();
    Start({{"reset", "true"}});
    _context->ttdReplayActive = true;
    Steps(2 + 17 * 20);
    EXPECT_EQ(_analyzer->ReadTotals().instructions, 0u) << "replays left out by default";
    ASSERT_TRUE(Op("stop").Ok());

    RulesProgram();
    Start({{"reset", "true"}, {"replay", "true"}});
    Steps(2 + 17 * 20);
    _context->ttdReplayActive = false;
    EXPECT_EQ(StateNodeToJsonText(Findings()), live);
}

/// A full site table adds no site: the executions of new ones are counted as dropped
TEST_F(Peephole_Test, FullTableDropsNewSites)
{
    Origin();
    for (uint16_t i = 0; i < 300; ++i)
        Poke(static_cast<uint16_t>(0x8004 + i), {0x40});  // ld b,b x 300
    Start({{"max_sites", "256"}});
    Steps(2 + 300);
    const peephole::Totals t = _analyzer->ReadTotals();
    EXPECT_EQ(t.sites, 256u);
    EXPECT_EQ(t.droppedSites, 1u + 300 - 256) << "LD SP,nn and 300 LD B,B: the ones past the cap";
}

/// The verb's checks: operations, options, values; settings only between runs
TEST_F(Peephole_Test, VerbChecks)
{
    EXPECT_EQ(Op("fly").error, peephole::Error::BadRequest);
    EXPECT_EQ(Op("stop", {{"top", "1"}}).error, peephole::Error::BadRequest);
    EXPECT_EQ(Op("start", {{"max_sites", "10"}}).error, peephole::Error::BadRequest);
    EXPECT_EQ(Op("start", {{"profile", "fast"}}).error, peephole::Error::BadRequest);
    EXPECT_EQ(Op("start", {{"min_ratio", "0"}}).error, peephole::Error::BadRequest);
    EXPECT_EQ(Op("start", {{"replay", "maybe"}}).error, peephole::Error::BadRequest);
    EXPECT_FALSE(_manager->hasCPUStepSubscribers()) << "a refused start arms nothing";
    EXPECT_EQ(Op("report", {{"top", "0"}}).error, peephole::Error::BadRequest);
    EXPECT_EQ(Op("report", {{"min_ratio", "1.5"}}).error, peephole::Error::BadRequest);

    Start({{"profile", "speed"}, {"min_ratio", "0.5"}});
    const peephole::Reply status = Op("status");
    ASSERT_TRUE(status.Ok());
    EXPECT_EQ(status.body.find("profile")->s, "speed");
    EXPECT_NE(status.text.find("Peephole analyzer running"), std::string::npos) << status.text;
    const peephole::Reply report = Op("report");
    ASSERT_TRUE(report.Ok());
    EXPECT_EQ(report.body.find("min_ratio")->d, 0.5) << "the start's default";
    EXPECT_NE(report.text.find("Peephole hints: 0 finding(s)"), std::string::npos) << report.text;
    ASSERT_TRUE(Op("reset").Ok());
    EXPECT_EQ(_analyzer->ReadTotals().sites, 0u);
}
