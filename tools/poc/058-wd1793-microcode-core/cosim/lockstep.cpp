/// @file lockstep.cpp
/// @brief The microcode core (vg93.h) against the RTL of the die, pin for pin and register for register (POC 058).
///
/// Both chips get the same pins on every cycle of a 28 MHz clock: the host's bus, the read clock and flux of a disk,
/// index, ready, track 0, write protect, write fault, HLT, /MR, /TEST, /DDEN and the CLK rate. After every cycle all the
/// registers, the pins and what a host read would return have to be equal. Host, disk and pins are random, by seed.
///
///   lockstep check FILE        repeat recorded runs; built with -DWITHOUT_RTL it needs neither the RTL nor verilator
///   lockstep SEED COUNT [MILLISECONDS] [PROFILE]     PROFILE: board (default), disk, pins, wild
///
/// board: HLT, READY, write protect and /MR change now and then; disk: they do not, and the host knows what is on the disk;
/// pins: also /WF, /TEST and the head; wild: also the density and CLK
///
/// A second copy of the chip under test runs as an emulator runs it: only when a port is accessed, a pin changes or a frame
/// ends, with the waits skipped. It has to come to the same state as the one that is run every cycle.
///
/// The first difference ends a seed and is printed with the last events. A summary line gives the microword coverage.

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../cpp/vg93.h"
#ifndef WITHOUT_RTL
#include "Vlockstep_top.h"
#include "verilated.h"
#endif

using namespace vg93;

namespace
{
using Bytes = std::vector<uint8_t>;

struct Random
{
    std::mt19937_64 engine;
    explicit Random(uint64_t seed) : engine(seed) {}
    unsigned Below(unsigned n) { return static_cast<unsigned>(engine() % n); }
    unsigned Between(unsigned a, unsigned b) { return a + Below(b - a + 1); }
    bool Chance(double p) { return static_cast<double>(engine() >> 11) / 9007199254740992.0 < p; }
    template <class T>
    T Of(std::initializer_list<T> list) { return *(list.begin() + Below(static_cast<unsigned>(list.size()))); }
};

uint16_t Crc(uint16_t crc, uint8_t byte)
{
    crc ^= static_cast<uint16_t>(byte << 8);
    for (int i = 0; i < 8; i++)
        crc = static_cast<uint16_t>(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1);
    return crc;
}

/// A track as channel bits, one per half period of RCLK
struct Surface
{
    Bytes cells;
    bool mfm = true;
    unsigned last = 0, sectors = 0;

    void Raw(uint16_t pattern)
    {
        for (int i = 15; i >= 0; i--)
            cells.push_back(pattern >> i & 1);
        last = pattern & 1;
    }
    void Byte(uint8_t value, uint8_t clock = 0xFF)
    {
        for (int i = 7; i >= 0; i--)
        {
            const unsigned bit = value >> i & 1;
            cells.push_back(mfm ? !(last | bit) : clock >> i & 1);
            cells.push_back(static_cast<uint8_t>(bit));
            last = bit;
        }
    }
    void Many(unsigned n, uint8_t value)
    {
        while (n--)
            Byte(value);
    }
    void Mark(Random& r, uint8_t mark)
    {
        Many(r.Chance(.7) ? (mfm ? 12 : 6) : r.Between(0, 5), 0);
        if (mfm)
            for (int i = 0; i < (r.Chance(.93) ? 3 : static_cast<int>(r.Below(3))); i++)
                Raw(r.Chance(.02) ? 0x6489 : 0x4489);
        Byte(mark, mfm ? 0xFF : 0xC7);
    }
    void Field(Random& r, uint8_t mark, const Bytes& bytes)
    {
        Mark(r, mark);
        uint16_t crc = 0xFFFF;
        if (mfm)
            crc = Crc(Crc(Crc(crc, 0xA1), 0xA1), 0xA1);
        crc = Crc(crc, mark);
        for (uint8_t b : bytes)
        {
            Byte(b);
            crc = Crc(crc, b);
        }
        if (r.Chance(.06))
            crc ^= static_cast<uint16_t>(1 << r.Below(16));
        Byte(static_cast<uint8_t>(crc >> 8));
        Byte(static_cast<uint8_t>(crc));
    }
    void Build(Random& r, unsigned track, bool density)
    {
        mfm = density;
        const uint8_t gap = mfm ? 0x4E : 0xFF;
        if (r.Chance(.08))  // noise, or nothing at all
        {
            const double p = r.Of({0.0, 0.1, 0.3, 0.5});
            for (unsigned i = 0, n = r.Between(3000, 12000); i < n; i++)
                cells.push_back(r.Chance(p));
            return;
        }
        Many(r.Between(4, 40), gap);
        if (r.Chance(.3))
        {
            Many(mfm ? 12 : 6, 0);
            if (mfm)
                for (int i = 0; i < 3; i++)
                    Raw(0x5224);
            Byte(0xFC, mfm ? 0xFF : 0xD7);
            Many(r.Between(4, 30), gap);
        }
        sectors = r.Between(1, 5);
        for (unsigned i = 0; i < sectors; i++)
        {
            const uint8_t size = static_cast<uint8_t>(r.Chance(.8) ? r.Below(2) : r.Below(256));
            const uint8_t cylinder = static_cast<uint8_t>(r.Chance(.85) ? track : r.Below(8));
            const uint8_t mark = static_cast<uint8_t>(r.Chance(.95) ? 0xFE : r.Between(0xF8, 0xFF));  // one draw a statement: the order of arguments is the compiler's
            Field(r, mark, {cylinder, static_cast<uint8_t>(r.Below(2)), static_cast<uint8_t>(i + 1), size});
            Many(r.Chance(.9) ? (mfm ? 22 : 11) : r.Between(1, 60), gap);
            if (r.Chance(.95))
            {
                Bytes data(size_t(128) << (size & 3));
                for (uint8_t& b : data)
                    b = static_cast<uint8_t>(r.engine());
                Field(r, static_cast<uint8_t>(r.Chance(.6) ? 0xFB : r.Between(0xF8, 0xFF)), data);
            }
            Many(r.Between(4, 40), gap);
        }
        if (r.Chance(.2))  // damage
            for (unsigned i = 0, n = r.Between(1, 30); i < n; i++)
                cells[r.Below(static_cast<unsigned>(cells.size()))] ^= 1;
    }
};

/// The pins both chips see. The chip under test asks for them by time; the time is always "now"
struct Pins
{
    bool clk = false, reset = true, hlt = true, ready = true, track0 = false, index = false, protect = false, fault = false;
    bool test = false, mfm = true, fast = false;
    Time cell = 56;                              ///< half a period of RCLK, nominal
    Time nextEdge = 56;
    /// A half period of RCLK and the pulse of /RAWREAD in it, which may last into the next one
    struct HalfPeriod { Time end, pulse, pulseEnd; bool flux; };
    HalfPeriod current{};
    Time protectSince = 0;
    std::deque<HalfPeriod> cells;                ///< the finished ones
    std::vector<bool> written;
    unsigned steps = 0, stepsIn = 0, gates = 0;
    bool gate = false;

