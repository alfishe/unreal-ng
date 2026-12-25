#include "stdafx.h"
#include "pch.h"

#include "_helpers/testpathhelper.h"
#include <base/featuremanager.h>
#include <emulator/ports/models/portdecoder_pentagon128.h>
#include <emulator/ports/portdecoder.h>
#include <emulator/ports/portdiagrecorder.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <atomic>
#include <thread>
#include <vector>

/// Tests for the Port Diagnostic Recorder (runtime feature "porttrace").
/// Design: docs/inprogress/2026-08-24-diagnostic-observability/

/// region <Helpers>

namespace
{
    /// Minimal PortDevice stand-in so hadHandler / wasDecoded flags can be observed
    class MockPortDevice final : public PortDevice
    {
    public:
        uint8_t portDeviceInMethod(uint16_t port) override
        {
            inPorts.push_back(port);
            return inValue;
        }

        void portDeviceOutMethod(uint16_t port, uint8_t value) override
        {
            outPorts.emplace_back(port, value);
        }

        uint8_t inValue = 0x42;
        std::vector<uint16_t> inPorts;
        std::vector<std::pair<uint16_t, uint8_t>> outPorts;
    };
}

/// endregion </Helpers>

/// region <Fixture>

class PortTrace_Test : public ::testing::Test
{
protected:
    EmulatorContext* _context = nullptr;
    PortDecoder_Pentagon128* _portDecoder = nullptr;
    FeatureManager* _featureManager = nullptr;

    void SetUp() override
    {
        _context = new EmulatorContext(LoggerLevel::LogError);
        _portDecoder = new PortDecoder_Pentagon128(_context);
        _featureManager = new FeatureManager(_context);
        _context->pFeatureManager = _featureManager;
        _context->pPortDecoder = _portDecoder;
    }

    void TearDown() override
    {
        _context->pPortDecoder = nullptr;
        _context->pFeatureManager = nullptr;

        delete _portDecoder;
        _portDecoder = nullptr;
        delete _featureManager;
        _featureManager = nullptr;
        delete _context;
        _context = nullptr;
    }

    /// Enable the porttrace feature (FeatureManager cascade instantiates the recorder)
    PortDiagnosticRecorder* enablePortTrace()
    {
        EXPECT_TRUE(_featureManager->setFeature(Features::kPortTrace, true));
        PortDiagnosticRecorder* recorder = _portDecoder->getPortTraceRecorder();
        EXPECT_NE(recorder, nullptr);
        return recorder;
    }
};

/// endregion </Fixture>

/// region <Feature gating>

TEST_F(PortTrace_Test, FeatureRegisteredWithCorrectMetadata)
{
    auto features = _featureManager->listFeatures();
    auto it = std::find_if(features.begin(), features.end(),
                           [](const FeatureManager::FeatureInfo& f) { return f.id == Features::kPortTrace; });
    ASSERT_NE(it, features.end()) << "porttrace feature must be registered";

    EXPECT_EQ(it->alias, Features::kPortTraceAlias) << "alias must be 'pt'";
    EXPECT_EQ(it->category, Features::kCategoryDebug);
    EXPECT_FALSE(it->enabled) << "must be OFF by default";
}

TEST_F(PortTrace_Test, RecorderNotInstantiatedWhileFeatureOff)
{
    // Default state: feature off, no recorder, no buffer memory
    EXPECT_EQ(_portDecoder->getPortTraceRecorder(), nullptr);

    // I/O works normally with the feature off
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1234);
    uint8_t result = _portDecoder->DecodePortIn(0x7FFE, 0x1234);
    (void)result;

    EXPECT_EQ(_portDecoder->getPortTraceRecorder(), nullptr);
}

TEST_F(PortTrace_Test, FeatureToggleInstantiatesAndReleasesRecorder)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    ASSERT_NE(recorder, nullptr);

    // Toggle off mid-run: recorder released, subsequent I/O must not crash
    ASSERT_TRUE(_featureManager->setFeature(Features::kPortTrace, false));
    EXPECT_EQ(_portDecoder->getPortTraceRecorder(), nullptr);

    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1234);

    // Toggle on again: the same recorder, its buffer empty
    recorder = enablePortTrace();
    ASSERT_NE(recorder, nullptr);
    EXPECT_EQ(recorder->eventCount(), 0u);
}

