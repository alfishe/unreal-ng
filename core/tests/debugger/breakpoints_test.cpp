#include "breakpoints_test.h"

#include <atomic>
#include <chrono>
#include <thread>

#include "3rdparty/message-center/messagecenter.h"
#include "common/stringhelper.h"
#include "common/timehelper.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "_helpers/emulatortesthelper.h"
#include "pch.h"

#include "_helpers/testwaithelper.h"

/// region <SetUp / TearDown>

void BreakpointManager_test::SetUp()
{
    // Ensure complete isolation - dispose any existing MessageCenter from previous tests
    MessageCenter::DisposeDefaultMessageCenter();

    // Create fresh context and manager for each test
    _context = new EmulatorContext(LoggerLevel::LogError);
    _brkManager = new BreakpointManagerCUT(_context);
}

void BreakpointManager_test::TearDown()
{
    // Clean up test-specific resources first
    if (_brkManager)
    {
        delete _brkManager;
        _brkManager = nullptr;
    }

    if (_context)
    {
        delete _context;
        _context = nullptr;
    }

    // Force complete disposal of MessageCenter and all its observers
    // This ensures no state leakage between tests
    MessageCenter::DisposeDefaultMessageCenter();
}

/// endregion </Setup / TearDown>

TEST_F(BreakpointManager_test, addMemoryBreakpoint)
{
    const size_t initialCount = _brkManager->GetBreakpointsCount();
    const size_t expectedCount = initialCount + 1;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_EXECUTE;
    breakpoint->z80address = 0x0000;
    uint16_t brkID = _brkManager->AddBreakpoint(breakpoint);

    if (brkID == BRK_INVALID)
    {
        FAIL() << "BRK_INVALID issued as breakpoint ID";
    }

    const size_t finalCount = _brkManager->GetBreakpointsCount();

    if (finalCount != expectedCount)
    {
        std::string message = StringHelper::Format(
            "Add breakpoint failed. Expected %d breakpoints after add, detected %d", expectedCount, finalCount);
        FAIL() << message;
    }
}

TEST_F(BreakpointManager_test, addPortBreakpoint)
{
    const size_t initialCount = _brkManager->GetBreakpointsCount();
    const size_t expectedCount = initialCount + 1;

    // Create port breakpoint descriptor (the manager owns it once added)
    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_IO;
    breakpoint->ioType = BRK_IO_IN;  // Test with port input breakpoint
    breakpoint->z80address = 0xFE;   // Test with port 0xFE

    // Add the breakpoint
    uint16_t brkID = _brkManager->AddBreakpoint(breakpoint);

    if (brkID == BRK_INVALID)
    {
        FAIL() << "BRK_INVALID issued as breakpoint ID";
    }

    // Verify breakpoint was added
    const size_t finalCount = _brkManager->GetBreakpointsCount();
    if (finalCount != expectedCount)
    {
        std::string message = StringHelper::Format(
            "Add breakpoint failed. Expected %d breakpoints after add, detected %d", expectedCount, finalCount);
        FAIL() << message;
    }

    // Verify breakpoint can be found
    BreakpointDescriptor* foundBreakpoint = _brkManager->FindPortBreakpoint(0xFE);
    if (!foundBreakpoint)
    {
        FAIL() << "Added breakpoint could not be found";
    }

    // Verify breakpoint properties
    EXPECT_EQ(foundBreakpoint->type, BreakpointTypeEnum::BRK_IO);
    EXPECT_EQ(foundBreakpoint->ioType, BRK_IO_IN);
    EXPECT_EQ(foundBreakpoint->z80address, 0xFE);
    EXPECT_EQ(foundBreakpoint->breakpointID, brkID);
}

TEST_F(BreakpointManager_test, executionBreakpoint)
{
    std::atomic<bool> breakpointTriggered{false};
    uint16_t breakpointAddress = 0x0000;

    /// region <Initialize>
    Emulator* emulator = new Emulator(LoggerLevel::LogError);
    ASSERT_TRUE(emulator->Init()) << "Unable to initialize emulator instance";
    emulator->DebugOn();

    BreakpointManager* breakpointManager = emulator->GetBreakpointManager();

    // Register MessageCenter event handler as lambda
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    auto handler = [&breakpointTriggered, emulator](int /*id*/, Message* /*message*/) {
        breakpointTriggered.store(true);
        emulator->Resume();  // Resume via Emulator (single source of truth)
    };
    uint64_t handlerId = messageCenter.AddObserver(NC_EXECUTION_BREAKPOINT, handler);

    /// endregion </Initialize>

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_EXECUTE;
    breakpoint->z80address = breakpointAddress;
    breakpointManager->AddBreakpoint(breakpoint);

    emulator->RunSingleCPUCycle(false);

    // Wait for the async callback: For returns as soon as it ran (the default bound, scaled: a loaded host delays it)
    TestWait::For([&breakpointTriggered] { return breakpointTriggered.load(); });

    // Remove observer BEFORE checking result to prevent callback accessing invalid memory
    messageCenter.RemoveObserverById(NC_EXECUTION_BREAKPOINT, handlerId);

    if (!breakpointTriggered.load())
    {
        // Clean up before failing
        emulator->Stop();
        emulator->Release();
        delete emulator;
        FAIL() << StringHelper::Format("Execution breakpoint on address: $%04X wasn't triggered", breakpointAddress)
               << std::endl;
    }

    /// region <Release>
    emulator->Stop();
    emulator->Release();
    delete emulator;
    /// endregion </Release>
}

TEST_F(BreakpointManager_test, memoryReadBreakpoint)
{
    std::atomic<bool> breakpointTriggered{false};
    uint8_t testCommands[] = {
        0x21, 0x00, 0x40,  // $0000 LD HL, $4000
        0x7E,              // $0003 LD A, (HL)
        0x76               // $0004 HALT
    };
    uint16_t breakpointAddress = 0x4000;  // Let's break on $4000 memory address read

    /// region <Initialize>
    Emulator* emulator = new Emulator(LoggerLevel::LogError);
    ASSERT_TRUE(emulator->Init()) << "Unable to initialize emulator instance";

    EmulatorContext* context = emulator->GetContext();
    BreakpointManager* breakpointManager = emulator->GetBreakpointManager();

    // Enable global debugging (memory debug interface, CPU level debug) + enable Breakpoints feature
    emulator->DebugOn();

    // Force features to false first, then true to ensure onFeatureChanged is called
    context->pFeatureManager->setFeature(Features::kDebugMode, false);
    context->pFeatureManager->setFeature(Features::kBreakpoints, false);
    context->pFeatureManager->setFeature(Features::kDebugMode, true);
    context->pFeatureManager->setFeature(Features::kBreakpoints, true);

    // Transfer test Z80 command sequence to ROM space (From address $0000)
    Memory* memory = emulator->GetMemory();

    // Manually update feature cache to ensure it's propagated
    memory->UpdateFeatureCache();

    for (int i = 0; i < static_cast<int>(sizeof(testCommands) / sizeof(testCommands[0])); i++)
    {
        memory->DirectWriteToZ80Memory(i, testCommands[i]);
    }

    // Register MessageCenter event handler as lambda
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    auto handler = [&breakpointTriggered, emulator](int /*id*/, Message* /*message*/) {
        breakpointTriggered.store(true);
        emulator->Resume();  // Resume via Emulator (single source of truth)
    };
    uint64_t handlerId = messageCenter.AddObserver(NC_EXECUTION_BREAKPOINT, handler);

    /// endregion </Initialize>

    // Create memory read breakpoint on specified address in Z80 address space (bank-independent)
    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_READ;
    breakpoint->z80address = breakpointAddress;
    breakpointManager->AddBreakpoint(breakpoint);

    emulator->RunNCPUCycles(50);

    // Wait for the async callback: For returns as soon as it ran (the default bound, scaled: a loaded host delays it)
    TestWait::For([&breakpointTriggered] { return breakpointTriggered.load(); });

    // Remove observer BEFORE checking result to prevent callback accessing invalid memory
    messageCenter.RemoveObserverById(NC_EXECUTION_BREAKPOINT, handlerId);

    if (!breakpointTriggered.load())
    {
        emulator->Stop();
        emulator->Release();
        delete emulator;
        FAIL() << StringHelper::Format("Memory read breakpoint on address: $%04X wasn't triggered", breakpointAddress)
               << std::endl;
    }

    /// region <Release>
    emulator->Stop();
    emulator->Release();
    delete emulator;
    /// endregion </Release>
}