    bool Reset() const { return reset; }
    bool HeadLoadTiming() const { return hlt; }
    bool Fm() const { return !mfm; }
    bool Test() const { return test; }
    bool WriteFault() const { return fault; }
    bool Ready(bool) const { return ready; }
    bool WriteProtected(Time t) const { return t >= protectSince ? protect : !protect; }
    bool Track0() const { return track0; }
    bool Index(Time) const { return index; }
    Time NextIndexChange(Time) const { return 0; }
    std::deque<HalfPeriod>::const_iterator After(Time t) const
    {
        if (cells.empty() || cells.back().end <= t)
            return cells.end();
        return std::upper_bound(cells.begin(), cells.end(), t, [](Time a, const HalfPeriod& c) { return a < c.end; });
    }
    Time NextEdge(Time t) const
    {
        const auto it = After(t);
        return it == cells.end() ? nextEdge : it->end;
    }
    bool Cell(Time edge) const
    {
        const auto it = After(edge - 1);
        return it != cells.end() && it->end == edge && it->flux;
    }
    bool Flux(Time a, Time b) const
    {
        const auto it = After(b);
        const auto low = [&](const HalfPeriod& c) { return c.flux && c.pulse <= b && c.pulseEnd >= a; };
        if (low(it == cells.end() ? current : *it))
            return true;
        return it != cells.begin() && low(*std::prev(it));
    }
    void Step(bool in, Time) { steps++, stepsIn += in; }
    void WriteBegin(Time) { gate = true, gates++; }
    void WriteCell(bool pulse) { written.push_back(pulse); }
    void WriteEnd() { gate = false; }
};

/// The same pins for the lazy chip. It looks at the past, so the pins keep still until it has run up to a change
struct LatePins
{
    Pins now;             ///< without the history of the disk
    const Pins* disk;
    std::deque<std::pair<Time, bool>> index;

    bool Reset() const { return now.Reset(); }
    bool HeadLoadTiming() const { return now.HeadLoadTiming(); }
    bool Fm() const { return now.Fm(); }
    bool Test() const { return now.Test(); }
    bool WriteFault() const { return now.WriteFault(); }
    bool Ready(bool hld) const { return now.Ready(hld); }
    bool WriteProtected(Time t) const { return now.WriteProtected(t); }
    bool Track0() const { return now.Track0(); }
    bool Index(Time t) const
    {
        bool level = false;
        for (const auto& change : index)
            if (change.first <= t)
                level = change.second;
        return level;
    }
    Time NextIndexChange(Time t) const
    {
        for (const auto& change : index)
            if (change.first > t)
                return change.first;
        return ~Time(0) / 2;
    }
    Time NextEdge(Time t) const { return disk->NextEdge(t); }
    bool Cell(Time edge) const { return disk->Cell(edge); }
    bool Flux(Time a, Time b) const { return disk->Flux(a, b); }
    void Step(bool in, Time t) { now.Step(in, t); }
    void WriteBegin(Time t) { now.WriteBegin(t); }
    void WriteCell(bool pulse) { now.WriteCell(pulse); }
    void WriteEnd() { now.WriteEnd(); }
};

bool seenWord[256];
uint64_t takenEdges[256][4];  ///< how a word was left: stay, next, skip, jump

class Bench
{
public:
    Bench(uint64_t seed, const Rom& rom, const std::string& profile)
        : r(seed), wild(profile == "wild"), anyPins(profile == "pins" || profile == "wild"), quietPins(profile == "disk"), chip(pins, rom), lazy(late, rom)
    {
        chip.skipQuietWords = false;
#ifndef WITHOUT_RTL
        top.reset(new Vlockstep_top(&context));
#endif
        pins.mfm = !r.Chance(.35);
        pins.cell = pins.mfm ? 56 : 112;
        pins.nextEdge = 4 + r.Between(1, static_cast<unsigned>(pins.cell));
        if (r.Chance(.5))  // the disk does not turn at the speed of the crystal
            drift = static_cast<int>(r.Below(static_cast<unsigned>(pins.cell) / 8)) - static_cast<int>(pins.cell) / 16;
        if (r.Chance(.4))
            jitter = r.Between(1, static_cast<unsigned>(pins.cell) / 8);
        pulseWidth = r.Between(1, 12);
        pulseAt = r.Between(3, static_cast<unsigned>(pins.cell) * 15 / 16 - pulseWidth - 3);
        pins.current = {pins.nextEdge, 0, 0, false};
        for (unsigned i = 0; i < TRACKS; i++)
            surface[i].Build(r, i, r.Chance(.95) ? pins.mfm : !pins.mfm);
        position = r.Below(static_cast<unsigned>(surface[0].cells.size()));
        pins.test = r.Chance(.6);
        head = r.Below(TRACKS);
        latency = r.Of({20u, 100u, 400u, 1000u});
        nextHost = 5000;
        resetUntil = 3000;
        indexLength = r.Between(20, 1500);
        nextPin = r.Between(10000, 2000000);
        if (r.Chance(.25))  // an index of its own: revolutions of 2 ms and up, so the head unloads within the run
            indexPeriod = r.Between(1000, 5000), indexLength = r.Between(20, 400);
        work = quietPins || r.Chance(anyPins ? .5 : .3);
        rude = r.Chance(.3);
        nervous = !quietPins && r.Chance(.3);
        if (quietPins)
        {
            latency = r.Of({20u, 100u, 300u});
            nextPin = ~Time(0);
        }
        pins.index = position < indexLength;
        chip.PowerOn();
        chip.continuousSampling = lazy.continuousSampling = wild;
        late.disk = &pins;
        CopyPins();
        late.index = {{0, pins.index}};
        lazy.PowerOn();
#ifndef WITHOUT_RTL
        top->wf_n = 1;
        top->eval();
#endif
    }