/// The recorder a thread obtained stays valid: switching the feature off and
/// on, and changing any other feature (every change reaches UpdateFeatureCache),
/// keeps the same object. Deleting and re-creating it there left the emulator
/// thread and automation handlers with a dangling pointer (ASan: use-after-free
/// in PortDiagnosticRecorder::start after the UI toggled the HUD feature)
TEST_F(PortTrace_Test, RecorderObjectSurvivesFeatureChanges)
{
    PortDiagnosticRecorder* first = enablePortTrace();
    ASSERT_NE(first, nullptr);
    first->start();
    _portDecoder->DecodePortOut(0xFFFD, 0x07, 0x8000);
    EXPECT_EQ(first->eventCount(), 1u);

    ASSERT_TRUE(_featureManager->setFeature(Features::kHud, true));
    ASSERT_TRUE(_featureManager->setFeature(Features::kHud, false));
    EXPECT_EQ(_portDecoder->getPortTraceRecorder(), first) << "another feature's change must not replace it";

    ASSERT_TRUE(_featureManager->setFeature(Features::kPortTrace, false));
    EXPECT_FALSE(first->isCapturing()) << "switch-off stops capture";
    EXPECT_EQ(first->eventCount(), 0u) << "and frees the buffer";
    first->start();  // a stale holder may still call in: harmless, nothing is recorded while off
    _portDecoder->DecodePortOut(0xFFFD, 0x07, 0x8000);
    EXPECT_EQ(first->eventCount(), 0u);

    PortDiagnosticRecorder* again = enablePortTrace();
    EXPECT_EQ(again, first) << "the same object comes back";
}

/// Feature changes from several threads while the emulator thread records:
/// the lifecycle is serialized and the recorder never goes away under a user.
/// Under AddressSanitizer this caught the use-after-free; without it the test
/// still checks that every pointer handed out is the one live recorder.
/// ~100 ms, over the 50 ms budget: three real threads have to interleave for
/// the race to be exercised at all
TEST_F(PortTrace_Test, ConcurrentFeatureChangesKeepOneRecorder)
{
    std::atomic<bool> stop{false};
    std::atomic<int> mismatches{0};
    PortDiagnosticRecorder* expected = enablePortTrace();
    ASSERT_NE(expected, nullptr);

    std::thread emulatorThread([&]() {
        while (!stop.load())
            _portDecoder->DecodePortOut(0xFFFD, 0x07, 0x8000);
    });
    std::thread automationThread([&]() {
        for (int i = 0; i < 60; i++)
        {
            if (PortDiagnosticRecorder* r = _portDecoder->getPortTraceRecorder())
            {
                if (r != expected)
                    mismatches++;
                r->start();
                (void)r->getLast(16);
                r->stop();
            }
        }
    });
    std::thread uiThread([&]() {
        for (int i = 0; i < 60; i++)
        {
            _featureManager->setFeature(Features::kHud, (i & 1) != 0);
            _featureManager->setFeature(Features::kPortTrace, (i % 7) != 0);
        }
        _featureManager->setFeature(Features::kPortTrace, true);
    });
    uiThread.join();
    automationThread.join();
    stop.store(true);
    emulatorThread.join();

    EXPECT_EQ(mismatches.load(), 0);
    EXPECT_EQ(_portDecoder->getPortTraceRecorder(), expected);
}

TEST_F(PortTrace_Test, NoCaptureWhileSessionStopped)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();

    // Feature on but no start(): nothing recorded
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1234);
    EXPECT_EQ(recorder->eventCount(), 0u);
    EXPECT_EQ(recorder->getSessionState(), PortTraceSessionState::Stopped);
}

/// endregion </Feature gating>

/// region <Event capture and disposition>

TEST_F(PortTrace_Test, SingleEventPerOutOperation)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    // Inline-handled port (FFFD has no registered handler here but decodes via rule 0)
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1234);

    ASSERT_EQ(recorder->eventCount(), 1u) << "exactly ONE event per I/O operation";

    PortTraceEvent event = recorder->getAll()[0];
    EXPECT_EQ(event.rawPort, 0xFFFD);
    EXPECT_EQ(event.decodedPort, 0xFFFD);
    EXPECT_EQ(event.value, 0xFE);
    EXPECT_EQ(event.pc, 0x1234);
    EXPECT_TRUE(event.isOut());
    EXPECT_EQ(event.decodeRuleIndex, 0) << "FFFD is rule #0 in the Pentagon decode table";
    EXPECT_EQ(event.deviceId, PortDeviceId::AY_FFFD);
    EXPECT_FALSE(event.hadHandler()) << "no AY device registered in this fixture";
}

TEST_F(PortTrace_Test, AyMirrorResolvedWithRawPortPreserved)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    // 0xFEFD is an alias of #FFFD (A15=1, A14=1, A1=0)
    _portDecoder->DecodePortOut(0xFEFD, 0xFE, 0x2000);

    ASSERT_EQ(recorder->eventCount(), 1u);
    PortTraceEvent event = recorder->getAll()[0];
    EXPECT_EQ(event.rawPort, 0xFEFD) << "raw bus value must be preserved";
    EXPECT_EQ(event.decodedPort, 0xFFFD) << "mirror must resolve to the canonical port";
    EXPECT_EQ(event.deviceId, PortDeviceId::AY_FFFD);
}

TEST_F(PortTrace_Test, InlineHandledInKeyboardRead)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    // IN from #7FFE (a keyboard row) is handled inline by the decoder
    _portDecoder->DecodePortIn(0x7FFE, 0x3000);

    ASSERT_EQ(recorder->eventCount(), 1u) << "inline handling must not double-record";
    PortTraceEvent event = recorder->getAll()[0];
    EXPECT_FALSE(event.isOut());
    EXPECT_EQ(event.decodedPort, 0x00FE);
    EXPECT_EQ(event.decodeRuleIndex, 3) << "FE is rule #3 in the Pentagon decode table";
    EXPECT_TRUE(event.wasHandledInline());
    EXPECT_TRUE(event.wasDecoded());
    EXPECT_EQ(event.deviceId, PortDeviceId::ULA_FE);
}

