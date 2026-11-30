#ifdef __APPLE__

#include "videotoolbox_encoder.h"
#include "emulator/video/screen.h"
#include "common/framescaler.h"

#include <IOSurface/IOSurfaceRef.h>

// macOS framework imports (Objective-C++)
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <AudioToolbox/AudioToolbox.h>

#include <sys/stat.h>
#include <cstring>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSSE3__)
#include <tmmintrin.h>
#endif

// ============================================================================
// Helper: convert string to NSString
// ============================================================================

static NSString* toNSString(const std::string& s)
{
    return [NSString stringWithUTF8String:s.c_str()];
}

// The layout key of a lent frame (FrameTarget::layoutKey) lives on the pixel buffer's IOSurface: it stays with the
// surface while the pool hands it round, and a surface the pool makes anew has none, so its bars are drawn
static const CFStringRef kLayoutKeyName = CFSTR("unreal.layoutKey");

static uint64_t ReadLayoutKey(CVPixelBufferRef pixelBuffer)
{
    IOSurfaceRef surface = CVPixelBufferGetIOSurface(pixelBuffer);
    if (!surface)
        return 0;
    uint64_t key = 0;
    CFTypeRef value = IOSurfaceCopyValue(surface, kLayoutKeyName);
    if (value)
    {
        if (CFGetTypeID(value) == CFNumberGetTypeID())
        {
            int64_t number = 0;
            if (CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberSInt64Type, &number))
                key = static_cast<uint64_t>(number);
        }
        CFRelease(value);
    }
    return key;
}

static void WriteLayoutKey(CVPixelBufferRef pixelBuffer, uint64_t key)
{
    IOSurfaceRef surface = CVPixelBufferGetIOSurface(pixelBuffer);
    if (!surface)
        return;
    const int64_t number = static_cast<int64_t>(key);
    CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &number);
    if (value)
    {
        IOSurfaceSetValue(surface, kLayoutKeyName, value);
        CFRelease(value);
    }
}

// ============================================================================
// Constructor / Destructor
// ============================================================================

VideoToolboxEncoder::VideoToolboxEncoder()
{
}

VideoToolboxEncoder::~VideoToolboxEncoder()
{
    Stop();
}

// ============================================================================
// Start
// ============================================================================

bool VideoToolboxEncoder::Start(const std::string& filename, const EncoderConfig& config)
{
    if (_isRecording)
    {
        _lastError = "Already recording";
        return false;
    }

    _filename = filename;
    _srcWidth = config.videoWidth;
    _srcHeight = config.videoHeight;
    _scale = config.scaleFactor < 1 ? 1 : (config.scaleFactor > 4 ? 4 : config.scaleFactor);
    _width = _srcWidth * _scale;
    _height = _srcHeight * _scale;
    _fps = config.frameRate;
    _hasAudio = (config.audioChannels > 0);

    // Determine codec
    std::string codec = config.videoCodec;
    std::transform(codec.begin(), codec.end(), codec.begin(), ::tolower);
    _useHEVC = (codec == "h265" || codec == "h.265" || codec == "hevc");
    _useProRes = (codec == "prores" || codec == "prores4444");

    // Validate dimensions
    if (_width == 0 || _height == 0)
    {
        _lastError = "Invalid video dimensions";
        return false;
    }

    // Initialize components
    if (!initAssetWriter(filename, config))
    {
        Stop();
        return false;
    }

    if (_hasAudio && !initAudioConverter(config))
    {
        Stop();
        return false;
    }

    _isRecording = true;
    _framesEncoded = 0;
    _lastVideoTimestamp = -1.0;
    _audioSamplesEncoded = 0;
    _baseAudioTimestamp = -1.0;
    _audioChunksDropped = 0;

    return true;
}

// ============================================================================
// initAssetWriter
// ============================================================================

