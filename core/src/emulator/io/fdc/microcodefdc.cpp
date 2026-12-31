#include "microcodefdc.h"

#include <cstddef>
#include <cstring>
#include <type_traits>

using namespace vg93;

namespace
{
constexpr uint8_t STATE_VERSION = 1;
static_assert(std::is_trivially_copyable_v<State>, "a copy of the bytes is a snapshot");
static_assert(std::is_trivially_copyable_v<Vg93Drive::State>, "a copy of the bytes is a snapshot");
}  // namespace

MicrocodeFdc::MicrocodeFdc(const std::array<FDD*, 4>& drives, Vg93Host& host) : _drive(drives, host), _chip(_drive)
{
    _drive.SetCommandRegister(&_chip.s.cmd);
    Reset(0);
}

void MicrocodeFdc::Reset(uint64_t tstates)
{
    Vg93Drive::State& lines = _drive.Lines();
    Vg93Drive::State fresh;
    fresh.readyFromHeadLoad = lines.readyFromHeadLoad;
    fresh.clockPolicy = lines.clockPolicy;
    fresh.rate500 = lines.rate500;
    fresh.clkPeriod = lines.clockPolicy == static_cast<uint8_t>(FdcClockPolicy::Latched) ? lines.clkPeriod : 28;
    lines = fresh;
    _drive.Refresh();
    _last = 1;  // an access looks at the moment before it
    _offset = 1 - static_cast<int64_t>(tstates * UNITS_PER_T);
    _chip.PowerOn();
}

/// The emulator's clock may be set back (a snapshot, a model switch): the chip's goes on from where it was
Time MicrocodeFdc::Now(uint64_t tstates)
{
    const int64_t time = static_cast<int64_t>(tstates * UNITS_PER_T) + _offset;
    if (time < static_cast<int64_t>(_last))
    {
        // A few units are the end of the access before; more is another time base
        if (static_cast<int64_t>(_last) - time > static_cast<int64_t>(8 * UNITS_PER_T))
            _offset += static_cast<int64_t>(_last) - time;
        return _last;
    }
    return static_cast<Time>(time);
}

void MicrocodeFdc::RunTo(uint64_t tstates)
{
    if (_drive.TrackReplaced())
        _drive.Refresh();
    _last = Now(tstates);
    _chip.Run(_last);
}

template <class Change>
void MicrocodeFdc::ChangePins(uint64_t tstates, Change change)
{
    _endless = false;
    RunTo(tstates);
    change();
    _drive.Refresh();
    _chip.PinsChanged(++_last);
    _chip.Run(_last);
}

void MicrocodeFdc::FinishWrite(uint64_t tstates)
{
    RunTo(tstates);
    for (int half = 0; half < 8 && WritePending(); half++)  // two words of FM at 1 MHz are 16 us
        Skip(28 * 4);
}

/// In steps of an MFM word, so the request is a few microseconds old at most. The limit counts from the last step
bool MicrocodeFdc::SkipUntilRequest(uint64_t tstates, Time limit)
{
    RunTo(tstates);
    const auto requests = [this] { return _chip.s.drqPin || _chip.s.intrqPin; };
    const auto head = [this] { return _drive.Selected() ? _drive.Selected()->getTrack() : 0; };
    auto position = head();  // not the track register: it turns in every comparison with an ID field
    for (Time skipped = 0; skipped < limit && !requests(); skipped += 28 * 4)
    {
        Skip(28 * 4);
        if (head() != position)
        {
            position = head();
            skipped = 0;
        }
    }
    return requests();
}

