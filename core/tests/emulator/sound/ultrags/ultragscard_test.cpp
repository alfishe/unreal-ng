/// The vendored Ultra GS card (core/src/3rdparty/ultrags) through its ISA ports, as a host program drives it.
/// Expected behaviour follows the upstream unit tests (tests/ultrags/unit) and protocol description.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "ultrags/ultragscard.h"

namespace
{
constexpr uint16_t kBase = 0x2A0;
constexpr uint16_t kBulk = kBase + 0;
constexpr uint16_t kStatus = kBase + 1;
constexpr uint16_t kFrame = kBase + 3;
constexpr uint16_t kGsData = kBase + 0x13;
constexpr uint16_t kGsCommand = kBase + 0x1B;

constexpr uint8_t kOpInfo = 0x00, kOpCaps = 0x01, kOpMemInfo = 0x02, kOpAlloc = 0x10, kOpSeal = 0x13,
                  kOpWriteBegin = 0x20, kOpWriteEnd = 0x21, kOpPlayMod = 0x31;
constexpr uint8_t kKindMod = 3, kKindS3m = 5;

uint32_t Crc32(const std::vector<uint8_t>& data, size_t offset, size_t count)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = offset; i < offset + count; i++)
    {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void Put16(std::vector<uint8_t>& out, size_t at, uint32_t value)
{
    out[at] = static_cast<uint8_t>(value);
    out[at + 1] = static_cast<uint8_t>(value >> 8);
}

void Put32(std::vector<uint8_t>& out, size_t at, uint32_t value)
{
    Put16(out, at, value);
    Put16(out, at + 2, value >> 16);
}

uint32_t Get32(const std::vector<uint8_t>& in, size_t at)
{
    return in[at] | (in[at + 1] << 8) | (in[at + 2] << 16) | (static_cast<uint32_t>(in[at + 3]) << 24);
}

/// A card with its PSRAM and the host's clock. Every port access costs one microsecond.
struct Host
{
    std::unique_ptr<uint8_t[]> psram = std::make_unique<uint8_t[]>(ULTRAGS_PSRAM_BYTES);
    UltraGsCard* card = nullptr;
    uint64_t now = 0;
    std::vector<int16_t> audio;

    explicit Host(bool gsAliases = false, uint64_t session = 0x1234)
    {
        UltraGsConfig config{};
        config.mainVolume = 100;
        config.oplVolume = 100;
        config.gsAliases = gsAliases;
        config.sessionId = session;
        card = UltraGsCreate(&config, psram.get());
    }
    ~Host() { UltraGsDestroy(card); }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    void Out(uint16_t port, uint8_t value) { UltraGsWrite(card, ++now, port, value); }
    uint8_t In(uint16_t port) { return UltraGsRead(card, ++now, port); }

    bool WaitFor(uint16_t port, uint8_t mask, uint8_t value)
    {
        for (int i = 0; i < 200000; i++, now += 8)
        {
            if ((In(port) & mask) == value)
                return true;
        }
        return false;
    }

    /// Sends one frame and returns the reply payload; "status" receives the reply's status byte
    std::vector<uint8_t> Command(uint8_t op, const std::vector<uint8_t>& request, uint8_t& status)
    {
        Out(kFrame, op);
        Out(kFrame, static_cast<uint8_t>(request.size()));
        for (uint8_t byte : request)
            Out(kFrame, byte);
        status = 0xFF;
        if (!WaitFor(kStatus, 4, 4))
            return {};
        status = In(kFrame);
        std::vector<uint8_t> reply(In(kFrame));
        for (uint8_t& byte : reply)
            byte = In(kFrame);
        return reply;
    }

    std::vector<uint8_t> Command(uint8_t op, const std::vector<uint8_t>& request = {})
    {
        uint8_t status = 0;
        std::vector<uint8_t> reply = Command(op, request, status);
        EXPECT_EQ(status, 0) << "opcode " << int(op);
        return reply;
    }

    /// ALLOC + verified BULK writes + SEAL with the expected CRC; returns the object handle
    uint16_t Upload(uint8_t kind, const std::vector<uint8_t>& data)
    {
        std::vector<uint8_t> alloc(5);
        alloc[0] = kind;
        Put32(alloc, 1, static_cast<uint32_t>(data.size()));
        std::vector<uint8_t> reply = Command(kOpAlloc, alloc);
        if (reply.size() < 2)
            return 0;
        const uint16_t handle = static_cast<uint16_t>(reply[0] | (reply[1] << 8));

        for (size_t offset = 0; offset < data.size(); offset += 1024)
        {
            const size_t count = std::min<size_t>(1024, data.size() - offset);
            std::vector<uint8_t> begin(13);
            Put16(begin, 0, handle);
            Put32(begin, 2, static_cast<uint32_t>(offset));
            Put16(begin, 6, static_cast<uint32_t>(count));
            begin[8] = 0x80; // BULK, verified
            Put32(begin, 9, Crc32(data, offset, count));
            reply = Command(kOpWriteBegin, begin);
            if (reply.size() < 4 || !WaitFor(kStatus, 8, 8))
                return 0;
            for (size_t i = 0; i < count; i++)
                Out(kBulk, data[offset + i]);
            Command(kOpWriteEnd, {reply.begin(), reply.begin() + 4});
        }

        std::vector<uint8_t> seal(7);
        Put16(seal, 0, handle);
        seal[2] = 1;
        Put32(seal, 3, Crc32(data, 0, data.size()));
        reply = Command(kOpSeal, seal);
        EXPECT_EQ(reply.size(), 4u);
        if (reply.size() == 4)
        {
            EXPECT_EQ(Get32(reply, 0), Crc32(data, 0, data.size()));
        }
        return handle;
    }

    void PlayMod(uint16_t handle, bool loop = true)
    {
        Command(kOpPlayMod, {static_cast<uint8_t>(handle), static_cast<uint8_t>(handle >> 8),
                             static_cast<uint8_t>(loop ? 1 : 0)});
    }

    void Run(uint64_t microseconds)
    {
        now += microseconds;
        UltraGsAdvance(card, now);
    }

    void Fetch()
    {
        int16_t chunk[512];
        for (size_t got = UltraGsFetch(card, chunk, 256); got; got = UltraGsFetch(card, chunk, 256))
            audio.insert(audio.end(), chunk, chunk + got * 2);
    }

    /// Advances in 10 ms steps, collecting the audio
    std::vector<int16_t> Listen(unsigned steps)
    {
        Fetch();
        audio.clear();
        for (unsigned i = 0; i < steps; i++)
        {
            Run(10000);
            Fetch();
        }
        return audio;
    }

    // General Sound profile: the command and data latches
    bool GsCommand(uint8_t command)
    {
        if (!WaitFor(kGsCommand, 1, 0))
            return false;
        Out(kGsCommand, command);
        return WaitFor(kGsCommand, 1, 0);
    }
    bool GsSend(uint8_t value)
    {
        Out(kGsData, value);
        return WaitFor(kGsCommand, 128, 0);
    }
};

bool HasSound(const std::vector<int16_t>& audio)
{
    return std::any_of(audio.begin(), audio.end(), [](int16_t sample) { return sample != 0; });
}

/// 4-channel MOD: one pattern, one looped square-wave sample, a C-2 on the first row
std::vector<uint8_t> TinyMod()
{
    std::vector<uint8_t> mod(1084 + 1024 + 64);
    std::memcpy(mod.data(), "tiny", 4);
    uint8_t* sample = mod.data() + 20;
    sample[23] = 32; // length in words, big-endian
    sample[25] = 64; // volume
    sample[29] = 32; // loop length in words
    mod[950] = 1;    // song length
    mod[951] = 127;
    std::memcpy(mod.data() + 1080, "M.K.", 4);
    const uint8_t note[4] = {0x01, 0xAC, 0x10, 0x00};
    std::memcpy(mod.data() + 1084, note, 4);
    for (size_t i = 0; i < 64; i++)
        mod[1084 + 1024 + i] = i < 32 ? 0x60 : 0xA0;
    return mod;
}

/// One channel, one order, one pattern, one looped 8-bit sample, C-4 on the first row
std::vector<uint8_t> TinyS3m()
{
    std::vector<uint8_t> s3m(0x200 + 64);
    std::memcpy(s3m.data(), "tiny", 4);
    s3m[28] = 0x1A;
    s3m[29] = 16;
    Put16(s3m, 32, 1); // orders
    Put16(s3m, 34, 1); // instruments
    Put16(s3m, 36, 1); // patterns
    Put16(s3m, 40, 0x1320);
    Put16(s3m, 42, 2); // unsigned samples
    std::memcpy(s3m.data() + 44, "SCRM", 4);
    s3m[48] = 64;  // global volume
    s3m[49] = 6;   // speed
    s3m[50] = 125; // tempo
    s3m[51] = 48;  // master volume, mono
    for (size_t i = 0; i < 32; i++)
        s3m[64 + i] = i ? 255 : 0;
    s3m[96] = 0;           // order list
    Put16(s3m, 97, 0x10);  // instrument at 0x100
    Put16(s3m, 99, 0x18);  // pattern at 0x180

    uint8_t* instrument = s3m.data() + 0x100;
    instrument[0] = 1;
    Put16(s3m, 0x100 + 14, 0x20); // sample data at 0x200
    Put32(s3m, 0x100 + 16, 64);   // length
    Put32(s3m, 0x100 + 24, 64);   // loop end
    instrument[28] = 64;          // volume
    instrument[31] = 1;           // loop
    Put32(s3m, 0x100 + 32, 8363); // C4 speed
    std::memcpy(instrument + 76, "SCRS", 4);

    // packed pattern: one note event on row 0, then 64 row ends
    Put16(s3m, 0x180, 2 + 3 + 1 + 64 - 1 + 1);
    s3m[0x182] = 0x20; // channel 0, note + instrument
    s3m[0x183] = 0x40; // C-4
    s3m[0x184] = 1;
    for (size_t i = 0; i < 64; i++)
        s3m[0x200 + i] = i < 32 ? 0xE0 : 0x20;
    return s3m;
}
} // namespace

