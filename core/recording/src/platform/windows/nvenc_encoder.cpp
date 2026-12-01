// Windows headers must come BEFORE our headers to avoid UUID typedef collision
// (rpcdce.h defines UUID typedef, our uuid.h defines unreal::UUID class)
#ifdef _WIN32
#include <windows.h>
#include <objbase.h>  // CoInitializeEx, CoUninitialize
#endif

#include "nvenc_encoder.h"
#include "common/mp4_muxer.h"
#include "mf_aac_encoder.h"
#include "platform/nvenc/nvenc_session.h"
#include "emulator/video/screen.h"
#include "common/framescaler.h"

#ifdef _WIN32
#include <cstring>
#include <algorithm>
#include <mutex>
#include <string>

// ============================================================================
// Implementation
// ============================================================================

struct NvencEncoder::Impl
{
    // COM state (must be initialized before DXGI/MF)
    bool comInitialized = false;

    // The encode session (D3D11 device, buffer ring), shared with the Linux ffmpeg stage
    NvencSession session;
    Mp4Muxer muxer;

    // Audio encoder
    MfAacEncoder aacEncoder;
    bool hasAudio = false;
    std::mutex muxerMutex;

    // Encoding state
    // srcWidth/srcHeight = source framebuffer (before integer upscale)
    // width/height       = dimensions fed to NVENC (after upscale)
    uint32_t srcWidth = 0;
    uint32_t srcHeight = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t scaleFactor = 1;
    uint32_t fps = 50;

    // Initialization
    bool init(const std::string& filename, const EncoderConfig& config, std::string& error);
    void cleanup();
    void finalize();

    // Frame encoding
    bool encodeFrame(const uint8_t* rgba);

    // Audio encoding
    void encodeAudio(const int16_t* samples, size_t sampleCount, int64_t pts);
};

bool NvencEncoder::Impl::init(const std::string& filename, const EncoderConfig& config, std::string& error)
{
    // Initialize COM for DXGI/Media Foundation (required on calling thread)
    // Qt may have already initialized COM with COINIT_APARTMENTTHREADED, which returns
    // RPC_E_CHANGED_MODE (0x80010106) when we try COINIT_MULTITHREADED. This is fine -
    // COM is already initialized, just with a different threading model.
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == S_OK)
    {
        comInitialized = true;  // We initialized, so we must uninitialize
    }
    else if (hr == S_FALSE || hr == RPC_E_CHANGED_MODE)
    {
        // S_FALSE: already initialized with same mode (ref count incremented)
        // RPC_E_CHANGED_MODE: already initialized with different mode (STA vs MTA)
        // Either way, COM is ready for use - we just don't own it
        comInitialized = (hr == S_FALSE);  // Only uninit if we bumped the ref count
    }
    else
    {
        error = "Failed to initialize COM";
        return false;
    }

    // Source dimensions come from the framebuffer; the encoder dimensions
    // are scaled up by scaleFactor (nearest-neighbor) to preserve per-pixel
    // ZX color detail through 4:2:0 chroma subsampling.
    srcWidth = config.videoWidth;
    srcHeight = config.videoHeight;
    scaleFactor = config.scaleFactor > 0 ? config.scaleFactor : 1;
    width = srcWidth * scaleFactor;
    height = srcHeight * scaleFactor;
    fps = static_cast<uint32_t>(config.frameRate);

    // Encoded frames go to the muxer (the session's thread: the producer's; the sound comes from another)
    const auto toMuxer = [this](const uint8_t* data, size_t size, bool keyframe, int64_t pts) {
        std::lock_guard<std::mutex> lock(muxerMutex);
        muxer.writeVideoFrame(data, size, keyframe, pts);
    };
    if (!session.Open(width, height, config, toMuxer, error))
        return false;

    // Initialize AAC encoder
    // NOTE: this hand-rolled MF chain has no sample-rate converter, so the
    // AAC track is encoded at the INPUT (core) rate rather than the 48 kHz
    // video-container policy (encoder_config.h). Valid output either way -
    // the MF AAC encoder natively accepts 44100/48000 - but adding the
    // Audio Resampler DSP MFT is required to enforce the policy here.
    uint32_t audioSampleRate = config.audioSampleRate > 0 ? config.audioSampleRate : 44100;
    uint32_t audioChannels = config.audioChannels > 0 ? config.audioChannels : 2;
    uint32_t audioBitrate = config.audioBitrate > 0 ? config.audioBitrate * 1000 : 128000;

    hasAudio = aacEncoder.init(audioSampleRate, audioChannels, audioBitrate);

    // Open MP4 muxer
    auto codecType = session.IsHevc() ? Mp4Muxer::Codec::HEVC : Mp4Muxer::Codec::H264;
    if (!muxer.open(filename, codecType, width, height, fps))
    {
        error = "Failed to open output file";
        return false;
    }

    // Enable audio track if AAC encoder initialized
    if (hasAudio)
    {
        muxer.enableAudio(audioSampleRate, audioChannels, aacEncoder.getAudioSpecificConfig());
    }

    return true;
}

void NvencEncoder::Impl::encodeAudio(const int16_t* samples, size_t sampleCount, int64_t pts)
{
    if (!hasAudio) return;

    aacEncoder.encode(samples, sampleCount, pts,
        [this](const uint8_t* data, size_t size, int64_t audioPts) {
            std::lock_guard<std::mutex> lock(muxerMutex);
            muxer.writeAudioFrame(data, size, audioPts);
        });
}

