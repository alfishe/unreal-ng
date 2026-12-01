// Windows headers must come BEFORE our headers (rpcdce.h's UUID typedef against unreal::UUID)
#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#endif

#include "nvenc_session.h"

#include "nvenc_library.h"

#include <algorithm>
#include <cstring>

// Official FFmpeg nv-codec-headers
#include "nvEncodeAPI.h"

namespace
{
// Zero-init NVENC struct and set version
template <typename T>
T nvencStruct(uint32_t version)
{
    T s;
    memset(&s, 0, sizeof(s));
    s.version = version;
    return s;
}

#if defined(__linux__)
// The CUDA driver API calls the session needs (libcuda.so.1, loaded at run time)
using CUresult = int;
using CUdevice = int;
using CUcontext = void*;
using PFN_cuInit = CUresult (*)(unsigned int);
using PFN_cuDeviceGetCount = CUresult (*)(int*);
using PFN_cuDeviceGet = CUresult (*)(CUdevice*, int);
using PFN_cuCtxCreate = CUresult (*)(CUcontext*, unsigned int, CUdevice);
using PFN_cuCtxDestroy = CUresult (*)(CUcontext);
using PFN_cuCtxPushCurrent = CUresult (*)(CUcontext);
using PFN_cuCtxPopCurrent = CUresult (*)(CUcontext*);
#endif
}  // namespace

using PFN_NvEncodeAPIGetMaxSupportedVersion = NVENCSTATUS(NVENCAPI*)(uint32_t*);
using PFN_NvEncodeAPICreateInstance = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);

struct NvencSession::Impl
{
    nvenclib::Handle api = nullptr;
    void* encoder = nullptr;
    NV_ENCODE_API_FUNCTION_LIST nvenc = {};
    Sink sink;

#ifdef _WIN32
    ID3D11Device* d3dDevice = nullptr;
    ID3D11DeviceContext* d3dContext = nullptr;
#elif defined(__linux__)
    nvenclib::Handle cuda = nullptr;
    CUcontext cuContext = nullptr;
    PFN_cuCtxDestroy cuCtxDestroy = nullptr;
    PFN_cuCtxPushCurrent cuCtxPushCurrent = nullptr;
    PFN_cuCtxPopCurrent cuCtxPopCurrent = nullptr;
#endif

    // Buffer pairs, a ring in submission order. The encoder keeps up to lookaheadDepth + frameIntervalP frames before
    // their output exists (the lookahead, the B-frames waiting for their P frame). After each NV_ENC_SUCCESS the
    // outputs are read down to outputDelay waiting (those older exist); up to frameIntervalP - 1 B-frames then come
    // back NEED_MORE_INPUT in a row, nothing read, so the ring holds outputDelay + frameIntervalP + 1 (NVIDIA's
    // NvEncoder sizes it the same way, ffmpeg's nvenc by its async_depth). With 8 buffers and a lookahead of 8 the
    // oldest output was read before it existed: the lock failed, the frame was lost and its input buffer refilled
    // while the lookahead still used it (the first 8 frames of every recording gone with their IDR, a short one left
    // without moov)
    static constexpr int kMaxBuffers = 32;
    NV_ENC_INPUT_PTR inputBuffers[kMaxBuffers] = {};
    NV_ENC_OUTPUT_PTR outputBuffers[kMaxBuffers] = {};
    int bufferCount = 0;    // Buffers in use: outputDelay + frameIntervalP + 1 (initializeEncoder)
    int outputDelay = 0;    // Outputs left waiting after a SUCCESS: lookaheadDepth + frameIntervalP + 1
    int encodeIdx = 0;      // Next buffer to encode into
    int outputIdx = 0;      // Next buffer to read output from
    int pendingFrames = 0;  // Frames submitted but not yet output
    uint64_t lostOutputs = 0;  // Outputs that could not be read (a failed lock): never expected

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pitch = 0;
    uint32_t frameIdx = 0;
    uint32_t fps = 50;
    bool useHevc = false;

