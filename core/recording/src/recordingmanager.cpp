#include "recordingmanager.h"
#include "emulator/readoutschanged.h"

#include "3rdparty/message-center/messagecenter.h"
#include "base/featuremanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/zxpoly/zxpolygroup.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "emulator/sound/audio.h"
#include "emulator/video/screen.h"
#include "emulator/video/videofamily.h"
#include "encoders/gif_encoder.h"
#include "encoders/ffmpeg_pipe_encoder.h"
#include "platform_encoder.h"
#include "ffmpeg_probe.h"
#include "realtime_estimator.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "emulator/video/displaygeometry.h"

/// region <Helper functions>

static const char* GetRecordingModeString(RecordingMode mode)
{
    switch (mode)
    {
        case RecordingMode::SingleTrack:
            return "SingleTrack";
        case RecordingMode::MultiTrack:
            return "MultiTrack";
        case RecordingMode::ChannelSplit:
            return "ChannelSplit";
        case RecordingMode::AudioOnly:
            return "AudioOnly";
        default:
            return "Unknown";
    }
}

static const char* GetAudioSourceName(AudioSourceType source)
{
    switch (source)
    {
        case AudioSourceType::MasterMix:
            return "MasterMix";
        case AudioSourceType::Beeper:
            return "Beeper";
        case AudioSourceType::AY1_All:
            return "AY1_All";
        case AudioSourceType::AY2_All:
            return "AY2_All";
        case AudioSourceType::AY3_All:
            return "AY3_All";
        case AudioSourceType::COVOX:
            return "COVOX";
        case AudioSourceType::GeneralSound:
            return "GeneralSound";
        case AudioSourceType::GeneralSoundMp3:
            return "GeneralSoundMp3";
        case AudioSourceType::CdAudio0:
            return "CdAudio0";
        case AudioSourceType::CdAudio1:
            return "CdAudio1";
        case AudioSourceType::CdAudio2:
            return "CdAudio2";
        case AudioSourceType::CdAudio3:
            return "CdAudio3";
        case AudioSourceType::Moonsound_FM:
            return "Moonsound_FM";
        case AudioSourceType::Moonsound_PCM:
            return "Moonsound_PCM";
        case AudioSourceType::AY1_ChannelA:
            return "AY1_ChannelA";
        case AudioSourceType::AY1_ChannelB:
            return "AY1_ChannelB";
        case AudioSourceType::AY1_ChannelC:
            return "AY1_ChannelC";
        case AudioSourceType::AY2_ChannelA:
            return "AY2_ChannelA";
        case AudioSourceType::AY2_ChannelB:
            return "AY2_ChannelB";
        case AudioSourceType::AY2_ChannelC:
            return "AY2_ChannelC";
        case AudioSourceType::AY3_ChannelA:
            return "AY3_ChannelA";
        case AudioSourceType::AY3_ChannelB:
            return "AY3_ChannelB";
        case AudioSourceType::AY3_ChannelC:
            return "AY3_ChannelC";
        case AudioSourceType::FM1:
            return "FM1";
        case AudioSourceType::FM2:
            return "FM2";
        case AudioSourceType::MultiSoundSsg1:
            return "MultiSoundSsg1";
        case AudioSourceType::MultiSoundSsg2:
            return "MultiSoundSsg2";
        case AudioSourceType::MultiSoundFm1:
            return "MultiSoundFm1";
        case AudioSourceType::MultiSoundFm2:
            return "MultiSoundFm2";
        case AudioSourceType::MultiSoundSaa:
            return "MultiSoundSaa";
        case AudioSourceType::MultiSoundPcm:
            return "MultiSoundPcm";
        case AudioSourceType::MultiSoundMidi:
            return "MultiSoundMidi";
        case AudioSourceType::WildSoundXm:
            return "WildSoundXm";
        case AudioSourceType::WildSoundAy1:
            return "WildSoundAy1";
        case AudioSourceType::WildSoundAy2:
            return "WildSoundAy2";
        case AudioSourceType::UltraGs:
            return "UltraGs";
        case AudioSourceType::Vdac4Esp:
            return "Vdac4Esp";
        case AudioSourceType::Custom:
            return "Custom";
        default:
            return "Unknown";
    }
}

/// @brief Expand a leading '~' and make sure the parent directory exists.
/// Recording always creates a NEW file — a missing directory must not fail
/// the recording with a confusing "no such file" error.
/// @return Normalized path, or empty string (with errorOut set) on failure
static std::string PrepareOutputPath(const std::string& path, std::string& errorOut)
{
    std::string result = path;

    // Expand "~/..." (fopen/AVFoundation do not expand tilde)
    // On Windows, also check for backslash after tilde
    if (!result.empty() && result[0] == '~' && (result.size() == 1 || result[1] == '/' || result[1] == '\\'))
    {
        const char* home = std::getenv("HOME");
#ifdef _WIN32
        // Windows uses USERPROFILE or HOMEPATH instead of HOME
        if (!home)
            home = std::getenv("USERPROFILE");
#endif
        if (home)
            result = std::string(home) + result.substr(1);
    }

    // Create parent directories recursively
    std::error_code ec;
    std::filesystem::path parent = std::filesystem::path(result).parent_path();
    if (!parent.empty())
    {
        std::filesystem::create_directories(parent, ec);
        if (ec)
        {
            errorOut = "Cannot create output directory '" + parent.string() + "': " + ec.message();
            return {};
        }
    }

    return result;
}

/// endregion </Helper functions>

RecordingManager::RecordingManager(EmulatorContext* context) : _context(context)
{
    if (context && context->pModuleLogger)
    {
        _logger = context->pModuleLogger;
    }
    else
    {
        // Instantiate a standalone ModuleLogger when no EmulatorContext is provided (e.g. Video Wall recording)
        _ownedLogger = std::make_unique<ModuleLogger>(nullptr);
        _logger = _ownedLogger.get();
    }

    UpdateFeatureCache();
    MLOGINFO("RecordingManager::RecordingManager - Instance created");
}

const std::vector<RecordingProfile>& RecordingProfileCollection::getStandardProfiles()
{
    static const std::vector<RecordingProfile> profiles = {
        // Dynamic Active Clone Screen Modes
        {"native_1x", "Native 1× (Active Clone Screen Mode)", 0, 0, 1.0f, 2000},
        {"native_2x", "Native 2× (Integer Scale 2x)", 0, 0, 2.0f, 4000},
        {"native_3x", "Native 3× (Integer Scale 3x)", 0, 0, 3.0f, 6000},
        {"native_4x", "Native 4× (Integer Scale 4x)", 0, 0, 4.0f, 8000},

        // Spectrum & Clone Hardware Resolution Presets (p-ratings)
        {"240p", "240p Retro (320×240 - ZX 48K/128K Frame)", 320, 240, 1.0f, 1500},
        {"288p", "288p PAL (352×288 - Pentagon/PAL Frame)", 352, 288, 1.0f, 2000},
        {"320p", "320p Extended (400×320 - TS-Conf/Border)", 400, 320, 1.0f, 2200},
        {"360p", "360p Low-HD (640×360 - TS-Conf Hi-Res)", 640, 360, 1.0f, 2500},
        {"480p", "480p VGA (640×480 - ATM Turbo / Double)", 640, 480, 1.0f, 3500},
        {"576p", "576p SDTV (720×576 - PAL Double)", 720, 576, 1.0f, 4000},
        {"640p", "640p Hi-Res (800×640 - ProFi/ATM HD)", 800, 640, 1.0f, 4500},

        // HD & Ultra-HD Broadcast Presets
        {"720p", "720p HD (1280×720 - HD Ready)", 1280, 720, 1.0f, 5000},
        {"960p", "960p Quad-VGA (1280×960 - 4x Integer 240p)", 1280, 960, 1.0f, 6500},
        {"1080p", "1080p Full HD (1920×1080)", 1920, 1080, 1.0f, 8000},
        {"1440p", "1440p Quad HD (2560×1440)", 2560, 1440, 1.0f, 16000},
        {"4k", "4K Ultra HD (3840×2160)", 3840, 2160, 1.0f, 35000}
    };
    return profiles;
}