TEST_F(BreakpointManager_test, memoryWriteBreakpoint)
{
    std::atomic<bool> breakpointTriggered{false};
    uint8_t testCommands[] = {
        0x21, 0x00, 0x40,  // $0000 LD HL, $4000
        0x3E, 0xA3,        // $0003 LD A, $A3
        0x77,              // $0005 LD (HL), A
        0x76               // $0006 HALT
    };
    uint16_t breakpointAddress = 0x4000;  // Let's break on $4000 memory address read

    /// region <Initialize>
    Emulator* emulator = new Emulator(LoggerLevel::LogError);
    ASSERT_TRUE(emulator->Init()) << "Unable to initialize emulator instance";

    EmulatorContext* context = emulator->GetContext();
    BreakpointManager* breakpointManager = emulator->GetBreakpointManager();

    // Enable global debugging (memory debug interface, CPU level debug) + enable Breakpoints feature
    emulator->DebugOn();

    // Force features to false first, then true to ensure onFeatureChanged is called
    context->pFeatureManager->setFeature(Features::kDebugMode, false);
    context->pFeatureManager->setFeature(Features::kBreakpoints, false);
    context->pFeatureManager->setFeature(Features::kDebugMode, true);
    context->pFeatureManager->setFeature(Features::kBreakpoints, true);

    // Transfer test Z80 command sequence to ROM space (From address $0000)
    Memory* memory = emulator->GetMemory();

    // Manually update feature cache to ensure it's propagated
    memory->UpdateFeatureCache();

    for (int i = 0; i < static_cast<int>(sizeof(testCommands) / sizeof(testCommands[0])); i++)
    {
        memory->DirectWriteToZ80Memory(i, testCommands[i]);
    }

    // Register MessageCenter event handler as lambda
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    auto handler = [&breakpointTriggered, emulator](int /*id*/, Message* /*message*/) {
        breakpointTriggered.store(true);
        emulator->Resume();  // Resume via Emulator (single source of truth)
    };
    uint64_t handlerId = messageCenter.AddObserver(NC_EXECUTION_BREAKPOINT, handler);

    /// endregion </Initialize>

    // Create memory write breakpoint on specified address in Z80 address space (bank-independent)
    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_WRITE;
    breakpoint->z80address = breakpointAddress;
    breakpointManager->AddBreakpoint(breakpoint);

    emulator->RunNCPUCycles(50, false);

    // Wait for the async callback: For returns as soon as it ran (the default bound, scaled: a loaded host delays it)
    TestWait::For([&breakpointTriggered] { return breakpointTriggered.load(); });

    // Remove observer BEFORE checking result to prevent callback accessing invalid memory
    messageCenter.RemoveObserverById(NC_EXECUTION_BREAKPOINT, handlerId);

    if (!breakpointTriggered.load())
    {
        emulator->Stop();
        emulator->Release();
        delete emulator;
        FAIL() << StringHelper::Format("Memory write breakpoint on address: $%04X wasn't triggered", breakpointAddress)
               << std::endl;
    }

    /// region <Release>
    emulator->Stop();
    emulator->Release();
    delete emulator;
    /// endregion </Release>
}

TEST_F(BreakpointManager_test, portInBreakpoint)
{
    std::atomic<bool> breakpointTriggered{false};
    // Use port $FE (keyboard port) - it's a standard port that doesn't get re-decoded
    // Port $00 gets decoded to $FE by Pentagon128 decoder, causing breakpoint mismatch
    uint8_t testCommands[] = {
        0xAF,        // $0000 XOR A - Ensure A = 0
        0xDB, 0xFE,  // $0001 IN A,($FE) - Read from port $FE (keyboard)
        0x76         // $0003 HALT
    };
    uint8_t portNumber = 0xFE;  // Test port input from port $FE

    /// region <Initialize>
    Emulator* emulator = new Emulator(LoggerLevel::LogError);
    ASSERT_TRUE(emulator->Init()) << "Unable to initialize emulator instance";
    emulator->DebugOn();

    EmulatorContext* context = emulator->GetContext();
    BreakpointManager* breakpointManager = emulator->GetBreakpointManager();

    // Enable global debugging (memory debug interface, CPU level debug) + enable Breakpoints feature
    context->pFeatureManager->setFeature(Features::kDebugMode, true);
    context->pFeatureManager->setFeature(Features::kBreakpoints, true);

    // Transfer test Z80 command sequence to ROM space (From address $0000)
    Memory* memory = emulator->GetMemory();

    for (int i = 0; i < static_cast<int>(sizeof(testCommands) / sizeof(testCommands[0])); i++)
    {
        memory->DirectWriteToZ80Memory(i, testCommands[i]);
    }

    // Register MessageCenter event handler as lambda
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    auto handler = [&breakpointTriggered, emulator](int /*id*/, Message* /*message*/) {
        breakpointTriggered.store(true);
        emulator->Resume();  // Resume via Emulator (single source of truth)
    };
    uint64_t handlerId = messageCenter.AddObserver(NC_EXECUTION_BREAKPOINT, handler);

    /// endregion </Initialize>

    // Set PC to our test code at $0000 (we wrote XOR A, IN A, HALT there)
    Z80* z80 = context->pCore->GetZ80();
    z80->pc = 0x0000;

    // Create port input breakpoint
    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_IO;
    breakpoint->ioType = BRK_IO_IN;
    breakpoint->z80address = portNumber;
    breakpointManager->AddBreakpoint(breakpoint);

    // Start emulator async so _isRunning is true (required for Pause/Resume to work)
    emulator->StartAsync();

    // Wait for the async callback: For returns as soon as it ran (the default bound, scaled: a loaded host delays it)
    TestWait::For([&breakpointTriggered] { return breakpointTriggered.load(); });

    // Remove observer BEFORE checking result to prevent callback accessing invalid memory
    messageCenter.RemoveObserverById(NC_EXECUTION_BREAKPOINT, handlerId);

    if (!breakpointTriggered.load())
    {
        emulator->Stop();
        emulator->Release();
        delete emulator;
        FAIL() << StringHelper::Format("Port input breakpoint on port: $%02X wasn't triggered", portNumber)
               << std::endl;
    }

    /// region <Release>
    emulator->Stop();
    emulator->Release();
    delete emulator;
    /// endregion </Release>
}

TEST_F(BreakpointManager_test, portOutBreakpoint)
{
    std::atomic<bool> breakpointTriggered{false};
    uint8_t testCommands[] = {
        0xAF,        // $0000 XOR A - Ensure A = 0
        0xD3, 0xFE,  // $0001 OUT ($FE), A
        0x76         // $0003 HALT
    };
    uint8_t portNumber = 0xFE;  // Test port output to port 0xFE

    /// region <Initialize>
    Emulator* emulator = new Emulator(LoggerLevel::LogError);
    ASSERT_TRUE(emulator->Init()) << "Unable to initialize emulator instance";
    emulator->DebugOn();

    BreakpointManager* breakpointManager = emulator->GetBreakpointManager();

    // Transfer test Z80 command sequence to ROM space (From address $0000)
    Memory* memory = emulator->GetMemory();

    for (int i = 0; i < static_cast<int>(sizeof(testCommands) / sizeof(testCommands[0])); i++)
    {
        memory->DirectWriteToZ80Memory(i, testCommands[i]);
    }

    // Register MessageCenter event handler as lambda
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    auto handler = [&breakpointTriggered, emulator](int /*id*/, Message* /*message*/) {
        breakpointTriggered.store(true);
        emulator->Resume();  // Resume via Emulator (single source of truth)
    };
    uint64_t handlerId = messageCenter.AddObserver(NC_EXECUTION_BREAKPOINT, handler);

    /// endregion </Initialize>

    // Create port output breakpoint
    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_IO;
    breakpoint->ioType = BRK_IO_OUT;
    breakpoint->z80address = portNumber;
    breakpointManager->AddBreakpoint(breakpoint);

    emulator->RunNCPUCycles(20, false);

    // Wait for the async callback: For returns as soon as it ran (the default bound, scaled: a loaded host delays it)
    TestWait::For([&breakpointTriggered] { return breakpointTriggered.load(); });

    // Remove observer BEFORE checking result to prevent callback accessing invalid memory
    messageCenter.RemoveObserverById(NC_EXECUTION_BREAKPOINT, handlerId);

    if (!breakpointTriggered.load())
    {
        emulator->Stop();
        emulator->Release();
        delete emulator;
        FAIL() << StringHelper::Format("Port output breakpoint on port: $%02X wasn't triggered", portNumber)
               << std::endl;
    }

    /// region <Release>
    emulator->Stop();
    emulator->Release();
    delete emulator;
    /// endregion </Release>
}

// ============================================================================
// Ownership Tests
// ============================================================================

TEST_F(BreakpointManager_test, ownerDefaultsToInteractive)
{
    // Add a breakpoint without specifying owner
    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_EXECUTE;
    breakpoint->z80address = 0x1000;
    uint16_t brkID = _brkManager->AddBreakpoint(breakpoint);

    ASSERT_NE(brkID, BRK_INVALID);

    // Retrieve by ID and check owner
    BreakpointSnapshot found = _brkManager->GetBreakpointById(brkID);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->owner, BreakpointManager::OWNER_INTERACTIVE);
}

TEST_F(BreakpointManager_test, ownerSetExplicitly)
{
    // Add breakpoint with explicit owner via convenience method
    uint16_t brkID = _brkManager->AddExecutionBreakpoint(0x2000, "test_analyzer");

    ASSERT_NE(brkID, BRK_INVALID);

    // Retrieve by ID and check owner
    BreakpointSnapshot found = _brkManager->GetBreakpointById(brkID);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->owner, "test_analyzer");
}

TEST_F(BreakpointManager_test, pageSpecificBreakpointROM)
{
    // Add page-specific breakpoint in ROM page 2
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x0100, 2, BANK_ROM, "trdos_analyzer");

    ASSERT_NE(brkID, BRK_INVALID);

    // Count should increase
    EXPECT_GE(_brkManager->GetBreakpointsCount(), 1);
}

TEST_F(BreakpointManager_test, pageSpecificBreakpointRAM)
{
    // Add page-specific breakpoint in RAM page 5
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0xC000, 5, BANK_RAM, "memory_analyzer");

    ASSERT_NE(brkID, BRK_INVALID);
    EXPECT_GE(_brkManager->GetBreakpointsCount(), 1);
}

TEST_F(BreakpointManager_test, multipleOwnersAtDifferentAddresses)
{
    // Two different owners at different addresses
    uint16_t bp1 = _brkManager->AddExecutionBreakpoint(0x1000, "analyzer_a");
    uint16_t bp2 = _brkManager->AddExecutionBreakpoint(0x2000, "analyzer_b");
    uint16_t bp3 = _brkManager->AddExecutionBreakpoint(0x3000, BreakpointManager::OWNER_INTERACTIVE);

    ASSERT_NE(bp1, BRK_INVALID);
    ASSERT_NE(bp2, BRK_INVALID);
    ASSERT_NE(bp3, BRK_INVALID);

    // Check each breakpoint has correct owner using GetBreakpointById
    BreakpointSnapshot found1 = _brkManager->GetBreakpointById(bp1);
    BreakpointSnapshot found2 = _brkManager->GetBreakpointById(bp2);
    BreakpointSnapshot found3 = _brkManager->GetBreakpointById(bp3);

    ASSERT_NE(found1, nullptr);
    ASSERT_NE(found2, nullptr);
    ASSERT_NE(found3, nullptr);

    EXPECT_EQ(found1->owner, "analyzer_a");
    EXPECT_EQ(found2->owner, "analyzer_b");
    EXPECT_EQ(found3->owner, BreakpointManager::OWNER_INTERACTIVE);
}

