# Drawing on the GPU (branch gpu-render)

The CPU drawing stays the reference and the fallback; this branch draws the frames on a GPU bit
for bit the same, behind a build option and a host setting (`EVE_GPU`, `EveSetGpuDrawing`).

## The idea

The CPU already records, for each display list, the walk of one line (`eve-render.h`
`LinePlan`): every vertex and CLEAR with its context, bitmap handle and primitive state, banded
by the lines each step can reach. While the walk is the same on every line (the handles a line
starts with are those it leaves), that walk is the whole frame's drawing. A compute shader runs
one invocation per pixel: it goes through the steps of its line's band in order and puts each
through the general path of its primitive - the same integer arithmetic as `DrawBitmap`,
`eve-raster.cpp` and `Shade` - so the picture is the CPU's bit for bit. The tag buffer stays on
the CPU (`REG_TAG` and the touch need one line).

Per step the CPU works out a head: the line centers the step can reach (its row or extent test
and the scissor's rows) and its pixels (the bitmap's columns, a shape's reach plus the
antialiasing ramp, the scissor's columns). A pixel outside a step costs two comparisons. A
bitmap step whose every texel is transparent (a layout of no width or height) is dropped when a
transparent pixel changes nothing under its context (the alpha test rejects it, or the stencil
keeps its value and the blend gives the destination back); a transparent texel of any step is
not shaded under the same condition.

Exactness notes:
- No `double` on the GPU (Apple GPUs have none). The CPU uses it only to bound the pixels a
  point, line or rectangle visits (with a margin past where the antialiasing table reaches 0);
  the shader evaluates the coverage of every pixel in the head's range instead.
- The line unit's short mantissa (`ToShort`) takes `float(value)`; the shader rounds to 24
  bits by hand (to nearest, ties to even) instead of trusting the conversion.
- `Multiply`'s division by 255: `x / 255 == (x + 1 + (x >> 8)) >> 8` for every `x` it can be.
- The transform: `((A relx + B rely) >> 4) + C == A px + ((B rely - A vx) >> 4) + C`, since
  `16 A px` is a whole number of 16ths; 64-bit integers where the CPU has them.

## In the library (`EVE_GPU`, `EveSetGpuDrawing`)

`src/eve-gpu.cpp` and `src/eve-gpu.comp`; the shader is compiled at build time (`glslc` or
`glslangValidator`) and embedded. The Vulkan loader is opened at run time (`dlopen` /
`LoadLibrary`): no link dependency, and a machine without a loader or without a Vulkan 1.1
device with 64-bit integers in shaders draws on the CPU (`EveSetGpuDrawing` returns 0 and says
why; that first look for the device is made once per process, tens of milliseconds). A
device and its compiled pipeline serve one drawing chip at a time and are kept for the next chip
when it is done: a device made and destroyed per chip (thousands of times in the tests) let a
thread of NVIDIA's Windows driver crash, about once in 30 000, so a process makes as many devices
as chips draw at once and destroys only a lost one. (One device for all chips side by side drew
black frames on Intel's Mesa driver.) Each drawing chip makes its own buffers, command buffers and
fences on its device from its first lines on: the chip itself, or the renderer's shadow with
`EveSetAsyncDrawing` (then the renderer thread drives the GPU). They are made on a thread of its
own (a device and its pipeline made: tens to hundreds of milliseconds, seconds on a busy host,
which the thread that draws would otherwise wait for in one frame); the CPU draws the
lines until they are there (that thread calls the host's `EveSetThreadStart` hook first, role "gpu",
as the renderer and the line workers do). `EveGetGpuDrawingStats` never waits for the renderer:
its counts are the renderer's as of the last operation it finished, exact once it is idle (after
a barrier).

The CPU takes over wherever the GPU cannot draw:
- The build: `EVE_GPU=AUTO` leaves the GPU drawing out when the Vulkan headers or a GLSL
  compiler are not found (`EveSetGpuDrawing` returns 0: "built without EVE_GPU"); `ON` fails
  the configuration instead.
- The machine: no loader, no device of a GPU (a CPU's Vulkan, llvmpipe or SwiftShader, is never
  taken), none with Vulkan 1.1 and 64-bit integers: `EveSetGpuDrawing` returns 0 and says why.
- The device: one that cannot be made (its pipeline, its buffers) leaves every line on the CPU;
  `EveGetGpuDrawingStats` reports why (`failure`), and the GPU is tried again only when the host
  sets `EveSetGpuDrawing` again.
- Later: a GPU call that fails, a submission that fails, a frame the GPU does not finish in 5 s
  (a hung or lost device): the CPU draws from the next lines on, every line (the lines drawn on
  the GPU are kept by neither side); the lines of the frames then on the GPU keep the pixels the
  frame buffer had until the CPU draws them, a frame or three. `failure` says which.
- Per line, as before: the line that records a walk, walks that change the handles from line to
  line, portrait frames.

The renderer thread going off and on again (a host that draws on its own thread for a while: a
capture, a replay composing another picture) leaves the renderer's GPU no line it holds for its
own, and the calling thread's device goes when the renderer comes on; a state load or a memory
restore sends RAM_G again and draws every band again (the drawing registers may change without a
write). `tests/eve-gpu_test.cpp` covers these, the frame in flight at a barrier, the device
that cannot be made and the GPU lost with frames on it (both by a test hook), the frames the CPU
draws while the device is being made, and the statistics read while the renderer is held. Its
tests make the device at the first lines (a test hook) so each knows which lines the GPU draws,
but for the one that makes it on its thread. `RandomSequencesMatchTheCpu` runs random scenes
(every primitive, bitmap formats and transforms, blending, stencil, scissor, contexts) and host
steps (RAM_G writes, a frame stopped inside it, the renderer and the GPU drawing off and on, a GPU
lost, a state saved and loaded back, REG_SWIZZLE / REG_CSPREAD, pauses that let a device arrive
mid-sequence) on a CPU chip and a GPU chip, the pictures compared after every step: 4 sequences
by default, `EVE_GPU_RANDOM_SEEDS` (from `EVE_GPU_RANDOM_FIRST_SEED`) for more.

What goes to the GPU: in `DrawLinesTo`, the lines from the current one to the last line due
when every one of them replays the recorded walk with equal start and end handles
(`LinesIndependent`, the condition of the line workers), in a landscape orientation. The CPU
does what drawing them does besides the pixels, as for a frame left undrawn: the handles become
the walk's, the lines of REG_TAG and REG_TOUCH_TAG run into the line buffers for their tags; the
line costs of these lines read valid = 0, the frame metrics too (the host's draw statistics
still count the frame). Every other line - the line that records a walk, walks that change the
handles from line to line, portrait frames - is drawn on the CPU as before.

The frame's command buffer:
- A catch-up's lines are queued with the inputs as they are at the catch-up: the walk (packed
  again when it was recorded again) and the RAM_G pages the walk reads that were written since
  they were sent, copied from a staging area. Pages the walk does not read wait until a walk
  does: a game that writes a buffer between every two catch-ups sends nothing for it. The copies
  are recorded together just before the dispatch that reads them, a command per buffer (the
  run's line tables with them): a frame is about 6 commands, not 76 (R-Type, a command or three
  a catch-up before).