RecordingProfile RecordingProfileCollection::getDefaultProfile()
{
    return getProfileById("1080p");
}

RecordingProfile RecordingProfileCollection::getProfileById(const std::string& id)
{
    for (const auto& p : getStandardProfiles())
    {
        if (p.id == id)
            return p;
    }
    return getDefaultProfile();
}

RecordingManager::~RecordingManager()
{
    // Stop recording if still active (before unsubscribing from message center)
    if (_isRecording)
    {
        StopRecording();
    }

    // Unsubscribe from message center
    if (_isSubscribed)
    {
        MessageCenter& mc = MessageCenter::DefaultMessageCenter();
        Observer* obs = static_cast<Observer*>(this);
        ObserverCallbackMethod callback = static_cast<ObserverCallbackMethod>(&RecordingManager::onEmulatorStateChange);
        mc.RemoveObserver(NC_EMULATOR_STATE_CHANGE, obs, callback);
        _isSubscribed = false;
    }

    // Clear logger reference before logging - context may already be destroyed
    // during shutdown when destruction order differs between static/shared libraries
    if (_logger)
    {
        MLOGINFO("RecordingManager::~RecordingManager - Instance destroyed");
    }
    _logger = nullptr;
    _context = nullptr;
}

/// region <Initialization>

void RecordingManager::Init()
{
    MLOGINFO("RecordingManager::Init - Initializing recording manager");

    // Subscribe to emulator state changes to auto-stop on shutdown
    MessageCenter& mc = MessageCenter::DefaultMessageCenter();
    Observer* obs = static_cast<Observer*>(this);
    ObserverCallbackMethod callback = static_cast<ObserverCallbackMethod>(&RecordingManager::onEmulatorStateChange);
    mc.AddObserver(NC_EMULATOR_STATE_CHANGE, obs, callback);
    _isSubscribed = true;

    // Reset state
    Reset();

    // Ensure feature is checked when initialized
    UpdateFeatureCache();
}

void RecordingManager::onEmulatorStateChange(int /*id*/, Message* message)
{
    if (auto* payload = dynamic_cast<SimpleNumberPayload*>(message->obj))
    {
        // Only auto-stop recording when the emulator is being DESTROYED, not on regular stop/reset
        if (payload->_payloadNumber == StateStopped && _isRecording)
        {
            // NC_EMULATOR_STATE_CHANGE is a global broadcast — every emulator
            // instance posts it and every RecordingManager receives it.
            // Since Sprint 0 (GDB TDD §6.3) the payload is an
            // EmulatorStateChangePayload that also carries the instance UUID,
            // but we verify our own emulator's state directly here because the
            // legacy code path used only _payloadNumber and the explicit check
            // remains robust to any unmigrated poster.
            bool ourDestroying = false;
            if (_context && _context->pEmulator)
            {
                // Only stop if emulator is being destroyed, not on regular stop/reset
                ourDestroying = (_context->pEmulator->GetState() == StateDestroying ||
                                 _context->pEmulator->IsDestroying());
            }
            else
            {
                // Context already gone — emulator was destroyed
                ourDestroying = true;
            }

            if (ourDestroying)
            {
                MLOGINFO("RecordingManager: Emulator destroyed, auto-stopping recording");
                StopRecording();
            }
        }
    }
}

void RecordingManager::Reset()
{
    MLOGDEBUG("RecordingManager::Reset - Resetting recording manager");

    // Do NOT stop recording on reset - user may want to record across resets
    // Recording only auto-stops when the emulator is destroyed. A recording keeps its file's timeline and size
    // across the reset (a snapshot load resets the machine too): restarted clocks made the encoder drop every frame
    // until the time caught up, and a zeroed frame count let the next frame set a new size for the open file (the
    // VDAC2 switching to its FT812 picture right after a load). StartRecording* resets these for a new file
    if (_isRecording)
        return;

    // Reset counters (these track total frames/samples recorded, not per-reset)
    _emulatedFrameCount = 0;
    _emulatedAudioSampleCount = 0;
    _emulatedVideoTime = 0.0;

    // Reset statistics
    _stats = RecordingStats();
}

void RecordingManager::UpdateFeatureCache()
{
    if (_context)
    {
        if (_context->pFeatureManager)
        {
            _featureEnabled = _context->pFeatureManager->isEnabled(Features::kRecording);
            MLOGDEBUG("RecordingManager::UpdateFeatureCache - recording feature = %s", _featureEnabled ? "ON" : "OFF");
        }
        else
        {
            MLOGERROR("RecordingManager::UpdateFeatureCache - FeatureManager missing in EmulatorContext");
            _featureEnabled = false;
        }
    }
}

/// endregion </Initialization>

/// region <Recording control>

void RecordingManager::FitPicture(const uint8_t* src, uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH,
                                  std::vector<uint8_t>& out)
{
    out.assign(static_cast<size_t>(dstW) * dstH * 4, 0);
    for (size_t i = 3; i < out.size(); i += 4)
        out[i] = 0xFF;  // opaque black bars
    if (!src || srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0)
        return;

    // The largest picture of the source's aspect that fits: by height when the source is relatively narrower than the
    // target (bars left and right), else by width (bars above and below)
    uint32_t w = dstW;
    uint32_t h = dstH;
    if (static_cast<uint64_t>(srcW) * dstH <= static_cast<uint64_t>(srcH) * dstW)
        w = std::max<uint32_t>(1, static_cast<uint32_t>(static_cast<uint64_t>(srcW) * dstH / srcH));
    else
        h = std::max<uint32_t>(1, static_cast<uint32_t>(static_cast<uint64_t>(srcH) * dstW / srcW));
    const uint32_t offsetX = (dstW - w) / 2;
    const uint32_t offsetY = (dstH - h) / 2;

    for (uint32_t y = 0; y < h; y++)
    {
        const uint8_t* srcRow = src + static_cast<size_t>(static_cast<uint64_t>(y) * srcH / h) * srcW * 4;
        uint8_t* dstRow = out.data() + (static_cast<size_t>(offsetY + y) * dstW + offsetX) * 4;
        for (uint32_t x = 0; x < w; x++)
            std::memcpy(dstRow + static_cast<size_t>(x) * 4, srcRow + static_cast<size_t>(static_cast<uint64_t>(x) * srcW / w) * 4, 4);
    }
}

bool RecordingManager::SetOutputProfile(const std::string& id)
{
    if (_isRecording)
        return false;

    std::string key = id;
    std::transform(key.begin(), key.end(), key.begin(), ::tolower);
    if (key.empty() || key == "native")
    {
        _outputProfile = "native";
        _outputWidth = _outputHeight = 0;
        _outputScaler.Reset();
        return true;
    }
    if (key == "uhd" || key == "2160p")
        key = "4k";

    if (key != "1080p" && key != "1440p" && key != "4k")
        return false;

    const RecordingProfile profile = RecordingProfileCollection::getProfileById(key);
    _outputProfile = profile.id;
    _outputWidth = profile.width;
    _outputHeight = profile.height;
    return true;
}

/// The master of a ZX-Poly group shows the group's composed frame (2x, the four modules' paper): that is what the user
/// sees, so that is what a recording of its screen holds (the slaves, and every other machine, their own frame).
/// The viewport region keeps the master's own frame: its crop offsets are in that frame's pixels
bool RecordingManager::ComposedFrame(FrameSnapshot& out) const
{
    if (!_context || !_context->pEmulator || _captureRegion == VideoCaptureRegion::Viewport)
        return false;
    EmulatorManager* manager = EmulatorManager::GetInstance();
    if (!manager)
        return false;
    ZXPolyGroup* group = manager->GetZXPolyGroup(_context->pEmulator->GetId());
    if (!group || group->GetContext(0) != _context)
        return false;
    return group->SnapshotDisplay(out);
}