TEST_F(BreakpointManager_test, pageSpecificBreakpointDescriptorFields)
{
    // Add page-specific breakpoint and verify all descriptor fields
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x0800, 3, BANK_ROM, "custom_owner");

    ASSERT_NE(brkID, BRK_INVALID);

    // Find the breakpoint by ID
    BreakpointSnapshot found = _brkManager->GetBreakpointById(brkID);

    ASSERT_NE(found, nullptr) << "Could not find page-specific breakpoint by ID";

    // Verify all fields
    EXPECT_EQ(found->z80address, 0x0800);
    EXPECT_EQ(found->page, 3);
    EXPECT_EQ(found->pageType, BANK_ROM);
    EXPECT_EQ(found->owner, "custom_owner");
    EXPECT_EQ(found->type, BreakpointTypeEnum::BRK_MEMORY);
    EXPECT_TRUE(found->memoryType & BRK_MEM_EXECUTE);
}

TEST_F(BreakpointManager_test, removeBreakpointByID)
{
    uint16_t brkID = _brkManager->AddExecutionBreakpoint(0x5000, "to_be_removed");
    ASSERT_NE(brkID, BRK_INVALID);

    size_t countBefore = _brkManager->GetBreakpointsCount();

    _brkManager->RemoveBreakpointByID(brkID);

    size_t countAfter = _brkManager->GetBreakpointsCount();
    EXPECT_EQ(countAfter, countBefore - 1);

    // Should not be found anymore
    BreakpointSnapshot found = _brkManager->GetBreakpointById(brkID);
    EXPECT_EQ(found, nullptr);
}

TEST_F(BreakpointManager_test, combinedMemoryBreakpointWithOwner)
{
    // Test combined memory breakpoint (read + write + execute)
    uint16_t brkID = _brkManager->AddCombinedMemoryBreakpoint(0x6000, BRK_MEM_READ | BRK_MEM_WRITE | BRK_MEM_EXECUTE,
                                                              "combined_owner");

    ASSERT_NE(brkID, BRK_INVALID);

    BreakpointSnapshot found = _brkManager->GetBreakpointById(brkID);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->owner, "combined_owner");
    EXPECT_TRUE(found->memoryType & BRK_MEM_READ);
    EXPECT_TRUE(found->memoryType & BRK_MEM_WRITE);
    EXPECT_TRUE(found->memoryType & BRK_MEM_EXECUTE);
}

TEST_F(BreakpointManager_test, portBreakpointsWithOwner)
{
    // Port IN breakpoint with owner
    uint16_t bpIn = _brkManager->AddPortInBreakpoint(0xFE, "port_analyzer");
    ASSERT_NE(bpIn, BRK_INVALID);

    // Port OUT breakpoint with owner
    uint16_t bpOut = _brkManager->AddPortOutBreakpoint(0x7FFD, "port_analyzer");
    ASSERT_NE(bpOut, BRK_INVALID);

    // Both should be findable by ID
    BreakpointSnapshot foundIn = _brkManager->GetBreakpointById(bpIn);
    BreakpointSnapshot foundOut = _brkManager->GetBreakpointById(bpOut);

    ASSERT_NE(foundIn, nullptr);
    ASSERT_NE(foundOut, nullptr);

    EXPECT_EQ(foundIn->owner, "port_analyzer");
    EXPECT_EQ(foundOut->owner, "port_analyzer");
}

TEST_F(BreakpointManager_test, negativeInvalidPageType)
{
    // BANK_INVALID should still work (marks as non-page-specific)
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x1000, 0, BANK_INVALID, "test");

    // This is allowed - BANK_INVALID indicates non-page-specific
    EXPECT_NE(brkID, BRK_INVALID);
}

// ============================================================================
// Page-Specific Breakpoint Matching Tests (HandlePCChange / FindAddressBreakpoint)
// ============================================================================

/// @brief Test that page-specific breakpoint is found when correct page is active
TEST_F(BreakpointManager_test, FindAddressBreakpoint_MatchesCorrectPage)
{
    // Add page-specific breakpoint at address 0x0100 in ROM page 2
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x0100, 2, BANK_ROM, "test_analyzer");
    ASSERT_NE(brkID, BRK_INVALID);

    // Create page descriptor matching the breakpoint
    MemoryPageDescriptor matchingPage;
    matchingPage.mode = BANK_ROM;
    matchingPage.page = 2;
    matchingPage.addressInPage = 0x0100;

    // Should find the breakpoint
    BreakpointDescriptor* found = _brkManager->FindAddressBreakpoint(0x0100, matchingPage);
    ASSERT_NE(found, nullptr) << "Should find page-specific breakpoint when page matches";
    EXPECT_EQ(found->breakpointID, brkID);
}

/// @brief Test that page-specific breakpoint is NOT found when different page is active
TEST_F(BreakpointManager_test, FindAddressBreakpoint_DoesNotMatchDifferentPage)
{
    // Add page-specific breakpoint at address 0x0100 in ROM page 2
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x0100, 2, BANK_ROM, "test_analyzer");
    ASSERT_NE(brkID, BRK_INVALID);

    // Create page descriptor with DIFFERENT page
    MemoryPageDescriptor differentPage;
    differentPage.mode = BANK_ROM;
    differentPage.page = 0;  // Different page!
    differentPage.addressInPage = 0x0100;

    // Should NOT find the breakpoint (page mismatch)
    BreakpointDescriptor* found = _brkManager->FindAddressBreakpoint(0x0100, differentPage);
    EXPECT_EQ(found, nullptr) << "Should NOT find page-specific breakpoint when page differs";
}

/// @brief Test that address-only (wildcard) breakpoint is found in any page
TEST_F(BreakpointManager_test, FindAddressBreakpoint_WildcardMatchesAnyPage)
{
    // Add address-only (wildcard) breakpoint at 0x0100
    uint16_t brkID = _brkManager->AddExecutionBreakpoint(0x0100, "test_analyzer");
    ASSERT_NE(brkID, BRK_INVALID);

    // Test matching in ROM page 0
    MemoryPageDescriptor romPage0;
    romPage0.mode = BANK_ROM;
    romPage0.page = 0;
    romPage0.addressInPage = 0x0100;

    BreakpointDescriptor* found1 = _brkManager->FindAddressBreakpoint(0x0100, romPage0);
    ASSERT_NE(found1, nullptr) << "Wildcard breakpoint should match in ROM page 0";
    EXPECT_EQ(found1->breakpointID, brkID);

    // Test matching in ROM page 2
    MemoryPageDescriptor romPage2;
    romPage2.mode = BANK_ROM;
    romPage2.page = 2;
    romPage2.addressInPage = 0x0100;

    BreakpointDescriptor* found2 = _brkManager->FindAddressBreakpoint(0x0100, romPage2);
    ASSERT_NE(found2, nullptr) << "Wildcard breakpoint should match in ROM page 2";
    EXPECT_EQ(found2->breakpointID, brkID);

    // Test matching in RAM page
    MemoryPageDescriptor ramPage;
    ramPage.mode = BANK_RAM;
    ramPage.page = 5;
    ramPage.addressInPage = 0x0100;

    BreakpointDescriptor* found3 = _brkManager->FindAddressBreakpoint(0x0100, ramPage);
    ASSERT_NE(found3, nullptr) << "Wildcard breakpoint should match in RAM page";
    EXPECT_EQ(found3->breakpointID, brkID);
}

/// @brief Test that page-specific breakpoint takes precedence over wildcard
TEST_F(BreakpointManager_test, FindAddressBreakpoint_PageSpecificTakesPrecedence)
{
    // First add wildcard breakpoint
    uint16_t wildcardID = _brkManager->AddExecutionBreakpoint(0x0100, "wildcard_owner");
    ASSERT_NE(wildcardID, BRK_INVALID);

    // Then add page-specific breakpoint at same address
    uint16_t pageSpecificID = _brkManager->AddExecutionBreakpointInPage(0x0100, 2, BANK_ROM, "page_specific_owner");
    ASSERT_NE(pageSpecificID, BRK_INVALID);

    // When querying with matching page, should return page-specific (higher precedence)
    MemoryPageDescriptor matchingPage;
    matchingPage.mode = BANK_ROM;
    matchingPage.page = 2;
    matchingPage.addressInPage = 0x0100;

    BreakpointDescriptor* found = _brkManager->FindAddressBreakpoint(0x0100, matchingPage);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->breakpointID, pageSpecificID) << "Page-specific should take precedence over wildcard";
    EXPECT_EQ(found->owner, "page_specific_owner");

    // When querying with different page, should fall back to wildcard
    MemoryPageDescriptor differentPage;
    differentPage.mode = BANK_ROM;
    differentPage.page = 0;  // Different page
    differentPage.addressInPage = 0x0100;

    BreakpointDescriptor* fallback = _brkManager->FindAddressBreakpoint(0x0100, differentPage);
    ASSERT_NE(fallback, nullptr);
    EXPECT_EQ(fallback->breakpointID, wildcardID) << "Should fall back to wildcard when page doesn't match";
    EXPECT_EQ(fallback->owner, "wildcard_owner");
}

