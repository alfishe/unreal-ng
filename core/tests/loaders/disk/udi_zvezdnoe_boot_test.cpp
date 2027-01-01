#include <gtest/gtest.h>

#include <chrono>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <memory>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "common/filehelper.h"
#include "common/modulelogger.h"
#include "debugger/analyzers/basic-lang/basicencoder.h"
#include "debugger/analyzers/rom-print/screenocr.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/mainloop.h"
#include "emulator/memory/memory.h"
#include "loaders/disk/loader_udi.h"

/// Regression test for: "Zvezdnoe Nasledie.udi - catalog shows in TR-DOS, but following load fails".
/// Full-emulator flow with the user's original UDI: boot Pentagon -> insert disk -> enter TR-DOS ->
/// CAT -> LOAD "boot" (1 sector of BASIC at logical track 14, auto-run line 60, starts the game
/// loader) -> LOAD "BLOK" (3 sectors of BASIC at logical track 0, sectors 10..12).
///
/// The game's loader skips sectors with a multi-sector READ SECTOR (0x9C) that polls only INTRQ. The chip ends it
/// with Record Not Found; the loader never reads that status and goes on, so TR-DOS sees no disk error.
///
/// A port trace records every OUT to the WD1793 register ports (#1F/#3F/#5F/#7F) and the
/// Beta128 system port (#FF), and every IN after the first 0x9C command, so the command stream
/// the ROM issues is captured for diagnostics.

class UdiZvezdnoeBoot_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    std::unique_ptr<DiskImage> _disk;  // an inserted image: the drive only points at it

    void SetUp() override
    {
        MessageCenter::DisposeDefaultMessageCenter();

        // The default Pentagon ships with the TSFM sound slot (2 x YM2203),
        // whose FM cores advance every frame even fully idle - about a
        // quarter of this test's wall time, for output nothing here observes
        // (every assertion is FDC/VRAM state). Stage the same ini with
        // TurboSound=AY instead. The helper returns a bare emulator (not
        // manager-owned), so this fixture OCRs through the public per-cell
        // ScreenOCR API - ocrCurrentScreen() below - instead of
        // ScreenOCR::ocrScreen(emulatorId), which resolves the emulator
        // through EmulatorManager.
        _emulator = EmulatorTestHelper::CreateEmulatorWithTurboSoundKind("Pentagon", TurboSoundKind::AY, LoggerLevel::LogError);
        if (_emulator)
        {
            _context = _emulator->GetContext();

            // Deterministic 48K BASIC boot and test-speed feature defaults,
            // mirroring EmulatorTestHelper::CreateStandardEmulator (the
            // staged ini carries the build's RESET default, and the helper
            // does not apply the standard test tweaks)
            _context->config.reset_rom = RM_SOS;
            _emulator->Reset();
            if (FeatureManager* features = _context->pFeatureManager)
            {
                features->setFeature(Features::kScreenHQ, false);
                features->setFeature(Features::kSoundHQ, false);

                // Every assertion here reads emulated state - ScreenOCR
                // decodes the VRAM page, not the framebuffer - so sound-off
                // is safe: it skips the audio output stage per frame while
                // the chip cores keep advancing (machine state and timing
                // are bit-identical - pinned by
                // TsfmPlayer_Test.CoreHashSameInTurboAndSoundOff)
                features->setFeature(Features::kSoundGeneration, false);
            }

            // Turbo drops the per-frame render cost of a full TR-DOS load flow
            _emulator->EnableTurboMode();
        }
    }

    void TearDown() override
    {
        if (_emulator)
        {
            // Bare emulator (never registered with EmulatorManager): release
            // directly, the same way CreateFmEmulator's failure path does
            _context->pAudioCallback.store(nullptr, std::memory_order_release);
            _context->pAudioManagerObj.store(nullptr, std::memory_order_release);
            _emulator->Release();
            delete _emulator;
            _emulator = nullptr;
        }
        _disk.reset();  // after the emulator: its release ejects the image
        MessageCenter::DisposeDefaultMessageCenter();
    }

    /// OCR the current screen through the public per-cell API. Output format
    /// matches ScreenOCR::ocrScreen(): 24 rows, newline-separated
    std::string ocrCurrentScreen() const
    {
        Memory* memory = _emulator->GetMemory();
        std::string screen;
        screen.reserve(24 * (32 + 1));
        for (int row = 0; row < 24; row++)
        {
            for (int col = 0; col < 32; col++)
            {
                screen += ScreenOCR::ocrCell(memory, row, col);
            }
            screen += '\n';
        }
        return screen;
    }

    static std::string FirstLines(const std::string& screen, size_t lines)
    {
        std::string result;
        size_t count = 0;
        size_t pos = 0;
        while (count < lines && pos < screen.size())
        {
            size_t end = screen.find('\n', pos);
            if (end == std::string::npos)
            {
                end = screen.size();
            }
            std::string line = screen.substr(pos, end - pos);
            if (!line.empty())
            {
                count++;
            }
            result += line + "\n";
            pos = end + 1;
        }
        return result;
    }
};

