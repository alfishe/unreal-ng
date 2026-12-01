#include "nvenc_probe.h"

#if defined(_WIN32) || defined(__linux__)
#include "nvenc_library.h"
#include "nvEncodeAPI.h"
#define UNREAL_NVENC_PROBE 1
#endif

#include <sstream>

#ifdef UNREAL_NVENC_PROBE
// Function pointer type
typedef NVENCSTATUS (NVENCAPI *PFN_NvEncodeAPIGetMaxSupportedVersion)(uint32_t*);
#endif

// ============================================================================
// Implementation
// ============================================================================

bool NvencProbe::isAvailable()
{
#ifdef UNREAL_NVENC_PROBE
    // The driver's NVENC library (System32 on Windows, the driver's libnvidia-encode.so.1 on Linux)
    nvenclib::Handle library = nvenclib::OpenEncodeApi();
    if (!library)
        return false;

    // Check if the version query function exists
    const bool available =
        nvenclib::Symbol<PFN_NvEncodeAPIGetMaxSupportedVersion>(library, "NvEncodeAPIGetMaxSupportedVersion") != nullptr;

    nvenclib::Close(library);
    return available;
#else
    return false;
#endif
}

NvencProbe::NvencInfo NvencProbe::getInfo()
{
    return queryCapabilities();
}

NvencProbe::NvencInfo NvencProbe::queryCapabilities()
{
    NvencInfo info;

#ifdef UNREAL_NVENC_PROBE
    nvenclib::Handle library = nvenclib::OpenEncodeApi();
    if (!library)
        return info;

    auto pfnGetMaxVersion =
        nvenclib::Symbol<PFN_NvEncodeAPIGetMaxSupportedVersion>(library, "NvEncodeAPIGetMaxSupportedVersion");

    if (pfnGetMaxVersion)
    {
        uint32_t maxVersion = 0;
        if (pfnGetMaxVersion(&maxVersion) == 0)  // 0 = NV_ENC_SUCCESS
        {
            // Check if driver version supports our header version
            uint32_t requiredVersion = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
            if (maxVersion >= requiredVersion)
            {
                info.available = true;
                info.encoderVersion = maxVersion;

                // Version from NvEncodeAPIGetMaxSupportedVersion is (MAJOR << 4) | MINOR
                uint32_t major = maxVersion >> 4;
                uint32_t minor = maxVersion & 0xF;

                // H.264 supported since NVENC 1.0
                info.supportsH264 = true;

                // HEVC supported since NVENC 5.0 (Maxwell Gen 2)
                info.supportsHEVC = (major >= 5);

                // AV1 supported since NVENC 12.0 (Ada Lovelace)
                info.supportsAV1 = (major >= 12);

                info.driverVersion = std::to_string(major) + "." + std::to_string(minor);
            }
        }
    }

    nvenclib::Close(library);
#endif

    return info;
}

std::string NvencProbe::getCapabilityReport()
{
    std::stringstream report;

#ifdef UNREAL_NVENC_PROBE
    NvencInfo info = getInfo();

    if (!info.available)
    {
        report << "NVENC: NOT AVAILABLE\n";
        report << "  NVIDIA driver not installed, GPU doesn't support NVENC,\n";
        report << "  or driver version too old (need " << NVENCAPI_MAJOR_VERSION << "." << NVENCAPI_MINOR_VERSION << "+).\n";
        report << "  NVENC requires GeForce GTX 600 series or newer.\n";
        return report.str();
    }

    report << "NVENC: AVAILABLE\n";
    report << "  API Version: " << info.driverVersion << "\n";
    report << "  Codecs:\n";
    report << "    H.264: " << (info.supportsH264 ? "YES" : "no") << "\n";
    report << "    HEVC:  " << (info.supportsHEVC ? "YES" : "no") << "\n";
    report << "    AV1:   " << (info.supportsAV1 ? "YES" : "no") << "\n";

    if (!info.gpuName.empty())
        report << "  GPU: " << info.gpuName << "\n";
#else
    report << "NVENC: NOT AVAILABLE (Windows and Linux only)\n";
#endif

    return report.str();
}