/// #7FFD is write-only: an IN on its decode is recorded as the hardware serves it, the ULA's (keyboard) on an even
/// address, nobody's on an odd one
TEST_F(PortTrace_Test, AnInOnTheWriteOnly7FFDIsRecordedAsTheHardwareServesIt)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    _portDecoder->DecodePortIn(0x7FFD, 0x3000);
    _portDecoder->DecodePortIn(0x7FFC, 0x3000);

    ASSERT_EQ(recorder->eventCount(), 2u);
    const PortTraceEvent odd = recorder->getAll()[0];
    EXPECT_EQ(odd.decodedPort, 0x0000) << "unmapped signature";
    EXPECT_EQ(odd.decodeRuleIndex, PortTraceRule::kNoMatch);
    EXPECT_FALSE(odd.wasDecoded());
    EXPECT_EQ(odd.deviceId, PortDeviceId::None);

    const PortTraceEvent even = recorder->getAll()[1];
    EXPECT_EQ(even.decodedPort, 0x00FE);
    EXPECT_EQ(even.decodeRuleIndex, 3) << "the FE row";
    EXPECT_TRUE(even.wasDecoded());
    EXPECT_EQ(even.deviceId, PortDeviceId::ULA_FE);
}

TEST_F(PortTrace_Test, UnmappedPortRecordedAsUnmapped)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    // 0x0001 matches no Pentagon decode rule (odd address, no BDI/AY/COVOX pattern)
    _portDecoder->DecodePortOut(0x0001, 0x55, 0x4000);

    ASSERT_EQ(recorder->eventCount(), 1u);
    PortTraceEvent event = recorder->getAll()[0];
    EXPECT_EQ(event.rawPort, 0x0001);
    EXPECT_EQ(event.decodedPort, 0x0000) << "unmapped signature";
    EXPECT_EQ(event.decodeRuleIndex, PortTraceRule::kNoMatch);
    EXPECT_EQ(event.deviceId, PortDeviceId::None);
    EXPECT_FALSE(event.wasDecoded());
    EXPECT_FALSE(event.hadHandler());
}

TEST_F(PortTrace_Test, Beta128GateRecordedWithTrdosState)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();

    MockPortDevice fdc;
    for (uint16_t port : {0x001F, 0x003F, 0x005F, 0x007F, 0x00FF})
        _portDecoder->RegisterPortHandler(port, &fdc);

    // TR-DOS inactive: FDC off the bus, writes gated
    _context->emulatorState.flags &= ~CF_TRDOS;
    recorder->start();
    _portDecoder->DecodePortOut(0x001F, 0x88, 0x3D00);

    ASSERT_EQ(recorder->eventCount(), 1u);
    PortTraceEvent gated = recorder->getAll()[0];
    EXPECT_EQ(gated.decodedPort, 0x0000) << "gate drops the decode";
    EXPECT_TRUE(gated.wasBeta128Gated());
    EXPECT_FALSE(gated.cfTrdosActive()) << "trace must show WHY the gate fired";
    EXPECT_TRUE(fdc.outPorts.empty()) << "gated write must not reach the FDC";

    // TR-DOS active: same write goes through, BDI fallback rule attributes it
    _context->emulatorState.flags |= CF_TRDOS;
    recorder->start();  // restart clears the buffer
    _portDecoder->DecodePortOut(0x001F, 0x88, 0x3D00);

    ASSERT_EQ(recorder->eventCount(), 1u);
    PortTraceEvent served = recorder->getAll()[0];
    EXPECT_EQ(served.decodedPort, 0x001F);
    EXPECT_EQ(served.decodeRuleIndex, PortTraceRule::kBdiFallback);
    EXPECT_FALSE(served.wasBeta128Gated());
    EXPECT_TRUE(served.cfTrdosActive());
    EXPECT_TRUE(served.hadHandler());
    EXPECT_EQ(served.deviceId, PortDeviceId::WD1793_Status);
    ASSERT_EQ(fdc.outPorts.size(), 1u);
}

TEST_F(PortTrace_Test, HandlerAttributionForRegisteredDevice)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();

    MockPortDevice ay;
    _portDecoder->RegisterPortHandler(0xFFFD, &ay);
    _portDecoder->RegisterPortHandler(0xBFFD, &ay);

    recorder->start();

    // TurboSound chip-select sequence: (FFFD, 0xFE) -> (FFFD, 0x08) -> (BFFD, 0x20)
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x8000);
    _portDecoder->DecodePortOut(0xFFFD, 0x08, 0x8005);
    _portDecoder->DecodePortOut(0xBFFD, 0x20, 0x800A);

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 3u) << "ordered sequence, no drops, no duplicates";

    EXPECT_EQ(events[0].decodedPort, 0xFFFD);
    EXPECT_EQ(events[0].value, 0xFE);
    EXPECT_TRUE(events[0].hadHandler());
    EXPECT_TRUE(events[0].wasDecoded());

    EXPECT_EQ(events[1].decodedPort, 0xFFFD);
    EXPECT_EQ(events[1].value, 0x08);

    EXPECT_EQ(events[2].decodedPort, 0xBFFD);
    EXPECT_EQ(events[2].value, 0x20);
    EXPECT_EQ(events[2].deviceId, PortDeviceId::AY_BFFD);

    ASSERT_EQ(ay.outPorts.size(), 3u) << "all writes reached the device exactly once";
}

