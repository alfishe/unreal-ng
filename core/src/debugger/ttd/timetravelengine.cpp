#include "timetravelengine.h"

#include "debugger/ttd/engine/ttdregiontracker.h"
#include "debugger/ttd/ttdperipheralregistry.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iterator>
#include <unordered_set>

#include "debugger/ttd/engine/ttdsessionfile.h"
#include "debugger/ttd/ttdcompression.h"
#include "common/threadpool.h"

namespace ttd
{

namespace
{
/// Bytes a time field's anchor takes at the end of its device's region
constexpr size_t kTimeAnchorBytes = 24;

/// TimeTravelEngine::SetBaselineReuse
std::atomic<bool> g_baselineReuse{true};

/// One past the last piece a region's map holds a version of
uint32_t PiecesHeld(const std::vector<TTDPieceId>& map)
{
    for (uint32_t p = static_cast<uint32_t>(map.size()); p > 0; --p)
        if (map[p - 1] != TTDPieceStore::kNone)
            return p;
    return 0;
}

uint64_t WidthMask(uint8_t width)
{
    return width >= 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * width)) - 1;
}

uint64_t ReadLE(const uint8_t* p, uint8_t width)
{
    uint64_t v = 0;
    for (uint8_t i = 0; i < width; ++i)
        v |= uint64_t(p[i]) << (8 * i);
    return v;
}

void WriteLE(uint8_t* p, uint8_t width, uint64_t v)
{
    for (uint8_t i = 0; i < width; ++i)
        p[i] = static_cast<uint8_t>(v >> (8 * i));
}

/// A value of `width` bytes read as a signed number
int64_t SignExtend(uint64_t v, uint8_t width)
{
    if (width >= 8)
        return static_cast<int64_t>(v);
    const uint64_t sign = uint64_t(1) << (8 * width - 1);
    return static_cast<int64_t>((v ^ sign) - sign);
}

/// A residual kept on the line (wrapping at the field's width): within two
/// bytes for 4- and 8-byte fields, +-2047 for 2-byte ones, +-15 for 1-byte
/// ones. A larger one starts a new line. Wide enough for a clock quantized to
/// a period that does not divide the frame (NeoGS timers on a 48K frame step
/// N or N-1 periods: +-3,200 ticks); narrow enough that a 1-byte timer gets
/// its step (with no limit its first line, step 0, would never be replaced)
bool SmallResidual(uint64_t residual, uint8_t width)
{
    const uint64_t limit = width >= 4 ? 32767 : width == 2 ? 2047 : 15;
    const uint64_t mask = WidthMask(width);
    const uint64_t negative = (0 - residual) & mask;
    return residual <= limit || negative <= limit;
}
}  // namespace


namespace
{
uint32_t BlockPieces(const TTDRegionDesc& r)
{
    return r.blockPieces ? r.blockPieces : TTDRefTables::DefaultBlockPieces(r.pieces);
}
}  // namespace

TimeTravelEngine::TimeTravelEngine(std::shared_ptr<TTDPieceStore> store)
    : _store(store ? std::move(store) : std::make_shared<TTDPieceStore>()),
      _tables(std::make_unique<TTDRefTables>(*_store))
{
    _lines.push_back(std::make_unique<BranchLine>(_payloads));
    _line = _lines.front().get();
}

TimeTravelEngine::~TimeTravelEngine()
{
    EndSession();
}

/// region <Session>

bool TimeTravelEngine::BeginSession(const std::vector<TTDRegionDesc>& memoryRegions,
                                    std::vector<TTDDeviceEntry> devices, std::string& error)
{
    if (memoryRegions.empty())
    {
        error = "a session needs at least one region";
        return false;
    }
    TTDDeviceTable table;
    if (!table.Build(std::move(devices), error))
        return false;
    // Each device's state as a region of its own: 4 bytes of length, then the state
    std::vector<TTDRegionDesc> regions = memoryRegions;
    std::vector<int32_t> deviceRegion(table.Entries().size(), -1);
    for (size_t k = 0; k < table.Entries().size(); ++k)
    {
        const TTDDeviceDescriptor& d = table.Entries()[k].descriptor;
        TTDRegionDesc r;
        r.id = static_cast<TTDRegionId>(static_cast<uint16_t>(TTDRegionId::DeviceStateFirst) + k);
        r.name = "device." + d.instance;
        r.ownerType = static_cast<uint16_t>(d.type);
        // Length, the state, then each time field's anchor (value, frame, step)
        r.bytes = 4 + d.stateSize + static_cast<uint32_t>(d.timeFields.size()) * kTimeAnchorBytes;
        r.pieces = (r.bytes + kTTDPieceSize - 1) / kTTDPieceSize;
        deviceRegion[k] = static_cast<int32_t>(regions.size());
        regions.push_back(r);
    }
    std::unordered_set<uint16_t> ids;
    for (const TTDRegionDesc& r : regions)
    {
        if (r.pieces == 0 || r.bytes == 0 || r.bytes > uint64_t(r.pieces) * kTTDPieceSize)
        {
            error = "region '" + r.name + "' has an inconsistent size";
            return false;
        }
        if (!ids.insert(static_cast<uint16_t>(r.id)).second)
        {
            error = "region id " + std::to_string(static_cast<uint16_t>(r.id)) + " is listed twice";
            return false;
        }
    }
    EndSession();
    _regions = regions;
    _deltaBase.Reset(_regions.size());
    _anchorBase.Reset(_regions.size());
    _anchorId.assign(_regions.size(), {});
    _live.resize(_regions.size());
    _inMemory.resize(_regions.size());
    _sinceSnapshot.assign(_regions.size(), {});
    _sinceSnapshotFlag.resize(_regions.size());
    for (size_t r = 0; r < _regions.size(); ++r)
    {
        _live[r].assign(_regions[r].pieces, TTDPieceStore::kNone);
        _inMemory[r].assign(_regions[r].pieces, kUnknown);
        _sinceSnapshotFlag[r].assign(_regions[r].pieces, 0);
    }
    _lastSnapshot.assign(_regions.size(), nullptr);
    _regionPayload.assign(_regions.size(), 0);
    _regionVersions.assign(_regions.size(), 0);
    _devices = std::move(table);
    _deviceRegion = std::move(deviceRegion);
    _deviceScratch.assign(_regions.size(), {});
    _deviceExtent.assign(_regions.size(), kExtentUnknown);
    _timeLines.assign(_regions.size(), {});
    _timeFields.assign(_regions.size(), {});
    _growsWithState.assign(_regions.size(), 0);
    for (size_t k = 0; k < _devices.Entries().size(); ++k)
    {
        const TTDDeviceDescriptor& d = _devices.Entries()[k].descriptor;
        const int32_t r = _deviceRegion[k];
        _timeFields[static_cast<size_t>(r)] = d.timeFields;
        _timeLines[static_cast<size_t>(r)].assign(d.timeFields.size(), {});
        _growsWithState[static_cast<size_t>(r)] = d.variableSize && d.timeFields.empty();
    }
    _syncMissCount = 0;
    _syncMisses.clear();
    _line->busReads.StartRecording();
    _line->busWrites.StartRecording();
    _line->busVectors.StartRecording();
    _line->mediaReads.StartRecording();
    _open = true;
    return true;
}

bool TimeTravelEngine::SetConfiguration(uint64_t frame, TTDConfigFingerprint fingerprint)
{
    if (!_open)
        return false;
    if (!_line->configs.empty() && _line->configs.back().fingerprint == fingerprint)
        return true;
    _line->configs.push_back({frame, std::move(fingerprint)});
    if (_line->configs.size() == 1)
        return true;
    TTDEvent cut;
    cut.kind = TTDEventKind::ConfigChange;
    const uint32_t entry = static_cast<uint32_t>(_line->configs.size() - 1);
    std::memcpy(cut.args, &entry, sizeof(entry));
    return AppendEvent(frame, 0, cut);
}

const TTDConfigFingerprint* TimeTravelEngine::ConfigurationAt(size_t index) const
{
    const TTDEngineCheckpoint* cp = Checkpoint(index);
    if (!cp)
        return nullptr;
    const TTDConfigFingerprint* found = nullptr;
    for (const TTDConfigEntry& e : _line->configs)
        if (e.frame <= cp->position.frame)
            found = &e.fingerprint;
    return found;
}

TTDRestoreResult TimeTravelEngine::CheckConfiguration(size_t index, const TTDConfigFingerprint& live,
                                                      bool forReplay) const
{
    TTDRestoreResult result;
    const TTDConfigFingerprint* recorded = ConfigurationAt(index);
    if (!recorded)
        return result;
    for (const TTDFingerprintDiff& d : Compare(*recorded, live))
    {
        if (!forReplay && !d.affectsRestore)
            continue;
        TTDRestoreIssue issue;
        issue.kind = TTDRestoreIssueKind::ConfigurationDiffers;
        issue.severity = d.affectsRestore ? TTDRestoreStatus::Degraded : TTDRestoreStatus::NotBitExact;
        issue.detail = d.field + ": recorded " + d.recorded + ", this machine " + d.live;
        result.Add(std::move(issue));
    }
    return result;
}

void TimeTravelEngine::NoteMediaVersion(const std::string& slot, const std::string& format, bool hasVersions,
                                        const TTDMediaVersion& version)
{
    if (!_open)
        return;
    size_t i = 0;
    while (i < _line->mediaSlots.size() && _line->mediaSlots[i].slot != slot)
        ++i;
    if (i == _line->mediaSlots.size())
        _line->mediaSlots.push_back({slot, format, hasVersions, {}});
    TTDMediaSlot& s = _line->mediaSlots[i];
    s.format = format;
    s.hasVersions = hasVersions;
    for (auto& pending : _line->pendingMedia)
        if (pending.first == i)
        {
            pending.second = version;
            return;
        }
    if (s.changes.empty() || s.changes.back().second != version)
        _line->pendingMedia.emplace_back(static_cast<uint32_t>(i), version);
}

bool TimeTravelEngine::MediaVersionAt(size_t index, size_t slot, TTDMediaVersion& out) const
{
    if (slot >= _line->mediaSlots.size())
        return false;
    const auto& changes = _line->mediaSlots[slot].changes;
    auto it = std::upper_bound(changes.begin(), changes.end(), static_cast<uint32_t>(index),
                               [](uint32_t i, const std::pair<uint32_t, TTDMediaVersion>& c) { return i < c.first; });
    if (it == changes.begin())
        return false;
    out = std::prev(it)->second;
    return true;
}

bool TimeTravelEngine::AppendEvent(uint64_t frame, uint64_t tInFrame, TTDEvent ev)
{
    TTDMachineTime start = 0;
    if (!_open || _line->frames.Empty())
    {
        _payloads.Release(ev.payload);
        return false;
    }
    if (!_line->frames.Start(frame, start))
    {
        // After the last recorded frame: placed by the last frame's length
        const uint64_t last = _line->frames.LastFrame();
        TTDMachineTime lastStart = 0, before = 0;
        _line->frames.Start(last, lastStart);
        if (frame < last || _line->frames.Count() < 2 || !_line->frames.Start(_line->frames.FirstFrame(), before))
        {
            _payloads.Release(ev.payload);
            return false;
        }
        const uint64_t frames = last - _line->frames.FirstFrame();
        const TTDMachineTime length = frames ? (lastStart - before) / frames : 0;
        start = lastStart + (frame - last) * length;
    }
    ev.machineTime = start + tInFrame;
    return AppendTimedEvent(ev);
}

bool TimeTravelEngine::AppendTimedEvent(const TTDEvent& ev)
{
    if (!_line->events.Append(ev))
        return false;
    if (ev.kind == TTDEventKind::InterruptFrame)
    {
        uint64_t rzxFrame = 0;
        std::memcpy(&rzxFrame, ev.args, sizeof(rzxFrame));
        _line->rzxFrames.emplace_back(rzxFrame, ev.machineTime);
    }
    return true;
}

bool TimeTravelEngine::RzxFrameTime(uint64_t rzxFrame, TTDMachineTime& at) const
{
    auto it = std::lower_bound(_line->rzxFrames.begin(), _line->rzxFrames.end(), rzxFrame,
                               [](const std::pair<uint64_t, TTDMachineTime>& f, uint64_t n) { return f.first < n; });
    // Before the first fact only an exact frame: frames done before the session also lie below it
    if (it == _line->rzxFrames.end() || (it == _line->rzxFrames.begin() && it->first != rzxFrame))
        return false;
    at = it->second;
    return true;
}

TTDReplaySource TimeTravelEngine::ReplaySourceAt(TTDMachineTime t) const
{
    TTDReplaySource source = TTDReplaySource::LiveInput;
    for (const TTDEvent& ev : _line->events.Events())
    {
        if (ev.machineTime > t)
            break;
        if (ev.kind == TTDEventKind::ReplaySourceChange)
            source = static_cast<TTDReplaySource>(ev.args[0]);
    }
    return source;
}

size_t TimeTravelEngine::BindLive(const std::vector<TTDRegionDesc>& liveRegions,
                                  const std::vector<TTDDeviceEntry>& liveDevices, std::string* unbound)
{
    size_t missing = 0;
    auto note = [&](const std::string& what) {
        ++missing;
        if (unbound)
            *unbound += (unbound->empty() ? "" : ", ") + what;
    };
    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        if (IsDeviceStateRegion(r))
            continue;
        TTDRegionDesc& desc = _regions[r];
        const TTDRegionDesc* live = nullptr;
        for (const TTDRegionDesc& l : liveRegions)
            if (l.id == desc.id && l.pieces == desc.pieces && l.bytes == desc.bytes)
                live = &l;
        if (!live)
        {
            note("region " + desc.name);
            continue;
        }
        desc.memory = live->memory;
        desc.restorePiece = live->restorePiece;
        desc.onRestored = live->onRestored;
    }
    for (size_t i = 0; i < _devices.Entries().size(); ++i)
    {
        const TTDDeviceEntry& e = _devices.Entries()[i];
        const TTDDeviceEntry* live = nullptr;
        for (const TTDDeviceEntry& l : liveDevices)
            if (l.descriptor.Key() == e.descriptor.Key())
                live = &l;
        // A session that names its devices otherwise ("id<N>"; the socket's board): the device with the same
        // legacy id
        if (!live && e.descriptor.legacyId != PeripheralId::None)
            for (const TTDDeviceEntry& l : liveDevices)
                if (l.descriptor.legacyId == e.descriptor.legacyId)
                    live = &l;
        if (!live)
        {
            note("device " + e.descriptor.instance);
            continue;
        }
        _devices.Bind(i, live->device, live->withoutRegions);
    }
    ForgetMemory();   // live memory is not what the engine last wrote
    return missing;
}

bool TimeTravelEngine::PositionOf(TTDMachineTime t, TTDPosition& out) const
{
    uint64_t frame = 0;
    TTDMachineTime start = 0;
    if (!_line->frames.FrameAt(t, frame) || !_line->frames.Start(frame, start))
        return false;
    out = TTDPosition{0, frame, t - start};
    return true;
}