TEST(UltraGsCard_Test, ConfigurationPortsIdentifyTheCard)
{
    Host host;
    ASSERT_NE(host.card, nullptr);
    EXPECT_TRUE(UltraGsDecodes(host.card, 0x1D0));
    EXPECT_TRUE(UltraGsDecodes(host.card, kBase + 3));
    EXPECT_TRUE(UltraGsDecodes(host.card, 0x388));
    EXPECT_FALSE(UltraGsDecodes(host.card, 0x220));
    EXPECT_FALSE(UltraGsDecodes(host.card, 0xBB));

    auto select = [&](uint8_t selector) {
        host.Out(0x1D0, 0xCC);
        host.Out(0x1D0, selector);
    };
    select(0x00);
    EXPECT_EQ(host.In(0x1D2), 0xDD);
    select(0x01);
    EXPECT_EQ(host.In(0x1D2), 4);
    select(0x76);
    EXPECT_EQ(host.In(0x1D1), kBase & 0xFF);
    EXPECT_EQ(host.In(0x1D2), kBase >> 8);
    select(0xE4);
    EXPECT_EQ(host.In(0x1D2), 8);

    select(0x02);
    std::string firmware;
    for (int i = 0; i < 64; i++)
    {
        const char c = static_cast<char>(host.In(0x1D2));
        if (!c)
            break;
        firmware += c;
    }
    EXPECT_EQ(firmware.rfind("pg-ultrags", 0), 0u) << firmware;

    // The firmware catalogue UGCFG reads: the header, and only mode 8 installed (flags: installed | verified)
    select(0xE3);
    std::vector<uint8_t> catalog;
    for (int i = 0; i < 148; i++)
        catalog.push_back(host.In(0x1D2));
    EXPECT_EQ(std::string(catalog.begin(), catalog.begin() + 4), "UGCF");
    for (int mode = 1; mode <= 8; mode++)
        EXPECT_EQ(catalog[16 + 16 * (mode - 1) + 1], mode == 8 ? 3 : 0) << "mode " << mode;
    select(0xE5);
    EXPECT_EQ(host.In(0x1D2), 0);
}