/// The picture a recording writes: the capture region's rectangle and the output size. Every start goes through
/// here. A size set by SetVideoResolution is kept; otherwise it follows the region (and, for the screen region, the
/// working window at this moment: the file keeps that size, and later windows are fitted into it, see CaptureFrame)
void RecordingManager::PrepareVideoGeometry()
{
    // MainScreen: the frame's own working window (the geometry every screenshot uses) at the start
    FrameSnapshot composed;
    const bool haveComposed = ComposedFrame(composed);
    _mainScreenX = _mainScreenY = _mainScreenWidth = _mainScreenHeight = 0;
    if (_captureRegion == VideoCaptureRegion::MainScreen && _context && _context->pScreen)
    {
        const PictureRect window =
            haveComposed ? composed.geometry.screenWindow : _context->pScreen->DescribeCurrentFrame().screenWindow;
        _mainScreenX = window.x;
        _mainScreenY = window.y;
        _mainScreenWidth = window.width;
        _mainScreenHeight = window.height;
    }

    // The CRT shape of that window: the share of the frame it takes (the whole frame, a viewport: 0 = the reference 352:288)
    _pictureAspect = 0.0;
    if (_captureRegion == VideoCaptureRegion::MainScreen && _context && _context->pScreen)
    {
        const PictureGeometry frame = haveComposed ? composed.geometry : _context->pScreen->DescribeCurrentFrame();
        _pictureAspect = DisplayGeometry::WindowAspect(frame.width, frame.height, frame.screenWindow.width, frame.screenWindow.height);
    }

    // Use capture-region dimensions if not explicitly set
    if (_videoEnabled && (!_videoSizeExplicit || _videoWidth == 0 || _videoHeight == 0))
    {
        if (_context && _context->pScreen)
        {
            FramebufferDescriptor fb = _context->pScreen->GetFramebufferDescriptor();
            if (haveComposed)
            {
                fb.width = composed.geometry.width;
                fb.height = composed.geometry.height;
            }
            _videoWidth = fb.width;
            _videoHeight = fb.height;

            if (_captureRegion == VideoCaptureRegion::MainScreen)
            {
                if (_mainScreenWidth > 0 && _mainScreenHeight > 0)
                {
                    _videoWidth = _mainScreenWidth;
                    _videoHeight = _mainScreenHeight;
                }
            }
            else if (_captureRegion == VideoCaptureRegion::Viewport)
            {
                // Capture viewport at recording start (locked for duration)
                const DisplayViewport& vp = _context->pScreen->GetDisplayViewport();
                _viewportCropLeft = vp.cropLeft;
                _viewportCropRight = vp.cropRight;
                _viewportCropTop = vp.cropTop;
                _viewportCropBottom = vp.cropBottom;
                _videoWidth = vp.GetDisplayWidth(fb.width);
                _videoHeight = vp.GetDisplayHeight(fb.height);
            }

            // What the user sees: the picture of DisplayGeometry (every video mode of every machine: exact pixels
            // where the CRT shape allows, the shape itself where it does not). A video card's picture keeps its size
            if (!haveComposed && _context->pScreen->IsExternalPictureActive())
            {
                _videoWidth = (_videoWidth + 1) & ~1u;  // video codecs want even sizes
                _videoHeight = (_videoHeight + 1) & ~1u;
            }
            else
            {
                const DisplayGeometry::Size shown = DisplayGeometry::Picture(
                    static_cast<uint16_t>(_videoWidth), static_cast<uint16_t>(_videoHeight), _pictureAspect);
                _videoWidth = shown.width;
                _videoHeight = shown.height;
            }
        }
        else
        {
            RecordingProfile defaultProf = RecordingProfileCollection::getDefaultProfile();
            _videoWidth = defaultProf.width;
            _videoHeight = defaultProf.height;
        }
    }
}

bool RecordingManager::StartRecording(const std::string& filename, const std::string& videoCodec,
                                      const std::string& audioCodec, uint32_t videoBitrate, uint32_t audioBitrate)
{
    // Check feature state from FeatureManager when context is attached
    if (_context)
    {
        UpdateFeatureCache();
    }

    // Feature guard - fail cleanly if recording feature is disabled
    if (!_featureEnabled)
    {
        MLOGWARNING("RecordingManager::StartRecording - Recording disabled (feature 'recording' = off)");
        _lastRecordingError = "Recording feature is disabled. Enable the 'recording' feature first.";
        return false;
    }

    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::StartRecording - Already recording, stop current recording first");
        _lastRecordingError = "Already recording. Stop the current recording first.";
        return false;
    }

    MLOGINFO("RecordingManager::StartRecording - Starting recording to '%s'", filename.c_str());

    // Determine if video-only or audio-only based on codec parameters
    _videoEnabled = !videoCodec.empty();
    _videoCodec = videoCodec;
    _audioCodec = audioCodec;
    _videoBitrate = videoBitrate;
    _audioBitrate = audioBitrate;

    // Disable audio channels when no audio codec is specified
    if (audioCodec.empty())
    {
        _audioChannels = 0;
        _audioTracks.clear();
    }
    else if (_audioChannels == 0)
    {
        _audioChannels = 2; // Restore default if it was cleared from a previous run
    }

    MLOGINFO("  Mode: %s", _videoEnabled ? "Video+Audio" : "Audio-Only");
    if (_videoEnabled)
    {
        MLOGINFO("  Video: codec=%s, bitrate=%u kbps", videoCodec.c_str(), videoBitrate);
    }
    MLOGINFO("  Audio: codec=%s, bitrate=%u kbps", audioCodec.c_str(), audioBitrate);

    // Store configuration (normalized; ensures the destination directory exists)
    _outputFilename = PrepareOutputPath(filename, _lastRecordingError);
    if (_outputFilename.empty())
    {
        MLOGERROR("RecordingManager::StartRecording - %s", _lastRecordingError.c_str());
        return false;
    }

    PrepareVideoGeometry();

    if (_videoEnabled && HasFixedOutput())
    {
        std::string codecKey = videoCodec;
        std::transform(codecKey.begin(), codecKey.end(), codecKey.begin(), ::tolower);
        if (codecKey != "h264" && codecKey != "h.264" && codecKey != "avc" && codecKey != "h265" &&
            codecKey != "h.265" && codecKey != "hevc")
        {
            _lastRecordingError = "The " + _outputProfile + " output profile takes H.264 or H.265 only (got '" +
                                  videoCodec + "')";
            MLOGERROR("RecordingManager::StartRecording - %s", _lastRecordingError.c_str());
            return false;
        }

        // The file is the fixed frame, whatever the picture is; the picture is scaled into it per frame
        _videoWidth = _outputWidth;
        _videoHeight = _outputHeight;
        if (_videoBitrate == 0)
            _videoBitrate = RecordingProfileCollection::getProfileById(_outputProfile).defaultBitrate;
        _outputScaler.Reset();
    }

    if (_videoEnabled)
    {
        const char* regionStr = "full frame";
        if (_captureRegion == VideoCaptureRegion::MainScreen)
            regionStr = "screen only";
        else if (_captureRegion == VideoCaptureRegion::Viewport)
            regionStr = "viewport";
        MLOGINFO("  Resolution: %ux%u @ %.2f fps (%s, scale %ux)", _videoWidth, _videoHeight, _videoFrameRate,
                 regionStr, _scaleFactor);
    }
    MLOGINFO("  Audio: %u Hz, %u channels", _audioSampleRate, _audioChannels);

    // Setup default single-track configuration if audio is enabled and no tracks configured
    if (!audioCodec.empty() && _audioTracks.empty())
    {
        AudioTrackConfig defaultTrack;
        defaultTrack.name = "Master Audio";
        defaultTrack.source = _selectedSource;
        defaultTrack.codec = audioCodec;
        defaultTrack.bitrate = audioBitrate > 0 ? audioBitrate : 192;
        _audioTracks.push_back(defaultTrack);
    }

    MLOGINFO("  Audio tracks: %zu", _audioTracks.size());

    // Serialize encoder (re)creation against the capture path
    std::lock_guard<std::mutex> lock(_captureMutex);

    // Initialize encoder
    if (!InitializeEncoder())
    {
        MLOGERROR("RecordingManager::StartRecording - Failed to initialize encoder: %s", _lastRecordingError.c_str());
        return false;
    }

    // Reset counters
    _emulatedFrameCount = 0;
    _emulatedAudioSampleCount = 0;
    _emulatedVideoTime = 0.0;
    _stats = RecordingStats();
    _frameTimestamps.clear();
    _frameTimestampIndex = 0;
    _wallClockStart = Clock::now();
    _wallClockPausedTotal = Clock::duration::zero();

    // Start recording
    _isRecording = true;
    _isPaused = false;

    // Track which emulator instance we're recording on, so the global
    // NC_EMULATOR_STATE_CHANGE handler can ignore stops from other instances
    if (_context && _context->pEmulator)
        _recordingEmulatorId = _context->pEmulator->GetId();

    // Derive recording type from mode and audio track configuration
    _activeRecordingType = RecordingType::VideoAudio;
    if (_recordingMode == RecordingMode::AudioOnly || !_videoEnabled)
        _activeRecordingType = RecordingType::Audio;
    else if (_audioTracks.empty())
        _activeRecordingType = RecordingType::Video;

    // Post notification for HUD indicator and UI sync
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_RECORDING_STATE,
        new RecordingStatePayload(_recordingEmulatorId, true, _outputFilename, _activeRecordingType));

    MLOGINFO("RecordingManager::StartRecording - Recording started successfully");
    return true;
}