void TimeTravelEngine::EndSession()
{
    // The restore threads go with the session: none without TTD, none for the next configuration until it needs them
    _decodePool.reset();
    _readOnly = false;
    _line->segments = {};
    _line->streamCopies = {};
    _line->configs = {};
    _line->mediaSlots = {};
    _screenLayouts = {};
    _line->pendingMedia = {};
    for (const std::unique_ptr<BranchLine>& line : _lines)
        if (line)
            line->events.Clear();
    _line->rzxFrames = {};
    _payloads.Clear();
    _line->busReads.Clear();
    _line->busWrites.Clear();
    _line->busVectors.Clear();
    _line->mediaReads.Clear();
    _line->writes.Clear();
    _timeLines = {};
    _timeFields = {};
    _deviceRegion.clear();
    _deviceScratch = {};
    _deviceExtent = {};
    _growsWithState = {};
    _decodedStates = {};
    _devices.Clear();
    // Change records and full tables each hold their references; releasing
    // them frees what no other session sharing the store needs
    for (const std::unique_ptr<BranchLine>& line : _lines)
        if (line)
            ReleaseLineData(*line);
    // The trunk alone again
    if (_lines.size() > 1 || _lineId != 0)
    {
        _lines.clear();
        _lines.push_back(std::make_unique<BranchLine>(_payloads));
        _line = _lines.front().get();
        _lineId = 0;
    }
    _headLine = 0;
    _headFloor = 0;
    _line->evicted = 0;
    _line->readBack = 0;

    _open = false;
    _regions = {};
    _deltaBase.Reset(0);
    _anchorBase.Reset(0);
    _anchorId = {};
    _line->changes.clear();
    _line->changes.shrink_to_fit();
    _live = {};
    _inMemory = {};
    _decodedMemory = {};
    _sinceSnapshot = {};
    _sinceSnapshotFlag = {};
    _lastSnapshot = {};
    _regionPayload = {};
    _regionVersions = {};
    _line->frames.Clear();
    UncountCheckpoints(*_line, 0, _line->checkpoints.size());
    _line->checkpoints.clear();
    _line->checkpoints.shrink_to_fit();   // a deque returns its blocks
    _line->cpBase = 0;
    _line->changeBase = 0;
    // A store no other session shares, holding nothing now: its arena goes back too (without a session the
    // session's memory is zero)
    if (_store.use_count() == 1 && _store->LiveVersions() == 0)
        _store->Clear();
}

/// endregion </Session>

/// region <Capture>

bool TimeTravelEngine::CaptureFrame(const TTDFrameInput& input, std::string& error)
{
    if (!_open)
    {
        error = "no session";
        return false;
    }
    if (_readOnly)
    {
        error = "a session loaded from a file is not continued";
        return false;
    }
    if (input.position.branch != 0 || input.position.tInFrame != 0)
    {
        error = "Phase 1 records frame boundaries of the trunk only";
        return false;
    }
    for (const TTDChangedPiece& c : input.changed)
        if (c.region >= _regions.size() || c.piece >= _regions[c.region].pieces || c.bytes == nullptr)
        {
            error = "changed piece out of range (region " + std::to_string(c.region) + ", piece " +
                    std::to_string(c.piece) + ")";
            return false;
        }
    // The head belongs to another line (the view moved): capture continues from this line's end
    if (_headLine != _lineId && !_line->checkpoints.empty() &&
        !RebuildHeadFrom(_line->cpBase + _line->checkpoints.size() - 1, error))
        return false;
    if (!_line->frames.Append(input.position.frame, input.start))
    {
        error = "frame " + std::to_string(input.position.frame) + " does not follow the last recorded frame";
        return false;
    }
    const auto started = std::chrono::steady_clock::now();
    _store->ResetWork();
    _lastWork = TTDEngineCaptureWork{};
    _lastWork.piecesOffered = input.changed.size();
    _lastWork.deviceStateBytes = input.deviceStateBytes;
    _offeredByRegion.assign(_regions.size(), 0);   // no allocation once sized
    for (const TTDChangedPiece& c : input.changed)
        if (c.region < _offeredByRegion.size())
            ++_offeredByRegion[c.region];

    // FR-19: every device that runs behind the CPU has caught up to this
    // boundary (one call per such device; a miss is reported, the frame is
    // still recorded as it is)
    for (const TTDDeviceEntry& e : _devices.Entries())
    {
        int64_t offset = 0;
        if (!e.descriptor.runsBehindCpu || !e.device || e.device->TTDSyncedTime(offset))
            continue;
        if (_syncMisses.size() < 16)
            _syncMisses.push_back({input.position.frame, e.descriptor.Key(), offset});
        ++_syncMissCount;
    }

    TTDEngineCheckpoint cp;
    cp.position = input.position;
    cp.start = input.start;
    cp.busReadCursor = _line->busReads.Size();
    cp.busWriteCursor = _line->busWrites.Size();
    cp.mediaReadCursor = _line->mediaReads.Size();
    cp.busVectorCursor = _line->busVectors.Size();
    cp.haltedInterrupts = input.haltedInterrupts;
    cp.haltKnown = input.haltKnown;
    if (input.screen)
    {
        // The same layout as the frame before, nearly always: the last one is checked first
        const std::vector<TTDScreenRange>& layout = *input.screen;
        size_t found = _screenLayouts.size();
        if (!_screenLayouts.empty() && _screenLayouts.back() == layout)
            found = _screenLayouts.size() - 1;
        else
            for (size_t k = 0; k < _screenLayouts.size(); ++k)
                if (_screenLayouts[k] == layout)
                {
                    found = k;
                    break;
                }
        if (found == _screenLayouts.size())
            _screenLayouts.push_back(layout);
        cp.screenLayout = static_cast<uint32_t>(found + 1);
    }
    cp.cpu = input.cpu;
    cp.chipset = input.chipset;

    // Device states: each laid out in its region (length, state, zero padding)
    // and offered whole; the comparison below keeps only the pieces that changed
    std::vector<TTDChangedPiece> devicePieces;
    std::vector<bool> seen(_deviceRegion.size(), false);
    // Per region: the bytes from the start this capture compares (the state's
    // end now or last time, whichever is further), then the anchors at the end
    std::vector<uint32_t> offerEnd(_regions.size(), 0);
    auto layDevice = [&](uint32_t device, const uint8_t* bytes, size_t size) {
        if (device >= _deviceRegion.size())
            return;
        seen[device] = true;
        const int32_t r = _deviceRegion[device];
        const TTDRegionDesc& desc = _regions[static_cast<size_t>(r)];
        std::vector<uint8_t>& scratch = _deviceScratch[static_cast<size_t>(r)];
        const std::vector<TTDTimeField>& fields = _timeFields[static_cast<size_t>(r)];
        const size_t anchors = desc.bytes - fields.size() * kTimeAnchorBytes;   // where the anchors start
        const uint32_t length = size + 4 <= anchors ? static_cast<uint32_t>(size) : 0;   // does not fit: no state
        // Only the part the state reaches: what it reached last time and no longer does is cleared
        uint32_t& extent = _deviceExtent[static_cast<size_t>(r)];
        const uint32_t end = 4 + length;
        // Unknown: the whole region (a growing one: what its scratch holds, zero past its end)
        const bool grows = _growsWithState[static_cast<size_t>(r)];
        const uint32_t previous =
            extent != kExtentUnknown ? extent
            : grows                  ? static_cast<uint32_t>(std::min(anchors, std::max<size_t>(scratch.size(), 4)))
                                     : static_cast<uint32_t>(anchors);
        CoverPieces(static_cast<uint32_t>(r), scratch, (std::max(end, previous) + kTTDPieceSize - 1) / kTTDPieceSize);
        if (previous > end)
            std::memset(scratch.data() + end, 0, previous - end);
        offerEnd[static_cast<size_t>(r)] = std::max(end, previous);
        extent = end;
        std::memcpy(scratch.data(), &length, 4);
        if (length)
            std::memcpy(scratch.data() + 4, bytes, length);
        // Time fields: stored as the residual from their line
        std::vector<TimeLine>& lines = _timeLines[static_cast<size_t>(r)];
        for (size_t f = 0; f < fields.size(); ++f)
        {
            const TTDTimeField& tf = fields[f];
            TimeLine& line = lines[f];
            if (length && static_cast<uint32_t>(tf.offset + tf.width) <= length)
            {
                uint8_t* at = scratch.data() + 4 + tf.offset;
                const uint64_t mask = WidthMask(tf.width);
                const uint64_t value = ReadLE(at, tf.width);
                const uint64_t frame = input.position.frame;
                uint64_t residual = (value - (line.value + (frame - line.frame) * line.step)) & mask;
                if (!line.valid || !SmallResidual(residual, tf.width))
                {
                    // A new line through this value. Its step: the average
                    // over the line it replaces (a clock whose step alternates
                    // or has a fraction keeps a small, non-growing residual),
                    // or the last step when that line was one frame long
                    if (!line.valid)
                        line.step = 0;
                    else if (frame - line.frame > 1)
                    {
                        const int64_t span = static_cast<int64_t>(frame - line.frame);
                        line.step = static_cast<uint64_t>(SignExtend((value - line.value) & mask, tf.width) / span) & mask;
                    }
                    else
                        line.step = (value - line.last) & mask;
                    line.value = value;
                    line.frame = frame;
                    line.valid = true;
                    residual = 0;
                }
                line.last = value;
                WriteLE(at, tf.width, residual);
            }
            uint8_t* anchor = scratch.data() + anchors + f * kTimeAnchorBytes;
            std::memcpy(anchor, &line.value, 8);
            std::memcpy(anchor + 8, &line.frame, 8);
            std::memcpy(anchor + 16, &line.step, 8);
        }
    };
    if (!input.deviceStates.empty())
    {
        for (const TTDDeviceStateInput& d : input.deviceStates)
            layDevice(d.device, d.bytes, d.size);
    }
    else if (input.deviceBlobs)
    {
        for (const auto& [id, blob] : *input.deviceBlobs)
        {
            const int32_t device = DeviceIndexOfV1Id(id);
            if (device < 0)
            {
                cp.unclaimedDevices.push_back(id);
                continue;
            }
            const std::vector<uint8_t> state = TTDPeripheralRegistry::DecodeBlob(id, blob);
            layDevice(static_cast<uint32_t>(device), state.data(), state.size());
        }
    }
    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        if (!IsDeviceStateRegion(r))
            continue;
        std::vector<uint8_t>& scratch = _deviceScratch[r];
        const size_t anchors = _regions[r].bytes - _timeFields[r].size() * kTimeAnchorBytes;
        // A device's state region is numbered by its index in the device table
        const size_t device = static_cast<uint16_t>(_regions[r].id) - static_cast<uint16_t>(TTDRegionId::DeviceStateFirst);
        if (device >= seen.size() || !seen[device])
        {
            // No state this frame: length 0, nothing after it, the anchors cleared
            CoverPieces(r, scratch, 1);
            const uint32_t previous = _deviceExtent[r] != kExtentUnknown ? _deviceExtent[r]
                                      : _growsWithState[r]                ? static_cast<uint32_t>(std::min(anchors, scratch.size()))
                                                                          : static_cast<uint32_t>(anchors);
            std::memset(scratch.data(), 0, std::max<size_t>(previous, 4));
            if (scratch.size() > anchors)
                std::memset(scratch.data() + anchors, 0, scratch.size() - anchors);
            offerEnd[r] = std::max<uint32_t>(previous, 4);
            _deviceExtent[r] = 4;
        }
        // The pieces up to the state's end (now or last time), then the anchors' pieces
        // (a growing region has no anchors: only the pieces the state reaches)
        const uint32_t reach = (offerEnd[r] + kTTDPieceSize - 1) / kTTDPieceSize;
        const uint32_t anchorFirst = static_cast<uint32_t>(anchors / kTTDPieceSize);
        const uint32_t offered = _growsWithState[r] ? reach : _regions[r].pieces;
        for (uint32_t p = 0; p < offered; ++p)
        {
            if (p >= reach && p < anchorFirst)
            {
                p = anchorFirst - 1;   // the untouched middle: skip to the anchors
                continue;
            }
            devicePieces.push_back({r, p, scratch.data() + size_t(p) * kTTDPieceSize});
            ++_lastWork.devicePiecesOffered;
        }
    }
    const uint64_t devicePayloadBefore = [&] {
        uint64_t sum = 0;
        for (uint32_t r = 0; r < _regions.size(); ++r)
            if (IsDeviceStateRegion(r))
                sum += _regionPayload[r];
        return sum;
    }();
    const size_t index = _line->cpBase + _line->checkpoints.size();
    cp.parent = index == 0 ? TTDEngineCheckpoint::kNoParent : static_cast<uint32_t>(index - 1);
    // A segment starts here (D41): every piece is stored whole, so nothing in
    // it needs an earlier segment and a ring can drop that one whole
    cp.baseline = _line->segments.empty() || _line->baselineNext ||
                  (_policy.segmentFrames > 0 && input.position.frame - _line->segments.back().firstFrame >= _policy.segmentFrames);
    _line->baselineNext = false;
    if (cp.baseline)
    {
        BeginSegment(input.position.frame);
        _headFloor = index;   // a baseline stores every piece anew: the head needs nothing before it
    }
    const bool snapshot = cp.baseline || index % _snapshotInterval == 0;
    std::vector<TTDChangedPiece> baselinePieces;
    // A baseline's content changes (TTDSegmentInfo::baselineDiff): an offered piece compared with the delta base,
    // once per segment
    std::vector<uint32_t> baselineDiff;
    const bool diffBaseline = cp.baseline && index > 0 && _regions.size() <= 0x10000;

    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        TTDEngineCheckpoint::RegionRefs refs;
        refs.region = r;
        refs.firstChange = static_cast<uint32_t>(_line->changeBase + _line->changes.size());
        const std::vector<TTDChangedPiece>* pieces = IsDeviceStateRegion(r) ? &devicePieces : &input.changed;
        if (cp.baseline && index > 0)
        {
            // Every piece the session knows, offered now or as last captured
            std::vector<const uint8_t*> bytesOf(_regions[r].pieces, nullptr);
            for (uint32_t p = 0; p < _regions[r].pieces; ++p)
                if (_live[r][p] != TTDPieceStore::kNone)
                    bytesOf[p] = _deltaBase.Get(r, p);
            for (const TTDChangedPiece& c : *pieces)
                if (c.region == r)
                    bytesOf[c.piece] = c.bytes;
            baselinePieces.clear();
            for (uint32_t p = 0; p < _regions[r].pieces; ++p)
                if (bytesOf[p])
                    baselinePieces.push_back({r, p, bytesOf[p]});
            pieces = &baselinePieces;
        }
        for (const TTDChangedPiece& c : *pieces)
        {
            if (c.region != r)
                continue;
            if (cp.baseline && index > 0)
            {
                // Whole, never a difference from the previous segment's version (stored before the base takes
                // it: c.bytes may be the base's own copy, which a uniform piece gives up)
                const TTDPieceId held = _live[r][c.piece];
                const uint8_t* before = held != TTDPieceStore::kNone ? _deltaBase.Get(r, c.piece) : nullptr;
                const bool same = before && (before == c.bytes || std::memcmp(before, c.bytes, kTTDPieceSize) == 0);
                if (diffBaseline && c.piece <= 0xFFFF && !same)
                    baselineDiff.push_back(r << 16 | c.piece);
                // A piece that did not change and is stored whole already keeps its version: the segment's record
                // of it takes one more reference (the versions outlive the segments that share them). Its content
                // is not compressed again at every baseline, and a seek from one segment to another finds the
                // version it has decoded (most of a game's memory, P1.S10 seek format)
                TTDPieceId next = TTDPieceStore::kNone;
                if (same && g_baselineReuse.load(std::memory_order_relaxed) &&
                    !TTDPieceStore::IsDifference(_store->EncodingOf(held)))
                {
                    _store->AddRef(held);
                    next = held;
                }
                else
                    next = _store->InternFirst(c.bytes);
                _deltaBase.Set(r, c.piece, c.bytes);
                _inMemory[r][c.piece] = next;
                NoteChange(r, c.piece, next);
                continue;
            }
            const uint8_t* previousBytes = _deltaBase.Get(r, c.piece);
            const TTDPieceId previous = _live[r][c.piece];
            // Offered but unchanged (a dirty page rewritten with the same bytes,
            // a compare-mode region): nothing to store, nothing to copy
            if (previous != TTDPieceStore::kNone && std::memcmp(previousBytes, c.bytes, kTTDPieceSize) == 0)
            {
                _inMemory[r][c.piece] = previous;
                continue;
            }
            // The chain's anchor (TTDPieceStore::Intern): the content of its last anchor point is kept from the
            // first version stored after it, so a piece that never changes again costs no copy
            TTDPieceId anchor = TTDPieceStore::kNone;
            if (previous != TTDPieceStore::kNone)
            {
                // Per piece that changed, not per piece declared (a device region declares its largest size)
                std::vector<TTDPieceId>& anchors = _anchorId[r];
                if (anchors.size() <= c.piece)
                    anchors.resize(size_t(c.piece) + 1, TTDPieceStore::kNone);
                if (_store->IsAnchorPoint(previous) && anchors[c.piece] != previous)
                {
                    _lastWork.deltaBaseBytes += _anchorBase.Set(r, c.piece, previousBytes);
                    anchors[c.piece] = previous;
                }
                anchor = anchors[c.piece];
            }
            const TTDPieceId next =
                previous == TTDPieceStore::kNone
                    ? _store->InternFirst(c.bytes)
                    : _store->Intern(previous, previousBytes, c.bytes, anchor,
                                     anchor != TTDPieceStore::kNone ? _anchorBase.Get(r, c.piece) : nullptr);
            _lastWork.deltaBaseBytes += _deltaBase.Set(r, c.piece, c.bytes);
            _inMemory[r][c.piece] = next;   // live memory holds this version's content now
            if (next == previous)
            {
                _store->Release(next);   // unchanged content: no record
                continue;
            }
            NoteChange(r, c.piece, next);   // the record takes the reference
        }
        CloseRegion(cp, refs, snapshot, cp.baseline);
    }
    if (diffBaseline && !_line->segments.empty())
    {
        // Regions in order, pieces in order within each: ascending already
        _line->segments.back().baselineDiff = std::move(baselineDiff);
        _line->segments.back().baselineDiffKnown = true;
    }

    for (uint32_t r = 0; r < _regions.size(); ++r)
        if (IsDeviceStateRegion(r))
            _lastWork.deviceBlobBytes += _regionPayload[r];
    _lastWork.deviceBlobBytes -= devicePayloadBefore;

    const uint32_t cpIndex = static_cast<uint32_t>(index);
    for (const auto& [slot, version] : _line->pendingMedia)
        _line->mediaSlots[slot].changes.emplace_back(cpIndex, version);
    _line->pendingMedia.clear();
    _line->checkpoints.push_back(std::move(cp));
    _streams.CaptureEnabled(input.position);
    ReleaseHistory();

    const TTDPieceStore::Work& w = _store->GetWork();
    _lastWork.versionsStored = w.versionsStored;
    _lastWork.compressCalls = w.compressCalls;
    _lastWork.compressInputBytes = w.compressInputBytes;
    _lastCaptureNs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
    return true;
}