    uint64_t history = 14695981039346656037u;  ///< a hash of everything the chip has done

    bool Run(Time cycles)
    {
        for (now = 1; now <= cycles; now++)
        {
            Advance();
            Drive();
#ifdef WITHOUT_RTL
            Observe();
            if (lazyDiffers)
                return printf("  %.2f us: the lazy chip differs in %s\n", double(now) / 28, lazyDiffers), false;
#else
            top->sysclk = 1;
            top->eval();
            context.timeInc(1);
            Observe();
            if (now > 4 && !Compare())
                return false;
            top->sysclk = 0;
            top->wf_n = !pins.fault;  // the RTL takes this pin without an input register
            top->eval();
            context.timeInc(1);
#endif
            Model();
        }
        return true;
    }

private:
    static constexpr unsigned TRACKS = 8;
    Random r;
    bool wild, anyPins, quietPins;
    bool work = false;   ///< the host knows what is on the disk
    bool rude = false;   ///< and writes registers while the chip is busy
    bool nervous = false;  ///< the pins change often
#ifndef WITHOUT_RTL
    VerilatedContext context;
    std::unique_ptr<Vlockstep_top> top;
#endif
    Pins pins;
    Vg93<Pins> chip;
    LatePins late;
    Vg93<LatePins> lazy;
    const char* lazyDiffers = nullptr;
    Surface surface[TRACKS];
    Time now = 0, lastEdge = 0, nextHost = 0, resetUntil = 0, nextPin = 0;
    Time clkEdge = 28;  ///< the divider of the chip under test starts at 0
    int drift = 0;
    unsigned pulseAt = 20, pulseWidth = 4, jitter = 0;
    unsigned position = 0, head = 0, latency = 100, indexLength = 100, indexPeriod = 0, indexCell = 0;
    // the bus: an access from accessBegin to accessEnd
    bool access = false, accessWrite = false, wasDrqSeen = false, wasFast = false, wasReady = true;
    bool wordEnded = false;
    unsigned accessReg = 0;
    uint8_t accessValue = 0;
    Time accessBegin = 0, accessEnd = 0, pinsChanged = 0;
    std::vector<bool> written;
    /// What the chip shows. Taken from the model, which Compare() holds against the RTL, so that the bench without the RTL
    /// makes the same run of it
    struct Seen { uint8_t pc, cmd; bool drq, busy, gate; } seen{};
    bool rclk = false;
    unsigned handledSteps = 0, handledIn = 0, handledGates = 0, writeAt = 0;
    size_t onSurface = 0;
#ifndef WITHOUT_RTL
    bool wasStep = false, wasWindow = false;
    size_t compared = 0, comparedLate = 0;
    unsigned steps = 0, stepsIn = 0;
#endif
    Bytes stream;  ///< what the host sends to a write command
    size_t sent = 0;
    unsigned workStep = 0;
    Time workWait = 0;
    std::deque<std::string> events;

    void Note(std::initializer_list<uint64_t> values)
    {
        for (uint64_t v : values)
            history = (history ^ v) * 1099511628211u, history ^= history >> 29;
    }
    void Log(const char* format, ...)
    {
        char text[160];
        const int n = snprintf(text, sizeof(text), "%11.2f us pc %3u  ", double(now) / 28, seen.pc);
        va_list args;
        va_start(args, format);
        vsnprintf(text + n, sizeof(text) - n, format, args);
        va_end(args);
        events.push_back(text);
        if (events.size() > 25)
            events.pop_front();
    }

