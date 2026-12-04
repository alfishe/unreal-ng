# Recording System Architecture

## Overview

The Recording System provides flexible video and audio capture capabilities for the emulator. It supports:
- **Video+Audio recording** - Standard gameplay recordings
- **Audio-only recording** - For music playback, demos, sound effects
- **Multi-track recording** - Capture individual audio sources separately
- **Flexible source selection** - Record any combination of audio devices/channels

All recordings are based on **emulated time**, ensuring that turbo mode recordings play back at normal speed with correct timing.

## Master Switch Feature

The recording subsystem is guarded by the `recording` feature in `FeatureManager`:

| Feature | ID | Alias | Default | Description |
|---------|-----|-------|---------|-------------|
| Recording | `recording` | `rec` | **OFF** | Enable recording subsystem (video, audio, GIF capture) |

**Behavior:**
- **OFF (default)**: RecordingManager API calls early-exit with zero CPU overhead. Heavy functionality disabled by default.
- **ON**: RecordingManager is active and ready for recording commands.

```cpp
// Enable recording subsystem
featureManager->setFeature("recording", true);

// Now RecordingManager API is available
recordingManager->StartRecording("gameplay.mp4");
```

**CLI/WebAPI:**
```bash
feature recording on   # Enable recording subsystem
feature recording off  # Disable (default)
```

> **Note:** The `recording` feature is a **master switch only**. Individual recording actions (start, stop, codec selection) are API commands, not separate features.


## Architecture

### Core Components

```
┌─────────────────────────────────────────────────────────────┐
│                   RecordingManager                          │
│  - Lifecycle management (Start/Stop/Pause/Resume)           │
│  - Configuration (codecs, bitrate, formats)                 │
│  - Multi-track coordination                                 │
└──────────────┬────────────────────────────┬─────────────────┘
               │                            │
       ┌───────▼────────┐          ┌────────▼────────┐
       │  VideoCapture  │          │  AudioCapture   │
       │  - Frame queue │          │  - Multi-track  │
       │  - Timestamps  │          │  - Source mixer │
       └───────┬────────┘          └────────┬────────┘
               │                            │
       ┌───────▼────────────────────────────▼─────────┐
       │           EncoderInterface                   │
       │  - FFmpeg/libav integration (future)         │
       │  - Video codec (H.264, H.265, VP9, etc.)     │
       │  - Audio codec (AAC, MP3, FLAC, WAV, etc.)   │
       │  - Container muxing (MP4, MKV, AVI, etc.)    │
       └──────────────────────────────────────────────┘
```

### Audio Sources Hierarchy

The ZX Spectrum emulator supports multiple audio devices and channels:

```
Audio Output Tree:
├─ Final Mixed Output (Master)        [Stereo, 16-bit, 44.1 kHz]
│
├─ Beeper                              [Mono → Stereo]
│  └─ Digital 1-bit output
│
├─ AY-3-8910 Chip #1                  [3 channels → Stereo]
│  ├─ Channel A (Tone/Noise)
│  ├─ Channel B (Tone/Noise)
│  └─ Channel C (Tone/Noise)
│
├─ AY-3-8910 Chip #2 (TurboSound)     [3 channels → Stereo]
│  ├─ Channel A
│  ├─ Channel B
│  └─ Channel C
│
├─ AY-3-8910 Chip #3 (TurboSound)     [3 channels → Stereo]
│  ├─ Channel A
│  ├─ Channel B
│  └─ Channel C
│
├─ COVOX / DAC                        [Mono → Stereo]
│  └─ 8-bit digital audio
│
├─ General Sound (GS)                 [Multi-channel, depends on config]
│  └─ Wavetable synthesis
│
└─ Moonsound / OPL4                   [Stereo]
   └─ FM synthesis + PCM samples
```

**Total potential channels:**
- Beeper: 1 channel
- AY chips: 3 chips × 3 channels = 9 channels
- COVOX: 1 channel
- General Sound: N channels (configurable)
- Moonsound: 2 channels (stereo)

**Maximum:** ~15+ individual audio sources

## Audio Source Selection

### Recording Modes

#### 1. **Single-Track Mode** (Default)
Records final mixed output only.

```cpp
// Example: Record mixed audio
recordingManager->SetRecordingMode(RecordingMode::SingleTrack);
recordingManager->SelectAudioSource(AudioSource::MasterMix);
recordingManager->StartRecording("gameplay.mp4");
```

**Use cases:**
- Standard gameplay recordings
- YouTube videos
- Quick captures

