/// Plays a scenario file of the WD1793 co-simulation on the microcode interpreter and prints what the RTL's player
/// prints (POC 058). VG93_ROM names the microcode; VG93_NOSKIP=1 executes every word instead of jumping over waits.
///

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "drive.h"

using namespace vg93;

static uint32_t Fnv(const std::vector<uint8_t>& v)
{
    uint32_t h = 2166136261u;
    for (uint8_t b : v)
        h = (h ^ b) * 16777619u;
    return h;
}

static std::vector<uint8_t> GeneratedImage(unsigned tracks, unsigned sides)
{
    std::vector<uint8_t> v(size_t(tracks) * sides * 4096);
    for (size_t i = 0; i < v.size(); i++)
    {
        const size_t n = i / 256, b = i % 256;
        v[i] = static_cast<uint8_t>(n * 131 + b * 7 + (b >> 3) + 0x35);
    }
    return v;
}

/// The stream TR-DOS sends to WRITE TRACK
static std::vector<uint8_t> FormatStream(int track, int side, bool skew, uint8_t fill)
{
    std::vector<uint8_t> v;
    const auto rep = [&](int n, int b) { v.insert(v.end(), n, static_cast<uint8_t>(b)); };
    for (int i = 0; i < 16; i++)
    {
        const int sector = skew ? (i % 2 ? 8 + i / 2 + 1 : i / 2 + 1) : i + 1;
        rep(10, 0x4E); rep(12, 0); rep(3, 0xF5); rep(1, 0xFE);
        rep(1, track); rep(1, side); rep(1, sector); rep(1, 1); rep(1, 0xF7);
        rep(22, 0x4E); rep(12, 0); rep(3, 0xF5); rep(1, 0xFB); rep(256, fill); rep(1, 0xF7); rep(60, 0x4E);
    }
    return v;
}

/// The host of the RTL bench, clock by clock: 28 MHz, 8 clocks a T-state (tb_beta.h, fdc_tb.h of the co-simulation)
struct Host
{
    BetaDrive drive;
    Vg93<BetaDrive> chip;
    Time t = 0, commandAt = 0, gapUntil = 0;
    static constexpr Time T_STATE = 8, GAP = 7 * T_STATE;
    /// The RCLK edge after the end of a word, measured on the bench
    static constexpr Time CELL_PHASE = 29;

    explicit Host(const Rom& rom) : chip(drive, rom)
    {
        drive.loadTime = 45066;  // a track from the bench's SD card, measured
        drive.origin = CELL_PHASE;
    }

    uint8_t System()
    {
        chip.Run(t);
        return (chip.s.intrqPin ? 0x80 : 0) | (chip.s.drqPin ? 0x40 : 0);
    }

    uint8_t In(unsigned port)
    {
        t += T_STATE;
        uint8_t v;
        if (port == 0xFF)
        {
            v = System();
            t += 3 * T_STATE;
        }
        else
        {
            const Time begin = Select();
            t += T_STATE;
            v = chip.Read(port >> 5, begin, t);
        }
        t += GAP;
        return v;
    }
    void Out(unsigned port, uint8_t v)
    {
        t += T_STATE;
        if (port == 0xFF)
        {
            chip.Run(t + 1);
            drive.WriteSystem(v, t + 1);
            chip.ResetChanged(t + 1);
            t += 3 * T_STATE;
        }
        else
        {
            const Time begin = Select();
            t += T_STATE;
            chip.Write(port >> 5, v, begin, t + 2);
            gapUntil = t + 1 + 252;
        }
        t += GAP;
    }
    /// Two clocks of T2, then the board's WAIT: an access waits until 9 us after a write
    Time Select()
    {
        const Time begin = std::max(t, gapUntil) + 2;
        t = std::max(t + 2 * T_STATE, gapUntil);
        return begin;
    }
    bool WaitIntrq(double ms)
    {
        const Time end = t + static_cast<Time>(ms * 28000);
        for (; t < end; t += 50)
            if (System() & 0x80)
                return true;
        return System() & 0x80;
    }

    /// As the bench does it: run up to a tick of the step timer, then turn the disk to 4 ms before the index
    void Align()
    {
        for (int i = 0; i < 28 * 5000; i++)
        {
            const uint8_t last = chip.s.stepCount;
            chip.Run(++t);
            if (chip.s.stepCount > last && chip.s.stepCount > 200 && chip.s.stepSkip)
                break;
        }
        drive.origin = t - t % 112 + CELL_PHASE + 125 * 16 * RCLK_CELL;
    }
};