/// Two revolutions find everything that is on the track. A search that goes on, for a sector that is not there or without
/// a disk, takes its real time: a program that tries again and again would keep the host busy with nothing else
void MicrocodeFdc::SkipWait(uint64_t tstates)
{
    CheckMedia(tstates);
    RunTo(tstates);
    if (!Waiting())
        return;
    _endless = !SkipUntilRequest(tstates, 2 * Vg93Drive::REVOLUTION + 28 * 60'000);  // and the settling of the head
}

/// The write protect switch tells nobody, nor does who replaces a track of the image (a seek's undo log, an edit)
void MicrocodeFdc::CheckMedia(uint64_t tstates)
{
    if (_drive.TrackReplaced())
        _drive.Refresh();
    if (_drive.MediaChanged())
        MediaChanged(tstates);
}

void MicrocodeFdc::MediaChanged(uint64_t tstates)
{
    ChangePins(tstates, [] {});
}

uint8_t MicrocodeFdc::Read(unsigned reg, uint64_t tstates)
{
    CheckMedia(tstates);
    const Time begin = Now(tstates);
    _last = begin + 2 * UNITS_PER_T;
    return _chip.Read(reg & 3, begin, _last++);
}

void MicrocodeFdc::Write(unsigned reg, uint8_t value, uint64_t tstates)
{
    _endless = false;
    CheckMedia(tstates);
    const Time begin = Now(tstates);
    _last = begin + 2 * UNITS_PER_T;
    _chip.Write(reg & 3, value, begin, _last++);
}

uint8_t MicrocodeFdc::ReadSystem(uint64_t tstates)
{
    CheckMedia(tstates);
    RunTo(tstates);
    return static_cast<uint8_t>((_chip.s.intrqPin ? 0x80 : 0) | (_chip.s.drqPin ? 0x40 : 0));
}

void MicrocodeFdc::WriteSystem(uint8_t value, uint64_t tstates)
{
    ChangePins(tstates, [&] { _drive.Lines().system = value; });
}

void MicrocodeFdc::SetReadyFromHeadLoad(bool on, uint64_t tstates)
{
    ChangePins(tstates, [&] { _drive.Lines().readyFromHeadLoad = on; });
}

void MicrocodeFdc::SetClock(FdcClockPolicy policy, FdcClock clock, FdcDataRate rate, uint64_t tstates)
{
    // The new CLK is taken at the end of the word (Vg93Drive::ClkPeriod)
    ChangePins(tstates, [&] {
        Vg93Drive::State& lines = _drive.Lines();
        // The Sprinter's latch going to 720 KB does not end 2 MHz: a gate does (Vg93Drive::StepTurboUntilGate)
        const bool fast = policy == FdcClockPolicy::Latched && lines.clockPolicy == static_cast<uint8_t>(policy) &&
                          lines.clkPeriod == 14 && !_chip.s.rg && !lines.writing;
        lines.clockPolicy = static_cast<uint8_t>(policy);
        lines.clkPeriod = fast || clock == FdcClock::Clock2MHz ? 14 : 28;
        lines.rate500 = rate == FdcDataRate::Rate500Kbps;
    });
}

void MicrocodeFdc::SetIdle(uint8_t system, uint8_t track, uint8_t sector, uint8_t data, bool stepIn, uint64_t tstates)
{
    Reset(tstates);
    _drive.Lines().system = system;
    _drive.Refresh();
    _chip.PowerOn();
    State& s = _chip.s;
    if (!s.mr)
    {
        s.pc = 3;  // the wait between commands, the head unloaded
        s.enable = 0;
        s.cnt1 = 0;
        s.type1 = true;
        s.hld = false;
        s.intrq = s.intrqPin = false;
        s.resetSeen = false;
        s.noWrite = true;
        s.preGate = false;
        s.track = track;
        s.sector = sector;
        s.data = data;
        s.dirc = stepIn;
    }
}

size_t MicrocodeFdc::StateSize()
{
    return 1 + sizeof(Time) + sizeof(int64_t) + sizeof(State) + sizeof(Vg93Drive::State);
}

void MicrocodeFdc::DescribeFields(ttd::TTDStateFieldList& out, size_t base)
{
    constexpr uint8_t kCounter = ttd::kStateFieldCounter;
    const auto field = [&](const char* name, size_t offset, size_t size, uint8_t flags = 0) {
        ttd::AddStateField(out, "", static_cast<uint32_t>(base), name, static_cast<uint32_t>(offset), static_cast<uint32_t>(size), flags);
    };
    constexpr size_t chip = 1 + sizeof(Time) + sizeof(int64_t);
    constexpr size_t lines = chip + sizeof(State);
    field("time", 1, sizeof(Time), kCounter);
    field("time_offset", 1 + sizeof(Time), sizeof(int64_t), kCounter);
    static const char* const kClocks[] = {"word_end", "now", "word_begin", "half2_since", "settled_to",
                                          "read_end", "clk_base", "clk_since", "sampled_to", "reset_end"};
    static_assert(sizeof(kClocks) / sizeof(kClocks[0]) * sizeof(Time) == offsetof(State, window), "a name for every clock");
    for (size_t i = 0; i < sizeof(kClocks) / sizeof(kClocks[0]); i++)
        field((std::string("chip.") + kClocks[i]).c_str(), chip + i * sizeof(Time), sizeof(Time), kCounter);
    field("chip.window", chip + offsetof(State, window), sizeof(State::window), kCounter);
    field("chip.crc", chip + offsetof(State, crc), 2);
    field("microword", chip + offsetof(State, pc), 1);
    field("command", chip + offsetof(State, cmd), 1);
    field("track", chip + offsetof(State, track), 1);
    field("sector", chip + offsetof(State, sector), 1);
    field("data", chip + offsetof(State, data), 1);
    field("chip.shift", chip + offsetof(State, shift), 1);
    field("chip.latches", chip + offsetof(State, busIn), sizeof(State) - offsetof(State, busIn));
    field("beta128", lines, 1);
    field("lines", lines + 1, sizeof(Vg93Drive::State) - 1);
}

std::vector<ttd::TTDTimeField> MicrocodeFdc::TimeFields(size_t base)
{
    constexpr size_t chip = 1 + sizeof(Time) + sizeof(int64_t);
    std::vector<ttd::TTDTimeField> fields = {{static_cast<uint16_t>(base + 1), sizeof(Time)}};
    // The ones that move while the chip idles
    for (const size_t clock : {offsetof(State, wordEnd), offsetof(State, now), offsetof(State, wordBegin), offsetof(State, half2Since),
                               offsetof(State, settledTo), offsetof(State, sampledTo)})
        fields.push_back({static_cast<uint16_t>(base + chip + clock), sizeof(Time)});
    return fields;
}

void MicrocodeFdc::SaveState(uint8_t* dst) const
{
    const auto put = [&dst](const void* from, size_t size) {
        std::memcpy(dst, from, size);
        dst += size;
    };
    put(&STATE_VERSION, 1);
    put(&_last, sizeof(_last));
    put(&_offset, sizeof(_offset));
    put(&_chip.s, sizeof(State));
    put(&_drive.Lines(), sizeof(Vg93Drive::State));
}

bool MicrocodeFdc::LoadState(const uint8_t* src)
{
    if (!src || src[0] != STATE_VERSION)
        return false;
    src++;
    const auto get = [&src](void* to, size_t size) {
        std::memcpy(to, src, size);
        src += size;
    };
    get(&_last, sizeof(_last));
    get(&_offset, sizeof(_offset));
    get(&_chip.s, sizeof(State));
    get(&_drive.Lines(), sizeof(Vg93Drive::State));
    _drive.Refresh();
    return true;
}