#### 2. **Multi-Track Mode**
Records multiple audio sources to separate tracks in output file.

```cpp
// Example: Record AY chip separately from rest
recordingManager->SetRecordingMode(RecordingMode::MultiTrack);
recordingManager->AddAudioTrack("Master Mix", AudioSource::MasterMix);
recordingManager->AddAudioTrack("AY Chip 1", AudioSource::AY1_All);
recordingManager->AddAudioTrack("Beeper", AudioSource::Beeper);
recordingManager->StartRecording("demo.mkv");  // MKV supports multiple audio tracks
```

**Use cases:**
- Music production (remix/remaster)
- Sound effect extraction
- Audio analysis
- Post-processing flexibility

#### 3. **Channel-Split Mode**
Records individual AY channels separately.

```cpp
// Example: Record each AY channel separately
recordingManager->SetRecordingMode(RecordingMode::ChannelSplit);
recordingManager->AddAudioTrack("AY1 Channel A", AudioSource::AY1_ChannelA);
recordingManager->AddAudioTrack("AY1 Channel B", AudioSource::AY1_ChannelB);
recordingManager->AddAudioTrack("AY1 Channel C", AudioSource::AY1_ChannelC);
recordingManager->StartRecording("ay_music.flac");
```

**Use cases:**
- Music transcription
- Channel-by-channel analysis
- Remixing individual voices

#### 4. **Audio-Only Mode**
Records audio without video.

```cpp
// Example: Record audio to WAV file
recordingManager->SetRecordingMode(RecordingMode::AudioOnly);
recordingManager->SelectAudioSource(AudioSource::MasterMix);
recordingManager->StartRecording("music.wav", "", "pcm_s16le");
```

**Use cases:**
- Music archives
- Sound effect libraries
- Audio-only demos

### Audio Source Enumeration

```cpp
enum class AudioSourceType
{
    // Master output
    MasterMix,              // Final mixed output (all devices)
    
    // Individual devices
    Beeper,                 // Beeper output
    AY1_All,                // AY chip #1 (all channels mixed)
    AY2_All,                // AY chip #2 (all channels mixed)
    AY3_All,                // AY chip #3 (all channels mixed)
    COVOX,                  // COVOX/DAC output
    GeneralSound,           // General Sound output
    Moonsound,              // Moonsound/OPL4 output
    
    // Individual AY channels (chip 1)
    AY1_ChannelA,           // AY chip #1, channel A
    AY1_ChannelB,           // AY chip #1, channel B
    AY1_ChannelC,           // AY chip #1, channel C
    
    // Individual AY channels (chip 2)
    AY2_ChannelA,           // AY chip #2, channel A
    AY2_ChannelB,           // AY chip #2, channel B
    AY2_ChannelC,           // AY chip #2, channel C
    
    // Individual AY channels (chip 3)
    AY3_ChannelA,           // AY chip #3, channel A
    AY3_ChannelB,           // AY chip #3, channel B
    AY3_ChannelC,           // AY chip #3, channel C
    
    // Custom source (for future extensions)
    Custom
};
```

### Audio Track Configuration

```cpp
struct AudioTrackConfig
{
    std::string name;                    // Track name (for metadata)
    AudioSourceType source;              // Audio source type
    bool enabled = true;                 // Enable/disable track
    float volume = 1.0f;                 // Volume multiplier (0.0 - 1.0)
    int pan = 0;                         // Panning (-100 = left, 0 = center, +100 = right)
    std::string codec = "aac";          // Audio codec for this track
    uint32_t bitrate = 192;             // Bitrate in kbps
    uint32_t sampleRate = 44100;        // Sample rate (Hz)
};
```

## Recording Lifecycle

### 1. Configuration Phase

```cpp
RecordingManager* recording = context->pRecordingManager;

// Configure output format
recording->SetVideoEnabled(true);              // Enable/disable video
recording->SetRecordingMode(RecordingMode::MultiTrack);

// Configure video (if enabled)
recording->SetVideoResolution(640, 480);       // Upscale from native 256x192
recording->SetVideoFrameRate(50.0f);           // ZX Spectrum native rate
recording->SetVideoCodec("h264");
recording->SetVideoBitrate(5000);              // 5 Mbps

// Add audio tracks
AudioTrackConfig masterTrack;
masterTrack.name = "Master Audio";
masterTrack.source = AudioSourceType::MasterMix;
masterTrack.codec = "aac";
masterTrack.bitrate = 256;
recording->AddAudioTrack(masterTrack);

AudioTrackConfig ayTrack;
ayTrack.name = "AY Music";
ayTrack.source = AudioSourceType::AY1_All;
ayTrack.codec = "flac";                        // Lossless for music
recording->AddAudioTrack(ayTrack);
```