/// endregion </Capture>

/// region <Restore>

void TimeTravelEngine::NoteChange(uint32_t r, uint32_t piece, TTDPieceId next)
{
    _line->changes.push_back({piece, next});
    _regionPayload[r] += _store->PayloadSize(next);
    ++_regionVersions[r];
    _live[r][piece] = next;
    if (!_sinceSnapshotFlag[r][piece])
    {
        _sinceSnapshotFlag[r][piece] = 1;
        _sinceSnapshot[r].push_back(piece);
    }
}

void TimeTravelEngine::CloseRegion(TTDEngineCheckpoint& cp, TTDEngineCheckpoint::RegionRefs& refs, bool snapshot,
                                   bool fresh)
{
    const uint32_t r = refs.region;
    refs.changeCount = static_cast<uint32_t>(_line->changeBase + _line->changes.size() - refs.firstChange);
    if (snapshot)
    {
        // A full table: the previous one, with the pieces changed since
        // then set; unchanged blocks stay shared. A segment's baseline starts
        // a table of its own, so nothing is shared with the segment before
        TTDRefTables::Table* table = _lastSnapshot[r] && !fresh
                                         ? _tables->Derive(_lastSnapshot[r])
                                         : _tables->Create(_regions[r].pieces, BlockPieces(_regions[r]));
        for (const uint32_t piece : _sinceSnapshot[r])
        {
            const TTDPieceId id = _live[r][piece];
            _store->AddRef(id);
            _tables->Set(table, piece, id);
            _sinceSnapshotFlag[r][piece] = 0;
        }
        _sinceSnapshot[r].clear();
        refs.snapshot = table;
        _lastSnapshot[r] = table;
    }
    if (refs.changeCount > 0 || refs.snapshot)
        cp.regions.push_back(refs);
}

bool TimeTravelEngine::ImportCheckpoint(TTDEngineCheckpoint cp, const std::vector<TTDImportedChange>& changes,
                                        std::string& error)
{
    if (!_open)
    {
        error = "no session";
        return false;
    }
    if (!_line->frames.Append(cp.position.frame, cp.start))
    {
        error = "frame " + std::to_string(cp.position.frame) + " does not follow the last recorded frame";
        return false;
    }
    _readOnly = true;   // capture state (the delta base) is not in a file: a loaded session is not continued
    const size_t index = _line->cpBase + _line->checkpoints.size();
    cp.parent = index == 0 ? TTDEngineCheckpoint::kNoParent : static_cast<uint32_t>(index - 1);
    cp.regions.clear();
    if (_line->segments.empty())
        cp.baseline = true;
    if (cp.baseline)
        BeginSegment(cp.position.frame);
    const bool snapshot = cp.baseline || index % _snapshotInterval == 0;
    size_t next = 0;
    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        TTDEngineCheckpoint::RegionRefs refs;
        refs.region = r;
        refs.firstChange = static_cast<uint32_t>(_line->changeBase + _line->changes.size());
        for (; next < changes.size() && changes[next].region == r; ++next)
        {
            const TTDImportedChange& c = changes[next];
            if (c.piece >= _regions[r].pieces || c.id == TTDPieceStore::kNone)
            {
                error = "change out of range (region " + std::to_string(r) + ", piece " + std::to_string(c.piece) + ")";
                return false;
            }
            _inMemory[r][c.piece] = kUnknown;
            NoteChange(r, c.piece, c.id);   // the record takes the import's reference
        }
        CloseRegion(cp, refs, snapshot, cp.baseline);
    }
    if (next != changes.size())
    {
        error = "changes are not sorted by region";
        return false;
    }
    _line->checkpoints.push_back(std::move(cp));
    return true;
}

const TTDEngineCheckpoint* TimeTravelEngine::Checkpoint(size_t index) const
{
    return HasCheckpoint(index) ? &CpAt(index) : nullptr;
}

void TimeTravelEngine::AddFrameStreamCopy(uint32_t stream, uint64_t frame, const uint8_t* data, size_t size)
{
    _line->streamCopies[stream].push_back({frame, std::vector<uint8_t>(data, data + size)});
}

bool TimeTravelEngine::FrameStreamCopy(uint32_t stream, uint64_t frame, std::vector<uint8_t>& out) const
{
    const auto it = _line->streamCopies.find(stream);
    if (it == _line->streamCopies.end())
        return false;
    for (const FrameStreamCopy_& c : it->second)
        if (c.frame == frame)
        {
            out = c.bytes;
            return true;
        }
    return false;
}

void TimeTravelEngine::DropFrameStreamCopiesBefore(uint64_t frame)
{
    for (auto& [stream, copies] : _line->streamCopies)
        while (!copies.empty() && copies.front().frame < frame)
            copies.pop_front();
}

const std::vector<uint32_t>* TimeTravelEngine::BaselineDiff(size_t index) const
{
    const std::deque<TTDSegmentInfo>& segments = _line->segments;
    const auto at = std::lower_bound(segments.begin(), segments.end(), index,
                                     [](const TTDSegmentInfo& s, size_t i) { return s.firstCheckpoint < i; });
    return at != segments.end() && at->firstCheckpoint == index && at->baselineDiffKnown ? &at->baselineDiff : nullptr;
}

void TimeTravelEngine::BeginSegment(uint64_t frame)
{
    _line->segments.push_back(
        NewSegment(_line->cpBase + _line->checkpoints.size(), _line->changeBase + _line->changes.size(), frame));
}

void TimeTravelEngine::SetBaselineReuse(bool on)
{
    g_baselineReuse.store(on, std::memory_order_relaxed);
}

TTDSegmentInfo TimeTravelEngine::NewSegment(size_t first, size_t firstChange, uint64_t frame)
{
    TTDSegmentInfo s;
    s.firstCheckpoint = first;
    s.firstChange = firstChange;
    s.firstFrame = frame;
    s.captureSeq = ++_segmentSerial;
    return s;
}

void TimeTravelEngine::ForgetSegment(BranchLine& line, const TTDSegmentInfo& segment)
{
    if (!segment.resident && line.evicted > 0)
        --line.evicted;
    if (segment.readBack && line.readBack > 0)
        --line.readBack;
}

void TimeTravelEngine::ReleaseHistory()
{
    if (_policy.mode != TTDHistoryMode::Ring || _line->frames.Empty())
        return;
    const uint64_t last = _line->frames.LastFrame();
    while (_line->segments.size() >= 2 && last - _line->segments[1].firstFrame >= _policy.windowFrames)
        DropOldestSegment();
}

void TimeTravelEngine::DropOldestSegment()
{
    const TTDSegmentInfo next = _line->segments[1];
    const size_t checkpoints = next.firstCheckpoint - _line->cpBase;
    const size_t changes = next.firstChange - _line->changeBase;

    // The versions its change records hold, its full tables
    for (size_t k = 0; k < changes; ++k)
        _store->Release(_line->changes[k].id);
    _line->changes.erase(_line->changes.begin(), _line->changes.begin() + static_cast<std::ptrdiff_t>(changes));
    _line->changeBase += changes;
    for (size_t i = 0; i < checkpoints; ++i)
        for (const TTDEngineCheckpoint::RegionRefs& r : _line->checkpoints[i].regions)
            if (r.snapshot)
                _tables->Release(r.snapshot);
    UncountCheckpoints(*_line, 0, checkpoints);
    _line->checkpoints.erase(_line->checkpoints.begin(), _line->checkpoints.begin() + static_cast<std::ptrdiff_t>(checkpoints));
    _line->cpBase += checkpoints;
    _line->frames.DropFront(checkpoints);

    // Events, the RZX frame index and the bus journals before the new start
    const TTDEngineCheckpoint& head = _line->checkpoints.front();
    _line->events.DropBefore(head.start);
    _line->rzxFrames.erase(_line->rzxFrames.begin(),
                     std::lower_bound(_line->rzxFrames.begin(), _line->rzxFrames.end(), head.start,
                                      [](const std::pair<uint64_t, TTDMachineTime>& f, TTDMachineTime t) {
                                          return f.second < t;
                                      }));
    _line->busReads.DropBefore(head.busReadCursor);
    _line->busWrites.DropBefore(head.busWriteCursor);
    _line->busVectors.DropBefore(head.busVectorCursor);
    DropFrameStreamCopiesBefore(head.position.frame);
    ForgetSegment(*_line, _line->segments.front());
    _line->segments.pop_front();
}

int64_t TimeTravelEngine::CheckpointIndexOf(const TTDPosition& position) const
{
    if (position.branch != 0 || position.tInFrame != 0)
        return -1;
    // Phase 1: one checkpoint per recorded frame, in frame-table order
    return _line->frames.IndexOf(position.frame);
}

int64_t TimeTravelEngine::CheckpointAtOrBefore(uint64_t frame) const
{
    // Phase 1: one checkpoint per recorded frame, in frame-table order
    return _line->frames.IndexAtOrBefore(frame);
}

bool TimeTravelEngine::DropOldestHeldSegment()
{
    if (_line->segments.size() < 2)
        return false;
    DropOldestSegment();
    return true;
}

bool TimeTravelEngine::TruncateAfter(size_t index, const TTDPosition& cut, std::string& error)
{
    if (!_open)
    {
        error = "no session";
        return false;
    }
    if (!HasCheckpoint(index))
    {
        error = "checkpoint " + std::to_string(index) + " is not held";
        return false;
    }
    // The capture head moves into the checkpoint's segment, which then stays in memory: all of it, not the stretch
    // a seek read back
    if (!EnsureWhole(index))
    {
        error = "checkpoint " + std::to_string(index) + "'s segment cannot be read back from its file";
        return false;
    }
    const TTDEngineCheckpoint& keep = CpAt(index);
    if (cut.branch != 0 || cut.frame != keep.position.frame)
    {
        error = "the cut lies outside checkpoint " + std::to_string(index) + "'s frame";
        return false;
    }
    const TTDMachineTime cutTime = keep.start + cut.tInFrame;

    // The later checkpoints: their change records (the newest ones, in
    // checkpoint order), their full tables, their frames
    const size_t count = _line->cpBase + _line->checkpoints.size();
    size_t firstDropped = _line->changeBase + _line->changes.size();
    for (size_t i = index + 1; i < count; ++i)
        for (const TTDEngineCheckpoint::RegionRefs& r : CpAt(i).regions)
        {
            if (r.changeCount > 0)
                firstDropped = std::min<size_t>(firstDropped, r.firstChange);
            if (r.snapshot)
                _tables->Release(r.snapshot);
        }
    for (size_t k = firstDropped; k < _line->changeBase + _line->changes.size(); ++k)
        _store->Release(ChangeAt(k).id);
    _line->changes.resize(firstDropped - _line->changeBase);
    UncountCheckpoints(*_line, index + 1 - _line->cpBase, _line->checkpoints.size());
    _line->checkpoints.resize(index + 1 - _line->cpBase);
    _line->frames.DropBack(count - index - 1);
    while (_line->segments.back().firstCheckpoint > index)
    {
        ForgetSegment(*_line, _line->segments.back());
        _line->segments.pop_back();
    }

    // What the later checkpoints carried
    for (TTDMediaSlot& slot : _line->mediaSlots)
        while (!slot.changes.empty() && slot.changes.back().first > index)
            slot.changes.pop_back();
    _line->pendingMedia.clear();
    while (_line->configs.size() > 1 && _line->configs.back().frame > keep.position.frame)
        _line->configs.pop_back();
    for (auto& [stream, copies] : _line->streamCopies)
        while (!copies.empty() && copies.back().frame > keep.position.frame)
            copies.pop_back();

    // Records after the cut
    _line->events.DropAfter(cutTime);
    while (!_line->rzxFrames.empty() && _line->rzxFrames.back().second > cutTime)
        _line->rzxFrames.pop_back();
    const TTDTimePoint after{cut.frame, static_cast<uint32_t>(cut.tInFrame + 1)};
    _line->busReads.TruncateTo(_line->busReads.LowerBound(after));
    _line->busWrites.TruncateTo(_line->busWrites.LowerBound(after));
    _line->busVectors.TruncateTo(_line->busVectors.LowerBound(after));
    _line->mediaReads.TruncateTo(_line->mediaReads.CountUpTo(cut.frame, static_cast<uint32_t>(cut.tInFrame)));

    return RebuildHeadFrom(index, error);
}