bool VideoToolboxEncoder::initAssetWriter(const std::string& filename, const EncoderConfig& config)
{
    @autoreleasepool
    {
        // Ensure the output directory exists
        size_t lastSlash = filename.rfind('/');
        if (lastSlash != std::string::npos && lastSlash > 0)
        {
            std::string dir = filename.substr(0, lastSlash);
            mkdir(dir.c_str(), 0755); // Create if needed, ignore if exists
        }

        // Pre-flight: verify the path is writable by creating and removing a test file
        {
            FILE* test = fopen(filename.c_str(), "wb");
            if (!test)
            {
                _lastError = "Cannot write to output path '" + filename + "' (errno: "
                    + std::string(strerror(errno)) + ")";
                return false;
            }
            fclose(test);
            unlink(filename.c_str());
        }

        NSURL* outputURL = [NSURL fileURLWithPath:toNSString(filename)];

        // Remove existing file (AVAssetWriter refuses to overwrite)
        [[NSFileManager defaultManager] removeItemAtURL:outputURL error:nil];

        // Determine file type from extension
        AVFileType fileType = AVFileTypeMPEG4;
        std::string ext;
        size_t dotPos = filename.rfind('.');
        if (dotPos != std::string::npos)
        {
            ext = filename.substr(dotPos + 1);
        }

        if (ext == "mov")
            fileType = AVFileTypeQuickTimeMovie;
        else if (ext == "m4v")
            fileType = AVFileTypeAppleM4V;
        else
            fileType = AVFileTypeMPEG4;

        // Check HEVC availability
        if (_useHEVC)
        {
            if (@available(macOS 10.13, *))
            {
                // HEVC is available
            }
            else
            {
                _lastError = "HEVC encoding requires macOS 10.13 or later";
                return false;
            }
        }

        NSError* error = nil;
        AVAssetWriter* writer = [[AVAssetWriter alloc] initWithURL:outputURL
                                                           fileType:fileType
                                                              error:&error];

        if (!writer)
        {
            _lastError = "AVAssetWriter init returned nil";
            if (error)
                _lastError += ": " + std::string([[error localizedDescription] UTF8String])
                    + " [code " + std::to_string(error.code) + "]";
            return false;
        }

        // Video input with outputSettings: AVAssetWriter owns compression and
        // uses VideoToolbox hardware internally. We feed it raw BGRA pixel
        // buffers through the pixel buffer adaptor.
        uint32_t bitrate = config.videoBitrate > 0 ? config.videoBitrate * 1000 : 0;
        if (bitrate == 0)
        {
            // Derive from quality preset (0-10) scaled to frame area,
            // referenced to ~5 Mbps for a 352x288@50 ZX frame at preset 5
            double area = static_cast<double>(_width) * _height;
            double scale = area / (352.0 * 288.0);
            double presetFactor = 0.4 + 0.12 * config.qualityPreset;  // 0.4x .. 1.6x
            bitrate = static_cast<uint32_t>(5000000.0 * scale * presetFactor);
        }

        NSDictionary* compressionProps = @{
            AVVideoAverageBitRateKey: @(bitrate),
            AVVideoMaxKeyFrameIntervalKey: @(static_cast<int>(_fps * 2)),
            AVVideoAllowFrameReorderingKey: @NO  // No B-frames: low latency, simple PTS
        };

        // Explicit tagging - untagged output leaves players guessing the color matrix (pale / shifted colors).
        // BT.709 matrix and primaries; the sRGB transfer, as the picture is an sRGB one: a BT.709 transfer tag makes
        // macOS (QuickTime, Safari, previews) show it lighter, mid-greys up to 11 levels
        // (tools/verification/recording/colors.py)
        NSDictionary* colorProps = @{
            AVVideoColorPrimariesKey: AVVideoColorPrimaries_ITU_R_709_2,
            AVVideoTransferFunctionKey: (__bridge NSString*)kCVImageBufferTransferFunction_sRGB,
            AVVideoYCbCrMatrixKey: AVVideoYCbCrMatrix_ITU_R_709_2
        };

        // ProRes 4444 (the Mac's ProRes engine, full 4:4:4 colour) takes no rate or key frame settings
        NSDictionary* videoSettings = _useProRes ? @{
            AVVideoCodecKey: AVVideoCodecTypeAppleProRes4444,
            AVVideoWidthKey: @(_width),
            AVVideoHeightKey: @(_height),
            AVVideoColorPropertiesKey: colorProps
        } : @{
            AVVideoCodecKey: _useHEVC ? AVVideoCodecTypeHEVC : AVVideoCodecTypeH264,
            AVVideoWidthKey: @(_width),
            AVVideoHeightKey: @(_height),
            AVVideoCompressionPropertiesKey: compressionProps,
            AVVideoColorPropertiesKey: colorProps
        };

        AVAssetWriterInput* videoInput = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo
                                                                              outputSettings:videoSettings];
        if (!videoInput)
        {
            _lastError = std::string("Video codec ") + (_useHEVC ? "HEVC" : "H.264")
                + " is not supported by AVAssetWriter for this configuration";
            [writer release];
            return false;
        }

        videoInput.expectsMediaDataInRealTime = YES;

        if (![writer canAddInput:videoInput])
        {
            _lastError = "Cannot add video input to AVAssetWriter (codec "
                + std::string(_useHEVC ? "HEVC" : "H.264") + " may not be supported for "
                + ext + " container)";
            [writer release];
            return false;
        }
        [writer addInput:videoInput];

        // Pixel buffer adaptor provides a CVPixelBuffer pool matching the input
        NSDictionary* pixelBufferAttributes = @{
            (NSString*)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
            (NSString*)kCVPixelBufferWidthKey: @(_width),
            (NSString*)kCVPixelBufferHeightKey: @(_height)
        };

        AVAssetWriterInputPixelBufferAdaptor* adaptor =
            [AVAssetWriterInputPixelBufferAdaptor
                assetWriterInputPixelBufferAdaptorWithAssetWriterInput:videoInput
                                                sourcePixelBufferAttributes:pixelBufferAttributes];

        // Audio input
        if (_hasAudio)
        {
            // Output audio rate policy (encoder_config.h): video containers
            // always carry 48 kHz unless explicitly overridden. The INPUT
            // stays at the core's native rate (the CMAudioFormatDescription
            // built in initAudioConverter); when they differ AVAssetWriter
            // converts through Apple's AudioConverter (mastering-grade SRC).
            uint32_t sampleRate = config.audioOutputSampleRate > 0 ? config.audioOutputSampleRate : 48000;
            uint32_t channels = config.audioChannels > 0 ? config.audioChannels : 2;
            uint32_t audioBitrate = config.audioBitrate > 0 ? config.audioBitrate * 1000 : 192000;

            AudioChannelLayout channelLayout = {};
            channelLayout.mChannelLayoutTag = (channels == 2) ? kAudioChannelLayoutTag_Stereo : kAudioChannelLayoutTag_Mono;

            NSData* channelLayoutData = [NSData dataWithBytes:&channelLayout length:sizeof(AudioChannelLayout)];

            NSDictionary* audioSettings = @{
                AVFormatIDKey: @(kAudioFormatMPEG4AAC),
                AVSampleRateKey: @(sampleRate),
                AVNumberOfChannelsKey: @(channels),
                AVEncoderBitRateKey: @(audioBitrate),
                AVChannelLayoutKey: channelLayoutData
            };

            AVAssetWriterInput* audioInput = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio
                                                                                  outputSettings:audioSettings];
            // Not real-time: only then does AVAssetWriter trim the AAC encoder delay (2112 priming frames,
            // 44 ms at 48 kHz) with an edit list. A real-time input keeps the priming as sound, so the whole
            // track played 44 ms (over two frames) behind the picture. The emulation thread feeds emulated
            // time, not a live capture, so nothing here needs the real-time path
            audioInput.expectsMediaDataInRealTime = NO;

            if ([writer canAddInput:audioInput])
            {
                [writer addInput:audioInput];
                _audioInput = (__bridge void*)[audioInput retain];
            }
            else
            {
                NSLog(@"[VT] Warning: cannot add audio input, continuing video-only");
            }
        }

        // The frames come from the encoder's own pool, not the adaptor's `pixelBufferPool`. That property is
        // AVFoundation's object: it is not retained for the caller, can be nil, and was seen invalid while in
        // use - CVPixelBufferPoolCreatePixelBuffer failed with kCVReturnError (-6660) on it once in 50 test
        // runs under load, and once crashed inside it (SIGSEGV in CVPixelBuffer::setDefaultAttachments, a
        // released pool's attachments). A pool created here with the same attributes, IOSurface-backed as the
        // adaptor's, lives until Stop
        NSDictionary* poolBufferAttributes = @{
            (NSString*)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
            (NSString*)kCVPixelBufferWidthKey: @(_width),
            (NSString*)kCVPixelBufferHeightKey: @(_height),
            (NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{}
        };
        CVPixelBufferPoolRef pool = nullptr;
        const CVReturn poolStatus = CVPixelBufferPoolCreate(kCFAllocatorDefault, nullptr,
                                                            (__bridge CFDictionaryRef)poolBufferAttributes, &pool);
        if (poolStatus != kCVReturnSuccess || pool == nullptr)
        {
            _lastError = "CVPixelBufferPoolCreate failed: " + std::to_string(poolStatus);
            [writer release];
            return false;
        }
        _pixelBufferPool = pool;

        _videoInput = (__bridge void*)[videoInput retain];
        _pixelBufferAdaptor = (__bridge void*)[adaptor retain];
        _assetWriter = (__bridge void*)writer;  // alloc/init already owns +1

        if (![writer startWriting])
        {
            NSError* writerError = [writer error];
            _lastError = "AVAssetWriter startWriting failed";
            if (writerError)
            {
                _lastError += ": " + std::string([[writerError localizedDescription] UTF8String])
                    + " [code " + std::to_string(writerError.code) + "]";
            }
            else
            {
                _lastError += " (no NSError). Writer status: " + std::to_string((int)writer.status);
            }
            return false;
        }

        [writer startSessionAtSourceTime:kCMTimeZero];
        return true;
    }
}