    bool loadApi();
    bool createDevice();
    bool openEncodeSession();
    bool initializeEncoder(const EncoderConfig& config);
    bool createBuffers();
    bool writeOutput();
    bool beginFrame(uint8_t*& bufferData, uint32_t& bufferPitch);
    void abortFrame();
    bool finishFrame(int64_t pts);  // pts < 0: frameIdx * 1000
    void flush();
    void cleanup();

    class Scope;
};

/// The session's CUDA context current on this thread for the duration (Linux; nothing elsewhere). NVENC calls on a
/// CUDA device run in the context the session was opened with; ffmpeg's nvenc pushes it around its calls the same way
class NvencSession::Impl::Scope
{
public:
#if defined(__linux__)
    explicit Scope(Impl& impl) : _impl(impl)
    {
        _pushed = _impl.cuContext && _impl.cuCtxPushCurrent && _impl.cuCtxPushCurrent(_impl.cuContext) == 0;
    }
    ~Scope()
    {
        if (_pushed)
        {
            CUcontext popped = nullptr;
            _impl.cuCtxPopCurrent(&popped);
        }
    }
#else
    explicit Scope(Impl&) {}
#endif
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

#if defined(__linux__)
private:
    Impl& _impl;
    bool _pushed = false;
#endif
};

bool NvencSession::Impl::loadApi()
{
    api = nvenclib::OpenEncodeApi();
    if (!api)
        return false;

    // Check driver version
    auto pfnGetMaxVersion =
        nvenclib::Symbol<PFN_NvEncodeAPIGetMaxSupportedVersion>(api, "NvEncodeAPIGetMaxSupportedVersion");
    uint32_t maxVersion = 0;
    if (!pfnGetMaxVersion || pfnGetMaxVersion(&maxVersion) != NV_ENC_SUCCESS)
        return false;

    uint32_t requiredVersion = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
    if (maxVersion < requiredVersion)
        return false;

    // Get function list
    auto pfnCreateInstance = nvenclib::Symbol<PFN_NvEncodeAPICreateInstance>(api, "NvEncodeAPICreateInstance");
    if (!pfnCreateInstance)
        return false;

    nvenc.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    return pfnCreateInstance(&nvenc) == NV_ENC_SUCCESS;
}

#ifdef _WIN32
bool NvencSession::Impl::createDevice()
{
    // Find NVIDIA adapter
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory)))
        return false;

    IDXGIAdapter1* nvidiaAdapter = nullptr;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++)
    {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (desc.VendorId == 0x10DE && !nvidiaAdapter)  // NVIDIA
            nvidiaAdapter = adapter;
        else
            adapter->Release();
    }
    factory->Release();

    if (!nvidiaAdapter)
        return false;

    // Create D3D11 device
    D3D_FEATURE_LEVEL featureLevel;
    HRESULT hr = D3D11CreateDevice(nvidiaAdapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                    nullptr, 0, D3D11_SDK_VERSION,
                                    &d3dDevice, &featureLevel, &d3dContext);
    nvidiaAdapter->Release();
    return SUCCEEDED(hr) && d3dDevice;
}

