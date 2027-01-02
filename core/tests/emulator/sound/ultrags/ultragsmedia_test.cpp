/// The Ultra GS card's media player (docs/inprogress/2026-12-27-ultrags/media.md) through the ISA ports, with media in
/// its drives: volumes and folders on FAT16, FAT32 and exFAT, FLAC sample for sample, MP3 against another decoder, a
/// medium taken out, a slow one, modules loaded by the card, saved states, resets.

#include <gtest/gtest.h>

#include <cmath>
#include <numeric>

#include "_helpers/fatimagebuilder.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/ultragshost.h"
#include "emulator/io/storage/cd/audiofiledecoder.h"

using namespace ultragstest;

namespace
{
constexpr uint64_t kAttachUs = 1200000;   ///< past the attach time of either drive

/// Where `pcm` starts in the card's output, or -1; the output is quiet before it
ptrdiff_t FindStart(const std::vector<int16_t>& out, const std::vector<int16_t>& pcm)
{
    const auto it = std::search(out.begin(), out.end(), pcm.begin(), pcm.begin() + 512);
    return it == out.end() ? -1 : it - out.begin();
}

std::vector<uint8_t> ReadAll(const std::string& relative)
{
    std::ifstream in(TestPathHelper::FindProjectRoot() / relative, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> Volume(const std::string& fs, const std::vector<NamedFile>& files, std::unique_ptr<ScratchFatImage>& image)
{
    if (fs == "exfat")
        return MakeExFat(files);
    FatImageSpec spec;
    spec.fat = fs == "fat32" ? 32 : 16;
    spec.sizeBytes = (fs == "fat32" ? 36ull : 8ull) << 20;
    for (const NamedFile& f : files)
        spec.files.push_back({f.name, f.data});
    image = std::make_unique<ScratchFatImage>("ultrags-" + fs + ".img", spec);
    return {};
}

/// 4 channels, one pattern, one looped square wave
std::vector<uint8_t> SmallMod()
{
    std::vector<uint8_t> mod(1084 + 1024 + 64);
    std::memcpy(mod.data(), "from the stick", 14);
    mod[20 + 23] = 32, mod[20 + 25] = 64, mod[20 + 29] = 32, mod[950] = 1, mod[951] = 127;
    std::memcpy(mod.data() + 1080, "M.K.", 4);
    const uint8_t note[4] = {0x01, 0xAC, 0x10, 0x00};
    std::memcpy(mod.data() + 1084, note, 4);
    for (size_t i = 0; i < 64; i++)
        mod[1084 + 1024 + i] = i < 32 ? 0x60 : 0xA0;
    return mod;
}

/// A card that plays `frames` of a 48 kHz FLAC from a stick
struct Playing
{
    std::vector<int16_t> pcm;
    Disk disk;
    Card card;

    explicit Playing(size_t frames, UltraGsMediaTiming timing = {})
        : pcm(Tune(frames)), disk(MakeExFat({{"TUNE.FLA", MakeFlac(pcm, 48000)}}, 4096)), card(UltraGsBoardPicoGus, false, timing)
    {
        card.Insert(0, disk);
        card.Run(kAttachUs);
        card.Open(0, "TUNE.FLA");
        EXPECT_EQ(card.status, 0);
        card.audio.clear();
        card.Play();
        EXPECT_EQ(card.status, 0);
    }
};
}  // namespace

TEST(UltraGsMedia_Test, TheBoardAndTheFirmwareDecideWhatDrivesThereAre)
{
    Card gus, mem(UltraGsBoardPicoMem), stock(UltraGsBoardPicoGus, true);
    EXPECT_NE(Get32(gus.Call(kCaps), 0) & 0x4000, 0u) << "CAPS.features bit 14: the media player";
    EXPECT_EQ(Get32(stock.Call(kCaps), 0) & 0x4000, 0u);
    stock.Call(kInfo);
    EXPECT_NE(stock.status, 0) << "an opcode the published firmware does not have";

    const std::vector<uint8_t> usb = gus.Call(kInfo), sd = mem.Call(kInfo);
    ASSERT_EQ(usb.size(), 18u);
    EXPECT_EQ(usb[1], ULTRAGS_MEDIA_UNITS);
    EXPECT_EQ(usb[3], 1) << "PicoGUS: USB";
    EXPECT_EQ(sd[3], 2) << "PicoMEM: the SD socket";
    for (unsigned unit = 0; unit < ULTRAGS_MEDIA_UNITS; ++unit)
    {
        EXPECT_EQ(UltraGsHasUnit(gus.card, unit), unit < 4);
        EXPECT_EQ(UltraGsHasUnit(mem.card, unit), unit == ULTRAGS_UNIT_SD);
        EXPECT_FALSE(UltraGsHasUnit(stock.card, unit));
    }
}

class UltraGsMediaVolume_Test : public ::testing::TestWithParam<const char*>
{
};

TEST_P(UltraGsMediaVolume_Test, FoldersAreListedAndAFlacPlaysSampleForSample)
{
    const std::string fs = GetParam();
    const std::vector<int16_t> pcm = Tune(30000);
    const std::string tune = fs == "exfat" ? "A longer name than 8.3.flac" : "TUNE.FLA";
    std::unique_ptr<ScratchFatImage> image;
    const std::vector<uint8_t> bytes =
        Volume(fs, {{"FIRST.MOD", SmallMod()}, {tune, MakeFlac(pcm, 48000)}, {"LAST.TXT", {'x'}}}, image);
    Disk disk = image ? Disk(image->path()) : Disk(bytes);
    Card card(UltraGsBoardPicoMem);
    card.Insert(ULTRAGS_UNIT_SD, disk);
    EXPECT_EQ(card.Call(kVolume, {4}).at(2), 0) << "the firmware has not looked yet";
    card.Run(kAttachUs);

    const std::vector<uint8_t> volume = card.Call(kVolume, {4});
    ASSERT_EQ(volume.size(), 40u);
    EXPECT_EQ(volume[1], 2) << "SD";
    EXPECT_EQ(volume[2], 2) << "mounted";
    EXPECT_EQ(volume[3], fs == "fat16" ? 2 : fs == "fat32" ? 3 : 4);
    EXPECT_EQ(Get32(volume, 6), disk.sectors);
    EXPECT_EQ(card.List(4, ""), (std::vector<std::string>{"FIRST.MOD", tune, "LAST.TXT"}));

    const std::vector<uint8_t> track = card.Open(4, tune);
    ASSERT_EQ(card.status, 0);
    ASSERT_EQ(track.size(), 24u);
    EXPECT_EQ(track[0], 2) << "FLAC";
    EXPECT_EQ(track[1], 2);
    EXPECT_EQ(track[2], 16);
    EXPECT_EQ(Get32(track, 4), 48000u);
    EXPECT_EQ(Get32(track, 8), 625u) << "milliseconds";

    card.audio.clear();
    card.Play();
    ASSERT_EQ(card.status, 0);
    EXPECT_EQ(card.RunTrack(3), kEnded);
    const ptrdiff_t start = FindStart(card.audio, pcm);
    ASSERT_GE(start, 0) << "the tune is not in the output";
    EXPECT_TRUE(std::equal(pcm.begin(), pcm.end(), card.audio.begin() + start));
    EXPECT_EQ(card.Media().underruns, 0u);
    EXPECT_EQ(card.Media().badFrames, 0u);
}

INSTANTIATE_TEST_SUITE_P(Filesystems, UltraGsMediaVolume_Test, ::testing::Values("fat16", "fat32", "exfat"));

TEST(UltraGsMedia_Test, AnMp3SoundsLikeAnotherDecodersOutput)
{
    // 22.05 kHz mono VBR with an ID3v2 tag: three seconds of it
    const std::string path = "testdata/sound/neogs/mp3/eyeache1-22k-mono-vbr-id3.mp3";
    Disk disk(MakeExFat({{"EYE.MP3", ReadAll(path)}}));
    Card card;
    card.Insert(0, disk);
    card.Run(kAttachUs);
    const std::vector<uint8_t> track = card.Open(0, "\\EYE.MP3");
    ASSERT_EQ(card.status, 0);
    EXPECT_EQ(track[0], 1) << "MP3";
    EXPECT_EQ(track[1], 1);
    EXPECT_EQ(Get32(track, 4), 22050u);
    EXPECT_NEAR(Get32(track, 8), 8000, 100);
    EXPECT_GT(card.Call(kText, {0, 0}).at(0), 0) << "the title of the ID3 tag";
    card.audio.clear();
    card.Play();
    card.Run(3000000);
    EXPECT_EQ(card.State(), kPlaying);

    std::string error;
    AudioFileDecoder::Pcm ref;
    ASSERT_TRUE(AudioFileDecoder::Decode(AudioFileDecoder::Kind::Mp3, ReadAll(path), ref, &error)) << error;
    ASSERT_EQ(ref.rate, 22050u);
    // Both compared at 8 kHz over 1.4 s, the best offset within +-60 ms (the encoder's delay is cut by both)
    auto line = [](double x0, double x1, double t) { return x0 + (x1 - x0) * t; };
    auto card48 = [&](double f) {
        const size_t i = static_cast<size_t>(f);
        return i * 2 + 2 >= card.audio.size() ? 0.0 : line(card.audio[i * 2], card.audio[i * 2 + 2], f - std::floor(f));
    };
    auto ref22 = [&](double f) {
        const size_t i = static_cast<size_t>(f);
        return i + 1 >= ref.Frames() ? 0.0
                                     : line(ref.samples[i * ref.channels], ref.samples[(i + 1) * ref.channels], f - std::floor(f));
    };
    size_t first = 0;
    while (first + 2 < card.audio.size() && card.audio[first] == 0)
        ++first;
    const double start = static_cast<double>(first / 2);
    double best = 0;
    for (int shift = -480; shift <= 480; ++shift)
    {
        double ab = 0, aa = 0, bb = 0;
        for (int i = 800; i < 12000; ++i)
        {
            const double a = card48(start + shift * 6.0 + i * 6.0), b = ref22(i * 2.75625);
            ab += a * b, aa += a * a, bb += b * b;
        }
        best = std::max(best, ab / std::sqrt(aa * bb + 1e-9));
    }
    EXPECT_GT(best, 0.99);
}

TEST(UltraGsMedia_Test, SeekPauseAndTheEnd)
{
    Playing t(96000);
    t.card.Run(300000);
    const uint16_t id = static_cast<uint16_t>(Get16(t.card.Call(kState), 6));
    t.card.Call(kControl, {static_cast<uint8_t>(id), static_cast<uint8_t>(id >> 8), 1});
    ASSERT_EQ(t.card.status, 0);
    t.card.Run(100000);
    EXPECT_EQ(t.card.State(), kPaused);
    const uint32_t paused = t.card.Media().positionMs;
    t.card.Run(500000);
    EXPECT_EQ(t.card.Media().positionMs, paused);
    t.card.Call(kControl, {static_cast<uint8_t>(id), static_cast<uint8_t>(id >> 8), 2});
    t.card.Run(50000);
    EXPECT_EQ(t.card.State(), kPlaying);

    t.card.Call(kSeek, Le32(1500));
    ASSERT_EQ(t.card.status, 0);
    t.card.audio.clear();
    t.card.Run(200000);
    EXPECT_EQ(t.card.State(), kPlaying);
    const std::vector<int16_t> rest(t.pcm.begin() + 72000 * 2, t.pcm.end());
    const ptrdiff_t start = FindStart(t.card.audio, rest);
    ASSERT_GE(start, 0) << "the sound does not go on at 1.5 s";
    EXPECT_NEAR(t.card.Media().positionMs, 1650, 60);
    EXPECT_EQ(t.card.RunTrack(2), kEnded);
    EXPECT_TRUE(std::equal(rest.begin(), rest.end(), t.card.audio.begin() + start));
}

TEST(UltraGsMedia_Test, ATakenOutStickPlaysItsBufferAndSaysWhy)
{
    Playing t(48000 * 8);
    t.card.Run(1000000);
    const uint32_t buffered = t.card.Media().bufferedBytes;
    EXPECT_GT(buffered, 48000u * 4 / 2) << "more than half a second ahead";
    t.card.Eject(0);
    t.card.Run(200000);
    EXPECT_EQ(t.card.State(), kPlaying) << "what is decoded goes on";
    EXPECT_EQ(t.card.RunTrack(8), kFailed);
    const std::vector<uint8_t> state = t.card.Call(kState);
    EXPECT_EQ(state[1], 2) << "reason: removed";
    const ptrdiff_t start = FindStart(t.card.audio, t.pcm);
    ASSERT_GE(start, 0);
    EXPECT_TRUE(std::equal(t.pcm.begin(), t.pcm.begin() + 48000 * 2, t.card.audio.begin() + start)) << "no gap before the end";
    t.card.Open(0, "TUNE.FLA");
    EXPECT_EQ(t.card.status, 0x17) << "MEDIA";

    // Back in: a new medium for the firmware
    const uint32_t changes = t.card.Media().unit[0].changes;
    t.card.Insert(0, t.disk);
    t.card.Run(kAttachUs);
    EXPECT_EQ(t.card.Media().unit[0].changes, changes + 1u);
    t.card.Open(0, "TUNE.FLA");
    EXPECT_EQ(t.card.status, 0);
}

TEST(UltraGsMedia_Test, AMediumThatDoesNotReadFailsTheTrack)
{
    Playing t(48000 * 8);
    t.card.Run(500000);
    t.disk.broken = true;
    EXPECT_EQ(t.card.RunTrack(8), kFailed);
    EXPECT_EQ(t.card.Call(kState).at(1), 3) << "reason: does not read";
    EXPECT_GT(t.card.Media().readRetries, 0u);
}

TEST(UltraGsMedia_Test, StorageTakesTimeAndASlowStickRunsOut)
{
    // 48 kHz stereo at about 100 KB/s: the model's stick has no trouble, one with 8 ms a sector (62 KB/s) has
    Playing fast(48000 * 4);
    fast.card.Run(3000000);
    EXPECT_EQ(fast.card.Media().underruns, 0u);
    EXPECT_GT(fast.card.Media().readUs, 0u);
    EXPECT_GT(fast.card.Media().decodeUs, 3u * 140000u) << "a decoder's share of the core for three seconds";

    UltraGsMediaTiming slow{};
    slow.usbSectorUs = 8000;
    Playing late(48000 * 4, slow);
    late.card.Run(3000000);
    EXPECT_GT(late.card.Media().underruns, 0u);
}

TEST(UltraGsMedia_Test, TheAnswerWaitsForTheMedium)
{
    UltraGsMediaTiming slow{};
    slow.usbCommandUs = 100000;
    Disk disk(MakeExFat({{"A.MOD", SmallMod()}}));
    Card card(UltraGsBoardPicoGus, false, slow);
    card.Insert(0, disk);
    card.Run(kAttachUs);
    const uint64_t before = card.now;
    card.Call(kVolume, {0});
    EXPECT_GE(card.now - before, 100000u * disk.reads);
    EXPECT_GT(disk.reads, 1u);
}

TEST(UltraGsMedia_Test, AModuleIsLoadedByTheCardAndPlays)
{
    const std::vector<uint8_t> mod = SmallMod();
    Disk disk(MakeExFat({{"A.MOD", mod}}));
    Card card;
    card.Insert(1, disk);   // the second drive of a reader
    card.Run(kAttachUs);
    card.Path("A.MOD");
    const std::vector<uint8_t> load = card.Call(kLoad, {1, 3});
    ASSERT_EQ(card.status, 0);
    ASSERT_EQ(load.size(), 6u);
    EXPECT_EQ(Get32(load, 2), mod.size());
    const std::vector<uint8_t> handle(load.begin(), load.begin() + 2);
    card.Run(100000);
    EXPECT_EQ(Get32(card.Call(0x12, handle), 10), mod.size()) << "uploaded";
    card.Call(kSeal, {handle[0], handle[1], 0, 0, 0, 0, 0});
    ASSERT_EQ(card.status, 0);
    card.Call(kPlayMod, {handle[0], handle[1], 1});
    ASSERT_EQ(card.status, 0);
    card.audio.clear();
    card.Run(200000);
    EXPECT_TRUE(std::any_of(card.audio.begin(), card.audio.end(), [](int16_t s) { return s != 0; }));
}

TEST(UltraGsMedia_Test, ATrackFromTheHostPlaysWithoutAMedium)
{
    const std::vector<int16_t> pcm = Tune(20000);
    const std::vector<uint8_t> flac = MakeFlac(pcm, 48000);
    Card card;
    const std::vector<uint8_t> feed = card.Call(kFeed, Le32(1u << 18));
    ASSERT_EQ(card.status, 0);
    card.audio.clear();
    uint32_t sequence = 1;
    for (size_t at = 0; at < flac.size(); at += 1024)
    {
        const size_t n = std::min<size_t>(1024, flac.size() - at);
        std::vector<uint8_t> q{feed[0], feed[1]};
        const std::vector<uint8_t> s = Le32(sequence++);
        q.insert(q.end(), s.begin(), s.end());
        q.insert(q.end(), {static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8), 0});
        card.Out(kBase + 3, kStreamFeed);
        card.Out(kBase + 3, 9);
        for (const uint8_t b : q)
            card.Out(kBase + 3, b);
        for (int i = 0; !(card.In(kBase + 1) & 8); ++i, card.now += 8)
            ASSERT_LT(i, 100000) << "no write grant";
        for (size_t i = 0; i < n; ++i)
            card.Out(kBase, flac[at + i]);
        card.Reply();
        ASSERT_EQ(card.status, 0);
    }
    card.Call(kStreamEof, {feed[0], feed[1]});
    EXPECT_EQ(card.RunTrack(3), kEnded);
    EXPECT_TRUE(card.Media().fromHost);
    const ptrdiff_t start = FindStart(card.audio, pcm);
    ASSERT_GE(start, 0);
    EXPECT_TRUE(std::equal(pcm.begin(), pcm.end(), card.audio.begin() + start));
}

TEST(UltraGsMedia_Test, HowTheCallerSplitsTheTimeDoesNotMatter)
{
    // Both cards at once: a saved state that took an address along (FatFs's name buffers of a mounted volume) differs
    // between them every time, not only when the second card happens to get the first one's memory
    Playing t[2]{Playing(48000), Playing(48000)};
    std::vector<uint8_t> state[2];
    for (int run = 0; run < 2; ++run)
    {
        t[run].card.Run(700000, run ? 37 : 20000);
        state[run].resize(UltraGsStateSize(t[run].card.card));
        UltraGsSave(t[run].card.card, state[run].data(), state[run].size());
    }
    EXPECT_EQ(t[0].card.audio, t[1].card.audio);
    EXPECT_EQ(state[0], state[1]);
}

/// A card that took another one's state reads long names in its own buffers: the other card may be gone (under ASan a
/// volume still pointing at the first card's name buffers is a heap-use-after-free)
TEST(UltraGsMedia_Test, ACardLoadedFromAnotherOnesStateKeepsNoLinkToIt)
{
    std::vector<NamedFile> files;
    for (int i = 0; i < 5; ++i)
        files.push_back({"A LONG FILE NAME NUMBER " + std::to_string(i) + ".TXT", {'x'}});
    files.push_back({"A TRACK WITH A LONG NAME.FLA", MakeFlac(Tune(4800), 48000)});
    Disk disk(MakeExFat(files, 2048));
    auto a = std::make_unique<Card>();
    Card b;
    a->Insert(0, disk);
    a->Run(kAttachUs);
    const std::vector<std::string> names = a->List(0, "");
    ASSERT_EQ(names.size(), files.size());

    std::vector<uint8_t> blob(UltraGsStateSize(a->card));
    ASSERT_EQ(UltraGsSave(a->card, blob.data(), blob.size()), blob.size());
    std::memcpy(b.psram.get(), a->psram.get(), ULTRAGS_PSRAM_BYTES);
    ASSERT_TRUE(UltraGsLoad(b.card, blob.data(), blob.size()));
    b.now = a->now;
    b.Insert(0, disk);  // the same medium: the volume stays mounted
    a.reset();

    EXPECT_EQ(b.List(0, ""), names);
    b.Open(0, files.back().name);
    EXPECT_EQ(b.status, 0) << files.back().name;
}

/// A saved state in the middle of a track, a folder half read and a module half loaded goes on in another card as in
/// the first one, sample for sample and byte for byte
TEST(UltraGsMedia_Test, ASavedStateGoesOnBitExact)
{
    std::vector<uint8_t> big = SmallMod();
    big.resize(300000);
    for (const bool mp3 : {false, true})
    {
        SCOPED_TRACE(mp3 ? "MP3" : "FLAC");
        const std::vector<uint8_t> song = mp3 ? ReadAll("testdata/sound/neogs/mp3/eyeache1-22k-mono-vbr-id3.mp3")
                                              : MakeFlac(Tune(48000 * 2), 48000);
        std::vector<NamedFile> files{{"SONG.BIN", song}, {"BIG.MOD", big}};
        for (int i = 0; i < 12; ++i)
            files.push_back({"FILE NUMBER " + std::to_string(i) + ".TXT", {'x'}});
        Disk disk(MakeExFat(files, 2048));
        Card a, b;
        a.Insert(0, disk);
        a.Run(kAttachUs);
        a.Open(0, "SONG.BIN");
        ASSERT_EQ(a.status, 0);
        a.Play();
        a.Path("");
        a.Call(kDir, {0, 0, 0});
        a.Path("BIG.MOD");
        a.Call(kLoad, {0, 3});
        ASSERT_EQ(a.status, 0);
        a.Run(200000);
        ASSERT_TRUE(a.Media().loading);

        std::vector<uint8_t> blob(UltraGsStateSize(a.card)), again(blob.size());
        ASSERT_EQ(UltraGsSave(a.card, blob.data(), blob.size()), blob.size());
        std::memcpy(b.psram.get(), a.psram.get(), ULTRAGS_PSRAM_BYTES);
        ASSERT_TRUE(UltraGsLoad(b.card, blob.data(), blob.size()));
        b.now = a.now;
        const uint32_t changes = b.Media().unit[0].changes;
        b.Insert(0, disk);   // the reader comes back, the medium was there all along
        EXPECT_EQ(b.Media().unit[0].changes, changes);
        UltraGsSave(b.card, again.data(), again.size());
        EXPECT_EQ(blob, again);

        a.audio.clear();
        for (Card* c : {&a, &b})
        {
            c->Run(300000);
            c->Path("");
            c->List(0, "");
            c->Run(1500000);   // to the end of the module's load
        }
        EXPECT_EQ(a.audio, b.audio);
        UltraGsSave(a.card, blob.data(), blob.size());
        UltraGsSave(b.card, again.data(), again.size());
        EXPECT_EQ(blob, again);
        EXPECT_EQ(std::memcmp(a.psram.get(), b.psram.get(), ULTRAGS_PSRAM_BYTES), 0);
        EXPECT_FALSE(a.Media().loading);
    }
}

TEST(UltraGsMedia_Test, AResetClosesTheTrackAndFindsTheMediumAgain)
{
    Playing t(48000 * 4);
    t.card.Run(300000);
    UltraGsReset(t.card.card, t.card.now);
    EXPECT_FALSE(t.card.Media().open);
    EXPECT_EQ(t.card.Media().unit[0].state, 0) << "enumerated anew";
    t.card.Run(kAttachUs);
    EXPECT_EQ(t.card.Media().unit[0].state, 1);
    t.card.Open(0, "TUNE.FLA");
    EXPECT_EQ(t.card.status, 0);
}

TEST(UltraGsMedia_Test, TwoCardsKeepTheirMediaApart)
{
    Disk one(MakeExFat({{"ONE.TXT", {'1'}}})), two(MakeExFat({{"TWO.TXT", {'2'}}}));
    Card a, b;
    a.Insert(0, one);
    b.Insert(0, two);
    a.Run(kAttachUs);
    b.Run(kAttachUs);
    EXPECT_EQ(a.List(0, ""), std::vector<std::string>{"ONE.TXT"});
    EXPECT_EQ(b.List(0, ""), std::vector<std::string>{"TWO.TXT"});
    EXPECT_EQ(a.List(0, ""), std::vector<std::string>{"ONE.TXT"});
}