    /// The outside world up to this cycle
    void Advance()
    {
        // CLK
        if (now >= clkEdge)
        {
            pins.clk = !pins.clk;
            clkEdge = now + (pins.fast ? 7 : 14);
        }
        // the disk
        if (now == pins.nextEdge)
        {
            Bytes& cells = surface[head].cells;
            pins.cells.push_back(pins.current);
            if (pins.cells.size() > 12000)
                pins.cells.pop_front();
            lastEdge = now;
            pins.nextEdge = now + pins.cell + static_cast<Time>(drift) + (jitter ? r.Below(2 * jitter + 1) : 0) - jitter;
            if (anyPins && r.Chance(.00001))  // the data separator stops for a while
                pins.nextEdge += r.Between(100, 300000);
            position = static_cast<unsigned>((position + 1) % cells.size());
            pins.index = indexPeriod ? ++indexCell % indexPeriod < indexLength : position < indexLength;
            NewHalfPeriod(cells[position] && !seen.gate);
        }
        if (now == resetUntil)
        {
            pins.reset = false;
            Log("/MR high");
        }
        if (now == nextPin)
            ChangePins();
        pins.track0 = head == 0;
        Host();
    }

    void NewHalfPeriod(bool flux)
    {
        const unsigned length = static_cast<unsigned>(pins.nextEdge - now), width = pulseWidth;
        unsigned at = pulseAt;
        if (jitter)  // inside the half period, clear of both edges
            at = r.Between(2, length - width - 2);
        if (wild && r.Chance(.05))  // or anywhere, over the edge as well
            at = r.Below(length);
        pins.current = {pins.nextEdge, now + at, now + at + width - 1, flux};
    }

    void ChangePins()
    {
        nextPin = now + (nervous ? r.Between(20, 20000) : r.Of({r.Between(50, 5000), r.Between(5000, 500000), r.Between(500000, 5000000)}));
        pinsChanged = now;
        const unsigned kind = r.Below(anyPins ? (wild ? 9 : 7) : 4);
        switch (kind)
        {
            case 0: pins.hlt = !pins.hlt || r.Chance(.5); Log("HLT %d", pins.hlt); break;
            case 1: pins.ready = !pins.ready || r.Chance(.5); Log("READY %d", pins.ready); break;
            case 2: pins.protect = !pins.protect; pins.protectSince = now; Log("WPRT %d", pins.protect); break;
            case 3:
                pins.reset = true;
                if (nervous && r.Chance(.95))
                {
                    pins.reset = false;
                    break;
                }
                resetUntil = now + r.Of({r.Between(2, 300), r.Between(300, 60000)});
                Log("/MR low until %.2f", double(resetUntil) / 28);
                break;
            case 4: pins.fault = !pins.fault && r.Chance(.5); Log("WF %d", pins.fault); break;
            case 5: pins.test = !pins.test; Log("TEST %d", pins.test); break;
            case 6: head = r.Below(TRACKS); Log("head %u", head); break;
            case 7: pins.mfm = !pins.mfm; Log("MFM %d", pins.mfm); break;
            default: pins.fast = !pins.fast; Log("CLK %d MHz", pins.fast ? 2 : 1); break;
        }
    }

    void Begin(bool write, unsigned reg, uint8_t value = 0)
    {
        access = true;
        accessWrite = write;
        accessReg = reg;
        accessValue = value;
        accessBegin = now;
        accessEnd = now + (r.Chance(.93) ? r.Between(7, 40) : r.Between(1, 700));  // a Z80 at 14 MHz .. an access over some words
        if (reg != 3)
            Log(write ? "write %u = %02X" : "read %u", reg, value);
    }

    /// A host that knows the disk: the registers fit, then a command, and it waits for the end
    void Work()
    {
        static constexpr uint8_t COMMANDS[] = {0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xE0, 0xF0, 0x18, 0x08, 0x58, 0x78};
        switch (workStep++)
        {
            case 0: Begin(true, 1, static_cast<uint8_t>(r.Chance(.95) ? head : r.Below(8))); return;
            case 1: Begin(true, 2, static_cast<uint8_t>(surface[head].sectors && r.Chance(.93) ? r.Between(1, surface[head].sectors) : r.Below(8))); return;
            case 2: Begin(true, 3, static_cast<uint8_t>(r.Below(TRACKS))); workWait = now + 500; return;
            case 3: Begin(false, 0); return;
            default: break;
        }
        workStep = 0;
        if (r.Chance(.02))
        {
            workWait = now + r.Between(500000, 3000000);
            nextHost = now;
            return;
        }
        uint8_t command = COMMANDS[r.Below(sizeof(COMMANDS))];
        if (command >= 0x80)
            command |= r.Below(8) & r.Below(8);
        if ((command & 0xE0) == 0x80 || (command & 0xE0) == 0xA0)
            command |= r.Chance(.2) ? r.Below(16) : r.Below(2);
        else if (command < 0x80)
            command |= r.Below(8);
        if (r.Chance(.05))
            command = static_cast<uint8_t>(0xD0 | r.Below(16)), workWait = now + r.Between(1000, 400000);
        PrepareStream(command);
        Begin(true, 0, command);
        workWait = std::max(workWait, now + 600);
    }