namespace
{
struct PortEvent
{
    uint64_t t;
    char type;  // 'O' = OUT, 'I' = IN
    uint16_t port;
    uint16_t pc;
    uint8_t value;
    int frame;
};

/// Outcome of one traced LOAD phase
struct PhaseResult
{
    bool sawMultiRead = false;  // A multi-sector READ SECTOR (0x9C) was issued in this phase
    int rnfStatusReads = 0;     // Status reads (#1F) that returned Record Not Found (bit 4)
};

std::string DecodeBeta128(uint8_t value)
{
    char buf[96];
    snprintf(buf, sizeof(buf),
             "drive=%d side=%d reset=%d hlt=%d bits=%02X",
             value & 3,
             (value & 0x10) ? 0 : 1,  // side bit is inverted: bit4=0 -> side 1
             (value & 0x04) ? 0 : 1,
             (value & 0x08) ? 1 : 0,
             value);
    return buf;
}

std::string DecodeCommand(uint8_t value)
{
    if ((value & 0x80) == 0x00)
    {
        static const char* names[] = {"RESTORE", "SEEK", "STEP", "STEP-IN", "STEP-OUT", "TYPE1-5", "TYPE1-6", "TYPE1-7"};
        std::string s = names[(value >> 5) & 0x07];
        if (value & 0x10)
        {
            s += " u";  // update track register
        }
        if (value & 0x04)
        {
            s += " v";  // verify
        }
        return s;
    }
    if ((value & 0xE0) == 0x80)
    {
        std::string s = value & 0x10 ? "READ SECTOR multi" : "READ SECTOR";
        if (value & 0x04)
        {
            s += " +15ms";
        }
        if (value & 0x02)
        {
            s += " +sidecmp";
        }
        if (value & 0x08)
        {
            s += " +side1";
        }
        return s;
    }
    if ((value & 0xE0) == 0xA0)
    {
        std::string s = value & 0x10 ? "WRITE SECTOR multi" : "WRITE SECTOR";
        if (value & 0x02)
        {
            s += " +sidecmp";
        }
        return s;
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "CMD 0x%02X", value);
    return buf;
}
}  // namespace