/// @brief Test ROM vs RAM page type distinction
TEST_F(BreakpointManager_test, FindAddressBreakpoint_DistinguishesROMvsRAM)
{
    // Add breakpoint in ROM page 0
    uint16_t romBp = _brkManager->AddExecutionBreakpointInPage(0x0000, 0, BANK_ROM, "rom_owner");
    ASSERT_NE(romBp, BRK_INVALID);

    // Add breakpoint at same address but in RAM page 0
    uint16_t ramBp = _brkManager->AddExecutionBreakpointInPage(0x0000, 0, BANK_RAM, "ram_owner");
    ASSERT_NE(ramBp, BRK_INVALID);

    // Query with ROM context
    MemoryPageDescriptor romContext;
    romContext.mode = BANK_ROM;
    romContext.page = 0;
    romContext.addressInPage = 0x0000;

    BreakpointDescriptor* foundRom = _brkManager->FindAddressBreakpoint(0x0000, romContext);
    ASSERT_NE(foundRom, nullptr);
    EXPECT_EQ(foundRom->breakpointID, romBp);
    EXPECT_EQ(foundRom->owner, "rom_owner");

    // Query with RAM context
    MemoryPageDescriptor ramContext;
    ramContext.mode = BANK_RAM;
    ramContext.page = 0;
    ramContext.addressInPage = 0x0000;

    BreakpointDescriptor* foundRam = _brkManager->FindAddressBreakpoint(0x0000, ramContext);
    ASSERT_NE(foundRam, nullptr);
    EXPECT_EQ(foundRam->breakpointID, ramBp);
    EXPECT_EQ(foundRam->owner, "ram_owner");
}

// ============================================================================
// Page-Specific Breakpoint Lifecycle Tests (Register, Find, Remove)
// ============================================================================

/// @brief Test registering execution breakpoint in specific ROM page
TEST_F(BreakpointManager_test, PageSpecific_RegisterExecuteInROM_Positive)
{
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x3D00, 3, BANK_ROM, "trdos_analyzer");

    ASSERT_NE(brkID, BRK_INVALID) << "Should successfully register execution breakpoint in ROM page";
    EXPECT_GE(_brkManager->GetBreakpointsCount(), 1);

    // Verify descriptor fields
    BreakpointSnapshot bp = _brkManager->GetBreakpointById(brkID);
    ASSERT_NE(bp, nullptr);
    EXPECT_EQ(bp->z80address, 0x3D00);
    EXPECT_EQ(bp->page, 3);
    EXPECT_EQ(bp->pageType, BANK_ROM);
    EXPECT_EQ(bp->matchType, BRK_MATCH_BANK_ADDR);
    EXPECT_TRUE(bp->memoryType & BRK_MEM_EXECUTE);
}

/// @brief Test registering read breakpoint in specific RAM page
TEST_F(BreakpointManager_test, PageSpecific_RegisterReadInRAM_Positive)
{
    uint16_t brkID = _brkManager->AddMemReadBreakpointInPage(0xC000, 5, BANK_RAM, "memory_analyzer");

    ASSERT_NE(brkID, BRK_INVALID) << "Should successfully register read breakpoint in RAM page";

    BreakpointSnapshot bp = _brkManager->GetBreakpointById(brkID);
    ASSERT_NE(bp, nullptr);
    EXPECT_EQ(bp->z80address, 0xC000);
    EXPECT_EQ(bp->page, 5);
    EXPECT_EQ(bp->pageType, BANK_RAM);
    EXPECT_TRUE(bp->memoryType & BRK_MEM_READ);
}

/// @brief Test registering write breakpoint in specific RAM page
TEST_F(BreakpointManager_test, PageSpecific_RegisterWriteInRAM_Positive)
{
    uint16_t brkID = _brkManager->AddMemWriteBreakpointInPage(0xD000, 7, BANK_RAM, "write_monitor");

    ASSERT_NE(brkID, BRK_INVALID) << "Should successfully register write breakpoint in RAM page";

    BreakpointSnapshot bp = _brkManager->GetBreakpointById(brkID);
    ASSERT_NE(bp, nullptr);
    EXPECT_EQ(bp->z80address, 0xD000);
    EXPECT_EQ(bp->page, 7);
    EXPECT_EQ(bp->pageType, BANK_RAM);
    EXPECT_TRUE(bp->memoryType & BRK_MEM_WRITE);
}

/// @brief Test registering combined (read+write+execute) breakpoint in specific page
TEST_F(BreakpointManager_test, PageSpecific_RegisterCombinedInPage_Positive)
{
    uint16_t brkID = _brkManager->AddCombinedMemoryBreakpointInPage(
        0x4000, BRK_MEM_READ | BRK_MEM_WRITE | BRK_MEM_EXECUTE, 2, BANK_RAM, "combined_analyzer");

    ASSERT_NE(brkID, BRK_INVALID) << "Should successfully register combined breakpoint in page";

    BreakpointSnapshot bp = _brkManager->GetBreakpointById(brkID);
    ASSERT_NE(bp, nullptr);
    EXPECT_TRUE(bp->memoryType & BRK_MEM_READ);
    EXPECT_TRUE(bp->memoryType & BRK_MEM_WRITE);
    EXPECT_TRUE(bp->memoryType & BRK_MEM_EXECUTE);
    EXPECT_EQ(bp->page, 2);
    EXPECT_EQ(bp->pageType, BANK_RAM);
}

/// @brief Test finding page-specific breakpoint with matching page context (positive)
TEST_F(BreakpointManager_test, PageSpecific_FindWithMatchingPage_Positive)
{
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x0200, 1, BANK_ROM, "test");
    ASSERT_NE(brkID, BRK_INVALID);

    // Create matching page context
    MemoryPageDescriptor matchingPage;
    matchingPage.mode = BANK_ROM;
    matchingPage.page = 1;
    matchingPage.addressInPage = 0x0200;

    BreakpointDescriptor* found = _brkManager->FindAddressBreakpoint(0x0200, matchingPage);
    ASSERT_NE(found, nullptr) << "Should find breakpoint with matching page";
    EXPECT_EQ(found->breakpointID, brkID);
}

/// @brief Test NOT finding page-specific breakpoint with wrong page (negative)
TEST_F(BreakpointManager_test, PageSpecific_FindWithWrongPage_Negative)
{
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x0200, 1, BANK_ROM, "test");
    ASSERT_NE(brkID, BRK_INVALID);

    // Create NON-matching page context (different page number)
    MemoryPageDescriptor wrongPage;
    wrongPage.mode = BANK_ROM;
    wrongPage.page = 2;  // Wrong page!
    wrongPage.addressInPage = 0x0200;

    BreakpointDescriptor* found = _brkManager->FindAddressBreakpoint(0x0200, wrongPage);
    EXPECT_EQ(found, nullptr) << "Should NOT find breakpoint with wrong page number";
}

/// @brief Test NOT finding page-specific breakpoint with wrong page type (negative)
TEST_F(BreakpointManager_test, PageSpecific_FindWithWrongPageType_Negative)
{
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x0200, 1, BANK_ROM, "test");
    ASSERT_NE(brkID, BRK_INVALID);

    // Create NON-matching page context (different page type)
    MemoryPageDescriptor wrongType;
    wrongType.mode = BANK_RAM;  // Wrong type! (ROM vs RAM)
    wrongType.page = 1;
    wrongType.addressInPage = 0x0200;

    BreakpointDescriptor* found = _brkManager->FindAddressBreakpoint(0x0200, wrongType);
    EXPECT_EQ(found, nullptr) << "Should NOT find ROM breakpoint when querying RAM context";
}

/// @brief Test removing page-specific breakpoint by ID (positive)
TEST_F(BreakpointManager_test, PageSpecific_RemoveByID_Positive)
{
    uint16_t brkID = _brkManager->AddExecutionBreakpointInPage(0x1000, 2, BANK_ROM, "to_remove");
    ASSERT_NE(brkID, BRK_INVALID);

    size_t countBefore = _brkManager->GetBreakpointsCount();

    bool removed = _brkManager->RemoveBreakpointByID(brkID);
    EXPECT_TRUE(removed) << "Should successfully remove page-specific breakpoint by ID";

    size_t countAfter = _brkManager->GetBreakpointsCount();
    EXPECT_EQ(countAfter, countBefore - 1);

    // Verify it's really gone
    BreakpointSnapshot found = _brkManager->GetBreakpointById(brkID);
    EXPECT_EQ(found, nullptr) << "Removed breakpoint should not be findable";
}

/// @brief Test removing non-existent breakpoint (negative)
TEST_F(BreakpointManager_test, PageSpecific_RemoveNonExistent_Negative)
{
    uint16_t fakeID = 9999;

    bool removed = _brkManager->RemoveBreakpointByID(fakeID);
    EXPECT_FALSE(removed) << "Should fail to remove non-existent breakpoint";
}

/// @brief Test multiple page-specific breakpoints at same address in different pages
TEST_F(BreakpointManager_test, PageSpecific_MultipleAtSameAddress_Positive)
{
    // Register breakpoint at 0x0000 in ROM page 0
    uint16_t bp1 = _brkManager->AddExecutionBreakpointInPage(0x0000, 0, BANK_ROM, "rom0_owner");
    ASSERT_NE(bp1, BRK_INVALID);

    // Register breakpoint at 0x0000 in ROM page 1
    uint16_t bp2 = _brkManager->AddExecutionBreakpointInPage(0x0000, 1, BANK_ROM, "rom1_owner");
    ASSERT_NE(bp2, BRK_INVALID);

    // Register breakpoint at 0x0000 in RAM page 0
    uint16_t bp3 = _brkManager->AddExecutionBreakpointInPage(0x0000, 0, BANK_RAM, "ram0_owner");
    ASSERT_NE(bp3, BRK_INVALID);

    // All should be different breakpoints
    EXPECT_NE(bp1, bp2);
    EXPECT_NE(bp1, bp3);
    EXPECT_NE(bp2, bp3);

    // Each should be findable in its own context
    MemoryPageDescriptor rom0;
    rom0.mode = BANK_ROM;
    rom0.page = 0;
    rom0.addressInPage = 0x0000;
    MemoryPageDescriptor rom1;
    rom1.mode = BANK_ROM;
    rom1.page = 1;
    rom1.addressInPage = 0x0000;
    MemoryPageDescriptor ram0;
    ram0.mode = BANK_RAM;
    ram0.page = 0;
    ram0.addressInPage = 0x0000;

    BreakpointDescriptor* found1 = _brkManager->FindAddressBreakpoint(0x0000, rom0);
    BreakpointDescriptor* found2 = _brkManager->FindAddressBreakpoint(0x0000, rom1);
    BreakpointDescriptor* found3 = _brkManager->FindAddressBreakpoint(0x0000, ram0);

    ASSERT_NE(found1, nullptr);
    ASSERT_NE(found2, nullptr);
    ASSERT_NE(found3, nullptr);

    EXPECT_EQ(found1->owner, "rom0_owner");
    EXPECT_EQ(found2->owner, "rom1_owner");
    EXPECT_EQ(found3->owner, "ram0_owner");
}