    void PrepareStream(uint8_t command)
    {
        stream.clear();
        sent = 0;
        if (command >> 4 != 0xF)
        {
            for (int i = 0; i < 1100; i++)
                stream.push_back(static_cast<uint8_t>(r.Chance(.2) ? r.Between(0xF0, 0xFF) : r.engine()));
            return;
        }
        const auto many = [&](unsigned n, unsigned v) { stream.insert(stream.end(), n, static_cast<uint8_t>(v)); };
        for (unsigned i = 0; i < 6; i++)
        {
            many(r.Between(5, 20), 0x4E);
            if (r.Chance(.4))
                many(8, 0), many(pins.mfm ? 3 : 0, 0xF6), many(1, 0xFC), many(10, r.Of({0x4E, 0xFF, 0x00}));
            many(12, 0), many(pins.mfm ? 3 : 0, 0xF5), many(1, 0xFE);
            many(1, head), many(1, 0), many(1, i + 1), many(1, 0), many(1, 0xF7);
            many(22, r.Of({0x4E, 0xFF, 0x6D})), many(12, 0), many(pins.mfm ? 3 : 0, 0xF5), many(1, r.Between(0xF8, 0xFB)), many(128, r.Below(256)), many(1, 0xF7);
            if (r.Chance(.2))
                for (int k = 0; k < 20; k++)
                    many(1, r.Between(0xF5, 0xFF));
        }
    }

    void Host()
    {
        if (access)
        {
            if (now == accessEnd)
                access = false, nextHost = now + (work && accessWrite && accessReg != 3 ? r.Between(260, 500) : r.Between(8, 60));
            return;
        }
        if (now < nextHost)
            return;
        if (seen.drq && !wasDrqSeen)
        {
            wasDrqSeen = true;
            nextHost = now + (r.Chance(.97) ? r.Between(1, latency) : r.Between(1, 6000));
            return;
        }
        if (seen.drq)
        {
            wasDrqSeen = false;
            if ((seen.cmd & 0xE0) == 0xA0 || seen.cmd >> 4 == 0xF)
                Begin(true, 3, sent < stream.size() ? stream[sent++] : 0x4E);
            else
                Begin(false, 3);
            return;
        }
        const bool busy = seen.busy;
        if (busy && rude && r.Chance(.02))
        {
            const unsigned reg = r.Between(1, 3);
            Begin(true, reg, static_cast<uint8_t>(r.Below(256)));
            return;
        }
        if (work && !r.Chance(.0005))
        {
            if (busy || now < workWait)
                nextHost = now + r.Between(20, 600);
            else
                Work();
            return;
        }
        if (!busy || r.Chance(wild ? .02 : .003))
        {
            if (r.Chance(.35))  // the registers, mostly to something on the disk
            {
                const unsigned reg = r.Between(1, 3);
                Begin(true, reg, static_cast<uint8_t>(r.Chance(.85) ? (reg == 1 && r.Chance(.6) ? head : r.Below(7)) : r.Below(256)));
                return;
            }
            uint8_t command = static_cast<uint8_t>(r.Below(256));
            if (r.Chance(.5))
            {
                command = static_cast<uint8_t>(r.Of({0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xE0, 0xF0, 0x10, 0x00, 0x20}));
                command |= r.Below(16);
            }
            if (r.Chance(.5))
                command &= command < 0x80 ? 0xFC : 0xFB;
            if (r.Chance(.12))
                command = static_cast<uint8_t>(0xD0 | r.Below(16));
            PrepareStream(command);
            Begin(true, 0, command);
            nextHost = now;
            return;
        }
        if (r.Chance(.3))
            Begin(false, r.Below(r.Chance(.1) ? 4 : 3));
        else
            nextHost = now + r.Of({r.Between(1, 300), r.Between(300, 30000), r.Between(30000, 600000)});
    }

    void Drive()
    {
        if (now == lastEdge)
            rclk = !rclk;
#ifndef WITHOUT_RTL
        const bool pulse = pins.Flux(now, now);
        top->clk = pins.clk;
        top->mr_n = !pins.reset;
        top->cs_n = !access;
        top->re_n = !(access && !accessWrite);
        top->we_n = !(access && accessWrite);
        top->a = accessReg & 3;
        top->dal_in = access && accessWrite ? accessValue : static_cast<uint8_t>(now * 37);
        top->rclk = rclk;
        top->rawread_n = !pulse;
        top->ready = pins.ready;
        top->tr00_n = !pins.track0;
        top->ip_n = !pins.index;
        top->wprt_n = !pins.protect;
        top->hlt = pins.hlt;
        top->test_n = !pins.test;
        top->dden_n = !pins.mfm;
#endif
    }

    /// What the RTL does to the disk
    void Observe()
    {
        if (pins.steps != handledSteps)
        {
            const bool in = pins.stepsIn != handledIn;
            handledSteps = pins.steps, handledIn = pins.stepsIn;
            if (!anyPins || r.Chance(.98))
                head = in ? (head < TRACKS - 1 ? head + 1 : head) : (head ? head - 1 : 0);
        }
        Bytes& cells = surface[head].cells;
        if (pins.gates != handledGates)
            handledGates = pins.gates, writeAt = position;
        for (; onSurface < pins.written.size(); onSurface++)
            cells[writeAt++ % cells.size()] = pins.written[onSurface];
#ifndef WITHOUT_RTL
        if (top->step && !wasStep)
            steps++, stepsIn += top->dirc;
        wasStep = top->step;
        const bool window = top->write_window && top->wg;
        if (window && !wasWindow)
            written.push_back(false);
        if (window && top->wd)
            written.back() = true;
        wasWindow = window;
#endif
    }