/// endregion </Event capture and disposition>

/// region <Filtering>

TEST_F(PortTrace_Test, CompoundIncludeRuleIsAndWithinOrAcross)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();

    // Handler needed: PeripheralPortIn's no-handler warning path requires pCore,
    // which this lightweight test context does not create
    MockPortDevice ay;
    _portDecoder->RegisterPortHandler(0xFFFD, &ay);

    // include { port=FFFD AND direction=OUT } — compound rule
    PortTraceFilterRule rule;
    rule.decodedPort = 0xFFFD;
    rule.directionOut = true;
    recorder->addIncludeRule(rule);

    recorder->start();
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1000);  // matches (port AND out)
    _portDecoder->DecodePortIn(0xFFFD, 0x1000);         // rejected (IN)
    _portDecoder->DecodePortOut(0x0001, 0x55, 0x1000);  // rejected (other port)

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].decodedPort, 0xFFFD);
    EXPECT_TRUE(events[0].isOut());
    EXPECT_EQ(recorder->totalFiltered(), 2u);
}

TEST_F(PortTrace_Test, ExcludeAlwaysWinsOverInclude)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();

    // Empty include = everything; exclude all INs
    PortTraceFilterRule noIns;
    noIns.directionOut = false;
    recorder->addExcludeRule(noIns);

    recorder->start();
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1000);
    _portDecoder->DecodePortIn(0x7FFE, 0x1000);

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].isOut());
}

TEST_F(PortTrace_Test, UnmappedOnlyFilter)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->presetUnmapped();

    recorder->start();
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1000);  // decoded — rejected
    _portDecoder->DecodePortOut(0x0001, 0x55, 0x2000);  // unmapped — recorded

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].rawPort, 0x0001);
    EXPECT_EQ(events[0].decodedPort, 0x0000);
}

TEST_F(PortTrace_Test, LiveFilterReconfigurationWhileCapturing)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    _portDecoder->DecodePortOut(0x0001, 0x11, 0x1000);  // recorded (no filter yet)

    // Narrow the filter WITHOUT stopping — earlier events stay in the buffer
    PortTraceFilterRule onlyFffd;
    onlyFffd.decodedPort = 0xFFFD;
    recorder->addIncludeRule(onlyFffd);

    _portDecoder->DecodePortOut(0x0001, 0x22, 0x1000);  // now rejected
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1000);  // recorded

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 2u) << "pre-change events preserved, filter applies to new events only";
    EXPECT_EQ(events[0].value, 0x11);
    EXPECT_EQ(events[1].decodedPort, 0xFFFD);
}

TEST_F(PortTrace_Test, PresetAyOnly)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->presetAyOnly();

    recorder->start();
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1000);
    _portDecoder->DecodePortOut(0xBFFD, 0x20, 0x1000);
    _portDecoder->DecodePortOut(0x0001, 0x55, 0x1000);

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].decodedPort, 0xFFFD);
    EXPECT_EQ(events[1].decodedPort, 0xBFFD);
}

/// endregion </Filtering>

/// region <Session control and overflow>

TEST_F(PortTrace_Test, PauseResumeStopSemantics)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    _portDecoder->DecodePortOut(0xFFFD, 0x01, 0x1000);
    recorder->pause();
    _portDecoder->DecodePortOut(0xFFFD, 0x02, 0x1000);  // not recorded (paused)
    recorder->resume();
    _portDecoder->DecodePortOut(0xFFFD, 0x03, 0x1000);
    recorder->stop();
    _portDecoder->DecodePortOut(0xFFFD, 0x04, 0x1000);  // not recorded (stopped)

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].value, 0x01);
    EXPECT_EQ(events[1].value, 0x03);

    // Data preserved after stop; clear purges it
    recorder->clear();
    EXPECT_EQ(recorder->eventCount(), 0u);
}

TEST_F(PortTrace_Test, RingOverflowKeepsNewestEvents)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    ASSERT_TRUE(recorder->setCapacity(4));
    ASSERT_TRUE(recorder->setOverflowMode(PortTraceOverflowMode::Ring));
    recorder->start();

    for (uint8_t i = 1; i <= 6; i++)
        _portDecoder->DecodePortOut(0xFFFD, i, 0x1000);

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 4u);
    EXPECT_EQ(events[0].value, 3) << "oldest two evicted";
    EXPECT_EQ(events[3].value, 6);
    EXPECT_EQ(recorder->totalEvicted(), 2u);
    EXPECT_TRUE(recorder->isCapturing()) << "ring mode keeps capturing";
}