bool TimeTravelEngine::RebuildHeadFrom(size_t index, std::string& error)
{
    // The head reads this segment from now on, so it stays in memory: all of it, not the stretch a seek read back
    // (a segment the head reads cannot leave memory to be read again for another of its checkpoints)
    if (!EnsureWhole(index))
    {
        error = "checkpoint " + std::to_string(index) + "'s segment cannot be read back from its file";
        return false;
    }
    _headLine = _lineId;
    _headFloor = index;
    for (std::vector<TTDPieceId>& anchors : _anchorId)
        std::fill(anchors.begin(), anchors.end(), TTDPieceStore::kNone);   // their content is not known here
    // Capture continues from the kept checkpoint: every piece's version and
    // content as it was there, the pieces changed since its region's last
    // full table, and that table
    std::vector<TTDPieceId> map;
    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        BuildMap(index, r, map);
        std::copy(map.begin(), map.end(), _live[r].begin());
        std::array<uint8_t, kTTDPieceSize> piece;
        for (uint32_t p = 0; p < map.size(); ++p)
            if (map[p] != TTDPieceStore::kNone)
            {
                if (!_store->Decode(map[p], piece.data()))
                {
                    error = "region " + std::to_string(r) + " piece " + std::to_string(p) + " does not decode";
                    return false;
                }
                _deltaBase.Set(r, p, piece.data());
            }
        size_t s = index;
        while (!HasFullTable(s, r))
            --s;
        _lastSnapshot[r] = RefsOf(s, r)->snapshot;
        for (const uint32_t piece : _sinceSnapshot[r])
            _sinceSnapshotFlag[r][piece] = 0;
        _sinceSnapshot[r].clear();
        for (size_t i = s + 1; i <= index; ++i)
            if (const TTDEngineCheckpoint::RegionRefs* refs = RefsOf(i, r))
                for (uint32_t k = 0; k < refs->changeCount; ++k)
                {
                    const uint32_t piece = ChangeAt(refs->firstChange + k).piece;
                    if (!_sinceSnapshotFlag[r][piece])
                    {
                        _sinceSnapshotFlag[r][piece] = 1;
                        _sinceSnapshot[r].push_back(piece);
                    }
                }
    }
    // Device time fields start new lines (each checkpoint stores its anchors);
    // the next capture lays every device state region out whole once
    for (std::vector<TimeLine>& lines : _timeLines)
        for (TimeLine& line : lines)
            line.valid = false;
    std::fill(_deviceExtent.begin(), _deviceExtent.end(), kExtentUnknown);
    ForgetMemory();
    // A loaded session continues from here too: the capture state is rebuilt
    _readOnly = false;
    return true;
}

/// region <Branch lines>

void TimeTravelEngine::ReleaseLineData(BranchLine& line)
{
    // Change records and full tables each hold their references; releasing them frees what no other line or
    // session sharing the store needs
    for (const PieceChange& c : line.changes)
        _store->Release(c.id);
    for (TTDEngineCheckpoint& cp : line.checkpoints)
        for (const TTDEngineCheckpoint::RegionRefs& r : cp.regions)
            if (r.snapshot)
                _tables->Release(r.snapshot);
    line.changes.clear();
    UncountCheckpoints(line, 0, line.checkpoints.size());
    line.checkpoints.clear();
}

void TimeTravelEngine::HandOverJournals(BranchLine& from, BranchLine& to)
{
    // Recording stays recording, on the new line's end; a replay does not cross lines
    auto port = [](TTDPortJournal& a, TTDPortJournal& b) {
        if (a.GetMode() == TTDPortJournal::Mode::Record)
            b.StartRecording();
        else
            b.Stop();
        a.Stop();
    };
    port(from.busReads, to.busReads);
    port(from.busWrites, to.busWrites);
    port(from.busVectors, to.busVectors);
    if (from.mediaReads.GetMode() == TTDMediaJournal::Mode::Record)
        to.mediaReads.StartRecording();
    else
        to.mediaReads.Stop();
    from.mediaReads.Stop();
}

void TimeTravelEngine::ShrinkJournals(BranchLine& line)
{
    line.busReads.ShrinkOpenBlock();
    line.busWrites.ShrinkOpenBlock();
    line.busVectors.ShrinkOpenBlock();
}

void TimeTravelEngine::ForkCheckpointTables(size_t index, BranchLine& line, TTDEngineCheckpoint& cp)
{
    // Every region's full table (the checkpoint's own, else the last one derived with the changes since: blocks
    // and versions shared, nothing decoded) and the checkpoint's change records, read on the active line
    cp.regions.clear();
    cp.baseline = false;
    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        TTDEngineCheckpoint::RegionRefs refs;
        refs.region = r;
        refs.firstChange = static_cast<uint32_t>(line.changes.size());
        const TTDEngineCheckpoint::RegionRefs* own = RefsOf(index, r);
        if (own)
            for (uint32_t k = 0; k < own->changeCount; ++k)
            {
                const PieceChange& c = ChangeAt(own->firstChange + k);
                _store->AddRef(c.id);
                line.changes.push_back(c);
            }
        refs.changeCount = static_cast<uint32_t>(line.changes.size()) - refs.firstChange;
        if (own && own->snapshot)
        {
            _tables->AddRef(own->snapshot);
            refs.snapshot = own->snapshot;
        }
        else
        {
            size_t s = index;
            while (!HasFullTable(s, r))
                --s;
            TTDRefTables::Table* table = _tables->Derive(RefsOf(s, r)->snapshot);
            for (size_t i = s + 1; i <= index; ++i)
                if (const TTDEngineCheckpoint::RegionRefs* step = RefsOf(i, r))
                    for (uint32_t k = 0; k < step->changeCount; ++k)
                    {
                        const PieceChange& c = ChangeAt(step->firstChange + k);
                        _store->AddRef(c.id);
                        _tables->Set(table, c.piece, c.id);
                    }
            refs.snapshot = table;
        }
        cp.regions.push_back(refs);
    }
}

bool TimeTravelEngine::ImportLineHead(uint32_t parent, uint64_t forkFrame, const TTDPosition& cut, uint32_t wanted,
                                      size_t& index, std::string& error)
{
    if (!_open || !HasLine(parent))
    {
        error = "the branch's parent line is not in the session";
        return false;
    }
    if (wanted < _lines.size() || wanted >= 0xFFFF)
    {
        error = "the branch's line is numbered out of order";
        return false;
    }
    // The parent's checkpoint of the fork frame (one checkpoint per frame)
    const BranchLine& from = *_lines[parent];
    const auto it = std::lower_bound(from.checkpoints.begin(), from.checkpoints.end(), forkFrame,
                                     [](const TTDEngineCheckpoint& c, uint64_t f) { return c.position.frame < f; });
    if (it == from.checkpoints.end() || it->position.frame != forkFrame || cut.frame != forkFrame)
    {
        error = "the branch forks at frame " + std::to_string(forkFrame) + ", which its parent does not hold";
        return false;
    }
    index = from.cpBase + static_cast<size_t>(it - from.checkpoints.begin());
    return true;
}

TimeTravelEngine::BranchLine& TimeTravelEngine::AddImportedLine(uint32_t parent, size_t index, const TTDPosition& cut,
                                                                uint32_t wanted)
{
    auto line = std::make_unique<BranchLine>(_payloads);
    line->parent = parent;
    line->forkIndex = index;
    line->fork = cut;
    line->cpBase = index;
    line->frames.StartAt(index);
    // Media versions up to the fork; the fork checkpoint's own changes come with the branch's records
    line->mediaSlots = _lines[parent]->mediaSlots;
    for (TTDMediaSlot& slot : line->mediaSlots)
        while (!slot.changes.empty() && slot.changes.back().first >= index)
            slot.changes.pop_back();
    while (_lines.size() < wanted)
        _lines.push_back(nullptr);   // the file's branches left out (deleted, damaged)
    // Its journals take the file's records as the trunk's do (OnRead / OnWrite append only while recording): a line
    // made Off dropped every IN / OUT and vector of a loaded branch
    line->busReads.StartRecording();
    line->busWrites.StartRecording();
    line->busVectors.StartRecording();
    line->mediaReads.StartRecording();
    _lines.push_back(std::move(line));
    // The import goes on on the new line
    _line = _lines.back().get();
    _lineId = wanted;
    _readOnly = true;
    return *_line;
}

bool TimeTravelEngine::ImportForkLine(uint32_t parent, uint64_t forkFrame, const TTDPosition& cut,
                                      const TTDEngineCheckpoint& first, uint32_t& lineId, std::string& error)
{
    size_t index = 0;
    if (!ImportLineHead(parent, forkFrame, cut, lineId, index, error))
        return false;
    BranchLine* const active = _line;
    const uint32_t activeId = _lineId;
    _line = _lines[parent].get();
    _lineId = parent;
    TTDEngineCheckpoint cp = CpAt(index);
    auto fresh = std::make_unique<BranchLine>(_payloads);
    ForkCheckpointTables(index, *fresh, cp);
    _line = active;
    _lineId = activeId;
    BranchLine& line = AddImportedLine(parent, index, cut, lineId);
    line.changes = std::move(fresh->changes);
    line.frames.Append(cp.position.frame, cp.start);
    line.segments.push_back(NewSegment(index, 0, cp.position.frame));
    // The file's own copy of the fork checkpoint: the machine as it was (the same as the parent's), the journals
    // counted from the line's start; the records the file gives next
    cp.cpu = first.cpu;
    cp.chipset = first.chipset;
    cp.unclaimedDevices = first.unclaimedDevices;
    cp.busReadCursor = cp.busWriteCursor = cp.busVectorCursor = cp.mediaReadCursor = 0;
    line.checkpoints.push_back(std::move(cp));
    return true;
}

bool TimeTravelEngine::ImportBranchLine(uint32_t parent, uint64_t forkFrame, const TTDPosition& cut, uint32_t& lineId,
                                        std::string& error)
{
    size_t index = 0;
    if (!ImportLineHead(parent, forkFrame, cut, lineId, index, error))
        return false;
    AddImportedLine(parent, index, cut, lineId);
    return true;
}

bool TimeTravelEngine::ForkCopyMatchesParent(uint32_t lineId, std::string& error)
{
    if (!HasLine(lineId) || lineId == 0 || _lines[lineId]->checkpoints.empty())
    {
        error = "the branch has no fork copy";
        return false;
    }
    const BranchLine& line = *_lines[lineId];
    const TTDEngineCheckpoint& copy = line.checkpoints.front();
    BranchLine* const active = _line;
    const uint32_t activeId = _lineId;
    _line = _lines[line.parent].get();
    _lineId = line.parent;
    const size_t index = line.forkIndex;
    bool same = HasCheckpoint(index) && CpAt(index).position.frame == copy.position.frame;
    // The parent's piece table at the fork (its last full table and the changes since), against the copy's
    std::vector<TTDPieceId> ids;
    for (uint32_t r = 0; same && r < _regions.size(); ++r)
    {
        size_t s = index;
        while (!HasFullTable(s, r))
            --s;
        const TTDRefTables::Table* full = RefsOf(s, r)->snapshot;
        ids.assign(_regions[r].pieces, TTDPieceStore::kNone);
        for (uint32_t p = 0; p < _regions[r].pieces; ++p)
            ids[p] = _tables->Get(full, p);
        for (size_t i = s + 1; i <= index; ++i)
            if (const TTDEngineCheckpoint::RegionRefs* step = RefsOf(i, r))
                for (uint32_t k = 0; k < step->changeCount; ++k)
                    ids[ChangeAt(step->firstChange + k).piece] = ChangeAt(step->firstChange + k).id;
        const TTDRefTables::Table* own = nullptr;
        for (const TTDEngineCheckpoint::RegionRefs& refs : copy.regions)
            if (refs.region == r)
                own = refs.snapshot;
        for (uint32_t p = 0; same && p < _regions[r].pieces; ++p)
        {
            const TTDPieceId mine = own ? _tables->Get(own, p) : TTDPieceStore::kNone;
            same = (mine == TTDPieceStore::kNone) == (ids[p] == TTDPieceStore::kNone) &&
                   (mine == TTDPieceStore::kNone || _store->CrcOf(mine) == _store->CrcOf(ids[p]));
        }
    }
    _line = active;
    _lineId = activeId;
    if (!same)
        error = "its fork's copy is not its parent's checkpoint at the fork";
    return same;
}