bool RecordingManager::StartRecordingEx(const std::string& filename)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::StartRecordingEx - Already recording, stop current recording first");
        return false;
    }

    MLOGINFO("RecordingManager::StartRecordingEx - Starting recording to '%s'", filename.c_str());
    MLOGINFO("  Mode: %s", GetRecordingModeString(_recordingMode));
    MLOGINFO("  Video: %s", _videoEnabled ? "ENABLED" : "DISABLED");
    MLOGINFO("  Audio tracks: %zu", _audioTracks.size());

    // Store configuration (normalized; ensures the destination directory exists)
    _outputFilename = PrepareOutputPath(filename, _lastRecordingError);
    if (_outputFilename.empty())
    {
        MLOGERROR("RecordingManager::StartRecordingEx - %s", _lastRecordingError.c_str());
        return false;
    }

    PrepareVideoGeometry();

    if (_videoEnabled)
    {
        MLOGINFO("  Video: %s, %ux%u @ %.2f fps, %u kbps", _videoCodec.c_str(), _videoWidth, _videoHeight,
                 _videoFrameRate, _videoBitrate);
    }

    // Log audio track configuration
    for (size_t i = 0; i < _audioTracks.size(); i++)
    {
        const AudioTrackConfig& track = _audioTracks[i];
        MLOGINFO("  Track %zu: %s [%s, %u kbps]", i, track.name.c_str(), track.codec.c_str(), track.bitrate);
    }

    // Serialize encoder (re)creation against the capture path
    std::lock_guard<std::mutex> lock(_captureMutex);

    // Initialize encoder
    if (!InitializeEncoder())
    {
        MLOGERROR("RecordingManager::StartRecordingEx - Failed to initialize encoder");
        return false;
    }

    // Reset counters
    _emulatedFrameCount = 0;
    _emulatedAudioSampleCount = 0;
    _emulatedVideoTime = 0.0;
    _stats = RecordingStats();
    _wallClockStart = Clock::now();
    _wallClockPausedTotal = Clock::duration::zero();

    // Start recording
    _isRecording = true;
    _isPaused = false;

    // Track which emulator instance we're recording on
    if (_context && _context->pEmulator)
        _recordingEmulatorId = _context->pEmulator->GetId();

    // Derive recording type from mode and audio track configuration
    _activeRecordingType = RecordingType::VideoAudio;
    if (_recordingMode == RecordingMode::AudioOnly || !_videoEnabled)
        _activeRecordingType = RecordingType::Audio;
    else if (_audioTracks.empty())
        _activeRecordingType = RecordingType::Video;

    // Post notification for HUD indicator and UI sync
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_RECORDING_STATE,
        new RecordingStatePayload(_recordingEmulatorId, true, _outputFilename, _activeRecordingType));

    MLOGINFO("RecordingManager::StartRecordingEx - Recording started successfully");
    return true;
}

bool RecordingManager::StartRecordingWithEncoder(const std::string& filename, std::unique_ptr<EncoderBase> encoder)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::StartRecordingWithEncoder - Already recording, stop current recording first");
        return false;
    }

    if (!encoder)
    {
        _lastRecordingError = "No encoder provided";
        MLOGERROR("RecordingManager::StartRecordingWithEncoder - %s", _lastRecordingError.c_str());
        return false;
    }

    MLOGINFO("RecordingManager::StartRecordingWithEncoder - Starting recording to '%s' with %s",
             filename.c_str(), encoder->GetDisplayName().c_str());

    // Prepare output path
    _outputFilename = PrepareOutputPath(filename, _lastRecordingError);
    if (_outputFilename.empty())
    {
        MLOGERROR("RecordingManager::StartRecordingWithEncoder - %s", _lastRecordingError.c_str());
        return false;
    }

    // Serialize encoder (re)creation against the capture path
    std::lock_guard<std::mutex> lock(_captureMutex);

    PrepareVideoGeometry();

    // Build encoder config
    EncoderConfig config;
    config.videoWidth = _videoWidth;
    config.videoHeight = _videoHeight;
    config.frameRate = _videoFrameRate;
    config.audioSampleRate = _audioSampleRate;
    config.audioChannels = _audioChannels;

    // Start the custom encoder
    if (!encoder->Start(_outputFilename, config))
    {
        _lastRecordingError = encoder->GetLastError();
        if (_lastRecordingError.empty())
            _lastRecordingError = "Encoder failed to start";
        MLOGERROR("RecordingManager::StartRecordingWithEncoder - %s", _lastRecordingError.c_str());
        return false;
    }

    // Add to active encoders
    _activeEncoders.clear();
    _activeEncoders.push_back(std::move(encoder));

    // Reset counters
    _emulatedFrameCount = 0;
    _emulatedAudioSampleCount = 0;
    _emulatedVideoTime = 0.0;
    _stats = RecordingStats();
    _wallClockStart = Clock::now();
    _wallClockPausedTotal = Clock::duration::zero();

    // Start recording
    _isRecording = true;
    _isPaused = false;

    // Track which emulator instance we're recording on
    if (_context && _context->pEmulator)
        _recordingEmulatorId = _context->pEmulator->GetId();

    // Derive recording type from mode and audio track configuration
    _activeRecordingType = RecordingType::VideoAudio;
    if (_recordingMode == RecordingMode::AudioOnly || !_videoEnabled)
        _activeRecordingType = RecordingType::Audio;
    else if (_audioTracks.empty())
        _activeRecordingType = RecordingType::Video;

    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_RECORDING_STATE,
        new RecordingStatePayload(_recordingEmulatorId, true, _outputFilename, _activeRecordingType));

    MLOGINFO("RecordingManager::StartRecordingWithEncoder - Recording started successfully");
    return true;
}

void RecordingManager::StopRecording()
{
    if (!_isRecording)
    {
        MLOGWARNING("RecordingManager::StopRecording - Not currently recording");
        return;
    }

    MLOGINFO("RecordingManager::StopRecording - Stopping recording");

    // Wait for any in-flight CaptureFrame/CaptureAudio to finish, then stop
    // accepting new frames BEFORE finalizing (closing) the encoders
    std::lock_guard<std::mutex> lock(_captureMutex);

    std::string stoppedEmuId = _recordingEmulatorId;
    std::string savedPath = _outputFilename;

    _isRecording = false;
    _isPaused = false;
    _recordingEmulatorId.clear();

    // Compute final wall clock duration
    auto wallNow = Clock::now();
    auto wallElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        wallNow - _wallClockStart - _wallClockPausedTotal).count();
    _stats.recordedDuration = static_cast<double>(wallElapsed) / 1000.0;

    MLOGINFO("  Frames recorded: %llu", _stats.framesRecorded);
    MLOGINFO("  Audio samples: %llu", _stats.audioSamplesRecorded);
    MLOGINFO("  Duration: %.2f seconds (wall clock)", _stats.recordedDuration);

    // Finalize encoder and close output file
    FinalizeEncoder();

    // Post stop notification with the same recording type used at start
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_RECORDING_STATE,
        new RecordingStatePayload(stoppedEmuId, false, savedPath, _activeRecordingType));

    MLOGINFO("RecordingManager::StopRecording - Recording stopped, output saved to '%s'", _outputFilename.c_str());
}

