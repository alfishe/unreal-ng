// eve-emu - memory commands, INFLATE, APPEND, MEMCRC (spec §7.5).
//
// Every command here keeps its whole progress in the coprocessor record (and, for
// INFLATE, the decoder state or its consumed input in the INFLIGHT region), so a restore
// continues it from the exact point reached (arch §7.3).
#include "eve-copro.h"
#include "eve-render.h"

namespace EveLib
{

namespace
{

// CRC-32 of zlib / IEEE 802.3 (reflected polynomial). The exact variant of CMD_MEMCRC is
// TO VERIFY (spec V16).
constexpr uint32_t kCrcPolynomial = 0xEDB88320;
constexpr uint32_t kCrcInitial = 0xFFFFFFFF;
constexpr uint32_t kByteValues = 256;
constexpr uint32_t kMemwriteHeaderWords = 3; // the command word, address and size
constexpr uint32_t kBitsPerByte = 8;

struct CrcTable
{
    uint32_t entry[kByteValues];
};

constexpr CrcTable BuildCrcTable()
{
    CrcTable t{};
    for (uint32_t i = 0; i < kByteValues; ++i)
    {
        uint32_t c = i;
        for (uint32_t bit = 0; bit < kBitsPerByte; ++bit)
            c = (c & 1) ? (c >> 1) ^ kCrcPolynomial : c >> 1;
        t.entry[i] = c;
    }
    return t;
}

constexpr CrcTable kCrcTable = BuildCrcTable();

uint32_t Remaining(const CoproState& c)
{
    return c.total - c.done;
}

uint32_t Peek32(const EveChip& chip, uint32_t address)
{
    uint32_t value = 0;
    for (uint32_t i = 0; i < kRingWordBytes; ++i)
        value |= static_cast<uint32_t>(BusPeek(chip, address + i)) << (kBitsPerByte * i);
    return value;
}

// --- INFLATE ----------------------------------------------------------------------------

bool PlainDecoder(const EveChip& chip)
{
    return chip.inflate->stateIsPlain != 0;
}

void MarkDecoderStateDirty(EveChip& chip)
{
    if (PlainDecoder(chip))
        chip.regions[RegionInflight].MarkDirtyRange(0, static_cast<uint32_t>(chip.inflate->stateSize));
}

bool InflateBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    const size_t stateSize = chip.inflate->stateSize;
    if (PlainDecoder(chip) && stateSize > chip.regions[RegionInflight].size)
    {
        CoproFaultNow(chip, CoproFault::InflightOverflow);
        return false;
    }
    chip.inflate->Begin(InflateState(chip), chip.inflate->user);
    MarkDecoderStateDirty(chip);
    c.inflightUsed = PlainDecoder(chip) ? static_cast<uint32_t>(stateSize) : 0;
    c.inputBytes = 0;
    c.decoderDone = 0;
    chip.inflateClocks->Begin(c.params[0]);
    chip.inflateClocksValid = chip.firmwareTiming;
    return false;
}

// Keep the consumed input of a decoder whose state cannot be saved (arch §7.3).
bool RecordInput(EveChip& chip, const uint8_t* data, uint32_t size)
{
    if (PlainDecoder(chip) || size == 0)
        return true;
    CoproState& c = chip.state.copro;
    Region& inflight = chip.regions[RegionInflight];
    if (c.inputBytes + size > inflight.size)
    {
        CoproFaultNow(chip, CoproFault::InflightOverflow);
        return false;
    }
    std::memcpy(inflight.base + c.inputBytes, data, size);
    inflight.MarkDirtyRange(c.inputBytes, size);
    c.inputBytes += size;
    c.inflightUsed = c.inputBytes;
    return true;
}

struct InflateResult
{
    EveDecodeStatus status;
    uint32_t inUsed;
    uint32_t outWritten;
};

// One decoder call over at most inputLimit ring bytes, output into the work buffer.
InflateResult InflateRun(EveChip& chip, void* state, uint32_t inputLimit)
{
    const uint32_t input = RingDataCopy(chip, chip.inputBuffer.get(), inputLimit);
    size_t inUsed = 0;
    size_t outWritten = 0;
    const EveDecodeStatus status = chip.inflate->Run(state, chip.inflate->user, chip.inputBuffer.get(), input,
                                                     &inUsed, chip.workBuffer.get(), kWorkBufferSize, &outWritten);
    return InflateResult{status, static_cast<uint32_t>(inUsed), static_cast<uint32_t>(outWritten)};
}

// Firmware timing: the firmware fetches the stream a word at a time and publishes each fetch;
// a step is one word.
constexpr uint32_t kInflateDataWait = 3; // NoteParameterWait: the command, its destination, data

StepPlan InflatePlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (c.decoderDone)
        return StepPlan{true, 0, 0};
    if (chip.firmwareTiming)
    {
        if (RingDataAvailable(chip) < kRingWordBytes)
        {
            NoteParameterWait(chip, kInflateDataWait);
            c.phase = EVE_COPRO_WAITING_DATA;
            return NotReady();
        }
        return StepPlan{true, kRingWordBytes, 0};
    }
    const uint32_t available = RingDataAvailable(chip);
    if (available == 0)
    {
        c.phase = EVE_COPRO_WAITING_DATA;
        return NotReady();
    }
    const uint32_t perByte = chip.costs.inflatePerOutputByte;
    if (perByte == 0 || !PlainDecoder(chip))
        return StepPlan{true, available, 0};
    // The cost depends on the output: decode the step on a copy of the state to count it.
    const size_t stateSize = chip.inflate->stateSize;
    std::memcpy(chip.decoderState.get(), InflateState(chip), stateSize);
    const InflateResult r = InflateRun(chip, chip.decoderState.get(), available);
    return StepPlan{true, available, Cost(r.outWritten, perByte)};
}