TEST(UltraGsCard_Test, InfoCapsAndMemory)
{
    Host host(false, 0x0102030405060708ull);
    const std::vector<uint8_t> info = host.Command(kOpInfo);
    ASSERT_EQ(info.size(), 40u);
    EXPECT_EQ(std::string(info.begin(), info.begin() + 4), "UGS1");
    EXPECT_EQ(info[6], 8); // mode
    EXPECT_EQ(info[7], 0); // ready
    EXPECT_EQ(Get32(info, 12), 0x05060708u);
    EXPECT_EQ(Get32(info, 16), 0x01020304u);

    const std::vector<uint8_t> caps = host.Command(kOpCaps);
    ASSERT_EQ(caps.size(), 44u);
    EXPECT_EQ(Get32(caps, 8), 48000u);
    EXPECT_EQ(caps[28] | (caps[29] << 8), kBase);

    const std::vector<uint8_t> memory = host.Command(kOpMemInfo);
    ASSERT_GE(memory.size(), 16u);
    EXPECT_EQ(Get32(memory, 4), ULTRAGS_PSRAM_BYTES);
    EXPECT_EQ(Get32(memory, 8), ULTRAGS_PSRAM_BYTES);
}

TEST(UltraGsCard_Test, BulkUploadWithCrcAndSeal)
{
    Host host;
    std::vector<uint8_t> data(3000);
    for (size_t i = 0; i < data.size(); i++)
        data[i] = static_cast<uint8_t>(i * 7 + 3);
    UltraGsClearDirtyPages(host.card);
    ASSERT_NE(host.Upload(0, data), 0);

    const uint8_t* end = host.psram.get() + ULTRAGS_PSRAM_BYTES;
    EXPECT_NE(std::search(static_cast<const uint8_t*>(host.psram.get()), end, data.begin(), data.end()), end);
    const uint64_t* dirty = UltraGsDirtyPages(host.card);
    EXPECT_TRUE(std::any_of(dirty, dirty + ULTRAGS_PAGE_COUNT / 64, [](uint64_t word) { return word != 0; }));

    UltraGsStatus status{};
    UltraGsGetStatus(host.card, &status);
    EXPECT_EQ(status.objectCount, 1);
    EXPECT_LT(status.freeBytes, ULTRAGS_PSRAM_BYTES);
}