bool NvencSession::Impl::openEncodeSession()
{
    auto params = nvencStruct<NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS>(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER);
    params.device = d3dDevice;
    params.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    params.apiVersion = NVENCAPI_VERSION;
    return nvenc.nvEncOpenEncodeSessionEx(&params, &encoder) == NV_ENC_SUCCESS;
}
#elif defined(__linux__)
bool NvencSession::Impl::createDevice()
{
    // A CUDA context on the first CUDA device (the first NVIDIA GPU), popped right away: Scope makes it
    // current around each call
    cuda = nvenclib::OpenCuda();
    auto cuInit = nvenclib::Symbol<PFN_cuInit>(cuda, "cuInit");
    auto cuDeviceGetCount = nvenclib::Symbol<PFN_cuDeviceGetCount>(cuda, "cuDeviceGetCount");
    auto cuDeviceGet = nvenclib::Symbol<PFN_cuDeviceGet>(cuda, "cuDeviceGet");
    auto cuCtxCreate = nvenclib::Symbol<PFN_cuCtxCreate>(cuda, "cuCtxCreate_v2");
    cuCtxDestroy = nvenclib::Symbol<PFN_cuCtxDestroy>(cuda, "cuCtxDestroy_v2");
    cuCtxPushCurrent = nvenclib::Symbol<PFN_cuCtxPushCurrent>(cuda, "cuCtxPushCurrent_v2");
    cuCtxPopCurrent = nvenclib::Symbol<PFN_cuCtxPopCurrent>(cuda, "cuCtxPopCurrent_v2");
    if (!cuInit || !cuDeviceGetCount || !cuDeviceGet || !cuCtxCreate || !cuCtxDestroy || !cuCtxPushCurrent ||
        !cuCtxPopCurrent)
        return false;

    int count = 0;
    CUdevice device = 0;
    if (cuInit(0) != 0 || cuDeviceGetCount(&count) != 0 || count < 1 || cuDeviceGet(&device, 0) != 0)
        return false;
    if (cuCtxCreate(&cuContext, 0, device) != 0)
    {
        cuContext = nullptr;
        return false;
    }
    CUcontext popped = nullptr;
    cuCtxPopCurrent(&popped);
    return true;
}

bool NvencSession::Impl::openEncodeSession()
{
    auto params = nvencStruct<NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS>(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER);
    params.device = cuContext;
    params.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    params.apiVersion = NVENCAPI_VERSION;
    return nvenc.nvEncOpenEncodeSessionEx(&params, &encoder) == NV_ENC_SUCCESS;
}
#else
bool NvencSession::Impl::createDevice()
{
    return false;
}

bool NvencSession::Impl::openEncodeSession()
{
    return false;
}
#endif