TEST_F(PortTrace_Test, StopWhenFullKeepsStartOfRun)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    ASSERT_TRUE(recorder->setCapacity(4));
    ASSERT_TRUE(recorder->setOverflowMode(PortTraceOverflowMode::StopWhenFull));
    recorder->start();

    for (uint8_t i = 1; i <= 6; i++)
        _portDecoder->DecodePortOut(0xFFFD, i, 0x1000);

    auto events = recorder->getAll();
    ASSERT_EQ(events.size(), 4u);
    EXPECT_EQ(events[0].value, 1) << "start of the run preserved";
    EXPECT_EQ(events[3].value, 4);
    EXPECT_EQ(recorder->totalEvicted(), 0u);
    EXPECT_FALSE(recorder->isCapturing()) << "auto-stopped when full";
    EXPECT_TRUE(recorder->wasAutoStopped());
}

TEST_F(PortTrace_Test, ConfigurationRejectedWhileCapturing)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    EXPECT_FALSE(recorder->setCapacity(128));
    EXPECT_FALSE(recorder->setOverflowMode(PortTraceOverflowMode::StopWhenFull));
    EXPECT_FALSE(recorder->setCapacity(0)) << "zero capacity is invalid in any state";
}

TEST_F(PortTrace_Test, GetLastReturnsTail)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    for (uint8_t i = 1; i <= 5; i++)
        _portDecoder->DecodePortOut(0xFFFD, i, 0x1000);

    auto last2 = recorder->getLast(2);
    ASSERT_EQ(last2.size(), 2u);
    EXPECT_EQ(last2[0].value, 4);
    EXPECT_EQ(last2[1].value, 5);

    auto lastAll = recorder->getLast(100);
    EXPECT_EQ(lastAll.size(), 5u);
}

/// endregion </Session control and overflow>

/// region <PortActivitySummary>

TEST_F(PortTrace_Test, ActivitySummaryCountsPerFrame)
{
    enablePortTrace();

    _context->emulatorState.frame_counter = 100;

    // Summary counts even without an active capture session (feature-on only)
    _portDecoder->DecodePortOut(0xFFFD, 0xFE, 0x1000);  // decoded OUT
    _portDecoder->DecodePortOut(0x0001, 0x55, 0x1000);  // unmapped OUT
    _portDecoder->DecodePortIn(0x7FFE, 0x1000);         // decoded IN (keyboard)

    const PortActivitySummary& summary = _portDecoder->getActivitySummary();
    EXPECT_EQ(summary.frameNumber, 100u);
    EXPECT_EQ(summary.outCount, 2u);
    EXPECT_EQ(summary.inCount, 1u);
    EXPECT_EQ(summary.unmappedOutCount, 1u);
    EXPECT_EQ(summary.unmappedInCount, 0u);

    // Frame advance resets the counters
    _context->emulatorState.frame_counter = 101;
    _portDecoder->DecodePortOut(0xFFFD, 0x08, 0x1000);

    EXPECT_EQ(summary.frameNumber, 101u);
    EXPECT_EQ(summary.outCount, 1u);
    EXPECT_EQ(summary.inCount, 0u);
    EXPECT_EQ(summary.unmappedOutCount, 0u);
}

TEST_F(PortTrace_Test, ActivitySummaryCountsBeta128Gated)
{
    enablePortTrace();
    _context->emulatorState.flags &= ~CF_TRDOS;

    _portDecoder->DecodePortOut(0x001F, 0x88, 0x1000);  // gated

    const PortActivitySummary& summary = _portDecoder->getActivitySummary();
    EXPECT_EQ(summary.beta128GatedCount, 1u);
    EXPECT_EQ(summary.unmappedOutCount, 0u) << "gated is not counted as unmapped";
}

/// endregion </PortActivitySummary>

/// region <decodePortEx rule attribution>