bool TimeTravelEngine::ForkAt(size_t index, const TTDPosition& cut, uint32_t& lineId, std::string& error)
{
    if (!_open)
    {
        error = "no session";
        return false;
    }
    if (!HasCheckpoint(index))
    {
        error = "checkpoint " + std::to_string(index) + " is not held";
        return false;
    }
    if (!EnsureResident(index))
    {
        error = "checkpoint " + std::to_string(index) + "'s segment cannot be read back from its file";
        return false;
    }
    const TTDEngineCheckpoint& keep = CpAt(index);
    if (cut.frame != keep.position.frame)
    {
        error = "the fork lies outside checkpoint " + std::to_string(index) + "'s frame";
        return false;
    }
    if (_lines.size() >= 0xFFFF)
    {
        error = "the session holds the most lines it can";
        return false;
    }
    const BranchLine& from = *_line;
    const TTDMachineTime cutTime = keep.start + cut.tInFrame;
    auto line = std::make_unique<BranchLine>(_payloads);
    line->parent = _lineId;
    line->forkIndex = index;
    line->fork = cut;
    line->cpBase = index;
    line->frames.StartAt(index);
    line->frames.Append(keep.position.frame, keep.start);
    line->segments.push_back(NewSegment(index, 0, keep.position.frame));

    // The fork checkpoint: every region's full table and its change records
    TTDEngineCheckpoint cp = keep;
    ForkCheckpointTables(index, *line, cp);

    // The fork frame's records up to the cut (records at it stay, as TruncateAfter keeps them)
    const TTDTimePoint after{cut.frame, static_cast<uint32_t>(cut.tInFrame + 1)};
    auto copyPorts = [](const TTDPortJournal& src, uint64_t first, uint64_t last, TTDPortJournal& dst, bool reads) {
        dst.StartRecording();
        TTDPortRecord rec;
        for (uint64_t k = first; k < last; ++k)
            if (src.Get(k, rec))
            {
                if (reads)
                    dst.OnRead(rec.port, rec.value, rec.frame, rec.tInFrame, rec.pc);
                else
                    dst.OnWrite(rec.port, rec.value, rec.frame, rec.tInFrame, rec.pc);
            }
        dst.Stop();
    };
    copyPorts(from.busReads, keep.busReadCursor, from.busReads.LowerBound(after), line->busReads, true);
    copyPorts(from.busWrites, keep.busWriteCursor, from.busWrites.LowerBound(after), line->busWrites, false);
    copyPorts(from.busVectors, keep.busVectorCursor, from.busVectors.LowerBound(after), line->busVectors, true);
    const uint64_t mediaTo = from.mediaReads.CountUpTo(cut.frame, static_cast<uint32_t>(cut.tInFrame));
    for (uint64_t k = keep.mediaReadCursor; k < mediaTo; ++k)
    {
        const TTDMediaJournal::Record& m = from.mediaReads.At(k);
        line->mediaReads.Append(m.frame, m.tInFrame, from.mediaReads.SlotNames()[m.slot], m.lba,
                                from.mediaReads.Bytes(m), m.size);
    }
    cp.busReadCursor = cp.busWriteCursor = cp.busVectorCursor = cp.mediaReadCursor = 0;
    for (size_t k = from.events.CursorAt(keep.start); k < from.events.Count(); ++k)
    {
        TTDEvent ev = from.events.At(k);
        if (ev.machineTime > cutTime)
            break;
        _payloads.AddRef(ev.payload);
        line->events.Append(ev);
    }
    // RZX frames up to the cut (a lookup by RZX frame number reads the active line), the settings in force at the
    // fork, the frame's stream copies
    for (const auto& f : from.rzxFrames)
        if (f.second <= cutTime)
            line->rzxFrames.push_back(f);
    for (const TTDConfigEntry& c : from.configs)
        if (line->configs.empty() || c.frame <= keep.position.frame)
            line->configs.assign(1, c);
    line->mediaSlots = from.mediaSlots;
    for (TTDMediaSlot& slot : line->mediaSlots)
        while (!slot.changes.empty() && slot.changes.back().first > index)
            slot.changes.pop_back();
    for (const auto& [stream, copies] : from.streamCopies)
        for (const FrameStreamCopy_& c : copies)
            if (c.frame == keep.position.frame)
                line->streamCopies[stream].push_back(c);
    line->checkpoints.push_back(std::move(cp));

    HandOverJournals(*_line, *line);
    ShrinkJournals(*_line);
    lineId = static_cast<uint32_t>(_lines.size());
    _lines.push_back(std::move(line));
    _line = _lines.back().get();
    _lineId = lineId;
    return RebuildHeadFrom(index, error);
}

bool TimeTravelEngine::SwitchLine(uint32_t lineId, size_t index, std::string& error)
{
    if (!HasLine(lineId))
    {
        error = "line " + std::to_string(lineId) + " does not exist";
        return false;
    }
    BranchLine& target = *_lines[lineId];
    if (index < target.cpBase || index - target.cpBase >= target.checkpoints.size())
    {
        error = "checkpoint " + std::to_string(index) + " is not on line " + std::to_string(lineId);
        return false;
    }
    if (&target != _line)
    {
        HandOverJournals(*_line, target);
        ShrinkJournals(*_line);
    }
    _line = &target;
    _lineId = lineId;
    return RebuildHeadFrom(index, error);
}

bool TimeTravelEngine::ViewLine(uint32_t lineId)
{
    if (!HasLine(lineId))
        return false;
    if (_lines[lineId].get() != _line)
        HandOverJournals(*_line, *_lines[lineId]);
    _line = _lines[lineId].get();
    _lineId = lineId;
    return true;
}

bool TimeTravelEngine::ReleaseLine(uint32_t lineId, std::string& error)
{
    if (!HasLine(lineId) || lineId == 0)
    {
        error = lineId == 0 ? "the trunk stays" : "line " + std::to_string(lineId) + " does not exist";
        return false;
    }
    if (lineId == _lineId)
    {
        error = "the active line stays";
        return false;
    }
    for (const std::unique_ptr<BranchLine>& other : _lines)
        if (other && other->parent == lineId)
        {
            error = "line " + std::to_string(lineId) + " has lines forking from it";
            return false;
        }
    BranchLine& line = *_lines[lineId];
    ReleaseLineData(line);
    line.events.Clear();
    _lines[lineId].reset();
    return true;
}

/// endregion </Branch lines>

/// region <Two tiers (P3)>

size_t TimeTravelEngine::SegmentEnd(uint32_t line, size_t segment) const
{
    if (!HasLine(line) || segment >= _lines[line]->segments.size())
        return 0;
    const BranchLine& l = *_lines[line];
    return segment + 1 < l.segments.size() ? l.segments[segment + 1].firstCheckpoint : l.cpBase + l.checkpoints.size();
}

uint64_t TimeTravelEngine::SegmentFrameSpan(uint32_t line, size_t segment) const
{
    if (!HasLine(line) || segment >= _lines[line]->segments.size())
        return 0;
    const BranchLine& l = *_lines[line];
    const uint64_t first = l.segments[segment].firstFrame;
    if (segment + 1 < l.segments.size())
        return l.segments[segment + 1].firstFrame - first;
    return l.frames.Empty() ? 0 : l.frames.LastFrame() + 1 - first;
}

size_t TimeTravelEngine::SegmentOf(uint32_t line, size_t index) const
{
    if (!HasLine(line))
        return SIZE_MAX;
    const std::deque<TTDSegmentInfo>& segments = _lines[line]->segments;
    const auto it = std::upper_bound(segments.begin(), segments.end(), index,
                                     [](size_t i, const TTDSegmentInfo& s) { return i < s.firstCheckpoint; });
    if (it == segments.begin())
        return SIZE_MAX;
    return static_cast<size_t>(it - segments.begin()) - 1;
}

bool TimeTravelEngine::SegmentHeldByHead(uint32_t line, size_t segment) const
{
    // The head's versions, its last full tables and its pieces in live memory come from the checkpoint it was built
    // from or the last baseline it captured, and from what it captured since: that segment and every later one
    return _open && !_readOnly && line == _headLine && SegmentEnd(line, segment) > _headFloor;
}

bool TimeTravelEngine::EvictSegment(uint32_t line, size_t segment, std::string& error)
{
    if (!HasLine(line) || segment >= _lines[line]->segments.size())
    {
        error = "no such segment";
        return false;
    }
    BranchLine& l = *_lines[line];
    TTDSegmentInfo& seg = l.segments[segment];
    if (!seg.resident)
        return true;
    if (SegmentHeldByHead(line, segment))
    {
        error = "the capture head reads the segment";
        return false;
    }
    const size_t end = SegmentEnd(line, segment);
    const size_t changeEnd =
        segment + 1 < l.segments.size() ? l.segments[segment + 1].firstChange : l.changeBase + l.changes.size();
    // The change records keep their pieces; their versions go (ids may be given to other versions from now on)
    for (size_t k = seg.firstChange; k < changeEnd; ++k)
    {
        PieceChange& c = l.changes[k - l.changeBase];
        _store->Release(c.id);
        c.id = TTDPieceStore::kNone;
    }
    for (size_t i = seg.firstCheckpoint; i < end; ++i)
        for (TTDEngineCheckpoint::RegionRefs& r : l.checkpoints[i - l.cpBase].regions)
            if (r.snapshot)
            {
                _tables->Release(r.snapshot);
                r.snapshot = nullptr;
                r.evictedTable = true;
            }
    if (seg.readBack)
    {
        seg.readBack = false;
        --l.readBack;
    }
    seg.resident = false;
    seg.residentParts.clear();
    seg.readBackBytes = 0;
    ++l.evicted;
    ForgetMemory();   // an id live memory is known by may stand for other content from now on
    return true;
}

bool TimeTravelEngine::ReadBackSegment(uint32_t line, size_t segment, const TTDSegmentPieces& pieces,
                                       std::string& error, bool prefix, size_t need)
{
    if (!HasLine(line) || segment >= _lines[line]->segments.size())
    {
        error = "no such segment";
        return false;
    }
    BranchLine& l = *_lines[line];
    TTDSegmentInfo& seg = l.segments[segment];
    if (seg.Whole())
        return true;
    // A stretch joins the stretches in memory (their versions stay as they are: a query may hold them); the whole
    // segment or a prefix replaces nothing, so the holder evicts first
    if (seg.resident && !pieces.window)
    {
        error = "a part of the segment is in memory";
        return false;
    }
    const size_t segmentEnd = SegmentEnd(line, segment);
    size_t begin = seg.firstCheckpoint;
    size_t end = segmentEnd;
    if (pieces.window)
    {
        // A stretch: from the checkpoint whose piece table the file gave, which must hold a full table of every
        // region (the later checkpoints' tables derive from it, and a restore's walk back ends there)
        const int64_t at = l.frames.IndexOf(pieces.tableFrame);
        if (at < 0 || size_t(at) < seg.firstCheckpoint || size_t(at) >= segmentEnd ||
            !HoldsFullTables(l.checkpoints[size_t(at) - l.cpBase]))
        {
            error = "the file's piece table of frame " + std::to_string(pieces.tableFrame) +
                    " is at no checkpoint with full tables";
            return false;
        }
        begin = size_t(at);
        prefix = true;
    }
    if (prefix)
    {
        // The checkpoints the pieces reach from the first one (with the ones a stretch in memory holds already,
        // which a stretch that joins them leaves out); the one needed among them
        end = begin;
        while (end < segmentEnd && ((pieces.window && seg.Holds(end)) ||
                                    pieces.byFrame.count(l.checkpoints[end - l.cpBase].position.frame)))
            ++end;
        if (need < begin || need >= end)
        {
            error = "the file's parts read do not reach checkpoint " + std::to_string(need);
            return false;
        }
    }

    // Per checkpoint: the file's versions by (region, piece). Checked whole before anything changes. A checkpoint
    // a stretch in memory holds already keeps its versions and tables (held)
    using Key = uint64_t;
    auto key = [](uint32_t region, uint32_t piece) { return (Key(region) << 32) | piece; };
    // Sorted (key, id) lists, not hash maps: the maps' inserts were a third of a read back (P1.S10 follow-up)
    using Found = std::vector<std::pair<Key, TTDPieceId>>;
    auto lookup = [](const Found& found, Key k) -> const TTDPieceId* {
        const auto at = std::lower_bound(found.begin(), found.end(), k,
                                         [](const std::pair<Key, TTDPieceId>& e, Key v) { return e.first < v; });
        return at != found.end() && at->first == k ? &at->second : nullptr;
    };
    std::vector<Found> byCheckpoint(end - begin);
    std::vector<uint8_t> held(end - begin, 0);
    std::vector<uint8_t> hasTable(_regions.size(), 0);
    for (const TTDImportedChange& c : pieces.table)
        if (c.region >= _regions.size() || c.piece >= _regions[c.region].pieces || c.id == TTDPieceStore::kNone)
        {
            error = "the file's piece table names a piece the session has not";
            return false;
        }
    if (pieces.window && pieces.table.empty() && !seg.Holds(begin))
    {
        error = "the stretch has no piece table and no checkpoint in memory to start from";
        return false;
    }
    for (size_t i = begin; i < end; ++i)
    {
        const TTDEngineCheckpoint& cp = l.checkpoints[i - l.cpBase];
        held[i - begin] = seg.Holds(i) ? 1 : 0;
        if (held[i - begin])
        {
            for (const TTDEngineCheckpoint::RegionRefs& r : cp.regions)
                if (r.snapshot)
                    hasTable[r.region] = 1;
            continue;
        }
        const auto it = pieces.byFrame.find(cp.position.frame);
        if (it == pieces.byFrame.end())
        {
            error = "the file has no checkpoint of frame " + std::to_string(cp.position.frame);
            return false;
        }
        Found& found = byCheckpoint[i - begin];
        found.reserve(it->second.size());
        for (const TTDImportedChange& c : it->second)
            found.emplace_back(key(c.region, c.piece), c.id);
        // A piece listed twice: the later entry counts (as the map's assignment did)
        std::stable_sort(found.begin(), found.end(),
                         [](const std::pair<Key, TTDPieceId>& a, const std::pair<Key, TTDPieceId>& b) { return a.first < b.first; });
        size_t kept = 0;
        for (size_t k = 0; k < found.size(); ++k)
        {
            if (kept > 0 && found[kept - 1].first == found[k].first)
                found[kept - 1] = found[k];
            else
                found[kept++] = found[k];
        }
        found.resize(kept);
        for (const TTDEngineCheckpoint::RegionRefs& r : cp.regions)
        {
            for (uint32_t k = 0; k < r.changeCount; ++k)
                if (!lookup(found, key(r.region, l.changes[r.firstChange + k - l.changeBase].piece)))
                {
                    error = "the file lacks a version of region " + std::to_string(r.region) + " at frame " +
                            std::to_string(cp.position.frame);
                    return false;
                }
            if (r.evictedTable && i != begin && !hasTable[r.region])
            {
                error = "region " + std::to_string(r.region) + " has no full table at its segment's start";
                return false;
            }
            if (r.evictedTable)
                hasTable[r.region] = 1;
        }
    }

    // The change records take the file's versions; the full tables are built as CloseRegion built them: the
    // first from every piece its checkpoint holds (a segment's first: a baseline, or a branch's fork copy, stored
    // whole in the file) or from the file's piece table (a stretch's first), each later one from the one before with
    // the pieces changed since
    std::vector<TTDRefTables::Table*> last(_regions.size(), nullptr);
    std::vector<std::vector<TTDPieceId>> latest(_regions.size());
    std::vector<std::vector<uint32_t>> since(_regions.size());
    std::vector<std::vector<uint8_t>> sinceFlag(_regions.size());
    std::vector<TTDPieceId> used;   // with repeats; counted once below
    auto take = [&](TTDPieceId id) {
        _store->AddRef(id);
        used.push_back(id);
        return id;
    };
    for (size_t i = begin; i < end; ++i)
    {
        TTDEngineCheckpoint& cp = l.checkpoints[i - l.cpBase];
        const Found& found = byCheckpoint[i - begin];
        const bool keep = held[i - begin] != 0;
        for (TTDEngineCheckpoint::RegionRefs& r : cp.regions)
        {
            std::vector<TTDPieceId>& now = latest[r.region];
            std::vector<uint8_t>& flag = sinceFlag[r.region];
            if (now.empty())
            {
                now.assign(_regions[r.region].pieces, TTDPieceStore::kNone);
                flag.assign(_regions[r.region].pieces, 0);
            }
            for (uint32_t k = 0; k < r.changeCount; ++k)
            {
                PieceChange& c = l.changes[r.firstChange + k - l.changeBase];
                if (!keep)
                    c.id = take(*lookup(found, key(r.region, c.piece)));   // checked above
                if (!flag[c.piece])
                {
                    flag[c.piece] = 1;
                    since[r.region].push_back(c.piece);
                }
                now[c.piece] = c.id;
            }
            TTDRefTables::Table* table = nullptr;
            if (keep)
            {
                // In memory already: its table, where it has one, is the one the next tables derive from
                if (!r.snapshot)
                    continue;
                table = r.snapshot;
            }
            else if (!r.evictedTable)
                continue;
            else if (!last[r.region])
            {
                table = _tables->Create(_regions[r.region].pieces, BlockPieces(_regions[r.region]));
                const std::vector<TTDImportedChange>& all =
                    pieces.window ? pieces.table : pieces.byFrame.find(cp.position.frame)->second;
                for (const TTDImportedChange& c : all)
                    if (c.region == r.region && c.piece < _regions[r.region].pieces)
                        _tables->Set(table, c.piece, take(c.id));
            }
            else
            {
                table = _tables->Derive(last[r.region]);
                for (const uint32_t piece : since[r.region])
                    _tables->Set(table, piece, take(now[piece]));
            }
            for (const uint32_t piece : since[r.region])
                flag[piece] = 0;
            since[r.region].clear();
            r.snapshot = table;
            r.evictedTable = false;
            last[r.region] = table;
        }
    }
    std::sort(used.begin(), used.end());
    used.erase(std::unique(used.begin(), used.end()), used.end());
    uint64_t bytes = 0;
    for (const TTDPieceId id : used)
        bytes += _store->PayloadSize(id);
    if (!seg.resident)
    {
        seg.resident = true;
        seg.readBack = true;
        seg.readBackBytes = 0;
        seg.residentParts.clear();
        --l.evicted;
        ++l.readBack;
    }
    seg.readBackBytes += bytes;
    seg.lastUse = ++_useClock;
    // The stretches in memory, ascending and apart; all of the segment: none listed
    if (begin != seg.firstCheckpoint || end != segmentEnd || !seg.residentParts.empty())
    {
        std::vector<std::pair<size_t, size_t>>& parts = seg.residentParts;
        parts.emplace_back(begin, end);
        std::sort(parts.begin(), parts.end());
        size_t out = 0;
        for (size_t k = 1; k < parts.size(); ++k)
        {
            if (parts[k].first <= parts[out].second)
                parts[out].second = std::max(parts[out].second, parts[k].second);
            else
                parts[++out] = parts[k];
        }
        parts.resize(out + 1);
        if (parts.size() == 1 && parts[0].first == seg.firstCheckpoint && parts[0].second == segmentEnd)
            parts.clear();
    }
    return true;
}