- The GPU holds the chip's memory (RAM_G, the ROM) in slots of a 4 KB page, with as many spare
  slots as RAM_G has pages. Each catch-up's lines read it through a page table of their own (a
  slot per page; per screen line the table it was queued with). A page sent while lines queued
  before are still to be drawn goes to a free slot and the next lines get a new table, so the
  lines before still read the page as it was at their catch-up. Slots no page is in are free again
  after each submission; out of slots, the command buffer is drawn first.
- So the lines of a frame are one dispatch while the walk and the frame's geometry stay (a walk
  recorded again starts the next one); lines between the queued ones have no table and are not
  drawn.
- A band of 16 lines changes when its steps differ from the last walk's (heads, steps and
  contexts compared), when a page its steps read is sent, or when a drawing register changes; a
  line already drawn with its band as it is now is not drawn again (the GPU's counterpart of
  the kept lines). A still frame queues nothing.
- At the frame end (the frame's metrics are folded) the command buffer is submitted, not waited
  for. Three command buffers take turns, each with its own staging area and its own part of the
  read-back buffers, so the next two frames are recorded while the GPU draws this one (the round
  trip to the GPU is longer than a frame's emulation, see Speed); a command buffer waits for the
  one before on the GPU (a barrier at its start), so slots, tables and the walk are overwritten
  only after the frame before has read them. A frame's lines are read back when the host asks for
  the frame (`EveDrawingBarrier`, `EveFramesBarrier`; the renderer before `onFrame`;
  `EveDrawingBarrier` inside a frame also submits the lines drawn so far), when its
  command buffer is to be recorded again (the third frame after it), or when the
  frame buffer changes (`EveSetOutput`), the setting goes off, or the drawing moves between the
  caller's thread and the renderer. The shader writes every pixel into its command buffer's part
  and marks the lines with a pixel that differs from its last picture; only those lines are read
  back (REG_SWIZZLE, REG_CSPREAD and the mirror as they were for the line).
- The host's lines are the GPU's picture only while the output is the same: a line the CPU put
  out, a new buffer or size, or other output registers than it was last queued with (REG_SWIZZLE,
  REG_CSPREAD, the mirror: the GPU's pixels may not change, the frame buffer's do) has the line
  read back at its next dispatch. A line the CPU puts out while the line is still on the GPU (the
  next frame's lines) is not read back over.
- `tests/eve-gpu_test.cpp` runs a CPU and a GPU chip on the same bus through these cases: the
  output registers changed over a still picture, a portrait frame (the CPU's) while the frame
  before is still on the GPU, frames one after the other with no barrier between them, the frame
  in flight shown at a barrier inside it, on the calling thread and on the renderer.

A frame's lines drawn on the GPU reach the frame buffer when the host asks for the frame, not as
the scan passes them; the frame handed to the host is the same. A host without the renderer that
reads whole frames calls `EveDrawingBarrier` first (`eve-replay` does before each picture check);
a host that shows a frame stopped inside it (a stopped machine, a replay that composes a moment's
picture) calls it too, with the renderer or without: the lines drawn so far would otherwise go to
the GPU only at the frame end.

### Checks

- `EveGolden_Test.OracleCasesOnTheGpu`: every golden case on the CPU and with the GPU on, every
  frame and memory dump equal byte for byte (67 of the 129 cases draw lines on the GPU).
- The six replays with `eve-replay --gpu`, drawn on the calling thread and with `--async`:
  every picture of every frame equals the capture's (2026-12-24, Apple M1 Ultra).

### Speed

Apple M1 Ultra (MoltenVK), the machine loaded by other work (load about 55-60), whole play
captures without picture hashing, drawn on the calling thread, the runs side by side
(2026-12-24). Wall time, and in brackets the process's CPU time (all its threads, MoltenVK's
included). "Waiting at the frame end": the GPU's frame submitted and waited for at its end (the
commit before this one); "two command buffers": read back when needed, as now.

| Capture | CPU | GPU, waiting at the frame end | GPU, two command buffers |
|---|---|---|---|
| R-Type play | 23.9 s (13.3 s) | 36.5 s (8.8 s) | 28.4 s (8.4 s) |
| Zuma play | 26.0 s (14.0 s) | 33.8 s (8.5 s) | 20.5 s (7.9 s) |
| HoMM2 play | 12.1 s (8.4 s) | 19.9 s (6.2 s) | 11.6 s (5.8 s) |

Waiting for the GPU a frame, before / now: R-Type 1.18 / 0.63 ms, Zuma 1.45 / 0.54 ms, HoMM2
0.51 / 0.14 ms. The GPU draws a frame and hands it over (MoltenVK's submission included) in
about as long as the emulation of a frame takes at this speed, so some wait stays: the host is
ahead of the GPU. Per frame on the GPU: R-Type 312 lines drawn, 15.7 pages sent; Zuma 436 lines,
5.5 pages; HoMM2 46 lines, 0.3 pages; at most one dispatch a frame. The process's CPU time is
35-45 % below the CPU's drawing; wall time is below it on Zuma and HoMM2, and R-Type's is still
longer (its GPU frame is the dearest).

Three command buffers and the copies recorded together (2026-12-25): the same captures, one run
at a time, CPU / the commit before / now alternately, six rounds (the machine's load average
45-115 over them, so the medians):

| Capture | CPU | GPU, two command buffers | GPU, three |
|---|---|---|---|
| R-Type play | 21.2 s (13.1 s) | 20.6 s (8.7 s) | 12.0 s (7.2 s) |
| Zuma play | 22.4 s (13.9 s) | 14.4 s (8.4 s) | 8.4 s (6.3 s) |
| HoMM2 play | 11.2 s (8.2 s) | 9.8 s (5.9 s) | 9.9 s (5.5 s) |

Waiting a frame, two / three: R-Type 0.40 / 0.20 ms, Zuma 0.30 / 0.17 ms, HoMM2 0.10 / 0.08 ms.
All three are now faster on the GPU than on the CPU, R-Type by 43 %.

Earlier steps: before the page tables, runs split where a page that queued lines read was
written: R-Type's frame was 8.6 dispatches on average (212298 over the play capture, now
18514). With the renderer thread (`--async`, before this step) the GPU was faster on all three
(R-Type 39.8 s against 46.6 s, Zuma 34.0 / 39.8 s, HoMM2 30.1 / 32.8 s); the renderer still
waits for the frame before `onFrame`.

### Where R-Type's GPU frame goes (2026-12-25)

R-Type's first 6000 play frames (280 lines a frame on the GPU, one dispatch, 15 pages sent),
measured with timestamps in the command buffer (mapped to the host's clock with
`VK_EXT_calibrated_timestamps`) and MoltenVK's own counters (`MVK_CONFIG_PERFORMANCE_TRACKING`,
`MVK_CONFIG_ACTIVITY_PERFORMANCE_LOGGING_STYLE=2`); the measuring code is not in the library.
The Mac was loaded by other work (load average 50-110) and its GPU about 22 % busy with other
processes; the Linux build host's CPU was loaded too (load average 95-140 on 88 threads), its
card idle.

| A frame | M1 Ultra (MoltenVK) | RTX 5060 Ti (Linux, NVIDIA 580) |
|---|---|---|
| The GPU's work | 0.30-0.41 ms: copies 0.08-0.13, the dispatch 0.22-0.29 | 0.30 ms: copies 0.03, the dispatch 0.27 |
| The dispatch with no steps (pixels written and compared only) | 0.10-0.12 ms | - |
| `vkQueueSubmit` on the calling thread | 0.1-0.4 ms (MoltenVK encodes the Metal command buffer) | 0.02 ms |
| The submission to the GPU's start | 0.3-0.9 ms | - |
| The GPU's end to the waiter awake (the fence) | 0.3-1.0 ms | - |
| MoltenVK: commit to completion | 0.9-1.5 ms | - |
| Waiting a frame, no picture read (`--no-hash`) | 0.2-0.6 ms | 0.02-0.04 ms |
| Waiting a frame, every frame read | 1.1-1.5 ms | 0.24-0.54 ms |

So on the Mac the GPU's own work is a third of the round trip or less: the rest is Metal's
scheduling (the GPU is shared) and the wake-up after the end, both longer on a loaded machine;
the steps themselves are 0.15 ms of it. On the RTX the round trip is the GPU's work and little
else. R-Type, the 6000 frames, alternately three times (wall s; the medians):

| Linux build host | CPU | GPU (the commit before) | GPU (now) |
|---|---|---|---|
| No picture read | 11.3 | 4.9 | 4.5 |
| Every frame read (hashed) | 17.5 | 12.2 | 12.6 |

What was tried:
- The copies recorded together before the dispatch (76 commands a frame down to 6): MoltenVK's
  encoding 10-15 % cheaper (0.162 / 0.109 -> 0.146 / 0.094 ms, two runs each); the encoding is
  mostly a cost per command buffer. Kept.
- Three command buffers instead of two: the Mac, R-Type's 6000 frames without picture reads, five
  runs each alternately: 6.9 -> 4.7 s (the medians; every pair faster), waiting 0.59 -> 0.33 ms a
  frame. The RTX: the same time, waiting 0.08-0.10 -> 0.02-0.04 ms. Kept (a line's state holds
  three).
- Polling an event set at the command buffer's end (`vkGetEventStatus`, MoltenVK's
  `MTLSharedEvent`) instead of waiting on the fence: the frame read back sooner, but on the loaded
  Mac the runs got slower (with every frame read 23-30 s against 14-21 s); not taken.