// ============================================================================
// initAudioConverter
// ============================================================================

bool VideoToolboxEncoder::initAudioConverter(const EncoderConfig& config)
{
    // AVAssetWriter handles AAC compression internally when given PCM input.
    // We only need a CMAudioFormatDescription describing the incoming PCM stream.
    _audioChannels = config.audioChannels > 0 ? config.audioChannels : 2;
    _audioSampleRate = config.audioSampleRate > 0 ? config.audioSampleRate : 44100;

    AudioStreamBasicDescription asbd = {};
    asbd.mSampleRate = _audioSampleRate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    asbd.mBytesPerPacket = _audioChannels * sizeof(int16_t);
    asbd.mFramesPerPacket = 1;
    asbd.mBytesPerFrame = _audioChannels * sizeof(int16_t);
    asbd.mChannelsPerFrame = _audioChannels;
    asbd.mBitsPerChannel = 16;

    CMAudioFormatDescriptionRef formatDesc = nullptr;
    OSStatus status = CMAudioFormatDescriptionCreate(kCFAllocatorDefault, &asbd, 0, nullptr, 0, nullptr, nullptr, &formatDesc);
    if (status != noErr || formatDesc == nullptr)
    {
        _lastError = "CMAudioFormatDescriptionCreate failed: " + std::to_string(status);
        return false;
    }

    _audioFormatDesc = (void*)formatDesc;
    return true;
}

