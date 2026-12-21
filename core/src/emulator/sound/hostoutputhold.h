#pragma once

// The host audio output hold (SoundManager::HostOutputHold) apart from SoundManager, so the classes that keep one as a
// member (Core, Emulator, TimeTravelController) do not include soundmanager.h, and with it every sound chip: a change
// to a chip's header recompiled about 1,320 of the 3,620 objects of a build (2026-12-20)

#include <atomic>
#include <cstdint>

class SoundManager;

/// Why the host audio output is held (SoundManager::HostHoldReason)
enum class SoundHostHoldReason : uint8_t
{
    DirectRun = 0,
    TtdReplay,
    Turbo,
    Unpaced,
};

/// A hold of the host audio output for one reason (SoundManager::HostOutputHold): see SoundManager, "Host output
/// holds". Defined in soundmanager.cpp
class SoundHostOutputHold
{
public:
    SoundHostOutputHold() = default;
    SoundHostOutputHold(SoundManager* sound, SoundHostHoldReason reason);
    ~SoundHostOutputHold() { Release(); }
    SoundHostOutputHold(SoundHostOutputHold&& other) noexcept;
    SoundHostOutputHold& operator=(SoundHostOutputHold&& other) noexcept;
    SoundHostOutputHold(const SoundHostOutputHold&) = delete;
    SoundHostOutputHold& operator=(const SoundHostOutputHold&) = delete;

    /// Gives the hold back (no-op when nothing is held); any thread
    void Release();
    bool IsHeld() const { return _sound.load(std::memory_order_acquire) != nullptr; }

private:
    // Atomic: two threads may give the same hold back (a step-over ends on the emulation thread while the
    // stepping thread cancels it); the exchange lets exactly one of them release it
    std::atomic<SoundManager*> _sound{nullptr};
    SoundHostHoldReason _reason = SoundHostHoldReason::DirectRun;
    uint32_t _epoch = 0;
};
