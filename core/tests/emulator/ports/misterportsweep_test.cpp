// The OUT port decode of the base machines against the MiSTer ZX-Spectrum core: an OUT to each of the 65536 addresses,
// and which latch it reached (#7FFD, the ULA's #FE, the Pentagon 1024's #EFF7, #1FFD). The core's answers come from
// its RTL under Verilator (tools/verification/mister-ports, testdata/ports/mister-zx-spectrum-sweep.txt); each
// latch is a mask / match there. A machine here is the base one: its own AY, no card and no IDE board, as the core.
// A difference the owner has not ruled on yet is listed in kKnownDifferences with the reason: the test then pins our
// decode, so any change of it, toward the core or away, shows up here

#include "pch.h"

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/ports/portdecoder.h"

#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace
{
struct Machine
{
    const char* sweepName;  // the machine's name in the sweep
    const char* model;
    uint32_t ramKB;
};

const Machine kMachines[] = {
    {"p128", "PENTAGON", 128}, {"p1024", "PENTAGON", 1024}, {"128k", "128K", 128},
    {"plus3", "PLUS3", 128},   {"scorpion", "SCORPION", 256},
};

/// One latch of one machine as an address set: mask / match, minus the addresses of another latch when `except` names
/// one (the core's Scorpion #7FFD leaves #1FFD out)
struct Decode
{
    uint16_t mask = 0;
    uint16_t match = 0;
    bool never = false;
    std::string except;
    unsigned irregular = 0;  // not a mask / match (minus another latch): the number of addresses

    bool operator==(const Decode& o) const
    {
        return never == o.never && irregular == o.irregular &&
               (never || irregular || (mask == o.mask && match == o.match && except == o.except));
    }
};

std::string Describe(const Decode& d)
{
    if (d.never)
        return "never";
    if (d.irregular)
        return "irregular " + std::to_string(d.irregular);
    char text[64];
    std::snprintf(text, sizeof text, "%04X/%04X", d.mask, d.match);
    return d.except.empty() ? text : std::string(text) + " except " + d.except;
}

/// The differences from the core that are known and not yet decided, with the reason
struct KnownDifference
{
    const char* machine;
    const char* latch;
    const char* ours;  // our decode as Describe() writes it
    const char* why;
};

const char* const kEvenAyAddresses =
    "an even address of the AY decode (#FFFC, #BFFC: A15 = 1, A1 = 0, A0 = 0) reaches the AY only; the core writes the "
    "ULA too (its ULA port takes every write with A0 = 0, as UnrealSpeccy io.cpp): open, the owner's question on the "
    "order of the AY and #FE";
const char* const kSpectrum128A2 =
    "the 128K decoder qualifies #7FFD with A2 = 1 (kept for the SounDrive ports #F1 / #F9); the core decodes A15 and A1 "
    "only: open, to be checked against the 128K hardware before changing";
const char* const kEff7 =
    "#EFF7: ours the low byte #F7, the core A15..A12 = 1110 and A3 = 0, the Pentagon 1024SL article A3 and A12: open, "
    "the board's decode to be researched";
const char* const kScorpion =
    "ours from the Scorpion ZS-256 schematics (docs/inprogress/2026-09-07-scorpion-zs256-clone), the core's Scorpion "
    "mode decodes #7FFD / #FE as its 128K and #1FFD as the +3: the core is not the reference here";

const KnownDifference kKnownDifferences[] = {
    {"p128", "FE", "irregular 24576", kEvenAyAddresses},
    {"p1024", "FE", "irregular 24576", kEvenAyAddresses},
    {"128k", "FE", "irregular 24576", kEvenAyAddresses},
    {"plus3", "FE", "irregular 24576", kEvenAyAddresses},
    {"128k", "7FFD", "8006/0004", kSpectrum128A2},
    {"p1024", "EFF7", "00FF/00F7", kEff7},
    {"scorpion", "7FFD", "C027/4025", kScorpion},
    {"scorpion", "1FFD", "C027/0025", kScorpion},
    {"scorpion", "FE", "0023/0022", kScorpion},
};

using Latches = std::map<std::string, Decode>;

std::map<std::string, Latches> ReadSweep(std::string& error)
{
    std::map<std::string, Latches> result;
    std::ifstream in(TestPathHelper::FindProjectRoot() / "testdata" / "ports" / "mister-zx-spectrum-sweep.txt");
    if (!in)
    {
        error = "testdata/ports/mister-zx-spectrum-sweep.txt is missing";
        return result;
    }
    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream fields(line);
        std::string machine, latch, count, mask, match, kind;
        fields >> machine >> latch >> count;
        Decode d;
        if (!(fields >> mask) || mask == "never")
        {
            d.never = true;
        }
        else
        {
            fields >> match >> kind;
            d.mask = static_cast<uint16_t>(std::stoul(mask.substr(5), nullptr, 16));
            d.match = static_cast<uint16_t>(std::stoul(match.substr(6), nullptr, 16));
            if (kind.rfind("except=", 0) == 0)
                d.except = kind.substr(7);
            else if (kind != "exact")
                error += "not a mask / match: " + line + "\n";
        }
        result[machine][latch] = d;
    }
    return result;
}