// One word of the stream through the decoder, all its output drained; the firmware's clocks
// of its fetch and of what the firmware does with it until the next fetch or the end.
void InflateWord(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    const uint32_t destination = c.params[0];
    const uint32_t word = RingWordAt(chip, 0);
    uint32_t left = kRingWordBytes;
    while (!c.decoderDone)
    {
        const InflateResult r = InflateRun(chip, InflateState(chip), left);
        MarkDecoderStateDirty(chip);
        if (r.status == EVE_DECODE_ERROR)
        {
            CoproFaultNow(chip, CoproFault::InvalidStream);
            return;
        }
        if (!RecordInput(chip, chip.inputBuffer.get(), r.inUsed))
            return;
        ConsumeRingData(chip, r.inUsed);
        left -= r.inUsed;
        for (uint32_t i = 0; i < r.outWritten; ++i)
            BusWrite(chip, destination + c.done + i, chip.workBuffer[i]);
        c.done += r.outWritten;
        if (r.status == EVE_DECODE_OK)
            c.decoderDone = 1;
        if (r.status != EVE_DECODE_OUTPUT_FULL && (left == 0 || r.inUsed == 0))
            break;
    }
    if (left != 0 && !c.decoderDone)
        ConsumeRingData(chip, left); // a word the decoder did not take: the firmware fetched it
    if (chip.inflateClocksValid)
    {
        const InflateClockModel::Answer a = chip.inflateClocks->Feed(word);
        chip.inflateClocksValid = !a.failed;
        ChargeWord(chip, a);
    }
    if (c.decoderDone)
    {
        c.inflateEnd = destination + c.done;
        CompleteCommand(chip);
    }
}

void InflateApply(EveChip& chip, uint32_t inputLimit)
{
    CoproState& c = chip.state.copro;
    if (chip.firmwareTiming)
    {
        InflateWord(chip);
        return;
    }
    const uint32_t destination = c.params[0];
    const bool oneStep = chip.costs.inflatePerOutputByte != 0 && PlainDecoder(chip);
    while (!c.decoderDone)
    {
        const uint32_t limit = oneStep ? inputLimit : RingDataAvailable(chip);
        const InflateResult r = InflateRun(chip, InflateState(chip), limit);
        MarkDecoderStateDirty(chip);
        if (r.status == EVE_DECODE_ERROR)
        {
            CoproFaultNow(chip, CoproFault::InvalidStream);
            return;
        }
        if (!RecordInput(chip, chip.inputBuffer.get(), r.inUsed))
            return;
        ConsumeRingData(chip, r.inUsed);
        for (uint32_t i = 0; i < r.outWritten; ++i)
            BusWrite(chip, destination + c.done + i, chip.workBuffer[i]);
        c.done += r.outWritten;
        if (r.status == EVE_DECODE_OK)
            c.decoderDone = 1;
        if (oneStep || (r.inUsed == 0 && r.outWritten == 0))
            break;
    }
    if (c.decoderDone)
    {
        c.inflateEnd = destination + c.done;
        CompleteCommand(chip);
    }
}

} // namespace

uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        crc = kCrcTable.entry[(crc ^ data[i]) & (kByteValues - 1)] ^ (crc >> kBitsPerByte);
    return crc;
}

uint8_t* InflateState(EveChip& chip)
{
    return PlainDecoder(chip) ? chip.regions[RegionInflight].base : chip.decoderState.get();
}

void InflateRestore(EveChip& chip)
{
    // A plain decoder state came back with the INFLIGHT region. Any other decoder is run
    // again over the recorded input, silently: its output is already in memory.
    if (PlainDecoder(chip))
        return;
    const CoproState& c = chip.state.copro;
    void* state = chip.decoderState.get();
    chip.inflate->Begin(state, chip.inflate->user);
    // Feed the recorded input and drain all output, as the live run did: the decoder ends
    // in the same position with nothing pending.
    const uint8_t* input = chip.regions[RegionInflight].base;
    uint32_t pos = 0;
    for (;;)
    {
        size_t inUsed = 0;
        size_t outWritten = 0;
        const EveDecodeStatus status = chip.inflate->Run(state, chip.inflate->user, input + pos, c.inputBytes - pos,
                                                         &inUsed, chip.workBuffer.get(), kWorkBufferSize, &outWritten);
        pos += static_cast<uint32_t>(inUsed);
        if (status == EVE_DECODE_ERROR || (inUsed == 0 && outWritten == 0))
            break;
    }
}

