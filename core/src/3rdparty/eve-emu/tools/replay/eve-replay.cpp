// eve-replay - replays an .evr bus capture into the library and checks it.
//
// The capture (unreal-ng docs/inprogress/2026-10-01-tsconf-vdac2/vdac2-test-corpus.md §4)
// holds every chip select change and every byte on the FT812's bus with the chip's answer,
// stamped with system clocks, and a record at each frame end with a hash of the picture.
// Replaying it drives the chip alone: every answer byte and every frame count must match,
// and every drawn frame's hash. The run also measures how fast the library is against the
// chip's real time - the reference workload for performance work.
//
//   eve-replay <capture.evr> [--rom <ft81x.rom>] [--frames N] [--threads N] [--async] [--gpu] [--hashes FILE] [--no-draw] [--draw-every N] [--no-hash] [--all-mismatches] [--quiet] [--profile FROM TO]
//              [--png N FILE | --png FROM TO DIR] [--display-log [FILE]] [--display-log-from FROM TO] [--hazards [FILE]]
//              [--scene N DIR]
//
//   --threads N  lines drawn by N threads; --async  drawn on the library's renderer thread
//   (EveSetAsyncDrawing), each frame checked once the renderer is idle; --gpu  the lines that replay the recorded
//   walk drawn on the GPU (EveSetGpuDrawing; a library built with EVE_GPU), its work reported at the end
//   --no-draw  the chip draws nothing (timing only); --draw-every N  only every Nth frame is drawn
//   (EveSetFrameDrop EVE_DRAW_REQUESTED, a host showing that many fewer frames), the others pass with their
//   REG_TAG and handles only and are not checked; --no-hash  draws, but skips the picture
//   check (its hashing is the harness's cost, not the library's)
//
//   --png N FILE: after the capture's frame N (1-based, frame records as --scene), writes the output picture
//   as an RGB PNG into FILE and stops; --png FROM TO DIR: frames FROM..TO into DIR/frame-NNNNNN.png (the
//   capture's frame number), stopping after TO. The picture is the output buffer at the frame record: with
//   --draw-every, an undrawn frame's file holds the last frame drawn. Not with --no-draw
//
//   --display-log [FILE]: the display list swap log (EveSetSwapObserver), one row per requested or applied swap, as
//   TSV with a header line into FILE, or onto stdout without one (the next argument is FILE unless it starts with
//   '-' or ends in .evr), and a summary (lines "display: ..."); columns in eve-display-log.h. Works with --no-draw.
//   --display-log-from FROM TO: only the swaps before the frame records FROM..TO (1-based), stopping after TO
//   --hazards [FILE]: host and coprocessor writes into RAM_G bytes the shown or the pending display list reads as
//   bitmaps (EveSetRamGWriteObserver), one row per write range and bitmap hit, TSV into FILE or onto stdout (FILE as
//   for --display-log), and a summary (lines "hazards: ..."); columns and the bitmaps' extent in eve-hazards.h
//
//   eve-replay-profile (the same tool on a library built with EVE_PROFILE) also takes
//   --scene N DIR: after the capture's frame N (1-based), writes the chip's state as a still
//   scene into DIR (tools/scene/eve-scene.h) and stops.
//   --profile FROM TO: counts what the frames FROM..TO (capture frame records, 1-based)
//   cost - bitmap spans by format, filter, path, matrix and pipeline, other primitives,
//   display list lines - and prints the table at the end
//
// The output buffer follows what the capturing host did: HSIZE x VSIZE ARGB8888, filled
// with opaque black when (re)sized, resized after a frame end when the mode changed.

#include "eve-display-log.h"
#include "eve-hazards.h"

#include <eve/eve.h>
#include <miniz.h>

#ifdef EVE_PROFILE
#include <algorithm>
#include "eve-profile.h"
#endif

#include <chrono>
#include <ctime>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <string>
#include <vector>
#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