### 2. Recording Phase

```cpp
// Start recording
bool success = recording->StartRecording("output.mkv");
if (success)
{
    // Enable turbo mode for fast recording
    emulator->EnableTurboMode(true);  // with audio generation
    
    // Run emulation...
    // Frames and audio are automatically captured
    
    // Recording can be paused/resumed
    recording->PauseRecording();
    // ... user pauses emulation ...
    recording->ResumeRecording();
}
```

### 3. Finalization Phase

```cpp
// Stop recording
recording->StopRecording();

// Get recording statistics
RecordingStats stats = recording->GetStats();
std::cout << "Recorded " << stats.framesRecorded << " frames\n";
std::cout << "Duration: " << stats.recordedDuration << " seconds\n";
std::cout << "File size: " << stats.outputFileSize << " bytes\n";
```

---

## Frame Lifecycle Integration

The RecordingManager is integrated into the emulator's main loop at specific hook points. Recording only occurs when the feature is enabled **and** a recording session is active.

### Integration Points

```mermaid
sequenceDiagram
    participant ML as MainLoop
    participant SCR as Screen
    participant SM as SoundManager
    participant RM as RecordingManager
    participant ENC as Encoders
    
    Note over ML,ENC: Normal Frame Cycle (always runs)
    ML->>ML: RunFrame()
    ML->>SCR: RenderFrame()
    SCR-->>ML: framebuffer ready
    ML->>ML: OnFrameEnd()
    
    Note over ML,ENC: Audio Generation (if sound enabled)
    ML->>SM: handleFrameEnd()
    SM->>SM: GenerateAudio()
    SM-->>ML: audio buffer ready
    
    Note over ML,ENC: Recording Hook (only if recording active)
    ML->>RM: IsRecording()?
    alt Recording OFF (default)
        RM-->>ML: false
        Note right of ML: Skip capture (zero overhead)
    else Recording ON
        RM-->>ML: true
        ML->>RM: CaptureFrame(framebuffer)
        RM->>ENC: OnVideoFrame(fb, ts)
        SM->>RM: CaptureAudio(buffer, samples)
        RM->>ENC: OnAudioSamples(buffer, count, ts)
    end
```

### Video Capture (MainLoop::OnFrameEnd)

**File:** [`mainloop.cpp`](../../../../core/src/emulator/mainloop.cpp)

```cpp
void MainLoop::OnFrameEnd()
{
    // ... frame end processing ...

    // Recording integration: Capture video frame if recording
    if (_context->pRecordingManager && 
        _context->pRecordingManager->IsRecording() && 
        _context->pScreen)
    {
        try
        {
            _context->pRecordingManager->CaptureFrame(
                _context->pScreen->GetFramebufferDescriptor());
        }
        catch (const std::exception& e)
        {
            MLOGERROR("RecordingManager::CaptureFrame failed: %s", e.what());
        }
    }
}
```

### Audio Capture (SoundManager)

**File:** [`soundmanager.cpp`](../../../../core/src/emulator/sound/soundmanager.cpp)

```cpp
void SoundManager::GenerateAudio()
{
    // ... audio generation ...

    // Recording integration: Capture audio if recording
    if (_context->pRecordingManager && 
        _context->pRecordingManager->IsRecording())
    {
        _context->pRecordingManager->CaptureAudio(
            _outBuffer, 
            SAMPLES_PER_FRAME * AUDIO_CHANNELS);
    }
}
```

### RecordingManager Feature Guard

**File:** [`recordingmanager.cpp`](../../../../core/recording/src/recordingmanager.cpp)

```cpp
// Feature flag check (default: OFF)
bool RecordingManager::StartRecording(const std::string& filename, ...)
{
    if (!_featureEnabled)
    {
        MLOGWARNING("Recording feature is disabled. Enable with: feature recording on");
        return false;
    }
    // ... start recording logic ...
}

// Early exit in frame capture path
void RecordingManager::OnFrameEnd()
{
    if (!_featureEnabled)
        return;  // Zero overhead when disabled
    
    // ... dispatch to encoders ...
}
```

### Lifecycle Management (Core)

**File:** [`core.cpp`](../../../../core/src/emulator/cpu/core.cpp)