/// @brief Test that duplicate page-specific breakpoint returns same ID (idempotent)
TEST_F(BreakpointManager_test, PageSpecific_DuplicateRegistration_ReturnsExisting)
{
    // Register first time
    uint16_t bp1 = _brkManager->AddExecutionBreakpointInPage(0x3D00, 3, BANK_ROM, "owner1");
    ASSERT_NE(bp1, BRK_INVALID);

    size_t countAfterFirst = _brkManager->GetBreakpointsCount();

    // Register again with same address, page, and type
    uint16_t bp2 = _brkManager->AddExecutionBreakpointInPage(0x3D00, 3, BANK_ROM, "owner2");
    ASSERT_NE(bp2, BRK_INVALID);

    // Should return same ID (idempotent)
    EXPECT_EQ(bp1, bp2) << "Duplicate registration should return existing breakpoint ID";

    // Count should not increase
    size_t countAfterSecond = _brkManager->GetBreakpointsCount();
    EXPECT_EQ(countAfterSecond, countAfterFirst) << "Duplicate should not create new breakpoint";
}

/// @brief Test removing one page-specific breakpoint doesn't affect others at same address
TEST_F(BreakpointManager_test, PageSpecific_RemoveOne_OthersUnaffected)
{
    // Register breakpoints at same address in different pages
    uint16_t bp1 = _brkManager->AddExecutionBreakpointInPage(0x0100, 0, BANK_ROM, "keep1");
    uint16_t bp2 = _brkManager->AddExecutionBreakpointInPage(0x0100, 1, BANK_ROM, "remove");
    uint16_t bp3 = _brkManager->AddExecutionBreakpointInPage(0x0100, 2, BANK_ROM, "keep2");

    ASSERT_NE(bp1, BRK_INVALID);
    ASSERT_NE(bp2, BRK_INVALID);
    ASSERT_NE(bp3, BRK_INVALID);

    // Remove middle one
    bool removed = _brkManager->RemoveBreakpointByID(bp2);
    EXPECT_TRUE(removed);

    // Verify bp2 is gone
    EXPECT_EQ(_brkManager->GetBreakpointById(bp2), nullptr);

    // Verify bp1 and bp3 still exist
    EXPECT_NE(_brkManager->GetBreakpointById(bp1), nullptr);
    EXPECT_NE(_brkManager->GetBreakpointById(bp3), nullptr);

    // Verify they're still findable in their contexts
    MemoryPageDescriptor page0;
    page0.mode = BANK_ROM;
    page0.page = 0;
    page0.addressInPage = 0x0100;
    MemoryPageDescriptor page2;
    page2.mode = BANK_ROM;
    page2.page = 2;
    page2.addressInPage = 0x0100;

    EXPECT_NE(_brkManager->FindAddressBreakpoint(0x0100, page0), nullptr);
    EXPECT_NE(_brkManager->FindAddressBreakpoint(0x0100, page2), nullptr);
}

// ============================================================================
// ROM Paging Before Breakpoint Dispatch
// ============================================================================

/// @brief Verify ROM paging happens BEFORE breakpoint dispatch
///
/// This test verifies the fix for Hazard #144 "Landmark Order Conflict":
/// When execution enters TR-DOS ROM range ($3D00-$3DFF), the CF_TRDOS flag must be
/// set and ROM banks updated BEFORE breakpoint dispatch. Otherwise, page-specific
/// breakpoints in TR-DOS ROM won't match because the ROM page hasn't been paged in yet.
///
/// Setup:
/// 1. Create emulator with Pentagon model (has TR-DOS ROM on page 1)
/// 2. Set page-specific execution breakpoint at $3D00 in ROM page 1 (TR-DOS ROM)
/// 3. Execute code that jumps to $3D00 (triggers TR-DOS paging)
/// 4. Verify breakpoint fires (proves ROM paging happened before dispatch)
TEST_F(BreakpointManager_test, ROMPagingBeforeBreakpointDispatch)
{
    std::atomic<bool> breakpointTriggered{false};
    uint16_t breakpointAddress = 0x3D00;  // TR-DOS entry point

    /// region <Initialize>
    // Use EmulatorTestHelper to create Pentagon model with proper TR-DOS ROM and debug features
    Emulator* emulator = EmulatorTestHelper::CreateDebugEmulator({"breakpoints"}, "Pentagon", LoggerLevel::LogError);
    if (!emulator)
    {
        GTEST_SKIP() << "Failed to create Pentagon debug emulator";
    }

    EmulatorContext* context = emulator->GetContext();
    BreakpointManager* breakpointManager = emulator->GetBreakpointManager();
    Memory* memory = emulator->GetMemory();
    Z80* cpu = context->pCore->GetZ80();

    // Verify TR-DOS ROM is available (Pentagon model has it)
    if (memory->base_dos_rom == nullptr)
    {
        EmulatorTestHelper::CleanupEmulator(emulator);
        GTEST_SKIP() << "TR-DOS ROM not available (not Pentagon model)";
    }

    // Place test code in RAM at $8000
    // The OUT (#7FFD),#10 arms the TR-DOS entry (CF_SETDOSROM: 48K ROM slot + Beta128),
    // the JP $3D00 then triggers the Z80Step paging trap into the TR-DOS ROM
    memory->DirectWriteToZ80Memory(0x8000, 0x01);  // LD BC, $7FFD
    memory->DirectWriteToZ80Memory(0x8001, 0xFD);
    memory->DirectWriteToZ80Memory(0x8002, 0x7F);
    memory->DirectWriteToZ80Memory(0x8003, 0x3E);  // LD A, $10
    memory->DirectWriteToZ80Memory(0x8004, 0x10);
    memory->DirectWriteToZ80Memory(0x8005, 0xED);  // OUT (C), A
    memory->DirectWriteToZ80Memory(0x8006, 0x79);
    memory->DirectWriteToZ80Memory(0x8007, 0xC3);  // JP $3D00
    memory->DirectWriteToZ80Memory(0x8008, 0x00);  // $3D00 low byte
    memory->DirectWriteToZ80Memory(0x8009, 0x3D);  // $3D00 high byte
    memory->DirectWriteToZ80Memory(0x800A, 0x76);  // HALT (never reached)

    // Set PC to our test code in RAM
    cpu->pc = 0x8000;

    // Port $7FFD is the memory paging control port on all 128K configurations:
    //   Bit 0-2 (0x07): RAM page select - which RAM page (0-7) maps to bank 3 ($C000-$FFFF)
    //   Bit 3   (0x08): Screen select - 0 = normal screen (page 5), 1 = shadow screen (page 7)
    //   Bit 4   (0x10): ROM select - which ROM pages to $0000-$3FFF
    //                   Normal mode: 0 = 128K ROM, 1 = 48K ROM
    //                   CF_TRDOS mode: 0 = System ROM, 1 = TR-DOS ROM
    //   Bit 5   (0x20): Paging disable - once set, paging disabled until reset (48K lock mode)
    //   Bit 6-7 (0xC0): Unused on standard 128K/Pentagon
    //
    // The OUT (#7FFD),#10 above goes through the hardware path: Port_7FFD_Out stores
    // p7FFD and UpdateZ80Banks() maps the 48K ROM and arms CF_SETDOSROM (original
    // UnrealSpeccy set_banks() semantics: 48K ROM slot + trdos_present). When CF_TRDOS
    // is later set by the paging trap, UpdateZ80Banks() checks (p7FFD & 0x10):
    //   - If set: SetROMDOS() -> pages in TR-DOS ROM (page 1)
    //   - If not: SetROMSystem() -> pages in System ROM (page 0)
    //
    // NOTE: paging is armed via a real OUT (not a raw p7FFD store) because this test
    // verifies the Z80 execution path: CF_SETDOSROM is raised by UpdateZ80Banks() on
    // the port write, and when PC enters $3D00-$3DFF the step logic sets CF_TRDOS and
    // calls UpdateZ80Banks(), which consults p7FFD to select the ROM.

    // Register MessageCenter event handler
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    auto handler = [&breakpointTriggered, emulator](int /*id*/, Message* /*message*/) {
        breakpointTriggered.store(true);
        emulator->Resume();
    };
    uint64_t handlerId = messageCenter.AddObserver(NC_EXECUTION_BREAKPOINT, handler);

    /// endregion </Initialize>

    // Create PAGE-SPECIFIC execution breakpoint at $3D00 in ROM page 1 (TR-DOS ROM)
    // This is the critical part: breakpoint is in TR-DOS ROM, not 128K ROM
    // Pre-fix (Hazard #144): Breakpoint dispatch happened BEFORE ROM paging,
    //   so the page check would see ROM page 0 (128K ROM) instead of page 1 (TR-DOS)
    // Post-fix: ROM paging happens FIRST, so page check correctly sees ROM page 1
    uint16_t brkID = breakpointManager->AddExecutionBreakpointInPage(breakpointAddress,
                                                                     1,  // ROM page 1 = TR-DOS ROM on Pentagon
                                                                     BANK_ROM, BreakpointManager::OWNER_INTERACTIVE);
    ASSERT_NE(brkID, BRK_INVALID) << "Failed to add page-specific breakpoint";

    // Execute: The test code at $8000 will:
    // 1. LD BC,$7FFD / LD A,$10 / OUT (C),A - arm CF_SETDOSROM via Port_7FFD_Out
    //    (p7FFD bit 4 = 48K ROM slot, Beta128 present)
    // 2. JP $3D00 - PCH becomes 0x3D
    // 3. (Post-fix) ROM paging: CF_TRDOS flag set, TR-DOS ROM paged in
    // 4. Breakpoint dispatch: now sees correct ROM page 1
    // 5. Breakpoint matches and fires
    emulator->RunNCPUCycles(60, false);

    // Wait for the async callback: For returns as soon as it ran (the default bound, scaled: a loaded host delays it)
    TestWait::For([&breakpointTriggered] { return breakpointTriggered.load(); });

    // Remove observer before checking result
    messageCenter.RemoveObserverById(NC_EXECUTION_BREAKPOINT, handlerId);

    // THE CRITICAL ASSERTION:
    // If Hazard #144 is NOT fixed: breakpoint won't fire (ROM paging after dispatch)
    // If Hazard #144 IS fixed: breakpoint fires (ROM paging before dispatch)
    if (!breakpointTriggered.load())
    {
        EmulatorTestHelper::CleanupEmulator(emulator);
        FAIL() << "Page-specific breakpoint at $3D00 (TR-DOS ROM page 1) did not fire. "
               << "This indicates Hazard #144 regression: ROM paging is happening AFTER "
               << "breakpoint dispatch instead of BEFORE.";
    }

    /// region <Release>
    EmulatorTestHelper::CleanupEmulator(emulator);
    /// endregion </Release>
}


