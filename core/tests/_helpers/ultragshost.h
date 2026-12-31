#pragma once

/// @file ultragshost.h
/// @brief The host side of the Ultra GS card's media player for tests: the card with its sample memory and clock, frames
/// on BASE+3, media in its drives, and small files to play: a FLAC made here (its samples are known exactly), an exFAT
/// volume with files in its root.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "ultrags/ultragscard.h"

namespace ultragstest
{
constexpr uint16_t kBase = 0x2A0;
/// Opcodes of the media player (wire-schema.json of the firmware)
enum : uint8_t
{
    kCaps = 0x01, kObjectInfo = 0x12, kSeal = 0x13, kPlayMod = 0x31, kControl = 0x32,
    kStreamFeed = 0x47, kStreamEof = 0x48,
    kInfo = 0x60, kVolume, kPath, kDir, kOpen, kPlay, kSeek, kState, kText, kLoad, kClose, kFeed, kStats
};
enum : uint8_t { kIdle, kReady, kPlaying, kPaused, kEnded, kFailed, kBuffering };

inline uint32_t Get16(const std::vector<uint8_t>& in, size_t at) { return in.at(at) | (in.at(at + 1) << 8); }
inline uint32_t Get32(const std::vector<uint8_t>& in, size_t at) { return Get16(in, at) | (Get16(in, at + 2) << 16); }
inline std::vector<uint8_t> Le32(uint32_t v)
{
    return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
}

/// A medium: an image file, or bytes in memory
struct Disk
{
    std::vector<uint8_t> bytes;
    std::ifstream file;
    uint32_t sectors = 0;
    uint64_t reads = 0;
    bool broken = false;

    explicit Disk(std::vector<uint8_t> image) : bytes(std::move(image)) { sectors = static_cast<uint32_t>(bytes.size() / 512); }
    explicit Disk(const std::string& path) : file(path, std::ios::binary | std::ios::ate)
    {
        sectors = static_cast<uint32_t>(static_cast<uint64_t>(file.tellg()) / 512);
    }
    static bool Read(void* context, uint32_t sector, uint8_t* out, unsigned count)
    {
        auto& d = *static_cast<Disk*>(context);
        d.reads += count;
        if (d.broken || sector + count > d.sectors)
            return false;
        if (!d.bytes.empty())
            std::memcpy(out, d.bytes.data() + size_t(sector) * 512, size_t(count) * 512);
        else
        {
            d.file.seekg(static_cast<std::streamoff>(sector) * 512);
            d.file.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(count) * 512);
        }
        return true;
    }
};

struct Card
{
    std::unique_ptr<uint8_t[]> psram = std::make_unique<uint8_t[]>(ULTRAGS_PSRAM_BYTES);
    UltraGsCard* card = nullptr;
    uint64_t now = 0;
    uint8_t status = 0;
    std::vector<int16_t> audio;

    explicit Card(uint8_t board = UltraGsBoardPicoGus, bool noMedia = false, UltraGsMediaTiming timing = {})
    {
        UltraGsConfig config{};
        config.mainVolume = config.oplVolume = 100;
        config.sessionId = 0x1234;
        config.board = board;
        config.noMedia = noMedia;
        config.mediaTiming = timing;
        card = UltraGsCreate(&config, psram.get());
    }
    ~Card() { UltraGsDestroy(card); }
    Card(const Card&) = delete;
    Card& operator=(const Card&) = delete;