```cpp
// Initialization: Register RecordingManager in context
void Core::Initialize()
{
    _recordingManager = new RecordingManager(_context);
    _context->pRecordingManager = _recordingManager;
}

// Cleanup: Unregister and destroy
void Core::Cleanup()
{
    _context->pRecordingManager = nullptr;
    delete _recordingManager;
}
```

### Call Flow Summary

| Hook Point | File | Condition | Action |
|------------|------|-----------|--------|
| Frame end | `mainloop.cpp:OnFrameEnd()` | Recording + Screen valid | `CaptureFrame()` |
| Audio gen | `soundmanager.cpp` | Recording active | `CaptureAudio()` |
| Init | `core.cpp` | Always | Register in context |
| Cleanup | `core.cpp` | Always | Unregister, cleanup |

### Default State

| Component | Default | Notes |
|-----------|---------|-------|
| `Features::kRecording` | **OFF** | Master switch disabled |
| `_featureEnabled` | `false` | Cached feature state |
| `IsRecording()` | `false` | No active session |
| CPU overhead | **Zero** | Early exits before any work |

> **Important:** No recording occurs by default. The feature must be explicitly enabled AND a recording session started.

## Implementation Details

### Audio Capture Pipeline

```
┌──────────────┐     ┌──────────────┐     ┌──────────────┐
│  Sound       │     │  Track       │     │  Audio       │
│  Devices     │────▶│  Router      │────▶│  Encoder     │
│  (Sources)   │     │  (Mixer)     │     │  (Codec)     │
└──────────────┘     └──────────────┘     └──────────────┘
       │                    │                     │
       │                    │                     │
   Beeper              Volume/Pan            FFmpeg/libav
   AY chips            Selection             AAC/MP3/FLAC
   COVOX               Buffering             WAV/OGG/etc.
   etc.
```

**Audio routing:**
1. **Source Generation** - Each audio device generates samples
2. **Track Router** - Routes samples to configured tracks
3. **Track Processing** - Apply volume, pan, resampling
4. **Encoding** - Compress audio (or store raw)
5. **Muxing** - Interleave with video (if present)

### Video Capture Pipeline

```
┌──────────────┐     ┌──────────────┐     ┌──────────────┐
│  Screen      │     │  Color       │     │  Video       │
│  Renderer    │────▶│  Converter   │────▶│  Encoder     │
│  (RGB32)     │     │  (YUV420)    │     │  (H.264)     │
└──────────────┘     └──────────────┘     └──────────────┘
```

**Video routing:**
1. **Frame Capture** - Grab rendered framebuffer (RGB/RGBA)
2. **Color Conversion** - Convert to YUV420 (for most codecs)
3. **Scaling** - Upscale from native resolution (optional)
4. **Encoding** - Compress video frame
5. **Muxing** - Interleave with audio

### Timestamp Synchronization

**Critical requirement:** Audio and video timestamps must be based on **emulated time**, not wall-clock time.

```cpp
// In MainLoop::OnFrameEnd()
void MainLoop::OnFrameEnd()
{
    // ... existing code ...
    
    // Calculate emulated timestamp
    double emulatedTime = _context->emulatorState.frame_counter / 50.0;  // 50 Hz
    
    // Capture video frame with emulated timestamp
    if (_recordingManager->IsRecording() && _recordingManager->IsVideoEnabled())
    {
        _recordingManager->CaptureFrame(framebuffer, emulatedTime);
    }
    
    // Capture audio with emulated timestamp
    if (_recordingManager->IsRecording())
    {
        double audioTimestamp = _context->emulatorState.t_states / 3500000.0;  // 3.5 MHz
        _recordingManager->CaptureAudio(audioBuffer, sampleCount, audioTimestamp);
    }
}
```

**Why emulated time matters:**
- Turbo mode runs 10x faster (wall-clock)
- But emulates 10 seconds in 1 second (wall-clock)
- Recording must capture all 10 seconds worth of frames/audio
- Output file plays back at normal speed (10 seconds duration)

## Output Profiles (1080p / 1440p / 4K)

`RecordingManager::SetOutputProfile(id)` selects what the file's picture size is:

| Profile | Frame | Notes |
|---------|-------|-------|
| `native` (default) | the picture (region, TS-Conf / Profi geometry) times `SetScaleFactor` (1-4) | nearest-neighbor upscale in the encoder |
| `1080p` / `1440p` / `4k` | fixed 1920x1080 / 2560x1440 / 3840x2160 | the picture is scaled in `CaptureFrame` by `FrameScaler`; encoders get `scaleFactor = 1` and the fixed size |