bool NvencSession::Impl::initializeEncoder(const EncoderConfig& config)
{
    // Select codec based on config
    std::string codec = config.videoCodec;
    for (auto& ch : codec) ch = static_cast<char>(tolower(ch));
    useHevc = (codec == "h265" || codec == "h.265" || codec == "hevc");
    GUID codecGuid = useHevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
    fps = static_cast<uint32_t>(config.frameRate);

    // Map qualityPreset (0-10) to NVENC presets (P1-P7)
    // P1=fastest/lowest, P7=slowest/best.  Performance degrades and quality
    // improves as we move from P1 to P7.
    GUID presetGuid;
    int q = std::clamp(config.qualityPreset, 0, 10);
    if (q <= 2)
        presetGuid = NV_ENC_PRESET_P1_GUID;
    else if (q <= 4)
        presetGuid = NV_ENC_PRESET_P3_GUID;
    else if (q <= 6)
        presetGuid = NV_ENC_PRESET_P5_GUID;
    else if (q <= 8)
        presetGuid = NV_ENC_PRESET_P6_GUID;
    else
        presetGuid = NV_ENC_PRESET_P7_GUID;

    // Get preset config with HIGH_QUALITY tuning as a starting point.
    // We then override the problematic defaults (temporal filter, rate
    // control) that are designed for natural video, not pixel art.
    auto presetConfig = nvencStruct<NV_ENC_PRESET_CONFIG>(NV_ENC_PRESET_CONFIG_VER);
    presetConfig.presetCfg.version = NV_ENC_CONFIG_VER;

    if (nvenc.nvEncGetEncodePresetConfigEx(encoder, codecGuid, presetGuid,
                                            NV_ENC_TUNING_INFO_HIGH_QUALITY, &presetConfig) != NV_ENC_SUCCESS)
        return false;

    auto& encCfg = presetConfig.presetCfg;
    auto& rcParams = encCfg.rcParams;

    // --- Rate Control ---
    // VBR with target quality when explicit bitrate is provided; ConstQP
    // otherwise.  Both modes enable spatial AQ to preserve sharp pixel-art
    // edges in flat regions.
    rcParams.enableAQ = 1;
    rcParams.aqStrength = 8;  // Moderate AQ: protects text/edges without over-smoothing

    if (config.videoBitrate > 0)
    {
        // VBR mode respects the user-configured bitrate.
        rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        rcParams.averageBitRate = config.videoBitrate * 1000;   // kbps -> bps
        rcParams.maxBitRate = config.videoBitrate * 1500;       // 1.5x headroom for peaks
        rcParams.vbvBufferSize = config.videoBitrate * 2000;   // 2x bitrate buffer
        rcParams.vbvInitialDelay = config.videoBitrate * 1000;
        // targetQuality is a VBR CQ hint (0-51, lower = better).
        rcParams.targetQuality = static_cast<uint8_t>(std::clamp(30 - q * 2, 8, 30));
        // Two-pass quarter-resolution analysis improves quality at cost of speed.
        if (q >= 6)
            rcParams.multiPass = NV_ENC_TWO_PASS_QUARTER_RESOLUTION;
    }
    else
    {
        // ConstQP mode: map quality 0-10 to QP 28-10.
        // Lower QP = better quality.  For pixel art we keep values conservative
        // to avoid smearing fine detail.
        rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        int qp = std::clamp(30 - q * 2, 8, 28);  // q=0 -> 28, q=10 -> 10
        rcParams.constQP.qpInterP = qp;
        rcParams.constQP.qpInterB = qp;
        rcParams.constQP.qpIntra = std::max(qp - 2, 1);
    }

    // What this GPU's encoder takes for the codec: Maxwell's HEVC has no B-frames (nvEncInitializeEncoder refused
    // frameIntervalP 3 on a GTX 980 Ti while H.264 took it); a query that fails counts as "no"
    auto capability = [&](NV_ENC_CAPS which) {
        auto caps = nvencStruct<NV_ENC_CAPS_PARAM>(NV_ENC_CAPS_PARAM_VER);
        caps.capsToQuery = which;
        int value = 0;
        return nvenc.nvEncGetEncodeCaps(encoder, codecGuid, &caps, &value) == NV_ENC_SUCCESS ? value : 0;
    };
    const int maxBFrames = capability(NV_ENC_CAPS_NUM_MAX_BFRAMES);
    const bool lookahead = capability(NV_ENC_CAPS_SUPPORT_LOOKAHEAD) != 0;

    // Lookahead improves scene-cut detection and B-frame placement.
    // Enable for mid-to-high quality; disable for speed at low quality.
    if (q >= 5 && lookahead)
    {
        rcParams.enableLookahead = 1;
        rcParams.lookaheadDepth = static_cast<uint16_t>(std::min(fps, 8u));
    }

    // --- GOP Structure ---
    // For offline recording (not streaming) a 2-second GOP is a good
    // balance between compression efficiency and seekability.
    encCfg.gopLength = fps * 2;
    // frameIntervalP: 1=IP-only, 2=IBP, 3=IBBP.
    // B-frames improve compression but add latency (acceptable for recording).
    encCfg.frameIntervalP = (q >= 4) ? static_cast<int32_t>(1 + std::clamp(maxBFrames, 0, 2)) : 1;

    // The frames the encoder holds before their output exists and one more; the ring also takes the B-frames that
    // come back NEED_MORE_INPUT before the next SUCCESS
    const int frameIntervalP = static_cast<int>(encCfg.frameIntervalP);
    outputDelay = frameIntervalP + (rcParams.enableLookahead ? rcParams.lookaheadDepth : 0) + 1;
    bufferCount = std::min<int>(kMaxBuffers, outputDelay + frameIntervalP + 1);

    // --- Profile & Codec-Specific Config ---
    // The color tags: BT.709 matrix (FrameScaler::ScaleIntoNv12's arithmetic) and primaries, limited range, the sRGB
    // transfer. The picture is an sRGB one: a BT.709 transfer tag makes macOS players show it lighter, an untagged
    // file is played by guesses (tools/verification/recording/colors.py)
    const auto tagColor = [](auto& vui)
    {
        vui.videoSignalTypePresentFlag = 1;
        vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
        vui.videoFullRangeFlag = 0;
        vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_SRGB;
        vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    };

    if (useHevc)
    {
        encCfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;

        auto& hevc = encCfg.encodeCodecConfig.hevcConfig;

        // CRITICAL: Disable temporal filtering.
        // The HIGH_QUALITY preset sets tfLevel=4 which blurs sharp pixel
        // edges across frames — the API docs say it's "recommended for
        // natural contents", i.e. the opposite of pixel art.
        hevc.tfLevel = NV_ENC_TEMPORAL_FILTER_LEVEL_0;

        // Main tier (0) is sufficient for our small resolution.
        // Level 0 = auto-select.
        hevc.tier = 0;
        hevc.level = 0;

        // Smallest CU size preserves fine pixel-art detail.
        hevc.minCUSize = NV_ENC_HEVC_CUSIZE_8x8;
        // maxCUSize 32x32 is the only supported value per NVENC SDK.
        hevc.maxCUSize = NV_ENC_HEVC_CUSIZE_32x32;

        // 4:2:0 chroma (matches NV12 input).
        hevc.chromaFormatIDC = 1;
        tagColor(hevc.hevcVUIParameters);
    }
    else
    {
        encCfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;

        auto& h264 = encCfg.encodeCodecConfig.h264Config;
        h264.chromaFormatIDC = 1;
        tagColor(h264.h264VUIParameters);
    }

    // --- Initialize ---
    // width/height: the frame's size (Open)
    auto initParams = nvencStruct<NV_ENC_INITIALIZE_PARAMS>(NV_ENC_INITIALIZE_PARAMS_VER);
    initParams.encodeGUID = codecGuid;
    initParams.presetGUID = presetGuid;
    initParams.encodeWidth = width;
    initParams.encodeHeight = height;
    initParams.darWidth = width;
    initParams.darHeight = height;
    initParams.frameRateNum = static_cast<uint32_t>(config.frameRate);
    initParams.frameRateDen = 1;
    initParams.enablePTD = 1;
    initParams.encodeConfig = &encCfg;
    initParams.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY;

    return nvenc.nvEncInitializeEncoder(encoder, &initParams) == NV_ENC_SUCCESS;
}

