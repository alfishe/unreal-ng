#pragma once

/// @file heapcounter.h
/// @brief Test helper: the heap the code under test allocates, as the
/// allocator holds it. heapcounter.cpp replaces the global operator new and
/// delete of the test binary (a pass-through while not counting): between
/// Start() and Stop() every allocation adds its real block size
/// (malloc_size / malloc_usable_size) and every release subtracts it, so
/// Net() is what the window left allocated, rounding included. Only the
/// thread that called Start() counts: another thread's allocations and
/// releases inside the window (a thread an earlier test left, the
/// EmulatorManager watchdog) are not the code under test, and a block that
/// thread frees for the counting one is not subtracted. Platforms without a
/// block size query report Available() false.

#include <cstddef>
#include <cstdint>

namespace HeapCounter
{
    bool Available();
    void Start();
    void Stop();
    int64_t Net();
    /// The most the window held at once (Net() at its highest)
    int64_t Peak();
    /// Allocations the thread that called Start() made in the window, freed or not ("no allocation per call" checks)
    int64_t Allocations();
}  // namespace HeapCounter