`FrameScaler` (core/recording/src/common/framescaler.*) is the algorithm of the UI window (Nearest sampling): the
picture is FITTED into the frame with its aspect kept - as large as the frame allows (352x288 in 3840x2160: 2640x2160,
bars left and right), centered, black bars - and every output pixel takes the nearest source pixel (a picture larger
than the frame, a videowall window above 1080p, is sampled the same way). An exact whole multiple (1080p in 4K, 2x)
is the fast path of exact k x k blocks. Cost: the output buffer is reused, the bars are drawn once (only the picture
rectangle is rewritten per frame), a source row is gathered once and the output rows that map to it are a `memcpy`. A fixed frame takes H.264 / H.265 only
(`RecordingRequest::ValidateProfile`); the picture size may change mid-recording (TS-Conf windows, a resized
videowall) without leaving the file's size. `native` costs nothing extra.

**Fixed frame through ffmpeg.** The ffmpeg pipe encoder takes the SOURCE picture (`TakesSourcePicture`): the
emulation thread only queues it, and the frame is built off that thread. The encoder's writer thread fits the
picture into an NV12 frame with `FrameScaler::ScaleIntoNv12` (the same bytes as the NVENC path) and ffmpeg only tags
and encodes it (`-pix_fmt nv12`, `hwupload` for VA-API); one segment for the whole recording, at every profile.
`UNREAL_RECORDING_FFMPEG_SCALE` makes ffmpeg build the frame from the source picture instead (A/B runs): conversion,
nearest scaling or remap tables, 4:2:0 and bars, a new segment per picture size, the segments concatenated at the end.
Measured at 1080p on a Linux host with 7th Reality, CPU of the app + ffmpeg in % of a core: NVENC H.265
190 -> 116 (GL screen) and 223 -> 153 (Vulkan), ffmpeg itself 125-138 -> 21-25; software libx264 335 -> 235, libx265
878 -> 760. The writer thread spends about 3.4 ms per frame on the scaling there. At 4K (2026-11-30, NVENC H.264,
3 interleaved rounds) ffmpeg's frame building was 212-245 % (82 % of it swscale, mostly the area 4:4:4 -> 4:2:0 step);
NV12 from the writer: app + ffmpeg 276 -> 198 %, libx264 601 -> 541 %. The 4K writer thread is ~80 % of a core,
two thirds of it the kernel's FIFO write (pipe mutex, page allocation); a 1 MB pipe (`F_SETPIPE_SZ`) made both sides
slower, and a cheaper ffmpeg chain with the same bytes (area on the chroma planes alone) was slower too. On macOS the
native encoder records instead; on Windows NVENC records in process.

**NVENC in process on Linux.** When the NV12 path resolves `h264_nvenc` / `hevc_nvenc` (hardware asked, ffmpeg
sees NVENC), the segment is not ffmpeg's: the writer thread scales each picture straight into the locked input buffer
of an `NvencSession` (`platform/nvenc/`: the driver's `libnvidia-encode.so.1` and `libcuda.so.1` loaded at run time,
a CUDA context, the Windows encoder's configuration and buffer ring), and the bitstream goes into `segment-0.mp4`
through `Mp4Muxer` (`common/`, B-frames by `ctts`). No ffmpeg runs while recording; the join adds the sound and
writes the requested container as before. A session that does not open leaves the segment to ffmpeg (the
diagnostics say why); `UNREAL_RECORDING_FFMPEG_NVENC` forces ffmpeg (A/B). Measured on a Linux host (Maxwell GPU,
Xvfb, 7th Reality, 3 interleaved rounds, H.264): the writer thread at 4K 80-94 -> 29-39 % of a core, ffmpeg
82-95 -> 0 %; at 1080p writer 23-25 -> 13 %, ffmpeg 19-22 -> 0 %; no lost frames, the same picture, tags and sound.
Windows' `NvencEncoder` drives the same `NvencSession` (D3D11 device) with its own `Mp4Muxer` and Media Foundation
AAC.

Known risk: with NVENC in the emulator's process a driver crash or hang takes the emulator down with it (ffmpeg used to
absorb it); `UNREAL_RECORDING_FFMPEG_NVENC` keeps encoding in ffmpeg. The pipe to ffmpeg is not a CPU cost of its own:
the writer's p50 of 3-9 ms a frame is waiting for ffmpeg, the stdin writer uses about 4 % of a core; a `vmsplice`
prototype (4 -> 3 %) was dropped. Never take Linux Vulkan idle CPU from Xvfb (no DRI3: frames copied by the CPU);
measure under Xwayland or a real session.

