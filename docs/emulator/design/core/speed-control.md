# Speed Control System

## Overview

The emulator supports two forms of speed control:

1. **Speed Multiplier** - Fixed speed multipliers (1x, 2x, 4x, 8x, 16x) with audio synchronization
2. **Turbo Mode** - Maximum speed without audio synchronization

## Architecture

### Speed Multiplier

**Mechanism**: Scales the number of t-states executed per video frame

**Implementation**: `core/src/emulator/cpu/z80.cpp:285-321`

```cpp
void Z80::Z80FrameCycle()
{
    // Calculate scaled frame limit based on speed multiplier
    uint32_t scaledFrameLimit = config.frame * state.current_z80_frequency_multiplier;
    
    // Execute CPU cycles until frame complete
    while (cpu.t < scaledFrameLimit)
    {
        ProcessInterrupts(...);
        Z80Step();
        OnCPUStep();
    }
}
```

**Supported Multipliers**:
- 1x: 3.5 MHz (69,888 t-states/frame)
- 2x: 7 MHz (139,776 t-states/frame)
- 4x: 14 MHz (279,552 t-states/frame)
- 8x: 28 MHz (559,104 t-states/frame)
- 16x: 56 MHz (1,118,208 t-states/frame)

**Frame Rate**: Fixed at ~50 FPS (synchronized to audio callback)

**Audio Behavior**: Pitch increases proportionally to speed multiplier

### Turbo Mode

**Mechanism**: Bypasses audio synchronization, allowing unlimited frame rate

**Implementation**: `core/src/emulator/mainloop.cpp:115-133`

```cpp
void MainLoop::Run(volatile bool& stopRequested)
{
    while (!stopRequested)
    {
        RunFrame();
        
        if (!config.turbo_mode)
        {
            // Normal: Wait for audio buffer drain
            std::unique_lock<std::mutex> lock(_audioBufferMutex);
            _cv.wait_for(lock, timeout, [&]{ 
                return _moreAudioDataRequested.load(); 
            });
        }
        // Turbo: No wait, immediate next frame
    }
}
```

**Frame Rate**: Unlimited (100s-1000s FPS, depends on host CPU)

**Render decimation** (2026-09-05, turbo tape design r4): in turbo mode without
audio and without active recording, only 1 of every `MainLoop::TURBO_RENDER_DECIMATION`
(50) frames performs rendering work (contingent per-t-state rendering — including
border-OUT-driven entries — framebuffer latch and frame-refresh notification); the
rendered frame keeps full ScreenHQ fidelity from t=0. Per-step analog synth whose
output turbo already discards (TurboSound AY mixing) is skipped too. Machine timing
per frame is unchanged; every other mode is unaffected. Measured: core frame cost
818 → 137 µs (~146x ceiling), live tape load ~85x end-to-end (after the 48K port-FE
static-logger debug line was aligned with the gated `MLOGDEBUG` path — design r5) — see
`docs/inprogress/2026-09-04-turbo-tape-loading/design.md` r4–r5.