namespace
{

constexpr uint8_t kSelect = 1;
constexpr uint8_t kByte = 2;
constexpr uint8_t kFrame = 3;
constexpr uint8_t kPowerOn = 4;
constexpr uint8_t kEnd = 5;
constexpr uint8_t kState = 6;
constexpr size_t kHeaderSize = 64;
constexpr uint32_t kOpaqueBlack = 0xFF000000u;

#ifdef EVE_PROFILE
const char* FormatName(uint8_t f)
{
    static const char* names[] = {"ARGB1555", "L1", "L4", "L8", "RGB332", "ARGB2", "ARGB4", "RGB565", "PALETTED",
                                  "TEXT8X8", "TEXTVGA", "BARGRAPH", "?12", "?13", "PALETTED565", "PALETTED4444",
                                  "PALETTED8", "L2"};
    return f < sizeof(names) / sizeof(names[0]) ? names[f] : "?";
}

const char* PrimitiveName(uint8_t p)
{
    static const char* names[] = {"CLEAR?", "BITMAPS", "POINTS", "LINES", "LINE_STRIP", "EDGE_STRIP_R", "EDGE_STRIP_L",
                                  "EDGE_STRIP_A", "EDGE_STRIP_B", "RECTS"};
    return p < sizeof(names) / sizeof(names[0]) ? names[p] : "?";
}

void PrintProfile(uint64_t from, uint64_t to, uint64_t frames)
{
    using namespace EveLib;
    const ProfileCounters& c = Profile();
    const double lineNs = static_cast<double>(c.lines.nanos);
    std::printf("\nprofile: frames %llu..%llu (%llu frames), %llu lines drawn, %.1f ms drawing (%.2f ms per frame), "
                "%.0f commands per line\n",
                static_cast<unsigned long long>(from), static_cast<unsigned long long>(to),
                static_cast<unsigned long long>(frames), static_cast<unsigned long long>(c.lines.calls), lineNs / 1e6,
                frames ? lineNs / 1e6 / static_cast<double>(frames) : 0.0,
                c.lines.calls ? static_cast<double>(c.lines.pixels) / static_cast<double>(c.lines.calls) : 0.0);
    std::vector<std::pair<ProfileBitmapKey, ProfileCell>> rows(c.bitmaps.begin(), c.bitmaps.end());
    std::sort(rows.begin(), rows.end(), [](const auto& x, const auto& y) { return x.second.nanos > y.second.nanos; });
    std::printf("%-12s %-8s %-5s %-8s %-8s %10s %12s %8s %7s\n", "format", "filter", "path", "matrix", "pipeline",
                "spans", "pixels", "ns/px", "share");
    uint64_t bitmapNs = 0;
    for (const auto& [k, cell] : rows)
    {
        bitmapNs += cell.nanos;
        std::printf("%-12s %-8s %-5s %-8s %-8s %10llu %12llu %8.2f %6.1f%%\n", FormatName(k.format),
                    k.filter ? "BILINEAR" : "NEAREST", k.fast ? "fast" : "slow",
                    k.matrix == ProfileMatrix::Identity ? "identity" : k.matrix == ProfileMatrix::Scaled ? "scaled" : "rotated",
                    k.defaultPipeline ? "default" : "other", static_cast<unsigned long long>(cell.calls),
                    static_cast<unsigned long long>(cell.pixels),
                    cell.pixels ? static_cast<double>(cell.nanos) / static_cast<double>(cell.pixels) : 0.0,
                    lineNs > 0 ? 100.0 * static_cast<double>(cell.nanos) / lineNs : 0.0);
    }
    uint64_t primitiveNs = 0;
    for (const auto& [p, cell] : c.primitives)
    {
        primitiveNs += cell.nanos;
        std::printf("%-12s %-8s %-5s %-8s %-8s %10llu %12s %8s %6.1f%%\n", PrimitiveName(p), "-", "-", "-", "-",
                    static_cast<unsigned long long>(cell.calls), "-", "-",
                    lineNs > 0 ? 100.0 * static_cast<double>(cell.nanos) / lineNs : 0.0);
    }
    {
        std::vector<std::pair<uint64_t, int>> ops;
        for (int op = 0; op < 256; ++op)
            if (c.opcodes[op])
                ops.push_back({c.opcodes[op], op});
        std::sort(ops.rbegin(), ops.rend());
        std::printf("display list words by opcode (per walked line):");
        for (size_t k = 0; k < ops.size() && k < 14; ++k)
            std::printf(" %02X:%.1f", ops[k].second,
                        c.lines.calls > c.planReplays ? static_cast<double>(ops[k].first) / static_cast<double>(c.lines.calls - c.planReplays) : 0.0);
        std::printf("\n");
        const double ln = c.lines.calls ? static_cast<double>(c.lines.calls) : 1.0;
        std::printf("fast span tails: %.1f %% of their pixels modulated, %.1f %% SIMD blend; fast NEAREST rows: decode %.0f ms (%.1f %% of the pixels kept from the line before), tail %.0f ms\n",
                    c.finishPixels ? 100.0 * static_cast<double>(c.modulatePixels) / static_cast<double>(c.finishPixels) : 0.0,
                    c.finishPixels ? 100.0 * static_cast<double>(c.simdBlendPixels) / static_cast<double>(c.finishPixels) : 0.0,
                    static_cast<double>(c.decodeNanos) / 1e6,
                    c.finishPixels ? 100.0 * static_cast<double>(c.decodeReusedPixels) / static_cast<double>(c.finishPixels) : 0.0,
                    static_cast<double>(c.finishNanos) / 1e6);
        {
            std::vector<std::pair<uint64_t, int64_t>> as;
            for (const auto& [a, px] : c.scaleAPixels)
                as.push_back({px, a});
            std::sort(as.rbegin(), as.rend());
            std::printf("axis-aligned NEAREST pixels by transform A:");
            for (size_t k = 0; k < as.size() && k < 8; ++k)
                std::printf(" %lld:%.0fM", static_cast<long long>(as[k].second), static_cast<double>(as[k].first) / 1e6);
            std::printf("\n");
        }
        std::printf("lines replayed from a recorded walk: %.1f %%, lines kept (not drawn again): %llu, by their own steps: %llu\n",
                    100.0 * static_cast<double>(c.planReplays) / ln, static_cast<unsigned long long>(c.linesKept),
                    static_cast<unsigned long long>(c.linesKeptBySteps));
        // A replayed line skips the bitmaps that miss it before DrawBitmap
        std::printf("bitmap vertices reaching DrawBitmap per drawn line: %.1f, missing the line: %.1f, outside the scissor: %.1f\n",
                    static_cast<double>(c.bitmapVertices) / ln, static_cast<double>(c.bitmapMissY) / ln,
                    static_cast<double>(c.bitmapMissX) / ln);
    }
    for (const auto& [pipeline, pixels] : c.generalBlends)
        std::printf("general blend: %-40s %llu pixels\n", pipeline.c_str(), static_cast<unsigned long long>(pixels));
    for (const auto& [why, count] : c.fastRejects)
        std::printf("fast path declined: %-36s %llu spans\n", why.c_str(), static_cast<unsigned long long>(count));
    const double rest = lineNs - static_cast<double>(bitmapNs + primitiveNs);
    std::printf("%-12s %70s %6.1f%%\n", "rest", "(display list walk, clear, line output)", lineNs > 0 ? 100.0 * rest / lineNs : 0.0);
}
#endif

bool ReadFile(const char* path, std::vector<uint8_t>& out)
{
    FILE* f = std::fopen(path, "rb");
    if (!f)
        return false;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(static_cast<size_t>(size));
    const bool ok = std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

uint64_t HashPicture(const uint32_t* pixels, size_t count)
{
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < count; i++)
    {
        const uint32_t pixel = pixels[i];
        for (int b = 0; b < 4; b++)
        {
            hash ^= static_cast<uint8_t>(pixel >> (8 * b));
            hash *= 1099511628211ull;
        }
    }
    return hash;
}

// The time in EveAdvance is read around every call (a capture makes millions): on macOS
// steady_clock reads mach_continuous_time (about 17 ns a read), mach_absolute_time the counter
// itself (about 6). Ticks, summed, then converted once.
uint64_t AdvanceTicks()
{
#if defined(__APPLE__)
    return mach_absolute_time();
#else
    return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

double AdvanceTicksSeconds(uint64_t ticks)
{
#if defined(__APPLE__)
    mach_timebase_info_data_t base{};
    mach_timebase_info(&base);
    constexpr double kNsPerSecond = 1e9;
    return static_cast<double>(ticks) * base.numer / base.denom / kNsPerSecond;
#else
    using Tick = std::chrono::steady_clock::duration;
    return std::chrono::duration<double>(Tick(static_cast<Tick::rep>(ticks))).count();
#endif
}

// The capture's hash is a byte-wise chain, run serially: a picture equal to the last one
// hashed (a game draws the same frame for several) takes its hash, the compare and the copy
// costing a fraction of the chain; a new one is hashed on a thread of its own while the
// replay goes on, its result taken in frame order (PendingFrame)
class PictureHasher
{
public:
    std::shared_future<uint64_t> operator()(const std::vector<uint32_t>& pixels)
    {
        if (last_ && last_->size() == pixels.size() &&
            std::memcmp(last_->data(), pixels.data(), pixels.size() * sizeof(uint32_t)) == 0)
            return hash_;
        last_ = std::make_shared<const std::vector<uint32_t>>(pixels);
        std::shared_ptr<const std::vector<uint32_t>> picture = last_;
        hash_ = std::async(std::launch::async, [picture]() { return HashPicture(picture->data(), picture->size()); }).share();
        return hash_;
    }

private:
    std::shared_ptr<const std::vector<uint32_t>> last_;
    std::shared_future<uint64_t> hash_;
};

// A frame whose picture hash is still being computed: what its checks need
struct PendingFrame
{
    std::shared_future<uint64_t> hash;
    uint64_t count;    // the capture's frame count
    uint64_t frames;   // its frame record's number
    uint64_t clock;
    uint64_t expected; // the capture's hash
    bool write;        // to --hashes
    bool compare;
};

// Hashes in flight before the replay waits for the oldest (each holds a picture's copy)
constexpr size_t kHashesInFlight = 8;

struct Output
{
    std::vector<uint32_t> pixels;
    uint16_t width = 0;
    uint16_t height = 0;
    bool draw = true;

    /// Size for the chip's mode and hand it over; true when the size changed
    bool Configure(EveChip* chip)
    {
        EveTiming timing{};
        EveGetTiming(chip, &timing);
        const uint16_t w = timing.hsize ? timing.hsize : 1;
        const uint16_t h = timing.vsize ? timing.vsize : 1;
        const bool resized = w != width || h != height || pixels.empty();
        // EveSetOutput first catches up the lines the chip owes into the buffer it has: the old one lives until then
        std::vector<uint32_t> old;
        if (resized)
        {
            width = w;
            height = h;
            old.swap(pixels);
            pixels.assign(static_cast<size_t>(w) * h, kOpaqueBlack);
        }
        EveSetOutput(chip, pixels.data(), w, w, h, draw ? 1 : 0);
        return resized;
    }
};

// eve-replay --png: the frames to write and where
struct PngRequest
{
    uint64_t from = 0, to = 0;  // capture frame records, 1-based; 0: none
    const char* path = nullptr; // FILE for one frame, DIR for a range
    bool range = false;

    bool Wants(uint64_t frame) const { return from != 0 && frame >= from && frame <= to; }
    std::string FileFor(uint64_t frame) const
    {
        if (!range)
            return path;
        constexpr int kFrameDigits = 6;
        char name[32];
        std::snprintf(name, sizeof(name), "/frame-%0*llu.png", kFrameDigits, static_cast<unsigned long long>(frame));
        return std::string(path) + name;
    }
};

bool IsNumber(const char* text)
{
    if (!*text)
        return false;
    for (; *text; ++text)
        if (*text < '0' || *text > '9')
            return false;
    return true;
}

// The ARGB8888 output as an RGB PNG (miniz, best speed: a range of frames is written as it replays)
bool WritePng(const std::vector<uint32_t>& pixels, uint16_t width, uint16_t height, const std::string& file)
{
    constexpr int kChannels = 3;
    constexpr mz_uint kLevel = MZ_BEST_SPEED;
    std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * kChannels);
    for (size_t i = 0; i < pixels.size() && i * kChannels < rgb.size(); ++i)
    {
        rgb[i * kChannels + 0] = static_cast<uint8_t>(pixels[i] >> 16);
        rgb[i * kChannels + 1] = static_cast<uint8_t>(pixels[i] >> 8);
        rgb[i * kChannels + 2] = static_cast<uint8_t>(pixels[i]);
    }
    size_t size = 0;
    void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb.data(), width, height, kChannels, &size, kLevel, MZ_FALSE);
    if (!png)
    {
        std::fprintf(stderr, "eve-replay: cannot encode the PNG for %s\n", file.c_str());
        return false;
    }
    bool ok = false;
    if (FILE* f = std::fopen(file.c_str(), "wb"))
    {
        ok = std::fwrite(png, 1, size, f) == size;
        ok = std::fclose(f) == 0 && ok;
    }
    mz_free(png);
    if (!ok)
        std::fprintf(stderr, "eve-replay: cannot write %s\n", file.c_str());
    return ok;
}

} // namespace