// ============================================================================
// OnVideoFrame
// ============================================================================

void VideoToolboxEncoder::OnVideoFrame(const FramebufferDescriptor& framebuffer, double timestampSec)
{
    if (!_isRecording || !_videoInput || !_pixelBufferAdaptor || !_pixelBufferPool)
        return;

    @autoreleasepool
    {
        uint32_t expectedWidth = _srcWidth > 0 ? _srcWidth : framebuffer.width;
        uint32_t expectedHeight = _srcHeight > 0 ? _srcHeight : framebuffer.height;
        size_t expectedSize = static_cast<size_t>(expectedWidth) * expectedHeight * 4;

        if (framebuffer.memoryBuffer == nullptr || framebuffer.memoryBufferSize < expectedSize)
            return;

        // A frame at or before the previous one would fail the writer (and the
        // file): drop it, the recording goes on
        if (timestampSec <= _lastVideoTimestamp)
        {
            _lastError = "Video frame timestamp did not advance: dropped";
            return;
        }

        AVAssetWriterInputPixelBufferAdaptor* adaptor =
            (__bridge AVAssetWriterInputPixelBufferAdaptor*)_pixelBufferAdaptor;
        AVAssetWriter* writer = (__bridge AVAssetWriter*)_assetWriter;
        if (!WaitWriterReady())
            return;

        // Get a pixel buffer from the adaptor's pool and copy the frame in.
        // The copy below writes the OUTPUT geometry (_width x _height: the
        // source times the integer scale), so any buffer must have that size
        CVPixelBufferRef pixelBuffer = nullptr;
        const OSStatus status = CVPixelBufferPoolCreatePixelBuffer(
            kCFAllocatorDefault, static_cast<CVPixelBufferPoolRef>(_pixelBufferPool), &pixelBuffer);

        if (status != kCVReturnSuccess || pixelBuffer == nullptr)
        {
            _lastError = "Failed to obtain CVPixelBuffer: " + std::to_string(status);
            return;
        }
        if (CVPixelBufferGetWidth(pixelBuffer) < static_cast<size_t>(expectedWidth) * _scale ||
            CVPixelBufferGetHeight(pixelBuffer) < static_cast<size_t>(expectedHeight) * _scale ||
            CVPixelBufferGetBytesPerRow(pixelBuffer) < static_cast<size_t>(expectedWidth) * _scale * 4)
        {
            _lastError = "CVPixelBuffer is smaller than the frame: dropped";
            CVPixelBufferRelease(pixelBuffer);
            return;
        }

        CVPixelBufferLockBaseAddress(pixelBuffer, 0);
        uint8_t* dst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pixelBuffer));
        size_t dstStride = CVPixelBufferGetBytesPerRow(pixelBuffer);
        const uint8_t* src = static_cast<const uint8_t*>(framebuffer.memoryBuffer);
        size_t srcStride = static_cast<size_t>(expectedWidth) * 4;

        // The emulator framebuffer is RGBA; the pixel buffer is 32BGRA (the
        // only raw format VideoToolbox accepts everywhere) — swizzle R<->B
        // while copying, replicating pixels for the integer upscale.
        if (_scale == 1)
        {
#if defined(__SSSE3__)
            __m128i mask = _mm_setr_epi8(2, 1, 0, 3,  6, 5, 4, 7,  10, 9, 8, 11,  14, 13, 12, 15);
#endif
            for (uint32_t sy = 0; sy < expectedHeight; sy++)
            {
                const uint8_t* s8 = src + sy * srcStride;
                uint8_t* d8 = dst + sy * dstStride;
                uint32_t sx = 0;

#if defined(__ARM_NEON)
                for (; sx + 15 < expectedWidth; sx += 16)
                {
                    uint8x16x4_t rgba = vld4q_u8(s8);
                    uint8x16x4_t bgra;
                    bgra.val[0] = rgba.val[2];
                    bgra.val[1] = rgba.val[1];
                    bgra.val[2] = rgba.val[0];
                    bgra.val[3] = rgba.val[3];
                    vst4q_u8(d8, bgra);
                    s8 += 64;
                    d8 += 64;
                }
#elif defined(__SSSE3__)
                for (; sx + 3 < expectedWidth; sx += 4)
                {
                    __m128i pixel = _mm_loadu_si128((const __m128i*)s8);
                    pixel = _mm_shuffle_epi8(pixel, mask);
                    _mm_storeu_si128((__m128i*)d8, pixel);
                    s8 += 16;
                    d8 += 16;
                }
#endif
                const uint32_t* s32 = (const uint32_t*)s8;
                uint32_t* d32 = (uint32_t*)d8;
                for (; sx < expectedWidth; sx++)
                {
                    uint32_t pixel = *s32++;
                    *d32++ = (pixel & 0xFF00FF00) | ((pixel & 0x00FF0000) >> 16) | ((pixel & 0x000000FF) << 16);
                }
            }
        }
        else
        {
            // The integer upscale with the same swizzle: each source row converted once, expanded, the repeated
            // rows copied (FrameScaler's SIMD swap + row expand; 2-3.7x the per-pixel loop it replaced)
            FrameScaler::ScaleInto(src, expectedWidth, expectedHeight, dst, dstStride, expectedWidth * _scale,
                                   expectedHeight * _scale, true);
        }
        CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);

        // PTS based on provided timestamp
        CMTime pts = CMTimeMakeWithSeconds(timestampSec, 1000000);

        if (![adaptor appendPixelBuffer:pixelBuffer withPresentationTime:pts])
        {
            NSString* errDesc = writer.error ? [writer.error localizedDescription] : @"unknown";
            _lastError = std::string("appendPixelBuffer failed: ") + [errDesc UTF8String];
        }
        else
        {
            _framesEncoded++;
            _lastVideoTimestamp = timestampSec;
        }

        CVPixelBufferRelease(pixelBuffer);
    }
}