/// An address set as the sweep writes it: the bits all members agree on; exact or minus another latch's set, else
/// irregular
Decode Fit(const std::vector<bool>& hit, const std::map<std::string, std::vector<bool>>& all, const std::string& name)
{
    uint16_t andAll = 0xFFFF, orAll = 0;
    unsigned count = 0;
    for (unsigned p = 0; p < 65536; p++)
    {
        if (hit[p])
        {
            count++;
            andAll &= p;
            orAll |= p;
        }
    }
    Decode d;
    if (count == 0)
    {
        d.never = true;
        return d;
    }
    d.mask = static_cast<uint16_t>(~(andAll ^ orAll));
    d.match = andAll & d.mask;
    auto differs = [&](const std::vector<bool>* except) {
        for (unsigned p = 0; p < 65536; p++)
        {
            const bool fits = (p & d.mask) == d.match && !(except && (*except)[p]);
            if (fits != hit[p])
                return true;
        }
        return false;
    };
    if (!differs(nullptr))
        return d;
    for (const auto& [other, set] : all)
    {
        if (other != name && !differs(&set))
        {
            d.except = other;
            return d;
        }
    }
    d.irregular = count;
    return d;
}

Latches Sweep(const Machine& machine)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(
        machine.model, LoggerLevel::LogError, RamPowerOn::Zero, [&](CONFIG& config) {
            config.ramsize = machine.ramKB;
            config.sound.turboSoundKind = TurboSoundKind::Single;  // the machine's own AY
            config.sound.gsTypeKind = GSTypeKind::NONE;
            config.sound.moonsound = 0;
            config.sound.sd = 0;
            config.sound.covoxFB = 0;
            config.sound.covoxDD = 0;
            config.sound.saa1099 = 0;
            config.network.card = 0;
            config.ide_scheme = IDE_NONE;
        });
    Latches result;
    if (!emulator)
        return result;
    EmulatorContext* context = emulator->GetContext();
    EmulatorState& state = context->emulatorState;
    PortDecoder* ports = context->pPortDecoder;
    constexpr uint8_t value = 0x17;  // the lock bit (5) clear, as the core's sweep writes

    std::map<std::string, std::vector<bool>> hits;
    for (const char* latch : {"7FFD", "FE", "EFF7", "1FFD"})
        hits[latch].assign(65536, false);
    for (unsigned p = 0; p < 65536; p++)
    {
        state.p7FFD = 0;
        state.pFE = 0;
        state.pEFF7 = 0;
        state.p1FFD = 0;
        state.flags &= ~CF_TRDOS;
        ports->DecodePortOut(static_cast<uint16_t>(p), value, 0x8000);
        hits["7FFD"][p] = state.p7FFD == value;
        hits["FE"][p] = state.pFE == value;
        hits["EFF7"][p] = state.pEFF7 == value;
        hits["1FFD"][p] = state.p1FFD == value;
    }
    for (const auto& [latch, set] : hits)
        result[latch] = Fit(set, hits, latch);
    EmulatorTestHelper::CleanupEmulator(emulator);
    return result;
}
}  // namespace

TEST(MisterPortSweep_Test, TheBaseMachinesDecodeOutAsTheMisterCore)
{
    std::string error;
    const std::map<std::string, Latches> mister = ReadSweep(error);
    ASSERT_TRUE(error.empty()) << error;

    for (const Machine& machine : kMachines)
    {
        SCOPED_TRACE(machine.sweepName);
        const auto found = mister.find(machine.sweepName);
        ASSERT_NE(found, mister.end()) << machine.sweepName << " is not in the sweep";
        const Latches ours = Sweep(machine);
        for (const auto& [latch, core] : found->second)
        {
            const auto it = ours.find(latch);
            ASSERT_NE(it, ours.end()) << latch;
            const std::string oursText = Describe(it->second);
            const KnownDifference* known = nullptr;
            for (const KnownDifference& k : kKnownDifferences)
            {
                if (machine.sweepName == std::string(k.machine) && latch == k.latch)
                    known = &k;
            }
            if (known)
            {
                EXPECT_EQ(oursText, known->ours) << latch << ": the known difference changed (" << known->why << ")";
                EXPECT_FALSE(it->second == core) << latch << ": now as the core, drop it from kKnownDifferences";
            }
            else
            {
                EXPECT_TRUE(it->second == core) << latch << ": ours " << oursText << ", the core " << Describe(core);
            }
        }
    }
}