// The chip as a still scene (tools/scene/eve-scene.h): RAM_G, the active list, the
// registers, the clocks and the picture just drawn
template <typename OutputT>
bool WriteScene(const EveChip* chip, uint32_t externalClock, const OutputT& output, const std::string& dir)
{
    constexpr uint32_t kRamGSize = 0x100000, kDlWords = 2048, kRegBase = 0x302000, kRegSize = 0x1000;
    auto write = [&](const char* name, const void* data, size_t size) {
        FILE* f = std::fopen((dir + "/" + name).c_str(), "wb");
        if (!f)
            return false;
        const bool ok = std::fwrite(data, 1, size, f) == size;
        std::fclose(f);
        return ok;
    };
    std::vector<uint8_t> ramG(kRamGSize), regs(kRegSize);
    for (uint32_t a = 0; a < kRamGSize; ++a)
        ramG[a] = EvePeek(chip, a);
    for (uint32_t a = 0; a < kRegSize; ++a)
        regs[a] = EvePeek(chip, kRegBase + a);
    std::vector<uint32_t> dl(kDlWords, 0);
    EveGetDisplayList(chip, 1, dl.data(), dl.size());
    std::vector<uint32_t> picture{output.width, output.height};
    picture.insert(picture.end(), output.pixels.begin(), output.pixels.end());
    const std::string meta = "external_clock " + std::to_string(externalClock) + "\nsystem_clock " +
                             std::to_string(EveSystemClockHz(chip)) + "\n";
    if (!write("ramg.bin", ramG.data(), ramG.size()) || !write("regs.bin", regs.data(), regs.size()) ||
        !write("dl.bin", dl.data(), dl.size() * sizeof(uint32_t)) ||
        !write("picture.bin", picture.data(), picture.size() * sizeof(uint32_t)) ||
        !write("meta.txt", meta.data(), meta.size()))
    {
        std::fprintf(stderr, "eve-replay: cannot write the scene into %s\n", dir.c_str());
        return false;
    }
    std::printf("scene: frame written to %s\n", dir.c_str());
    return true;
}