    void Out(uint16_t port, uint8_t value) { UltraGsWrite(card, ++now, port, value); }
    uint8_t In(uint16_t port) { return UltraGsRead(card, ++now, port); }
    void Fetch()
    {
        int16_t chunk[512];
        for (size_t got = UltraGsFetch(card, chunk, 256); got; got = UltraGsFetch(card, chunk, 256))
            audio.insert(audio.end(), chunk, chunk + got * 2);
    }
    /// `step` in microseconds: how the caller splits the time must not matter
    void Run(uint64_t us, uint64_t step = 10000)
    {
        for (const uint64_t end = now + us; now < end;)
        {
            now += std::min(step, end - now);
            UltraGsAdvance(card, now);
            Fetch();
        }
    }
    /// One request; `status` gets the reply's status byte (#FF: no answer in 20 s)
    std::vector<uint8_t> Call(uint8_t op, const std::vector<uint8_t>& request = {})
    {
        Out(kBase + 3, op);
        Out(kBase + 3, static_cast<uint8_t>(request.size()));
        for (const uint8_t b : request)
            Out(kBase + 3, b);
        return Reply();
    }
    std::vector<uint8_t> Reply()
    {
        status = 0xFF;
        for (int i = 0; !(In(kBase + 1) & 4); ++i)
        {
            if (i == 200000)
                return {};
            now += 100;
            Fetch();
        }
        status = In(kBase + 3);
        std::vector<uint8_t> reply(In(kBase + 3));
        for (uint8_t& b : reply)
            b = In(kBase + 3);
        return reply;
    }
    void Insert(unsigned unit, Disk& disk)
    {
        const UltraGsDisk d{&Disk::Read, &disk};
        UltraGsSetDisk(card, now, unit, &d, disk.sectors);
    }
    void Eject(unsigned unit) { UltraGsSetDisk(card, now, unit, nullptr, 0); }
    void Path(const std::string& path)
    {
        for (size_t at = 0; at < path.size(); at += 100)
        {
            std::vector<uint8_t> q{static_cast<uint8_t>(at)};
            const std::string part = path.substr(at, 100);
            q.insert(q.end(), part.begin(), part.end());
            Call(kPath, q);
        }
    }
    std::vector<uint8_t> Open(uint8_t unit, const std::string& path)
    {
        Path(path);
        return Call(kOpen, {unit, 0});
    }
    void Play(uint32_t ms = 0) { Call(kPlay, Le32(ms)); }
    uint8_t State() { return Call(kState).at(0); }
    UltraGsMediaStatus Media() const
    {
        UltraGsMediaStatus m{};
        UltraGsGetMedia(card, &m);
        return m;
    }
    /// Until the track has ended or failed; the state it stopped in
    uint8_t RunTrack(unsigned seconds)
    {
        for (unsigned i = 0; i < seconds * 20; ++i)
        {
            Run(50000);
            const uint8_t s = Media().state;
            if (s == kEnded || s == kFailed)
                return s;
        }
        return Media().state;
    }
    /// The names of a folder, in the order of the volume
    std::vector<std::string> List(uint8_t unit, const std::string& path)
    {
        Path(path);
        std::vector<std::string> names;
        uint32_t next = 0;
        for (int guard = 0; guard < 1000; ++guard)
        {
            const std::vector<uint8_t> r = Call(kDir, {unit, static_cast<uint8_t>(next), static_cast<uint8_t>(next >> 8)});
            if (status || r.size() < 4)
                break;
            size_t at = 4;
            for (int i = 0; i < r[2]; ++i)
            {
                names.emplace_back(r.begin() + static_cast<std::ptrdiff_t>(at + 11),
                                   r.begin() + static_cast<std::ptrdiff_t>(at + 11 + r[at + 9]));
                at += 11u + r[at + 9] + r[at + 10];
            }
            next = Get16(r, 0);
            if (r[3])
                break;
        }
        return names;
    }
};

/// 16-bit stereo PCM with both quiet and loud parts, the channels different
inline std::vector<int16_t> Tune(size_t frames, uint32_t seed = 1)
{
    std::vector<int16_t> pcm(frames * 2);
    int32_t left = 0, right = 0;
    for (size_t i = 0; i < frames; ++i)
    {
        seed = seed * 1103515245u + 12345u;
        const int32_t step = 40 + static_cast<int32_t>(i % 4096) / 32;
        left += static_cast<int32_t>((seed >> 16) % static_cast<uint32_t>(2 * step + 1)) - step - left / 64;
        right += static_cast<int32_t>((seed >> 8) % static_cast<uint32_t>(2 * step + 1)) - step - right / 64;
        pcm[i * 2] = static_cast<int16_t>(left + 1);
        pcm[i * 2 + 1] = static_cast<int16_t>(right - 1);
    }
    return pcm;
}