// ============================================================================
// Writer readiness, zero-copy input
// ============================================================================

bool VideoToolboxEncoder::WaitWriterReady()
{
    AVAssetWriterInput* videoInput = (__bridge AVAssetWriterInput*)_videoInput;
    AVAssetWriter* writer = (__bridge AVAssetWriter*)_assetWriter;

    // Video sync: every frame goes into the file, so the emulation waits for the encoder as long as it takes (the
    // recording is realtime or the machine runs at the encoder's pace, never in between with frames dropped). The
    // queued sound goes in meanwhile: the writer may hold the picture back until the sound of its time came. Only a
    // writer that takes nothing for kStuckUs is stuck: that frame is dropped with an error
    constexpr int kStuckUs = 5'000'000;
    int waitedUs = 0;
    for (;;)
    {
        FlushAudio();
        if ([videoInput isReadyForMoreMediaData] || writer.status != AVAssetWriterStatusWriting)
            break;
        if (waitedUs >= kStuckUs)
        {
            _lastError = "The VideoToolbox writer took no frame for 5 s: frame dropped";
            return false;
        }
        usleep(500);
        waitedUs += 500;
    }

    // A failed writer still reports the input ready, but it has no pixel
    // buffer pool any more: nothing it is given is written. Drop the frame
    if (writer.status != AVAssetWriterStatusWriting)
    {
        if (writer.status == AVAssetWriterStatusFailed && _lastError.empty())
        {
            NSError* writerError = writer.error;
            _lastError = std::string("AVAssetWriter failed: ") +
                         (writerError ? [[writerError description] UTF8String] : "unknown error");
        }
        return false;
    }
    return true;
}