void RecordingManager::PauseRecording()
{
    if (!_isRecording)
    {
        MLOGWARNING("RecordingManager::PauseRecording - Not currently recording");
        return;
    }

    if (_isPaused)
    {
        MLOGWARNING("RecordingManager::PauseRecording - Already paused");
        return;
    }

    MLOGINFO("RecordingManager::PauseRecording - Pausing recording");
    _isPaused = true;
    _wallClockPauseStart = Clock::now();

    // Post pause notification for HUD indicator
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_RECORDING_STATE,
        new RecordingStatePayload(_recordingEmulatorId, true, _outputFilename, _activeRecordingType, true));
}

void RecordingManager::ResumeRecording()
{
    if (!_isRecording)
    {
        MLOGWARNING("RecordingManager::ResumeRecording - Not currently recording");
        return;
    }

    if (!_isPaused)
    {
        MLOGWARNING("RecordingManager::ResumeRecording - Not paused");
        return;
    }

    MLOGINFO("RecordingManager::ResumeRecording - Resuming recording");
    _isPaused = false;
    _wallClockPausedTotal += Clock::now() - _wallClockPauseStart;

    // Post resume notification for HUD indicator
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_RECORDING_STATE,
        new RecordingStatePayload(_recordingEmulatorId, true, _outputFilename, _activeRecordingType, false));
}

/// endregion </Recording control>

/// region <Frame/Audio capture>