/// A FLAC of 16-bit stereo PCM: fixed predictors of order 2 with one Rice partition (RFC 9639)
inline std::vector<uint8_t> MakeFlac(const std::vector<int16_t>& pcm, uint32_t rate, uint32_t block = 4096)
{
    struct Bits
    {
        std::vector<uint8_t> out;
        unsigned free = 0;
        void Put(uint64_t v, unsigned n)
        {
            while (n--)
            {
                if (!free)
                {
                    out.push_back(0);
                    free = 8;
                }
                out.back() |= static_cast<uint8_t>(((v >> n) & 1) << --free);
            }
        }
    };
    const uint64_t frames = pcm.size() / 2;
    Bits f;
    for (const char c : {'f', 'L', 'a', 'C'})
        f.Put(static_cast<uint8_t>(c), 8);
    f.Put(0x80, 8), f.Put(34, 24);   // STREAMINFO, the last block
    f.Put(block, 16), f.Put(block, 16), f.Put(0, 24), f.Put(0, 24);
    f.Put(rate, 20), f.Put(1, 3), f.Put(15, 5), f.Put(frames, 36);
    for (int i = 0; i < 16; ++i)
        f.Put(0, 8);
    for (uint64_t at = 0, number = 0; at < frames; at += block, ++number)
    {
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(block, frames - at));
        Bits b;
        b.Put(0xFFF8, 16);                                // sync, fixed block size
        b.Put(7, 4), b.Put(0, 4);                         // 16-bit block size follows; the rate of STREAMINFO
        b.Put(1, 4), b.Put(4, 3), b.Put(0, 1);            // left / right, 16 bits
        if (number < 0x80)
            b.Put(number, 8);
        else
            b.Put(0xC0 | (number >> 6), 8), b.Put(0x80 | (number & 63), 8);
        b.Put(n - 1, 16);
        uint8_t crc8 = 0;
        for (const uint8_t v : b.out)
            for (int i = 7; i >= 0; --i)
                crc8 = static_cast<uint8_t>((crc8 << 1) ^ ((((crc8 >> 7) ^ (v >> i)) & 1) ? 7 : 0));
        b.Put(crc8, 8);
        for (int c = 0; c < 2; ++c)
        {
            auto s = [&](uint64_t i) { return static_cast<int32_t>(pcm[(at + i) * 2 + static_cast<unsigned>(c)]); };
            if (n < 3)
            {
                b.Put(2, 8);   // verbatim
                for (uint32_t i = 0; i < n; ++i)
                    b.Put(static_cast<uint16_t>(s(i)), 16);
                continue;
            }
            b.Put((8 + 2) << 1, 8);   // fixed, order 2
            b.Put(static_cast<uint16_t>(s(0)), 16), b.Put(static_cast<uint16_t>(s(1)), 16);
            const unsigned rice = 8;
            b.Put(0, 2), b.Put(0, 4), b.Put(rice, 4);
            for (uint32_t i = 2; i < n; ++i)
            {
                const int32_t e = s(i) - 2 * s(i - 1) + s(i - 2);
                const uint32_t u = e < 0 ? static_cast<uint32_t>(-e) * 2 - 1 : static_cast<uint32_t>(e) * 2;
                for (uint32_t q = u >> rice; q; --q)
                    b.Put(0, 1);
                b.Put(1, 1), b.Put(u & ((1u << rice) - 1), rice);
            }
        }
        b.free = 0;
        uint16_t crc16 = 0;
        for (const uint8_t v : b.out)
            for (int i = 7; i >= 0; --i)
                crc16 = static_cast<uint16_t>((crc16 << 1) ^ ((((crc16 >> 15) ^ (v >> i)) & 1) ? 0x8005 : 0));
        b.Put(crc16, 16);
        f.out.insert(f.out.end(), b.out.begin(), b.out.end());
    }
    return f.out;
}

struct NamedFile
{
    std::string name;   ///< ASCII, up to 45 characters
    std::vector<uint8_t> data;
};

