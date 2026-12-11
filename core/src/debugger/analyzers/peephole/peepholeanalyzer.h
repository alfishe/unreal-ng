#pragma once

/// @file peepholeanalyzer.h
/// @brief Peephole hints from executed code (docs/emulator/analysis/peephole.md): a CPU-step subscriber that watches
/// the instructions a few rules care about (LD r,n; LD r,r'; LD rr,nn; INC / DEC rr; OR A / AND A; CALL; RET) and
/// counts, per instruction site, on how many executions the work was not needed (the register already held the
/// value, the carry was already clear, ...). The sites live in a preallocated open-addressed table keyed by the
/// physical address; the findings are made at read time (peepholecontrol.h). Off: no subscriber, nothing runs.

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "debugger/analyzers/ianalyzer.h"

class Memory;
struct EmulatorContext;

namespace peephole
{

constexpr uint32_t kDefaultMaxSites = 65536;
constexpr uint32_t kMinMaxSites = 256;
constexpr uint32_t kMaxMaxSites = 1u << 20;

/// What a site's instruction is, for the rules
enum class Class : uint8_t
{
    None,
    LdRN,     ///< LD r,n (06 0E 16 1E 26 2E 3E)
    LdRR,     ///< LD r,r' (40-7F without (HL) and HALT)
    LdRRNN,   ///< LD BC / DE / HL / SP,nn (01 11 21 31)
    LdIdxNN,  ///< LD IX / IY,nn (DD 21 / FD 21)
    IncRR,    ///< INC BC / DE / HL (03 13 23)
    DecRR,    ///< DEC BC / DE / HL (0B 1B 2B)
    OrA,      ///< OR A (B7)
    AndA,     ///< AND A (A7)
    Call,     ///< CALL nn (CD)
    Ret,      ///< RET (C9): a CALL : RET pair's second
};

constexpr uint8_t kSiteSmc = 0x01;          ///< the bytes changed between executions (self-modifying code)
constexpr uint8_t kSiteAfterInterrupt = 0x02;  ///< entered as an interrupt handler's first instruction
constexpr uint8_t kMaxPreds = 4;

/// One executed instruction site (about 72 bytes)
struct Site
{
    uint32_t key = 0;  ///< physical offset + 1 (0: empty)
    uint16_t pc = 0;   ///< the Z80 address it ran at (the last one)
    uint8_t bytes[4] = {};
    Class cls = Class::None;
    uint8_t flags = 0;
    uint8_t predCount = 0;                ///< distinct predecessors seen (kMaxPreds + 1: more)
    uint16_t preds[kMaxPreds] = {};       ///< the predecessors' addresses (the instruction run before)
    uint64_t executions = 0;
    /// Per class: LdRN [0] same, [1] old + 1, [2] old - 1, [3 + k] register k (B C D E H L A) held n; LdRR [0] same;
    /// LdRRNN / LdIdxNN [0] both halves same, [1] the high half same, [2] the low half same; IncRR / DecRR [0] no
    /// carry into the high half; OrA / AndA [0] carry already clear
    uint32_t counts[10] = {};
};

struct Settings
{
    uint32_t maxSites = kDefaultMaxSites;
    bool replay = false;  ///< count TTD replay passes too (a recording analysed offline)
    std::string profile = "both";  ///< the report's default: speed, size, both
    double minRatio = 1.0;         ///< the report's default share of executions a pattern must hold on
};

struct Totals
{
    bool active = false;
    Settings settings;
    uint64_t instructions = 0;  ///< instruction starts seen
    uint64_t sites = 0;
    uint64_t droppedSites = 0;  ///< executions of new sites a full table could not take
};

uint8_t InstructionLength(Class cls);

class PeepholeAnalyzer : public IAnalyzer
{
public:
    static constexpr const char* kId = "peephole";

    explicit PeepholeAnalyzer(EmulatorContext* context);
    ~PeepholeAnalyzer() override;

    std::string getName() const override { return "PeepholeAnalyzer"; }
    std::string getUUID() const override { return "peephole-analyzer"; }
    void onActivate(AnalyzerManager* manager) override;
    void onDeactivate() override;

    /// Not while active (the table is reallocated for a new max_sites)
    bool Configure(const Settings& settings, std::string& error);
    /// Forget every site (the CPU held or the analyzer off)
    void Reset();
    Totals ReadTotals() const;
    /// The used sites (the CPU held by the caller while active)
    std::vector<Site> Sites() const;

private:
    static void Step(void* context, Z80* cpu, uint16_t pc);
    Site* Lookup(uint32_t key);

    EmulatorContext* _context = nullptr;
    Memory* _memory = nullptr;
    Settings _settings;
    std::unique_ptr<Site[]> _sites;
    std::unique_ptr<uint32_t[]> _table;  ///< site index + 1, 0 empty
    uint32_t _tableMask = 0;
    uint32_t _used = 0;
    std::atomic<bool> _active{false};
    std::atomic<uint64_t> _instructions{0};
    std::atomic<uint64_t> _usedPublished{0};
    std::atomic<uint64_t> _dropped{0};
    uint64_t _ackSeen = 0;
    uint16_t _lastPc = 0;
    bool _prevValid = false;
};

}  // namespace peephole