void RecordingManager::CaptureFrame(const FramebufferDescriptor& nativeFramebuffer)
{
    // TTD silent-replay suppression (parent TDD §8.2 + Appendix C).
    // Recording must not capture frames traversed during replay — those
    // frames are historical, not user-visible output. The replay engine
    // may run many frames per seek; capturing them would corrupt the
    // recording's timeline and burn encoder resources.
    if (_context && _context->ttdReplayActive)
        return;

    // Cheap unlocked pre-check (the mainloop calls this every frame)
    if (!IsRecording())
    {
        return;
    }

    // Serialize against StopRecording closing the encoders mid-frame
    std::lock_guard<std::mutex> lock(_captureMutex);
    if (!IsRecording())
    {
        return;
    }

    // A ZX-Poly master records the group's composed frame (see ComposedFrame)
    FramebufferDescriptor composedFramebuffer = nativeFramebuffer;
    const bool composed = ComposedFrame(_composedSnapshot) && !_composedSnapshot.pixels.empty();
    if (composed)
    {
        composedFramebuffer.width = _composedSnapshot.geometry.width;
        composedFramebuffer.height = _composedSnapshot.geometry.height;
        composedFramebuffer.memoryBuffer = _composedSnapshot.pixels.data();
        composedFramebuffer.memoryBufferSize = _composedSnapshot.pixels.size();
    }
    const FramebufferDescriptor& framebuffer = composed ? composedFramebuffer : nativeFramebuffer;

    // Calculate presentation timestamp based on real wall-clock elapsed time for VideoWall/real-time capture
    // or emulated frame count for cycle-accurate single-emulator capture
    double timestamp = 0.0;
    double frameDuration = 0.0;
    if (_useRealTimeClock || !_context)
    {
        auto wallNow = Clock::now();
        auto wallElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            wallNow - _wallClockStart - _wallClockPausedTotal).count();
        timestamp = static_cast<double>(wallElapsedMs) / 1000.0;
    }
    else
    {
        // Calculate timestamp from actual T-states per frame, not hardcoded frame rate
        // This ensures audio/video sync regardless of which machine model is emulated
        // (Pentagon runs at ~48.83 fps, not 50 fps like ZX Spectrum 48K/128K).
        // The frames are summed one by one: the frame length may change while
        // recording (Sprinter codes #2C / #2D), and the timestamps must only grow
        timestamp = _emulatedVideoTime;
        uint32_t tstatesPerFrame = _context->config.frame;
        if (tstatesPerFrame > 0)
            frameDuration = static_cast<double>(tstatesPerFrame) / static_cast<double>(CPU_CLOCK_RATE);
        else if (_videoFrameRate > 0)
            frameDuration = 1.0 / _videoFrameRate;
    }

    // Crop framebuffer when requested (MainScreen or Viewport modes)
    const FramebufferDescriptor* toEncode = &framebuffer;
    FramebufferDescriptor cropped;
    FramebufferDescriptor stretched;
    FramebufferDescriptor fitted;
    if (_captureRegion == VideoCaptureRegion::MainScreen && _context->pScreen && framebuffer.memoryBuffer)
    {
        // The frame's working window as it is now (the geometry every screenshot uses): it moves with the guest's
        // video mode, like the TS-Conf graphics window. The start window only stands in when the machine cannot
        // tell. The picture is fitted into the file's size below
        PictureRect window{_mainScreenX, _mainScreenY, _mainScreenWidth, _mainScreenHeight};
        const PictureRect current = _context->pScreen->DescribeCurrentFrame().screenWindow;
        if (current.width > 0 && current.height > 0)
            window = current;

        if (window.width > 0 && window.height > 0 &&
            static_cast<uint32_t>(window.x) + window.width <= framebuffer.width &&
            static_cast<uint32_t>(window.y) + window.height <= framebuffer.height)
        {
            size_t rowBytes = static_cast<size_t>(window.width) * 4;
            _cropBuffer.resize(rowBytes * window.height);

            const uint8_t* src = framebuffer.memoryBuffer +
                (static_cast<size_t>(window.y) * framebuffer.width + window.x) * 4;
            for (uint16_t y = 0; y < window.height; y++)
            {
                memcpy(_cropBuffer.data() + y * rowBytes, src, rowBytes);
                src += static_cast<size_t>(framebuffer.width) * 4;
            }

            cropped.videoMode = framebuffer.videoMode;
            cropped.width = window.width;
            cropped.height = window.height;
            cropped.memoryBuffer = _cropBuffer.data();
            cropped.memoryBufferSize = _cropBuffer.size();
            toEncode = &cropped;
        }
    }
    else if (_captureRegion == VideoCaptureRegion::Viewport && framebuffer.memoryBuffer)
    {
        // Use viewport crop offsets captured at recording start
        uint16_t croppedWidth = framebuffer.width - _viewportCropLeft - _viewportCropRight;
        uint16_t croppedHeight = framebuffer.height - _viewportCropTop - _viewportCropBottom;

        if (croppedWidth > 0 && croppedHeight > 0 &&
            _viewportCropLeft + croppedWidth <= framebuffer.width &&
            _viewportCropTop + croppedHeight <= framebuffer.height)
        {
            size_t rowBytes = static_cast<size_t>(croppedWidth) * 4;
            _cropBuffer.resize(rowBytes * croppedHeight);

            const uint8_t* src = framebuffer.memoryBuffer +
                (static_cast<size_t>(_viewportCropTop) * framebuffer.width + _viewportCropLeft) * 4;
            for (uint16_t y = 0; y < croppedHeight; y++)
            {
                memcpy(_cropBuffer.data() + y * rowBytes, src, rowBytes);
                src += static_cast<size_t>(framebuffer.width) * 4;
            }

            cropped.videoMode = framebuffer.videoMode;
            cropped.width = croppedWidth;
            cropped.height = croppedHeight;
            cropped.memoryBuffer = _cropBuffer.data();
            cropped.memoryBufferSize = _cropBuffer.size();
            toEncode = &cropped;
        }
    }

    // The recording must show what the user sees: each frame becomes the picture DisplayGeometry names for it (a
    // TS-Conf's fat pixels at half height are doubled, an ATM's 640 wide hi-res grows to the CRT's shape, a Spectrum
    // frame stays as it is). Frames without a video mode are left alone: the video wall's grab, and a video card's
    // picture (the FT812 of the TS-Conf VDAC2: VGA modes, square pixels of their own)
    const bool external = !composed && _context && _context->pScreen && _context->pScreen->IsExternalPictureActive();
    if (toEncode->memoryBuffer && _context && toEncode->videoMode != M_NUL)
    {
        const DisplayGeometry::Size shown = DisplayGeometry::Picture(toEncode->width, toEncode->height, _pictureAspect);
        if (shown.width != toEncode->width || shown.height != toEncode->height)
        {
            _aspectBuffer.resize(static_cast<size_t>(shown.width) * shown.height * 4);
            DisplayGeometry::StretchNearest(toEncode->memoryBuffer, toEncode->width, toEncode->height, _aspectBuffer.data(),
                                            shown.width, shown.height);
            stretched = *toEncode;
            stretched.width = shown.width;
            stretched.height = shown.height;
            stretched.memoryBuffer = _aspectBuffer.data();
            stretched.memoryBufferSize = _aspectBuffer.size();
            toEncode = &stretched;
        }
    }

    // A file keeps the size it started with: a picture of another size (the TS-Conf V_CONFIG windows, the Pentagon
    // overscan toggle, a Profi switching to hi-res, the VDAC2 switching to its FT812 picture and back) is scaled into
    // it with its aspect kept, never cut and never dropped
    bool deliveredToEncoder = false;  // the frame went into the encoder's own buffer (zero-copy)
    if (HasFixedOutput())
    {
        // Fixed output frame (4K, 1080p...): the picture fitted into it - as large as it can be with its aspect kept,
        // nearest sampling. An encoder that lends its own buffer (the hardware encoder's pixel buffer, the ffmpeg
        // queue slot) gets the picture written straight into it: the 33 MB 4K frame is built once and never copied.
        // Any other encoder takes one pass into a reused buffer and the usual hand-over
        EncoderBase* lender = _activeEncoders.size() == 1 ? _activeEncoders.front().get() : nullptr;
        FrameTarget target;
        FrameTargetResult lent = FrameTargetResult::Unsupported;
        if (lender && lender->IsRecording() && toEncode->memoryBuffer && lender->TakesSourcePicture())
        {
            // The encoder builds the frame (ffmpeg: the source picture, 0.4 MB, instead of 33 MB at 4K), any size
            lender->OnVideoFrame(*toEncode, timestamp);
            deliveredToEncoder = true;
        }
        else if (lender && lender->IsRecording() && toEncode->memoryBuffer)
            lent = lender->AcquireFrameTarget(_outputWidth, _outputHeight, target);

        if (lent == FrameTargetResult::Ready)
        {
            // The encoder's own layout: packed (B,G,R,A or R,G,B,A) or NV12 (the NVENC input). The color conversion
            // of NV12 runs once per source pixel inside the scaler
            // A packed buffer that already holds this layout's bars (the pool hands the same buffers round) gets
            // the picture only
            const uint64_t layoutKey = (static_cast<uint64_t>(toEncode->width) << 48) ^
                                       (static_cast<uint64_t>(toEncode->height) << 32) ^
                                       (static_cast<uint64_t>(_outputWidth) << 16) ^ _outputHeight ^
                                       (target.swapRedBlue ? 1ull << 63 : 0);
            const bool scaled = target.format == FrameTargetFormat::Nv12
                ? FrameScaler::ScaleIntoNv12(toEncode->memoryBuffer, toEncode->width, toEncode->height, target.data,
                                             target.stride, target.uv, target.uvStride, _outputWidth, _outputHeight)
                : FrameScaler::ScaleInto(toEncode->memoryBuffer, toEncode->width, toEncode->height, target.data,
                                         target.stride, _outputWidth, _outputHeight, target.swapRedBlue,
                                         target.layoutKey == layoutKey);
            if (scaled)
            {
                target.layoutKey = target.format == FrameTargetFormat::Packed32 ? layoutKey : 0;
                lender->SubmitFrameTarget(target, timestamp);
                deliveredToEncoder = true;
            }
            else
            {
                lender->ReleaseFrameTarget(target);  // not delivered: the plain path below takes the frame
            }
        }
        else if (lent == FrameTargetResult::Dropped)
        {
            deliveredToEncoder = true;  // the encoder takes no frame now: nothing to hand over, the clock goes on
        }

        if (!deliveredToEncoder && toEncode->memoryBuffer &&
            (toEncode->width != _outputWidth || toEncode->height != _outputHeight))
        {
            const uint8_t* scaled = _outputScaler.Scale(toEncode->memoryBuffer, toEncode->width, toEncode->height,
                                                        _outputWidth, _outputHeight);
            if (!scaled)
                return;
            fitted = *toEncode;
            fitted.width = static_cast<uint16_t>(_outputWidth);
            fitted.height = static_cast<uint16_t>(_outputHeight);
            fitted.memoryBuffer = const_cast<uint8_t*>(scaled);
            fitted.memoryBufferSize = _outputScaler.OutputSize();
            toEncode = &fitted;
        }
    }
    else if (_context && (toEncode->videoMode != M_NUL || external) && toEncode->memoryBuffer &&
             (_captureRegion == VideoCaptureRegion::MainScreen || _stats.framesRecorded > 0))
    {
        // The file's size: the one it started with (MainScreen: the size its window had at the start)
        const uint32_t fileWidth = _stats.framesRecorded > 0 ? _encodedWidth : _videoWidth;
        const uint32_t fileHeight = _stats.framesRecorded > 0 ? _encodedHeight : _videoHeight;
        if (fileWidth > 0 && fileHeight > 0 && (toEncode->width != fileWidth || toEncode->height != fileHeight))
        {
            FitPicture(toEncode->memoryBuffer, toEncode->width, toEncode->height, fileWidth, fileHeight, _fitBuffer);
            fitted = *toEncode;
            fitted.width = static_cast<uint16_t>(fileWidth);
            fitted.height = static_cast<uint16_t>(fileHeight);
            fitted.memoryBuffer = _fitBuffer.data();
            fitted.memoryBufferSize = _fitBuffer.size();
            toEncode = &fitted;
        }
    }

    // One picture size per file (a lent buffer is always the file's size)
    if (deliveredToEncoder)
    {
        // nothing to check or hand over
    }
    else if (_stats.framesRecorded == 0)
    {
        _encodedWidth = toEncode->width;
        _encodedHeight = toEncode->height;
        _sizeChangeLogged = false;
    }
    else if (toEncode->width != _encodedWidth || toEncode->height != _encodedHeight)
    {
        if (!_sizeChangeLogged)
        {
            _sizeChangeLogged = true;
            MLOGWARNING("Recording: the picture changed from %ux%u to %ux%u - frames of the new size are not "
                        "recorded into this file", _encodedWidth, _encodedHeight, toEncode->width, toEncode->height);
        }
        return;
    }

    // Encode video frame
    if (!deliveredToEncoder)
        EncodeVideoFrame(*toEncode, timestamp);

    // Update statistics
    _stats.framesRecorded++;

    // Wall clock duration (real elapsed time, excluding pauses)
    auto wallNow = Clock::now();
    auto wallElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        wallNow - _wallClockStart - _wallClockPausedTotal).count();
    _stats.recordedDuration = static_cast<double>(wallElapsed) / 1000.0;
    _stats.emulatedDuration = timestamp;

    // Rolling FPS: track frame timestamps in a ring buffer
    size_t maxFrames = static_cast<size_t>(_fpsWindowSeconds * 60.0); // ~60fps max
    if (_frameTimestamps.size() < maxFrames)
    {
        _frameTimestamps.push_back(wallNow);
    }
    else
    {
        _frameTimestamps[_frameTimestampIndex] = wallNow;
        _frameTimestampIndex = (_frameTimestampIndex + 1) % maxFrames;
    }

    // Calculate FPS over the window
    if (_frameTimestamps.size() >= 2)
    {
        auto windowStart = wallNow - std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(_fpsWindowSeconds));
        size_t framesInWindow = 0;
        Clock::time_point oldest = wallNow;
        for (const auto& ts : _frameTimestamps)
        {
            if (ts >= windowStart)
            {
                framesInWindow++;
                if (ts < oldest)
                    oldest = ts;
            }
        }
        if (framesInWindow > 1)
        {
            double windowDuration = std::chrono::duration<double>(wallNow - oldest).count();
            if (windowDuration > 0.01)
                _stats.recentFps = static_cast<double>(framesInWindow - 1) / windowDuration;
        }
    }

    // Update file size from encoder (throttled — every 25 frames / 0.5s to avoid stat() overhead)
    if (_stats.framesRecorded % 25 == 0)
    {
        for (auto& encoder : _activeEncoders)
        {
            if (encoder)
            {
                _stats.outputFileSize = encoder->GetOutputFileSize();
                break; // Single encoder for now
            }
        }
    }

    _emulatedFrameCount++;
    _emulatedVideoTime += frameDuration;
}