/// The page as the text surfaces write it ("ram32", "rom3", "cache0"; JSON {kind, page}), checked against the
/// machine's pages, named back the same way and shown in the text listing
TEST_F(BreakpointManager_test, PageSpec_ParseNameAndMachinePages)
{
    uint8_t page = 0;
    MemoryBankModeEnum type = BANK_INVALID;
    std::string error;
    EXPECT_TRUE(BreakpointManager::ParsePageSpec("RAM0x20", page, type, error));
    EXPECT_EQ(page, 0x20);
    EXPECT_EQ(type, BANK_RAM);
    EXPECT_TRUE(BreakpointManager::ParsePageSpec("rom$3", page, type, error));
    EXPECT_EQ(page, 3);
    EXPECT_EQ(type, BANK_ROM);
    EXPECT_TRUE(BreakpointManager::ParsePageSpec("cache1", page, type, error));
    EXPECT_EQ(type, BANK_CACHE);
    for (const char* bad : {"ram", "ram:5", "ram256", "ram12x", "vram1", "32"})
    {
        error.clear();
        EXPECT_FALSE(BreakpointManager::ParsePageSpec(bad, page, type, error)) << bad;
        EXPECT_FALSE(error.empty()) << bad;
    }

    _context->config.ramsize = 128;  // a 128K machine: RAM pages 0-7
    EXPECT_TRUE(_brkManager->HasPage(7, BANK_RAM));
    EXPECT_FALSE(_brkManager->HasPage(8, BANK_RAM));
    EXPECT_FALSE(_brkManager->HasPage(MAX_CACHE_PAGES, BANK_CACHE));

    error.clear();
    EXPECT_EQ(_brkManager->AddMemoryBreakpointInPageSpec(0xC000, BRK_MEM_EXECUTE, "ram8", error), BRK_INVALID);
    EXPECT_NE(error.find("no page"), std::string::npos) << error;
    const uint16_t id = _brkManager->AddMemoryBreakpointInPageSpec(0xC000, BRK_MEM_EXECUTE, "ram7", error);
    ASSERT_NE(id, BRK_INVALID);
    const BreakpointSnapshot bp = _brkManager->GetBreakpointById(id);
    EXPECT_EQ(bp->matchType, BRK_MATCH_BANK_ADDR);
    EXPECT_EQ(bp->page, 7);
    EXPECT_EQ(BreakpointManager::PageSpecName(*bp), "ram7");
    EXPECT_STREQ(BreakpointManager::PageKindName(bp->pageType), "ram");
    EXPECT_NE(_brkManager->GetBreakpointListAsString().find("in ram7"), std::string::npos);

    const uint16_t plain = _brkManager->AddMemoryBreakpointInPageSpec(0x8000, BRK_MEM_WRITE, "", error);
    EXPECT_EQ(BreakpointManager::PageSpecName(*_brkManager->GetAllBreakpoints().at(plain)), "")
        << "no page: the address in any page";
}

/// --page bank8kN (platform-debugging P4): an 8K RAM bank, the Next's MMU unit, is the half of 16K page N / 2; the
/// offset in the page takes the half and the address's place in its slot, a range stays in one 8K slot
TEST_F(BreakpointManager_test, PageSpec_EightKBank)
{
    _context->config.ramsize = 1024;  // RAM pages 0-63
    BreakpointSpec spec;
    spec.access = BRK_MEM_WRITE;
    spec.address = 0xE005;
    std::string error;
    ASSERT_TRUE(BreakpointManager::ParsePageInto("bank8k33", spec, error)) << error;
    EXPECT_EQ(spec.page, 16);
    EXPECT_EQ(spec.pageType, BANK_RAM);
    const uint16_t id = _brkManager->AddBreakpoint(spec, error);
    ASSERT_NE(id, BRK_INVALID) << error;
    const BreakpointSnapshot bp = _brkManager->GetBreakpointById(id);
    EXPECT_EQ(bp->page, 16);
    EXPECT_EQ(bp->PageOffset(), 0x2005) << "the upper half of page 16";

    BreakpointSpec lower = spec;
    ASSERT_TRUE(BreakpointManager::ParsePageInto("BANK8K#20", lower, error)) << error;
    lower.address = 0x4005;
    const uint16_t low = _brkManager->AddBreakpoint(lower, error);
    ASSERT_NE(low, BRK_INVALID) << error;
    EXPECT_EQ(_brkManager->GetBreakpointById(low)->PageOffset(), 0x0005) << "bank #20: the lower half of page 16";

    spec.hasEnd = true;
    spec.addressEnd = 0xC005;
    spec.address = 0xBFFF;
    EXPECT_EQ(_brkManager->AddBreakpoint(spec, error), BRK_INVALID);
    EXPECT_NE(error.find("one 8K slot"), std::string::npos) << error;
    for (const char* bad : {"bank8k", "bank8k512", "bank8kx"})
    {
        error.clear();
        EXPECT_FALSE(BreakpointManager::ParsePageInto(bad, spec, error)) << bad;
        EXPECT_NE(error.find("8K bank"), std::string::npos) << error;
    }
}

/// Note and group set after creation (WebAPI POST /breakpoints note / group, Lua / Python bp_note / bp_group, the
/// CLI note); unknown ids and an empty group are refused
TEST_F(BreakpointManager_test, SetNoteAndGroup)
{
    const uint16_t id = _brkManager->AddExecutionBreakpoint(0x8000);
    ASSERT_NE(id, BRK_INVALID);
    EXPECT_TRUE(_brkManager->SetBreakpointNote(id, "main loop"));
    EXPECT_TRUE(_brkManager->SetBreakpointGroup(id, "game"));
    const BreakpointSnapshot bp = _brkManager->GetBreakpointById(id);
    EXPECT_EQ(bp->note, "main loop");
    EXPECT_EQ(bp->group, "game");
    EXPECT_NE(_brkManager->GetBreakpointListAsString().find("main loop"), std::string::npos);
    EXPECT_EQ(_brkManager->GetBreakpointsByGroup("game"), std::vector<uint16_t>{id});

    EXPECT_FALSE(_brkManager->SetBreakpointNote(id + 100, "x"));
    EXPECT_FALSE(_brkManager->SetBreakpointGroup(id, ""));
    EXPECT_EQ(_brkManager->GetBreakpointById(id)->group, "game") << "a refused group leaves the old one";
    EXPECT_TRUE(_brkManager->SetBreakpointNote(id, ""));
    EXPECT_TRUE(_brkManager->GetBreakpointById(id)->note.empty());
}

/// breakpoints_changed names what changed (protocol.md §5.2 {cpu, ids[]}): ids added, changed or removed
/// since the last report, never a hidden (step-over) breakpoint, nothing when nothing changed
TEST_F(BreakpointManager_test, ChangedIdsSinceLastReport)
{
    _brkManager->TakeChangedIds();
    const uint16_t a = _brkManager->AddExecutionBreakpoint(0x8000);
    const uint16_t b = _brkManager->AddMemWriteBreakpoint(0x4000);
    EXPECT_EQ(_brkManager->TakeChangedIds(), (std::vector<uint16_t>{a, b}));
    EXPECT_TRUE(_brkManager->TakeChangedIds().empty()) << "nothing changed since";

    _brkManager->DeactivateBreakpoint(b);
    _brkManager->SetBreakpointNote(a, "loop");
    EXPECT_EQ(_brkManager->TakeChangedIds(), (std::vector<uint16_t>{a, b}));

    auto* stepOver = new BreakpointDescriptor();
    stepOver->memoryType = BRK_MEM_EXECUTE;
    stepOver->z80address = 0x9000;
    stepOver->hidden = true;
    const uint16_t hidden = _brkManager->AddBreakpoint(stepOver);
    ASSERT_NE(hidden, BRK_INVALID);
    EXPECT_TRUE(_brkManager->TakeChangedIds().empty()) << "a hidden breakpoint is internal";

    _brkManager->RemoveBreakpointByID(a);
    EXPECT_EQ(_brkManager->TakeChangedIds(), (std::vector<uint16_t>{a}));
}

/// region <Hot-path matching (hotpath-matching-design.md)>

/// The manager with a memory model behind it (physical breakpoints read the page a slot shows) and a helper
/// that asks what the hot path would answer
class BreakpointMatching_Test : public ::testing::Test
{
protected:
    EmulatorContext* _context = nullptr;
    BreakpointManagerCUT* _bpm = nullptr;
    Memory* _memory = nullptr;

