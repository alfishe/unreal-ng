// eve-emu - drawing on the GPU (EveSetGpuDrawing, eve-gpu.cpp and eve-gpu.comp).
//
// While every line of a catch-up replays one recorded walk whose start and end handles are equal (eve-dl.cpp
// LinesIndependent), the lines are drawn by a Vulkan compute shader instead: the walk, the RAM_G pages written since
// the last upload and a dispatch over the lines go into the frame's command buffer as they are at the catch-up, so
// each run of lines sees the inputs the CPU would have drawn it with. The command buffer is submitted at the frame end
// without waiting; the lines whose pixels changed are read back into the frame buffer when the frame buffer is next
// needed (the CPU puts a line out, the next lines are queued, the host waits for the frame) or at once. The
// CPU keeps everything else a line does: the handles, REG_TAG and the touch's tag (their lines are run into the line
// buffers, as for a frame left undrawn); the line costs of these lines are not measured.
#pragma once

#include "eve-internal.h"

namespace EveLib
{

// This build has the GPU drawing and this machine a device for it (probed once); `device`: its name, or why not
const char* GpuProbe(bool& available);
// Screen lines [first, last) of a landscape frame, `width` pixels each, queued for the GPU with the inputs as they are
// now (the chip's recorded walk holds for every one of them). false: not taken (the device still being made - the
// first call starts that -, a failure) - the CPU draws them
bool GpuQueueLines(EveChip& chip, uint32_t first, uint32_t last, uint32_t width);
// The CPU put a line out (UINT32_MAX: every line): the frame buffer no longer holds the GPU's picture of it
void GpuLineFromCpu(EveChip& chip, uint32_t screenLine);
// The lines queued, drawn and their changed pixels in the frame buffer they were queued for (the output changing, the
// drawing changing threads)
void GpuFlush(EveChip& chip);
// The lines queued go to the GPU, without waiting for it (the frame end)
void GpuSubmit(EveChip& chip);
// The lines submitted, waited for and their changed pixels in the frame buffer: before the frame buffer is written or
// read (the CPU puts a line out, a host barrier)
void GpuComplete(EveChip& chip);
// RAM_G as a whole is new (a reset, a state load): the GPU takes all of it again
void GpuInvalidate(EveChip& chip);
// The chip's GPU drawing statistics added to `out` (the device name set when it has one, the failure when it failed)
void GpuAddStats(const EveChip& chip, EveGpuDrawingStats& out);
// Statistics kept earlier (GpuAddStats into a cleared one) added to `out` the same way
void GpuMergeStats(const EveGpuDrawingStats& from, EveGpuDrawingStats& out);
// Tests: the next device made fails to start (`open`), or the frames now on the chip's GPU are lost (their waits fail)
void GpuFailForTest(EveChip& chip, bool open);
// Tests: devices made by the thread that draws at its first lines, not on a thread of their own (`inlineOpen`), so a
// test knows which lines the GPU draws; for the whole process until set back
void GpuOpenInlineForTest(bool inlineOpen);
// Tests: the Vulkan devices the process has made so far (one per drawing chip at a time, kept for the next), and those
// kept now for the next chips
uint64_t GpuDevicesMadeForTest();
size_t GpuIdleDevicesForTest();

} // namespace EveLib