FrameTargetResult VideoToolboxEncoder::AcquireFrameTarget(uint32_t width, uint32_t height, FrameTarget& target)
{
    if (!_isRecording || !_videoInput || !_pixelBufferAdaptor || !_pixelBufferPool)
        return FrameTargetResult::Dropped;

    // The pool makes buffers of the output size only
    if (width != _width || height != _height)
        return FrameTargetResult::Unsupported;

    @autoreleasepool
    {
        if (!WaitWriterReady())
            return FrameTargetResult::Dropped;

        CVPixelBufferRef pixelBuffer = nullptr;
        const OSStatus status = CVPixelBufferPoolCreatePixelBuffer(
            kCFAllocatorDefault, static_cast<CVPixelBufferPoolRef>(_pixelBufferPool), &pixelBuffer);
        if (status != kCVReturnSuccess || pixelBuffer == nullptr)
        {
            _lastError = "Failed to obtain CVPixelBuffer: " + std::to_string(status);
            return FrameTargetResult::Dropped;
        }
        if (CVPixelBufferGetWidth(pixelBuffer) < width || CVPixelBufferGetHeight(pixelBuffer) < height ||
            CVPixelBufferGetBytesPerRow(pixelBuffer) < static_cast<size_t>(width) * 4)
        {
            _lastError = "CVPixelBuffer is smaller than the frame: dropped";
            CVPixelBufferRelease(pixelBuffer);
            return FrameTargetResult::Dropped;
        }

        CVPixelBufferLockBaseAddress(pixelBuffer, 0);
        target.data = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pixelBuffer));
        target.stride = CVPixelBufferGetBytesPerRow(pixelBuffer);
        target.width = width;
        target.height = height;
        target.swapRedBlue = true;  // the pixel buffer is 32BGRA, the emulator frame RGBA
        target.handle = pixelBuffer;
        target.layoutKey = _lentLayoutKey = ReadLayoutKey(pixelBuffer);
    }
    return FrameTargetResult::Ready;
}

void VideoToolboxEncoder::SubmitFrameTarget(FrameTarget& target, double timestampSec)
{
    CVPixelBufferRef pixelBuffer = static_cast<CVPixelBufferRef>(target.handle);
    if (!pixelBuffer)
        return;

    CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);
    if (target.layoutKey != _lentLayoutKey)
        WriteLayoutKey(pixelBuffer, target.layoutKey);
    appendFrame(pixelBuffer, timestampSec);
    CVPixelBufferRelease(pixelBuffer);
    target = FrameTarget();
}

bool VideoToolboxEncoder::AppendPixelBuffer(void* pixelBuffer, double timestampSec)
{
    CVPixelBufferRef buffer = static_cast<CVPixelBufferRef>(pixelBuffer);
    if (!buffer || !_isRecording || !_videoInput || !_pixelBufferAdaptor)
        return false;
    if (CVPixelBufferGetWidth(buffer) != _width || CVPixelBufferGetHeight(buffer) != _height ||
        CVPixelBufferGetPixelFormatType(buffer) != kCVPixelFormatType_32BGRA)
    {
        _lastError = "The pixel buffer is not of the output's size and format: dropped";
        return false;
    }
    @autoreleasepool
    {
        if (!WaitWriterReady())
            return false;
    }
    return appendFrame(pixelBuffer, timestampSec);
}

bool VideoToolboxEncoder::appendFrame(void* pixelBuffer, double timestampSec)
{
    bool appended = false;
    @autoreleasepool
    {
        // A frame at or before the previous one would fail the writer (and the file): drop it
        if (timestampSec <= _lastVideoTimestamp)
        {
            _lastError = "Video frame timestamp did not advance: dropped";
        }
        else
        {
            AVAssetWriterInputPixelBufferAdaptor* adaptor =
                (__bridge AVAssetWriterInputPixelBufferAdaptor*)_pixelBufferAdaptor;
            AVAssetWriter* writer = (__bridge AVAssetWriter*)_assetWriter;
            CMTime pts = CMTimeMakeWithSeconds(timestampSec, 1000000);
            if (![adaptor appendPixelBuffer:static_cast<CVPixelBufferRef>(pixelBuffer) withPresentationTime:pts])
            {
                NSString* errDesc = writer.error ? [writer.error localizedDescription] : @"unknown";
                _lastError = std::string("appendPixelBuffer failed: ") + [errDesc UTF8String];
            }
            else
            {
                _framesEncoded++;
                _lastVideoTimestamp = timestampSec;
                appended = true;
            }
        }
    }
    return appended;
}