- Dropping the steps that reach no line of their band: 8 % of R-Type's band entries (its walk: 67
  steps, all drawing), Zuma 27 %, HoMM2 14 %; not done.

## The prototype (commits 0e2a7ac, c66fa0a; its bench is gone)

`eve-gpu-bench <scene>...` loaded a frozen scene (`eve-replay --scene`), drew it on the CPU
(every line, nothing kept), packed the recorded walk, uploaded RAM_G and the ROM, dispatched the
shader over the frame and compared; on macOS through MoltenVK. The library's code grew out of it.

Results (1024 x 768, 2026-12-24):

| Scene | CPU, every line (thread CPU) | M1 Ultra, dispatch | RTX 5060 Ti, dispatch | Picture |
|---|---|---|---|---|
| Zuma play 14000 | 1.7-2.1 ms | 0.63-0.72 ms | 0.63 ms | identical |
| Zuma play 9000 | 1.1 ms | 0.50 ms | 0.59 ms | identical |
| R-Type play 6000 | 1.5-1.6 ms | 0.63 ms | 0.72 ms | identical |
| HoMM2 play 8000 | 0.58 ms | 0.28 ms | 0.55 ms | identical |

(The Mac was loaded by a test run; the RTX ran its buffers in host memory and shared the card.)
The first shader, a direct port, took 2.5-19 ms: 64-bit divisions per pixel (emulated on both
GPUs), the division by 255 and the empty-layout bitmaps of R-Type (142 of its 144 steps)
covering most of the screen.