**Window recording through NVENC (Linux, Windows).** The window recorder (`unreal-qt` `WindowRecorder`) reads the
transfer-nv12 frame back from the GPU; when ffmpeg would encode it with `h264_nvenc` / `hevc_nvenc` (NV12, not
4:4:4), the writer thread copies it row by row into an `NvencSession` (constant QP 18, ffmpeg's `-rc constqp -qp 18`)
instead of piping it to ffmpeg. The stream stays variable rate: each frame carries its presentation time
(`FinishFrame(pts)`), `Mp4Muxer` writes the decode times as the sorted presentation times, every sample lasting to the
next one (`stts` in runs, `ctts` for B-frames, timescale = frame rate x 1000). Sound goes to a raw file; at stop
ffmpeg copies the video and adds the sound into the requested container (`hvc1` tag for H.265 in MP4/MOV). Status
`transfer` reads `nvenc`. A session that does not open leaves the recording to ffmpeg (stderr says why);
`UNREAL_RECORDING_FFMPEG_NVENC` forces ffmpeg. NVENC caps decide B-frames and lookahead (Maxwell HEVC has no
B-frames: GTX 980 Ti). Measured at 1080p H.264 (Linux, Maxwell GPU, 3 interleaved rounds): ffmpeg 11-17 % -> 0 %,
writer per frame p50 3.4-4.4 -> 1.2-1.6 ms; the first frame comes ~0.3 s later (CUDA context). Windows (an RTX GPU):
ffmpeg 3-6 % -> 0 %. `FFmpegProbe` used to read `ffmpeg -encoders` only after exit: on Windows the pipe (~4 KB)
filled, ffmpeg blocked until the 5 s timeout and the list came back empty, so the Windows window recorder always fell
back to libx264; the probe now drains both pipes while waiting.

**Zero-copy.** An encoder that owns writable memory lends it (`EncoderBase::AcquireFrameTarget` / `SubmitFrameTarget`,
`FrameTarget`), and `FrameScaler::ScaleInto` writes the finished frame - picture and bars - straight into it, with the
caller's row stride; the 33 MB 4K frame is built once and never copied. The macOS native encoder lends a locked
`CVPixelBuffer` of the AVAssetWriter pool (B,G,R,A: the R/B swap is done once per SOURCE pixel before the pixels are
repeated, 100 thousand pixels instead of 8.3 million). The pool hands the same few buffers round, so each keeps
`FrameTarget::layoutKey` - the source size, output size and format of the frame last written into it - as a value on
its IOSurface; a buffer that already has this layout's bars gets the picture only (at 1080p the bars of a ZX frame are
a third of the bytes; content recording on Apple silicon: process CPU 44.6 % -> 38.4 %, mean of four interleaved runs),
and a buffer the pool makes anew has no key and is drawn whole; the ffmpeg pipe encoder lends a queue slot from a buffer pool
(the pool also ends the per-frame 33 MB allocation). The NVENC encoder (Windows) lends its locked NV12 input buffer
(`FrameTargetFormat::Nv12`): `FrameScaler::ScaleIntoNv12` converts the colors once per SOURCE pixel (BT.709 limited
range, chroma averaged under each 2x2 output block, byte-identical to converting the whole scaled frame) and repeats
the output pixels that map to it in the converted planes (a whole factor repeats exact k x k blocks, any other
fit gathers the nearest source column per output column; both byte-identical to scaling to RGBA and converting). Measured on an arm64 laptop at 3840x2160 (scalar, no SIMD): a 352x288
ZX frame 2-3 ms against 14.5 ms for scale + full-frame conversion + copy; 1080p 6 ms; a 4K grab 13 ms (bound by the
conversion itself, a SIMD candidate). Encoders that do not lend (GIF, DSD, custom) return
`Unsupported` and get the scaled frame through `OnVideoFrame` as before. The queue of the ffmpeg encoder is bounded by
bytes (about 512 MiB, 15 frames at 4K), and `Stop()` waits for a backlog to drain while it shrinks, so a software 4K
encoder that runs behind still finalizes its file.

