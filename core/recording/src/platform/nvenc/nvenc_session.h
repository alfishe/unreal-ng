#pragma once

#include "common/encoderconfig.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

/// One NVENC encode session, shared by the Windows native recorder (NvencEncoder) and the Linux ffmpeg encoder's
/// in-process stage (FFmpegPipeEncoder). It loads the driver's API at run time (nvEncodeAPI64.dll /
/// libnvidia-encode.so.1), opens the session on a device (D3D11 on Windows, a CUDA context through libcuda.so.1 on
/// Linux), configures it for pixel art (no temporal filter, BT.709 / sRGB tags), and keeps the ring of NV12 input and
/// bitstream buffers. The caller writes each frame straight into the locked input buffer (BeginFrame ->
/// FrameScaler::ScaleIntoNv12 -> FinishFrame); finished frames come out through the sink, in decode order, with their
/// presentation time in 1/1000 of a frame (frame n = n * 1000).
///
/// Not thread-safe: one thread drives a session (Open, frames, Flush, Close).
class NvencSession
{
public:
    /// An encoded frame: Annex B bytes, a keyframe flag (IDR / I), the presentation time (frame index * 1000)
    using Sink = std::function<void(const uint8_t* data, size_t size, bool keyframe, int64_t pts)>;

    NvencSession();
    ~NvencSession();
    NvencSession(const NvencSession&) = delete;
    NvencSession& operator=(const NvencSession&) = delete;

    /// Opens the session for width x height NV12 frames (even sizes). Codec (h264 / h265), frame rate, quality preset
    /// and bitrate come from the config. False with error set when the driver, the device or the session is missing
    bool Open(uint32_t width, uint32_t height, const EncoderConfig& config, Sink sink, std::string& error);
    /// Sends EOS and hands every frame still in the encoder to the sink
    void Flush();
    /// Destroys the buffers, the session and the device (no flush), unloads the API
    void Close();

    bool IsOpen() const;
    uint32_t Width() const;
    uint32_t Height() const;
    bool IsHevc() const;
    /// Outputs whose bitstream could not be locked (the frame is lost): never expected
    uint64_t LostOutputs() const;

    /// Locks the next input buffer: Y at data (pitch bytes a row), the interleaved UV plane at data + pitch * height.
    /// False when the ring is full or the lock failed (drop the frame)
    bool BeginFrame(uint8_t*& data, uint32_t& pitch);
    /// Unlocks the buffer BeginFrame locked without encoding it
    void AbortFrame();
    /// Unlocks and encodes the buffer BeginFrame locked; finished outputs go to the sink. The frame's presentation time
    /// is its index * 1000 (consecutive frames)
    bool FinishFrame();
    /// FinishFrame at presentation time @p pts (1/1000 of a frame, growing): a stream that leaves out pictures that did
    /// not change (the window recorder) keeps its gaps
    bool FinishFrame(int64_t pts);

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