namespace
{

// --- CMD_SNAPSHOT, CMD_SNAPSHOT2 -----------------------------------------------------------------
// The firmware sets REG_SNAPFORMAT and REG_RENDERMODE 1, then for each line writes REG_SNAPY,
// starts REG_SNAPSHOT, and copies bytes [2 x, 2 x + 2 w) of the line, drawn in that format,
// from the line buffer to RAM_G (2 w bytes a line, whatever the format). CMD_SNAPSHOT is the
// whole screen in ARGB4. CMD_SNAPSHOT2 also slows the scan (REG_PCLK 255, REG_VCYCLE 0x7FF)
// while it runs and puts both back: no net change.
constexpr uint32_t kHalfWordBits = 16, kHalfWordMask = 0xFFFF;

uint32_t ULow16(uint32_t word)
{
    return word & kHalfWordMask;
}

uint32_t UHigh16(uint32_t word)
{
    return word >> kHalfWordBits;
}

constexpr uint32_t kSnapshotArgb4 = 6, kSnapshotRgb565 = 7;
constexpr uint32_t kSnapshotBytesPerUnit = 2;   // x and w count 2-byte units of the line buffer
constexpr uint32_t kSnapshotMaxBytes = kMaxLineWidth * 4;
constexpr uint32_t kSnapshotEndless = 0xFFFFFFFF;
constexpr uint32_t kSnapYMask = 0x7FF;          // REG_SNAPY

uint32_t SnapshotLineBytes(const EveChip& chip)
{
    return kSnapshotBytesPerUnit * ULow16(chip.state.copro.params[3]);
}

// ARGB4 and RGB565 snapshots are dithered: a channel of v (8 bits) becomes
// min(top, (v + t) >> shift), t from a 4 x 4 table of the pixel's place, one table per
// channel; 5 and 6 bit channels use t >> 1 and t >> 2. Every other format is ARGB8. (BT8XX,
// which dithers whatever REG_DITHER holds; TO VERIFY on a chip.)
constexpr uint32_t kDitherSize = 4, kDitherMask = kDitherSize - 1;
constexpr uint8_t kDitherRed[kDitherSize][kDitherSize] = {{0, 12, 3, 15}, {10, 6, 9, 5}, {2, 14, 1, 13}, {8, 4, 11, 7}};
constexpr uint8_t kDitherGreen[kDitherSize][kDitherSize] = {{0, 12, 3, 15}, {8, 4, 11, 7}, {2, 14, 1, 13}, {10, 6, 9, 5}};
constexpr uint8_t kDitherBlue[kDitherSize][kDitherSize] = {{0, 15, 3, 12}, {8, 7, 11, 4}, {2, 13, 1, 14}, {10, 5, 9, 6}};
constexpr uint8_t kDitherAlpha[kDitherSize][kDitherSize] = {{0, 15, 3, 12}, {10, 5, 9, 6}, {2, 13, 1, 14}, {8, 7, 11, 4}};
constexpr uint32_t kChannelBits = 8, kDitherBits = 4;

uint32_t Reduce(uint32_t v, uint32_t bits, uint32_t threshold)
{
    const uint32_t shift = kChannelBits - bits;
    const uint32_t top = (1u << bits) - 1;
    const uint32_t reduced = (v + (threshold >> (kDitherBits - shift))) >> shift;
    return reduced < top ? reduced : top;
}

// The line in `format`, little-endian, into out (kSnapshotMaxBytes); bytes past the drawn
// width read 0.
void SnapshotFormat(const uint8_t* rgba, uint32_t width, uint32_t format, uint32_t line, uint8_t* out)
{
    constexpr uint32_t kArgb8Bytes = 4, kBlue = 0, kGreen = 1, kRed = 2, kAlpha = 3;
    constexpr uint32_t kRgb565Red = 5, kRgb565Green = 6, kRgb565Blue = 5, kArgb4Channel = 4;
    std::memset(out, 0, kSnapshotMaxBytes);
    if (format != kSnapshotArgb4 && format != kSnapshotRgb565)
    {
        for (uint32_t i = 0; i < width; ++i)
        {
            out[i * kArgb8Bytes + kBlue] = rgba[i * kChannels + 2];
            out[i * kArgb8Bytes + kGreen] = rgba[i * kChannels + 1];
            out[i * kArgb8Bytes + kRed] = rgba[i * kChannels];
            out[i * kArgb8Bytes + kAlpha] = rgba[i * kChannels + 3];
        }
        return;
    }
    const uint32_t row = line & kDitherMask;
    const auto threshold = [&](const uint8_t (&table)[kDitherSize][kDitherSize], uint32_t column) {
        return static_cast<uint32_t>(table[row][column]);
    };
    // Four pixels at a time, the column being the place in the group: Apple clang 21 at -O3
    // vectorized a table[row][i & 3] lookup in a plain loop as table[row][i]
    for (uint32_t group = 0; group < width; group += kDitherSize)
    {
        for (uint32_t column = 0; column < kDitherSize && group + column < width; ++column)
        {
            const uint32_t i = group + column;
            const uint32_t r = rgba[i * kChannels], g = rgba[i * kChannels + 1], b = rgba[i * kChannels + 2],
                           a = rgba[i * kChannels + 3];
            uint32_t pixel = 0;
            if (format == kSnapshotRgb565)
            {
                pixel = Reduce(r, kRgb565Red, threshold(kDitherRed, column));
                pixel = (pixel << kRgb565Green) | Reduce(g, kRgb565Green, threshold(kDitherGreen, column));
                pixel = (pixel << kRgb565Blue) | Reduce(b, kRgb565Blue, threshold(kDitherBlue, column));
            }
            else
            {
                pixel = Reduce(a, kArgb4Channel, threshold(kDitherAlpha, column));
                pixel = (pixel << kArgb4Channel) | Reduce(r, kArgb4Channel, threshold(kDitherRed, column));
                pixel = (pixel << kArgb4Channel) | Reduce(g, kArgb4Channel, threshold(kDitherGreen, column));
                pixel = (pixel << kArgb4Channel) | Reduce(b, kArgb4Channel, threshold(kDitherBlue, column));
            }
            out[i * kSnapshotBytesPerUnit] = static_cast<uint8_t>(pixel);
            out[i * kSnapshotBytesPerUnit + 1] = static_cast<uint8_t>(pixel >> kChannelBits);
        }
    }
}

bool SnapshotBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (c.command == kCmdSnapshot)
    {
        // Kept in the CMD_SNAPSHOT2 layout: format, ptr, (x, y), (w, h).
        const uint32_t ptr = c.params[0];
        c.params[0] = kSnapshotArgb4;
        c.params[1] = ptr;
        c.params[2] = 0;
        c.params[3] = (RegGet(chip, Reg::Vsize) << kHalfWordBits) | (RegGet(chip, Reg::Hsize) & kHalfWordMask);
    }
    // The firmware tests for the last line after stepping past it: a height of 0 never ends
    // (it goes on taking lines, the destination moving on)
    c.total = UHigh16(c.params[3]) != 0 ? UHigh16(c.params[3]) : kSnapshotEndless;
    RegSet(chip, Reg::SnapFormat, c.params[0]);
    RegSet(chip, Reg::RenderMode, 1);
    return false;
}