/// An exFAT volume from sector 0 (no partition table): 4 KiB clusters, contiguous files in the root folder. What FatFs
/// reads is there; the up-case table and the backup boot region are not
inline std::vector<uint8_t> MakeExFat(const std::vector<NamedFile>& files, uint32_t clusters = 1024)
{
    constexpr uint32_t kFatStart = 24, kFatSectors = 16, kHeap = 64, kPerCluster = 8;
    std::vector<uint8_t> v((kHeap + clusters * kPerCluster) * 512u);
    auto put = [&v](size_t at, uint64_t value, int bytes) {
        for (int i = 0; i < bytes; ++i)
            v[at + static_cast<size_t>(i)] = static_cast<uint8_t>(value >> (8 * i));
    };
    std::memcpy(v.data(), "\xEB\x76\x90" "EXFAT   ", 11);
    put(72, v.size() / 512, 8);
    put(80, kFatStart, 4), put(84, kFatSectors, 4), put(88, kHeap, 4), put(92, clusters, 4), put(96, 3, 4);
    put(100, 0x55475331, 4), put(104, 0x0100, 2);
    v[108] = 9, v[109] = 3, v[110] = 1;
    v[510] = 0x55, v[511] = 0xAA;
    const size_t fat = kFatStart * 512u;
    put(fat, 0xFFFFFFF8u, 4), put(fat + 4, 0xFFFFFFFFu, 4);
    put(fat + 8, 0xFFFFFFFFu, 4), put(fat + 12, 0xFFFFFFFFu, 4);   // cluster 2: the bitmap, 3: the root folder
    auto cluster = [](uint32_t n) { return (kHeap + (n - 2) * kPerCluster) * 512u; };
    size_t root = cluster(3);
    v[root] = 0x81, put(root + 20, 2, 4), put(root + 24, (clusters + 7) / 8, 8);
    root += 32;
    uint32_t next = 4;
    for (const NamedFile& file : files)
    {
        const size_t names = (file.name.size() + 14) / 15;
        const uint32_t used = static_cast<uint32_t>((file.data.size() + 4095) / 4096);
        v[root] = 0x85, v[root + 1] = static_cast<uint8_t>(1 + names), put(root + 4, 0x20, 2);
        put(root + 8, (46u << 25) | (12u << 21) | (30u << 16), 4), put(root + 12, (46u << 25) | (12u << 21) | (30u << 16), 4);
        const size_t stream = root + 32;
        v[stream] = 0xC0, v[stream + 1] = 0x03, v[stream + 3] = static_cast<uint8_t>(file.name.size());
        uint16_t hash = 0;
        for (const char c : file.name)
        {
            const uint8_t up = static_cast<uint8_t>(c >= 'a' && c <= 'z' ? c - 32 : c);
            hash = static_cast<uint16_t>((hash >> 1 | hash << 15) + up);
            hash = static_cast<uint16_t>(hash >> 1 | hash << 15);
        }
        put(stream + 4, hash, 2), put(stream + 8, file.data.size(), 8), put(stream + 20, next, 4);
        put(stream + 24, file.data.size(), 8);
        for (size_t i = 0; i < names; ++i)
        {
            const size_t e = stream + 32 + i * 32;
            v[e] = 0xC1;
            for (size_t k = 0; k < 15 && i * 15 + k < file.name.size(); ++k)
                v[e + 2 + k * 2] = static_cast<uint8_t>(file.name[i * 15 + k]);
        }
        const size_t bytes = (2 + names) * 32;
        uint16_t sum = 0;
        for (size_t i = 0; i < bytes; ++i)
            if (i != 2 && i != 3)
                sum = static_cast<uint16_t>((sum >> 1 | sum << 15) + v[root + i]);
        put(root + 2, sum, 2);
        root += bytes;
        std::memcpy(v.data() + cluster(next), file.data.data(), file.data.size());
        next += used;
    }
    for (uint32_t n = 2; n < next; ++n)
        v[cluster(2) + (n - 2) / 8] |= static_cast<uint8_t>(1u << ((n - 2) % 8));
    return v;
}
}  // namespace ultragstest