TEST_F(UdiZvezdnoeBoot_Test, CatThenLoadFiles)
{
    SKIP_UNLESS_LONG();
    if (!_emulator)
    {
        GTEST_SKIP() << "Emulator initialization failed";
    }

    Memory* memory = _context->pMemory;
    auto* mainLoop = reinterpret_cast<MainLoop_CUT*>(_context->pMainLoop);

    // STEP 1: ROM init
    std::string screen;
    for (int i = 0; i < 100; i++)
    {
        mainLoop->RunFrame();
        if ((i + 1) % 5 == 0)
        {
            screen = ocrCurrentScreen();
            if (screen.find("1982") != std::string::npos || screen.find("Sinclair") != std::string::npos)
            {
                break;
            }
        }
    }
    if (screen.empty())
    {
        screen = ocrCurrentScreen();
    }
    std::cout << "[STEP 1] Screen after ROM init:\n" << FirstLines(screen, 4) << "\n";
    ASSERT_TRUE(screen.find("1982") != std::string::npos || screen.find("Sinclair") != std::string::npos)
        << "48K BASIC expected. Got:\n"
        << screen;

    // STEP 2: insert the original UDI (raw MFM track streams, loaded losslessly into the
    // universal track model)
    std::string udiPath = TestPathHelper::GetTestDataPath("loaders/udi/Zvezdnoe Nasledie.udi");
    if (!FileHelper::FileExists(udiPath))
    {
        GTEST_SKIP() << "Test fixture not available: " << udiPath;
    }
    LoaderUDI udiLoader(_context, udiPath);
    ASSERT_TRUE(udiLoader.loadImage()) << "UDI not loaded: " << udiPath;
    _disk.reset(udiLoader.getImage());  // the loader hands its image over

    WD1793* wd1793 = _context->pBetaDisk;
    ASSERT_NE(wd1793, nullptr);
    FDD* fdd = wd1793->getDrive();
    ASSERT_NE(fdd, nullptr);
    fdd->insertDisk(_disk.get());
    std::cout << "[STEP 2] UDI inserted: " << udiPath << "\n";

    // STEP 3: enter TR-DOS
    auto trdosEntry = BasicEncoder::runCommand(_emulator, "RANDOMIZE USR 15616");
    ASSERT_TRUE(trdosEntry.success) << trdosEntry.message;
    for (int i = 0; i < 100; i++)
    {
        mainLoop->RunFrame();
        if ((i + 1) % 5 == 0)
        {
            screen = ocrCurrentScreen();
            if (screen.find("A>") != std::string::npos)
            {
                break;
            }
        }
    }
    if (screen.empty())
    {
        screen = ocrCurrentScreen();
    }
    std::cout << "[STEP 3] Screen after TR-DOS entry:\n" << FirstLines(screen, 6) << "\n";
    ASSERT_TRUE(screen.find("A>") != std::string::npos) << "TR-DOS prompt expected. Got:\n" << screen;

    // STEP 4: port trace (OUTs to WD1793 registers and Beta128 system port).
    // Also captures INs, but only after the first multi-sector READ SECTOR command (0x9C)
    // is observed - that read is the one whose track overrun used to fail with RNF.
    Z80* cpu = _context->pCore->GetZ80();
    ASSERT_NE(cpu, nullptr);

    int currentFrame = 0;
    int lastDiskIoFrame = 0;
    int diskIoEvents = 0;
    std::mutex traceMutex;
    std::vector<PortEvent> trace;    // OUT events
    std::vector<PortEvent> ins;      // IN events, only after CMD 0x9C
    bool captureIns = false;
    cpu->busTraceHook = [cpu, &traceMutex, &trace, &ins, &captureIns, &currentFrame, &lastDiskIoFrame, &diskIoEvents](char type, uint16_t port, uint8_t value)
    {
        uint16_t low = static_cast<uint16_t>(port & 0x00FF);
        if (low != 0x1F && low != 0x3F && low != 0x5F && low != 0x7F && low != 0xFF)
        {
            return;
        }
        std::lock_guard<std::mutex> lock(traceMutex);
        if (type == 'O')
        {
            trace.push_back({cpu->t, 'O', low, cpu->m1_pc, value, currentFrame});
            if (low != 0xFF)
            {
                lastDiskIoFrame = currentFrame;
                diskIoEvents++;
            }
            if (low == 0x1F && value == 0x9C)
            {
                captureIns = true;
            }
        }
        else if (type == 'I' && captureIns && ins.size() < 250000)
        {
            ins.push_back({cpu->t, 'I', low, cpu->m1_pc, value, currentFrame});
        }
    };

    auto dumpTrace = [&traceMutex, &trace](const char* label)
    {
        std::lock_guard<std::mutex> lock(traceMutex);
        std::cout << "--- port trace (" << label << ", " << trace.size() << " events) ---\n";
        for (const auto& e : trace)
        {
            char line[160];
            switch (e.port)
            {
                case 0x1F:
                    snprintf(line, sizeof(line), "t=%-10llu #1F CMD  0x%02X  %s", (unsigned long long)e.t, e.value,
                             DecodeCommand(e.value).c_str());
                    break;
                case 0x3F:
                    snprintf(line, sizeof(line), "t=%-10llu #3F TRK  %d", (unsigned long long)e.t, e.value);
                    break;
                case 0x5F:
                    snprintf(line, sizeof(line), "t=%-10llu #5F SEC  %d", (unsigned long long)e.t, e.value);
                    break;
                case 0x7F:
                    snprintf(line, sizeof(line), "t=%-10llu #7F DATA 0x%02X", (unsigned long long)e.t, e.value);
                    break;
                default:
                    snprintf(line, sizeof(line), "t=%-10llu #FF BETA 0x%02X  %s", (unsigned long long)e.t, e.value,
                             DecodeBeta128(e.value).c_str());
                    break;
            }
            std::cout << line << "\n";
        }
        std::cout << "--- end trace ---\n";
    };

    auto runTrdosCommand = [&](const std::string& command, int maxFrames,
                               std::function<bool(int framesInCmd, std::string& lastOcr)> isDone = nullptr) -> std::string
    {
        diskIoEvents = 0;
        lastDiskIoFrame = 0;
        auto result = BasicEncoder::injectToTRDOS(memory, command);
        EXPECT_TRUE(result.success) << result.message;
        BasicEncoder::injectEnter(memory);
        std::string last;
        for (int i = 0; i < maxFrames; i++)
        {
            mainLoop->RunFrame();
            currentFrame++;
            int framesInCmd = i + 1;
            if (isDone && isDone(framesInCmd, last))
            {
                break;
            }
        }
        if (last.empty())
        {
            last = ocrCurrentScreen();
        }
        return last;
    };

    // Every phase starts from a clean trace slate. The verbose dumps only
    // run on the failing path: vfprintf-ing the full trace costs ~10% of the
    // test on a green run and the diagnostics are only needed when red
    auto resetTrace = [&traceMutex, &trace, &ins, &captureIns]()
    {
        std::lock_guard<std::mutex> lock(traceMutex);
        trace.clear();
        ins.clear();
        captureIns = false;
    };

    // STEP 5: CAT (control - must work per user report)
    resetTrace();
    std::string catScreen = runTrdosCommand("CAT", 600, [&](int f, std::string& lastOcr) {
        if (f >= 20 && f % 5 == 0)
        {
            lastOcr = ocrCurrentScreen();
            if (lastOcr.find("BLOK") != std::string::npos && lastOcr.find("A>") != std::string::npos)
            {
                return true;
            }
        }
        return false;
    });
    std::cout << "[STEP 5] CAT screen:\n" << catScreen << "\n";
    bool catOk = catScreen.find("BLOK") != std::string::npos;
    EXPECT_TRUE(catOk) << "Catalog should list BLOK";
    if (HasFailure())
    {
        dumpTrace("CAT");
    }
    resetTrace();

    // Compute the phase outcome for the regression assertions below. Silent
    // by design: the verbose dumps only run when a phase fails its assertions.
    auto analyzePhase = [&traceMutex, &trace, &ins]() -> PhaseResult
    {
        std::lock_guard<std::mutex> lock(traceMutex);
        PhaseResult result;
        for (const auto& e : trace)
        {
            if (e.port == 0x1F && e.value == 0x9C)
            {
                result.sawMultiRead = true;
                break;
            }
        }
        // Every status read (#1F) must be free of Record Not Found (bit 4): TR-DOS would see a disk error
        for (const auto& e : ins)
        {
            if (e.port == 0x1F && (e.value & 0x10))
            {
                result.rnfStatusReads++;
            }
        }
        return result;
    };

    // Dump one LOAD phase: OUT aggregates, raw window around the first 0x9C command,
    // and the IN events captured after it (what the ROM polled / read).
    auto printPhaseDiagnostics = [&traceMutex, &trace, &ins](const char* label)
    {
        std::lock_guard<std::mutex> lock(traceMutex);

        // Aggregate OUT events by (pc, port, value)
        std::cout << "--- OUT aggregates (" << label << ", " << trace.size() << " events) ---\n";
        std::map<std::string, int> outAgg;
        for (const auto& e : trace)
        {
            char key[48];
            snprintf(key, sizeof(key), "pc=%04X port=%02X val=%02X", e.pc, e.port, e.value);
            outAgg[key]++;
        }
        for (const auto& kv : outAgg)
        {
            std::cout << "  " << kv.first << "  x" << kv.second << "\n";
        }

        // Raw window around the first 0x9C command
        size_t idx9C = trace.size();
        for (size_t i = 0; i < trace.size(); i++)
        {
            if (trace[i].port == 0x1F && trace[i].value == 0x9C)
            {
                idx9C = i;
                break;
            }
        }
        std::cout << "--- raw OUT window around CMD 0x9C (index " << idx9C << ") ---\n";
        for (size_t i = (idx9C > 6 ? idx9C - 6 : 0); i < trace.size() && i < idx9C + 25; i++)
        {
            const auto& e = trace[i];
            std::cout << "  t=" << e.t << " OUT #" << std::hex << std::uppercase << e.port << std::dec
                      << " val=0x" << std::hex << std::setw(2) << std::setfill('0') << (int)e.value << std::dec
                      << " pc=" << std::hex << std::uppercase << e.pc << std::dec << "\n";
        }

        // IN events captured after CMD 0x9C: raw head + aggregates
        std::cout << "--- IN events after CMD 0x9C (" << ins.size() << " captured) ---\n";
        size_t rawCount = ins.size() < 100 ? ins.size() : 100;
        for (size_t i = 0; i < rawCount; i++)
        {
            const auto& e = ins[i];
            std::cout << "  t=" << e.t << " IN  #" << std::hex << std::uppercase << e.port << std::dec
                      << " val=0x" << std::hex << std::setw(2) << std::setfill('0') << (int)e.value << std::dec
                      << " pc=" << std::hex << std::uppercase << e.pc << std::dec << "\n";
        }
        std::map<std::string, int> inAgg;
        for (const auto& e : ins)
        {
            char key[48];
            snprintf(key, sizeof(key), "pc=%04X port=%02X val=%02X", e.pc, e.port, e.value);
            inAgg[key]++;
        }
        std::cout << "--- IN aggregates (top 40 of " << inAgg.size() << " distinct) ---\n";
        size_t shown = 0;
        for (const auto& kv : inAgg)
        {
            std::cout << "  " << kv.first << "  x" << kv.second << "\n";
            if (++shown >= 40)
            {
                break;
            }
        }
    };

    // STEP 6: LOAD "boot" - 1 sector of BASIC at logical track 14 sector 10. The program
    // auto-runs (line 60) and starts the game's own loader.
    resetTrace();
    std::string bootScreen = runTrdosCommand("LOAD \"boot\"", 400, [&](int /*f*/, std::string&) {
        return diskIoEvents > 20 && lastDiskIoFrame > 0 && (currentFrame - lastDiskIoFrame >= 25);
    });
    std::cout << "[STEP 6] LOAD \"boot\" screen:\n" << FirstLines(bootScreen, 8) << "\n";
    bool bootOk = bootScreen.find("Retry") == std::string::npos && bootScreen.find("Abort") == std::string::npos;
    std::cout << "[STEP 6] LOAD \"boot\" -> " << (bootOk ? "no error prompt" : "ERROR prompt") << "\n";
    PhaseResult bootPhase = analyzePhase();
    EXPECT_TRUE(bootOk) << "LOAD \"boot\" ended with a TR-DOS error prompt";
    EXPECT_EQ(bootPhase.rnfStatusReads, 0) << "READ SECTOR must not report Record Not Found";
    if (HasFailure())
    {
        printPhaseDiagnostics("LOAD boot");
    }
    resetTrace();

    // Back to TR-DOS prompt before the next command
    for (int i = 0; i < 20; i++)
    {
        mainLoop->RunFrame();
    }

    // STEP 7: LOAD "BLOK" - 3 consecutive sectors of BASIC at logical track 0 sectors 10..12.
    // The game's loader skips sectors with a multi-sector READ (0x9C) that runs to the end of
    // the track - the exact command that used to fail with RNF.
    resetTrace();
    int multiReadEndFrame = 0;
    size_t insScanned = 0;
    auto multiReadEnded = [&]() {
        std::lock_guard<std::mutex> lock(traceMutex);
        for (; multiReadEndFrame == 0 && insScanned < ins.size(); insScanned++)
            if (ins[insScanned].port == 0xFF && (ins[insScanned].value & 0x80))
                multiReadEndFrame = ins[insScanned].frame;
        return multiReadEndFrame != 0;
    };
    std::string blokScreen = runTrdosCommand("LOAD \"BLOK\"", 900, [&](int f, std::string& lastOcr) {
        // The multi-sector read is the last command of the load: look only once it has ended and been handled
        if (!captureIns || !multiReadEnded() || currentFrame - multiReadEndFrame < 50)
        {
            return false;
        }
        if (f % 25 == 0)
        {
            lastOcr = ocrCurrentScreen();
            bool hasGfx = lastOcr.find("??????") != std::string::npos;
            return hasGfx;
        }
        return false;
    });
    std::cout << "[STEP 7] LOAD \"BLOK\" screen:\n" << FirstLines(blokScreen, 8) << "\n";
    bool blokOk = blokScreen.find("Retry") == std::string::npos && blokScreen.find("Abort") == std::string::npos;
    std::cout << "[STEP 7] LOAD \"BLOK\" -> " << (blokOk ? "no error prompt" : "ERROR prompt") << "\n";
    PhaseResult blokPhase = analyzePhase();
    EXPECT_TRUE(blokOk) << "LOAD \"BLOK\" ended with a TR-DOS error prompt";
    EXPECT_TRUE(blokPhase.sawMultiRead) << "The game's loader issues a multi-sector READ SECTOR (0x9C)";
    EXPECT_NE(multiReadEndFrame, 0) << "the multi-sector read ended";
    EXPECT_EQ(blokPhase.rnfStatusReads, 0) << "TR-DOS must not see Record Not Found";
    if (HasFailure())
    {
        printPhaseDiagnostics("LOAD BLOK");
    }

    // The game renders graphics - ScreenOCR decodes them as runs of '?' (unknown glyphs),
    // while a failed load leaves a plain TR-DOS text screen behind
    EXPECT_NE(blokScreen.find("??????"), std::string::npos)
        << "Game graphics expected on screen after loading. Got:\n"
        << blokScreen;

    cpu->busTraceHook = nullptr;
}