int main(int argc, char** argv)
{
    static Rom rom;
    if (argc < 2 || !rom.Load(getenv("VG93_ROM")))
    {
        fprintf(stderr, "usage: VG93_ROM=vg93-microcode-rom.hex scenario FILE\n");
        return 2;
    }
    Host h(rom);
    h.chip.skipQuietWords = !getenv("VG93_NOSKIP");
    unsigned tracks = 80, sides = 2;
    std::vector<uint8_t> image;
    bool wholeTrack = false;
    const auto us = [&](Time t) { return double(t - h.commandAt) / 28; };
    std::ifstream in(argv[1]);
    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
            continue;
        printf("> %s\n", line.c_str());
        std::istringstream ss(line);
        std::string op, a;
        ss >> op;
        double ms = 0;
        unsigned n = 0, v = 0;
        if (line == "cmd d4")
            h.Align();
        if (op == "img")
        {
            ss >> a >> v;
            if (a == "gen")
            {
                tracks = v;
                ss >> sides;
                image = GeneratedImage(tracks, sides);
            }
            else if (a == "ro")
                h.drive.readOnly = v != 0;
        }
        else if (op == "mount")
        {
            h.t += h.drive.loadTime;  // the bench waits for the first track, the chip still in reset
            h.drive.Mount(image, tracks, sides);
        }
        else if (op == "unmount")
            h.drive.loaded = false;
        else if (op == "sys" || op == "cmd")
        {
            ss >> std::hex >> v;
            if (op == "cmd")
            {
                h.commandAt = h.t;
                wholeTrack = line.size() == 6 && line[4] == 'E';
            }
            h.Out(op == "cmd" ? 0x1F : 0xFF, static_cast<uint8_t>(v));
        }
        else if (op == "reg")
        {
            ss >> n >> std::hex >> v;
            h.Out(n << 5 | 0x1F, static_cast<uint8_t>(v));
        }
        else if (op == "rd")
        {
            ss >> n;
            printf("rd %u=%02X\n", n, h.In(n << 5 | 0x1F));
        }
        else if (op == "status")
        {
            const uint8_t system = h.In(0xFF), status = h.In(0x1F);
            printf("status=%02X intrq=%d drq=%d\n", status, system >> 7, system >> 6 & 1);
        }
        else if (op == "wait_intrq")
        {
            ss >> ms;
            const bool raised = h.WaitIntrq(ms);
            printf("intrq=%d t_us=%.0f\n", raised, us(h.t));
        }
        else if (op == "settle")
            h.t += 2800000;
        else if (op == "dump")
        {
            unsigned side = 0, sector = 0;
            ss >> n >> side >> sector;
            h.chip.Run(h.t);
            const uint8_t* p = h.drive.FindSector(h.drive.tracks[n * 2 + side], sector);
            if (!p)  // the bench's image keeps a sector that is no longer on the track
                p = &image[((n * sides + side) * 16 + sector - 1) * 256];
            printf("sector %u %u %u hash=%08X\n", n, side, sector, Fnv(std::vector<uint8_t>(p, p + 256)));
        }
        else if (op == "wait" || op == "slow")
        {
            ss >> ms;
            h.t += static_cast<Time>(ms * (op == "wait" ? 28 : 28000));
        }
        else if (op == "read")
        {
            ss >> ms;
            std::vector<uint8_t> bytes;
            const uint64_t begin = h.t, end = begin + static_cast<Time>(ms * 28000);
            uint64_t first = 0;
            uint8_t system = 0;
            while (h.t < end && !(system & 0x80))
            {
                if (wholeTrack)  // a host without latency: every byte the chip hands over
                {
                    h.t += 1;
                    system = h.System();
                    if (system & 0x80)
                        break;
                }
                else
                    system = h.In(0xFF);
                if (!(system & 0x40))
                    continue;
                if (bytes.empty())
                    first = h.t - begin;
                if (!wholeTrack)
                {
                    bytes.push_back(h.In(0x7F));
                    continue;
                }
                bytes.push_back(h.chip.Read(3, h.t + 2, h.t + 8));
                h.t += 12;
            }
            const uint8_t status = h.In(0x1F);
            if (wholeTrack)  // the phase before the first sync mark is arbitrary
            {
                const auto id = std::find(bytes.begin(), bytes.end(), 0xFE);
                if (id != bytes.end())
                    bytes.erase(bytes.begin(), id);
            }
            printf("read n=%zu hash=%08X first=", bytes.size(), Fnv(bytes));
            for (size_t i = 0; i < bytes.size() && i < 8; i++)
                printf("%02X", bytes[i]);
            printf(" status=%02X t_first_us=%.0f t_end_us=%.0f\n", status, us(h.commandAt + first), us(h.t));
        }
        else if (op == "write")
        {
            std::vector<uint8_t> bytes;
            ss >> a;
            if (a == "sector")
            {
                ss >> std::hex >> v;
                for (int i = 0; i < 256; i++)
                    bytes.push_back(static_cast<uint8_t>(v + i * 3));
            }
            else
            {
                int track, side;
                ss >> track >> side >> a >> std::hex >> v;
                if (track < 0)
                {
                    track = static_cast<int>(h.drive.cylinder);
                    side = 0;
                }
                bytes = FormatStream(track, side, a == "skew", static_cast<uint8_t>(v));
            }
            ss >> std::dec >> ms;
            const uint64_t end = h.t + static_cast<Time>(ms * 28000);
            size_t used = 0;
            while (h.t < end)
            {
                const uint8_t system = h.In(0xFF);
                if (system & 0x40)
                {
                    h.Out(0x7F, used < bytes.size() ? bytes[used] : 0x4E);
                    used++;
                }
                if (system & 0x80)
                    break;
            }
            const uint8_t status = h.In(0x1F);
            printf("write n=%zu status=%02X t_end_us=%.0f\n", used, status, us(h.t));
        }
        else if (op == "trace")
        {
            ss >> n;
            for (int last = -1; n;)  // the microprogram: the time a word begins and its address, repetitions left out
            {
                const Time next = h.chip.NextEvent();
                h.t = std::max(h.t, next);
                const uint64_t words = h.chip.s.words;
                h.chip.Run(h.t);
                if (h.chip.s.words == words)
                    continue;
                n--;
                if (h.chip.s.pc != last)
                    printf("%.2f %d\n", us(h.t), last = h.chip.s.pc);
            }
        }
        else
            printf("?? %s\n", op.c_str());
    }
    return 0;
}
