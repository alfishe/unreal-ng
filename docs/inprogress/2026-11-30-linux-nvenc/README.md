# In-process NVENC on Linux

Status: landed on master 2026-11-30 (`c2dc6384b`, sink A); the window recorder's NVENC (section 4) landed the same day
(`9f97e8553`). Phases 1-4 done, see Results.

## Why

Content recording (`video/record`) on Linux goes through ffmpeg. Since fc4bf46b4 the encoder's writer thread builds
the NV12 frame (`FrameScaler::ScaleIntoNv12`) at every profile and ffmpeg (`h264_nvenc` / `hevc_nvenc`) only encodes.
At 4K the frame is 12 MB, 600 MB/s through a FIFO. A Linux host (Maxwell GPU), 7th Reality, 4K NVENC
H.264, per-thread CPU in % of a core:

| Part | CPU | Where |
|:--|--:|:--|
| writer thread `ffmpeg-video` | 77-85 | 1/4 `ScaleIntoNv12`, 2/3 the kernel's FIFO write (pipe mutex, page allocation, copy) |
| ffmpeg | 78-95 | read from the FIFO, demux, copy into NVENC's input, encode calls |
| app + ffmpeg total | 198-216 | idle app 58-75 under Xvfb |

A bigger pipe (`F_SETPIPE_SZ` 1 MB) made both sides slower. The transport itself is the cost: no tuning of the pipe
removes a 600 MB/s copy through the kernel and a second copy in ffmpeg.

Windows already records content in process: `NvencEncoder` (`core/recording/src/platform/windows/`) lends its locked
NV12 input buffer (`AcquireFrameTarget`), `ScaleIntoNv12` writes the frame straight into it, NVENC reads it by DMA.
ffmpeg there is 0 %; the matrix's `gl-content-h264` on a Windows host adds 6-8 % to idle.

## Goal

The same on Linux with an NVIDIA GPU: the frame is written once, into NVENC's buffer; no 12 MB pipe, no ffmpeg copy.