bool TimeTravelEngine::ReadBackSegmentFrom(uint32_t line, size_t segment, const ITTDByteSource& source,
                                           std::string& error, size_t upTo)
{
    // Up to a checkpoint: the file's parts to its frame and one more (the next frame's restore, a seek check)
    const bool prefix = upTo != SIZE_MAX && HasLine(line) && segment < _lines[line]->segments.size() &&
                        upTo >= _lines[line]->segments[segment].firstCheckpoint && upTo < SegmentEnd(line, segment) &&
                        upTo >= _lines[line]->cpBase;
    const uint64_t upToFrame = prefix ? _lines[line]->checkpoints[upTo - _lines[line]->cpBase].position.frame : UINT64_MAX;
    TTDSegmentPieces pieces;
    if (!TTDSessionFile::ReadSegmentPieces(source, *_store, pieces, error, upToFrame))
        return false;
    const bool ok = ReadBackSegment(line, segment, pieces, error, prefix, upTo);
    TTDSessionFile::ReleaseSegmentPieces(*_store, pieces);   // the segment holds its own references now
    return ok;
}

bool TimeTravelEngine::HoldsFullTables(const TTDEngineCheckpoint& cp) const
{
    size_t tables = 0;
    for (const TTDEngineCheckpoint::RegionRefs& r : cp.regions)
        tables += r.snapshot != nullptr || r.evictedTable;
    return tables == _regions.size();
}

bool TimeTravelEngine::ReadBackSegmentWindow(uint32_t line, size_t segment, const ITTDByteSource& source,
                                             std::string& error, size_t need)
{
    if (!HasLine(line) || segment >= _lines[line]->segments.size())
    {
        error = "no such segment";
        return false;
    }
    const BranchLine& l = *_lines[line];
    const TTDSegmentInfo& seg = l.segments[segment];
    const size_t segmentEnd = SegmentEnd(line, segment);
    if (need < seg.firstCheckpoint || need >= segmentEnd || need < l.cpBase)
    {
        error = "checkpoint " + std::to_string(need) + " is not of the segment";
        return false;
    }
    if (seg.Holds(need))
        return true;
    // From the last checkpoint with full tables at or before the one needed, to the next one after it: the
    // checkpoint after the one needed is inside (the next frame's restore, a seek check)
    size_t begin = need;
    while (begin > seg.firstCheckpoint && !HoldsFullTables(l.checkpoints[begin - l.cpBase]))
        --begin;
    size_t last = std::min(need + 1, segmentEnd - 1);
    while (last + 1 < segmentEnd && last > begin && !HoldsFullTables(l.checkpoints[last - l.cpBase]))
        ++last;
    // What a stretch in memory holds of it already is not read again (a walk from one stretch into the next: its
    // first checkpoint, with its table, is the last of the one before)
    size_t readFrom = begin, readTo = last;
    while (readFrom < need && seg.Holds(readFrom))
        ++readFrom;
    while (readTo > need && seg.Holds(readTo))
        --readTo;
    TTDSegmentPieces pieces;
    if (!TTDSessionFile::ReadSegmentWindow(source, *_store, pieces, error, l.checkpoints[readFrom - l.cpBase].position.frame,
                                           l.checkpoints[readTo - l.cpBase].position.frame, _windowScratch,
                                           readFrom == begin))
        return false;
    pieces.tableFrame = l.checkpoints[begin - l.cpBase].position.frame;
    const bool ok = ReadBackSegment(line, segment, pieces, error, true, need);
    TTDSessionFile::ReleaseSegmentPieces(*_store, pieces);   // the segment holds its own references now
    return ok;
}

bool TimeTravelEngine::EnsureWhole(size_t index)
{
    const size_t s = SegmentOf(_lineId, index);
    if (s == SIZE_MAX || _line->segments[s].Whole())
        return true;
    return _segmentLoader && _segmentLoader(_lineId, s, SIZE_MAX) && _line->segments[s].Whole();
}

void TimeTravelEngine::SetSegmentReadBack(uint32_t line, size_t segment, bool readBack)
{
    if (!HasLine(line) || segment >= _lines[line]->segments.size())
        return;
    BranchLine& l = *_lines[line];
    TTDSegmentInfo& seg = l.segments[segment];
    if (!seg.resident || seg.readBack == readBack)
        return;
    seg.readBack = readBack;
    if (readBack)
    {
        ++l.readBack;
        seg.lastUse = ++_useClock;
    }
    else
    {
        --l.readBack;
        seg.readBackBytes = 0;
    }
}

size_t TimeTravelEngine::EvictedSegments() const
{
    size_t n = 0;
    for (const std::unique_ptr<BranchLine>& line : _lines)
        if (line)
            n += line->evicted;
    return n;
}

size_t TimeTravelEngine::EvictedCheckpoints() const
{
    size_t n = 0;
    for (uint32_t id = 0; id < _lines.size(); ++id)
        if (_lines[id] && _lines[id]->evicted)
            for (size_t s = 0; s < _lines[id]->segments.size(); ++s)
                if (!_lines[id]->segments[s].resident)
                    n += SegmentEnd(id, s) - _lines[id]->segments[s].firstCheckpoint;
    return n;
}

size_t TimeTravelEngine::ReadBackSegments() const
{
    size_t n = 0;
    for (const std::unique_ptr<BranchLine>& line : _lines)
        if (line)
            n += line->readBack;
    return n;
}

uint64_t TimeTravelEngine::ReadBackBytes() const
{
    uint64_t n = 0;
    for (const std::unique_ptr<BranchLine>& line : _lines)
        if (line && line->readBack)
            for (const TTDSegmentInfo& s : line->segments)
                if (s.readBack)
                    n += s.readBackBytes;
    return n;
}

bool TimeTravelEngine::MakeResident(size_t index)
{
    const size_t s = SegmentOf(_lineId, index);
    if (s == SIZE_MAX)
        return true;
    TTDSegmentInfo& seg = _line->segments[s];
    if (seg.Holds(index))
    {
        if (seg.readBack && seg.lastUse != _useClock)
        {
            seg.lastUse = ++_useClock;   // the most recently used one keeps its stamp: one restore counts once
            ++_readBackHits;
        }
        return true;
    }
    // The loader reads the file into this segment (it may evict others of the cache, never this one): the part
    // holding the checkpoint, or more (the holder's policy)
    return _segmentLoader && _segmentLoader(_lineId, s, index) && _line->segments[s].Holds(index);
}

/// endregion </Two tiers>

void TimeTravelEngine::BuildMap(size_t index, uint32_t region, std::vector<TTDPieceId>& map) const
{
    // A segment that cannot be read back: nothing is known (the callers check EnsureResident first and report it)
    if (!EnsureResident(index))
    {
        map.assign(_regions[region].pieces, TTDPieceStore::kNone);
        return;
    }
    // The nearest full table at or before the checkpoint, then the changes after it
    size_t s = index;
    while (!HasFullTable(s, region))
        --s;
    const TTDRefTables::Table* table = RefsOf(s, region)->snapshot;
    map.resize(table->pieces);
    for (uint32_t p = 0; p < table->pieces; ++p)
        map[p] = _tables->Get(table, p);
    for (size_t i = s + 1; i <= index; ++i)
    {
        const TTDEngineCheckpoint::RegionRefs* refs = RefsOf(i, region);
        if (!refs)
            continue;
        for (uint32_t k = 0; k < refs->changeCount; ++k)
        {
            const PieceChange& c = ChangeAt(refs->firstChange + k);
            map[c.piece] = c.id;
        }
    }
}

TTDRestoreResult TimeTravelEngine::RestoreRegion(size_t index, uint32_t region, uint8_t* out,
                                                 std::vector<uint8_t>* present) const
{
    TTDRestoreResult result;
    if (!HasCheckpoint(index) || region >= _regions.size() || out == nullptr)
    {
        result.status = TTDRestoreStatus::Damaged;
        result.message = "no such checkpoint or region";
        return result;
    }
    if (!EnsureResident(index))
    {
        result.status = TTDRestoreStatus::Damaged;
        result.message = "the checkpoint's segment cannot be read back from its file";
        return result;
    }
    std::vector<TTDPieceId> map;
    BuildMap(index, region, map);
    if (present)
        present->assign(map.size(), 0);
    for (uint32_t p = 0; p < map.size(); ++p)
    {
        if (map[p] == TTDPieceStore::kNone)
            continue;
        if (!_store->Decode(map[p], out + size_t(p) * kTTDPieceSize))
        {
            result.Add(DamageIssue(index, region, p));
            continue;
        }
        if (present)
            (*present)[p] = 1;
    }
    return result;
}

uint32_t TimeTravelEngine::VersionAt(size_t index, uint32_t region, uint32_t piece) const
{
    if (!HasCheckpoint(index) || region >= _regions.size() || piece >= _regions[region].pieces ||
        !EnsureResident(index))
        return kAbsent;
    // The newest record of the piece up to the checkpoint, else the nearest full table's entry
    for (size_t i = index;; --i)
    {
        const TTDEngineCheckpoint::RegionRefs* refs = RefsOf(i, region);
        if (!refs)
            continue;
        for (uint32_t k = refs->changeCount; k-- > 0;)
            if (ChangeAt(refs->firstChange + k).piece == piece)
                return ChangeAt(refs->firstChange + k).id;
        if (refs->snapshot)
            return _tables->Get(refs->snapshot, piece);
    }
}