void VideoToolboxEncoder::ReleaseFrameTarget(FrameTarget& target)
{
    CVPixelBufferRef pixelBuffer = static_cast<CVPixelBufferRef>(target.handle);
    if (pixelBuffer)
    {
        CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);
        CVPixelBufferRelease(pixelBuffer);
    }
    target = FrameTarget();
}

// ============================================================================
// OnAudioSamples
// ============================================================================

void VideoToolboxEncoder::OnAudioSamples(const int16_t* samples, size_t sampleCount, double timestampSec)
{
    if (!_isRecording || !_audioInput || !_hasAudio || samples == nullptr || sampleCount == 0)
        return;

    @autoreleasepool
    {
        AVAssetWriterInput* audioInput = (__bridge AVAssetWriterInput*)_audioInput;

        // AVAssetWriter interleaves the tracks and holds the sound back until the picture of its time came, which the
        // emulation thread hands over after this sound: the chunk waits in a queue (no wait here, nothing dropped),
        // handed over with the next frame
        FlushAudio();
        if (!_queuedAudio.empty() || ![audioInput isReadyForMoreMediaData])
        {
            // A writer stuck for good would grow the queue forever: past kMaxQueuedAudioSec the oldest goes
            constexpr double kMaxQueuedAudioSec = 4.0;
            const size_t limit = static_cast<size_t>(kMaxQueuedAudioSec * _audioSampleRate * _audioChannels);
            while (!_queuedAudio.empty() && _queuedAudioSamples + sampleCount > limit)
            {
                _queuedAudioSamples -= _queuedAudio.front().samples.size();
                _queuedAudio.pop_front();
                _audioChunksDropped++;
                _lastError = "The VideoToolbox writer took no sound for 4 s: sound dropped";
            }
            _queuedAudio.push_back({std::vector<int16_t>(samples, samples + sampleCount), timestampSec});
            _queuedAudioSamples += sampleCount;
            return;
        }
        AppendAudio(samples, sampleCount, timestampSec);
    }
}

void VideoToolboxEncoder::FlushAudio()
{
    if (_queuedAudio.empty() || !_audioInput)
        return;
    AVAssetWriterInput* audioInput = (__bridge AVAssetWriterInput*)_audioInput;
    while (!_queuedAudio.empty() && [audioInput isReadyForMoreMediaData])
    {
        QueuedAudio chunk = std::move(_queuedAudio.front());
        _queuedAudio.pop_front();
        _queuedAudioSamples -= chunk.samples.size();
        AppendAudio(chunk.samples.data(), chunk.samples.size(), chunk.timestamp);
    }
}

void VideoToolboxEncoder::AppendAudio(const int16_t* samples, size_t sampleCount, double timestampSec)
{
    @autoreleasepool
    {
        AVAssetWriterInput* audioInput = (__bridge AVAssetWriterInput*)_audioInput;

        // Format description created once in initAudioConverter from config
        CMAudioFormatDescriptionRef formatDesc = (CMAudioFormatDescriptionRef)_audioFormatDesc;
        if (formatDesc == nullptr)
            return;

        const uint32_t channels = _audioChannels;

        size_t dataSize = sampleCount * sizeof(int16_t);
        CMBlockBufferRef blockBuffer = nullptr;

        CMBlockBufferCreateWithMemoryBlock(
            kCFAllocatorDefault,
            nullptr,
            dataSize,
            kCFAllocatorDefault,
            nullptr,
            0,
            dataSize,
            0,
            &blockBuffer);

        if (blockBuffer == nullptr)
            return;

        CMBlockBufferReplaceDataBytes(samples, blockBuffer, 0, dataSize);

        size_t numFrames = sampleCount / channels;
        CMSampleBufferRef sampleBuffer = nullptr;

        CMSampleTimingInfo timingInfo = {};
        
        if (_baseAudioTimestamp < 0.0)
        {
            _baseAudioTimestamp = timestampSec;
        }
        
        // The chunk's own emulated time (it counts every captured sample, dropped ones too): a dropped chunk
        // leaves a gap instead of pulling the rest of the sound track earlier than the picture
        double currentPts = timestampSec;
        timingInfo.presentationTimeStamp = CMTimeMakeWithSeconds(currentPts, 1000000);

        size_t sampleSize = dataSize;
        CMSampleBufferCreate(
            kCFAllocatorDefault,
            blockBuffer,
            true,
            nullptr,
            nullptr,
            formatDesc,
            numFrames,
            1,
            &timingInfo,
            1,
            &sampleSize,
            &sampleBuffer);

        if (sampleBuffer)
        {
            [audioInput appendSampleBuffer:sampleBuffer];
            CFRelease(sampleBuffer);
        }

        if (blockBuffer)
            CFRelease(blockBuffer);

        _audioSamplesEncoded += sampleCount;
    }
}