A **direct run** (run_frames, run_tstates, steps, run_to_*: `Emulator::DirectStepScope`) draws every frame it can
end in, so a screenshot or the debugger after it shows the run's last frame, not the last one the decimation let
through (which one would follow the host's speed under adaptive decimation): `run_frames N` draws its last two
frames, a run whose end is not known in advance (a step, a run to a point, a T-state run) draws all of them. A frame
a pause interrupted while it was skipped is drawn from the run's start when the run can end in it
(`MainLoop::SetDirectRunDrawFrom`). TTD replay passes keep the decimation.

**Audio Options**:
- `turbo_mode_audio = false`: No audio generation (silent)
- `turbo_mode_audio = true`: Audio generation continues (high pitch)


### Hardware Turbo (guest-controlled CPU clock)

Distinct from both host mechanisms above. Several clones let the **guest** switch the
CPU clock (Scorpion ZS-256 Turbo+: 7 MHz flip-flop set/cleared by `IN` from the
`#7FFD`/`#1FFD` port families; ATM and Profi have their own turbo bits). The frame is
still 20 ms of real time; only the CPU executes N× T-states inside it. Video, AY, beeper,
Covox and the FDC keep their own clocks.

| | Host speed multiplier | Hardware turbo |
|---|---|---|
| who controls it | user (menu / API / INI) | guest software via ports |
| wall-clock frame | unchanged 20 ms (`MainLoop` deadline pacing) | unchanged 20 ms |
| CPU T-states per frame | × host | × `hw_turbo_ratio` |
| audio samples per frame | × host (excess is dropped by the ring's hard resync — "no realtime constraint") | **unchanged** (882 @44.1 kHz/50 Hz) |
| audio pitch | rises with the multiplier | unchanged |
| INT position / window | scaled | scaled |

**State** (`EmulatorState`, `platform.h`):

- `hw_turbo_ratio` — model-neutral hardware clock ratio, 1…8 (1 = base 3.5 MHz, 2 = 7 MHz,
  4 = 14 MHz, 6 = 21 MHz on the Sprinter; any integer, not only powers of two).
  **Maintained by the model's port decoder** from its own latch; the Scorpion
  decoder keeps `scorpion_turbo` (the documented flip-flop) and mirrors it into
  `hw_turbo_ratio` on the strobe and on reset. A new clone only has to set this field.
- `hw_turbo_ratio_applied` — the ratio the running frame executes with. The decoder may
  change `hw_turbo_ratio` mid-frame; the frame keeps the applied one until the boundary
  (or until `Z80::ApplyHardwareTurboNow`).
- `current_z80_frequency_multiplier` = `next_z80_frequency_multiplier × hw_turbo_ratio`,
  composed once per frame in `Z80::ApplyQueuedFrequencyMultiplier` at the frame boundary.
  The CPU loop, INT window and `Screen::GetCurrentTstate` descale use this **effective**
  value. Example: ratio 6 on Pentagon timing gives 71 680 × 6 = 430 080 T per frame,
  and the frame still lasts 20.48 ms.
- `EmulatorState::HostSpeedMultiplier()` = effective ÷ `hw_turbo_ratio_applied` — the host
  factor alone.
- `EmulatorState::AudioTstate(t)` = `t` ÷ `hw_turbo_ratio_applied` — CPU T-state position
  converted to the audio time base. At ratio 1 (every machine without a turbo) both
  helpers return without dividing.

**Reading the composed multiplier.** `Core::GetHostSpeedMultiplier()` is the host factor
alone (the one `speed` sets and TTD locks to 1); `Core::GetSpeedMultiplier()` is the
effective one, host × `hw_turbo_ratio`. A guest raising its hardware turbo while TTD
records therefore moves the second and leaves the first at 1, which is correct, not a
breach of the lock. Every automation plane reports the composed value read-only:

| Plane | Where |
|---|---|
| CLI | `setting effective_speed` (alias `effective`), and the `effective` line of `setting list` |
| WebAPI | `effective_speed` in `GET /settings` and `GET /settings/effective_speed` (PUT answers 400) |
| Lua / Python | `get_speed().effective` |
| WebSocket / MCP | `emulator.stats` `cpu.multiplier` |

**Audio rule** (the fix for the "hard resync – dropped … overfilled audio" storm under
Scorpion turbo, 2026-09-10): the sound path never sees the hardware factor.

- `SoundManager::handleFrameEnd` and `Covox::handleFrameEnd` size the frame with
  `config.frame * HostSpeedMultiplier()`.
- Every T-state handed to a renderer goes through `AudioTstate()`: the beeper port-OUT
  timestamp (`PortDecoder` `#FE` path), tape audio (`SoundManager::updateDAC`), Covox
  port writes, and the AY PLL step (`SoundChip_TurboSound::handleStep`, which then
  applies the host factor as before).
- blip_buf clock rates stay at `CPU_CLOCK_RATE`; nothing is reconfigured on a turbo
  toggle. Tape timing keeps scaling with the effective multiplier (loaders are
  CPU-timed, so tape loading works in turbo).

Before this rule the audio path scaled by the effective multiplier, so a Scorpion in
7 MHz pushed 40 ms of audio into every 20 ms frame; the Qt ring overfilled once per
frame and hard-resynced every few frames (121–140 ms dropped each time).

**Timing of the switch.** A hardware strobe is applied **immediately, mid-frame**
(`Z80::ApplyHardwareTurboNow`, called by the model decoder right after it changes
`hw_turbo_ratio`): the in-frame position `t` (and `haltpos`) is rescaled to the
new T-domain so the raster instant is preserved (the post-EI interrupt shadow is
`Z80State::boundary`, a property of the last instruction, so it needs no
rescaling), the multiplier/frequency/
`hw_turbo_ratio_applied` are updated, and `Z80::RecomputeFrameTiming()` refreshes the
frame length and INT window that `Z80FrameCycle` now reads from members on every
iteration. Host speed changes still apply at the frame boundary. Firmware depends on
the immediate switch: the Scorpion service monitors strobe `IN (#7FFD)` and at once time
an INT-bounded count loop (~96 917 T) to detect the 7 MHz clock; with the switch
deferred to the frame boundary that test always saw 3.5 MHz, left the "Computer speed"
menu item disabled and the flip-flop stuck on. Regression:
`ScorpionTurboDetect_Test` boots the real ProfROM v4.01 and base v2.9x images, presses
the magic button at 8 frame phases and requires the firmware's own detection flag
(`#E02D`/`#DFF8` = `#C0`) — 8/8 on both since the fix.

## Configuration

### CONFIG Structure

**File**: `core/src/emulator/platform.h:386-400`

```cpp
struct CONFIG
{
    /// Speed multiplier: 1x (default), 2x, 4x, 8x, or 16x
    uint8_t speed_multiplier = 1;
    
    /// Turbo/Max speed mode
    bool turbo_mode = false;
    
    /// Generate audio in turbo mode
    bool turbo_mode_audio = false;
};
```

### Persistence

Speed settings can be saved to INI file:

```ini
[emulator]
speed_multiplier=1
turbo_mode=0
turbo_mode_audio=0
```

## API

### Core Class

**File**: `core/src/emulator/cpu/core.h`

```cpp
class Core
{
public:
    // Speed multiplier control
    void SetSpeedMultiplier(uint8_t multiplier);  // 1, 2, 4, 8, 16
    uint8_t GetSpeedMultiplier() const;
    
    // Turbo mode control
    void EnableTurboMode(bool withAudio = false);
    void DisableTurboMode();
    bool IsTurboMode() const;
};
```

### Emulator Class

**File**: `core/src/emulator/emulator.h`

```cpp
class Emulator
{
public:
    // Speed control
    void SetSpeed(BaseFrequency_t speed);
    BaseFrequency_t GetSpeed();
    
    // Turbo mode control
    void EnableTurboMode(bool withAudio = false);
    void DisableTurboMode();
    bool IsTurboMode() const;
};
```

## Audio System Integration

### Audio Generation

**File**: `core/src/emulator/sound/soundmanager.cpp:75-151`

Audio is generated based on t-state position within the frame:

```cpp
void SoundManager::updateDAC(uint32_t frameTState, int16_t left, int16_t right)
{
    size_t sampleIndex = (frameTState * SAMPLES_PER_FRAME) / config.frame;
    _beeperBuffer[sampleIndex * 2] = left;
    _beeperBuffer[sampleIndex * 2 + 1] = right;
}
```

**Key Constants** (`core/src/emulator/sound/audio.h`):
- `AUDIO_SAMPLING_RATE = 44100` Hz
- `SAMPLES_PER_FRAME = 882` (@ 50 Hz)
- `AUDIO_CHANNELS = 2` (stereo)

### Synchronization

**Normal Mode**: Main loop waits for audio buffer half-full notification

```cpp
// MainLoop::Run()
_cv.wait_for(lock, timeout, [&]{ 
    return _moreAudioDataRequested.load(); 
});
```

**Turbo Mode**: Skip the wait, run immediately

### Audio Pitch Shift

When speed multiplier increases:

1. More t-states executed per frame → CPU runs faster
2. Audio events (beeper toggles, AY writes) occur at higher rate
3. Sample generation captures faster events
4. Result: Audio frequency content scales with multiplier

**Example** (4x speed):
- Beeper tone at 440 Hz becomes 1760 Hz
- Music plays 4× faster
- This is expected behavior

## Performance Characteristics

### Speed Multiplier Modes

| Mode | Effective CPU | Real FPS | Frame Time | Audio Pitch | Use Case |
|------|---------------|----------|------------|-------------|----------|
| 1x | 3.5 MHz | ~50 | 20ms | Normal | Normal gameplay |
| 2x | 7 MHz | ~50 | 20ms | 2× | Slightly faster |
| 4x | 14 MHz | ~50 | 20ms | 4× | Fast testing |
| 8x | 28 MHz | ~50 | 20ms | 8× | Very fast |
| 16x | 56 MHz | ~50 | 20ms | 16× | Extreme speed |

**Frame rate remains constant** due to audio synchronization.

### Turbo Mode

| Hardware | Turbo FPS | Frame Time | CPU Usage |
|----------|-----------|------------|-----------|
| Apple M1 | 500-800 | 1.2-2ms | ~100% (1 core) |
| Intel i7 | 300-500 | 2-3.3ms | ~100% (1 core) |

**Use cases**:
- Fast-forward tape loading
- Quick save state navigation
- Automated testing
- TAS (Tool-Assisted Speedrun) recording

## Implementation Details

### Frame Execution Flow

#### Normal Mode (1x multiplier)
```
MainLoop::Run()
  ├─ RunFrame()
  │  ├─ OnFrameStart()
  │  ├─ ExecuteCPUFrameCycle()
  │  │  └─ Z80FrameCycle()
  │  │     └─ Execute 69,888 t-states
  │  ├─ OnFrameEnd()
  │  │  └─ Generate 882 audio samples
  │  └─ Post NC_VIDEO_FRAME_REFRESH
  └─ Wait for audio buffer half-full (~20ms)
```

#### 4x Multiplier Mode
```
MainLoop::Run()
  ├─ RunFrame()
  │  ├─ ExecuteCPUFrameCycle()
  │  │  └─ Z80FrameCycle()
  │  │     └─ Execute 279,552 t-states (4x)
  │  ├─ OnFrameEnd()
  │  │  └─ Generate 882 audio samples (4x pitch)
  │  └─ Post NC_VIDEO_FRAME_REFRESH
  └─ Wait for audio buffer half-full (~20ms)
```

#### Turbo Mode
```
MainLoop::Run()
  ├─ RunFrame()
  │  ├─ ExecuteCPUFrameCycle()
  │  │  └─ Execute t-states
  │  ├─ OnFrameEnd()
  │  │  └─ [Optional] Generate audio
  │  └─ Post NC_VIDEO_FRAME_REFRESH
  └─ No wait → immediate next frame
```

### CPU Frequency Calculation

```cpp
// EmulatorState
state.base_z80_frequency = 3'500'000;  // 3.5 MHz
state.current_z80_frequency_multiplier = 4;
state.current_z80_frequency = 3'500'000 * 4 = 14'000'000;  // 14 MHz
```

### Frame T-States Calculation

```cpp
config.frame = 69888;  // Base t-states per frame
multiplier = 4;
scaledFrameLimit = 69888 * 4 = 279552;  // T-states per frame at 4x
```

## Comparison with Original

### Original Unreal Speccy

**Speed Control**: Adjusted `conf.intfq` (interrupt frequency)
- 50 Hz → 1x speed
- 100 Hz → 2x speed
- Resampler calculated frames per VSync

**Synchronization**: 
- Video: VSync lock
- Audio: Buffer throttling

**Audio**: Pitch-shifted by design

### New Implementation

**Speed Control**: Adjusted `speed_multiplier`
- Scales t-states per frame
- Interrupt frequency remains 50 Hz

**Synchronization**:
- Normal: Audio callback + condition variable
- Turbo: No synchronization

**Audio**: Pitch-shifted (same behavior)

### Advantages of New Implementation

1. **Cleaner API**: Dedicated methods vs direct config access
2. **Better separation**: Speed vs sync are independent
3. **More flexible**: Turbo mode for max speed
4. **Documented**: Comprehensive documentation
5. **Testable**: Clear entry points for testing

## Testing

### Unit Tests

```cpp
TEST(SpeedControl, SetSpeedMultiplier)
{
    Core core(context);
    
    core.SetSpeedMultiplier(4);
    EXPECT_EQ(4, core.GetSpeedMultiplier());
    EXPECT_EQ(14'000'000, core.GetCPUFrequency());
}

TEST(SpeedControl, TurboMode)
{
    Core core(context);
    
    core.EnableTurboMode();
    EXPECT_TRUE(core.IsTurboMode());
    
    core.DisableTurboMode();
    EXPECT_FALSE(core.IsTurboMode());
}
```

### Integration Tests

1. Load snapshot, run at 4x, verify frame count increases 4x faster
2. Enable turbo, verify FPS > 100
3. Toggle speeds during gameplay, verify smooth transitions
4. Verify audio pitch scales correctly with multiplier

## Future Enhancements

### Potential Improvements

1. **Variable Speed Multipliers**
   ```cpp
   void SetSpeedMultiplier(float multiplier);  // e.g., 1.5x, 2.3x
   ```

2. **Frame Skip in Turbo**
   ```cpp
   config.turbo_skip_video = true;  // Don't render video frames
   ```

3. **Gradual Speed Transitions**
   ```cpp
   core->SetSpeedMultiplierGradual(4, 500ms);  // Ease to 4x over 500ms
   ```

4. **Per-Device Speed Control**
   ```cpp
   core->SetCPUSpeed(4);    // CPU at 4x
   core->SetAYSpeed(1);     // AY chip at 1x (normal pitch)
   ```

5. **Rewind Feature**
   ```cpp
   // Use turbo + save states for rewind
   core->EnableRewindMode();
   ```

## References

- [Original Unreal Speccy](https://github.com/djdron/UnrealSpeccyP) - Speed control via `conf.intfq`
- [Speed control design notes](../../../inprogress/2026-02-07-speed-control/SPEED-CONTROL.md) - Original design and UI mockups