TTDRestoreResult TimeTravelEngine::RestoreToMemory(size_t index, const TTDWrittenFn& written, TTDRestoreStats* stats,
                                                  const std::vector<uint8_t>* leave)
{
    TTDRestoreResult result;
    if (!HasCheckpoint(index))
    {
        result.status = TTDRestoreStatus::Damaged;
        result.message = "no such checkpoint";
        return result;
    }
    if (!EnsureResident(index))
    {
        result.status = TTDRestoreStatus::Damaged;
        result.message = "the checkpoint's segment cannot be read back from its file";
        return result;
    }
    TTDRestoreStats local;
    const uint64_t linksBefore = _store->GetWork().linksDecoded;
    // The decoded copies stand while no id was given other content
    DecodedMemory& decoded = _decodedMemory;
    if (decoded.pieceSlots.size() != _regions.size() || decoded.generation != _store->ReuseGeneration())
    {
        decoded.generation = _store->ReuseGeneration();
        decoded.pieceSlots.resize(_regions.size());
        std::fill(decoded.ids.begin(), decoded.ids.end(), kUnknown);   // the slots stay, their content goes
    }
    // A piece of memory gets a slot of the decoded copy the first time it is decoded from it; a zero piece needs none
    auto giveSlot = [&decoded](uint32_t r, uint32_t p) {
        uint32_t& slot = decoded.pieceSlots[r][p];
        if (slot != DecodedMemory::kNoSlot)
            return;
        slot = static_cast<uint32_t>(decoded.ids.size());
        decoded.ids.push_back(kUnknown);
        if (decoded.ids.size() > decoded.chunks.size() * DecodedMemory::kChunkPieces)
            decoded.chunks.push_back(std::make_unique<uint8_t[]>(DecodedMemory::kChunkPieces * kTTDPieceSize));
    };
    // The pieces decoded straight into memory, each on its own bytes, its own slot and its own _inMemory entry: they
    // run on the decode pool's threads (a seek far from the last restore decodes megabytes; the work and the bytes
    // are the same in any order). Gathered first, here; their outcomes counted after, in order
    struct PieceJob
    {
        uint32_t r, p;
        TTDPieceId target;
        bool memoryKnown;   ///< memory holds _inMemory[r][p], unwritten: move it along the chain first
        enum Outcome : uint8_t
        {
            Decoded,
            Damaged,
            NeedsSlot   ///< the chain move failed and the copy has no slot yet: done after, on this thread
        } outcome;
    };
    std::vector<PieceJob> jobs;
    std::vector<uint32_t> restoredRegions;
    std::vector<TTDPieceId> map;
    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        const TTDRegionDesc& desc = _regions[r];
        if (!desc.memory && !desc.restorePiece)
            continue;
        if (leave && r < leave->size() && (*leave)[r])
        {
            // Its device's load writes it whole: what it will hold is not a version the engine knows
            std::fill(_inMemory[r].begin(), _inMemory[r].end(), kUnknown);
            continue;
        }
        restoredRegions.push_back(r);
        BuildMap(index, r, map);
        if (decoded.pieceSlots[r].size() != map.size())
            decoded.pieceSlots[r].resize(map.size(), DecodedMemory::kNoSlot);
        uint8_t piece[kTTDPieceSize];
        for (uint32_t p = 0; p < map.size(); ++p)
        {
            const TTDPieceId target = map[p];
            if (target == TTDPieceStore::kNone)
                continue;
            const bool unwritten = !(written && written(r, p));
            if (_inMemory[r][p] == target && unwritten)
            {
                local.piecesSkipped++;
                continue;
            }
            // The last piece of a region whose size is no multiple of 4 KB (the
            // SMUC EEPROM, 2 KB) is decoded aside: only its real bytes reach memory
            const size_t offset = size_t(p) * kTTDPieceSize;
            const bool partial = offset + kTTDPieceSize > desc.bytes;
            if (!desc.restorePiece && !partial)
            {
                // Memory that holds a known version of the same chain moves by the differences between the two (the
                // picture's restore of the frame before a seek's, a replay's next checkpoint: one difference, not the
                // chain; P1.S10 seek tails). Its bytes are unwritten: the written pieces were not skipped above.
                // Memory not known: from the decoded copy (as it is, moved along its chain, or decoded again)
                const bool memoryKnown = _inMemory[r][p] != kUnknown && unwritten;
                if (!memoryKnown && _store->EncodingOf(target) != TTDPieceStore::Encoding::Zero)
                    giveSlot(r, p);
                jobs.push_back({r, p, target, memoryKnown, PieceJob::Decoded});
                continue;
            }
            if (!_store->Decode(target, piece))
            {
                result.Add(DamageIssue(index, r, p));
                _inMemory[r][p] = kUnknown;
                continue;
            }
            if (desc.restorePiece)
                desc.restorePiece(p, piece);
            else
                std::memcpy(desc.memory + offset, piece, desc.bytes - offset);
            _inMemory[r][p] = target;
            local.piecesDecoded++;
        }
    }

    // One piece into memory; `mayGiveSlot` only on this thread (the slots' tables grow)
    auto decodePiece = [this, &decoded, &giveSlot](PieceJob& job, bool mayGiveSlot) {
        uint8_t* dst = _regions[job.r].memory + size_t(job.p) * kTTDPieceSize;
        TTDPieceId& inMemory = _inMemory[job.r][job.p];
        bool damaged = false;
        if (job.memoryKnown && _store->DecodeFrom(job.target, inMemory, dst, damaged))
        {
            inMemory = job.target;
            job.outcome = PieceJob::Decoded;
            return;
        }
        if (_store->EncodingOf(job.target) != TTDPieceStore::Encoding::Zero)
        {
            if (decoded.pieceSlots[job.r][job.p] == DecodedMemory::kNoSlot)
            {
                if (!mayGiveSlot)
                {
                    job.outcome = PieceJob::NeedsSlot;
                    return;
                }
                giveSlot(job.r, job.p);
            }
            const uint32_t slot = decoded.pieceSlots[job.r][job.p];
            TTDPieceId& have = decoded.ids[slot];
            uint8_t* copy = decoded.chunks[slot / DecodedMemory::kChunkPieces].get() +
                            size_t(slot % DecodedMemory::kChunkPieces) * kTTDPieceSize;
            bool copyDamaged = false;
            if (have != job.target && !(have != kUnknown && _store->DecodeFrom(job.target, have, copy, copyDamaged)) &&
                !_store->Decode(job.target, copy))
            {
                have = kUnknown;
                inMemory = kUnknown;
                job.outcome = PieceJob::Damaged;
                return;
            }
            have = job.target;
            std::memcpy(dst, copy, kTTDPieceSize);
            inMemory = job.target;
            job.outcome = PieceJob::Decoded;
            return;
        }
        if (!_store->Decode(job.target, dst))
        {
            inMemory = kUnknown;
            job.outcome = PieceJob::Damaged;
            return;
        }
        inMemory = job.target;
        job.outcome = PieceJob::Decoded;
    };
    const int count = static_cast<int>(jobs.size());
    if (count >= kParallelRestorePieces && HeavyConfiguration())
    {
        if (!_decodePool)
            _decodePool = std::make_unique<ThreadPool>(kRestoreThreads - 1, "ttd-restore");
        const int chunks = std::min(count / (kParallelRestorePieces / 2), 4 * kRestoreThreads);
        _decodePool->ParallelFor(count, chunks, [&jobs, &decodePiece](int begin, int end) {
            for (int i = begin; i < end; ++i)
                decodePiece(jobs[size_t(i)], false);
        });
    }
    else
        for (PieceJob& job : jobs)
            decodePiece(job, true);
    for (PieceJob& job : jobs)
    {
        if (job.outcome == PieceJob::NeedsSlot)
            decodePiece(job, true);
        if (job.outcome == PieceJob::Damaged)
            result.Add(DamageIssue(index, job.r, job.p));
        else
            local.piecesDecoded++;
    }
    for (uint32_t r : restoredRegions)
        if (_regions[r].onRestored)
            _regions[r].onRestored();
    local.linksDecoded = _store->GetWork().linksDecoded - linksBefore;
    if (stats)
        *stats = local;
    return result;
}

bool TimeTravelEngine::HeavyConfiguration() const
{
    uint64_t bytes = 0;
    for (const TTDRegionDesc& desc : _regions)
        if (desc.memory || desc.restorePiece)
            bytes += desc.bytes;
    return bytes >= kParallelRestoreBytes;
}

void TimeTravelEngine::ForgetMemory()
{
    for (auto& m : _inMemory)
        std::fill(m.begin(), m.end(), kUnknown);
}

/// endregion </Restore>

size_t TimeTravelEngine::ReferenceBytes() const
{
    size_t perCheckpoint = 0;
    for (const TTDEngineCheckpoint& cp : _line->checkpoints)
        perCheckpoint += cp.regions.size() * sizeof(TTDEngineCheckpoint::RegionRefs);
    return _line->changes.size() * sizeof(PieceChange) + _tables->HeapBytes() + perCheckpoint;
}

namespace
{
// A heap block is at least 16 bytes and a multiple of 16 on the common
// allocators: the small per-checkpoint vectors are counted as allocated
size_t HeapBlock(size_t bytes)
{
    return bytes ? (bytes + 15) & ~size_t(15) : 0;
}
size_t RegionHeap(const TTDEngineCheckpoint& cp)
{
    return HeapBlock(cp.regions.capacity() * sizeof(cp.regions[0]));
}
size_t DeviceHeap(const TTDEngineCheckpoint& cp)
{
    return HeapBlock(cp.unclaimedDevices.capacity());
}
}  // namespace

void TimeTravelEngine::UncountCheckpoints(BranchLine& line, size_t from, size_t to)
{
    // Only what was counted; the count stays a prefix (drops are at the front or the back)
    to = std::min(to, line.heapCounted);
    for (size_t i = from; i < to; ++i)
    {
        line.heapRegions -= RegionHeap(line.checkpoints[i]);
        line.heapDevices -= DeviceHeap(line.checkpoints[i]);
    }
    if (from == 0)
        line.heapCounted -= to;
    else if (from < line.heapCounted)
        line.heapCounted = from;
}

TTDEngineHeapBreakdown TimeTravelEngine::HeapBreakdown() const
{
    TTDEngineHeapBreakdown h;
    h.pieceVersions = _store->VersionTableBytes();
    h.piecePayload = _store->PayloadBytes();
    h.arenaSlack = _store->ArenaBytes() - _store->PayloadBytes();
    h.deltaBase = _deltaBase.HeapBytes() + _anchorBase.HeapBytes();
    for (const std::vector<TTDPieceId>& anchors : _anchorId)
        h.deltaBase += anchors.capacity() * sizeof(TTDPieceId);
    h.referenceTables = _tables->HeapBytes();
    for (size_t r = 0; r < _live.size(); ++r)
        h.referenceTables += _live[r].capacity() * sizeof(TTDPieceId) + _sinceSnapshot[r].capacity() * sizeof(uint32_t) +
                             _sinceSnapshotFlag[r].capacity();
    h.eventLog = _payloads.HeapBytes();
    size_t& b = h.bookkeeping;
    // Every line's own parts, not just the viewed one's: a loaded file of 50 branches held 40 MB in the others
    for (const std::unique_ptr<BranchLine>& held : _lines)
    {
        if (!held)
            continue;   // a released line keeps its slot, empty
        const BranchLine& line = *held;
        h.referenceTables += line.changes.capacity() * sizeof(PieceChange);
#ifdef _LIBCPP_VERSION
        // libc++ keeps a deque of elements over 256 bytes in blocks of 16, one
        // block ahead of the last element
        h.checkpoints += (line.checkpoints.size() / 16 + 1) * 16 * sizeof(TTDEngineCheckpoint);
#else
        h.checkpoints += line.checkpoints.size() * sizeof(TTDEngineCheckpoint);
#endif
        // The checkpoints appended since the last breakdown join the sums (a seek publishes one: walking the whole
        // history there grew with the session, 5 ms at 240,000 frames in the P1.S10 soak)
        for (size_t i = line.heapCounted; i < line.checkpoints.size(); ++i)
        {
            line.heapRegions += RegionHeap(line.checkpoints[i]);
            line.heapDevices += DeviceHeap(line.checkpoints[i]);
        }
        line.heapCounted = line.checkpoints.size();
        h.checkpoints += line.heapRegions;
        h.deviceBlobs += line.heapDevices;
        h.frameTable += line.frames.HeapBytes();
        h.eventLog +=
            line.events.Events().capacity() * sizeof(TTDEvent) + line.rzxFrames.capacity() * sizeof(line.rzxFrames[0]);
        h.portReads += line.busReads.HeapBytes() - line.busReads.CompressedSlackBytes();
        h.portWrites += line.busWrites.HeapBytes() - line.busWrites.CompressedSlackBytes();
        h.portJournalSlack += line.busReads.CompressedSlackBytes() + line.busWrites.CompressedSlackBytes();
        h.mediaReads += line.mediaReads.HeapBytes();
        h.busVectors += line.busVectors.HeapBytes();
        h.writeJournal += line.writes.HeapBytes();
        for (const auto& [stream, copies] : line.streamCopies)
            for (const FrameStreamCopy_& c : copies)
                h.frameStreams += c.bytes.capacity() + sizeof(c);
        for (const TTDConfigEntry& e : line.configs)
            for (const TTDConfigField& f : e.fingerprint.fields)
                b += sizeof(f) + f.name.capacity();
        b += line.configs.capacity() * sizeof(TTDConfigEntry);
        for (const TTDMediaSlot& m : line.mediaSlots)
            b += sizeof(m) + m.slot.capacity() + m.format.capacity() + m.changes.capacity() * sizeof(m.changes[0]);
        b += line.segments.size() * sizeof(TTDSegmentInfo);
    }

    b += _regions.capacity() * sizeof(TTDRegionDesc);
    for (const TTDRegionDesc& r : _regions)
        b += r.name.capacity() + r.ownerInstance.capacity();
    b += _inMemory.capacity() * sizeof(_inMemory[0]) + _live.capacity() * sizeof(_live[0]) +
         _sinceSnapshot.capacity() * sizeof(_sinceSnapshot[0]) + _sinceSnapshotFlag.capacity() * sizeof(_sinceSnapshotFlag[0]);
    for (const auto& v : _inMemory)
        b += v.capacity() * sizeof(TTDPieceId);
    for (const auto& regionSlots : _decodedMemory.pieceSlots)
        b += regionSlots.capacity() * sizeof(uint32_t);
    b += _decodedMemory.ids.capacity() * sizeof(TTDPieceId) + _decodedMemory.chunks.capacity() * sizeof(void*) +
         _decodedMemory.chunks.size() * DecodedMemory::kChunkPieces * kTTDPieceSize;
    for (const auto& v : _deviceScratch)
        b += v.capacity();
    b += _deviceScratch.capacity() * sizeof(_deviceScratch[0]);
    for (const auto& v : _timeLines)
        b += v.capacity() * sizeof(TimeLine);
    for (const auto& v : _timeFields)
        b += v.capacity() * sizeof(TTDTimeField);
    b += _timeLines.capacity() * sizeof(_timeLines[0]) + _timeFields.capacity() * sizeof(_timeFields[0]);
    b += (_regionPayload.capacity() + _regionVersions.capacity()) * sizeof(uint64_t) +
         _lastSnapshot.capacity() * sizeof(void*) + _offeredByRegion.capacity() * sizeof(uint32_t);
    b += _syncMisses.capacity() * sizeof(TTDSyncMiss);
    return h;
}

int32_t TimeTravelEngine::DeviceIndex(const TTDDeviceKey& key) const
{
    const std::vector<TTDDeviceEntry>& entries = _devices.Entries();
    for (size_t k = 0; k < entries.size(); ++k)
        if (entries[k].descriptor.Key() == key)
            return static_cast<int32_t>(k);
    return -1;
}

int32_t TimeTravelEngine::DeviceIndexOfV1Id(uint8_t v1Id) const
{
    if (v1Id == static_cast<uint8_t>(PeripheralId::None))
        return -1;
    const std::vector<TTDDeviceEntry>& entries = _devices.Entries();
    for (size_t k = 0; k < entries.size(); ++k)
        if (static_cast<uint8_t>(entries[k].descriptor.legacyId) == v1Id)
            return static_cast<int32_t>(k);
    return -1;
}

bool TimeTravelEngine::DeviceState(size_t index, const TTDDeviceKey& key, std::vector<uint8_t>& out) const
{
    out.clear();
    const int32_t device = DeviceIndex(key);
    return device >= 0 && ReadDeviceState(index, static_cast<uint32_t>(device), out) == DeviceStateRead::Ok;
}

bool TimeTravelEngine::DeviceStateOfV1Id(size_t index, uint8_t v1Id, std::vector<uint8_t>& out) const
{
    out.clear();
    const int32_t device = DeviceIndexOfV1Id(v1Id);
    return device >= 0 && ReadDeviceState(index, static_cast<uint32_t>(device), out) == DeviceStateRead::Ok;
}