bool NvencSession::Impl::createBuffers()
{
    for (int i = 0; i < bufferCount; i++)
    {
        auto inParams = nvencStruct<NV_ENC_CREATE_INPUT_BUFFER>(NV_ENC_CREATE_INPUT_BUFFER_VER);
        inParams.width = width;
        inParams.height = height;
        inParams.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
        if (nvenc.nvEncCreateInputBuffer(encoder, &inParams) != NV_ENC_SUCCESS)
            return false;
        inputBuffers[i] = inParams.inputBuffer;

        auto outParams = nvencStruct<NV_ENC_CREATE_BITSTREAM_BUFFER>(NV_ENC_CREATE_BITSTREAM_BUFFER_VER);
        if (nvenc.nvEncCreateBitstreamBuffer(encoder, &outParams) != NV_ENC_SUCCESS)
            return false;
        outputBuffers[i] = outParams.bitstreamBuffer;
    }
    encodeIdx = 0;
    outputIdx = 0;
    pendingFrames = 0;
    lostOutputs = 0;
    frameIdx = 0;
    return true;
}

bool NvencSession::Impl::writeOutput()
{
    auto lockOut = nvencStruct<NV_ENC_LOCK_BITSTREAM>(NV_ENC_LOCK_BITSTREAM_VER);
    lockOut.outputBitstream = outputBuffers[outputIdx];

    const bool locked = nvenc.nvEncLockBitstream(encoder, &lockOut) == NV_ENC_SUCCESS;
    if (locked)
    {
        bool keyframe = (lockOut.pictureType == NV_ENC_PIC_TYPE_IDR ||
                         lockOut.pictureType == NV_ENC_PIC_TYPE_I);
        int64_t pts = static_cast<int64_t>(lockOut.outputTimeStamp);

        if (sink)
            sink(static_cast<const uint8_t*>(lockOut.bitstreamBufferPtr), lockOut.bitstreamSizeInBytes, keyframe,
                 pts);
        nvenc.nvEncUnlockBitstream(encoder, outputBuffers[outputIdx]);
    }

    else
        lostOutputs++;

    outputIdx = (outputIdx + 1) % bufferCount;
    pendingFrames--;
    return locked;
}