void RecordingManager::CaptureAudio(const int16_t* samples, size_t sampleCount)
{
    // TTD replay: the frames are history, not output (as CaptureFrame; FR-20)
    if (_context && _context->ttdReplayActive)
        return;

    // Cheap unlocked pre-check
    if (!IsRecording() || _audioTracks.empty())
    {
        return;
    }

    // Serialize against StopRecording closing the encoders mid-write
    std::lock_guard<std::mutex> lock(_captureMutex);
    if (!IsRecording() || _audioTracks.empty())
    {
        return;
    }

    // Calculate presentation timestamp based on emulated sample count (accounting for channels)
    double timestamp = static_cast<double>(_emulatedAudioSampleCount / _audioChannels) / _audioSampleRate;

    // Encode audio samples
    EncodeAudioSamples(samples, sampleCount, timestamp);

    // Update statistics
    _stats.audioSamplesRecorded += sampleCount;
    _emulatedAudioSampleCount += sampleCount;
}

/// endregion </Frame/Audio capture>

/// region <Configuration>

void RecordingManager::SetRecordingMode(RecordingMode mode)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SetRecordingMode - Cannot change mode while recording");
        return;
    }

    _recordingMode = mode;
    MLOGINFO("RecordingManager::SetRecordingMode - Mode set to %s", GetRecordingModeString(mode));
    NotifyReadoutsChanged(_context, "recording.mode");
}

void RecordingManager::SetVideoEnabled(bool enabled)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SetVideoEnabled - Cannot change while recording");
        return;
    }

    _videoEnabled = enabled;
    MLOGINFO("RecordingManager::SetVideoEnabled - Video %s", enabled ? "ENABLED" : "DISABLED");
}

void RecordingManager::SetVideoResolution(uint32_t width, uint32_t height)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SetVideoResolution - Cannot change resolution while recording");
        return;
    }

    _videoWidth = width;
    _videoHeight = height;
    _videoSizeExplicit = width != 0 && height != 0;  // 0x0 = derive from the screen and region at every start

    MLOGINFO("RecordingManager::SetVideoResolution - Resolution set to %ux%u", width, height);
}

void RecordingManager::SetVideoFrameRate(float fps)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SetVideoFrameRate - Cannot change frame rate while recording");
        return;
    }

    _videoFrameRate = fps;

    MLOGINFO("RecordingManager::SetVideoFrameRate - Frame rate set to %.2f fps", fps);
}

void RecordingManager::SetVideoCodec(const std::string& codec)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SetVideoCodec - Cannot change codec while recording");
        return;
    }

    _videoCodec = codec;
    MLOGINFO("RecordingManager::SetVideoCodec - Video codec set to %s", codec.c_str());
}

void RecordingManager::SetVideoBitrate(uint32_t kbps)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SetVideoBitrate - Cannot change bitrate while recording");
        return;
    }

    _videoBitrate = kbps;
    MLOGINFO("RecordingManager::SetVideoBitrate - Video bitrate set to %u kbps", kbps);
}

void RecordingManager::SetAudioSampleRate(uint32_t sampleRate)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SetAudioSampleRate - Cannot change sample rate while recording");
        return;
    }

    _audioSampleRate = sampleRate;

    MLOGINFO("RecordingManager::SetAudioSampleRate - Sample rate set to %u Hz", sampleRate);
}

void RecordingManager::AddAudioTrack(const AudioTrackConfig& config)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::AddAudioTrack - Cannot add tracks while recording");
        return;
    }

    _audioTracks.push_back(config);
    MLOGINFO("RecordingManager::AddAudioTrack - Added track '%s' (source: %s)", config.name.c_str(),
             GetAudioSourceName(config.source));
}

void RecordingManager::RemoveAudioTrack(size_t index)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::RemoveAudioTrack - Cannot remove tracks while recording");
        return;
    }

    if (index >= _audioTracks.size())
    {
        MLOGWARNING("RecordingManager::RemoveAudioTrack - Invalid track index %zu", index);
        return;
    }

    MLOGINFO("RecordingManager::RemoveAudioTrack - Removed track '%s'", _audioTracks[index].name.c_str());
    _audioTracks.erase(_audioTracks.begin() + index);
}

void RecordingManager::ClearAudioTracks()
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::ClearAudioTracks - Cannot clear tracks while recording");
        return;
    }

    _audioTracks.clear();
    MLOGINFO("RecordingManager::ClearAudioTracks - All audio tracks cleared");
}

void RecordingManager::SelectAudioSource(AudioSourceType source)
{
    if (_isRecording)
    {
        MLOGWARNING("RecordingManager::SelectAudioSource - Cannot change source while recording");
        return;
    }

    _selectedSource = source;
    MLOGINFO("RecordingManager::SelectAudioSource - Selected source: %s", GetAudioSourceName(source));
}

/// endregion </Configuration>

/// region <Encoder interface>