`SetEncoderAcceleration(Auto | Hardware | Software)` chooses GPU or software encoding for any profile: `Auto` keeps
the usual order (native encoder, then ffmpeg's hardware encoders, then libx264 / libx265), `Software` forces ffmpeg
with libx264 / libx265, `Hardware` fails the start on a machine with no GPU encoder. All surfaces (CLI, WebAPI + OpenAPI,
MCP, Lua, Python, the Qt dialog and toolbar, the videowall) use the same names and the same checks
(`RecordingRequest::NormalizeProfile` / `ValidateProfile` / `NormalizeAcceleration`).

## Supported Output Formats

### Video+Audio Formats

| Container | Video Codecs | Audio Codecs | Multi-Track Audio |
|-----------|-------------|--------------|-------------------|
| **MP4**   | H.264, H.265, VP9 | AAC, MP3 | Limited (1-2 tracks) |
| **MKV**   | H.264, H.265, VP9, AV1 | AAC, MP3, FLAC, Vorbis, Opus | **Yes** (unlimited) |
| **AVI**   | H.264, MJPEG, FFV1 | PCM, MP3, AAC | Limited (1-2 tracks) |
| **WebM**  | VP8, VP9, AV1 | Vorbis, Opus | Yes (multiple) |

**Recommendation:** Use **MKV** for multi-track recordings (most flexible).

### Animated Image Formats (Video-Only)

| Format | Quality | File Size | Compatibility | Transparency | Best For |
|--------|---------|-----------|---------------|--------------|----------|
| **GIF**   | Low (256 colors) | Small | Universal | Yes | Web sharing, memes, forums |
| **WebP**  | Good (24-bit) | Small | Modern browsers | Yes | Better than GIF, smaller files |
| **AVIF**  | Excellent | Very Small | Chrome 85+, Firefox 93+ | Yes | High quality, smallest size |
| **APNG**  | Perfect (lossless) | Medium | Good | Yes | PNG-quality animations |

**Note:** Animated formats do not support audio. Use for short clips (5-30 seconds) and web embedding.

**Recommendations:**
- **GIF**: Maximum compatibility, simple content
- **WebP**: Modern web, better quality than GIF
- **AVIF**: Smallest file size, high quality (slow encoding)
- **APNG**: Lossless quality with transparency

### Audio-Only Formats

| Container | Audio Codecs | Multi-Track | Lossless |
|-----------|-------------|-------------|----------|
| **WAV**   | PCM (16/24/32-bit) | Yes | **Yes** |
| **FLAC**  | FLAC | No | **Yes** |
| **MP3**   | MP3 | No | No |
| **OGG**   | Vorbis, Opus | No | No |
| **M4A**   | AAC, ALAC | No | ALAC only |

**Recommendations:**
- **WAV**: Multi-track, uncompressed (large files)
- **FLAC**: Single-track, compressed lossless (best quality/size ratio)
- **MP3**: Single-track, lossy compression (small files)

## Use Cases

### Use Case 1: Standard Gameplay Recording

```cpp
// Simple video+audio recording
recordingManager->SetRecordingMode(RecordingMode::SingleTrack);
recordingManager->SelectAudioSource(AudioSourceType::MasterMix);
recordingManager->StartRecording("gameplay.mp4", "h264", "aac");
```

**Output:** Standard MP4 file with gameplay video and audio.

### Use Case 2: Music Demo Recording (Multi-Track)

```cpp
// Capture music with separate tracks for remixing
recordingManager->SetRecordingMode(RecordingMode::MultiTrack);
recordingManager->SetVideoEnabled(false);  // Audio only

// Add individual AY channels
for (int i = 0; i < 3; i++)
{
    AudioTrackConfig track;
    track.name = "AY1 Channel " + std::string(1, 'A' + i);
    track.source = AudioSourceType::AY1_ChannelA + i;
    track.codec = "flac";  // Lossless
    recordingManager->AddAudioTrack(track);
}

recordingManager->StartRecording("music.flac");
```

**Output:** FLAC file with 3 separate audio tracks (one per AY channel).

### Use Case 3: Sound Effect Extraction

```cpp
// Record specific sound device
recordingManager->SetRecordingMode(RecordingMode::AudioOnly);
recordingManager->SelectAudioSource(AudioSourceType::Beeper);
recordingManager->StartRecording("beeper_sfx.wav", "", "pcm_s16le");
```

**Output:** WAV file containing only beeper sound effects.

### Use Case 4: Complete Audio Archive

```cpp
// Record all audio devices to separate tracks
recordingManager->SetRecordingMode(RecordingMode::MultiTrack);
recordingManager->SetVideoEnabled(true);

// Add all sources
AudioSourceType sources[] = {
    AudioSourceType::Beeper,
    AudioSourceType::AY1_All,
    AudioSourceType::AY2_All,
    AudioSourceType::COVOX
};

for (auto source : sources)
{
    AudioTrackConfig track;
    track.name = GetSourceName(source);
    track.source = source;
    track.codec = "flac";
    recordingManager->AddAudioTrack(track);
}

recordingManager->StartRecording("complete.mkv");
```

**Output:** MKV file with video + 4 audio tracks (all devices).

### Use Case 5: Web Sharing (Animated GIF/WebP)

```cpp
// Record short clip for social media
recordingManager->SetRecordingMode(RecordingMode::SingleTrack);
recordingManager->SetVideoFrameRate(15.0f);     // Lower FPS = smaller file
recordingManager->SetAudioEnabled(false);       // Animated images don't support audio

// Option A: GIF (maximum compatibility)
recordingManager->StartRecording("clip.gif", "gif", "");

// Option B: WebP (better quality, smaller size)
recordingManager->StartRecording("clip.webp", "libwebp", "");

// Option C: AVIF (best quality, smallest size, slow encoding)
recordingManager->StartRecording("clip.avif", "libaom-av1", "");

// ... run for 10 seconds ...

recordingManager->StopRecording();
```

**Output:** Animated image file (GIF/WebP/AVIF) for embedding in websites, forums, or social media.

## Performance Considerations

### CPU Usage

**Recording impact:**
- Video encoding: **High** (H.264/H.265 compression)
- Audio encoding: **Low** (AAC/MP3) to **Medium** (FLAC)
- Multi-track: **Linear** (scales with track count)

**Recommendations:**
- Use turbo mode for non-real-time recording (encode faster than playback)
- Use hardware acceleration (GPU encoding) when available
- Reduce video bitrate/resolution if CPU-limited

### Memory Usage

**Buffering requirements:**
- Video frames: ~300 KB per frame (256×192×4 bytes RGB32)
- Audio samples: ~4 KB per frame (882 samples × 2 channels × 2 bytes)
- Multi-track: Linear scaling (4 KB × track count)

**Buffer strategy:**
- Ring buffer with 1-2 seconds of data (~50-100 frames)
- Encoder runs in separate thread
- Drop frames if encoder can't keep up (with warning)

### Disk I/O

**Write patterns:**
- Interleaved video/audio packets
- Sequential writes (optimal for HDD/SSD)
- Batch writes to reduce syscall overhead

**Estimates:**
- Video: ~5 Mbps = 625 KB/s
- Audio: ~192 Kbps = 24 KB/s per track
- Total: ~650 KB/s (single track) to ~800 KB/s (4 tracks)

## Future Extensions

### 1. Live Streaming
- RTMP/RTSP output
- Network streaming to Twitch/YouTube
- Low-latency encoding

### 2. Screenshot Burst Mode
- Capture multiple frames rapidly
- Export as PNG/JPEG sequence
- Useful for animations/sprites

### 3. Audio Filters
- Real-time effects (reverb, EQ, etc.)
- Noise reduction
- Volume normalization

### 4. Format Presets
- "YouTube" preset (1080p H.264 AAC)
- "Archive" preset (lossless FLAC)
- "Streaming" preset (low latency)
- "Music" preset (multi-track FLAC)

## API Summary

```cpp
// Configuration
recordingManager->SetRecordingMode(RecordingMode mode);
recordingManager->SetVideoEnabled(bool enabled);
recordingManager->SetVideoResolution(uint32_t width, uint32_t height);
recordingManager->SetVideoFrameRate(float fps);
recordingManager->SetVideoCodec(const std::string& codec);
recordingManager->SetVideoBitrate(uint32_t kbps);

// Audio track management
recordingManager->AddAudioTrack(const AudioTrackConfig& config);
recordingManager->RemoveAudioTrack(size_t index);
recordingManager->ClearAudioTracks();
recordingManager->SelectAudioSource(AudioSourceType source);  // Single-track helper

// Recording control
recordingManager->StartRecording(const std::string& filename);
recordingManager->StopRecording();
recordingManager->PauseRecording();
recordingManager->ResumeRecording();

// Status/Statistics
bool isRecording = recordingManager->IsRecording();
RecordingStats stats = recordingManager->GetStats();
```

## References

- FFmpeg documentation: https://ffmpeg.org/documentation.html
- Container format specs (MP4, MKV, AVI)
- Audio codec specs (AAC, MP3, FLAC)
- Video codec specs (H.264, H.265, VP9)

