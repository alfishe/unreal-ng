// The host machine's execution, pinned: every shipped model boots its ROM and
// runs a demo, in fast and in debug mode, and must end in exactly the state
// recorded before the memory-interface selector and the host bus overlay slot
// were introduced (neogs-zxdma-design.md §5.2-§5.3, §8.1).
//
// Fast and debug mode must also agree with each other: the debug memory path
// adds tracking only, never behaviour.
//
// To re-record after an intended change of host behaviour (timing, a model's
// memory map), run with UNREALNG_RECORD_CORE_GOLDEN=1 and paste the printed
// table below.
//
// Long tier: every row (11 runs x 2 modes x 150 frames, ~4 s). The default run
// checks two rows, the 48K boot and the Pentagon demo snapshot, in both modes
// (~0.7 s); recording always runs every row.

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "base/featuremanager.h"
#include "debugger/ttd/machinestatehash.h"
#include "debugger/ttd/ttdcheckpoint.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"
#include "emulator/ports/models/portdecoder_atm3.h"
#include "emulator/ports/models/portdecoder_scorpion256.h"

namespace
{
struct Golden
{
    const char* model;
    const char* snapshot; // run after the boot, or nullptr
    uint64_t ramHash;
    uint64_t cpuHash;
    uint64_t tStates;
};

// Re-recorded 2026-09-30 when the runs switched from srand(0x4E47) power-on
// noise to zeroed power-on RAM ([MISC] RAMPowerOn=ZERO). Only the RAM hashes
// of machines whose ROM keeps screen pages 5 / 7 moved, plus the ATM3 CPU
// state (BaseConf reads that RAM while it boots); T-states and every other
// CPU state are unchanged. Earlier history: rows moved with master's changes
// to the machines themselves (contention, Profi/ATM ports, ZX-Evo BaseConf,
// the ATM IDE board status on the #7FFD class), not with the devices tested
// SCORPION / PROFSCORP / PROFI3 CPU hashes re-recorded 2026-11-15 (Q latch per instruction class, qregister.h): the
// runs end with Q = 0x08 where it was 0. With Q = 0 the state hashes to the old value: every other register, the RAM
// and the T-states are unchanged
const Golden kGolden[] = {
    {"48K", nullptr, 0xF6F7645FFB8D32EEull, 0x30CF0C783D0E991Full, 10483200ull},
    {"128k", nullptr, 0xEA31963B89AC26CDull, 0x99282911875249E1ull, 10636200ull},
    {"PLUS3", nullptr, 0x190BA788495BE1C7ull, 0x2A4FE2DFB3C7F009ull, 10636200ull},
    {"PENTAGON", nullptr, 0xDF565E9821C0C00Eull, 0x0AF8E05A04352BC0ull, 10752000ull},
    {"PENTAGON", "testdata/loaders/sna/eyeache1.sna", 0xBE8FEFDC569D139Aull, 0xE0C7CB5F6C6AB285ull, 10752000ull},
    {"SCORPION", nullptr, 0xF60D982DD39FBB7Aull, 0x95209FA30E059FD0ull, 10483200ull},
    {"PROFSCORP", nullptr, 0xF60D982DD39FBB7Aull, 0x95209FA30E059FD0ull, 10483200ull},
    // PROFI re-recorded 2026-10-02 (branch profi-v3-v5): the v5 board's video WAIT (ProfiWaitOverlay). PROFI3 runs
    // the v3 Kramis BIOS without waits; its CPU state matches the old PROFI row, which had no waits either
    {"PROFI", nullptr, 0xE41159B56042B338ull, 0x2581F3CF0B41E279ull, 10483200ull},
    {"PROFI3", nullptr, 0x91D5D8DF4122FD05ull, 0x95209FA30E059FD0ull, 10483200ull},
    {"ATM710", nullptr, 0x32E968D662FA8C22ull, 0xE983E879C9C60C20ull, 10483200ull},   // 2026-10-01: the v7.xx keyboard controller (v4.1) answers IN #FE
    // ATM3 re-recorded 2026-09-30 (branch not-modeled-waits): its BIOS runs at 14 MHz, where the DRAM's cache
    // misses now wait (EvoTurboOverlay, docs/inprogress/2026-09-29-machine-waits)
    // ATM3 re-recorded 2026-10-01 (E8): the BIOS enters TR-DOS through #3Dxx, where the FPGA holds the clock
    // 4 fclk (tdd-e8-wrprot-font-pal444-dosstall.md C-10). Checked by switching the stall off: the old row returns
    // ATM3 re-recorded 2026-10-01 again (E8b): the clock select is taken over at the next M1 refresh (zclock.v
    // int_turbo), not at the next frame; #FE bit 5 reads 0, #FF bit 5 reads 1; and Emulator::RunNFrames now counts
    // frames of emulated time across a mid-run clock switch. The T-states are 150 frames of 69888 now, like the 48K
    // row; the earlier ATM3 rows counted fewer because the 14 MHz switch shortened the run
    // ATM3 re-recorded 2026-10-02 (mouse-manager M3): the mouse ports read the AVR's PS/2 mouse registers
    // (found: X = 0, Y = 1) instead of the Kempston interface's power-on 31 / 85; T-states unchanged
    // ATM3 re-recorded 2026-10-04: the frozen RTC (SetFixedTime) now shows the instant's UTC wall time on every
    // host instead of the host's local time; BaseConf copies the clock into RAM, so only the RAM hash moved (the
    // old row held 07:00:30, recorded on a UTC-5 machine; Linux CI in UTC got 12:00:30)
    // ATM3 re-recorded 2026-11-14 (6de779c75): blank NVRAM starts with the ERS's floppy-boot settings (virtual
    // drive on D, CRC valid), so the BIOS no longer writes its CMOS defaults
    {"ATM3", nullptr, 0xD3A08B0FD4AF61FFull, 0x2885BC238A755433ull, 10483200ull},
    // TSL (TS-Conf): no row yet - the boot is covered by tsconf_boot_test (BOOT-1/2).
};

constexpr unsigned kFrames = 150;

struct Result
{
    bool created = false;
    uint64_t ramHash = 0, cpuHash = 0, tStates = 0;
};

Result run(const Golden& g, bool debug)
{
    Result r;
    // Every run starts from the same RAM: zero instead of the power-on noise
    // from the process-wide rand()
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(g.model, LoggerLevel::LogError, RamPowerOn::Zero);
    if (!emulator)
        return r;
    r.created = true;
    EmulatorContext* ctx = emulator->GetContext();
    // Real-time clocks read the host's wall clock: freeze them, as the
    // Scorpion and ZX-Evo boot tests do
    if (ctx->config.mem_model == MM_ATM3)
        static_cast<PortDecoder_ATM3*>(ctx->pPortDecoder)->GetRtc().SetFixedTime(1767268830);
    if (ctx->config.mem_model == MM_SCORP || ctx->config.mem_model == MM_PROFSCORP)
        static_cast<PortDecoder_Scorpion256*>(ctx->pPortDecoder)->GetRtc().SetFixedTime(1767268830);
    ctx->pFeatureManager->setFeature(Features::kDebugMode, debug);
    ctx->pMemory->UpdateFeatureCache();
    if (g.snapshot)
    {
        emulator->RunNFrames(50); // past the ROM's own start-up
        EXPECT_TRUE(emulator->LoadSnapshot((TestPathHelper::FindProjectRoot() / g.snapshot).string())) << g.snapshot;
    }
    emulator->RunNFrames(kFrames);

    const size_t ramBytes = static_cast<size_t>(ctx->config.ramsize) * 1024u;
    r.ramHash = ttd::HashBytes(ctx->pMemory->RAMBase(), ramBytes);
    const ttd::TTDCpuState cpu = ttd::CaptureCpuState(*static_cast<const Z80State*>(ctx->pCore->GetZ80()));
    r.cpuHash = ttd::HashBytes(reinterpret_cast<const uint8_t*>(&cpu), sizeof cpu);
    r.tStates = ctx->emulatorState.t_states;
    EmulatorTestHelper::CleanupEmulator(emulator);
    return r;
}
} // namespace