void NvencEncoder::Impl::finalize()
{
    if (!session.IsOpen()) return;

    // EOS, the remaining video frames into the muxer (outputs come in the order submitted)
    session.Flush();

    // Flush remaining audio frames
    if (hasAudio)
    {
        aacEncoder.flush([this](const uint8_t* data, size_t size, int64_t audioPts) {
            std::lock_guard<std::mutex> lock(muxerMutex);
            muxer.writeAudioFrame(data, size, audioPts);
        });
    }

    muxer.close();
}


void NvencEncoder::Impl::cleanup()
{
    session.Close();

    // Uninitialize COM if we initialized it
    if (comInitialized)
    {
        CoUninitialize();
        comInitialized = false;
    }
}

bool NvencEncoder::Impl::encodeFrame(const uint8_t* rgba)
{
    uint8_t* bufferData = nullptr;
    uint32_t bufferPitch = 0;
    if (!session.BeginFrame(bufferData, bufferPitch))
        return false;

    // Nearest-neighbour scale x scaleFactor and BT.709 NV12 straight into the locked input buffer (Y, then the
    // interleaved UV plane below it at the same pitch). The SIMD FrameScaler path gives the bytes the former scalar
    // conversion and staging copy gave, 5-24x faster
    if (!FrameScaler::ScaleIntoNv12(rgba, srcWidth, srcHeight, bufferData, bufferPitch,
                                    bufferData + static_cast<size_t>(bufferPitch) * height, bufferPitch, width, height))
    {
        session.AbortFrame();  // an odd size has no 4:2:0 layout: the frame is dropped, never submitted half-written
        return false;
    }
    return session.FinishFrame();
}

// ============================================================================
// Public interface
// ============================================================================

NvencEncoder::NvencEncoder() : _impl(std::make_unique<Impl>()) {}
NvencEncoder::~NvencEncoder() { Stop(); }

bool NvencEncoder::Start(const std::string& filename, const EncoderConfig& config)
{
    if (_isRecording) { _lastError = "Already recording"; return false; }

    _outputFilename = filename;
    if (!_impl->init(filename, config, _lastError))
    {
        _impl->cleanup();
        return false;
    }

    _framesEncoded = 0;
    _isRecording = true;
    return true;
}

void NvencEncoder::Stop()
{
    if (!_isRecording) return;
    _isRecording = false;

    _impl->finalize();
    if (_impl->session.LostOutputs() > 0)
        _lastError = std::to_string(_impl->session.LostOutputs()) + " encoded frame(s) could not be read (nvEncLockBitstream failed)";
    _impl->cleanup();
}

void NvencEncoder::OnVideoFrame(const FramebufferDescriptor& framebuffer, double)
{
    if (_isRecording && _impl->session.IsOpen() && _impl->encodeFrame(framebuffer.memoryBuffer))
        _framesEncoded++;
}

FrameTargetResult NvencEncoder::AcquireFrameTarget(uint32_t width, uint32_t height, FrameTarget& target)
{
    if (!_isRecording || !_impl || !_impl->session.IsOpen())
        return FrameTargetResult::Dropped;

    // The input buffers are NV12 of the encoder's size (even: 4:2:0)
    if (width != _impl->width || height != _impl->height || (width & 1) || (height & 1))
        return FrameTargetResult::Unsupported;

    uint8_t* bufferData = nullptr;
    uint32_t bufferPitch = 0;
    if (!_impl->session.BeginFrame(bufferData, bufferPitch))
    {
        _lastError = "nvEncLockInputBuffer failed";
        return FrameTargetResult::Dropped;
    }

    target.format = FrameTargetFormat::Nv12;
    target.data = bufferData;
    target.stride = bufferPitch;
    target.uv = bufferData + static_cast<size_t>(bufferPitch) * height;
    target.uvStride = bufferPitch;
    target.width = width;
    target.height = height;
    target.swapRedBlue = false;
    target.handle = _impl.get();
    return FrameTargetResult::Ready;
}

void NvencEncoder::SubmitFrameTarget(FrameTarget& target, double)
{
    if (!_impl || target.handle != _impl.get())
        return;
    if (_impl->session.FinishFrame())
        _framesEncoded++;
    target = FrameTarget();
}

void NvencEncoder::ReleaseFrameTarget(FrameTarget& target)
{
    if (!_impl || target.handle != _impl.get())
        return;
    _impl->session.AbortFrame();
    target = FrameTarget();
}

void NvencEncoder::OnAudioSamples(const int16_t* samples, size_t sampleCount, double timestampSec)
{
    if (!_isRecording || !_impl) return;

    // Convert timestamp to audio samples (assuming 44100 Hz default)
    int64_t pts = static_cast<int64_t>(timestampSec * _impl->aacEncoder.getSampleRate());
    _impl->encodeAudio(samples, sampleCount, pts);
}

uint64_t NvencEncoder::GetOutputFileSize() const
{
    if (_outputFilename.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA attrs;
    if (GetFileAttributesExA(_outputFilename.c_str(), GetFileExInfoStandard, &attrs))
        return (static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
    return 0;
}

#endif // _WIN32