    void CopyPins()
    {
        Pins& p = late.now;
        p.reset = pins.reset, p.hlt = pins.hlt, p.ready = pins.ready, p.track0 = pins.track0, p.protect = pins.protect, p.fault = pins.fault;
        p.protectSince = pins.protectSince, p.test = pins.test, p.mfm = pins.mfm;
    }
    void Lazy()
    {
        if (late.index.back().second != pins.index)
            late.index.emplace_back(now, pins.index);
        while (late.index.size() > 2 && late.index[1].first + 2000 < lazy.s.now)
            late.index.pop_front();
        const Pins& p = late.now;
        const bool begin = access && now == accessBegin, end = !access && now == accessEnd, clock = pins.fast != wasFast;
        const bool pinsDiffer = p.reset != pins.reset || p.hlt != pins.hlt || p.ready != pins.ready || p.track0 != pins.track0 ||
                                p.protect != pins.protect || p.fault != pins.fault || p.test != pins.test || p.mfm != pins.mfm;
        if (!begin && !end && !pinsDiffer && !clock && now % 560000)
            return;
        if (pinsDiffer)
        {
            lazy.Run(now - 1);
            CopyPins();
            lazy.PinsChanged(now);
        }
        if (begin)
            lazy.BeginAccess(accessReg, accessWrite, accessValue, now);
        else if (end)
            lazy.EndAccess(now);
        lazy.Run(now);
    }
    void CompareLazy()
    {
        if (lazy.s.now != chip.s.now && !lazy.s.steady)
            return;
        const State &a = chip.s, &b = lazy.s;
#define EQUAL(field)     \
    if (!lazyDiffers && a.field != b.field) \
    lazyDiffers = #field
        EQUAL(pc); EQUAL(cmd); EQUAL(track); EQUAL(sector); EQUAL(data); EQUAL(shift); EQUAL(crc); EQUAL(rdData); EQUAL(cmpEnable); EQUAL(busIn); EQUAL(capture); EQUAL(enable);
        EQUAL(cnt1); EQUAL(cnt2); EQUAL(bitCount); EQUAL(idBits); EQUAL(stepCount); EQUAL(stepSkip); EQUAL(steady); EQUAL(half2);
        EQUAL(wordEnd); EQUAL(mfm); EQUAL(readRequest); EQUAL(clockCell); EQUAL(anyMark); EQUAL(incRun); EQUAL(incCarry); EQUAL(cmpDiffer);
        EQUAL(cmpGreater); EQUAL(type1); EQUAL(busy); EQUAL(crcError); EQUAL(rnf); EQUAL(writeFault); EQUAL(writeProtect); EQUAL(lost);
        EQUAL(writeReady); EQUAL(readPending); EQUAL(drq); EQUAL(pendLatch); EQUAL(drqPin); EQUAL(intrq); EQUAL(intrqPin); EQUAL(ready);
        EQUAL(tr00); EQUAL(hlt); EQUAL(hld); EQUAL(dirc); EQUAL(ip); EQUAL(ipSample); EQUAL(ipLast); EQUAL(mr); EQUAL(fault); EQUAL(tg43Off);
        EQUAL(rg); EQUAL(vfoe); EQUAL(gate); EQUAL(clockPipe); EQUAL(dataPipe); EQUAL(mfmEarly); EQUAL(mfmLate); EQUAL(fmEarly); EQUAL(fmLate);
#undef EQUAL
        if (pins.steps != late.now.steps || pins.stepsIn != late.now.stepsIn)
            lazyDiffers = "steps";
        if (pins.written.size() != late.now.written.size())
            lazyDiffers = "number of written cells";
    }

    /// The chip under test takes this cycle: an event at this time sees the pins as they are now
    void Model()
    {
        seen = {chip.s.pc, chip.s.cmd, chip.s.drqPin, chip.s.busy, chip.s.gate};
        Lazy();
        const uint8_t pc = chip.s.pc;
        const uint64_t words = chip.s.words;
        if (pinsChanged == now || now == resetUntil || pins.ready != wasReady)
            chip.PinsChanged(now);
        if (access && now == accessBegin)
            chip.BeginAccess(accessReg, accessWrite, accessValue, now);
        else if (!access && now == accessEnd)
            chip.EndAccess(now);
        chip.Run(now);
        wordEnded = chip.s.words != words;
        if ((access && now == accessBegin) || (!access && now == accessEnd))
            CompareLazy();
        if (pins.fast != wasFast)
        {
            wasFast = pins.fast;
            const Time half = wasFast ? 7 : 14;
            chip.ClockChanged(now, pins.clk ? clkEdge + half : clkEdge, static_cast<unsigned>(2 * half));
            lazy.ClockChanged(now, pins.clk ? clkEdge + half : clkEdge, static_cast<unsigned>(2 * half));
        }
        wasReady = pins.ready;
        const State& s = chip.s;
        if (wordEnded)
            Note({now, s.pc, s.cmd, s.track, s.sector, s.data, s.shift, s.crc, s.cnt1, s.cnt2, s.busIn, s.stepCount, s.bitCount, s.idBits,
                  s.capture, s.enable, s.drqPin, s.intrqPin, s.hld, s.dirc, s.gate, s.tg43Off, s.rg, s.vfoe, pins.steps, pins.written.size(), s.fmEarly, s.fmLate, s.clockCell, s.lost, s.writeReady, s.readPending, s.incRun,
                  s.incCarry, s.cmpEnable, s.cmpDiffer, s.cmpGreater, s.stepSkip, s.ready, s.tr00, s.hlt, s.ip, s.ipSample, s.ipLast, s.mr, s.mfm,
                  s.fault, s.rdData, s.anyMark, s.mfmClockDrop, s.clockPipe, s.dataPipe, s.secondCell, s.preGate, s.noWrite, s.type1});
        if (now % 28 == 13)  // what a host and the drive would see, four times a word and more
            Note({chip.Peek(0, now), chip.Peek(1, now), chip.Peek(2, now), chip.Peek(3, now), chip.HeadLoad(now), chip.Tg43(now),
                  chip.ReadGate(now), chip.Vfoe(now), chip.Early(), chip.Late(), s.drqPin, s.intrqPin});
        if (access && now + 1 == accessEnd)
            Note({now, chip.Peek(accessReg, now), s.drqPin, s.intrqPin});
        if (chip.s.words != words)
        {
            seenWord[pc] = true;
            const int d = chip.s.pc - pc;
            takenEdges[pc][d == 0 ? 0 : d == 1 ? 1 : d == 2 ? 2 : 3]++;
        }
    }

#ifndef WITHOUT_RTL
    bool Fail(const char* what, unsigned rtl, unsigned model)
    {
        if (getenv("CELLS"))
        {
            for (const Surface& each : surface)
                printf("\n  surface %s of %zu cells, %zu ones", each.mfm ? "MFM" : "FM", each.cells.size(), size_t(std::count(each.cells.begin(), each.cells.end(), 1)));
            printf("\n  head %u, chip %s", head, pins.mfm ? "MFM" : "FM");
            printf("\n  steady %d half2 %d now %llu word end %llu request %d cells %d %d since reset %d clock since %llu base %llu period %d", chip.s.steady, chip.s.half2, (unsigned long long)chip.s.now, (unsigned long long)chip.s.wordEnd,
                   chip.s.readRequest, chip.s.readCell1, chip.s.readCell2, chip.s.rclkSinceReset, (unsigned long long)chip.s.clkSince, (unsigned long long)chip.s.clkBase, chip.s.clkPeriod);
            printf("\n  %zu cells of a surface of %zu, last edge %llu", pins.cells.size(), surface[head].cells.size(), (unsigned long long)lastEdge);
            printf("\n  pulse at %u of %u, next edge %llu, sampled to %llu, latch %d\n", pulseAt, unsigned(pins.cell), (unsigned long long)pins.nextEdge,
                   (unsigned long long)chip.s.sampledTo, chip.s.latch);
        }
        for (const std::string& e : events)
            printf("  %s\n", e.c_str());
        printf("  %11.2f us (cycle %llu) %s: RTL %X, model %X; pc RTL %u model %u, cmd %02X, read mode %d, second half %d\n", double(now) / 28,
               (unsigned long long)now, what, rtl, model, top->pc, chip.s.pc, top->cmd, top->read_mode, top->second_half);
        return false;
    }

