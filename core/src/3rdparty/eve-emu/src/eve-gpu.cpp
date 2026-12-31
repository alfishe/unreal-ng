// eve-emu - drawing on the GPU (EveSetGpuDrawing): a Vulkan compute shader (eve-gpu.comp) draws the lines that replay
// the recorded walk of the display list (eve-gpu.h).
//
// The Vulkan loader is opened at run time (no link dependency: a machine without one draws on the CPU). One device
// and pipeline per drawing chip at a time, kept for the next chip when one is done (GpuDevicePool); a chip's buffers on
// it are made on a thread of its own from the thread's first lines on (the CPU draws until they are there: a device
// and pipeline made, tens to hundreds of milliseconds, seconds on a busy host, would stall the drawing). What the shader reads lives in the GPU's own
// memory: RAM_G and the ROM as one 3 MB image, the walk (steps, their heads, contexts, bands), the antialias and
// reciprocal tables; the frame it drew last (Previous) too. A frame's runs of lines are recorded into one command
// buffer: the RAM_G pages written since the last upload and the walk when it was recorded again are copied from a
// staging area, then a dispatch over the run, so a run sees the inputs as they were at its catch-up. At the frame end
// the buffer is submitted and waited for; the shader put out only the pixels that differ from Previous and marked
// their lines, and only those lines are read back into the frame buffer.
//
// The CPU is the fallback at every step: no loader or no device (EveSetGpuDrawing returns 0), the device still being
// made, a device that cannot be made, and a GPU call that fails or a frame the GPU does not finish in kWaitLimitNs (the CPU draws
// from there on; the lines of the frames then on the GPU keep the frame buffer's pixels until the CPU draws them).
#include "eve-gpu.h"
#include "eve-render.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(EVE_HAS_GPU) && EVE_HAS_GPU
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <chrono>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "eve-gpu-spirv.h" // kGpuSpirv: eve-gpu.comp compiled at build time
#endif

namespace EveLib
{

#if defined(EVE_HAS_GPU) && EVE_HAS_GPU

namespace
{

// --- The Vulkan loader --------------------------------------------------------------------------------------------

#if defined(_WIN32)
const char* const kVulkanLibraries[] = {"vulkan-1.dll"};
#elif defined(__APPLE__)
// The loader (with MoltenVK as its driver), from the usual places, or MoltenVK on its own
const char* const kVulkanLibraries[] = {"libvulkan.1.dylib",
                                        "/opt/homebrew/lib/libvulkan.1.dylib",
                                        "/usr/local/lib/libvulkan.1.dylib",
                                        "libMoltenVK.dylib",
                                        "/opt/homebrew/lib/libMoltenVK.dylib",
                                        "/usr/local/lib/libMoltenVK.dylib"};
#else
const char* const kVulkanLibraries[] = {"libvulkan.so.1", "libvulkan.so"};
#endif

struct Loader
{
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
    PFN_vkCreateInstance createInstance = nullptr;
    PFN_vkEnumerateInstanceExtensionProperties enumerateInstanceExtensions = nullptr;
};

void* OpenLibrary(const char* name)
{
#if defined(_WIN32)
    return reinterpret_cast<void*>(LoadLibraryA(name));
#else
    return dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
}

PFN_vkGetInstanceProcAddr LibraryEntry(void* library)
{
#if defined(_WIN32)
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), "vkGetInstanceProcAddr")));
#else
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
#endif
}

// Opened once and kept for the process
const Loader& VulkanLoader()
{
    static const Loader loader = [] {
        Loader l;
        for (const char* name : kVulkanLibraries)
        {
            void* library = OpenLibrary(name);
            if (!library)
                continue;
            l.getInstanceProcAddr = LibraryEntry(library);
            if (l.getInstanceProcAddr)
                break;
        }
        if (!l.getInstanceProcAddr)
            return l;
        l.createInstance =
            reinterpret_cast<PFN_vkCreateInstance>(l.getInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
        l.enumerateInstanceExtensions = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
            l.getInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
        return l;
    }();
    return loader;
}

#define EVE_VK_INSTANCE_FUNCTIONS(X)                                                                                   \
    X(vkDestroyInstance)                                                                                               \
    X(vkEnumeratePhysicalDevices)                                                                                      \
    X(vkGetPhysicalDeviceProperties)                                                                                   \
    X(vkGetPhysicalDeviceFeatures)                                                                                     \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                        \
    X(vkGetPhysicalDeviceMemoryProperties)                                                                             \
    X(vkEnumerateDeviceExtensionProperties)                                                                            \
    X(vkCreateDevice)                                                                                                  \
    X(vkGetDeviceProcAddr)

#define EVE_VK_DEVICE_FUNCTIONS(X)                                                                                     \
    X(vkDestroyDevice)                                                                                                 \
    X(vkGetDeviceQueue)                                                                                                \
    X(vkDeviceWaitIdle)                                                                                                \
    X(vkCreateShaderModule)                                                                                            \
    X(vkDestroyShaderModule)                                                                                           \
    X(vkCreateDescriptorSetLayout)                                                                                     \
    X(vkDestroyDescriptorSetLayout)                                                                                    \
    X(vkCreatePipelineLayout)                                                                                          \
    X(vkDestroyPipelineLayout)                                                                                         \
    X(vkCreateComputePipelines)                                                                                        \
    X(vkDestroyPipeline)                                                                                               \
    X(vkCreateDescriptorPool)                                                                                          \
    X(vkDestroyDescriptorPool)                                                                                         \
    X(vkAllocateDescriptorSets)                                                                                        \
    X(vkUpdateDescriptorSets)                                                                                          \
    X(vkCreateCommandPool)                                                                                             \
    X(vkDestroyCommandPool)                                                                                            \
    X(vkAllocateCommandBuffers)                                                                                        \
    X(vkResetCommandBuffer)                                                                                            \
    X(vkBeginCommandBuffer)                                                                                            \
    X(vkEndCommandBuffer)                                                                                              \
    X(vkCreateFence)                                                                                                   \
    X(vkDestroyFence)                                                                                                  \
    X(vkWaitForFences)                                                                                                 \
    X(vkResetFences)                                                                                                   \
    X(vkCreateBuffer)                                                                                                  \
    X(vkDestroyBuffer)                                                                                                 \
    X(vkGetBufferMemoryRequirements)                                                                                   \
    X(vkAllocateMemory)                                                                                                \
    X(vkFreeMemory)                                                                                                    \
    X(vkBindBufferMemory)                                                                                              \
    X(vkMapMemory)                                                                                                     \
    X(vkUnmapMemory)                                                                                                   \
    X(vkQueueSubmit)                                                                                                   \
    X(vkCmdBindPipeline)                                                                                               \
    X(vkCmdBindDescriptorSets)                                                                                         \
    X(vkCmdPushConstants)                                                                                              \
    X(vkCmdDispatch)                                                                                                   \
    X(vkCmdCopyBuffer)                                                                                                 \
    X(vkCmdFillBuffer)                                                                                                 \
    X(vkCmdPipelineBarrier)

const char* const kPortabilityEnumeration = "VK_KHR_portability_enumeration";
const char* const kPortabilitySubset = "VK_KHR_portability_subset";

// A device with a compute queue and 64-bit integers in shaders, and the functions to drive it
// The Vulkan loader loads the driver libraries at vkCreateInstance and the instance-level enumerations, and unloads
// them again (vkDestroyInstance, the end of an enumeration). Two threads doing so at once - chips opening and closing
// their devices side by side - can leave one inside a library the other has just unloaded: on Linux with NVIDIA's
// driver a call through a null pointer, about once in 40 runs of the random GPU sequences, four copies side by side.
// Every instance's making and destroying holds this lock; it is never destroyed (a device may outlive static
// destruction, GpuDevicePool).
std::mutex& InstanceLock()
{
    static std::mutex* const lock = new std::mutex();
    return *lock;
}

struct Device
{
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkPhysicalDeviceMemoryProperties memory{};
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE] = {};
#define EVE_VK_MEMBER(f) PFN_##f f = nullptr;
    EVE_VK_INSTANCE_FUNCTIONS(EVE_VK_MEMBER)
    EVE_VK_DEVICE_FUNCTIONS(EVE_VK_MEMBER)
#undef EVE_VK_MEMBER

    ~Device()
    {
        const std::lock_guard<std::mutex> guard(InstanceLock());
        if (device)
            vkDestroyDevice(device, nullptr);
        if (instance && vkDestroyInstance)
            vkDestroyInstance(instance, nullptr);
    }
};

bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name)
{
    for (const VkExtensionProperties& e : list)
        if (std::strcmp(e.extensionName, name) == 0)
            return true;
    return false;
}

// The device's compute queue family, or UINT32_MAX
uint32_t ComputeFamily(const Device& d, VkPhysicalDevice physical)
{
    uint32_t count = 0;
    d.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    d.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    for (uint32_t i = 0; i < count; ++i)
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
            return i;
    return UINT32_MAX;
}

