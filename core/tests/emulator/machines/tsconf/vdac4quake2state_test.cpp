// The VDAC4 Tang's Quake II core (bomzh-3D) as time travel saves it (docs/inprogress/2026-11-15-tsconf-vdac4/quake2.md
// §8.1): the core's state without its SDRAM, the SDRAM apart, and the Evo side apart from the rest. A state taken
// anywhere in the command stream (inside a command, inside WRITE data, after an RD copy) and loaded into another core
// goes on to the same results as the run that was never cut.

#include <gtest/gtest.h>

#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "3rdparty/bomzh/bomzh.h"
#include "emulator/platforms/tsconf/vdac4/vdac4bomzh.h"
#include "emulator/platforms/tsconf/vdac4/vdac4espstate.h"

namespace
{
constexpr uint32_t kQueue = 0x40000;
constexpr uint32_t kRdAddr = 0x88;
constexpr uint32_t kRdLen = 0x8C;

/// One LINK write: a queue word or a register
struct Op
{
    uint32_t address;
    uint32_t value;
};

void Queue(std::vector<Op>& ops, std::initializer_list<uint32_t> words)
{
    for (uint32_t w : words)
        ops.push_back({kQueue, w});
}

/// A stream that touches every part of the state: the palette and a texture by WRITE (longer than one streamed
/// piece), SETUP (16 x 8, frames 0x10000 / 0x20000, z 0x30000), FILL, TEX, POINT, PIC, VBUF / STBUF / TRIS, TIME,
/// SCISSOR, FRAME with a blend, MARK, and RD copies into the window between them
std::vector<Op> Stream()
{
    std::vector<Op> ops;
    Queue(ops, {0x0900'0002u, 0x50000, 0x0A00'0000u, 0x0000'1E14u});  // palette: color 1 = 0A 14 1E
    // WRITE 1300 words at 0x100000: an 8 x 8 tiled texture (its first 64 bytes) and more data past one piece
    ops.push_back({kQueue, 0x0900'0000u | 1300u});
    ops.push_back({kQueue, 0x100000});
    for (uint32_t i = 0; i < 1300; ++i)
        ops.push_back({kQueue, 0x0101'0101u * ((i * 7 + 3) & 0xFF)});
    Queue(ops, {0x0A00'0000u, 0x10000, 0x20000, 0x30000, (8u << 16) | 16u, 0x40000, 0, 0x50000, 0x60000});
    Queue(ops, {0x0600'0001u, 0, (8u << 16) | 16u, 0});            // FILL z with 0
    Queue(ops, {0x0600'0000u, 0, (8u << 16) | 16u, 1});            // FILL the frame with color 1
    Queue(ops, {0x0100'0000u, 0x100000, 3u | (3u << 4)});          // TEX tiled 8 x 8
    Queue(ops, {0x0400'0205u, (2u << 16) | 3u, 1u << 28});          // POINT 2 x 2, color 5
    ops.push_back({kRdAddr, 0x10000});
    ops.push_back({kRdLen, 4});                                     // the frame drawn so far into the window
    Queue(ops, {0x0500'0000u, (1u << 16) | 4u, (4u << 16) | 6u, 0x100000, 8, 0x10000, 0x10000});  // PIC 6 x 4
    Queue(ops, {0x0C00'0003u, (1u << 16) | 1u, 1u << 28, 100, (1u << 16) | 14u, 1u << 28, 200,
                (7u << 16) | 1u, 1u << 28, 300});                   // VBUF: three vertices
    Queue(ops, {0x0D00'0003u, 0, 7u, 7u << 16});                    // STBUF: three texture points
    Queue(ops, {0x0E00'1C01u, 0u | (1u << 9) | (2u << 18), 0u | (1u << 9) | (2u << 18)});  // TRIS, no light, z
    Queue(ops, {0x0800'0000u, 77});                                 // TIME
    Queue(ops, {0x0B00'0000u, (1u << 16) | 2u, (7u << 16) | 12u});  // SCISSOR
    Queue(ops, {0x0400'0309u, (3u << 16) | 8u, 1u << 29});          // POINT 3 x 3 inside the scissor
    Queue(ops, {0x0700'0000u, 0x4010'2030u});                       // FRAME, blended
    Queue(ops, {0x0F00'0000u, 0x1234});                             // MARK
    ops.push_back({kRdAddr, 0x30000});
    ops.push_back({kRdLen, 8});                                     // z into the window
    Queue(ops, {0x0600'0000u, (2u << 16) | 2u, (3u << 16) | 5u, 9}); // the next frame begins
    return ops;
}

void Feed(Vdac4BomzhCore& core, const std::vector<Op>& ops, size_t from, size_t to)
{
    for (size_t i = from; i < to; ++i)
        core.LinkWrite(ops[i].address, ops[i].value);
}

std::vector<uint8_t> StateOf(const Vdac4BomzhCore& core)
{
    std::vector<uint8_t> bytes;
    Vdac4EspStateWriter w(bytes);
    core.Save(w);
    return bytes;
}

std::vector<uint8_t> Picture(const Vdac4BomzhCore& core)
{
    std::vector<uint8_t> rgba;
    uint16_t width = 0, height = 0;
    if (!core.ShownPicture(rgba, width, height))
        rgba.clear();
    return rgba;
}

/// The index of the first op with this address and value
size_t IndexOf(const std::vector<Op>& ops, uint32_t address, uint32_t value)
{
    for (size_t i = 0; i < ops.size(); ++i)
        if (ops[i].address == address && ops[i].value == value)
            return i;
    return ops.size();
}
}  // namespace

/// The model's fast line pieces (`segment_fast`, used with no pixel hook) draw what its reference `segment` draws
/// (run with a pixel hook that does nothing): random polygons in every mode, half of them in the modes with their own
/// instances, over random textures, lightmaps and tables give the same SDRAM, state and counters
TEST(Vdac4BomzhState_Test, FastPiecesDrawAsTheReference)
{
    constexpr uint32_t kMem = 1u << 20;
    uint32_t seed = 0x2468ACE1u;
    auto next = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return seed;
    };
    std::vector<uint8_t> sdram(kMem);
    for (uint8_t& b : sdram)
        b = static_cast<uint8_t>(next() >> 24);
    std::vector<uint32_t> w = {(uint32_t{BZ_SETUP} << 24), 0x10000, 0x20000, 0x30000, (64u << 16) | 96u,
                               0x40000, 0x50000, 0x60000, 0x61000};
    auto range = [&next](int lo, int hi) { return lo + static_cast<int>(next() % static_cast<uint32_t>(hi - lo + 1)); };
    for (int k = 0; k < 600; ++k)
    {
        if (k % 8 == 0)
        {
            const bool linear = (next() & 1) != 0;
            w.push_back((uint32_t{BZ_TEX} << 24) | (linear ? (1u << 16) | static_cast<uint32_t>(range(1, 70)) : 0u));
            w.push_back(0x70000u + (next() & 0x3FFFFu));
            w.push_back(linear ? (static_cast<uint32_t>(range(64, 200)) << 16) | static_cast<uint32_t>(range(1, 70))
                               : static_cast<uint32_t>(range(0, 7) | (range(0, 7) << 4)));
            w.push_back(uint32_t{BZ_LMAP} << 24);
            w.push_back(0xC0000u + (next() & 0xFFFFu));
            w.push_back((static_cast<uint32_t>(range(0, 6)) << 24) | (static_cast<uint32_t>(range(1, 20)) << 16) |
                        static_cast<uint32_t>(range(1, 20)));
            w.push_back(next() & 0x00FFFFFFu);
            w.push_back(next() & 0x00FFFFFFu);
            w.push_back(uint32_t{BZ_TIME} << 24);
            w.push_back(next());
        }
        const int n = range(3, 6);
        uint32_t mode = next() & 0x7FFu;
        if (k % 2 == 1)
        {   // the modes the model has its own instances for (Quake II's world, water, sky, models)
            const uint32_t own[4] = {0x419u, 0x025u, 0x01Au, 0x14Du};
            mode = own[(k / 2) % 4];
        }
        if ((mode & BZ_M_LIGHT) == (3u << 1))
            mode &= ~static_cast<uint32_t>(BZ_M_LIGHT);
        w.push_back((uint32_t{BZ_POLY} << 24) | (mode << 8) | static_cast<uint32_t>(n));
        const int cx = range(-20, 115), cy = range(-20, 85), r = range(8, 60);
        for (int v = 0; v < n; ++v)
        {   // a convex fan around (cx, cy), in Q12.4
            const int ax[6] = {16, 11, -6, -16, -11, 6}, ay[6] = {0, 12, 15, 0, -12, -15};
            const int x = (cx * 16) + ax[(v * 6) / n] * r;
            const int y = (cy * 16) + ay[(v * 6) / n] * r;
            w.push_back((static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16) | static_cast<uint16_t>(x));
        }
        const int grads = (mode & BZ_M_LIGHT) == BZ_L_VERT ? 4 : 3;
        for (int g = 0; g < grads; ++g)
        {
            const bool zi = g == 0;
            w.push_back(zi ? static_cast<uint32_t>(range(1 << 15, 1 << 29)) : next());
            w.push_back(static_cast<uint32_t>(static_cast<int32_t>(next() % 400001u) - 200000) * (zi ? 64u : 1u));
            w.push_back(static_cast<uint32_t>(static_cast<int32_t>(next() % 400001u) - 200000) * (zi ? 64u : 1u));
        }
    }
    auto run = [&](bool hook) {
        bz_t* bz = bz_create(kMem);
        std::memcpy(bz_mem(bz), sdram.data(), kMem);
        if (hook)
            bz_set_hooks(bz, nullptr, [](void*, int, int, int32_t, int32_t, int32_t, int32_t) {}, nullptr);
        EXPECT_EQ(bz_exec(bz, w.data(), static_cast<uint32_t>(w.size())), 0u);
        std::vector<uint8_t> out(bz_mem(bz), bz_mem(bz) + kMem);
        const size_t memBytes = out.size();
        out.resize(memBytes + BZ_STATE_BYTES);
        bz_state_save(bz, out.data() + memBytes);
        const bz_stats_t* st = bz_stats(bz);
        const uint8_t* sp = reinterpret_cast<const uint8_t*>(st);
        out.insert(out.end(), sp, sp + sizeof(bz_stats_t));
        const uint64_t written = st->px_written;
        bz_free(bz);
        return std::make_pair(out, written);
    };
    const auto fast = run(false);
    const auto reference = run(true);
    EXPECT_GT(fast.second, 20000u) << "the polygons should cover the screen many times";
    ASSERT_EQ(fast.first.size(), reference.first.size());
    size_t first = fast.first.size();
    for (size_t i = 0; i < fast.first.size() && first == fast.first.size(); ++i)
        if (fast.first[i] != reference.first[i])
            first = i;
    EXPECT_EQ(first, fast.first.size()) << "first different byte (SDRAM, then state, then counters) at " << first;
}

/// The shown frame as RGBA is the model's original per-point formula (palette, then the FRAME's blend), the frame
/// placed at the top of SDRAM wrapping to its start
TEST(Vdac4BomzhState_Test, ShownPictureIsTheBlendedPalette)
{
    constexpr uint32_t kMem = 1u << 16;
    constexpr int kW = 40, kH = 30, kS = 48;
    uint32_t seed = 0x13579BDFu;
    auto next = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<uint8_t>(seed >> 24);
    };
    bz_t* bz = bz_create(kMem);
    uint8_t* mem = bz_mem(bz);
    for (uint32_t i = 0; i < kMem; ++i)
        mem[i] = next();
    const uint32_t fb0 = kMem - 7 * kS;  // the shown frame after one FRAME (draw goes to 1): its last rows wrap
    const uint32_t blend = 0x9C305AE0u;
    const uint32_t w[] = {uint32_t{BZ_SETUP} << 24, fb0, 0x1000, 0x3000, (uint32_t{kH} << 16) | kW,
                          0x4000, 0x8000, 0x9000, 0xA000, uint32_t{BZ_FRAME} << 24, blend};
    ASSERT_EQ(bz_exec(bz, w, static_cast<uint32_t>(std::size(w))), 0u);
    std::vector<uint8_t> rgba(kW * kH * 4);
    bz_shown_rgba(bz, rgba.data());
    std::vector<uint8_t> rgb(kW * kH * 3);
    bz_shown_rgb(bz, rgb.data());
    const int a = static_cast<int>(blend >> 24);
    for (int i = 0; i < kW * kH; ++i)
        for (int c = 0; c < 4; ++c)
        {
            int v = 0xFF;
            if (c < 3)
            {
                const uint8_t index = mem[(fb0 + static_cast<uint32_t>((i / kW) * kS + i % kW)) & (kMem - 1)];
                v = mem[0x9000 + index * 3 + c];
                const int b = static_cast<int>((blend >> (8 * c)) & 0xFF);
                v += ((b - v) * a) >> 8;  // asr: the products are below 2^16 in size
                ASSERT_EQ(rgb[i * 3 + c], static_cast<uint8_t>(v)) << "rgb point " << i << " channel " << c;
            }
            ASSERT_EQ(rgba[i * 4 + c], static_cast<uint8_t>(v)) << "rgba point " << i << " channel " << c;
        }
    bz_free(bz);
}

/// The model's state has the size the header says, the same bytes on every host
TEST(Vdac4BomzhState_Test, ModelStateHasItsFixedSize)
{
    bz_t* bz = bz_create(1u << 16);
    ASSERT_NE(bz, nullptr);
    std::vector<uint8_t> a(BZ_STATE_BYTES + 16, 0xEE);
    bz_state_save(bz, a.data());
    for (size_t i = BZ_STATE_BYTES; i < a.size(); ++i)
        EXPECT_EQ(a[i], 0xEE) << "written past BZ_STATE_BYTES at " << i;
    bz_free(bz);
}

/// Cut anywhere, saved, loaded into a fresh core with the SDRAM copied: the rest of the stream gives the same core
/// state, SDRAM, picture and window as the run never cut
TEST(Vdac4BomzhState_Test, StateCutAnywhereGoesOnAsTheUncutRun)
{
    const std::vector<Op> ops = Stream();
    Vdac4BomzhCore whole;
    ASSERT_TRUE(whole.IsReady());
    Feed(whole, ops, 0, ops.size());
    const std::vector<uint8_t> wholeState = StateOf(whole);
    const std::vector<uint8_t> wholePicture = Picture(whole);
    ASSERT_FALSE(wholePicture.empty());
    EXPECT_EQ(whole.Frames(), 1u);
    EXPECT_EQ(whole.GetStats().badWords, 0u);
    EXPECT_FALSE(whole.GetStats().badCommand);

    const size_t writeData = 7;                                     // inside the WRITE data, before its first piece
    const size_t writePiece = 6 + 1100;                             // past its first streamed piece
    const size_t setupMiddle = IndexOf(ops, kQueue, 0x10000) + 2;   // inside SETUP
    const size_t afterRd = IndexOf(ops, kRdLen, 4) + 1;             // the window holds a copy
    const size_t trisMiddle = IndexOf(ops, kQueue, 0x0E00'1C01u) + 1;
    const size_t vbufMiddle = IndexOf(ops, kQueue, 0x0C00'0003u) + 4;
    const size_t afterFrame = IndexOf(ops, kQueue, 0x0F00'0000u);
    for (size_t cut : {writeData, writePiece, setupMiddle, afterRd, vbufMiddle, trisMiddle, afterFrame})
    {
        SCOPED_TRACE("cut at op " + std::to_string(cut));
        ASSERT_LT(cut, ops.size());
        Vdac4BomzhCore first;
        Feed(first, ops, 0, cut);
        const std::vector<uint8_t> state = StateOf(first);

        Vdac4BomzhCore second;
        Feed(second, ops, 0, 40);  // another history: everything of it must go
        std::memcpy(second.Memory(), first.Memory(), Vdac4BomzhCore::kMemoryBytes);
        Vdac4EspStateReader r(state.data(), state.size());
        ASSERT_TRUE(second.Load(r));
        EXPECT_TRUE(r.AtEnd());
        EXPECT_EQ(StateOf(second), state) << "the loaded state saves the same bytes";

        Feed(second, ops, cut, ops.size());
        EXPECT_EQ(StateOf(second), wholeState);
        EXPECT_EQ(std::memcmp(second.Memory(), whole.Memory(), Vdac4BomzhCore::kMemoryBytes), 0) << "SDRAM";
        EXPECT_EQ(Picture(second), wholePicture);
        for (uint32_t i = 0; i < 1024; ++i)
            ASSERT_EQ(second.LinkRead(0x1000 + 4 * i), whole.LinkRead(0x1000 + 4 * i)) << "window word " << i;
    }
}

/// A state of another kind is refused and leaves the core as it was
TEST(Vdac4BomzhState_Test, ForeignStateIsRefused)
{
    const std::vector<Op> ops = Stream();
    Vdac4BomzhCore core;
    Feed(core, ops, 0, 30);
    const std::vector<uint8_t> before = StateOf(core);
    std::vector<uint8_t> bad = before;
    bad[0] ^= 1;
    Vdac4EspStateReader r(bad.data(), bad.size());
    EXPECT_FALSE(core.Load(r));
    std::vector<uint8_t> shortState(before.begin(), before.end() - 3);
    Vdac4EspStateReader s(shortState.data(), shortState.size());
    EXPECT_FALSE(core.Load(s));
    EXPECT_EQ(StateOf(core), before);
}

/// Reset brings the core to a fresh one's state: its SDRAM zero, the registers at reset
TEST(Vdac4BomzhState_Test, ResetIsAFreshCore)
{
    const std::vector<Op> ops = Stream();
    Vdac4BomzhCore used;
    Feed(used, ops, 0, ops.size());
    used.Reset();
    Vdac4BomzhCore fresh;
    EXPECT_EQ(StateOf(used), StateOf(fresh));
    EXPECT_EQ(std::memcmp(used.Memory(), fresh.Memory(), Vdac4BomzhCore::kMemoryBytes), 0);
}

/// The Evo side (M_SEL, the Evo's SPI, the reset rule) saves and loads apart from the rest, which the ESP's LINK
/// writes alone move: TTD stores it at every capture and computes the rest again by a replay. The state hash
/// follows the whole state
TEST(Vdac4BomzhState_Test, EvoSideGoesApartFromTheLinkSide)
{
    const std::vector<Op> ops = Stream();
    Vdac4BomzhCore a;
    Feed(a, ops, 0, ops.size() / 2);
    a.SetMsel(true, 100);
    a.EvoByte(0x68, 120);
    std::vector<uint8_t> evo;
    {
        Vdac4EspStateWriter w(evo);
        a.SaveEvoSide(w);
    }
    // The same LINK side with another Evo side: the Evo side's bytes bring the whole state back
    Vdac4BomzhCore b;
    Feed(b, ops, 0, ops.size() / 2);
    EXPECT_NE(a.StateHash(), b.StateHash());
    Vdac4EspStateReader r(evo.data(), evo.size());
    ASSERT_TRUE(b.LoadEvoSide(r));
    EXPECT_TRUE(r.AtEnd());
    EXPECT_EQ(a.StateHash(), b.StateHash());
    EXPECT_EQ(StateOf(a), StateOf(b));
    // A LINK write moves the hash, not the Evo side
    a.LinkWrite(kQueue, 0x0700'0000u);
    a.LinkWrite(kQueue, 0);
    EXPECT_NE(a.StateHash(), b.StateHash());
    std::vector<uint8_t> evoAfter;
    {
        Vdac4EspStateWriter w(evoAfter);
        a.SaveEvoSide(w);
    }
    EXPECT_EQ(evoAfter, evo);
    // Foreign bytes are refused
    evo[0] ^= 1;
    Vdac4EspStateReader bad(evo.data(), evo.size());
    EXPECT_FALSE(b.LoadEvoSide(bad));
}

/// The shown serial moves with what can change the picture (FRAME, SETUP, a WRITE over the shown frame), not with
/// drawing into the other frame or a WRITE elsewhere
TEST(Vdac4BomzhState_Test, ShownSerialFollowsThePicture)
{
    const std::vector<Op> ops = Stream();
    Vdac4BomzhCore core;
    Feed(core, ops, 0, ops.size());
    uint64_t serial = core.ShownSerial();
    core.LinkWrite(kQueue, 0x0600'0000u);  // FILL into the frame drawn: the shown one keeps its picture
    core.LinkWrite(kQueue, 0);
    core.LinkWrite(kQueue, (8u << 16) | 16u);
    core.LinkWrite(kQueue, 3);
    EXPECT_EQ(core.ShownSerial(), serial);
    for (uint32_t w : {0x0900'0001u, 0x200000u, 0x1234'5678u})  // WRITE far from the frames
        core.LinkWrite(kQueue, w);
    EXPECT_EQ(core.ShownSerial(), serial);
    // One FRAME after SETUP: the shown frame is fb[0], a WRITE over it changes the picture
    for (uint32_t w : {0x0900'0001u, 0x10000u, 0x0303'0303u})
        core.LinkWrite(kQueue, w);
    EXPECT_GT(core.ShownSerial(), serial);
    serial = core.ShownSerial();
    core.LinkWrite(kQueue, 0x0700'0000u);
    core.LinkWrite(kQueue, 0);
    EXPECT_GT(core.ShownSerial(), serial);
}