What the dispatch does not show: the CPU with kept lines draws a game's average frame in less
than a full redraw (Zuma about 0.7 ms of drawing per frame over the whole play capture), and the
GPU frame adds the upload of what changed, the wait and the read-back. The first prototype
copied all of RAM_G and read the whole frame back every frame: 1.7-8 ms of wall time per frame.

### Sending and reading only what changed

A frame now sends the walk only when it was recorded again (`LinePlan::record`), and of RAM_G
only the 4 KB pages written since the last frame (`ramGPageChanges` against the write count of
the last upload). The shader keeps its last picture in the GPU's memory, puts out only the
pixels that differ from it and marks their lines; the host reads back only the marked lines.
`--touch BYTES` writes that many bytes of the scene's largest bitmap through the bus every frame
(an animation) and times the CPU with its lines kept on the same writes (its drawing only).

M1 Ultra, 100 frames, the Mac loaded by other work (2026-12-24):

| Scene | Changed a frame | CPU every line | CPU lines kept | GPU dispatch | Frame wall | of it CPU | Pages / lines a frame |
|---|---|---|---|---|---|---|---|
| Zuma 14000 | nothing | 1.74 ms | - | 0.70 ms | 1.35 ms | 0.14 ms | 0 / 0 |
| Zuma 14000 | 4 KB | 1.72 ms | 0.34 ms | 0.75 ms | 1.60 ms | 0.16 ms | 1.7 / 36 |
| Zuma 14000 | 64 KB | 1.71 ms | 1.21 ms | 0.72 ms | 1.55 ms | 0.19 ms | 17 / 424 |
| R-Type 6000 | nothing | 1.41 ms | - | 0.66 ms | 1.30 ms | 0.13 ms | 0 / 0 |
| R-Type 6000 | 4 KB | 1.40 ms | 1.47 ms | 0.67 ms | 1.32 ms | 0.13 ms | 2 / 33 |
| R-Type 6000 | 64 KB | 1.40 ms | 1.44 ms | 0.65 ms | 1.45 ms | 0.18 ms | 17 / 393 |
| HoMM2 8000 | nothing | 0.60 ms | - | 0.32 ms | 0.95 ms | 0.13 ms | 0 / 0 |
| HoMM2 8000 | 4 KB | 0.57 ms | 0.11 ms | 0.32 ms | 0.96 ms | 0.12 ms | 2 / 19 |
| HoMM2 8000 | 64 KB | 0.59 ms | 0.20 ms | 0.29 ms | 1.00 ms | 0.13 ms | 17 / 170 |