TEST(UltraGsCard_Test, PeekHasNoSideEffects)
{
    Host host;
    host.Out(kFrame, kOpInfo);
    host.Out(kFrame, 0);
    ASSERT_TRUE(host.WaitFor(kStatus, 4, 4));
    const uint8_t first = UltraGsPeek(host.card, kFrame);
    EXPECT_EQ(UltraGsPeek(host.card, kFrame), first);
    EXPECT_EQ(UltraGsPeek(host.card, kStatus) & 4, 4);
    EXPECT_EQ(host.In(kFrame), first);
    EXPECT_EQ(UltraGsPeek(host.card, kFrame), 40); // the length byte is next
}

TEST(UltraGsCard_Test, PlaysModDeterministically)
{
    Host one, two;
    for (Host* host : {&one, &two})
        host->PlayMod(host->Upload(kKindMod, TinyMod()));
    const std::vector<int16_t> first = one.Listen(10);
    EXPECT_TRUE(HasSound(first));
    EXPECT_EQ(first, two.Listen(10));

    UltraGsStatus status{};
    UltraGsGetStatus(one.card, &status);
    EXPECT_EQ(status.musicState, 1);
    EXPECT_EQ(status.musicKind, 2);
    EXPECT_EQ(status.musicChannels, 4);
    EXPECT_FALSE(status.isS3m);
    EXPECT_EQ(status.framesDropped, 0u);
}

TEST(UltraGsCard_Test, PlaysS3m)
{
    Host host;
    host.PlayMod(host.Upload(kKindS3m, TinyS3m()));
    EXPECT_TRUE(HasSound(host.Listen(10)));
    UltraGsStatus status{};
    UltraGsGetStatus(host.card, &status);
    EXPECT_EQ(status.musicState, 1);
    EXPECT_TRUE(status.isS3m);
}

TEST(UltraGsCard_Test, ResultDoesNotDependOnHowTimeIsSplit)
{
    Host coarse, fine;
    for (Host* host : {&coarse, &fine})
    {
        host->PlayMod(host->Upload(kKindMod, TinyMod()));
        host->Fetch();
        host->audio.clear();
    }
    coarse.Run(40000);
    for (int i = 0; i < 4000; i++)
        fine.Run(10);
    coarse.Fetch();
    fine.Fetch();
    EXPECT_EQ(coarse.audio, fine.audio);
}

TEST(UltraGsCard_Test, TwoCardsAreIndependent)
{
    Host solo, playing, idle(false, 99);
    solo.PlayMod(solo.Upload(kKindMod, TinyMod()));
    const std::vector<int16_t> expected = solo.Listen(8);

    playing.PlayMod(playing.Upload(kKindMod, TinyMod()));
    playing.Fetch();
    playing.audio.clear();
    std::vector<int16_t> silence;
    for (int i = 0; i < 8; i++)
    {
        playing.Run(10000);
        playing.Fetch();
        const std::vector<int16_t> other = idle.Listen(1);
        silence.insert(silence.end(), other.begin(), other.end());
    }
    EXPECT_EQ(playing.audio, expected);
    EXPECT_FALSE(HasSound(silence));

    UltraGsStatus status{};
    UltraGsGetStatus(idle.card, &status);
    EXPECT_EQ(status.objectCount, 0);
    EXPECT_EQ(status.sessionId, 99u);
}