    void SetUp() override
    {
        MessageCenter::DisposeDefaultMessageCenter();
        _context = new EmulatorContext(LoggerLevel::LogError);
        _context->config.ramsize = 128;  // a 128K: RAM pages 0-7
        _memory = new Memory(_context);
        _context->pMemory = _memory;
        _memory->Reset();
        _bpm = new BreakpointManagerCUT(_context);
    }
    void TearDown() override
    {
        delete _bpm;
        delete _memory;
        _context->pMemory = nullptr;
        delete _context;
        MessageCenter::DisposeDefaultMessageCenter();
    }

    uint16_t Add(const BreakpointSpec& spec)
    {
        std::string error;
        const uint16_t id = _bpm->AddBreakpoint(spec, error);
        EXPECT_NE(id, BRK_INVALID) << error;
        return id;
    }
    static BreakpointSpec Memory_(uint8_t access, uint16_t from, uint16_t to)
    {
        BreakpointSpec s;
        s.access = access;
        s.address = from;
        s.hasEnd = to != from;
        s.addressEnd = to;
        return s;
    }
    BreakpointDescriptor Bp(uint16_t id) { return *_bpm->GetBreakpointById(id); }
};

TEST_F(BreakpointMatching_Test, RangeHitsItsEndsAndMissesOneOutside)
{
    const uint16_t w = Add(Memory_(BRK_MEM_WRITE, 0x5B00, 0x5BFF));
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x5AFF), BRK_INVALID);
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x5B00), w);
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x5B80), w);
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x5BFF), w);
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x5C00), BRK_INVALID);
    EXPECT_EQ(_bpm->HandleMemoryRead(0x5B80), BRK_INVALID) << "a write range does not watch reads";
    EXPECT_EQ(_bpm->HandlePCChange(0x5B80), BRK_INVALID);

    const uint16_t x = Add(Memory_(BRK_MEM_EXECUTE, 0xFFF0, 0xFFFF));  // a range up to the top of memory
    EXPECT_EQ(_bpm->HandlePCChange(0xFFFF), x);
    EXPECT_EQ(_bpm->HandlePCChange(0x0000), BRK_INVALID);
}

TEST_F(BreakpointMatching_Test, PhysicalPageFiresThroughEverySlotThatShowsIt)
{
    BreakpointSpec spec = Memory_(BRK_MEM_WRITE, 0xC100, 0xC1FF);  // offsets #0100-#01FF
    spec.hasPage = true;
    spec.page = 5;
    spec.pageType = BANK_RAM;
    const uint16_t id = Add(spec);

    // RAM 5 sits in slot 1 (#4000) on a 128K
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x4100), id) << "slot 1 shows RAM 5";
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x41FF), id);
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x4200), BRK_INVALID) << "past the offsets";
    EXPECT_EQ(_bpm->HandleMemoryWrite(0xC100), BRK_INVALID) << "slot 3 shows another page";

    _memory->SetRAMPageToBank3(5);  // the same page in a second slot
    EXPECT_EQ(_bpm->HandleMemoryWrite(0xC100), id) << "through slot 3 too";
    EXPECT_EQ(_bpm->HandleMemoryWrite(0x4150), id);

    _memory->SetRAMPageToBank3(1);  // paged away again
    EXPECT_EQ(_bpm->HandleMemoryWrite(0xC100), BRK_INVALID);
    EXPECT_EQ(Bp(id).hitCount, 4u);
}

TEST_F(BreakpointMatching_Test, SlotOnlyFiresOnlyInItsSlot)
{
    BreakpointSpec spec = Memory_(BRK_MEM_EXECUTE, 0xC000, 0xC000);
    spec.hasPage = true;
    spec.page = 3;
    spec.slotOnly = true;
    const uint16_t id = Add(spec);

    _memory->SetRAMPageToBank3(3);
    EXPECT_EQ(_bpm->HandlePCChange(0xC000), id);
    _memory->SetRAMPageToBank3(4);
    EXPECT_EQ(_bpm->HandlePCChange(0xC000), BRK_INVALID) << "another page in the slot";
    _memory->SetRAMPageToBank1(3);  // the page in slot 1: not its slot
    EXPECT_EQ(_bpm->HandlePCChange(0x4000), BRK_INVALID);

    // Another breakpoint on #4000 makes the filter say "maybe" there: the resolve must still skip the slot-only
    // one (its page is in slot 1, but it watches slot 3)
    const uint16_t plain = Add(Memory_(BRK_MEM_EXECUTE, 0x4000, 0x4000));
    EXPECT_EQ(_bpm->HandlePCChange(0x4000), plain);
    EXPECT_EQ(Bp(id).hitCount, 1u) << "counted only for the slot-3 hit above";
}

TEST_F(BreakpointMatching_Test, MaskedPortFiresOnEveryMatchingPort)
{
    BreakpointSpec spec;
    spec.type = BRK_IO;
    spec.access = BRK_IO_IN;
    spec.address = 0x00FE;
    spec.portMask = 0x00FF;  // #FE on any high byte (the ULA decodes A0 only, but #xxFE is what code uses)
    const uint16_t id = Add(spec);
    for (uint16_t port : {0x00FE, 0x7FFE, 0xBFFE, 0xFEFE, 0xFFFE})
        EXPECT_EQ(_bpm->HandlePortIn(port), id) << std::hex << port;
    EXPECT_EQ(_bpm->HandlePortIn(0x00FF), BRK_INVALID);
    EXPECT_EQ(_bpm->HandlePortOut(0x7FFE), BRK_INVALID) << "an IN breakpoint";
}

TEST_F(BreakpointMatching_Test, TwoBreakpointsOnOneAddressAreBothSeen)
{
    const uint16_t range = Add(Memory_(BRK_MEM_READ, 0x8000, 0x80FF));
    const uint16_t point = Add(Memory_(BRK_MEM_READ, 0x8010, 0x8010));
    EXPECT_EQ(_bpm->HandleMemoryRead(0x8010), range) << "the first in id order stops";
    EXPECT_EQ(Bp(range).hitCount, 1u);
    EXPECT_EQ(Bp(point).hitCount, 1u) << "both are counted";

    // With the range waiting for its 3rd hit, the point decides
    _bpm->RemoveBreakpointByID(range);
    BreakpointSpec later = Memory_(BRK_MEM_READ, 0x8000, 0x80FF);
    later.hitMode = BRK_HIT_EQUAL;
    later.hitTarget = 3;
    const uint16_t waiting = Add(later);
    EXPECT_EQ(_bpm->HandleMemoryRead(0x8010), point);
    EXPECT_EQ(_bpm->HandleMemoryRead(0x8020), BRK_INVALID) << "only the waiting range covers it";
    EXPECT_EQ(_bpm->HandleMemoryRead(0x8030), waiting) << "its 3rd hit";
}

TEST_F(BreakpointMatching_Test, DisabledNeverFires)
{
    const uint16_t id = Add(Memory_(BRK_MEM_EXECUTE, 0x1234, 0x1234));
    _bpm->DeactivateBreakpoint(id);
    EXPECT_EQ(_bpm->HandlePCChange(0x1234), BRK_INVALID);
    EXPECT_EQ(_bpm->GetHotState()->hasExec, 0) << "nothing active: the gate is closed";
    _bpm->ActivateBreakpoint(id);
    EXPECT_EQ(_bpm->HandlePCChange(0x1234), id);
}

TEST_F(BreakpointMatching_Test, HitPolicies)
{
    struct Case
    {
        BreakpointHitModeEnum mode;
        uint32_t target;
        std::vector<bool> stops;  // hits 1..6
    };
    const Case cases[] = {
        {BRK_HIT_ALWAYS, 0, {true, true, true, true, true, true}},
        {BRK_HIT_EQUAL, 3, {false, false, true, false, false, false}},
        {BRK_HIT_AT_LEAST, 3, {false, false, true, true, true, true}},
        {BRK_HIT_MULTIPLE, 2, {false, true, false, true, false, true}},
    };
    for (const Case& c : cases)
    {
        _bpm->ClearBreakpoints();
        BreakpointSpec spec = Memory_(BRK_MEM_WRITE, 0x9000, 0x9000);
        spec.hitMode = c.mode;
        spec.hitTarget = c.target;
        const uint16_t id = Add(spec);
        for (size_t i = 0; i < c.stops.size(); i++)
            EXPECT_EQ(_bpm->HandleMemoryWrite(0x9000) == id, c.stops[i])
                << BreakpointManager::HitModeName(c.mode) << " " << c.target << ", hit " << i + 1;
        EXPECT_EQ(Bp(id).hitCount, 6u);
        EXPECT_TRUE(_bpm->ResetHitCount(id));
        EXPECT_EQ(Bp(id).hitCount, 0u);
    }
}

TEST_F(BreakpointMatching_Test, TtdReplayAndTheExecPassNeitherHitNorCount)
{
    const uint16_t id = Add(Memory_(BRK_MEM_EXECUTE, 0x0038, 0x0038));
    _context->ttdReplayActive = true;
    EXPECT_EQ(_bpm->HandlePCChange(0x0038), BRK_INVALID);
    _context->ttdReplayActive = false;
    EXPECT_EQ(Bp(id).hitCount, 0u) << "a replay re-executes history";

    _bpm->ArmExecPass(0x0038);
    EXPECT_EQ(_bpm->HandlePCChange(0x0038), BRK_INVALID) << "stepping on from where it stopped";
    EXPECT_EQ(Bp(id).hitCount, 0u);
    EXPECT_EQ(_bpm->HandlePCChange(0x0038), id) << "the pass is used up";
    EXPECT_EQ(Bp(id).hitCount, 1u);
}