    bool Compare()
    {
        const State& s = chip.s;
        const auto& t = *top;
#define SAME(name, rtl, model)                                                        \
    if (static_cast<unsigned>(rtl) != static_cast<unsigned>(model))                   \
        return Fail(name, static_cast<unsigned>(rtl), static_cast<unsigned>(model))
        SAME("pc", t.pc, s.pc);
        if (!(t.second_half && s.mr))
            SAME("command", t.cmd, s.cmd);
        SAME("track", t.track, s.track);
        SAME("sector", t.sector, s.sector);
        SAME("data", t.data, s.data);
        SAME("shift", t.shift, s.shift);
        SAME("cnt1", t.cnt1, s.cnt1);
        SAME("cnt2", t.cnt2, s.cnt2);
        SAME("bus in", t.bus_in, s.busIn);
        SAME("capture", t.capture, s.capture);
        SAME("enable", t.enable, s.enable);
        SAME("bit count", t.bit_count, s.bitCount);
        SAME("id bits", t.id_bits, s.idBits);
        SAME("crc", t.crc, s.crc);
        SAME("step count", t.step_count, s.stepCount);
        SAME("flags", t.flags, (s.busy ? 1 : 0) | (s.crcError ? 2 : 0) | (s.rnf ? 4 : 0) | (s.writeFault ? 8 : 0) | (s.writeProtect ? 16 : 0));
        const uint32_t b = t.bits;
#define BIT(name, n, model) SAME(name, b >> (n) & 1, model)
        BIT("/MR", 0, s.mr);
        BIT("MFM", 1, s.mfm);
        BIT("DIRC", 2, s.dirc);
        BIT("read pending", 3, s.readPending);
        BIT("write ready", 4, s.writeReady);
        BIT("lost", 5, s.lost);
        BIT("compare enable", 6, s.cmpEnable);
        BIT("compare greater", 7, s.cmpGreater);
        BIT("compare differ", 8, s.cmpDiffer);
        BIT("increment carry", 9, s.incCarry);
        BIT("type I", 10, s.type1);
        BIT("ready", 11, s.ready);
        BIT("track 0", 12, s.tr00);
        BIT("index", 13, s.ip);
        BIT("index sample", 14, s.ipSample);
        BIT("index last", 15, s.ipLast);
        BIT("HLT", 16, s.hlt);
        BIT("HLD", 17, s.hld);
        BIT("step skip", 18, s.stepSkip);
        BIT("read data", 19, s.rdData);
        BIT("no mark", 20, !s.anyMark);
                BIT("MFM clock drop", 23, s.mfmClockDrop);
        BIT("no write", 24, s.noWrite);
        BIT("gate next", 25, s.preGate);
        BIT("increment run", 27, s.incRun);
        BIT("write fault", 31, s.fault);
        if (t.read_mode)
        {
            BIT("preamble", 21, s.preamble);
            BIT("clock cell", 22, s.clockCell);
            SAME("window", t.window, s.window);
        }
        if (!s.steady && s.sampledTo == now - 1 && lastEdge != now)
            SAME("flux latches", t.latches, s.latch);
        if (lazyDiffers && getenv("CELLS"))
            printf("  now %llu; exact / lazy: crc %04X %04X words %llu %llu, now %llu %llu, word end %llu %llu, steady %d %d, data pipe %X %X, clock pipe %X %X, cells %zu %zu, gate %d %d, mfm %d %d\n", (unsigned long long)now, chip.s.crc, lazy.s.crc,
                   (unsigned long long)chip.s.words, (unsigned long long)lazy.s.words, (unsigned long long)chip.s.now, (unsigned long long)lazy.s.now, (unsigned long long)chip.s.wordEnd,
                   (unsigned long long)lazy.s.wordEnd, chip.s.steady, lazy.s.steady, chip.s.dataPipe, lazy.s.dataPipe, chip.s.clockPipe, lazy.s.clockPipe, pins.written.size(),
                   late.now.written.size(), chip.s.gate, lazy.s.gate, chip.s.mfm, lazy.s.mfm);
        if (lazyDiffers)
            return Fail((std::string("lazy ") + lazyDiffers).c_str(), 0, 0);
        SAME("MFM precompensation", t.precompensation >> 4, (s.mfmEarly ? 2 : 0) | (s.mfmLate ? 1 : 0));
        if (wordEnded)  // half a word may be waiting for its end in the model
        {
            SAME("FM precompensation", t.precompensation & 15, s.fmEarly << 2 | s.fmLate);
            BIT("second cell", 26, s.secondCell);
        }
        SAME("WG", t.wg, s.gate);
        SAME("DRQ", t.drq, s.drqPin);
        if (now != accessBegin && now != accessEnd && !t.rclk_word)  // no register up to the pin: the RTL is a cycle ahead
            SAME("INTRQ", t.intrq, s.intrqPin);
        SAME("steps", steps, pins.steps);
        SAME("steps in", stepsIn, pins.stepsIn);
        if (now > pinsChanged + 3 && now > resetUntil + 3 && !t.rclk_word)
        {
            SAME("HLD", t.hld, chip.HeadLoad(now - 1));
            SAME("TG43", t.tg43, chip.Tg43(now - 1));
            SAME("RG", t.rg, chip.ReadGate(now - 1));
            SAME("/VFOE", t.vfoe, chip.Vfoe(now - 1));
            // what a host would read: the time of the last cycle, whose events both have done
            SAME("status read", t.status_seen, chip.Peek(0, now - 1));
            SAME("track read", t.track_seen, chip.Peek(1, now - 1));
            SAME("sector read", t.sector_seen, chip.Peek(2, now - 1));
            SAME("data read", t.data_seen, chip.Peek(3, now - 1));
        }
        // the lazy one writes the same cells
        for (; comparedLate < pins.written.size() && comparedLate < late.now.written.size(); comparedLate++)
            SAME("lazy written cell", pins.written[comparedLate], late.now.written[comparedLate]);
        for (; compared < written.size() && compared < pins.written.size() && (compared + 1 < written.size() || !wasWindow); compared++)
            SAME("written cell", written[compared], pins.written[compared]);
#undef BIT
#undef SAME
        return true;
    }
#endif
};
}  // namespace