bool NvencSession::Impl::beginFrame(uint8_t*& bufferData, uint32_t& bufferPitch)
{
    // finishFrame leaves fewer than bufferCount frames waiting: the buffer at encodeIdx is free. A ring that is
    // full anyway (never expected) drops the frame instead of refilling a buffer the encoder still holds
    if (pendingFrames >= bufferCount)
        return false;

    // Lock the input buffer at the current encode index
    auto lockIn = nvencStruct<NV_ENC_LOCK_INPUT_BUFFER>(NV_ENC_LOCK_INPUT_BUFFER_VER);
    lockIn.inputBuffer = inputBuffers[encodeIdx];
    if (nvenc.nvEncLockInputBuffer(encoder, &lockIn) != NV_ENC_SUCCESS)
        return false;

    pitch = lockIn.pitch;
    bufferData = static_cast<uint8_t*>(lockIn.bufferDataPtr);
    bufferPitch = lockIn.pitch;
    return true;
}

void NvencSession::Impl::abortFrame()
{
    nvenc.nvEncUnlockInputBuffer(encoder, inputBuffers[encodeIdx]);
}

bool NvencSession::Impl::finishFrame(int64_t pts)
{
    nvenc.nvEncUnlockInputBuffer(encoder, inputBuffers[encodeIdx]);

    // Encode frame
    auto picParams = nvencStruct<NV_ENC_PIC_PARAMS>(NV_ENC_PIC_PARAMS_VER);
    picParams.inputWidth = width;
    picParams.inputHeight = height;
    picParams.inputPitch = pitch;
    picParams.inputBuffer = inputBuffers[encodeIdx];
    picParams.outputBitstream = outputBuffers[encodeIdx];
    picParams.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
    picParams.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    picParams.frameIdx = frameIdx;
    picParams.inputTimeStamp = static_cast<uint64_t>(pts >= 0 ? pts : static_cast<int64_t>(frameIdx) * 1000);
    frameIdx++;

    NVENCSTATUS status = nvenc.nvEncEncodePicture(encoder, &picParams);

    // NEED_MORE_INPUT: the frame is held (lookahead, B-frame reordering); its output comes later. After SUCCESS the
    // outputs are read in submission order, and only those older than the encoder's delay: those exist by now (a
    // synchronous lock waits for the encode in progress, never for input that has not come). NVIDIA's NvEncoder
    // reads the same way
    if (status != NV_ENC_SUCCESS && status != NV_ENC_ERR_NEED_MORE_INPUT)
        return false;
    encodeIdx = (encodeIdx + 1) % bufferCount;
    pendingFrames++;
    if (status == NV_ENC_SUCCESS)
    {
        while (pendingFrames > outputDelay)
            writeOutput();
    }
    return true;
}

void NvencSession::Impl::flush()
{
    if (!encoder || !nvenc.nvEncEncodePicture)
        return;

    // Send EOS to flush encoder pipeline
    auto eos = nvencStruct<NV_ENC_PIC_PARAMS>(NV_ENC_PIC_PARAMS_VER);
    eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
    nvenc.nvEncEncodePicture(encoder, &eos);

    // Drain remaining video frames (outputs come in order submitted)
    while (pendingFrames > 0)
        writeOutput();
}