bool RecordingManager::InitializeEncoder()
{
    _lastRecordingError.clear();
    MLOGINFO("RecordingManager::InitializeEncoder - Selecting encoder for codec '%s'", _videoCodec.c_str());

    // Build EncoderConfig from current RecordingManager state
    EncoderConfig config;
    config.videoWidth = _videoWidth;
    config.videoHeight = _videoHeight;
    config.frameRate = _videoFrameRate;
    config.videoBitrate = _videoBitrate;
    config.videoCodec = _videoCodec;
    config.audioSampleRate = _audioSampleRate;
    config.audioChannels = _audioChannels;
    config.audioBitrate = _audioBitrate > 0 ? _audioBitrate : 192;
    config.audioCodec = _audioCodec;
    config.qualityPreset = _qualityPreset;
    config.ffmpegPath = _ffmpegPath;
    config.captureRegion = _captureRegion;
    config.scaleFactor = HasFixedOutput() ? 1 : _scaleFactor;
    config.fixedOutput = HasFixedOutput();
    // Auto: the process's default (EncoderConfig::HardwareDefault, false in the test programs)
    config.useHardwareAccel = _acceleration == EncoderAcceleration::Hardware ||
                              (_acceleration == EncoderAcceleration::Auto && EncoderConfig::HardwareDefault());

    // Determine container from filename extension
    size_t dotPos = _outputFilename.rfind('.');
    if (dotPos != std::string::npos)
    {
        config.container = _outputFilename.substr(dotPos + 1);
        std::transform(config.container.begin(), config.container.end(), config.container.begin(), ::tolower);
    }

    // Clear any existing encoders
    _activeEncoders.clear();

    // Normalize codec for GIF check
    std::string codecLower = _videoCodec;
    std::transform(codecLower.begin(), codecLower.end(), codecLower.begin(), ::tolower);

    // ====================================================================
    // Dispatch based on selected backend
    // ====================================================================
    // GIF is always handled natively regardless of backend choice
    if (codecLower == "gif" || config.container == "gif")
    {
        MLOGINFO("  Trying GIFEncoder (native)");
        auto gifEncoder = std::make_unique<GIFEncoder>();
        if (gifEncoder->Start(_outputFilename, config))
        {
            _activeEncoders.push_back(std::move(gifEncoder));
            _realtimeCapable = true;
            MLOGINFO("  GIFEncoder started successfully");
            return true;
        }
        std::string gifErr = gifEncoder->GetLastError();
        MLOGERROR("  GIFEncoder failed: %s", gifErr.c_str());
        _lastRecordingError = "GIF encoder failed: " + (gifErr.empty() ? "unknown error" : gifErr)
            + " | Output: " + _outputFilename
            + " | Resolution: " + std::to_string(config.videoWidth) + "x" + std::to_string(config.videoHeight);
        return false;
    }

    // Determine which single backend to use (NO fallback allowed)
    EncoderBackend backend = _encoderBackend;

    // Auto: pick one based on availability — native first if available and compatible
    if (backend == EncoderBackend::Auto)
    {
        if (_acceleration == EncoderAcceleration::Software ||
            (_acceleration == EncoderAcceleration::Auto && !EncoderConfig::HardwareDefault()))
        {
            // The native encoders are the GPU ones: software means ffmpeg's libx264 / libx265
            backend = EncoderBackend::FFmpeg;
        }
        else if (PlatformEncoderFactory::isNativeAvailable())
        {
            // Check if native supports this codec/container/audio combination
            std::string audioLower = config.audioCodec;
            std::transform(audioLower.begin(), audioLower.end(), audioLower.begin(), ::tolower);

            bool nativeCompatible = (config.container == "mp4" || config.container == "mov")
                && (codecLower == "h264" || codecLower == "h265" || codecLower == "hevc")
                && (config.audioChannels == 0 || audioLower.empty() || audioLower == "aac");
            backend = nativeCompatible ? EncoderBackend::Native : EncoderBackend::FFmpeg;
        }
        else
        {
            backend = EncoderBackend::FFmpeg;
        }
    }

    MLOGINFO("  Selected backend: %s",
             backend == EncoderBackend::Native ? "Native" : "FFmpeg");

    // ====================================================================
    // Native encoder — try once, fail hard
    // ====================================================================
    if (backend == EncoderBackend::Native)
    {
        if (!PlatformEncoderFactory::isNativeAvailable())
        {
            _lastRecordingError = "Native encoder not available on this platform.";
            return false;
        }

        MLOGINFO("  Trying native encoder");
        auto nativeEncoder = PlatformEncoderFactory::createNativeEncoder(config);
        if (!nativeEncoder)
        {
            std::string nativeName = PlatformEncoderFactory::getNativeDisplayName();
            _lastRecordingError = nativeName + " does not support codec '" + _videoCodec
                + "' in container '" + config.container + "'. "
                + nativeName + " supports H.264 and H.265 in MP4/MOV containers.";
            MLOGERROR("  %s", _lastRecordingError.c_str());
            return false;
        }

        if (!nativeEncoder->Start(_outputFilename, config))
        {
            std::string err = nativeEncoder->GetLastError();
            std::string nativeName = PlatformEncoderFactory::getNativeDisplayName();
            _lastRecordingError = nativeName + " encoder failed: "
                + (err.empty() ? "unknown error" : err)
                + " | Codec: " + _videoCodec
                + " | Container: " + config.container
                + " | Resolution: " + std::to_string(config.videoWidth) + "x" + std::to_string(config.videoHeight);
            MLOGERROR("  %s", _lastRecordingError.c_str());
            return false;
        }

        _activeEncoders.push_back(std::move(nativeEncoder));
        _realtimeCapable = true;
        MLOGINFO("  Native encoder started");
        return true;
    }

    // ====================================================================
    // FFmpeg encoder — try once, fail hard
    // ====================================================================
    MLOGINFO("  Trying FFmpegPipeEncoder");

    // Check if ffmpeg is available
    std::string ffmpegPath = FFmpegProbe::findFFmpeg();
    if (ffmpegPath.empty())
    {
        MLOGERROR("  FFmpeg binary not found. Recording cannot proceed.");
        MLOGERROR("  Install ffmpeg: macOS: brew install ffmpeg, Linux: sudo apt install ffmpeg");
        _lastRecordingError = "FFmpeg binary not found on system PATH. "
            + std::string("Install it: macOS 'brew install ffmpeg', Linux 'sudo apt install ffmpeg'. ")
            + "Codec: " + _videoCodec + ", Container: " + config.container;
        return false;
    }

    MLOGINFO("  FFmpeg found at: %s", ffmpegPath.c_str());

    if (_acceleration == EncoderAcceleration::Hardware)
    {
        const FFmpegProbe::HWAccelInfo hw = FFmpegProbe::detectHWAccel(ffmpegPath);
        if (!hw.videoToolbox && !hw.nvenc && !hw.qsv && !hw.vaapi && !hw.amf)
        {
            _lastRecordingError = "Hardware acceleration was requested, but this machine has no GPU encoder "
                                  "(VideoToolbox / NVENC / QuickSync / VA-API / AMF). Use acceleration auto or software.";
            MLOGERROR("  %s", _lastRecordingError.c_str());
            return false;
        }
    }

    auto ffmpegEncoder = std::make_unique<FFmpegPipeEncoder>();
    ffmpegEncoder->setFFmpegPath(ffmpegPath);

    if (ffmpegEncoder->Start(_outputFilename, config))
    {
        // Estimate realtime capability
        FFmpegProbe::HWAccelInfo hwInfo = FFmpegProbe::detectHWAccel(ffmpegPath);
        auto capability = RealtimeEstimator::estimate(config, false,
                                                       hwInfo.videoToolbox,
                                                       hwInfo.nvenc,
                                                       hwInfo.qsv,
                                                       hwInfo.vaapi);

        _realtimeCapable = (capability == RealtimeEstimator::RealtimeCapability::Realtime);

        // Blocking mode: emulation thread waits when the queue is full.
        // - Non-realtime encoders: MUST block, otherwise we'd drop most frames
        // - Realtime encoders: do NOT block — the 60-frame buffer absorbs
        //   frame-to-frame timing variance; blocking would cause micro-stalls
        //   on every slow frame and make playback choppy even though the
        //   encoder keeps up on average
        ffmpegEncoder->setBlocking(!_realtimeCapable);

        _activeEncoders.push_back(std::move(ffmpegEncoder));

        std::string reason = RealtimeEstimator::getReason(config, false);
        if (_realtimeCapable)
        {
            MLOGINFO("  FFmpeg encoder started. Realtime: YES. %s", reason.c_str());
        }
        else
        {
            MLOGWARNING("  FFmpeg encoder started. NON-REALTIME. Emulation will slow to guarantee 50Hz. %s", reason.c_str());
        }

        return true;
    }

    std::string ffmpegErr = ffmpegEncoder->GetLastError();
    MLOGERROR("  FFmpeg encoder failed: %s", ffmpegErr.c_str());
    _lastRecordingError = "FFmpeg encoder failed: " + (ffmpegErr.empty() ? "unknown error" : ffmpegErr)
        + " | FFmpeg path: " + ffmpegPath
        + " | Codec: " + _videoCodec + " (" + config.container + ")"
        + " | Resolution: " + std::to_string(config.videoWidth) + "x" + std::to_string(config.videoHeight)
        + " | Bitrate: " + std::to_string(config.videoBitrate) + "kbps";
    return false;
}

void RecordingManager::FinalizeEncoder()
{
    MLOGINFO("RecordingManager::FinalizeEncoder - Finalizing %zu encoder(s)", _activeEncoders.size());

    for (auto& encoder : _activeEncoders)
    {
        if (encoder)
        {
            encoder->Stop();

            // Update final statistics
            _stats.framesRecorded = encoder->GetFramesEncoded();
            _stats.audioSamplesRecorded = encoder->GetAudioSamplesEncoded();
            _stats.outputFileSize = encoder->GetOutputFileSize();

            // For FFmpeg encoder, log diagnostics
            auto* ffmpegEncoder = dynamic_cast<FFmpegPipeEncoder*>(encoder.get());
            if (ffmpegEncoder)
            {
                std::string diag = ffmpegEncoder->getDiagnostics();
                if (!diag.empty())
                {
                    MLOGDEBUG("  FFmpeg diagnostics:\n%s", diag.c_str());
                }
            }
        }
    }

    _activeEncoders.clear();
}

void RecordingManager::EncodeVideoFrame(const FramebufferDescriptor& framebuffer, double timestamp)
{
    // Dispatch to all active encoders
    for (auto& encoder : _activeEncoders)
    {
        if (encoder && encoder->IsRecording())
        {
            encoder->OnVideoFrame(framebuffer, timestamp);
        }
    }
}

void RecordingManager::EncodeAudioSamples(const int16_t* samples, size_t sampleCount, double timestamp)
{
    // Dispatch to all active encoders
    for (auto& encoder : _activeEncoders)
    {
        if (encoder && encoder->IsRecording())
        {
            encoder->OnAudioSamples(samples, sampleCount, timestamp);
        }
    }
}

/// endregion </Encoder interface>
