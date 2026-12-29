/// Host time of the microcode interpreter alone, per emulated second (POC 058). VG93_ROM names the microcode.

#include <chrono>
#include <cstdlib>
#include <functional>

#include "drive.h"

using namespace vg93;

constexpr Time US = 28, MS = 1000 * US, SECOND = 1000 * MS;

struct Machine
{
    BetaDrive drive;
    Vg93<BetaDrive> chip;
    Time t = 0;
    unsigned long bytes = 0;

    Machine(const Rom& rom, bool skip) : chip(drive, rom)
    {
        chip.skipQuietWords = skip;
        std::vector<uint8_t> image(80 * 2 * 4096, 0x5A);
        drive.Mount(image, 80, 2);
        System(0x3C);
        t += MS;
        chip.Write(0, 0x08, t, t + 24);  // RESTORE with the head loaded
        t += 20 * MS;
    }
    void System(uint8_t v)
    {
        chip.Run(t);
        drive.WriteSystem(v, ++t);
        chip.PinsChanged(t);
    }
    void Out(unsigned reg, uint8_t v)
    {
        chip.Write(reg, v, t, t + 24);
        t += 88;
    }
    /// The loop of a TR-DOS transfer: port #FF every 11 T until DRQ or INTRQ
    void Transfer(bool write)
    {
        for (;;)
        {
            t += 88;
            chip.Run(t);
            if (chip.s.drqPin)
            {
                t += 88;
                if (write)
                    chip.Write(3, 0xA5, t, t + 24);
                else
                    chip.Read(3, t, t + 24);
                bytes++;
            }
            else if (chip.s.intrqPin)
                break;
        }
        chip.Read(0, t, t + 24);
        t += 88;
    }
    /// Nobody looks at the chip: it runs once a frame
    void Frames(Time end)
    {
        for (; t < end; t += 20 * MS)
            chip.Run(t);
    }
};

int main()
{
    static Rom rom;
    if (!rom.Load(getenv("VG93_ROM")))
        return 2;
    struct Workload { const char* name; std::function<void(Machine&, Time)> run; };
    const Workload workloads[] = {
        {"idle", [](Machine& m, Time end) { m.Frames(end); }},
        {"held in reset", [](Machine& m, Time end) { m.System(0); m.Frames(end); }},
        {"seek 0..79", [](Machine& m, Time end) {
             for (uint8_t to = 79; m.t < end; to ^= 79)
             {
                 m.Out(3, to);
                 m.Out(0, 0x18);
                 for (; !m.chip.Intrq(m.t); m.t += 88) {}
             }
         }},
        {"sector missing", [](Machine& m, Time end) { while (m.t < end) { m.Out(2, 77); m.Out(0, 0x80); m.Transfer(false); } }},
        {"read sectors", [](Machine& m, Time end) { for (int s = 0; m.t < end; s++) { m.Out(2, s % 16 + 1); m.Out(0, 0x80); m.Transfer(false); } }},
        {"write sectors", [](Machine& m, Time end) { for (int s = 0; m.t < end; s++) { m.Out(2, s % 16 + 1); m.Out(0, 0xA0); m.Transfer(true); } }},
        {"read track", [](Machine& m, Time end) { while (m.t < end) { m.Out(0, 0xE0); m.Transfer(false); } }},
        {"endless search", [](Machine& m, Time end) { m.Out(2, 77); m.Out(0, 0x80); m.t += MS; m.System(0x34); m.Frames(end); }},
    };
    printf("%-16s%14s%14s%12s%12s%16s\n", "workload", "us/em.second", "no skipping", "words/s", "ns/word", "% of real time");
    for (const Workload& w : workloads)
    {
        double us[2] = {1e9, 1e9}, words = 0;
        const int seconds = 10;
        for (int round = 0; round < 5; round++)
            for (int skip = 0; skip < 2; skip++)
            {
                Machine m(rom, skip);
                const Time begin = m.t;
                const uint64_t before = m.chip.s.words;
                const auto start = std::chrono::steady_clock::now();
                w.run(m, begin + seconds * SECOND);
                const double took = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
                const double emulated = double(m.t - begin) / double(SECOND);
                us[skip] = std::min(us[skip], took / emulated);
                if (skip)
                    words = double(m.chip.s.words - before) / emulated;
            }
        printf("%-16s%14.1f%14.1f%12.0f%12.1f%16.3f\n", w.name, us[1], us[0], words, words ? us[1] * 1000 / words : 0, us[1] / 1e4);
    }
    printf("state %zu bytes\n", sizeof(State));
}