Expected at 4K (estimate, to be measured): writer = `ScaleIntoNv12` only (~20 % of a core; 3.4 ms at 1080p,
~13 ms at 4K on that host) and the encode calls; ffmpeg ~0-5 %. App + ffmpeg 198-216 -> ~100-130 %.
1080p gains less (the 3 MB pipe costs ~5 %; ffmpeg's read 20-25 % goes).

## Requirements

- Same file as today: H.264 / H.265, BT.709 tags, bitrate of the profile, AAC sound, every profile (native size,
  1080p, 1440p, 4K) and the picture size changing mid-recording (a fixed frame keeps its size).
- No new build dependency: the driver's `libnvidia-encode.so.1` and `libcuda.so.1` are `dlopen`ed at run time, the
  header is the vendored `nvEncodeAPI.h`. A build without NVIDIA hardware or driver is unchanged; the backend reports
  "not available" and `auto` picks ffmpeg as now.
- Selection as on Windows: `acceleration hardware|auto` + NVENC present -> native; `software` -> ffmpeg's libx264.
  Explicit `engine ffmpeg` keeps the ffmpeg path (A/B runs, VA-API, other containers).
- No change to Windows behavior; the Windows encoder and the Linux one share the session, buffer ring and output code.
- Tests: the existing `nvencencoder_test.cpp` runs on Linux where NVENC exists (skips otherwise, as on Windows);
  CI has no NVIDIA GPU, so the code path is built there and run by hand on Linux hosts with an NVIDIA GPU.

## Design

### 1. Shared NVENC core

`NvencEncoder::Impl` today mixes four things: loading the API, the D3D11 device, the session + buffer ring + output
read, and the sink (`Mp4Muxer` + Media Foundation AAC). Split:

| Part | Windows | Linux |
|:--|:--|:--|
| API load | `LoadLibrary("nvEncodeAPI64.dll")` | `dlopen("libnvidia-encode.so.1")` |
| device | D3D11 device on the NVIDIA adapter, `NV_ENC_DEVICE_TYPE_DIRECTX` | `cuInit` / `cuDeviceGet` / `cuCtxCreate` through `dlopen("libcuda.so.1")`, `NV_ENC_DEVICE_TYPE_CUDA` |
| session, presets, VUI tags, input/bitstream ring (`kMaxBuffers`, output delay), lock / unlock, `AcquireFrameTarget` | shared | shared |
| sink (container + sound) | `Mp4Muxer` + `MfAacEncoder` (unchanged) | see 2 |

Input buffers stay `nvEncCreateInputBuffer` (driver-allocated, host-visible NV12): valid for the CUDA device type
too (ffmpeg's `nvenc.c` allocates its system-memory surfaces the same way on Linux). So the zero-copy lending
(`FrameTarget`, `layoutKey`, bars drawn once per buffer) is the Windows code as is.

Files: `core/recording/src/platform/nvenc/` (`NvencSession`: API load, device, session, ring; the probe; the
vendored header), `common/mp4_muxer` (moved from `platform/windows/`); the Windows encoder (`NvencEncoder` +
Media Foundation AAC) stays in `platform/windows/`. `PlatformEncoderFactory` is unchanged: Linux has no native
encoder (no system AAC), the session serves `FFmpegPipeEncoder` (3).

### 2. Sink on Linux: container and sound

Linux has no system AAC encoder (Windows has Media Foundation, macOS AVAssetWriter). Two ways:

- **A. ffmpeg as muxer (recommended).** NVENC's bitstream (H.264 / H.265 Annex B, ~4 MB/s at 4K 35 Mbit/s
  instead of 600 MB/s) is stored as the video segment; ffmpeg joins it (`-c:v copy`) with the sound and writes any
  container (mp4, mov, mkv), with today's `+faststart` and tags, as it does for the NV12 path now (see 3). Needs
  ffmpeg installed, as content recording does today.
- **B. Fully in process.** `Mp4Muxer` (portable C++, used on Windows) for the container plus an AAC encoder in
  process. There is none on a stock Linux: linking libavcodec (a new build dependency on every platform's CI), or
  fdk-aac (not in distributions' default sets), or our own AAC-LC encoder (a large piece of work for a few % of a
  core). Only mp4 / mov.

A keeps every container and the ffmpeg feature set, costs a few % more than B, and is the smaller change.

### 3. Where it plugs in

With A the Linux NVENC is not a new `EncoderBase`: it is a stage inside `FFmpegPipeEncoder`. The NV12 path already
records one video-only segment (`segment-0.mkv`, written by an ffmpeg that encodes the FIFO's frames) and joins it
with the sound at the end (`muxSegments`: `-c:v copy`, the sound from `audio.pcm` encoded, the container of the
request). The stage replaces only the segment's writer: the writer thread scales the picture into NVENC's locked input
buffer (`ScaleIntoNv12`), submits it, and the bitstream goes into `segment-0.mp4` through `Mp4Muxer` (portable C++,
the Windows encoder's muxer, moved to `common/`). No ffmpeg runs while recording; the final join is today's.

Timestamps come from NVENC (`outputTimeStamp`), so B-frames (`frameIntervalP = 3` at high quality) keep their order
through `Mp4Muxer`'s `ctts`, as on Windows; the join copies them (`-c:v copy`).

Selection (Linux only; Windows keeps its native `NvencEncoder`): the NV12 path, the resolved encoder `h264_nvenc` /
`hevc_nvenc` (hardware asked and ffmpeg sees NVENC), the in-process session opens, and
`UNREAL_RECORDING_FFMPEG_NVENC` is unset (A/B switch: ffmpeg encodes as now). If the session does not open, the
recording goes the ffmpeg way, logged.

### 4. Window recorder

Done as a follow-up (2026-11-30): the window recorder's NV12 frames go into `NvencSession` on Linux and Windows,
variable-rate timestamps through `Mp4Muxer`, ffmpeg muxes at stop. See `recording-system.md`, "Window recording
through NVENC".

## Phases

1. Shared core extracted from `NvencEncoder` (Windows unchanged; MSVC build + Windows content recording,
   byte-compared bitstream before / after on a fixed input).
2. Linux device + probe (`dlopen` libcuda / libnvidia-encode), `nvencencoder_test.cpp` built and run on Linux.
3. The stage in `FFmpegPipeEncoder` (A), selection; live 4K / 1440p / 1080p on Linux (matrix
   cells + `prof4k`-style per-thread CPU, 3 interleaved rounds), file checks (frames, tags, sound in sync).
4. Docs: `recording-system.md`, `environment-variables.md` (`UNREAL_RECORDING_FFMPEG_NVENC`), this file
   -> DONE.

## Results (2026-11-30)

- Phase 1: `NvencSession` (`core/recording/src/platform/nvenc/`) drives both recorders; the Windows `NvencEncoder`
  keeps its Mp4Muxer + MF AAC. MSVC build with zero warnings; `NvencEncoder_Test` (H.264 / H.265, lookahead,
  no B-frames) and the hardware ffmpeg tests pass on an RTX GPU.
- Phase 2: libcuda / libnvidia-encode loaded with `dlopen`, CUDA context pushed around every NVENC call.
- Phase 3: on Linux (gcc, zero warnings) 249 recording tests pass, among them
  `FixedFrame_LinuxNvencEncodesInProcessInOrder` (B-frames + lookahead, frames decode in order, sound present).
  Live A/B, 3 interleaved rounds (`UNREAL_RECORDING_FFMPEG_NVENC=1` = old path):

  | Profile | writer thread old -> new | ffmpeg old -> new |
  |---|---|---|
  | 4K | 80-94 % -> 29-39 % | 82-95 % -> 0 % |
  | 1080p | 23-25 % -> 13 % | 19-22 % -> 0 % |

  No lost frames; files: same picture, BT.709 / sRGB tags, AAC track, durations, clean decode; H.264 High profile.
- macOS: core-tests build with zero warnings (stubs, no NVENC).
- Window recorder (section 4, follow-up): Linux 1080p H.264, 3 interleaved rounds: ffmpeg 11-17 % -> 0 %, writer
  p50 3.4-4.4 -> 1.2-1.6 ms per frame, first frame +0.3 s (CUDA context); H.265 MKV / MP4 (hvc1), no-sound MP4 checked
  with ffprobe. Windows (MSVC, zero warnings): 14 tests; live ffmpeg 3-6 % -> 0 %. Found on the way: `FFmpegProbe`
  deadlocked on the Windows pipe (`ffmpeg -encoders` > 4 KB), so the Windows window recorder never saw a hardware
  encoder; fixed (`FFmpegProbe_Test.EncoderList_ReadsTheWholeList`). Maxwell HEVC refused B-frames: caps query.

## Decisions (owner)

1. Sink: A, ffmpeg muxes (2026-11-30).
