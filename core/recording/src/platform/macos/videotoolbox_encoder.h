#pragma once

#ifdef __APPLE__

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "common/encoder_base.h"
#include "common/encoderconfig.h"

/// @brief macOS VideoToolbox Encoder — Native hardware-accelerated encoding
///
/// Uses AVFoundation for zero-dependency video encoding on macOS:
/// - AVAssetWriter compresses H.264/HEVC internally via VideoToolbox hardware
///   (video input carries outputSettings, so the writer owns compression —
///   raw BGRA pixel buffers go in through AVAssetWriterInputPixelBufferAdaptor)
/// - PCM s16le -> AAC conversion handled by the writer's audio input
///
/// Key advantages over FFmpegPipeEncoder:
/// - Zero external dependencies (no ffmpeg binary needed)
/// - Hardware GPU encode via VideoToolbox
/// - Native MP4/MOV muxing
/// - Always realtime for ZX-sized frames
class VideoToolboxEncoder : public EncoderBase
{
public:
    VideoToolboxEncoder();
    ~VideoToolboxEncoder() override;

    // Non-copyable
    VideoToolboxEncoder(const VideoToolboxEncoder&) = delete;
    VideoToolboxEncoder& operator=(const VideoToolboxEncoder&) = delete;

    /// region <Lifecycle>

    bool Start(const std::string& filename, const EncoderConfig& config) override;
    void Stop() override;

    /// endregion </Lifecycle>

    /// region <Frame Input>

    void OnVideoFrame(const FramebufferDescriptor& framebuffer, double timestampSec) override;
    /// Zero-copy input: the producer writes the frame straight into a locked CVPixelBuffer of the adaptor's pool
    /// (B,G,R,A) and submits it - no intermediate frame, no copy
    FrameTargetResult AcquireFrameTarget(uint32_t width, uint32_t height, FrameTarget& target) override;
    void SubmitFrameTarget(FrameTarget& target, double timestampSec) override;
    void ReleaseFrameTarget(FrameTarget& target) override;
    /// A frame already in a pixel buffer of the output size and the encoder's kind (B,G,R,A, IOSurface-backed: the
    /// GPU composed it), appended as it is: no copy. The caller keeps its reference. False: dropped (the reason in
    /// GetLastError)
    bool AppendPixelBuffer(void* pixelBuffer, double timestampSec);
    void OnAudioSamples(const int16_t* samples, size_t sampleCount, double timestampSec) override;

    /// endregion </Frame Input>

    /// region <State>

    bool IsRecording() const override { return _isRecording; }
    std::string GetType() const override { return "videotoolbox"; }
    std::string GetDisplayName() const override { return "macOS VideoToolbox (H.264/HEVC)"; }
    bool SupportsVideo() const override { return true; }
    bool SupportsAudio() const override { return true; }

    /// endregion </State>

    /// region <Statistics>

    uint64_t GetFramesEncoded() const override { return _framesEncoded; }
    uint64_t GetAudioSamplesEncoded() const override { return _audioSamplesEncoded; }
    uint64_t GetAudioChunksDropped() const { return _audioChunksDropped; }
    uint64_t GetOutputFileSize() const override;

    /// endregion </Statistics>

    /// @brief Get last error message
    std::string GetLastError() const override { return _lastError; }

private:
    /// Waits (bounded) for the writer input to take a frame; false when it is stuck or the writer failed
    bool WaitWriterReady();
    /// One chunk of sound into the writer (its input ready)
    void AppendAudio(const int16_t* samples, size_t sampleCount, double timestampSec);
    /// The sound queued while the writer held its input back, as much as it takes now
    void FlushAudio();
    /// The frame into the writer (its input ready), the timestamp checked
    bool appendFrame(void* pixelBuffer, double timestampSec);
    // Internal initialization methods (implemented in .mm)
    bool initAudioConverter(const EncoderConfig& config);
    bool initAssetWriter(const std::string& filename, const EncoderConfig& config);

    // AVFoundation state (opaque pointers, actual types in .mm)
    void* _assetWriter = nullptr;          // AVAssetWriter*
    void* _videoInput = nullptr;           // AVAssetWriterInput*
    void* _audioInput = nullptr;           // AVAssetWriterInput*
    void* _pixelBufferAdaptor = nullptr;   // AVAssetWriterInputPixelBufferAdaptor*
    void* _pixelBufferPool = nullptr;      // CVPixelBufferPoolRef: the encoder's own (not the adaptor's), +1 until Stop
    void* _audioFormatDesc = nullptr;      // CMAudioFormatDescriptionRef

    // Configuration
    uint32_t _width = 0;        // Output dimensions (source * scale)
    uint32_t _height = 0;
    uint32_t _srcWidth = 0;     // Incoming framebuffer dimensions
    uint32_t _srcHeight = 0;
    uint32_t _scale = 1;        // Integer nearest-neighbor upscale
    float _fps = 50.0f;
    bool _useHEVC = false;
    bool _useProRes = false;  ///< "prores": ProRes 4444 in a .mov
    bool _hasAudio = true;
    bool _isRecording = false;
    uint32_t _audioChannels = 2;
    uint32_t _audioSampleRate = 44100;

    // Statistics
    uint64_t _framesEncoded = 0;
    uint64_t _audioSamplesEncoded = 0;
    uint64_t _audioChunksDropped = 0;  ///< audio chunks dropped: more than kMaxQueuedAudioSec queued (a stuck writer)
    /// Sound the writer did not take yet (it holds the sound back until the picture of the same time came): handed
    /// over as soon as it takes it, never waited for on the emulation thread and never dropped
    struct QueuedAudio
    {
        std::vector<int16_t> samples;
        double timestamp = 0;
    };
    std::deque<QueuedAudio> _queuedAudio;
    size_t _queuedAudioSamples = 0;

    // State
    std::string _filename;
    std::string _lastError;
    double _baseAudioTimestamp = -1.0;
    /// The last video frame's presentation time: AVAssetWriter fails the whole
    /// file on a timestamp that does not grow, so such a frame is dropped
    double _lastVideoTimestamp = -1.0;
    uint64_t _lentLayoutKey = 0;           // The layout key the lent pixel buffer's IOSurface carried (FrameTarget)
};

#endif // __APPLE__