/// Runs of a file made with the RTL ("run SEED PROFILE MILLISECONDS HASH") have to give the same history again
static int Check(const char* path, const Rom& rom)
{
    FILE* f = fopen(path, "r");
    unsigned long long seed, hash;
    char profile[16];
    double ms;
    int runs = 0, bad = 0;
    while (f && fscanf(f, " run %llu %15s %lf %llx", &seed, profile, &ms, &hash) == 4)
    {
        Bench bench(seed, rom, profile);
        const bool equal = bench.Run(static_cast<Time>(ms * 28000)) && bench.history == hash;
        runs++;
        if (!equal)
            bad++, printf("run %llu %s: DIFFERENT\n", seed, profile);
        if (bad && getenv("FIRST"))
            break;
    }
    if (f)
        fclose(f);
    printf("%d of %d recorded runs repeated\n", runs - bad, runs);
    return bad || !runs;
}

int main(int argc, char** argv)
{
    static Rom rom;
    const bool loaded = rom.Load(getenv("VG93_ROM"));
    if (loaded && argc == 3 && !strcmp(argv[1], "check"))
        return Check(argv[2], rom);
    if (argc < 3 || !loaded)
    {
        fprintf(stderr, "usage: VG93_ROM=vg93-microcode-rom.hex lockstep SEED COUNT [MILLISECONDS] [board|disk|pins|wild]\n       lockstep check FILE\n");
        return 2;
    }
    const uint64_t first = strtoull(argv[1], nullptr, 0), count = strtoull(argv[2], nullptr, 0);
    const double ms = argc > 3 ? atof(argv[3]) : 500;
    const std::string profile = argc > 4 ? argv[4] : "board";
    unsigned bad = 0;
    for (uint64_t seed = first; seed < first + count; seed++)
    {
        Bench bench(seed, rom, profile);
        if (bench.Run(static_cast<Time>(ms * 28000)))
            printf("run %llu %s %g %016llx\n", (unsigned long long)seed, profile.c_str(), ms, (unsigned long long)bench.history);
        else
        {
            bad++;
            printf("seed %llu %s: DIFFERENT\n", (unsigned long long)seed, profile.c_str());
        }
    }
    printf("equal %llu of %llu\nwords", (unsigned long long)(count - bad), (unsigned long long)count);
    for (int i = 0; i < 256; i++)
        if (seenWord[i])
            printf(" %d:%llu/%llu/%llu/%llu", i, (unsigned long long)takenEdges[i][0], (unsigned long long)takenEdges[i][1], (unsigned long long)takenEdges[i][2],
                   (unsigned long long)takenEdges[i][3]);
    printf("\n");
    return bad != 0;
}