(Lines a frame: the first frame reads all 768, counted in the average of the still scenes'
7.7.) Every picture identical to the CPU's. The upload and the read-back are now 0.002-0.1 ms;
what is left of the wall time is the submission and the wait for the fence, about twice the
dispatch, and of the calling thread's time 0.12-0.19 ms a frame (the submission, MoltenVK's
wait). R-Type's largest bitmap covers the screen, so any change draws every line again and
keeping lines does not help the CPU there; the GPU frame costs the calling thread a tenth of
the CPU's drawing. Zuma and HoMM2 with small changes keep most lines, and the CPU is cheaper
than the GPU's wall time but not than its 0.12-0.16 ms of calling-thread time.

So the GPU's cost to the emulation is the calling thread's share (about 0.15 ms a frame here),
as long as the wait is not on its path: submitted at the frame end and read back by the
renderer thread (or the frame after), the dispatch overlaps the next frame's emulation.

## Next

1. The Mac's round trip (above): a host that reads every frame waits for it on the thread that
   reads. The renderer thread (`EveSetAsyncDrawing`) takes it off the emulation's thread; a host
   in turbo could take its frames one frame late. Lower down: Metal without MoltenVK (its
   submission and completion), a large step.
2. A Windows build with the Vulkan SDK; Zuma's and HoMM2's numbers on the RTX.
3. The line costs of the lines drawn on the GPU (their spans are known without drawing them).
4. Portrait orientations, walks that change the handles from line to line.
5. Hosts: unreal-ng behind a setting (with its renderer thread), and showing the GPU's picture
   without reading it back where it draws with the same API.