TEST_F(BreakpointMatching_Test, SpecValidation)
{
    std::string error;
    BreakpointSpec backwards = Memory_(BRK_MEM_READ, 0x8000, 0x8000);
    backwards.hasEnd = true;
    backwards.addressEnd = 0x7FFF;
    EXPECT_EQ(_bpm->AddBreakpoint(backwards, error), BRK_INVALID);
    EXPECT_NE(error.find("ends before"), std::string::npos) << error;

    BreakpointSpec acrossPages = Memory_(BRK_MEM_READ, 0x7F00, 0x80FF);
    acrossPages.hasPage = true;
    acrossPages.page = 2;
    EXPECT_EQ(_bpm->AddBreakpoint(acrossPages, error), BRK_INVALID);
    EXPECT_NE(error.find("one 16K page"), std::string::npos) << error;

    BreakpointSpec noPage = Memory_(BRK_MEM_READ, 0x8000, 0x8000);
    noPage.hasPage = true;
    noPage.page = 8;  // a 128K has RAM 0-7
    EXPECT_EQ(_bpm->AddBreakpoint(noPage, error), BRK_INVALID);
    EXPECT_NE(error.find("no page"), std::string::npos) << error;

    BreakpointSpec maskOnMemory = Memory_(BRK_MEM_READ, 0x8000, 0x8000);
    maskOnMemory.portMask = 0x00FF;
    EXPECT_EQ(_bpm->AddBreakpoint(maskOnMemory, error), BRK_INVALID);

    BreakpointSpec zeroTarget = Memory_(BRK_MEM_READ, 0x8000, 0x8000);
    zeroTarget.hitMode = BRK_HIT_EQUAL;
    EXPECT_EQ(_bpm->AddBreakpoint(zeroTarget, error), BRK_INVALID);

    BreakpointSpec slotWithoutPage = Memory_(BRK_MEM_READ, 0x8000, 0x8000);
    slotWithoutPage.slotOnly = true;
    EXPECT_EQ(_bpm->AddBreakpoint(slotWithoutPage, error), BRK_INVALID);
    EXPECT_TRUE(_bpm->GetAllBreakpoints().empty()) << "nothing was added";
}

TEST_F(BreakpointMatching_Test, HitSpecTextForms)
{
    BreakpointHitModeEnum mode;
    uint32_t target = 0;
    std::string error;
    EXPECT_TRUE(BreakpointManager::ParseHitSpec("5", mode, target, error));
    EXPECT_EQ(mode, BRK_HIT_EQUAL);
    EXPECT_EQ(target, 5u);
    EXPECT_TRUE(BreakpointManager::ParseHitSpec(">=3", mode, target, error));
    EXPECT_EQ(mode, BRK_HIT_AT_LEAST);
    EXPECT_TRUE(BreakpointManager::ParseHitSpec("%4", mode, target, error));
    EXPECT_EQ(mode, BRK_HIT_MULTIPLE);
    EXPECT_TRUE(BreakpointManager::ParseHitSpec("", mode, target, error));
    EXPECT_EQ(mode, BRK_HIT_ALWAYS);
    for (const char* bad : {"0", ">=", "%0", "x", "5x"})
        EXPECT_FALSE(BreakpointManager::ParseHitSpec(bad, mode, target, error)) << bad;
}

/// 10 000 overlapping ranges: the candidate sets are interned, so the tables stay small, and every address
/// still finds its breakpoints
TEST_F(BreakpointMatching_Test, ManyOverlappingRangesShareCandidateSets)
{
    {
        BreakpointManager::Batch batch(*_bpm);  // one repaint for all of them
        for (uint32_t i = 0; i < 10000; i++)
        {
            const uint16_t from = static_cast<uint16_t>((i * 37) & 0xEFFF);
            Add(Memory_(BRK_MEM_WRITE, from, static_cast<uint16_t>(from + 255)));
        }
        EXPECT_EQ(_bpm->GetHotState()->hasWrite, 0) << "nothing painted inside the batch";
    }
    EXPECT_EQ(_bpm->GetHotState()->hasWrite, 1);
    EXPECT_LE(_bpm->_candidateSets.size(), 2u * 10000u + 1u) << "a set per range boundary at most";
    // Brute force against the hot path on a sample of addresses
    const BreakpointListByID all = _bpm->GetAllBreakpoints();
    for (uint32_t a = 0; a < 0x10000; a += 97)
    {
        uint16_t expect = BRK_INVALID;
        for (const auto& [id, bp] : all)
            if (a >= bp->z80address && a <= bp->EndAddress())
            {
                expect = id;
                break;
            }
        EXPECT_EQ(_bpm->HandleMemoryWrite(static_cast<uint16_t>(a)), expect) << std::hex << a;
    }
}

/// endregion </Hot-path matching>

// The list shows a low address with its leading zeros: the type column's std::left padded #0038 as "3800" before
TEST_F(BreakpointManager_test, ListShowsALowAddressWithLeadingZeros)
{
    _brkManager->AddExecutionBreakpoint(0x0038);
    _brkManager->AddMemWriteBreakpoint(0x5C78);
    const std::string list = _brkManager->GetBreakpointListAsString();
    EXPECT_NE(list.find("0x0038"), std::string::npos) << list;
    EXPECT_EQ(list.find("0x3800"), std::string::npos) << list;
    EXPECT_NE(list.find("0x5C78"), std::string::npos) << list;
}

/// A user's clear removes the user's breakpoints only: the BASIC typer's ROM control points (owned by the
/// analyzer manager) and hidden step / trap breakpoints stay with their owners
TEST_F(BreakpointManager_test, ClearUserBreakpointsKeepsOwnedAndHiddenOnes)
{
    const uint16_t user = _brkManager->AddExecutionBreakpoint(0x8000);
    const uint16_t owned = _brkManager->AddExecutionBreakpoint(0x15DE, "analyzer_manager");

    auto* hiddenDesc = new BreakpointDescriptor();
    hiddenDesc->type = BRK_MEMORY;
    hiddenDesc->memoryType = BRK_MEM_EXECUTE;
    hiddenDesc->z80address = 0x9000;
    hiddenDesc->hidden = true;
    const uint16_t hidden = _brkManager->AddBreakpoint(hiddenDesc);
    ASSERT_NE(user, BRK_INVALID);
    ASSERT_NE(owned, BRK_INVALID);
    ASSERT_NE(hidden, BRK_INVALID);

    const auto& all = _brkManager->GetAllBreakpoints();
    EXPECT_TRUE(BreakpointManager::IsUserBreakpoint(*all.at(user)));
    EXPECT_FALSE(BreakpointManager::IsUserBreakpoint(*all.at(owned)));
    EXPECT_FALSE(BreakpointManager::IsUserBreakpoint(*all.at(hidden)));

    _brkManager->ClearUserBreakpoints();

    EXPECT_EQ(_brkManager->GetAllBreakpoints().count(user), 0u);
    EXPECT_EQ(_brkManager->GetAllBreakpoints().count(owned), 1u);
    EXPECT_EQ(_brkManager->GetAllBreakpoints().count(hidden), 1u);
}

/// The surfaces change breakpoints from their own threads (DeZog, ZRCP, WebAPI, the GUI) while the emulation thread
/// walks them on every instruction. Here a breakpoint over all of memory counts every instruction without stopping,
/// and another thread adds, lists and removes the same kind meanwhile: a removal freed the descriptor the hot path
/// was counting on (TSan: a race on every change, ASan: a use after free). Runs ~100 ms: the machine must boot, run
/// and be hit while the changes come, and each change waits for the main loop to park
TEST_F(BreakpointManager_test, ChangesFromAnotherThreadWhileTheMachineRuns)
{
    Emulator* emulator = new Emulator(LoggerLevel::LogError);
    ASSERT_TRUE(emulator->Init());
    emulator->DebugOn();
    EmulatorContext* context = emulator->GetContext();
    context->pFeatureManager->setFeature(Features::kDebugMode, true);
    context->pFeatureManager->setFeature(Features::kBreakpoints, true);
    BreakpointManager* bpm = emulator->GetBreakpointManager();

    // Counts every instruction, never stops (the 2^32-1th hit only)
    auto everyInstruction = [] {
        BreakpointSpec spec;
        spec.access = BRK_MEM_EXECUTE;
        spec.address = 0x0000;
        spec.hasEnd = true;
        spec.addressEnd = 0xFFFF;
        spec.hitMode = BRK_HIT_EQUAL;
        spec.hitTarget = 0xFFFFFFFFu;
        return spec;
    };
    std::string error;
    const uint16_t counter = bpm->AddBreakpoint(everyInstruction(), error);
    ASSERT_NE(counter, BRK_INVALID) << error;

    emulator->StartAsync();
    ASSERT_TRUE(TestWait::For([&] { return bpm->GetBreakpointById(counter)->hitCount > 0; }, std::chrono::seconds(2)))
        << "the machine runs through the breakpoint";

    const uint32_t countedBefore = bpm->GetBreakpointById(counter)->hitCount;
    std::atomic<int> changes{0};
    std::thread surface([&] {
        std::string threadError;
        for (int i = 0; i < 50; i++)
        {
            const uint16_t id = bpm->AddBreakpoint(everyInstruction(), threadError);
            if (id == BRK_INVALID)
                break;
            bpm->DeactivateBreakpoint(id);
            bpm->ActivateBreakpoint(id);
            if (bpm->GetAllBreakpoints().count(id) != 1 || !bpm->RemoveBreakpointByID(id))
                break;
            changes++;
        }
    });
    surface.join();
    // The 50 changes may all go through before the machine runs another instruction (each waits for the main loop to
    // park): the machine still counting afterwards is the proof that the changes left it running
    const bool counting = TestWait::For([&] { return bpm->GetBreakpointById(counter)->hitCount > countedBefore; },
                                        std::chrono::seconds(2));
    const uint32_t countedAfter = bpm->GetBreakpointById(counter)->hitCount;

    emulator->Stop();
    emulator->Release();
    delete emulator;

    EXPECT_EQ(changes.load(), 50) << "every change went through: " << error;
    EXPECT_TRUE(counting) << "the machine runs on after the breakpoints changed: " << countedBefore << " -> "
                          << countedAfter;
}