TEST(CoreGolden, EveryModelRunsExactlyAsRecordedInFastAndDebugMode)
{
    const bool record = std::getenv("UNREALNG_RECORD_CORE_GOLDEN") != nullptr;
    const bool everyRow = record || TestTier::Long();
    for (const Golden& g : kGolden)
    {
        // Default run: a plain ROM boot and a demo run from a snapshot
        const bool sampled = (std::string(g.model) == "48K" && !g.snapshot) ||
                             (std::string(g.model) == "PENTAGON" && g.snapshot);
        if (!everyRow && !sampled)
            continue;
        const std::string what = std::string(g.model) + (g.snapshot ? std::string(" + ") + g.snapshot : "");
        SCOPED_TRACE(what);
        const Result fast = run(g, false);
        const Result debug = run(g, true);
        ASSERT_TRUE(fast.created) << "model not creatable in this build";

        EXPECT_EQ(debug.ramHash, fast.ramHash) << "debug mode changed the RAM";
        EXPECT_EQ(debug.cpuHash, fast.cpuHash) << "debug mode changed the CPU state";
        EXPECT_EQ(debug.tStates, fast.tStates) << "debug mode changed the timing";

        if (record)
        {
            printf("    {\"%s\", %s%s%s, 0x%016llXull, 0x%016llXull, %lluull},\n", g.model, g.snapshot ? "\"" : "",
                   g.snapshot ? g.snapshot : "nullptr", g.snapshot ? "\"" : "", static_cast<unsigned long long>(fast.ramHash),
                   static_cast<unsigned long long>(fast.cpuHash), static_cast<unsigned long long>(fast.tStates));
            continue;
        }
        EXPECT_EQ(fast.ramHash, g.ramHash) << "RAM differs from the recorded run";
        EXPECT_EQ(fast.cpuHash, g.cpuHash) << "CPU state differs from the recorded run";
        EXPECT_EQ(fast.tStates, g.tStates) << "T-state count differs from the recorded run";
    }
}