void NvencSession::Impl::cleanup()
{
    // The encoder and its buffers are gone (Close, inside the context); the device and the libraries go here
#ifdef _WIN32
    if (d3dContext) d3dContext->Release();
    if (d3dDevice) d3dDevice->Release();
    d3dContext = nullptr;
    d3dDevice = nullptr;
#elif defined(__linux__)
    if (cuContext && cuCtxDestroy)
        cuCtxDestroy(cuContext);
    cuContext = nullptr;
    nvenclib::Close(cuda);
    cuda = nullptr;
#endif
    nvenclib::Close(api);
    api = nullptr;
    nvenc = {};
    sink = nullptr;
    bufferCount = 0;
    pendingFrames = 0;
}

// ============================================================================
// Public interface
// ============================================================================

NvencSession::NvencSession() : _impl(std::make_unique<Impl>()) {}
NvencSession::~NvencSession() { Close(); }

bool NvencSession::Open(uint32_t width, uint32_t height, const EncoderConfig& config, Sink sink, std::string& error)
{
    Close();
    Impl& impl = *_impl;
    impl.width = width;
    impl.height = height;
    impl.sink = std::move(sink);
    if (!impl.loadApi())
    {
        error = "Failed to load NVENC";
    }
    else if (!impl.createDevice())
    {
#ifdef _WIN32
        error = "Failed to create D3D11 device";
#else
        error = "Failed to create a CUDA context";
#endif
    }
    else
    {
        Impl::Scope scope(impl);
        if (!impl.openEncodeSession())
            error = "Failed to open encode session";
        else if (!impl.initializeEncoder(config))
            error = "Failed to initialize encoder";
        else if (!impl.createBuffers())
            error = "Failed to create buffers";
        else
            return true;
    }
    Close();
    return false;
}

void NvencSession::Flush()
{
    Impl::Scope scope(*_impl);
    _impl->flush();
}

void NvencSession::Close()
{
    if (!_impl)
        return;
    {
        Impl::Scope scope(*_impl);
        if (_impl->encoder && _impl->nvenc.nvEncDestroyEncoder)
        {
            for (int i = 0; i < Impl::kMaxBuffers; i++)
            {
                if (_impl->inputBuffers[i]) _impl->nvenc.nvEncDestroyInputBuffer(_impl->encoder, _impl->inputBuffers[i]);
                if (_impl->outputBuffers[i]) _impl->nvenc.nvEncDestroyBitstreamBuffer(_impl->encoder, _impl->outputBuffers[i]);
                _impl->inputBuffers[i] = nullptr;
                _impl->outputBuffers[i] = nullptr;
            }
            _impl->nvenc.nvEncDestroyEncoder(_impl->encoder);
            _impl->encoder = nullptr;
        }
    }
    _impl->cleanup();  // the device and the libraries, outside the context
}

bool NvencSession::IsOpen() const { return _impl->encoder != nullptr; }
uint32_t NvencSession::Width() const { return _impl->width; }
uint32_t NvencSession::Height() const { return _impl->height; }
bool NvencSession::IsHevc() const { return _impl->useHevc; }
uint64_t NvencSession::LostOutputs() const { return _impl->lostOutputs; }

bool NvencSession::BeginFrame(uint8_t*& data, uint32_t& pitch)
{
    if (!_impl->encoder)
        return false;
    Impl::Scope scope(*_impl);
    return _impl->beginFrame(data, pitch);
}

void NvencSession::AbortFrame()
{
    if (!_impl->encoder)
        return;
    Impl::Scope scope(*_impl);
    _impl->abortFrame();
}

bool NvencSession::FinishFrame()
{
    return FinishFrame(-1);
}

bool NvencSession::FinishFrame(int64_t pts)
{
    if (!_impl->encoder)
        return false;
    Impl::Scope scope(*_impl);
    return _impl->finishFrame(pts);
}