// ============================================================================
// Stop
// ============================================================================

void VideoToolboxEncoder::Stop()
{
    // Run cleanup both after a recording session and after a partially-failed
    // Start() (resources allocated but _isRecording never set)
    if (!_isRecording && !_assetWriter && !_audioFormatDesc && !_pixelBufferPool)
        return;

    _isRecording = false;

    @autoreleasepool
    {
        AVAssetWriter* writer = _assetWriter ? (__bridge AVAssetWriter*)_assetWriter : nil;
        bool writerActive = writer && writer.status == AVAssetWriterStatusWriting;

        // 0. The sound still queued goes in first (the writer took the picture it waited for): a second at most
        if (writerActive && _audioInput)
        {
            AVAssetWriterInput* audioInput = (__bridge AVAssetWriterInput*)_audioInput;
            for (int waitedUs = 0; !_queuedAudio.empty() && waitedUs < 1'000'000; waitedUs += 500)
            {
                FlushAudio();
                if (!_queuedAudio.empty() && ![audioInput isReadyForMoreMediaData])
                    usleep(500);
            }
        }
        _queuedAudio.clear();
        _queuedAudioSamples = 0;

        // 1. Mark inputs as finished — tells AVAssetWriter no more data is coming.
        //    Only legal while the writer is actually writing (guards the
        //    partially-failed-Start cleanup path).
        if (_videoInput)
        {
            AVAssetWriterInput* videoInput = (__bridge AVAssetWriterInput*)_videoInput;
            if (writerActive)
                [videoInput markAsFinished];
            [videoInput release];
            _videoInput = nullptr;
        }

        if (_audioInput)
        {
            AVAssetWriterInput* audioInput = (__bridge AVAssetWriterInput*)_audioInput;
            if (writerActive)
                [audioInput markAsFinished];
            [audioInput release];
            _audioInput = nullptr;
        }

        if (_pixelBufferAdaptor)
        {
            [(__bridge id)_pixelBufferAdaptor release];
            _pixelBufferAdaptor = nullptr;
        }

        // 2. Finalize the asset writer — this writes the MP4/MOV header + data
        //    (flushing the internal VideoToolbox compression pipeline).
        if (writer)
        {
            if (writerActive)
            {
                dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
                [writer finishWritingWithCompletionHandler:^{
                    dispatch_semaphore_signal(semaphore);
                }];

                // Wait up to 30 seconds for finalization (large files can take time)
                dispatch_semaphore_wait(semaphore, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC));

                if (writer.status != AVAssetWriterStatusCompleted)
                {
                    NSString* errDesc = writer.error ? [writer.error localizedDescription] : @"unknown";
                    _lastError = std::string("AVAssetWriter failed: ") + [errDesc UTF8String];
                }
            }

            [writer release];
            _assetWriter = nullptr;
        }

        // 3. Clean up remaining resources. The pool goes after the writer finished: buffers it handed out may
        //    still be in the compression pipeline (each holds its own reference to the pool)
        if (_pixelBufferPool)
        {
            CVPixelBufferPoolRelease(static_cast<CVPixelBufferPoolRef>(_pixelBufferPool));
            _pixelBufferPool = nullptr;
        }
        if (_audioFormatDesc)
        {
            CFRelease((CMAudioFormatDescriptionRef)_audioFormatDesc);
            _audioFormatDesc = nullptr;
        }
    }
}

// ============================================================================
// GetOutputFileSize
// ============================================================================

uint64_t VideoToolboxEncoder::GetOutputFileSize() const
{
    // AVAssetWriter flushes to disk incrementally; final size lands after Stop()
    if (!_filename.empty())
    {
        struct stat st;
        if (stat(_filename.c_str(), &st) == 0 && st.st_size > 0)
            return static_cast<uint64_t>(st.st_size);
    }

    return 0;
}

#endif // __APPLE__