// A discrete GPU first, then an integrated one, then any other but a CPU's; nullptr + `error` when there is none
bool OpenDevice(Device& d, std::string& error)
{
    const std::lock_guard<std::mutex> guard(InstanceLock()); // the loader's driver libraries: InstanceLock
    const Loader& loader = VulkanLoader();
    if (!loader.getInstanceProcAddr || !loader.createInstance || !loader.enumerateInstanceExtensions)
    {
        error = "no Vulkan loader found";
        return false;
    }
    uint32_t count = 0;
    loader.enumerateInstanceExtensions(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> instanceExtensions(count);
    loader.enumerateInstanceExtensions(nullptr, &count, instanceExtensions.data());
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "eve-emu";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    // A loader that lists portability drivers (MoltenVK) only when asked
    if (HasExtension(instanceExtensions, kPortabilityEnumeration))
    {
        info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &kPortabilityEnumeration;
    }
    if (loader.createInstance(&info, nullptr, &d.instance) != VK_SUCCESS)
    {
        error = "vkCreateInstance failed";
        return false;
    }
#define EVE_VK_LOAD_INSTANCE(f) d.f = reinterpret_cast<PFN_##f>(loader.getInstanceProcAddr(d.instance, #f));
    EVE_VK_INSTANCE_FUNCTIONS(EVE_VK_LOAD_INSTANCE)
#undef EVE_VK_LOAD_INSTANCE
#define EVE_VK_CHECK_LOADED(f) || !d.f
    if (false EVE_VK_INSTANCE_FUNCTIONS(EVE_VK_CHECK_LOADED))
    {
        error = "the Vulkan loader lacks an instance function";
        return false;
    }
    d.vkEnumeratePhysicalDevices(d.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    d.vkEnumeratePhysicalDevices(d.instance, &count, devices.data());
    const VkPhysicalDeviceType preference[] = {VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
                                               VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
                                               VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU, VK_PHYSICAL_DEVICE_TYPE_OTHER};
    for (const VkPhysicalDeviceType type : preference)
    {
        for (VkPhysicalDevice candidate : devices)
        {
            VkPhysicalDeviceProperties p{};
            d.vkGetPhysicalDeviceProperties(candidate, &p);
            VkPhysicalDeviceFeatures features{};
            d.vkGetPhysicalDeviceFeatures(candidate, &features);
            if (p.deviceType != type || !features.shaderInt64 || p.apiVersion < VK_API_VERSION_1_1 ||
                ComputeFamily(d, candidate) == UINT32_MAX)
                continue;
            d.physical = candidate;
            std::memcpy(d.name, p.deviceName, sizeof(d.name));
            break;
        }
        if (d.physical)
            break;
    }
    if (!d.physical)
    {
        error = "no Vulkan 1.1 GPU with 64-bit integers in shaders";
        return false;
    }
    d.family = ComputeFamily(d, d.physical);
    d.vkGetPhysicalDeviceMemoryProperties(d.physical, &d.memory);
    d.vkEnumerateDeviceExtensionProperties(d.physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> deviceExtensions(count);
    d.vkEnumerateDeviceExtensionProperties(d.physical, nullptr, &count, deviceExtensions.data());
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{};
    queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue.queueFamilyIndex = d.family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDeviceFeatures enabled{};
    enabled.shaderInt64 = VK_TRUE;
    VkDeviceCreateInfo device{};
    device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.pEnabledFeatures = &enabled;
    // A portability driver's subset must be enabled when it is offered
    if (HasExtension(deviceExtensions, kPortabilitySubset))
    {
        device.enabledExtensionCount = 1;
        device.ppEnabledExtensionNames = &kPortabilitySubset;
    }
    if (d.vkCreateDevice(d.physical, &device, nullptr, &d.device) != VK_SUCCESS)
    {
        error = "vkCreateDevice failed";
        return false;
    }
#define EVE_VK_LOAD_DEVICE(f) d.f = reinterpret_cast<PFN_##f>(d.vkGetDeviceProcAddr(d.device, #f));
    EVE_VK_DEVICE_FUNCTIONS(EVE_VK_LOAD_DEVICE)
#undef EVE_VK_LOAD_DEVICE
    if (false EVE_VK_DEVICE_FUNCTIONS(EVE_VK_CHECK_LOADED))
    {
        error = "the Vulkan driver lacks a device function";
        return false;
    }
#undef EVE_VK_CHECK_LOADED
    d.vkGetDeviceQueue(d.device, d.family, 0, &d.queue);
    return true;
}

// --- What the shader reads (eve-gpu.comp Step, Context, the heads and bands) -------------------------------------

constexpr uint32_t kGpuMemoryBytes = 0x300000; // RAM_G at 0, the ROM at its addresses, zeros between
constexpr uint32_t kGroupWidth = 64;           // eve-gpu.comp local_size_x
constexpr uint32_t kPlanBandLines = 16;        // eve-dl.cpp kPlanBandShift
constexpr uint32_t kBands = kMaxLines / kPlanBandLines;
constexpr uint32_t kThinRadii = 61, kEdgeValues = 29, kEdgeProbeRadius = 100;
constexpr uint32_t kReciprocalEntries = 65;
constexpr uint32_t kFont8x8 = 16, kFont8x16 = 18;
constexpr uint32_t kTransformCoefficients = 6;

struct GpuStep
{
    uint32_t context;
    int32_t vx, vy, px, py;
    uint32_t base, format, stride, layoutWidth, layoutHeight;
    uint32_t fontSource0, fontSource1;
};

// flags, the first and last line center it may reach (1/16 pixel), its first pixel | the pixel after its last << 16
struct GpuHead
{
    uint32_t flags;
    int32_t yFirst, yLast;
    uint32_t columns;
};

struct GpuContext
{
    uint32_t clearColorRgb, colorRgb, paletteSource;
    int32_t transform[kTransformCoefficients];
    uint32_t pointSize, lineWidth;
    uint32_t scissorX, scissorY, scissorWidth, scissorHeight;
    uint32_t clearColorA, colorA, alphaFunc, alphaRef;
    uint32_t stencilFunc, stencilRef, stencilFuncMask, stencilWriteMask, stencilFail, stencilPass;
    uint32_t blendSrc, blendDst, clearStencil, colorMask;
    int32_t lineOuterReach, lineInnerReach; // LineReachesOf(lineWidth)
};

constexpr uint32_t kStepClear = 1;
constexpr uint32_t kStepTransparentKeeps = 2; // a pixel of alpha 0 changes nothing (TransparentKeeps)
constexpr uint32_t kColumnShift = 16;
constexpr uint32_t kBitsPerByte = 8, kTextCell = 8;
constexpr uint32_t kPrimitiveShift = 8, kClearMaskShift = 16;
constexpr uint32_t kFilterShift = 8, kWrapXShift = 16, kWrapYShift = 24;

bool CompareFunc(uint8_t func, uint32_t value, uint32_t reference)
{
    switch (func)
    {
    case kFuncNever: return false;
    case kFuncLess: return value < reference;
    case kFuncLequal: return value <= reference;
    case kFuncGreater: return value > reference;
    case kFuncGequal: return value >= reference;
    case kFuncEqual: return value == reference;
    case kFuncNotequal: return value != reference;
    default: return true;
    }
}

// A stencil operation that leaves the value as it is (INCR_WRAP / DECR_WRAP do without kStencilWrapOps)
bool StencilKeeps(uint8_t op)
{
    return op == kStencilKeep || (!kStencilWrapOps && (op == kStencilIncrWrap || op == kStencilDecrWrap));
}

// A pixel whose source alpha is 0 changes nothing (eve-pixel.cpp Shade): the alpha test rejects it; or the stencil
// keeps its value on either outcome and the blend gives the destination back (source factor 0 for alpha 0, the
// destination's 255: Multiply(dst, 255) == dst)
bool TransparentKeeps(const GraphicsContext& c)
{
    if (!CompareFunc(c.alphaFunc, 0, c.alphaRef))
        return true;
    const bool stencilKeeps = c.stencilWriteMask == 0 || (StencilKeeps(c.stencilPass) && StencilKeeps(c.stencilFail));
    const bool sourceGone = c.blendSrc == kBlendZero || c.blendSrc == kBlendSrcAlpha;
    const bool destinationKept = c.blendDst == kBlendOne || c.blendDst == kBlendOneMinusSrcAlpha;
    return stencilKeeps && sourceGone && destinationKept;
}

uint32_t HandleFontFor(uint8_t format)
{
    return format == kFormatTextVga ? kFont8x16 : kFont8x8;
}

uint32_t BitsPerPixel(uint8_t format)
{
    switch (format)
    {
    case kFormatL1: return 1;
    case kFormatL2: return 2;
    case kFormatL4: return 4;
    case kFormatArgb1555:
    case kFormatArgb4:
    case kFormatRgb565:
    case kFormatTextVga: return 16;
    default: return kBitsPerByte;
    }
}

int32_t FloorDiv16(int64_t value)
{
    return static_cast<int32_t>(value >= 0 ? value / kSubpixel : -((-value + kSubpixel - 1) / kSubpixel));
}

int32_t CeilDiv16(int64_t value)
{
    return -FloorDiv16(-value);
}

struct PackedWalk
{
    std::vector<GpuHead> heads;
    std::vector<GpuStep> steps;
    std::vector<GpuContext> contexts;
    std::vector<uint32_t> bands; // bandFirst[kBands + 1], then bandSteps
    // The RAM_G pages a step may read (a superset: a bitmap's whole layout and its palette; every page for text and
    // bargraph, which read through their characters): a write elsewhere changes nothing the walk draws
    std::vector<uint8_t> reads = std::vector<uint8_t>(kRamGSize >> kPageShift, 0);
    // The same per band of lines: a bit per page, kPageWords words a band (the steps the band's lines go through)
    std::vector<uint64_t> bandReads;
    std::vector<uint64_t> stepReads; // per step, while packing
};

constexpr uint32_t kRamGPages = kRamGSize >> kPageShift;
constexpr uint32_t kBitsPerWord = 64;
constexpr uint32_t kPageWords = kRamGPages / kBitsPerWord;

constexpr uint32_t kPalettedEntryBytes = 2, kPaletted8EntryBytes = 4;

// The pages of RAM_G in [start, end) are read by the step being packed
void MarkReads(PackedWalk& out, uint64_t start, uint64_t end)
{
    end = std::min<uint64_t>(end, kRamGSize);
    uint64_t* step = &out.stepReads[out.stepReads.size() - kPageWords];
    for (uint64_t page = start >> kPageShift; start < end && page <= (end - 1) >> kPageShift; ++page)
    {
        out.reads[static_cast<size_t>(page)] = 1;
        step[page / kBitsPerWord] |= 1ull << (page % kBitsPerWord);
    }
}

// The recorded walk as the shader reads it, for lines of `width` pixels. Per step its head: the lines it may reach (its
// row or extent test and the scissor's rows) and the pixels (the scissor's columns and the line, and what the step
// can reach); a bitmap whose every texel is transparent draws nothing when such a pixel changes nothing
void Pack(const LinePlan& plan, uint32_t width, PackedWalk& out)
{
    out.heads.clear();
    out.steps.clear();
    out.contexts.clear();
    std::fill(out.reads.begin(), out.reads.end(), uint8_t{0});
    out.stepReads.clear();
    // The handles as the walk changes them: the ROM font handles a text step reads are those set by the steps before it
    BitmapHandle handles[kHandleCount];
    std::memcpy(handles, plan.startHandles, sizeof(handles));
    constexpr int64_t kLastLineCenter = static_cast<int64_t>(kMaxLines - 1) * kSubpixel;
    for (const LinePlanStep& s : plan.steps)
    {
        const GraphicsContext& c = plan.contexts[s.context];
        GpuHead head{};
        const bool transparentKeeps = TransparentKeeps(c);
        head.flags = (s.clear ? kStepClear : 0) | (transparentKeeps ? kStepTransparentKeeps : 0) |
                     (static_cast<uint32_t>(s.primitive) << kPrimitiveShift) | (s.clearMask << kClearMaskShift);
        int64_t yFirst = 0, yLast = kLastLineCenter;
        if (s.extentTest)
        {
            yFirst = s.yFirst;
            yLast = s.yLast;
        }
        else if (s.rowTest)
        {
            yFirst = s.v.y;
            yLast = static_cast<int64_t>(s.v.y) + s.rowsSubpixel - 1;
        }
        yFirst = std::max<int64_t>(yFirst, static_cast<int64_t>(c.scissorY) * kSubpixel);
        yLast = std::min<int64_t>(yLast, (static_cast<int64_t>(c.scissorY) + c.scissorHeight - 1) * kSubpixel);
        int32_t first = std::max<int32_t>(c.scissorX, 0);
        int32_t last = std::min<int32_t>(static_cast<int32_t>(c.scissorX) + c.scissorWidth, static_cast<int32_t>(width));
        bool draws = true;
        auto reach = [&](int64_t lo, int64_t hi) {
            first = std::max(first, CeilDiv16(lo - kPixelCenter));
            last = std::min(last, FloorDiv16(hi - kPixelCenter) + 1);
        };
        const int64_t pointReach = ShapeReach(c.pointSize); // what eve-raster.cpp visits, rounded up
        const int64_t rectReach = ShapeReach(c.lineWidth);
        // what eve-raster.cpp LineRowPixels visits: wider for a longer segment
        const int64_t lineReach = LineReach(c.lineWidth, static_cast<int64_t>(s.v.x) - s.previous.x,
                                            static_cast<int64_t>(s.v.y) - s.previous.y);
        const int64_t lowX = std::min(s.v.x, s.previous.x), highX = std::max(s.v.x, s.previous.x);
        if (!s.clear)
        {
            switch (s.primitive)
            {
            case kPrimBitmaps:
                // Pixels whose centers lie in [v.x, v.x + width) (DrawBitmap)
                reach(s.v.x, static_cast<int64_t>(s.v.x) + static_cast<int64_t>(HandleWidth(s.handle)) * kSubpixel - 1);
                // No texel in a row narrower than one pixel (a layout of 0 rows is 2048 rows, HandleLayoutHeight)
                if (transparentKeeps && HandleStride(s.handle) * kBitsPerByte < BitsPerPixel(s.handle.format))
                    draws = false;
                break;
            case kPrimPoints:
                reach(s.v.x - pointReach, s.v.x + pointReach);
                break;
            case kPrimLines:
                draws = (s.vertexCount & 1) != 0;
                reach(lowX - lineReach, highX + lineReach);
                break;
            case kPrimLineStrip:
                draws = s.vertexCount > 0;
                reach(lowX - lineReach, highX + lineReach);
                break;
            case kPrimRects:
                draws = (s.vertexCount & 1) != 0;
                reach(lowX - rectReach, highX + rectReach);
                break;
            case kPrimEdgeStripR:
            case kPrimEdgeStripL:
            case kPrimEdgeStripA:
            case kPrimEdgeStripB:
                draws = s.vertexCount > 0;
                break;
            default:
                draws = false;
                break;
            }
        }
        if (!draws || first >= last || yFirst > yLast)
        {
            first = 0;
            last = 0;
        }
        head.yFirst = static_cast<int32_t>(std::max<int64_t>(yFirst, INT32_MIN));
        head.yLast = static_cast<int32_t>(std::min<int64_t>(yLast, INT32_MAX));
        head.columns = static_cast<uint32_t>(first) | (static_cast<uint32_t>(last) << kColumnShift);

        out.stepReads.resize(out.stepReads.size() + kPageWords, 0);
        GpuStep g{};
        g.context = s.context;
        g.vx = s.v.x;
        g.vy = s.v.y;
        g.px = s.previous.x;
        g.py = s.previous.y;
        if (!s.clear)
        {
            handles[s.v.handle] = s.handle;
            const BitmapHandle& h = s.handle;
            const uint32_t bpp = BitsPerPixel(h.format);
            g.stride = HandleStride(h);
            g.layoutHeight = HandleLayoutHeight(h);
            g.layoutWidth = h.format == kFormatText8x8 || h.format == kFormatTextVga
                                ? g.stride / (bpp / kBitsPerByte) * kTextCell
                                : g.stride * kBitsPerByte / bpp;
            g.base = h.source + static_cast<uint32_t>(s.v.cell) * g.stride * g.layoutHeight;
            g.format = h.format | (static_cast<uint32_t>(h.filter) << kFilterShift) |
                       (static_cast<uint32_t>(h.wrapX) << kWrapXShift) | (static_cast<uint32_t>(h.wrapY) << kWrapYShift);
            const uint32_t font = HandleFontFor(h.format);
            g.fontSource0 = handles[font].source;
            g.fontSource1 = handles[font + 1].source;
            if (h.format == kFormatText8x8 || h.format == kFormatTextVga || h.format == kFormatBargraph)
                MarkReads(out, 0, kRamGSize);
            else
                MarkReads(out, g.base, static_cast<uint64_t>(g.base) + static_cast<uint64_t>(g.stride) * g.layoutHeight);
            if (h.format == kFormatPaletted4444 || h.format == kFormatPaletted565 || h.format == kFormatPaletted8)
            {
                const uint64_t entryBytes = h.format == kFormatPaletted8 ? kPaletted8EntryBytes : kPalettedEntryBytes;
                MarkReads(out, c.paletteSource, c.paletteSource + entryBytes * kPaletteEntries);
            }
        }
        out.heads.push_back(head);
        out.steps.push_back(g);
    }
    for (const GraphicsContext& c : plan.contexts)
    {
        GpuContext g{};
        g.clearColorRgb = c.clearColorRgb;
        g.colorRgb = c.colorRgb;
        g.paletteSource = c.paletteSource;
        for (uint32_t i = 0; i < kTransformCoefficients; ++i)
            g.transform[i] = c.transform[i];
        g.pointSize = c.pointSize;
        g.lineWidth = c.lineWidth;
        LineReachesOf(c.lineWidth, g.lineOuterReach, g.lineInnerReach);
        g.scissorX = c.scissorX;
        g.scissorY = c.scissorY;
        g.scissorWidth = c.scissorWidth;
        g.scissorHeight = c.scissorHeight;
        g.clearColorA = c.clearColorA;
        g.colorA = c.colorA;
        g.alphaFunc = c.alphaFunc;
        g.alphaRef = c.alphaRef;
        g.stencilFunc = c.stencilFunc;
        g.stencilRef = c.stencilRef;
        g.stencilFuncMask = c.stencilFuncMask;
        g.stencilWriteMask = c.stencilWriteMask;
        g.stencilFail = c.stencilFail;
        g.stencilPass = c.stencilPass;
        g.blendSrc = c.blendSrc;
        g.blendDst = c.blendDst;
        g.clearStencil = c.clearStencil;
        g.colorMask = c.colorMask;
        out.contexts.push_back(g);
    }
    out.bands.assign(plan.bandFirst.begin(), plan.bandFirst.end());
    out.bands.resize(kBands + 1);
    out.bands.insert(out.bands.end(), plan.bandSteps.begin(), plan.bandSteps.end());
    out.bandReads.assign(static_cast<size_t>(kBands) * kPageWords, 0);
    for (uint32_t b = 0; b < kBands; ++b)
        for (uint32_t i = out.bands[b]; i < out.bands[b + 1]; ++i)
        {
            const uint64_t* step = &out.stepReads[static_cast<size_t>(out.bands[kBands + 1 + i]) * kPageWords];
            for (uint32_t w = 0; w < kPageWords; ++w)
                out.bandReads[static_cast<size_t>(b) * kPageWords + w] |= step[w];
        }
}

// Band b of two walks draws the same: the same steps, heads and contexts in the same order
bool SameBand(const PackedWalk& a, const PackedWalk& b, uint32_t band)
{
    const uint32_t countA = a.bands[band + 1] - a.bands[band], countB = b.bands[band + 1] - b.bands[band];
    if (countA != countB)
        return false;
    for (uint32_t k = 0; k < countA; ++k)
    {
        const uint32_t ia = a.bands[kBands + 1 + a.bands[band] + k], ib = b.bands[kBands + 1 + b.bands[band] + k];
        GpuStep sa = a.steps[ia], sb = b.steps[ib];
        if (std::memcmp(&a.heads[ia], &b.heads[ib], sizeof(GpuHead)) != 0 ||
            std::memcmp(&a.contexts[sa.context], &b.contexts[sb.context], sizeof(GpuContext)) != 0)
            return false;
        sa.context = sb.context = 0; // equal contexts may sit at other places
        if (std::memcmp(&sa, &sb, sizeof(GpuStep)) != 0)
            return false;
    }
    return true;
}

// AntialiasAlpha as the shader looks it up: thinOffsets[61], edgeAlpha[29], thinAlpha[]
std::vector<uint32_t> AntialiasTable()
{
    std::vector<uint32_t> offsets, edge, thin;
    for (uint32_t r = 1; r <= kThinRadii; ++r)
    {
        offsets.push_back(static_cast<uint32_t>(thin.size()));
        for (uint32_t d = 0; d <= r + kAntialiasReach; ++d)
            thin.push_back(AntialiasAlpha(r, d));
    }
    for (uint32_t i = 0; i < kEdgeValues; ++i)
        edge.push_back(AntialiasAlpha(kEdgeProbeRadius, kEdgeProbeRadius + kAntialiasReach - i));
    std::vector<uint32_t> table = offsets;
    table.insert(table.end(), edge.begin(), edge.end());
    table.insert(table.end(), thin.begin(), thin.end());
    return table;
}

// ceil(2^21 / i + 1/2), at most 0x7FFF, for i = 64 ... 128 (eve-raster.cpp ReciprocalTable)
std::vector<int32_t> ReciprocalTable()
{
    constexpr uint64_t kFirst = 64, kScaleShift = 21;
    constexpr int64_t kMax = 0x7FFF;
    std::vector<int32_t> table;
    for (uint64_t k = 0; k < kReciprocalEntries; ++k)
    {
        const uint64_t i = kFirst + k;
        const uint64_t twice = (2ull << kScaleShift) + i;
        const int64_t value = static_cast<int64_t>((twice + 2 * i - 1) / (2 * i));
        table.push_back(static_cast<int32_t>(value > kMax ? kMax : value));
    }
    return table;
}

// --- The device's buffers and the frame's command buffer --------------------------------------------------------

constexpr uint32_t kBindings = 12;
enum Binding : uint32_t
{
    kBindSteps = 0,
    kBindContexts = 1,
    kBindBands = 2,
    kBindMemory = 3,
    kBindAntialias = 4,
    kBindOutput = 5,
    kBindReciprocals = 6,
    kBindHeads = 7,
    kBindPrevious = 8, // the picture as Output last had it, in the GPU's memory
    kBindChanged = 9,    // a word per screen line: the host forces it / the shader changed a pixel of it
    kBindPageTables = 10, // the command buffer's page tables: a slot of Memory per page of the chip's memory
    kBindLineTables = 11  // a word per screen line: its page table, or kNoTable
};

struct PushConstants
{
    uint32_t width, firstLine, lines, stride, vsize, inverted;
    uint32_t outputBase, changedBase; // the command buffer's part of Output (pixels) and of Changed (lines)
};

// Where a buffer lives: the GPU's own memory (copied into), the host's for the host to write, or for it to read
enum class Place
{
    Device,
    Upload,
    Readback
};

struct Buffer
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
};

constexpr VkDeviceSize kStagingStart = 4u << 20;   // the staging area at first; it grows to the largest upload
constexpr VkDeviceSize kMinimumBuffer = 16;        // a storage buffer is never empty
constexpr VkDeviceSize kWalkGrowth = 2;            // the walk's buffers grow to twice what they must hold
constexpr uint32_t kGpuPages = kGpuMemoryBytes >> kPageShift; // a page table's entries
constexpr uint32_t kSpareSlots = kRamGPages;     // Memory's slots besides one per page: RAM_G once more
constexpr uint32_t kMemorySlots = kGpuPages + kSpareSlots;
constexpr VkDeviceSize kTableBytes = kGpuPages * sizeof(uint32_t);
constexpr uint32_t kTablesStart = 64;            // page tables a command buffer holds at first
constexpr uint32_t kTableGrowth = 2;             // and the factor when it needs more
constexpr uint32_t kNoTable = UINT32_MAX;        // eve-gpu.comp kNoTable: a line the dispatch does not draw
// The staging a catch-up keeps for line tables: those of the run it ends and of its own run (sent at their dispatches)
constexpr VkDeviceSize kLineTablesRoom = 2 * static_cast<VkDeviceSize>(kMaxLines) * sizeof(uint32_t);
// A frame the GPU has not finished by then is taken as lost: the GPU is not used again, the CPU draws (a hung or
// lost device; a frame's work is well under a millisecond, the round trip a few)
constexpr uint64_t kWaitLimitNs = 5'000'000'000ull;
constexpr uint32_t kRotateInvertedBit = 1, kRotateMirroredBit = 4; // REG_ROTATE (eve-output.cpp)
constexpr uint32_t kSwizzleBits = 0xF;
constexpr uint8_t kOutputSpread = 0x10, kOutputMirror = 0x20; // a line's output: REG_SWIZZLE | these
constexpr uint32_t kRedShift = 16, kGreenShift = 8;
constexpr uint32_t kByteMask = 0xFF;

// The state of a screen line on the GPU's side
enum LineState : uint8_t
{
    kLineOwned = 1,   // the frame buffer holds the GPU's picture of it (Previous)
    kLinePending = 2,  // queued in command buffer b: kLinePending << b
    kLineCpuAfter = 16 // queued in command buffer b, then put out by the CPU: kLineCpuAfter << b (no read-back)
};

// Command buffers: one is recorded while the ones before are on the GPU. A frame's lines are drawn while the host
// emulates the next two (the GPU's round trip, the submission to the fence, is longer than the frame's work on it:
// waiting for it, and the wake-up after, more than a frame's emulation on a loaded machine); three is what a line's
// state holds
constexpr uint32_t kBatches = 3;
static_assert(kLineCpuAfter == kLinePending << kBatches, "a line's bits: owned, pending per batch, CPU after per batch");
static_assert((kLineCpuAfter << (kBatches - 1)) <= UINT8_MAX, "a line's state holds its bits");
constexpr uint8_t kLinePendingBits = ((1u << kBatches) - 1u) * kLinePending;

// The frame buffer the lines go to
struct Target
{
    uint32_t* framebuffer = nullptr;
    uint32_t stridePixels = 0, widthCapacity = 0, heightCapacity = 0;
    bool operator==(const Target& o) const
    {
        return framebuffer == o.framebuffer && stridePixels == o.stridePixels && widthCapacity == o.widthCapacity &&
               heightCapacity == o.heightCapacity;
    }
};

// A device and the shader's pipeline on it, one per drawing at a time, kept for the next drawing when one is done
// with it: a device made and destroyed per drawing (thousands of them in the tests) let a thread of NVIDIA's Windows
// driver run into what a creation or destruction changed under it (about once in 30 000), so the process makes only as
// many devices as drawings run at once and destroys only a lost one. One device per drawing at a time, not one for
// all: drawings side by side on one device drew black frames on Intel's (Mesa) driver. Each drawing makes its own
// buffers, command buffers, fences and descriptor set on it, and frees them when done.
struct GpuDevice
{
    Device d;
    VkShaderModule shader = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;

    ~GpuDevice()
    {
        if (!d.device)
            return;
        if (pipeline)
            d.vkDestroyPipeline(d.device, pipeline, nullptr);
        if (pipelineLayout)
            d.vkDestroyPipelineLayout(d.device, pipelineLayout, nullptr);
        if (setLayout)
            d.vkDestroyDescriptorSetLayout(d.device, setLayout, nullptr);
        if (shader)
            d.vkDestroyShaderModule(d.device, shader, nullptr);
    }

    bool Make(std::string& error)
    {
        if (!OpenDevice(d, error))
            return false;
        VkShaderModuleCreateInfo module{};
        module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        module.codeSize = sizeof(kGpuSpirv);
        module.pCode = kGpuSpirv;
        VkDescriptorSetLayoutBinding bindings[kBindings]{};
        for (uint32_t i = 0; i < kBindings; ++i)
        {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo layout{};
        layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layout.bindingCount = kBindings;
        layout.pBindings = bindings;
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
        VkPipelineLayoutCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineInfo.setLayoutCount = 1;
        pipelineInfo.pSetLayouts = &setLayout;
        pipelineInfo.pushConstantRangeCount = 1;
        pipelineInfo.pPushConstantRanges = &range;
        if (d.vkCreateShaderModule(d.device, &module, nullptr, &shader) != VK_SUCCESS ||
            d.vkCreateDescriptorSetLayout(d.device, &layout, nullptr, &setLayout) != VK_SUCCESS ||
            d.vkCreatePipelineLayout(d.device, &pipelineInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        {
            error = "the shader's layout could not be made";
            return false;
        }
        VkComputePipelineCreateInfo compute{};
        compute.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        compute.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        compute.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        compute.stage.module = shader;
        compute.stage.pName = "main";
        compute.layout = pipelineLayout;
        if (d.vkCreateComputePipelines(d.device, VK_NULL_HANDLE, 1, &compute, nullptr, &pipeline) != VK_SUCCESS)
        {
            error = "the shader's pipeline could not be made";
            return false;
        }
        return true;
    }
};

// The devices no drawing uses now
struct GpuDevicePool
{
    std::mutex lock;
    std::vector<std::unique_ptr<GpuDevice>> idle;
    std::atomic<uint64_t> made{0}; // devices made (tests)

    // A device for a drawing: an idle one, or one made (nullptr + `error`: none can be made)
    std::unique_ptr<GpuDevice> Take(std::string& error)
    {
        {
            const std::lock_guard<std::mutex> guard(lock);
            if (!idle.empty())
            {
                std::unique_ptr<GpuDevice> device = std::move(idle.back());
                idle.pop_back();
                return device;
            }
        }
        std::unique_ptr<GpuDevice> device(new (std::nothrow) GpuDevice());
        if (!device)
        {
            error = "out of memory";
            return nullptr;
        }
        made.fetch_add(1);
        if (!device->Make(error))
            return nullptr;
        return device;
    }

    // A drawing done with its device (`lost`: a call of it found the device lost, or work may still be on it: it is
    // destroyed, not used again)
    void Give(std::unique_ptr<GpuDevice> device, bool lost)
    {
        if (lost)
            return;
        const std::lock_guard<std::mutex> guard(lock);
        idle.push_back(std::move(device));
    }
};

GpuDevicePool& Devices()
{
    static GpuDevicePool* const pool = new GpuDevicePool(); // never destroyed: the drivers' threads outlive any exit
    return *pool;
}

} // namespace

struct GpuDrawing
{
    explicit GpuDrawing(std::unique_ptr<GpuDevice> taken) : device(std::move(taken)), d(device->d) {}

    std::unique_ptr<GpuDevice> device; // this drawing's alone while it lives (GpuDevicePool)
    Device& d;
    bool deviceLost = false; // a call found the device lost, or work may still be on it: it is not used again
    bool broken = false; // a call failed: the CPU draws from here on
    std::string failure; // and which
    bool failWaits = false; // tests: the frames in flight are lost, and the device with them
    // The device's pipeline (GpuDevice)
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    Buffer buffers[kBindings];

    // A command buffer with what it uses besides the shared buffers: its staging area, its part of Output and Changed,
    // the frame buffer its lines go to, the lines its dispatches cover and each line's output registers and width.
    // Submitted, it is in flight until Complete (`submitted`: the submission succeeded)
    struct Batch
    {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        Buffer staging;
        VkDeviceSize stagingUsed = 0;
        bool inFlight = false;
        bool submitted = false;
        Target target;
        uint32_t first = UINT32_MAX, last = 0;
        std::vector<uint8_t> lineOutput = std::vector<uint8_t>(kMaxLines, 0);
        std::vector<uint16_t> lineWidth = std::vector<uint16_t>(kMaxLines, 0);
    };
    Batch batches[kBatches];
    // The one recorded, or recorded next (the older of two in flight)
    uint32_t cur = 0;
    VkCommandBuffer commands = VK_NULL_HANDLE; // its command buffer while recording

    // The command buffer being recorded: something recorded in it (the next command waits for it), the picture
    // buffers to be cleared first
    bool recording = false;
    bool recorded = false;
    bool clearPicture = false;
    // The run of lines not dispatched yet: the next lines join it while the walk and the frame's geometry stay
    bool open = false;
    PushConstants openRun{};
    // A dispatch was recorded after the last barrier: a copy over what it reads waits for it
    bool readsPending = false;
    // The copies for the next dispatch, per buffer: recorded together just before it (a few commands a frame, not
    // a few a catch-up)
    std::vector<VkBufferCopy> pendingCopies[kBindings];
    bool copiesPending = false;

    // The chip's memory in Memory's slots of a page: slotOf[page] holds the page as the next lines read it. A page
    // sent while the command buffer has a table goes to a free slot (no table of it refers to one; found again after
    // each submission), so the lines queued before read the page as it was at their catch-up
    std::vector<uint32_t> slotOf;
    std::vector<uint32_t> freeSlots;
    // The page tables in the command buffer, the first word of the one the next lines use (kNoTable: none yet, or
    // slotOf changed since), and per screen line the table it was last queued with
    uint32_t tables = 0, tableCapacity = kTablesStart, table = kNoTable;
    std::vector<uint32_t> lineTable = std::vector<uint32_t>(kMaxLines, kNoTable);

    // RAM_G as the GPU has it: the pages written since they were sent (seen up to the write count `seenWrites`) are
    // sent when a walk reads them; memoryValid false: every page (none sent yet, or all of RAM_G new)
    bool memoryValid = false;
    bool romSent = false;
    uint64_t seenWrites = 0;
    std::vector<uint8_t> unsent = std::vector<uint8_t>(kRamGSize >> kPageShift, 0);
    // The walk as packed last (walkSent: as the GPU has it) and the one packed before it
    bool walkValid = false;
    bool walkSent = false;
    uint64_t walkRecord = 0;
    uint32_t walkWidth = 0;
    PackedWalk walk, previousWalk;
    // What a band's lines draw from changes (its steps, a page they read, the drawing registers): it takes a new
    // value of `inputs`; a line drawn with its band's value is not drawn again while the band keeps it
    uint64_t inputs = 0;
    std::vector<uint64_t> bandInputs = std::vector<uint64_t>(kBands, 0);
    std::vector<uint64_t> lineInputs = std::vector<uint64_t>(kMaxLines, UINT64_MAX);
    uint64_t drawRegs = UINT64_MAX;

    // The picture buffers: pixels per line and lines (Output and Changed hold kBatches of them)
    uint32_t pictureStride = 0, pictureLines = 0;
    // Per screen line: LineState (a batch's line records the output registers, REG_SWIZZLE | kOutputSpread |
    // kOutputMirror, and the width it was drawn with); the frame buffer and the output the owned lines are in
    std::vector<uint8_t> lineState = std::vector<uint8_t>(kMaxLines, 0);
    // Per screen line: the output registers it was last queued with (the frame buffer row is, or will be, the GPU's
    // pixels through them): a line queued with others is read back whole, though its pixels did not change
    std::vector<uint8_t> lineQueuedOutput = std::vector<uint8_t>(kMaxLines, 0);
    Target ownedTarget;
    uint64_t ownedVersion = 0;
    uint32_t ownedWidth = 0;
    std::vector<uint8_t> rgba = std::vector<uint8_t>(static_cast<size_t>(kMaxLineWidth) * kChannels);

    EveGpuDrawingStats stats{};

    // Its own objects freed once the device is idle, then the device given back
    ~GpuDrawing()
    {
        if (d.vkDeviceWaitIdle(d.device) != VK_SUCCESS)
            deviceLost = true;
        for (Buffer& b : buffers)
            Free(b);
        for (Batch& b : batches)
        {
            Free(b.staging);
            if (b.fence)
                d.vkDestroyFence(d.device, b.fence, nullptr);
        }
        if (commandPool)
            d.vkDestroyCommandPool(d.device, commandPool, nullptr);
        if (pool)
            d.vkDestroyDescriptorPool(d.device, pool, nullptr);
        Devices().Give(std::move(device), deviceLost);
    }

    // The CPU draws from here on (the first failure is the one reported)
    void Fail(const char* why)
    {
        if (!broken)
            failure = why;
        broken = true;
    }

    void Free(Buffer& b)
    {
        if (b.mapped)
            d.vkUnmapMemory(d.device, b.memory);
        if (b.buffer)
            d.vkDestroyBuffer(d.device, b.buffer, nullptr);
        if (b.memory)
            d.vkFreeMemory(d.device, b.memory, nullptr);
        b = Buffer{};
    }

    bool Open(std::string& error)
    {
        setLayout = device->setLayout;
        pipelineLayout = device->pipelineLayout;
        pipeline = device->pipeline;
        VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindings};
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        if (d.vkCreateDescriptorPool(d.device, &poolInfo, nullptr, &pool) != VK_SUCCESS)
        {
            error = "the shader's descriptors could not be made";
            return false;
        }
        VkDescriptorSetAllocateInfo setInfo{};
        setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        setInfo.descriptorPool = pool;
        setInfo.descriptorSetCount = 1;
        setInfo.pSetLayouts = &setLayout;
        VkCommandPoolCreateInfo commandPoolInfo{};
        commandPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        commandPoolInfo.queueFamilyIndex = d.family;
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (d.vkAllocateDescriptorSets(d.device, &setInfo, &set) != VK_SUCCESS ||
            d.vkCreateCommandPool(d.device, &commandPoolInfo, nullptr, &commandPool) != VK_SUCCESS)
        {
            error = "the command buffers could not be made";
            return false;
        }
        VkCommandBufferAllocateInfo command{};
        command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        command.commandPool = commandPool;
        command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        command.commandBufferCount = 1;
        for (Batch& b : batches)
            if (d.vkCreateFence(d.device, &fenceInfo, nullptr, &b.fence) != VK_SUCCESS ||
                d.vkAllocateCommandBuffers(d.device, &command, &b.commands) != VK_SUCCESS ||
                !Make(b.staging, kStagingStart, Place::Upload))
            {
                error = "the command buffers could not be made";
                return false;
            }
        // The tables, written once; RAM_G and the ROM come with the first lines
        const std::vector<uint32_t> antialias = AntialiasTable();
        const std::vector<int32_t> reciprocals = ReciprocalTable();
        if (!Bind(kBindAntialias, antialias.size() * sizeof(uint32_t), Place::Upload) ||
            !Bind(kBindReciprocals, reciprocals.size() * sizeof(int32_t), Place::Upload) ||
            !Bind(kBindMemory, static_cast<VkDeviceSize>(kMemorySlots) * kPageSize, Place::Device) ||
            !Bind(kBindPageTables, kTableBytes * tableCapacity, Place::Device) ||
            !Bind(kBindLineTables, kMaxLines * sizeof(uint32_t), Place::Device) ||
            !Bind(kBindSteps, kMinimumBuffer, Place::Device) ||
            !Bind(kBindHeads, kMinimumBuffer, Place::Device) || !Bind(kBindContexts, kMinimumBuffer, Place::Device) ||
            !Bind(kBindBands, kMinimumBuffer, Place::Device) || !Bind(kBindOutput, kMinimumBuffer, Place::Readback) ||
            !Bind(kBindPrevious, kMinimumBuffer, Place::Device) || !Bind(kBindChanged, kMinimumBuffer, Place::Readback))
        {
            error = "the GPU's buffers could not be made";
            return false;
        }
        std::memcpy(buffers[kBindAntialias].mapped, antialias.data(), antialias.size() * sizeof(uint32_t));
        std::memcpy(buffers[kBindReciprocals].mapped, reciprocals.data(), reciprocals.size() * sizeof(int32_t));
        std::memcpy(stats.device, d.name, std::min(sizeof(stats.device) - 1, sizeof(d.name)));
        slotOf.resize(kGpuPages);
        for (uint32_t page = 0; page < kGpuPages; ++page)
            slotOf[page] = page;
        FindFreeSlots();
        return true;
    }

    // The device's first submission, nothing drawn: RAM_G's memory cleared and the shader run on no line. Its first one
    // costs the GPU tens of milliseconds (MoltenVK: the pipeline's first use, the memory's first touch: 20-35 ms, over
    // 200 on a busy host), which the thread that draws would otherwise wait for in its first GPU frame
    bool WarmUp(std::string& error)
    {
        Batch& b = batches[0];
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (d.vkBeginCommandBuffer(b.commands, &begin) != VK_SUCCESS)
        {
            error = "the GPU's first run could not be recorded";
            return false;
        }
        d.vkCmdFillBuffer(b.commands, buffers[kBindMemory].buffer, 0, VK_WHOLE_SIZE, 0);
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        d.vkCmdPipelineBarrier(b.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                               &barrier, 0, nullptr, 0, nullptr);
        d.vkCmdBindPipeline(b.commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        d.vkCmdBindDescriptorSets(b.commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
        PushConstants none{};
        none.width = 1; // and no lines: every invocation returns at once
        d.vkCmdPushConstants(b.commands, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(none), &none);
        d.vkCmdDispatch(b.commands, 1, 1, 1);
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &b.commands;
        if (d.vkEndCommandBuffer(b.commands) != VK_SUCCESS ||
            d.vkQueueSubmit(d.queue, 1, &submit, b.fence) != VK_SUCCESS ||
            d.vkWaitForFences(d.device, 1, &b.fence, VK_TRUE, kWaitLimitNs) != VK_SUCCESS ||
            d.vkResetFences(d.device, 1, &b.fence) != VK_SUCCESS || d.vkResetCommandBuffer(b.commands, 0) != VK_SUCCESS)
        {
            deviceLost = true; // the run may still be on the GPU, or the device gone
            error = "the GPU's first run failed";
            return false;
        }
        return true;
    }

    // The slots no page is in
    void FindFreeSlots()
    {
        std::vector<uint8_t> used(kMemorySlots, 0);
        for (const uint32_t slot : slotOf)
            used[slot] = 1;
        freeSlots.clear();
        for (uint32_t slot = kMemorySlots; slot-- > 0;)
            if (!used[slot])
                freeSlots.push_back(slot);
    }

    // A buffer of `size` bytes in `place`: the GPU's memory first for the device's, the host's cached memory first
    // for the read-back; the host's mapped
    bool Make(Buffer& b, VkDeviceSize size, Place place)
    {
        Free(b);
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (d.vkCreateBuffer(d.device, &info, nullptr, &b.buffer) != VK_SUCCESS)
            return false;
        VkMemoryRequirements need{};
        d.vkGetBufferMemoryRequirements(d.device, b.buffer, &need);
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        std::vector<VkMemoryPropertyFlags> wanted;
        switch (place)
        {
        case Place::Device:
            wanted = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
            break;
        case Place::Upload:
            wanted = {host};
            break;
        case Place::Readback:
            wanted = {host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, host};
            break;
        }
        uint32_t type = UINT32_MAX;
        for (const VkMemoryPropertyFlags flags : wanted)
        {
            for (uint32_t i = 0; i < d.memory.memoryTypeCount && type == UINT32_MAX; ++i)
                if ((need.memoryTypeBits & (1u << i)) && (d.memory.memoryTypes[i].propertyFlags & flags) == flags &&
                    d.memory.memoryHeaps[d.memory.memoryTypes[i].heapIndex].size >= need.size)
                    type = i;
            if (type != UINT32_MAX)
                break;
        }
        if (type == UINT32_MAX)
            return false;
        VkMemoryAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate.allocationSize = need.size;
        allocate.memoryTypeIndex = type;
        if (d.vkAllocateMemory(d.device, &allocate, nullptr, &b.memory) != VK_SUCCESS ||
            d.vkBindBufferMemory(d.device, b.buffer, b.memory, 0) != VK_SUCCESS)
            return false;
        if (place != Place::Device && d.vkMapMemory(d.device, b.memory, 0, size, 0, &b.mapped) != VK_SUCCESS)
            return false;
        b.size = size;
        return true;
    }

    // A buffer the shader reads at `binding` (no command buffer may be recording: its descriptor changes)
    bool Bind(uint32_t binding, VkDeviceSize size, Place place)
    {
        Buffer& b = buffers[binding];
        if (!Make(b, std::max(size, kMinimumBuffer), place))
            return false;
        VkDescriptorBufferInfo buffer{b.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &buffer;
        d.vkUpdateDescriptorSets(d.device, 1, &write, 0, nullptr);
        return true;
    }

    // The next command waits for everything recorded before it (copies, dispatches, clears; reads and writes)
    void Barrier()
    {
        if (!recorded)
            return;
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = barrier.srcAccessMask;
        const VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        d.vkCmdPipelineBarrier(commands, stages, stages, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        readsPending = false;
    }

    // The current batch recorded (completed first if its last submission is in flight)
    bool Begin(const Target& target)
    {
        if (recording)
            return true;
        Batch& b = batches[cur];
        Complete(cur);
        if (broken)
            return false;
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (d.vkResetCommandBuffer(b.commands, 0) != VK_SUCCESS ||
            d.vkBeginCommandBuffer(b.commands, &begin) != VK_SUCCESS)
            return false;
        commands = b.commands;
        recording = true;
        b.target = target;
        b.first = UINT32_MAX;
        b.last = 0;
        // Its commands after everything submitted before (the batch in flight reads the slots, tables and walk that
        // these copies may overwrite, and writes Previous)
        recorded = true;
        Barrier();
        d.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        d.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
        if (clearPicture)
        {
            // New picture buffers: Output and Previous agree on every pixel from the start
            d.vkCmdFillBuffer(commands, buffers[kBindOutput].buffer, 0, VK_WHOLE_SIZE, 0);
            d.vkCmdFillBuffer(commands, buffers[kBindPrevious].buffer, 0, VK_WHOLE_SIZE, 0);
            std::memset(buffers[kBindChanged].mapped, 0, static_cast<size_t>(buffers[kBindChanged].size));
            recorded = true;
            clearPicture = false;
        }
        return true;
    }

    // `bytes` of the staging area for the commands being recorded; nullptr when it is full
    uint8_t* Stage(VkDeviceSize bytes, VkDeviceSize& offset)
    {
        Batch& b = batches[cur];
        if (b.stagingUsed + bytes > b.staging.size)
            return nullptr;
        offset = b.stagingUsed;
        b.stagingUsed += bytes;
        return static_cast<uint8_t*>(b.staging.mapped) + offset;
    }

    // Room for `bytes` in the staging area: the commands recorded so far are drawn first when it is short
    bool StagingRoom(VkDeviceSize bytes)
    {
        if (!recording)
            Complete(cur); // its last submission done with the staging area
        if (batches[cur].stagingUsed + bytes <= batches[cur].staging.size)
            return true;
        Flush();
        if (broken)
            return false;
        return bytes <= batches[cur].staging.size || Make(batches[cur].staging, bytes, Place::Upload);
    }

    // The picture buffers for `stride` pixels by `lines` lines, cleared at the next command buffer's start
    bool EnsurePicture(uint32_t stride, uint32_t lines)
    {
        if (stride <= pictureStride && lines <= pictureLines)
            return true;
        Flush();
        if (broken)
            return false;
        pictureStride = std::max(stride, pictureStride);
        pictureLines = std::max(lines, pictureLines);
        const VkDeviceSize pixels = static_cast<VkDeviceSize>(pictureStride) * pictureLines * sizeof(uint32_t);
        if (!Bind(kBindOutput, pixels * kBatches, Place::Readback) || !Bind(kBindPrevious, pixels, Place::Device) ||
            !Bind(kBindChanged, static_cast<VkDeviceSize>(pictureLines) * kBatches * sizeof(uint32_t),
                  Place::Readback))
            return false;
        clearPicture = true;
        for (uint8_t& s : lineState)
            s = static_cast<uint8_t>(s & ~kLineOwned);
        return true;
    }

    // A line whose frame buffer row is (or will be, when a batch it is queued in completes) the GPU's picture of the
    // inputs it was last queued with
    static bool Drawn(uint8_t state)
    {
        if (state & kLineOwned)
            return true;
        for (uint32_t b = 0; b < kBatches; ++b)
            if ((state & (kLinePending << b)) && !(state & (kLineCpuAfter << b)))
                return true;
        return false;
    }

    void BandChanged(uint32_t band)
    {
        bandInputs[band] = ++inputs;
    }

    void AllBandsChanged()
    {
        ++inputs;
        std::fill(bandInputs.begin(), bandInputs.end(), inputs);
    }

    // The walk's buffers for `walk` (grown to twice what it needs, so a growing list does not do this every frame)
    bool EnsureWalk()
    {
        const VkDeviceSize need[] = {walk.heads.size() * sizeof(GpuHead), walk.steps.size() * sizeof(GpuStep),
                                     walk.contexts.size() * sizeof(GpuContext), walk.bands.size() * sizeof(uint32_t)};
        const uint32_t binding[] = {kBindHeads, kBindSteps, kBindContexts, kBindBands};
        bool fits = true;
        for (size_t i = 0; i < std::size(need); ++i)
            fits = fits && need[i] <= buffers[binding[i]].size;
        if (fits)
            return true;
        Flush();
        if (broken)
            return false;
        for (size_t i = 0; i < std::size(need); ++i)
            if (need[i] > buffers[binding[i]].size && !Bind(binding[i], need[i] * kWalkGrowth, Place::Device))
                return false;
        return true;
    }

    // Copies `bytes` from `data` through the staging area into `binding` at `at`, before the next dispatch
    void Copy(uint32_t binding, VkDeviceSize at, const void* data, VkDeviceSize bytes)
    {
        VkDeviceSize offset = 0;
        uint8_t* to = Stage(bytes, offset);
        std::memcpy(to, data, static_cast<size_t>(bytes));
        Pend(binding, VkBufferCopy{offset, at, bytes});
    }

    // A region of the staging area for `binding` before the next dispatch (joined to the last one when both go on)
    void Pend(uint32_t binding, const VkBufferCopy& region)
    {
        std::vector<VkBufferCopy>& list = pendingCopies[binding];
        if (!list.empty() && list.back().srcOffset + list.back().size == region.srcOffset &&
            list.back().dstOffset + list.back().size == region.dstOffset)
            list.back().size += region.size;
        else
            list.push_back(region);
        copiesPending = true;
    }

    // The copies pended since the last dispatch, a command per buffer, after what the dispatches before read
    void RecordCopies()
    {
        if (!copiesPending)
            return;
        if (readsPending)
            Barrier();
        for (uint32_t binding = 0; binding < kBindings; ++binding)
        {
            std::vector<VkBufferCopy>& list = pendingCopies[binding];
            if (list.empty())
                continue;
            d.vkCmdCopyBuffer(commands, batches[cur].staging.buffer, buffers[binding].buffer,
                              static_cast<uint32_t>(list.size()), list.data());
            list.clear();
        }
        recorded = true;
        copiesPending = false;
    }

    // The open run's dispatch, after its line tables and the copies pended before it
    void EmitRun()
    {
        if (!open)
            return;
        Copy(kBindLineTables, static_cast<VkDeviceSize>(openRun.firstLine) * sizeof(uint32_t),
             &lineTable[openRun.firstLine], static_cast<VkDeviceSize>(openRun.lines) * sizeof(uint32_t));
        RecordCopies();
        Barrier();
        d.vkCmdPushConstants(commands, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(openRun), &openRun);
        d.vkCmdDispatch(commands, (openRun.width + kGroupWidth - 1) / kGroupWidth, openRun.lines, 1);
        recorded = true;
        readsPending = true;
        open = false;
        batches[cur].first = std::min(batches[cur].first, openRun.firstLine);
        batches[cur].last = std::max(batches[cur].last, openRun.firstLine + openRun.lines);
        ++stats.dispatches;
    }

    // Screen lines [first, last) of `chip`'s frame into the command buffer; false: the CPU draws them
    bool Queue(EveChip& chip, uint32_t first, uint32_t last, uint32_t width);
    // The command buffers drawn and their changed lines read back
    void Flush()
    {
        Submit();
        CompleteAll();
    }
    // The current batch submitted (not waited for); a batch waited for with its changed lines read back; all of them,
    // in the order they were submitted
    void Submit();
    void Complete(uint32_t batch);
    void CompleteAll()
    {
        for (uint32_t i = 0; i < kBatches; ++i)
            Complete((cur + i) % kBatches);
    }
    void ReadBack(uint32_t batch, uint32_t line);
};

namespace
{

// Why there is no GPU, or the device's name
struct Probe
{
    bool available = false;
    std::string text;
};

const Probe& ProbeOnce()
{
    static const Probe probe = [] {
        Probe p;
        std::string error;
        if (std::unique_ptr<GpuDevice> device = Devices().Take(error))
        {
            p.available = true;
            p.text = device->d.name;
            Devices().Give(std::move(device), false); // the first drawing's
        }
        else
            p.text = "EveSetGpuDrawing: " + error;
        return p;
    }();
    return probe;
}

} // namespace

bool GpuDrawing::Queue(EveChip& chip, uint32_t first, uint32_t last, uint32_t width)
{
    if (!recording)
        Complete(cur); // the batch to record into, if still on the GPU: its staging area is written now
    if (broken)
        return false;
    const Target target{chip.framebuffer, chip.stridePixels, chip.widthCapacity, chip.heightCapacity};
    if (recording && !(target == batches[cur].target))
        Flush();
    // The lines in the frame buffer are the GPU's only for the output and the width they were drawn for
    if (!(target == ownedTarget) || chip.outputVersion != ownedVersion || width != ownedWidth)
    {
        for (uint8_t& s : lineState)
            s = static_cast<uint8_t>(s & ~kLineOwned);
        ownedTarget = target;
        ownedVersion = chip.outputVersion;
        ownedWidth = width;
    }
    const uint32_t end = std::min(last, target.heightCapacity);
    if (target.framebuffer == nullptr || first >= end || width == 0)
        return true; // nothing of them is shown
    // (for every line the frame buffer holds: a frame drawn as it goes down does not grow them line by line)
    if (!EnsurePicture(width, std::min(target.heightCapacity, kMaxLines)))
    {
        Fail("the GPU's picture buffers could not be made");
        return false;
    }
    // The walk when it was recorded again (or the lines are wider): the bands whose steps differ change
    const LinePlan& plan = *chip.linePlan;
    if (!walkValid || plan.record != walkRecord || width != walkWidth)
    {
        std::swap(walk, previousWalk);
        Pack(plan, width, walk);
        if (!EnsureWalk())
        {
            Fail("the GPU's buffers for the display list could not be made");
            return false;
        }
        for (uint32_t band = 0; band < kBands; ++band)
            if (!walkValid || !SameBand(previousWalk, walk, band))
                BandChanged(band);
        walkValid = true;
        walkSent = false;
        walkRecord = plan.record;
        walkWidth = width;
    }
    // The drawing registers (the size, REG_ROTATE): every band
    const uint32_t rotate = RegGet(chip, Reg::Rotate);
    const bool inverted = (rotate & kRotateInvertedBit) != 0;
    const uint32_t vsize = RegGet(chip, Reg::Vsize);
    if (chip.drawRegChanges != drawRegs)
    {
        AllBandsChanged();
        drawRegs = chip.drawRegChanges;
    }
    // RAM_G: the pages written since they were sent that the walk reads change the bands that read them, and go to
    // the GPU before the next dispatch; those it does not read wait until a walk does
    std::vector<uint32_t> sent;
    for (uint32_t page = 0; page < kRamGPages; ++page)
    {
        if (!memoryValid || chip.ramGPageChanges[page] > seenWrites)
            unsent[page] = 1;
        if (unsent[page] && walk.reads[page])
            sent.push_back(page);
    }
    memoryValid = true;
    seenWrites = chip.ramGWrites;
    for (const uint32_t page : sent)
        for (uint32_t band = 0; band < kBands; ++band)
            if (walk.bandReads[static_cast<size_t>(band) * kPageWords + page / kBitsPerWord] &
                (1ull << (page % kBitsPerWord)))
                BandChanged(band);
    // The lines to draw: those whose frame buffer row is not (or will not be) the GPU's picture of the inputs now
    uint32_t drawFirst = UINT32_MAX, drawEnd = 0, drawn = 0;
    for (uint32_t line = first; line < end; ++line)
    {
        const uint32_t logical = inverted && line < vsize ? vsize - 1 - line : line;
        const uint64_t now = bandInputs[std::min(logical, kMaxLines - 1) / kPlanBandLines];
        const uint8_t state = lineState[line];
        if (lineInputs[line] == now && Drawn(state))
            continue;
        drawFirst = std::min(drawFirst, line);
        drawEnd = line + 1;
        ++drawn;
    }
    if (drawn == 0)
        return true; // all of them are in the frame buffer already
    // A slot for each page sent while the command buffer has a table (else it is drawn first, and the pages go where
    // they are), room for a table
    if (recording && tables > 0 && freeSlots.size() < sent.size())
        Submit();
    if (tables >= tableCapacity)
    {
        Flush();
        tableCapacity *= kTableGrowth;
        if (broken || !Bind(kBindPageTables, kTableBytes * tableCapacity, Place::Device))
        {
            Fail("the GPU's page tables could not be made");
            return false;
        }
    }
    const VkDeviceSize romBytes = romSent ? 0 : kGpuMemoryBytes - kRomFontBase;
    const VkDeviceSize walkBytes =
        walkSent ? 0
                 : walk.heads.size() * sizeof(GpuHead) + walk.steps.size() * sizeof(GpuStep) +
                       walk.contexts.size() * sizeof(GpuContext) + walk.bands.size() * sizeof(uint32_t);
    if (!StagingRoom(walkBytes + romBytes + static_cast<VkDeviceSize>(sent.size()) * kPageSize + kTableBytes +
                     kLineTablesRoom) ||
        !Begin(target))
    {
        Fail("a command buffer could not be recorded");
        return false;
    }
    // These lines join the open run when they come after it, with the same walk and frame geometry: what they read
    // of the memory is in slots of their own (the lines between are not drawn)
    const PushConstants run{width,
                            drawFirst,
                            drawEnd - drawFirst,
                            pictureStride,
                            vsize,
                            inverted ? 1u : 0u,
                            cur * pictureStride * pictureLines,
                            cur * pictureLines};
    const uint32_t openEnd = openRun.firstLine + openRun.lines;
    const bool join = open && walkSent && !romBytes && drawFirst >= openEnd && width == openRun.width &&
                      run.stride == openRun.stride && run.vsize == openRun.vsize && run.inverted == openRun.inverted;
    if (!join)
        EmitRun();
    if (!walkSent)
    {
        Copy(kBindHeads, 0, walk.heads.data(), walk.heads.size() * sizeof(GpuHead));
        Copy(kBindSteps, 0, walk.steps.data(), walk.steps.size() * sizeof(GpuStep));
        Copy(kBindContexts, 0, walk.contexts.data(), walk.contexts.size() * sizeof(GpuContext));
        Copy(kBindBands, 0, walk.bands.data(), walk.bands.size() * sizeof(uint32_t));
        walkSent = true;
    }
    if (romBytes)
    {
        // The first upload: zeros between RAM_G and the ROM (ReadByte's reads there), then the ROM (its pages stay in
        // the slots of their numbers)
        if (readsPending)
            Barrier();
        d.vkCmdFillBuffer(commands, buffers[kBindMemory].buffer, 0, VK_WHOLE_SIZE, 0);
        recorded = true;
        Barrier();
        std::vector<uint8_t> rom(static_cast<size_t>(romBytes));
        for (uint32_t a = kRomFontBase; a < kGpuMemoryBytes; ++a)
            rom[a - kRomFontBase] = RomByte(chip, a);
        Copy(kBindMemory, kRomFontBase, rom.data(), romBytes);
        romSent = true;
    }
    if (!sent.empty())
    {
        // Each page into a free slot (with none, the command buffer has no table yet: where it is), a region per run
        // of slots; no slot gets two pages in a command buffer, so its copies go together before the dispatch
        const uint8_t* ramG = chip.regions[RegionRamG].base;
        VkDeviceSize offset = 0;
        uint8_t* to = Stage(static_cast<VkDeviceSize>(sent.size()) * kPageSize, offset);
        for (size_t i = 0; i < sent.size(); ++i)
        {
            const uint32_t page = sent[i];
            if (!freeSlots.empty())
            {
                slotOf[page] = freeSlots.back();
                freeSlots.pop_back();
                table = kNoTable;
            }
            std::memcpy(to + i * kPageSize, ramG + (static_cast<size_t>(page) << kPageShift), kPageSize);
            Pend(kBindMemory, VkBufferCopy{offset + i * kPageSize, static_cast<VkDeviceSize>(slotOf[page]) * kPageSize,
                                           kPageSize});
            unsent[page] = 0;
        }
        stats.pages += sent.size();
    }
    // The page table of these lines
    if (table == kNoTable)
    {
        Copy(kBindPageTables, kTableBytes * tables, slotOf.data(), kTableBytes);
        table = tables++ * kGpuPages;
    }
    // The lines drawn: every pixel put out where the frame buffer row is not the GPU's picture. Of the run's lines
    // from the open run's end, those not drawn now keep the table they were queued with in this command buffer
    // (drawn again, they put out nothing new), the others get none
    Batch& batch = batches[cur];
    const uint8_t pending = static_cast<uint8_t>(kLinePending << cur);
    const uint8_t cpuAfter = static_cast<uint8_t>(kLineCpuAfter << cur);
    uint32_t* changed = static_cast<uint32_t*>(buffers[kBindChanged].mapped) + static_cast<size_t>(cur) * pictureLines;
    const bool mirrorX = inverted != ((rotate & kRotateMirroredBit) != 0);
    const uint8_t output = static_cast<uint8_t>((RegGet(chip, Reg::Swizzle) & kSwizzleBits) |
                                                ((RegGet(chip, Reg::Cspread) & 1) ? kOutputSpread : 0) |
                                                (mirrorX ? kOutputMirror : 0));
    const uint32_t rangeFirst = join ? openEnd : drawFirst;
    for (uint32_t line = rangeFirst; line < drawEnd; ++line)
    {
        const uint32_t logical = inverted && line < vsize ? vsize - 1 - line : line;
        const uint64_t now = bandInputs[std::min(logical, kMaxLines - 1) / kPlanBandLines];
        const uint8_t state = lineState[line];
        if (line < drawFirst ||
            (lineInputs[line] == now && Drawn(state)))
        {
            if (!(state & pending))
                lineTable[line] = kNoTable;
            continue;
        }
        if (!(state & kLineOwned) || lineQueuedOutput[line] != output)
            changed[line] = 1;
        lineQueuedOutput[line] = output;
        lineState[line] = static_cast<uint8_t>((state | pending) & ~cpuAfter);
        batch.lineOutput[line] = output;
        batch.lineWidth[line] = static_cast<uint16_t>(width);
        lineInputs[line] = now;
        lineTable[line] = table;
    }
    if (join)
        openRun.lines = drawEnd - openRun.firstLine;
    else
    {
        openRun = run;
        open = true;
    }
    stats.lines += drawn;
    return true;
}

void GpuDrawing::ReadBack(uint32_t batchIndex, uint32_t line)
{
    const Batch& batch = batches[batchIndex];
    const uint32_t* from = static_cast<const uint32_t*>(buffers[kBindOutput].mapped) +
                           (static_cast<size_t>(batchIndex) * pictureLines + line) * pictureStride;
    uint32_t* row = batch.target.framebuffer + static_cast<size_t>(line) * batch.target.stridePixels;
    const uint32_t width = batch.lineWidth[line];
    const uint32_t count = std::min(width, batch.target.widthCapacity);
    const uint8_t output = batch.lineOutput[line];
    const uint32_t swizzle = output & kSwizzleBits;
    const bool spread = (output & kOutputSpread) != 0, mirrorX = (output & kOutputMirror) != 0;
    // The shader's pixels are the plain output (opaque ARGB8888); the other outputs go through OutputRow
    if (PlainOutput(mirrorX, swizzle, spread))
    {
        std::memcpy(row, from, count * sizeof(uint32_t));
        return;
    }
    for (uint32_t x = 0; x < width; ++x)
    {
        uint8_t* p = &rgba[static_cast<size_t>(x) * kChannels];
        p[0] = static_cast<uint8_t>((from[x] >> kRedShift) & kByteMask);
        p[1] = static_cast<uint8_t>((from[x] >> kGreenShift) & kByteMask);
        p[2] = static_cast<uint8_t>(from[x] & kByteMask);
        p[3] = 0;
    }
    OutputRow(row, count, rgba.data(), width, mirrorX, swizzle, spread);
}

void GpuDrawing::Submit()
{
    if (!recording)
        return;
    EmitRun();
    RecordCopies();
    recording = false;
    Batch& batch = batches[cur];
    // The host reads what the dispatches wrote once the fence is signalled
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    d.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    batch.submitted = d.vkEndCommandBuffer(commands) == VK_SUCCESS &&
                      d.vkQueueSubmit(d.queue, 1, &submit, batch.fence) == VK_SUCCESS;
    batch.inFlight = true;
    ++stats.submissions;
    // The next batch: its tables from the first, its copies after this batch on the GPU (Begin's barrier), so the
    // slots no page is in now are free for it
    cur = (cur + 1) % kBatches;
    tables = 0;
    table = kNoTable;
    FindFreeSlots();
}

void GpuDrawing::Complete(uint32_t batchIndex)
{
    Batch& batch = batches[batchIndex];
    if (!batch.inFlight)
        return;
    batch.inFlight = false;
    const auto start = std::chrono::steady_clock::now();
    const VkResult waited =
        batch.submitted ? d.vkWaitForFences(d.device, 1, &batch.fence, VK_TRUE, kWaitLimitNs) : VK_ERROR_DEVICE_LOST;
    bool ok = waited == VK_SUCCESS && d.vkResetFences(d.device, 1, &batch.fence) == VK_SUCCESS;
    stats.waitNs += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
    if (failWaits)
    {
        ok = false;
        deviceLost = true;
        Fail("the frames on the GPU were lost (a test)");
    }
    else if (!batch.submitted)
        Fail("a submission to the GPU failed");
    else if (waited == VK_TIMEOUT)
    {
        deviceLost = true;
        Fail("the GPU did not finish a frame in time");
    }
    else if (!ok)
    {
        deviceLost = true;
        Fail("the GPU was lost");
    }
    batch.stagingUsed = 0;
    const uint8_t pending = static_cast<uint8_t>(kLinePending << batchIndex);
    const uint8_t cpuAfter = static_cast<uint8_t>(kLineCpuAfter << batchIndex);
    uint32_t* changed =
        static_cast<uint32_t*>(buffers[kBindChanged].mapped) + static_cast<size_t>(batchIndex) * pictureLines;
    for (uint32_t line = batch.first; line < batch.last; ++line)
    {
        // (a line between two runs is not drawn, or drawn again as it was queued)
        const uint8_t state = lineState[line];
        const bool lineChanged = changed[line] != 0;
        changed[line] = 0;
        if (!(state & pending))
            continue;
        if (!ok || (state & cpuAfter))
        {
            // Lost (the GPU failed: the row keeps its pixels until the CPU draws it), or the CPU's line is there now
            lineState[line] = static_cast<uint8_t>(state & ~(pending | cpuAfter | kLineOwned));
            continue;
        }
        lineState[line] = static_cast<uint8_t>((state & ~pending) | kLineOwned);
        if (lineChanged)
        {
            ReadBack(batchIndex, line);
            ++stats.linesRead;
        }
    }
}

void GpuDrawingDelete::operator()(GpuDrawing* gpu) const
{
    delete gpu;
}

const char* GpuProbe(bool& available)
{
    const Probe& probe = ProbeOnce();
    available = probe.available;
    return probe.text.c_str();
}

namespace
{
std::atomic<bool> failNextOpen{false}; // tests: the next device made fails
std::atomic<bool> openInline{false};   // tests: devices made at the first lines, on the thread that draws
} // namespace

struct GpuOpening
{
    std::thread thread;
    std::atomic<bool> done{false};
    // Written by the thread before `done`: the device, or none and why
    std::unique_ptr<GpuDrawing, GpuDrawingDelete> gpu;
    std::string error;
};

void GpuOpeningDelete::operator()(GpuOpening* opening) const
{
    if (opening->thread.joinable())
        opening->thread.join();
    delete opening;
}

namespace
{

void OpenOnItsThread(GpuOpening& opening, bool fail, EveThreadStartCallback onStart, void* user)
{
    if (onStart)
        onStart(user, "gpu");
    std::string error = fail ? "a test" : "";
    std::unique_ptr<GpuDevice> device = error.empty() ? Devices().Take(error) : nullptr;
    std::unique_ptr<GpuDrawing, GpuDrawingDelete> gpu;
    if (device)
    {
        // (a failed allocation evaluates no constructor argument: `device` is then still here)
        gpu.reset(new (std::nothrow) GpuDrawing(std::move(device)));
        if (!gpu)
        {
            Devices().Give(std::move(device), false);
            error = "out of memory";
        }
    }
    if (error.empty() && !(gpu->Open(error) && gpu->WarmUp(error)) && error.empty())
        error = "the device could not be made";
    if (!error.empty())
        gpu.reset();
    opening.gpu = std::move(gpu);
    opening.error = std::move(error);
    opening.done.store(true, std::memory_order_release);
}

// The device of the thread that draws, once made (false: not yet, or it could not be: chip.gpuFailed)
bool TakeDevice(EveChip& chip)
{
    if (!chip.gpuOpening)
    {
        std::unique_ptr<GpuOpening, GpuOpeningDelete> opening(new (std::nothrow) GpuOpening());
        std::string error = opening ? "" : "out of memory";
        if (opening)
        {
            const bool fail = failNextOpen.exchange(false);
            if (openInline.load())
                OpenOnItsThread(*opening, fail, nullptr, nullptr); // the thread that draws: not one of the library's
            else
            {
                try
                {
                    opening->thread = std::thread(OpenOnItsThread, std::ref(*opening), fail, chip.threadStart,
                                                  chip.threadStartUser);
                }
                catch (const std::system_error&)
                {
                    error = "no thread to make the device on";
                }
            }
        }
        if (!error.empty())
        {
            chip.gpuFailed = true;
            chip.gpuFailure = "the GPU drawing could not start: " + error;
            return false;
        }
        chip.gpuOpening = std::move(opening);
    }
    if (!chip.gpuOpening->done.load(std::memory_order_acquire))
        return false;
    const std::unique_ptr<GpuOpening, GpuOpeningDelete> opening = std::move(chip.gpuOpening); // its thread ends
    if (!opening->gpu)
    {
        chip.gpuFailed = true;
        chip.gpuFailure = "the GPU drawing could not start: " + opening->error;
        return false;
    }
    chip.gpu = std::move(opening->gpu);
    return true;
}

} // namespace

bool GpuQueueLines(EveChip& chip, uint32_t first, uint32_t last, uint32_t width)
{
    if (!chip.gpu && (chip.gpuFailed || !TakeDevice(chip)))
        return false;
    return chip.gpu->Queue(chip, first, last, width);
}

void GpuLineFromCpu(EveChip& chip, uint32_t screenLine)
{
    GpuDrawing* gpu = chip.gpu.get();
    if (!gpu)
        return;
    const uint32_t first = screenLine == UINT32_MAX ? 0 : screenLine;
    const uint32_t last = screenLine == UINT32_MAX ? kMaxLines : std::min(screenLine + 1, kMaxLines);
    for (uint32_t line = first; line < last; ++line)
    {
        const uint8_t state = gpu->lineState[line];
        gpu->lineState[line] =
            static_cast<uint8_t>((state | ((state & kLinePendingBits) << kBatches)) & ~kLineOwned);
    }
}

void GpuFlush(EveChip& chip)
{
    if (chip.gpu)
        chip.gpu->Flush();
}

void GpuSubmit(EveChip& chip)
{
    if (chip.gpu)
        chip.gpu->Submit();
}

void GpuComplete(EveChip& chip)
{
    if (chip.gpu)
        chip.gpu->CompleteAll();
}

void GpuInvalidate(EveChip& chip)
{
    // Every page sent again and every band drawn again (a state load may change the drawing registers without a
    // write), as the CPU keeps no line
    if (chip.gpu)
    {
        chip.gpu->memoryValid = false;
        chip.gpu->drawRegs = UINT64_MAX;
    }
}

void GpuFailForTest(EveChip& chip, bool open)
{
    if (open)
        failNextOpen = true;
    else if (chip.gpu)
        chip.gpu->failWaits = true;
}

void GpuOpenInlineForTest(bool inlineOpen)
{
    openInline = inlineOpen;
}

uint64_t GpuDevicesMadeForTest()
{
    return Devices().made.load();
}

size_t GpuIdleDevicesForTest()
{
    GpuDevicePool& pool = Devices();
    const std::lock_guard<std::mutex> guard(pool.lock);
    return pool.idle.size();
}

void GpuAddStats(const EveChip& chip, EveGpuDrawingStats& out)
{
    const GpuDrawing* gpu = chip.gpu.get();
    const std::string& failure = gpu && gpu->broken ? gpu->failure : chip.gpuFailure;
    if (!failure.empty())
    {
        const size_t length = std::min(failure.size(), sizeof(out.failure) - 1);
        std::memcpy(out.failure, failure.data(), length);
        out.failure[length] = '\0';
    }
    if (!gpu)
        return;
    const EveGpuDrawingStats& s = gpu->stats;
    std::memcpy(out.device, s.device, sizeof(out.device));
    out.lines += s.lines;
    out.dispatches += s.dispatches;
    out.submissions += s.submissions;
    out.pages += s.pages;
    out.linesRead += s.linesRead;
    out.waitNs += s.waitNs;
}

#else // !EVE_HAS_GPU

struct GpuDrawing
{
};

struct GpuOpening
{
};

void GpuOpeningDelete::operator()(GpuOpening* opening) const
{
    delete opening;
}

void GpuDrawingDelete::operator()(GpuDrawing* gpu) const
{
    delete gpu;
}

const char* GpuProbe(bool& available)
{
    available = false;
    return "EveSetGpuDrawing: the library was built without EVE_GPU";
}

bool GpuQueueLines(EveChip&, uint32_t, uint32_t, uint32_t)
{
    return false;
}

void GpuLineFromCpu(EveChip&, uint32_t)
{
}

void GpuFlush(EveChip&)
{
}

void GpuSubmit(EveChip&)
{
}

void GpuComplete(EveChip&)
{
}

void GpuInvalidate(EveChip&)
{
}

void GpuFailForTest(EveChip&, bool)
{
}

void GpuOpenInlineForTest(bool)
{
}

uint64_t GpuDevicesMadeForTest()
{
    return 0;
}

size_t GpuIdleDevicesForTest()
{
    return 0;
}

void GpuAddStats(const EveChip&, EveGpuDrawingStats&)
{
}

#endif

void GpuMergeStats(const EveGpuDrawingStats& from, EveGpuDrawingStats& out)
{
    if (from.device[0])
        std::memcpy(out.device, from.device, sizeof(out.device));
    if (from.failure[0])
        std::memcpy(out.failure, from.failure, sizeof(out.failure));
    out.lines += from.lines;
    out.dispatches += from.dispatches;
    out.submissions += from.submissions;
    out.pages += from.pages;
    out.linesRead += from.linesRead;
    out.waitNs += from.waitNs;
}

} // namespace EveLib

using namespace EveLib;

extern "C" {

int EveSetGpuDrawing(EveChip* chip, int on)
{
    SetLastError("");
    bool available = false;
    const char* why = GpuProbe(available);
    if (on && !available)
    {
        SetLastError(why);
        on = 0;
    }
    // unreal-ng's VDAC4 profile: its memory map (RAM_G up to 3 MB, the ROM moved and blank before the font copy) and its
    // PALETTED8 (ARGB8888 entries) are not the shader's, so it draws on the CPU
    if (on && chip->vdac4)
    {
        SetLastError("EveSetGpuDrawing: the VDAC4 profile draws on the CPU");
        on = 0;
    }
    if (!on && chip->gpuDrawing)
    {
        // The lines queued go to the frame buffer; the devices go (a renderer's when it takes the setting)
        AsyncFlushGpu(*chip);
        GpuFlush(*chip);
        chip->gpu.reset();
        chip->gpuOpening.reset();
    }
    chip->gpuDrawing = on != 0;
    chip->gpuFailed = false;
    chip->gpuFailure.clear();
    return on ? 1 : 0;
}

int EveGetGpuDrawingStats(const EveChip* chip, EveGpuDrawingStats* out)
{
    EveGpuDrawingStats stats{};
    GpuAddStats(*chip, stats);
    AsyncAddGpuStats(*chip, stats);
    if (out)
        *out = stats;
    return chip->gpuDrawing ? 1 : 0;
}

} // extern "C"