TimeTravelEngine::DeviceStateRead TimeTravelEngine::ReadDeviceState(size_t index, uint32_t device,
                                                                    std::vector<uint8_t>& out,
                                                                    uint32_t* damagedPiece,
                                                                    DecodedState* decoded) const
{
    out.clear();
    const int32_t r = device < _deviceRegion.size() ? _deviceRegion[device] : -1;
    if (r < 0 || !HasCheckpoint(index))
        return DeviceStateRead::Missing;
    if (!EnsureResident(index))
    {
        if (damagedPiece)
            *damagedPiece = 0;
        return DeviceStateRead::Damaged;
    }
    const TTDRegionDesc& desc = _regions[static_cast<size_t>(r)];
    std::vector<TTDPieceId> map;
    BuildMap(index, static_cast<uint32_t>(r), map);
    std::vector<uint8_t> bytes;
    CoverPieces(static_cast<uint32_t>(r), bytes, std::max<uint32_t>(PiecesHeld(map), 1));
    const bool fixedSize = static_cast<size_t>(r) >= _growsWithState.size() || !_growsWithState[static_cast<size_t>(r)];
    if (decoded && fixedSize && bytes.size() >= map.size() * kTTDPieceSize)
    {
        // The pieces held from the last read stand while their ids do and no id was given other content since
        const uint64_t generation = _store->ReuseGeneration();
        if (decoded->generation != generation || decoded->store != _store.get() || decoded->ids.size() != map.size() ||
            decoded->bytes.size() != bytes.size())
        {
            decoded->generation = generation;
            decoded->store = _store.get();
            decoded->ids.assign(map.size(), kUnknown);
            decoded->bytes.assign(bytes.size(), 0);
        }
        for (uint32_t p = 0; p < map.size(); ++p)
        {
            if (decoded->ids[p] == map[p])
                continue;
            uint8_t* piece = decoded->bytes.data() + size_t(p) * kTTDPieceSize;
            if (map[p] == TTDPieceStore::kNone)
                std::memset(piece, 0, kTTDPieceSize);
            else if (!_store->Decode(map[p], piece))
            {
                decoded->ids[p] = kUnknown;
                if (damagedPiece)
                    *damagedPiece = p;
                return DeviceStateRead::Damaged;
            }
            decoded->ids[p] = map[p];
        }
        std::memcpy(bytes.data(), decoded->bytes.data(), bytes.size());
    }
    else
        for (uint32_t p = 0; p < map.size(); ++p)
            if (map[p] != TTDPieceStore::kNone && !_store->Decode(map[p], bytes.data() + size_t(p) * kTTDPieceSize))
            {
                if (damagedPiece)
                    *damagedPiece = p;
                return DeviceStateRead::Damaged;
            }
    const std::vector<TTDTimeField>& fields = _timeFields[static_cast<size_t>(r)];
    const size_t anchors = desc.bytes - fields.size() * kTimeAnchorBytes;
    uint32_t length = 0;
    std::memcpy(&length, bytes.data(), 4);
    if (length == 0 || length + 4 > anchors)
        return DeviceStateRead::Missing;
    // Time fields back from their line: anchor + (frame - anchor frame) x step + residual
    const uint64_t frame = CpAt(index).position.frame;
    for (size_t f = 0; f < fields.size(); ++f)
    {
        const TTDTimeField& tf = fields[f];
        if (static_cast<uint32_t>(tf.offset + tf.width) > length)
            continue;
        uint64_t value = 0, from = 0, step = 0;
        const uint8_t* anchor = bytes.data() + anchors + f * kTimeAnchorBytes;
        std::memcpy(&value, anchor, 8);
        std::memcpy(&from, anchor + 8, 8);
        std::memcpy(&step, anchor + 16, 8);
        uint8_t* at = bytes.data() + 4 + tf.offset;
        WriteLE(at, tf.width, (value + (frame - from) * step + ReadLE(at, tf.width)) & WidthMask(tf.width));
    }
    if (bytes.size() < 4 + size_t(length))
        bytes.resize(4 + size_t(length));   // a growing state whose last pieces are zero
    out.assign(bytes.begin() + 4, bytes.begin() + 4 + length);
    return DeviceStateRead::Ok;
}

void TimeTravelEngine::CoverPieces(uint32_t region, std::vector<uint8_t>& v, uint32_t pieces) const
{
    const size_t whole = size_t(_regions[region].pieces) * kTTDPieceSize;
    if (region >= _growsWithState.size() || !_growsWithState[region])
    {
        if (v.size() < whole)
            v.assign(whole, 0);
        return;
    }
    const size_t need = std::min(whole, size_t(pieces) * kTTDPieceSize);
    if (v.size() < need)
    {
        v.reserve(need);
        v.resize(need, 0);
    }
}

const TTDDeviceEntry* TimeTravelEngine::DeviceOfRegion(uint32_t region) const
{
    const std::vector<TTDDeviceEntry>& entries = _devices.Entries();
    for (size_t k = 0; k < entries.size() && k < _deviceRegion.size(); ++k)
        if (_deviceRegion[k] == static_cast<int32_t>(region))
            return &entries[k];
    return nullptr;
}

TTDRestoreIssue TimeTravelEngine::DamageIssue(size_t index, uint32_t region, uint32_t piece) const
{
    // The neighbouring checkpoints whose version of the piece fails too: the
    // same version, or a difference that depends on it (decoded once per version)
    std::vector<uint8_t> scratch(kTTDPieceSize);
    auto fails = [&](size_t i, uint32_t& lastId, bool& lastFails) {
        // Only the checkpoints in memory: reading a neighbour's part of the segment back would replace the versions
        // the restore that reports this is working with
        if (_line->evicted != 0 || _line->readBack != 0)
        {
            const size_t s = SegmentOf(_lineId, i);
            if (s != SIZE_MAX && !_line->segments[s].Holds(i))
                return false;
        }
        const uint32_t id = VersionAt(i, region, piece);
        if (id != lastId)
        {
            lastId = id;
            lastFails = id != kAbsent && !_store->Decode(id, scratch.data());
        }
        return lastFails;
    };
    size_t first = index, last = index;
    uint32_t id = kAbsent;
    bool bad = false;
    while (first > _line->cpBase && fails(first - 1, id, bad))
        --first;
    id = kAbsent;
    bad = false;
    while (HasCheckpoint(last + 1) && fails(last + 1, id, bad))
        ++last;

    TTDRestoreIssue issue;
    issue.kind = TTDRestoreIssueKind::DataDamaged;
    issue.severity = TTDRestoreStatus::Damaged;
    issue.firstFrame = CpAt(first).position.frame;
    issue.lastFrame = CpAt(last).position.frame;
    const std::string frames = " (frames " + std::to_string(issue.firstFrame) + "-" + std::to_string(issue.lastFrame) + ")";
    if (const TTDDeviceEntry* e = DeviceOfRegion(region))
    {
        issue.device = e->descriptor.Key();
        issue.detail = "stored state failed its integrity check" + frames;
    }
    else
        issue.detail = "piece " + std::to_string(piece) + " of region '" + _regions[region].name +
                       "' failed its integrity check" + frames;
    return issue;
}

TTDRestoreResult TimeTravelEngine::CheckSession() const
{
    TTDRestoreResult result;
    size_t unlisted = 0;
    auto add = [&](TTDRestoreIssue issue) {
        if (result.issues.size() < 64)
            result.Add(std::move(issue));
        else
        {
            if (static_cast<uint8_t>(issue.severity) > static_cast<uint8_t>(result.status))
                result.status = issue.severity;
            ++unlisted;
        }
    };
    if (_line->checkpoints.empty())
        return result;
    const size_t count = _line->cpBase + _line->checkpoints.size();
    std::vector<uint8_t> scratch(kTTDPieceSize);
    std::unordered_map<TTDPieceId, bool> decodes;   // version -> decodes (each checked once)
    auto ok = [&](TTDPieceId id) {
        if (id == TTDPieceStore::kNone)
            return true;
        auto it = decodes.find(id);
        if (it != decodes.end())
            return it->second;
        return decodes[id] = _store->Decode(id, scratch.data());
    };
    auto frameOf = [&](size_t i) { return CpAt(i).position.frame; };

    for (uint32_t r = 0; r < _regions.size(); ++r)
    {
        const TTDDeviceEntry* device = DeviceOfRegion(r);
        std::vector<TTDPieceId> map;
        BuildMap(_line->cpBase, r, map);
        std::vector<int64_t> damagedFrom(map.size(), -1);
        int64_t missingFrom = -1;   // a device region: checkpoints whose state length is 0
        auto close = [&](uint32_t p, size_t lastIndex) {
            TTDRestoreIssue issue = DamageIssue(static_cast<size_t>(damagedFrom[p]), r, p);
            issue.firstFrame = frameOf(static_cast<size_t>(damagedFrom[p]));
            issue.lastFrame = frameOf(lastIndex);
            add(std::move(issue));
            damagedFrom[p] = -1;
        };
        auto lengthIsZero = [&]() {
            if (map.empty() || map[0] == TTDPieceStore::kNone || !ok(map[0]))
                return false;
            _store->Decode(map[0], scratch.data());
            uint32_t length = 0;
            std::memcpy(&length, scratch.data(), 4);
            return length == 0;
        };
        auto closeMissing = [&](size_t lastIndex) {
            TTDRestoreIssue issue;
            issue.kind = TTDRestoreIssueKind::DeviceMissingState;
            issue.device = device->descriptor.Key();
            issue.firstFrame = frameOf(static_cast<size_t>(missingFrom));
            issue.lastFrame = frameOf(lastIndex);
            issue.detail = "no state in frames " + std::to_string(issue.firstFrame) + "-" + std::to_string(issue.lastFrame);
            add(std::move(issue));
            missingFrom = -1;
        };
        for (uint32_t p = 0; p < map.size(); ++p)
            if (!ok(map[p]))
                damagedFrom[p] = static_cast<int64_t>(_line->cpBase);
        if (device && lengthIsZero())
            missingFrom = static_cast<int64_t>(_line->cpBase);
        for (size_t i = _line->cpBase + 1; i < count; ++i)
        {
            const TTDEngineCheckpoint::RegionRefs* refs = RefsOf(i, r);
            if (!refs || refs->changeCount == 0)
                continue;
            for (uint32_t k = 0; k < refs->changeCount; ++k)
            {
                const PieceChange& c = ChangeAt(refs->firstChange + k);
                map[c.piece] = c.id;
                const bool bad = !ok(c.id);
                if (bad && damagedFrom[c.piece] < 0)
                    damagedFrom[c.piece] = static_cast<int64_t>(i);
                else if (!bad && damagedFrom[c.piece] >= 0)
                    close(c.piece, i - 1);
            }
            if (device)
            {
                const bool zero = lengthIsZero();
                if (zero && missingFrom < 0)
                    missingFrom = static_cast<int64_t>(i);
                else if (!zero && missingFrom >= 0)
                    closeMissing(i - 1);
            }
        }
        for (uint32_t p = 0; p < map.size(); ++p)
            if (damagedFrom[p] >= 0)
                close(p, count - 1);
        if (device && missingFrom >= 0)
            closeMissing(count - 1);
    }

    // State recorded for devices this machine lacks
    std::array<bool, 256> unclaimed{};
    for (const TTDEngineCheckpoint& cp : _line->checkpoints)
        for (uint8_t id : cp.unclaimedDevices)
            unclaimed[id] = true;
    for (uint32_t id = 0; id < 256; ++id)
        if (unclaimed[id])
        {
            TTDRestoreIssue issue;
            issue.kind = TTDRestoreIssueKind::DeviceNotPresent;
            issue.device.type = static_cast<TTDDeviceType>(id);
            issue.device.instance = "device " + std::to_string(id);
            issue.detail = "state recorded for a device this machine does not have";
            add(std::move(issue));
        }
    // Firmware the live devices run against the recorded one
    for (const TTDDeviceEntry& e : _devices.Entries())
        if (e.device && e.device->TTDDescribe().firmwareFingerprint != e.descriptor.firmwareFingerprint)
        {
            TTDRestoreIssue issue;
            issue.kind = TTDRestoreIssueKind::FirmwareDiffers;
            issue.severity = TTDRestoreStatus::NotBitExact;
            issue.device = e.descriptor.Key();
            issue.detail = "recorded with another firmware image";
            add(std::move(issue));
        }
    if (unlisted > 0)
        result.message += "; " + std::to_string(unlisted) + " more issue(s) not listed";
    return result;
}

TTDRestoreResult TimeTravelEngine::RestoreDevices(size_t index, const TTDRestoreContext& context)
{
    TTDRestoreResult result;
    const TTDEngineCheckpoint* cp = Checkpoint(index);
    if (!cp)
    {
        result.status = TTDRestoreStatus::Degraded;
        result.message = "no checkpoint " + std::to_string(index);
        return result;
    }
    const std::vector<TTDDeviceEntry>& entries = _devices.Entries();
    for (uint32_t i : _devices.RestoreOrder())
    {
        const TTDDeviceEntry& e = entries[i];
        const TTDDeviceDescriptor& d = e.descriptor;
        if (!e.device)
            continue;
        TTDRestoreIssue issue;
        issue.device = d.Key();
        std::vector<uint8_t> state;
        uint32_t damagedPiece = 0;
        if (_decodedStates.size() != entries.size())
            _decodedStates.assign(entries.size(), DecodedState{});
        const DeviceStateRead read = ReadDeviceState(index, i, state, &damagedPiece, &_decodedStates[i]);
        if (read == DeviceStateRead::Damaged)
        {
            TTDRestoreIssue damage = DamageIssue(index, static_cast<uint32_t>(_deviceRegion[i]), damagedPiece);
            damage.action = TTDLiveStateAction::KeptLive;
            damage.detail += ", kept its live state";
            result.Add(damage);
            continue;
        }
        if (read != DeviceStateRead::Ok || state.empty())
        {
            issue.kind = TTDRestoreIssueKind::DeviceMissingState;
            issue.action = TTDLiveStateAction::KeptLive;
            issue.detail = "no state at this position, kept its live state";
            result.Add(issue);
            continue;
        }
        bool loaded = false;
        if (e.withoutRegions)
            loaded = !state.empty() && e.withoutRegions->TTDLoadStateWithoutRegions(state.data(), state.size());
        else if (d.variableSize ? (!state.empty() && state.size() <= d.stateSize) : state.size() == d.stateSize)
        {
            e.device->TTDLoadState(state.data());
            loaded = true;
        }
        if (!loaded)
        {
            issue.kind = TTDRestoreIssueKind::SizeMismatch;
            issue.action = TTDLiveStateAction::KeptLive;
            issue.detail = "stored state of " + std::to_string(state.size()) + " bytes does not fit (" +
                           std::to_string(d.stateSize) + ")";
            result.Add(issue);
            continue;
        }
        std::string diverged;
        if (e.withoutRegions && e.withoutRegions->TTDLoadDiverged(diverged))
        {
            TTDRestoreIssue replay = issue;
            replay.kind = TTDRestoreIssueKind::ReplayDiverged;
            replay.severity = TTDRestoreStatus::NotBitExact;
            replay.detail = "computed again from its keyframe, it did not reach the recorded state: " + diverged;
            result.Add(replay);
        }
        // Restored exactly; a replay from here may still differ when the firmware does
        const uint64_t live = e.device->TTDDescribe().firmwareFingerprint;
        if (live != d.firmwareFingerprint)
        {
            issue.kind = TTDRestoreIssueKind::FirmwareDiffers;
            issue.severity = TTDRestoreStatus::NotBitExact;
            issue.detail = "recorded with another firmware image";
            result.Add(issue);
        }
    }
    // (an id is unclaimed when the session's table has no device for it: blobs fed by legacy id)
    for (const uint8_t id : cp->unclaimedDevices)
        if (DeviceIndexOfV1Id(id) < 0)
        {
            TTDRestoreIssue issue;
            issue.kind = TTDRestoreIssueKind::DeviceNotPresent;
            issue.device.type = static_cast<TTDDeviceType>(id);
            issue.device.instance = "device " + std::to_string(id);
            issue.detail = "state recorded for a device this machine does not have";
            result.Add(issue);
        }
    for (uint32_t i : _devices.RestoreOrder())
        if (entries[i].device)
            entries[i].device->TTDAfterRestore(context);
    // FR-19 after a restore: a device that runs behind the CPU stands at the
    // restored boundary once its after-restore work is done
    for (uint32_t i : _devices.RestoreOrder())
    {
        const TTDDeviceEntry& e = entries[i];
        int64_t offset = 0;
        if (!e.descriptor.runsBehindCpu || !e.device || e.device->TTDSyncedTime(offset))
            continue;
        TTDRestoreIssue issue;
        issue.kind = TTDRestoreIssueKind::AfterRestoreFailed;
        issue.device = e.descriptor.Key();
        issue.detail = "its clock is not at the restored frame boundary (" + std::to_string(offset) +
                       " from the frame start)";
        result.Add(issue);
    }
    return result;
}

}  // namespace ttd