void SnapshotApply(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    const uint32_t line = (UHigh16(c.params[2]) + c.done) & kSnapYMask;
    RegSet(chip, Reg::SnapY, line);
    uint32_t width = 0;
    const uint8_t* rgba = DrawSnapshotLine(chip, line, width);
    uint8_t formatted[kSnapshotMaxBytes];
    SnapshotFormat(rgba, width, c.params[0], line, formatted);
    const uint32_t first = kSnapshotBytesPerUnit * ULow16(c.params[2]);
    const uint32_t bytes = SnapshotLineBytes(chip);
    const uint32_t destination = c.params[1] + c.done * bytes;
    for (uint32_t i = 0; i < bytes; ++i)
        BusWrite(chip, destination + i, first + i < kSnapshotMaxBytes ? formatted[first + i] : 0);
    if (chip.firmwareTiming)
        Charge(chip, FirmwareSnapshotLineClocks(destination, first, bytes));
    ++c.done;
}

} // namespace

void HostSnapshot(EveChip& chip)
{
    static_assert(kSnapshotMaxBytes == kRamScreenshotSize, "RAM_SCREENSHOT holds the widest line");
    if (!(RegGet(chip, Reg::RenderMode) & 1) || !(RegGet(chip, Reg::Snapshot) & 1))
        return;
    const uint32_t line = RegGet(chip, Reg::SnapY);
    uint32_t width = 0;
    const uint8_t* rgba = DrawSnapshotLine(chip, line, width);
    Region& region = chip.regions[RegionScreenshot];
    SnapshotFormat(rgba, width, RegGet(chip, Reg::SnapFormat), line, region.base);
    region.MarkDirtyRange(0, region.size);
    RegSet(chip, Reg::Snapshot, 0);
}

bool MemBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    c.done = 0;
    switch (c.command)
    {
    case kCmdRegread:
        WriteRingResult(chip, 1, Peek32(chip, c.params[0]));
        return true;
    case kCmdGetptr:
        WriteRingResult(chip, 0, c.inflateEnd);
        return true;
    case kCmdMemwrite:
    case kCmdMemzero:
        c.total = c.params[1]; // ptr, num
        break;
    case kCmdAppend:
        // ptr, num. The firmware adds num to REG_CMD_DL first (13 bits, it wraps to 0), then
        // copies num bytes as CMD_MEMCPY does to the display list at the old REG_CMD_DL: any
        // num and any REG_CMD_DL, the bytes past RAM_DL's end go on to the registers after it.
        c.total = c.params[1];
        c.params[kAppendListStart] = RegGet(chip, Reg::CmdDl);
        RegSet(chip, Reg::CmdDl, c.params[kAppendListStart] + c.total);
        break;
    case kCmdMemcrc:
        c.total = c.params[1]; // ptr, num, result
        c.crc = kCrcInitial;
        break;
    case kCmdMemset:
    case kCmdMemcpy:
        c.total = c.params[2]; // ptr, value / src, num
        break;
    case kCmdInflate:
        c.params[0] = OutputPointer(c.params[0], c.inflateEnd);
        return InflateBegin(chip);
    case kCmdSnapshot:
    case kCmdSnapshot2:
        return SnapshotBegin(chip);
    default:
        return true;
    }
    if (c.total == 0)
    {
        if (c.command == kCmdMemcrc)
            WriteRingResult(chip, 2, 0);
        return true;
    }
    return false;
}

namespace
{
// A huge memory command's next piece: it waits the firmware's clocks for its bytes, in both timings
StepPlan HugePlan(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const uint32_t units = HugeStepUnits(chip);
    const uint64_t cost = HugeMemoryClocks(chip, uint64_t{c.done} + units, true) - HugeMemoryClocks(chip, c.done, true);
    return StepPlan{true, units, cost};
}
} // namespace