TEST_F(PortTrace_Test, DecodePortExRuleAttribution)
{
    // Rule indices follow the Pentagon decode table order. The General
    // Sound rows (#B3/#BB/#33, GS design §6) sit between #FE and the
    // Beta128 system row: #B3/#BB carry bits 7,1,0 - the same set as the
    // #xxFF mask 0x83 - so they must be matched earlier in the table.
    EXPECT_EQ(_portDecoder->decodePortEx(0xFFFD).ruleIndex, 0);
    EXPECT_EQ(_portDecoder->decodePortEx(0xBFFD).ruleIndex, 1);
    EXPECT_EQ(_portDecoder->decodePortEx(0x7FFD).ruleIndex, 2);
    EXPECT_EQ(_portDecoder->decodePortEx(0x00FE).ruleIndex, 3);
    EXPECT_EQ(_portDecoder->decodePortEx(0x00B3).ruleIndex, 4);  // GS data
    EXPECT_EQ(_portDecoder->decodePortEx(0x00BB).ruleIndex, 5);  // GS command/status
    EXPECT_EQ(_portDecoder->decodePortEx(0x0033).ruleIndex, 6);  // GS reset/NMI
    EXPECT_EQ(_portDecoder->decodePortEx(0x00FF).ruleIndex, 7);  // Beta128 system

    // GS rows decode the low byte only - a mirror resolves to the canonical
    // device key with the same rule attribution
    DecodeResult gsMirror = _portDecoder->decodePortEx(0x02BB);
    EXPECT_EQ(gsMirror.port, 0x00BB);
    EXPECT_EQ(gsMirror.ruleIndex, 5);

    // SOUNDRIVE/Covox is not in the static table at all - it's a
    // self-decoding device (Covox::tryClaimOut/In, PortDecoder::
    // DispatchSelfDecodingOut/In), tried from DecodePortOut/In()'s fallback
    // once the table above has declined the raw port
    EXPECT_EQ(_portDecoder->decodePortEx(0x00F1).port, 0x0000);
    EXPECT_EQ(_portDecoder->decodePortEx(0x00FB).port, 0x0000);

    // Regression (nedodem2.trd Pentagon boot wedge): the Beta128 #FF rule needs the
    // full low byte. #xxF7 - the ATM window / TR-DOS 5.04T probe port - must stay
    // undecoded: its data bytes reached processBeta128 and a bit2-clear value
    // (e.g. 0x43) raised the active-low FDC RESET mid-LOAD
    DecodeResult probe = _portDecoder->decodePortEx(0xFFF7);
    EXPECT_EQ(probe.port, 0x0000);
    EXPECT_EQ(probe.ruleIndex, PortTraceRule::kNoMatch);
    EXPECT_EQ(_portDecoder->decodePortEx(0x00F7).port, 0x0000);
    // The classic OUT (#FF),A mirror form still decodes (A rides A15-A8)
    EXPECT_EQ(_portDecoder->decodePortEx(0x18FF).ruleIndex, 7);

    // BDI fallback attribution
    DecodeResult bdi = _portDecoder->decodePortEx(0x001F);
    EXPECT_EQ(bdi.port, 0x001F);
    EXPECT_EQ(bdi.ruleIndex, PortTraceRule::kBdiFallback);

    // No match
    DecodeResult none = _portDecoder->decodePortEx(0x0001);
    EXPECT_EQ(none.port, 0x0000);
    EXPECT_EQ(none.ruleIndex, PortTraceRule::kNoMatch);

    // decodePort() delegation stays consistent with decodePortEx() - SOUNDRIVE
    // ports are outside the static table, so neither resolves them
    EXPECT_EQ(_portDecoder->decodePort(0x00F1), 0x0000);
    EXPECT_EQ(_portDecoder->decodePort(0x00FB), 0x0000);
    EXPECT_EQ(_portDecoder->decodePort(0x0001), 0x0000);
}

/// endregion </decodePortEx rule attribution>

/// region <Export>

TEST_F(PortTrace_Test, ExportAllFormats)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();

    MockPortDevice fdc;
    for (uint16_t port : {0x001F, 0x003F, 0x005F, 0x007F, 0x00FF})
        _portDecoder->RegisterPortHandler(port, &fdc);

    _context->emulatorState.flags &= ~CF_TRDOS;
    recorder->start();

    _portDecoder->DecodePortOut(0xFEFD, 0xFE, 0x8000);  // AY mirror -> FFFD
    _portDecoder->DecodePortOut(0x0001, 0x55, 0x8005);  // unmapped
    _portDecoder->DecodePortOut(0x001F, 0x88, 0x3D00);  // Beta128-gated (CF_TRDOS off)
    recorder->stop();
    ASSERT_EQ(recorder->eventCount(), 3u);

    PortTraceSessionInfo info = _portDecoder->getPortTraceSessionInfo();
    EXPECT_EQ(info.decodeRules.size(), 8u) << "Pentagon decode table (incl. GS rows) must be embedded";
    EXPECT_EQ(info.decodeRules[0].port, 0xFFFD);
    EXPECT_EQ(info.decodeRules[2].port, 0x7FFD);
    EXPECT_EQ(info.decodeRules[5].port, 0x00BB) << "GS command/status row";

    // All three formats write successfully; the offline converter
    // (tools/porttrace/porttrace_convert.py) is validated against these exact artifacts
    const std::string jsonPath = TestPathHelper::GetTestScratchPath("porttrace_export_test.json");
    const std::string csvPath = TestPathHelper::GetTestScratchPath("porttrace_export_test.csv");
    const std::string binPath = TestPathHelper::GetTestScratchPath("porttrace_export_test.bin");
    ASSERT_TRUE(recorder->saveToFile(jsonPath, PortTraceExportFormat::JSON, info));
    ASSERT_TRUE(recorder->saveToFile(csvPath, PortTraceExportFormat::CSV, info));
    ASSERT_TRUE(recorder->saveToFile(binPath, PortTraceExportFormat::Binary, info));

    // Binary header sanity: magic, version, count, rule count
    std::ifstream in(binPath, std::ios::binary);
    ASSERT_TRUE(in.good());
    uint8_t header[32] = {};
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    EXPECT_EQ(memcmp(header, "PTRC", 4), 0);
    uint16_t version = 0, ruleCount = 0;
    uint32_t count = 0;
    memcpy(&version, header + 4, 2);
    memcpy(&count, header + 6, 4);
    memcpy(&ruleCount, header + 18, 2);
    EXPECT_EQ(version, 2) << "PTRC v2: events carry the internal port code (PLAN #60(g))";
    EXPECT_EQ(count, 3u);
    EXPECT_EQ(ruleCount, 8);
}