TEST(UltraGsCard_Test, SaveAndLoadContinueWithTheSameSamples)
{
    Host host;
    host.PlayMod(host.Upload(kKindMod, TinyMod()));
    host.Listen(5);

    std::vector<uint8_t> state(UltraGsStateSize(host.card));
    ASSERT_EQ(UltraGsSave(host.card, state.data(), state.size()), state.size());
    const std::vector<uint8_t> memory(host.psram.get(), host.psram.get() + ULTRAGS_PSRAM_BYTES);
    const uint64_t savedAt = host.now;
    const std::vector<int16_t> expected = host.Listen(8);
    ASSERT_TRUE(HasSound(expected));

    // Into another card with the saved PSRAM: no pointer of the first one may survive in the blob
    Host restored(false, 7);
    std::memcpy(restored.psram.get(), memory.data(), memory.size());
    ASSERT_TRUE(UltraGsLoad(restored.card, state.data(), state.size()));
    restored.now = savedAt;
    std::memset(host.psram.get(), 0, ULTRAGS_PSRAM_BYTES);
    EXPECT_EQ(restored.Listen(8), expected);

    EXPECT_FALSE(UltraGsLoad(restored.card, state.data(), state.size() - 1));
}

TEST(UltraGsCard_Test, GeneralSoundCommandsAndModuleLoad)
{
    Host host(true);
    EXPECT_TRUE(UltraGsDecodes(host.card, 0xBB));
    EXPECT_TRUE(UltraGsDecodes(host.card, 0xB3));

    // #20: total memory, three bytes, low first
    ASSERT_TRUE(host.GsCommand(0x20));
    std::vector<uint8_t> total;
    for (int i = 0; i < 3; i++)
    {
        ASSERT_TRUE(host.WaitFor(kGsCommand, 128, 128));
        total.push_back(host.In(0xB3));
    }
    EXPECT_EQ(total, (std::vector<uint8_t>{0x00, 0x00, 0x80}));

    ASSERT_TRUE(host.GsCommand(0x30)); // load module
    ASSERT_TRUE(host.GsCommand(0xD1)); // open stream
    for (uint8_t byte : TinyMod())
        ASSERT_TRUE(host.GsSend(byte));
    ASSERT_TRUE(host.GsCommand(0xD2)); // close
    const uint8_t module = host.In(kGsData);
    EXPECT_EQ(module, 1);

    host.Out(kGsData, module);
    ASSERT_TRUE(host.GsCommand(0x31)); // play module
    EXPECT_TRUE(HasSound(host.Listen(10)));
    UltraGsStatus status{};
    UltraGsGetStatus(host.card, &status);
    EXPECT_EQ(status.gsError, 0);
    EXPECT_EQ(status.musicState, 1);
}

TEST(UltraGsCard_Test, Opl2TimersAndTone)
{
    Host host;
    auto opl = [&](uint8_t reg, uint8_t value) {
        host.Out(0x388, reg);
        host.Out(0x389, value);
    };
    // the usual AdLib detection: timer 1 overflows after 80 us
    opl(0x04, 0x60);
    opl(0x04, 0x80);
    EXPECT_EQ(host.In(0x388) & 0xE0, 0x00);
    opl(0x02, 0xFF);
    opl(0x04, 0x21);
    host.now += 100;
    EXPECT_EQ(host.In(0x388) & 0xE0, 0xC0);
    opl(0x04, 0x60);

    const uint8_t voice[][2] = {{0x20, 0x01}, {0x23, 0x01}, {0x40, 0x10}, {0x43, 0x00}, {0x60, 0xF0},
                                {0x63, 0xF0}, {0x80, 0x77}, {0x83, 0x77}, {0xA0, 0x98}, {0xB0, 0x31}};
    for (const auto& pair : voice)
        opl(pair[0], pair[1]);
    EXPECT_TRUE(HasSound(host.Listen(5)));
}

TEST(UltraGsCard_Test, ResetForgetsObjectsAndStopsMusic)
{
    Host host;
    host.PlayMod(host.Upload(kKindMod, TinyMod()));
    host.Listen(2);
    UltraGsReset(host.card, host.now);
    EXPECT_FALSE(HasSound(host.Listen(5)));
    UltraGsStatus status{};
    UltraGsGetStatus(host.card, &status);
    EXPECT_EQ(status.objectCount, 0);
    EXPECT_EQ(status.musicState, 0);
}