int main(int argc, char** argv)
{
#ifdef EVE_PROFILE
    uint64_t profileFrom = 1, profileTo = UINT64_MAX;
    bool profileReported = false;
    EveLib::ProfileReset();
#endif
    const char* capturePath = nullptr;
    const char* romPath = nullptr;
    uint64_t frameLimit = 0;
    bool draw = true;
    bool quiet = false;
    uint32_t threads = 1;       // --threads N: lines drawn by N threads (EveSetDrawThreads)
    bool async = false;         // --async: drawn on the renderer thread (EveSetAsyncDrawing)
    bool gpu = false;           // --gpu: drawn on the GPU (EveSetGpuDrawing)
    const char* hashesPath = nullptr; // --hashes FILE: every drawn frame's picture hash, one per line
    bool allMismatches = false; // --all-mismatches: every picture mismatch, not only the first
    bool hashes = true;
    uint64_t drawEvery = 0;     // --draw-every N: one frame in N drawn (0: every frame)
    uint64_t sceneFrame = 0;
    const char* sceneDir = nullptr;
    PngRequest png;
    bool displayLog = false;            // --display-log
    const char* displayLogPath = nullptr; // its FILE; nullptr: stdout
    uint64_t displayFrom = 0, displayTo = 0; // --display-log-from FROM TO
    bool hazardLog = false;               // --hazards
    const char* hazardPath = nullptr;     // its FILE; nullptr: stdout
    // An optional FILE after an option: the next argument unless it starts with '-' or ends in .evr
    const auto optionalFile = [&](int& i) -> const char* {
        const char* next = i + 1 < argc ? argv[i + 1] : nullptr;
        constexpr char kCaptureSuffix[] = ".evr";
        const size_t suffix = sizeof(kCaptureSuffix) - 1;
        const size_t length = next ? std::strlen(next) : 0;
        if (next && next[0] != '-' && !(length >= suffix && !std::strcmp(next + length - suffix, kCaptureSuffix)))
            return argv[++i];
        return nullptr;
    };
    for (int i = 1; i < argc; i++)
    {
        if (!std::strcmp(argv[i], "--rom") && i + 1 < argc)
            romPath = argv[++i];
        else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc)
            frameLimit = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--no-draw"))
            draw = false;
        else if (!std::strcmp(argv[i], "--quiet"))
            quiet = true;
#ifdef EVE_PROFILE
        else if (!std::strcmp(argv[i], "--profile") && i + 2 < argc)
        {
            profileFrom = std::strtoull(argv[++i], nullptr, 10);
            profileTo = std::strtoull(argv[++i], nullptr, 10);
        }
#endif
        else if (!std::strcmp(argv[i], "--all-mismatches"))
            allMismatches = true;
        else if (!std::strcmp(argv[i], "--hashes") && i + 1 < argc)
            hashesPath = argv[++i];
        else if (!std::strcmp(argv[i], "--async"))
            async = true;
        else if (!std::strcmp(argv[i], "--gpu"))
            gpu = true;
        else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc)
            threads = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (!std::strcmp(argv[i], "--draw-every") && i + 1 < argc)
            drawEvery = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--no-hash"))
            hashes = false;
        else if (!std::strcmp(argv[i], "--png") && i + 2 < argc)
        {
            // FROM TO DIR when the second is a number too and a third follows; else N FILE
            png.range = i + 3 < argc && IsNumber(argv[i + 2]);
            png.from = std::strtoull(argv[++i], nullptr, 10);
            png.to = png.range ? std::strtoull(argv[++i], nullptr, 10) : png.from;
            png.path = argv[++i];
            if (png.from == 0 || png.to < png.from)
            {
                std::fprintf(stderr, "eve-replay: --png frames are 1-based, FROM <= TO\n");
                return 2;
            }
        }
        else if (!std::strcmp(argv[i], "--display-log"))
        {
            displayLog = true;
            displayLogPath = optionalFile(i);
        }
        else if (!std::strcmp(argv[i], "--hazards"))
        {
            hazardLog = true;
            hazardPath = optionalFile(i);
        }
        else if (!std::strcmp(argv[i], "--display-log-from") && i + 2 < argc)
        {
            displayLog = true;
            displayFrom = std::strtoull(argv[++i], nullptr, 10);
            displayTo = std::strtoull(argv[++i], nullptr, 10);
            if (displayFrom == 0 || displayTo < displayFrom)
            {
                std::fprintf(stderr, "eve-replay: --display-log-from frames are 1-based, FROM <= TO\n");
                return 2;
            }
        }
        else if (!std::strcmp(argv[i], "--scene") && i + 2 < argc)
        {
            sceneFrame = std::strtoull(argv[++i], nullptr, 10);
            sceneDir = argv[++i];
        }
        else
            capturePath = argv[i];
    }
    if (!capturePath)
    {
        std::fprintf(stderr, "usage: eve-replay <capture.evr> [--rom ft81x.rom] [--frames N] [--threads N] [--async] [--gpu] [--hashes FILE] [--no-draw] [--draw-every N] [--no-hash] [--all-mismatches] [--quiet] [--profile FROM TO] [--png N FILE | --png FROM TO DIR] [--display-log [FILE]] [--display-log-from FROM TO] [--hazards [FILE]]\n");
        return 2;
    }

    if (png.from && !draw)
    {
        std::fprintf(stderr, "eve-replay: --png needs the drawing (not with --no-draw)\n");
        return 2;
    }
    uint64_t pngWritten = 0;

    std::vector<uint8_t> file;
    if (!ReadFile(capturePath, file) || file.size() < kHeaderSize || std::memcmp(file.data(), "EVR1", 4) != 0)
    {
        std::fprintf(stderr, "eve-replay: '%s' is not an .evr capture\n", capturePath);
        return 2;
    }
    auto le = [&](size_t at, int bytes) {
        uint64_t v = 0;
        for (int b = 0; b < bytes; b++)
            v |= static_cast<uint64_t>(file[at + static_cast<size_t>(b)]) << (8 * b);
        return v;
    };
    const uint32_t headerSize = static_cast<uint32_t>(le(4, 4));
    const uint32_t chipModel = static_cast<uint32_t>(le(8, 4));  // 812: FT812, 4: the VDAC4 board's FT812
    const uint32_t externalClock = static_cast<uint32_t>(le(12, 4));
    const uint32_t romSize = static_cast<uint32_t>(le(36, 4));

    std::vector<uint8_t> rom;
    if (romPath && !ReadFile(romPath, rom))
    {
        std::fprintf(stderr, "eve-replay: cannot read the ROM '%s'\n", romPath);
        return 2;
    }
    if (romSize && rom.size() != romSize)
        std::fprintf(stderr, "eve-replay: warning: the capture ran with a %u-byte ROM, replaying with %zu bytes\n",
                     romSize, rom.size());

    EveConfig config{};
    config.structSize = sizeof(EveConfig);
    config.model = chipModel == 4 ? EVE_MODEL_VDAC4 : EVE_MODEL_FT812;
    config.externalClockHz = externalClock;
    config.romImage = rom.empty() ? nullptr : rom.data();
    config.romImageSize = rom.size();
    EveChip* chip = EveCreate(&config);
    if (!chip)
    {
        std::fprintf(stderr, "eve-replay: EveCreate failed: %s\n", EveLastError());
        return 2;
    }

    EveSetDrawThreads(chip, threads);
    if (gpu && !EveSetGpuDrawing(chip, 1))
    {
        std::fprintf(stderr, "eve-replay: %s\n", EveLastError());
        return 2;
    }
    if (drawEvery > 1)
    {
        EveSetFrameDrop(chip, EVE_DRAW_REQUESTED);
        EveRequestFrame(chip);
    }
    if (async && EveSetAsyncDrawing(chip, 1, nullptr, nullptr) != 0)
    {
        std::fprintf(stderr, "eve-replay: %s\n", EveLastError());
        return 2;
    }
    FILE* hashesFile = hashesPath ? std::fopen(hashesPath, "w") : nullptr;
    // The swap log: the observer runs on this thread, inside the SPI and EveAdvance calls
    uint64_t frames = 0; // frame records replayed
    EveReplay::DisplayLog swaps;
    EveReplay::HazardLog hazards;
    struct SwapContext
    {
        EveChip* chip;
        EveReplay::DisplayLog* log;     // nullptr: no --display-log
        EveReplay::HazardLog* hazards;  // nullptr: no --hazards
        const uint64_t* frames;
    } swapContext{chip, displayLog ? &swaps : nullptr, hazardLog ? &hazards : nullptr, &frames};
    FILE* displayFile = nullptr;
    if (displayLog)
    {
        displayFile = displayLogPath ? std::fopen(displayLogPath, "w") : stdout;
        if (!displayFile)
        {
            std::fprintf(stderr, "eve-replay: cannot write '%s'\n", displayLogPath);
            return 2;
        }
        swaps.Limit(displayFrom, displayTo);
        swaps.Start(displayFile);
    }
    FILE* hazardFile = nullptr;
    if (hazardLog)
    {
        hazardFile = hazardPath ? std::fopen(hazardPath, "w") : stdout;
        if (!hazardFile)
        {
            std::fprintf(stderr, "eve-replay: cannot write '%s'\n", hazardPath);
            return 2;
        }
        hazards.Start(hazardFile);
        EveSetRamGWriteObserver(chip, [](void* user, uint32_t address, uint8_t source, uint64_t at) {
            const SwapContext& c = *static_cast<const SwapContext*>(user);
            c.hazards->Add(c.chip, address, source, at, *c.frames + 1);
        }, &swapContext);
    }
    if (displayLog || hazardLog)
        EveSetSwapObserver(chip, [](void* user, const EveSwapEvent* event) {
            const SwapContext& c = *static_cast<const SwapContext*>(user);
            if (c.hazards && event->kind == EVE_SWAP_APPLIED)
                c.hazards->Flush(); // a write range does not go on across a swap
            if (!c.log)
                return;
            EveTiming timing{};
            EveGetTiming(c.chip, &timing);
            c.log->Add(*event, *c.frames + 1, timing);
        }, &swapContext);
    Output output;
    output.draw = draw;
    output.Configure(chip);

    uint64_t clock = 0;
    uint64_t base = 0;  // chip clock of the stream's clock 0 (a state record sets it)
    uint64_t bytes = 0, selects = 0, drawnCompared = 0;
    uint64_t misoMismatches = 0, frameCountMismatches = 0, hashMismatches = 0;
    PictureHasher hashPicture;
    uint64_t firstBadClock = 0;
    bool ended = false;
    size_t pos = headerSize;
    const auto start = std::chrono::steady_clock::now();
    const std::clock_t cpuStart = std::clock();
    uint64_t advanceTicks = 0;

    auto advanceTo = [&](uint64_t target) {
        const uint64_t now = EveTotalClocks(chip) - base;
        if (target > now)
        {
            const uint64_t t0 = AdvanceTicks();
            EveAdvance(chip, target - now);
            advanceTicks += AdvanceTicks() - t0;
        }
    };
    auto noteBadAt = [&](uint64_t at) {
        if (!firstBadClock || at < firstBadClock)
            firstBadClock = at;
    };
    auto noteBad = [&]() { noteBadAt(clock); };
    // The frames' picture checks, in frame order, as their hashes come (all at the end)
    std::deque<PendingFrame> pending;
    auto checkFrames = [&](size_t keep) {
        while (pending.size() > keep)
        {
            const PendingFrame& f = pending.front();
            const uint64_t picture = f.hash.get();
            if (f.write)
                std::fprintf(hashesFile, "%llu %016llx\n", static_cast<unsigned long long>(f.frames),
                             static_cast<unsigned long long>(picture));
            if (f.compare && picture != f.expected)
            {
                if (allMismatches)
                    std::fprintf(stderr, "picture mismatch: frame %llu (#%llu of the capture) at clock %llu\n",
                                 static_cast<unsigned long long>(f.count), static_cast<unsigned long long>(f.frames),
                                 static_cast<unsigned long long>(f.clock));
                if (!hashMismatches && !quiet)
                    std::fprintf(stderr, "first picture mismatch: frame %llu at clock %llu\n",
                                 static_cast<unsigned long long>(f.count), static_cast<unsigned long long>(f.clock));
                hashMismatches++;
                noteBadAt(f.clock);
            }
            pending.pop_front();
        }
    };

    while (pos < file.size() && !ended)
    {
        const uint8_t kind = file[pos++];
        uint64_t delta = 0;
        for (int shift = 0;; shift += 7)
        {
            const uint8_t b = file[pos++];
            delta |= static_cast<uint64_t>(b & 0x7F) << shift;
            if (!(b & 0x80))
                break;
        }
        clock += delta;
        if (kind != kState)
            advanceTo(clock);
        switch (kind)
        {
        case kSelect:
            EveSelect(chip, file[pos++]);
            selects++;
            break;
        case kByte:
        {
            const uint8_t mosi = file[pos];
            const uint8_t miso = file[pos + 1];
            pos += 2;
            if (EveExchange(chip, mosi) != miso)
            {
                if (!misoMismatches && !quiet)
                    std::fprintf(stderr, "first answer mismatch: byte %llu at clock %llu\n",
                                 static_cast<unsigned long long>(bytes), static_cast<unsigned long long>(clock));
                misoMismatches++;
                noteBad();
            }
            bytes++;
            break;
        }
        case kFrame:
        {
            const uint64_t count = le(pos, 8);
            const bool drawn = file[pos + 8] != 0;
            const uint16_t w = static_cast<uint16_t>(le(pos + 9, 2));
            const uint16_t h = static_cast<uint16_t>(le(pos + 11, 2));
            const uint64_t hash = le(pos + 13, 8);
            pos += 21;
            if (hazardLog)
                hazards.Flush(); // a write range ends at its frame record
            frames++;
            if (EveCompletedFrames(chip) != count)
            {
                if (!frameCountMismatches && !quiet)
                    std::fprintf(stderr, "first frame-count mismatch: the capture's frame %llu, the replay's %llu, at clock %llu\n",
                                 static_cast<unsigned long long>(count),
                                 static_cast<unsigned long long>(EveCompletedFrames(chip)),
                                 static_cast<unsigned long long>(clock));
                frameCountMismatches++;
                noteBad();
            }
            if (async || (gpu && (hashes || hashesFile || sceneDir || png.Wants(frames))))
                EveDrawingBarrier(chip); // the frame in the buffer (the renderer idle, the GPU's lines read back)
            // A frame left undrawn (--draw-every) has the picture of the last one drawn: not checked
            bool shown = true;
            if (drawEvery > 1)
            {
                EveFrameMetrics metrics{};
                EveGetFrameMetrics(chip, &metrics, nullptr, 0);
                shown = metrics.valid != 0;
                if (frames % drawEvery == 0)
                    EveRequestFrame(chip); // the next frame to start
            }
            const bool write = hashesFile && draw && shown;
            const bool compare = hashes && draw && shown && drawn && w == output.width && h == output.height;
            if (compare)
                drawnCompared++;
            if (write || compare)
            {
                pending.push_back({hashPicture(output.pixels), count, frames, clock, hash, write, compare});
                checkFrames(kHashesInFlight);
            }
            if (png.Wants(frames))
            {
                if (!WritePng(output.pixels, output.width, output.height, png.FileFor(frames)))
                    return 2;
                ++pngWritten;
                if (frames == png.to)
                    ended = true;
            }
            if (sceneDir && frames == sceneFrame)
            {
                if (!WriteScene(chip, externalClock, output, sceneDir))
                    return 2;
                ended = true;
            }
            output.Configure(chip);
#ifdef EVE_PROFILE
            if (frames + 1 == profileFrom)
                EveLib::ProfileReset();  // the next frame is the window's first
            if (frames == profileTo && !profileReported)
            {
                PrintProfile(profileFrom, profileTo, profileTo - profileFrom + 1);
                profileReported = true;
            }
#endif
            if (frameLimit && frames >= frameLimit)
                ended = true;
            if (displayTo && frames >= displayTo)
                ended = true;
            break;
        }
        case kPowerOn:
            EveReset(chip);
            output.Configure(chip);
            break;
        case kState:
        {
            const size_t stateSize = static_cast<size_t>(le(pos, 4));
            pos += 4;
            if (EveLoadState(chip, file.data() + pos, stateSize) != 0)
            {
                std::fprintf(stderr, "eve-replay: the state record does not load: %s\n", EveLastError());
                return 1;
            }
            pos += stateSize;
            const size_t regions = static_cast<size_t>(le(pos, 4));
            pos += 4;
            for (size_t r = 0; r < regions; r++)
            {
                const size_t nameLength = file[pos++];
                pos += nameLength;
                const size_t size = static_cast<size_t>(le(pos, 4));
                pos += 4;
                EveRegion region{};
                EveGetRegion(chip, r, &region);
                std::memcpy(region.base, file.data() + pos, size < region.size ? size : region.size);
                pos += size;
            }
            EveMemoryRestored(chip);
            base = EveTotalClocks(chip) - clock;
            output.Configure(chip);
            break;
        }
        case kEnd:
            ended = true;
            break;
        default:
            std::fprintf(stderr, "eve-replay: unknown record %u at offset %zu\n", kind, pos);
            return 1;
        }
    }

    checkFrames(0);
    EveSetSwapObserver(chip, nullptr, nullptr);
    if (hazardLog)
    {
        EveSetRamGWriteObserver(chip, nullptr, nullptr);
        hazards.Flush();
        if (hazardFile != stdout && std::fclose(hazardFile) != 0)
        {
            std::fprintf(stderr, "eve-replay: cannot write '%s'\n", hazardPath);
            return 2;
        }
        hazards.Summary(stdout);
    }
    if (displayLog)
    {
        if (displayFile != stdout && std::fclose(displayFile) != 0)
        {
            std::fprintf(stderr, "eve-replay: cannot write '%s'\n", displayLogPath);
            return 2;
        }
        swaps.Summary(stdout);
        if (displayTo && frames < displayTo)
        {
            std::fprintf(stderr, "eve-replay: the capture has %llu frames, --display-log-from asked up to %llu\n",
                         static_cast<unsigned long long>(frames), static_cast<unsigned long long>(displayTo));
            EveSetAsyncDrawing(chip, 0, nullptr, nullptr);
            EveDestroy(chip);
            return 2;
        }
    }
    if (png.from)
    {
        std::printf("png:      %llu frame(s) written\n", static_cast<unsigned long long>(pngWritten));
        if (pngWritten != png.to - png.from + 1)
        {
            std::fprintf(stderr, "eve-replay: the capture has %llu frames, --png asked up to %llu\n",
                         static_cast<unsigned long long>(frames), static_cast<unsigned long long>(png.to));
            EveSetAsyncDrawing(chip, 0, nullptr, nullptr);
            EveDestroy(chip);
            return 2;
        }
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const double cpu = static_cast<double>(std::clock() - cpuStart) / CLOCKS_PER_SEC;
    const double chipSeconds = static_cast<double>(EveTotalClocks(chip) - base) /
                               static_cast<double>(EveSystemClockHz(chip) ? EveSystemClockHz(chip) : 1);
    std::printf("replayed: %llu bytes, %llu selects, %llu frames (%llu pictures compared)\n",
                static_cast<unsigned long long>(bytes), static_cast<unsigned long long>(selects),
                static_cast<unsigned long long>(frames), static_cast<unsigned long long>(drawnCompared));
    std::printf("checks:   %llu answer, %llu frame-count, %llu picture mismatches%s\n",
                static_cast<unsigned long long>(misoMismatches), static_cast<unsigned long long>(frameCountMismatches),
                static_cast<unsigned long long>(hashMismatches), firstBadClock ? " (see first above)" : "");
    std::printf("time:     %.3f s wall (%.3f s in EveAdvance) for %.3f s of chip time: %.2fx real time, %.1f frames/s\n",
                wall, AdvanceTicksSeconds(advanceTicks), chipSeconds, wall > 0 ? chipSeconds / wall : 0.0,
                wall > 0 ? static_cast<double>(frames) / wall : 0.0);
    std::printf("cpu:      %.3f s of this process: %.2fx real time (the figure to compare on a loaded machine)\n", cpu,
                cpu > 0 ? chipSeconds / cpu : 0.0);
    if (gpu)
    {
        constexpr double kNsPerMs = 1e6;
        EveGpuDrawingStats g{};
        EveGetGpuDrawingStats(chip, &g);
        const double n = frames ? static_cast<double>(frames) : 1.0;
        std::printf("gpu:      %s: %llu lines (%.1f a frame) in %llu runs, %llu submissions, %.1f pages and %.1f lines "
                    "read back a frame, %.3f ms waiting a frame\n",
                    g.device, static_cast<unsigned long long>(g.lines), static_cast<double>(g.lines) / n,
                    static_cast<unsigned long long>(g.dispatches), static_cast<unsigned long long>(g.submissions),
                    static_cast<double>(g.pages) / n, static_cast<double>(g.linesRead) / n,
                    static_cast<double>(g.waitNs) / kNsPerMs / n);
    }
#ifdef EVE_PROFILE
    if (!profileReported && frames >= profileFrom)
        PrintProfile(profileFrom, frames, frames - profileFrom + 1);
#endif
    if (hashesFile)
        std::fclose(hashesFile);
    EveSetAsyncDrawing(chip, 0, nullptr, nullptr);
    EveDestroy(chip);
    return (misoMismatches || frameCountMismatches || hashMismatches) ? 1 : 0;
}