TEST_F(PortTrace_Test, FilterDescription)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    EXPECT_EQ(recorder->describeFilter(), "All ports");

    PortTraceFilterRule rule;
    rule.decodedPort = 0xFFFD;
    rule.directionOut = true;
    recorder->addIncludeRule(rule);

    PortTraceFilterRule excl;
    excl.device = PortDeviceId::WD1793_Data;
    recorder->addExcludeRule(excl);

    std::string description = recorder->describeFilter();
    EXPECT_NE(description.find("port=0xFFFD"), std::string::npos) << description;
    EXPECT_NE(description.find("direction=OUT"), std::string::npos) << description;
    EXPECT_NE(description.find("exclude"), std::string::npos) << description;
    EXPECT_NE(description.find("WD1793_Data"), std::string::npos) << description;
}

TEST_F(PortTrace_Test, CompressedExportRoundTrip)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    // Realistic mixed traffic: AY sequence, keyboard reads, unmapped, aliases
    for (int i = 0; i < 200; i++)
    {
        _portDecoder->DecodePortOut(0xFFFD, static_cast<uint8_t>(i & 0x0F), 0x8000 + i);
        _portDecoder->DecodePortOut(0xBFFD, static_cast<uint8_t>(i), 0x8005 + i);
        _portDecoder->DecodePortIn(0x7FFE, 0x9000);
        if (i % 7 == 0)
            _portDecoder->DecodePortOut(0x0001, static_cast<uint8_t>(i), 0xA000);
    }
    recorder->stop();

    std::vector<PortTraceEvent> original = recorder->getAll();
    ASSERT_GT(original.size(), 600u);

    PortTraceSessionInfo info = _portDecoder->getPortTraceSessionInfo();
    const std::string binV2Path = TestPathHelper::GetTestScratchPath("porttrace_v2_test.bin");
    const std::string binzV2Path = TestPathHelper::GetTestScratchPath("porttrace_v2_test.binz");
    const std::string garbageV2Path = TestPathHelper::GetTestScratchPath("porttrace_v2_test.garbage");
    const std::string nonexistentV2Path = TestPathHelper::GetTestScratchPath("porttrace_v2_test.nonexistent");

    ASSERT_TRUE(recorder->saveToFile(binV2Path, PortTraceExportFormat::Binary, info));
    ASSERT_TRUE(
        recorder->saveToFile(binzV2Path, PortTraceExportFormat::BinaryCompressed, info));

    // Round-trip both containers through the core loader
    for (const std::string& file : {binV2Path, binzV2Path})
    {
        PortTraceSessionInfo loadedInfo;
        std::vector<PortTraceEvent> loaded;
        ASSERT_TRUE(PortDiagnosticRecorder::loadFromFile(file, loadedInfo, loaded)) << file;
        ASSERT_EQ(loaded.size(), original.size()) << file;
        for (size_t i = 0; i < original.size(); i++)
            ASSERT_TRUE(loaded[i] == original[i]) << file << " event " << i;
        EXPECT_EQ(loadedInfo.decodeRules.size(), info.decodeRules.size()) << file;
        EXPECT_EQ(loadedInfo.tStatesPerFrame, info.tStatesPerFrame) << file;
    }

    // The compressed container must actually compress this repetitive traffic
    std::ifstream v1(binV2Path, std::ios::binary | std::ios::ate);
    std::ifstream v2(binzV2Path, std::ios::binary | std::ios::ate);
    ASSERT_TRUE(v1.good() && v2.good());
    EXPECT_LT(v2.tellg(), v1.tellg() / 4) << "v2 should be at least 4x smaller on repetitive traffic";

    // Corrupt magic must be rejected
    {
        std::ofstream bad(garbageV2Path, std::ios::binary | std::ios::trunc);
        bad << "definitely not a PTRC/PTR2 trace file, padded to header size....";
    }
    PortTraceSessionInfo dummyInfo;
    std::vector<PortTraceEvent> dummy;
    EXPECT_FALSE(PortDiagnosticRecorder::loadFromFile(garbageV2Path, dummyInfo, dummy));
    EXPECT_FALSE(PortDiagnosticRecorder::loadFromFile(nonexistentV2Path, dummyInfo, dummy));
}