StepPlan MemPlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    switch (c.command)
    {
    case kCmdMemwrite:
    {
        const uint32_t available = RingDataAvailable(chip);
        const uint32_t remaining = Remaining(c);
        uint32_t units = StepUnits(available < remaining ? available : remaining, chip.costs.memoryPerByte);
        if (chip.firmwareTiming && units > kRingWordBytes)
            units = kRingWordBytes; // the firmware moves REG_CMD_READ after every data word
        if (units == 0)
        {
            // The firmware waits for the first data word with the header read
            if (c.done == 0)
                NoteParameterWait(chip, kMemwriteHeaderWords, c.command);
            else
                NoteParameterWait(chip, kMemwriteDataWait);
            c.phase = EVE_COPRO_WAITING_DATA;
            return NotReady();
        }
        return StepPlan{true, units, Cost(units, chip.costs.memoryPerByte)};
    }
    case kCmdMemcrc:
    {
        if (HugeMemoryCommand(c.command, c.params))
            return HugePlan(chip);
        const uint32_t units = StepUnits(Remaining(c), chip.costs.memcrcPerByte);
        return StepPlan{true, units, Cost(units, chip.costs.memcrcPerByte)};
    }
    case kCmdInflate:
        return InflatePlan(chip);
    case kCmdSnapshot:
    case kCmdSnapshot2:
        return StepPlan{true, 1, Cost(SnapshotLineBytes(chip), chip.costs.memoryPerByte)};
    default:
    {
        if (HugeMemoryCommand(c.command, c.params))
            return HugePlan(chip);
        const uint32_t units = StepUnits(Remaining(c), chip.costs.memoryPerByte);
        return StepPlan{true, units, Cost(units, chip.costs.memoryPerByte)};
    }
    }
}

void MemApply(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    const uint32_t destination = c.params[0] + c.done;
    switch (c.command)
    {
    case kCmdMemwrite:
    {
        const uint32_t firstWord = c.done / kRingWordBytes;
        uint32_t left = units;
        while (left > 0)
        {
            const uint32_t n = RingDataCopy(chip, chip.workBuffer.get(), left < kWorkBufferSize ? left : kWorkBufferSize);
            ConsumeRingData(chip, n);
            for (uint32_t i = 0; i < n; ++i)
                BusWrite(chip, c.params[0] + c.done + i, chip.workBuffer[i]);
            c.done += n;
            left -= n;
        }
        if (chip.firmwareTiming)
            ChargeMemwriteWord(chip, firstWord, c.done >= c.total); // one word per step
        break;
    }
    case kCmdMemset:
    case kCmdMemzero:
    {
        const uint8_t value = c.command == kCmdMemset ? static_cast<uint8_t>(c.params[1]) : 0;
        bool caughtUp = false;
        for (uint32_t i = 0; i < units; ++i)
            BusWriteInStep(chip, destination + i, value, caughtUp);
        c.done += units;
        break;
    }
    case kCmdMemcpy:
        // Forward, byte by byte (spec V16): an overlapping copy reads bytes it changed.
    {
        bool caughtUp = false;
        for (uint32_t i = 0; i < units; ++i)
            BusWriteInStep(chip, destination + i, BusPeek(chip, c.params[1] + c.done + i), caughtUp);
    }
        c.done += units;
        break;
    case kCmdMemcrc:
        for (uint32_t i = 0; i < units; ++i)
        {
            const uint8_t byte = BusPeek(chip, destination + i);
            c.crc = Crc32Update(c.crc, &byte, 1);
        }
        c.done += units;
        if (c.done == c.total)
            WriteRingResult(chip, 2, ~c.crc);
        break;
    case kCmdAppend:
    {
        bool caughtUp = false;
        for (uint32_t i = 0; i < units; ++i)
            BusWriteInStep(chip, kRamDlBase + c.params[kAppendListStart] + c.done + i, BusPeek(chip, destination + i),
                           caughtUp);
    }
        c.done += units;
        break;
    case kCmdInflate:
        InflateApply(chip, units);
        return;
    case kCmdSnapshot:
    case kCmdSnapshot2:
        SnapshotApply(chip);
        break;
    default:
        break;
    }
    if (c.done >= c.total)
    {
        if (c.command == kCmdSnapshot || c.command == kCmdSnapshot2)
            RegSet(chip, Reg::RenderMode, 0);
        CompleteCommand(chip);
    }
}

} // namespace EveLib