/// PLAN #60(g): a decoder without internal codes records none and exports no
/// code table; a PTRC version 1 file (bytes 22-23 were struct padding) loads
/// without codes whatever those bytes held
TEST_F(PortTrace_Test, InternalCodeAbsentAndLegacyPaddingIgnored)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();
    _portDecoder->DecodePortOut(0xFFFD, 0x07, 0x8000);
    recorder->stop();
    const std::vector<PortTraceEvent> events = recorder->getAll();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_FALSE(events[0].hasInternalCode()) << "the Pentagon decoder has no internal codes";
    EXPECT_TRUE(_portDecoder->getPortTraceSessionInfo().codes.empty());

    // A version 1 file: same header, no code table, garbage in the padding
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("porttrace-v1-padding.bin");
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        uint8_t header[32] = {};
        memcpy(header, "PTRC", 4);
        const uint16_t version = 1;
        const uint32_t count = 1;
        memcpy(header + 4, &version, 2);
        memcpy(header + 6, &count, 4);
        header[20] = 0x33;  // version 1 has no code count here: must not be read as one
        out.write(reinterpret_cast<const char*>(header), sizeof(header));
        PortTraceEvent e = events[0];
        e.internalCode = 0xABCD;  // "padding" garbage
        out.write(reinterpret_cast<const char*>(&e), sizeof(e));
    }
    PortTraceSessionInfo info;
    std::vector<PortTraceEvent> loaded;
    ASSERT_TRUE(PortDiagnosticRecorder::loadFromFile(path, info, loaded));
    ASSERT_EQ(loaded.size(), 1u);
    EXPECT_FALSE(loaded[0].hasInternalCode());
    EXPECT_TRUE(info.codes.empty());
    EXPECT_EQ(loaded[0].rawPort, 0xFFFD);
    std::remove(path.c_str());
}

TEST_F(PortTrace_Test, StopThenSaveLosesNothing)
{
    // Integrity contract: stop() flips state only — nothing is buffered outside
    // the ring, so every recorded event is in the file that save() writes.
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    const int kOps = 500;
    for (int i = 0; i < kOps; i++)
        _portDecoder->DecodePortOut(0xFFFD, static_cast<uint8_t>(i), static_cast<uint16_t>(0x8000 + i));

    recorder->stop();
    uint64_t producedAtStop = recorder->totalProduced();
    ASSERT_EQ(producedAtStop, static_cast<uint64_t>(kOps));

    PortTraceSessionInfo info = _portDecoder->getPortTraceSessionInfo();
    const std::string flushPath = TestPathHelper::GetTestScratchPath("porttrace_flush_test.binz");
    ASSERT_TRUE(recorder->saveToFile(flushPath, PortTraceExportFormat::BinaryCompressed, info));

    PortTraceSessionInfo loadedInfo;
    std::vector<PortTraceEvent> loaded;
    ASSERT_TRUE(PortDiagnosticRecorder::loadFromFile(flushPath, loadedInfo, loaded));
    ASSERT_EQ(loaded.size(), static_cast<size_t>(kOps)) << "every event recorded before stop must be in the file";
    EXPECT_EQ(loaded.back().value, static_cast<uint8_t>(kOps - 1)) << "including the very last one";

    // Events after stop must NOT appear (stop is effective immediately)
    _portDecoder->DecodePortOut(0xFFFD, 0xEE, 0x9999);
    EXPECT_EQ(recorder->eventCount(), static_cast<size_t>(kOps));
}

TEST_F(PortTrace_Test, SaveWhileCapturingIsConsistentSnapshot)
{
    // Saving mid-capture is legal: getAll() snapshots under the ring's shared
    // lock, so the file is a consistent prefix of the session
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();

    for (int i = 0; i < 100; i++)
        _portDecoder->DecodePortOut(0xFFFD, static_cast<uint8_t>(i), 0x8000);

    PortTraceSessionInfo info = _portDecoder->getPortTraceSessionInfo();
    const std::string midcapturePath = TestPathHelper::GetTestScratchPath("porttrace_midcapture.binz");
    ASSERT_TRUE(recorder->saveToFile(midcapturePath, PortTraceExportFormat::BinaryCompressed, info));

    // Capture continues unharmed after the snapshot
    for (int i = 0; i < 50; i++)
        _portDecoder->DecodePortOut(0xBFFD, static_cast<uint8_t>(i), 0x8100);
    EXPECT_EQ(recorder->eventCount(), 150u);
    EXPECT_TRUE(recorder->isCapturing());

    PortTraceSessionInfo loadedInfo;
    std::vector<PortTraceEvent> loaded;
    ASSERT_TRUE(PortDiagnosticRecorder::loadFromFile(midcapturePath, loadedInfo, loaded));
    ASSERT_EQ(loaded.size(), 100u);
    for (size_t i = 0; i < loaded.size(); i++)
        EXPECT_EQ(loaded[i].value, static_cast<uint8_t>(i)) << "snapshot must be an ordered prefix";
}

TEST_F(PortTrace_Test, SaveToUnwritablePathReportsFailure)
{
    PortDiagnosticRecorder* recorder = enablePortTrace();
    recorder->start();
    _portDecoder->DecodePortOut(0xFFFD, 0x01, 0x8000);
    recorder->stop();

    PortTraceSessionInfo info = _portDecoder->getPortTraceSessionInfo();
    for (auto format : {PortTraceExportFormat::JSON, PortTraceExportFormat::CSV,
                        PortTraceExportFormat::Binary, PortTraceExportFormat::BinaryCompressed})
    {
        EXPECT_FALSE(recorder->saveToFile("/nonexistent-dir-porttrace/trace.out", format, info))
            << "format " << static_cast<int>(format);
    }
}

/// endregion </Export>
