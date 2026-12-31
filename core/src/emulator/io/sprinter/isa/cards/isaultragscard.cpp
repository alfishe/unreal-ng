#include "emulator/io/sprinter/isa/cards/isaultragscard.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "common/unicodehelper.h"
#include "debugger/ttd/ttdserializable.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/media/mediamanager.h"
#include "emulator/media/medium.h"
#include "emulator/platform.h"
#include "emulator/sound/soundmanager.h"

namespace sprinterisa
{
namespace
{
constexpr uint16_t kConfigFirst = 0x1D0;
constexpr uint16_t kOplFirst = 0x388;
/// A fixed boot session id (the firmware takes a random one): a replay answers INFO the same
constexpr uint64_t kSessionId = 0x554C5447535F3031ULL;
/// Frames the card may hold before the mixer drops the excess (host-side drift, unheard turbo frames)
constexpr uint32_t kMaxBuffered = 2048;
constexpr uint32_t kKeepBuffered = 512;

std::string Hex(unsigned value, int digits)
{
    char text[16];
    std::snprintf(text, sizeof(text), "#%0*X", digits, value);
    return text;
}

const char* MusicStateName(uint8_t state)
{
    static const char* const kNames[] = {"none", "playing", "paused", "ended", "failed"};
    return state < 5 ? kNames[state] : "unknown";
}

const char* MediaFormatName(uint8_t format)
{
    static const char* const kNames[] = {"", "MP3", "FLAC"};
    return format < 3 ? kNames[format] : "unknown";
}

std::string FromCp866(const char* text, size_t size)
{
    std::string out;
    for (size_t i = 0; i < size && text[i]; ++i)
        UnicodeHelper::AppendUtf8(out, UnicodeHelper::FromCodePage(CodePage::Cp866, static_cast<uint8_t>(text[i])));
    return out;
}
}  // namespace

IsaUltraGsCard::IsaUltraGsCard(EmulatorContext* context, uint16_t base, bool gsAliases, UltraGsBoardKind board,
                               bool stockFirmware)
    : _context(context), _base(base), _gsAliases(gsAliases), _psram(new uint8_t[ULTRAGS_PSRAM_BYTES]()), _board(board)
{
    UltraGsConfig config{};
    config.basePort = base;
    config.mainVolume = 100;
    config.oplVolume = 100;
    config.gsAliases = gsAliases;
    config.sessionId = kSessionId;
    config.board = board == UltraGsBoardKind::PicoMem ? UltraGsBoardPicoMem : UltraGsBoardPicoGus;
    config.noMedia = stockFirmware;
    _card = UltraGsCreate(&config, _psram.get());

    UltraGsStatus status{};
    GetStatus(status);
    _base = status.basePort;   // an invalid base falls back to #2A0, as on the card

    _psramTracker.Bind(_psram.get(), ULTRAGS_PSRAM_BYTES);
    if (_context && _context->pSoundManager)
    {
        _context->pSoundManager->attachSlotCard(this);
        _audioAttached = true;
    }

    if (board == UltraGsBoardKind::PicoMem)
        AddDrive(ULTRAGS_UNIT_SD, true);
    else
    {
        AddDrive(0, false);
        AddDrive(1, true);
    }
}

IsaUltraGsCard::~IsaUltraGsCard()
{
    Detach();
    UltraGsDestroy(_card);
}

void IsaUltraGsCard::Detach()
{
    // The media are parked with the manager until a card with these drives returns
    if (_drivesRegistered && _context && _context->pMediaManager)
        for (const auto& drive : _drives)
            _context->pMediaManager->UnregisterSlot(drive->Descriptor().id);
    _drivesRegistered = false;
    if (_audioAttached && _context && _context->pSoundManager)
        _context->pSoundManager->detachSlotCard(this);
    _audioAttached = false;
}

/// region <Drives>

void IsaUltraGsCard::AddDrive(unsigned unit, bool sd)
{
    if (!UltraGsHasUnit(_card, unit))
        return;   // the stock firmware
    SlotDescriptor d;
    const std::string id = sd ? "sd.ultrags" : "usb.ultrags";
    MediaManager* manager = _context ? _context->pMediaManager : nullptr;
    // A second Ultra GS in the machine: usb.ultrags2, sd.ultrags2
    d.id = manager && manager->HasSlot(id) ? id + "2" : id;
    d.kind = MediaKind::Block;
    d.label = !sd ? "USB stick (Ultra GS)"
              : unit == ULTRAGS_UNIT_SD ? "SD card (Ultra GS)"
                                        : "SD card in a USB reader (Ultra GS)";
    d.removable = true;
    d.swapDelayMs = 500;
    d.acceptsFolder = true;
    d.defaultAccess = AccessMode::Session;   // the firmware has no write command
    d.defaultFs = FatType::Fat32;
    d.fsCompatibility = {FatType::Fat16, FatType::Fat32};   // FatFs with exFAT: FAT12 / 16 / 32 and exFAT images
    d.hasCardDetect = true;
    d.tags = {sd ? "sd" : "usb", "ultrags", "isa"};
    if (!sd)
        d.aliases = {"usb"};
    d.guestName = sd ? "the Ultra GS card's SD drive (MP3, FLAC, MOD, S3M)" : "the Ultra GS card's USB drive (MP3, FLAC, MOD, S3M)";
    _drives.push_back(std::make_unique<Drive>(*this, unit, std::move(d)));
    if (manager)
    {
        manager->RegisterSlot(*_drives.back());
        _drivesRegistered = true;
    }
}

std::vector<std::string> IsaUltraGsCard::MediaSlotIds() const
{
    std::vector<std::string> ids;
    for (const auto& drive : _drives)
        ids.push_back(drive->Descriptor().id);
    return ids;
}

void IsaUltraGsCard::Drive::Attach(Medium& medium)
{
    _device = medium.Block();
    if (!_device)
        return;
    const UltraGsDisk disk{&Drive::Read, this};
    const uint64_t sectors = std::min<uint64_t>(_device->SectorCount(), UINT32_MAX);
    UltraGsSetDisk(_owner._card, _owner.NowUs(), _unit, &disk, static_cast<uint32_t>(sectors));
}

void IsaUltraGsCard::Drive::Detach()
{
    _device = nullptr;
    UltraGsSetDisk(_owner._card, _owner.NowUs(), _unit, nullptr, 0);
}

bool IsaUltraGsCard::Drive::Read(void* context, uint32_t sector, uint8_t* out, unsigned count)
{
    IBlockDevice* device = static_cast<Drive*>(context)->_device;
    for (unsigned i = 0; i < count; ++i)
        if (!device || !device->ReadSector(static_cast<uint64_t>(sector) + i, out + i * ULTRAGS_SECTOR_BYTES))
            return false;
    return true;
}

/// endregion </Drives>

/// region <Time>

uint64_t IsaUltraGsCard::FrameUs() const
{
    return _context && _context->config.frame_duration_us ? _context->config.frame_duration_us : 20000;
}

uint64_t IsaUltraGsCard::NowUs() const
{
    if (!_context)
        return _testUs;
    if (!_context->pCore || !_context->pCore->GetZ80() || _context->config.frame == 0)
        return _baseUs;
    const uint64_t frameT = static_cast<uint64_t>(_context->config.frame) *
                            std::max<uint64_t>(_context->emulatorState.HostSpeedMultiplier(), 1);
    const uint64_t t = _context->emulatorState.AudioTstate(_context->pCore->GetZ80()->t);
    return _baseUs + t * FrameUs() / frameT;
}

void IsaUltraGsCard::FrameEnd()
{
    _baseUs += FrameUs();
    UltraGsAdvance(_card, _baseUs);
    CollectDirtyPages();
}

/// endregion </Time>

/// region <Reset>

void IsaUltraGsCard::SetReset(bool asserted)
{
    if (asserted == _resetHeld)
        return;
    const uint64_t now = NowUs();
    _resetHeld = asserted;
    if (asserted)
        UltraGsReset(_card, now);   // RUN low stops the processor: the sound ends here; its RAM starts over
    else
        _bootedAtUs = now + kBootUs;
}

/// endregion </Reset>

/// region <ISA cycles>

bool IsaUltraGsCard::IoRead(const IsaCycle& cycle, uint8_t& value)
{
    const uint16_t port = static_cast<uint16_t>(cycle.address & 0x3FF);
    if (cycle.aen || Offline() || !UltraGsDecodes(_card, port))
        return false;
    value = UltraGsRead(_card, NowUs(), port);
    return true;
}

bool IsaUltraGsCard::IoWrite(const IsaCycle& cycle, uint8_t value)
{
    const uint16_t port = static_cast<uint16_t>(cycle.address & 0x3FF);
    if (cycle.aen || Offline() || !UltraGsDecodes(_card, port))
        return false;
    const uint64_t now = NowUs();
    if (port != kConfigFirst + 2u)
    {
        UltraGsWrite(_card, now, port, value);
        return true;
    }
    // The configuration's REBOOT register restarts the card like the reset line does: a new session tells
    UltraGsStatus before{}, after{};
    GetStatus(before);
    UltraGsWrite(_card, now, port, value);
    GetStatus(after);
    if (after.sessionId != before.sessionId)
        _bootedAtUs = now + kBootUs;
    return true;
}

bool IsaUltraGsCard::IoPeek(uint32_t address, uint8_t& value) const
{
    const uint16_t port = static_cast<uint16_t>(address & 0x3FF);
    if (Offline() || !UltraGsDecodes(_card, port))
        return false;
    value = UltraGsPeek(_card, port);
    return true;
}

bool IsaUltraGsCard::IoRange(uint32_t& first, uint32_t& last) const
{
    first = _base;
    last = _base + 31u;
    return true;
}

std::vector<IIsaCard::AuxIoRange> IsaUltraGsCard::AuxIoRanges() const
{
    std::vector<AuxIoRange> out;
    out.push_back({"PicoGUS configuration", kConfigFirst, kConfigFirst + 2u, 1, "unlock #CC, register select, data"});
    out.push_back({"OPL2", kOplFirst, kOplFirst + 1u, 1, "AdLib address / data"});
    UltraGsStatus status{};
    GetStatus(status);
    if (status.gsAliases)
        out.push_back({"GS alias", 0xB3, 0xBB, 8, "General Sound data #B3, command / status #BB"});
    return out;
}

const char* IsaUltraGsCard::RegisterName(bool io, uint32_t address, bool write) const
{
    if (!io)
        return "";
    const uint32_t port = address & 0x3FF;
    if (port >= kConfigFirst && port <= kConfigFirst + 2u)
        return "config";
    if (port == kOplFirst || port == kOplFirst + 1u)
        return "OPL2";
    if (port == 0xB3)
        return "GS data";
    if (port == 0xBB)
        return write ? "GS command" : "GS status";
    if (port < _base || port > _base + 31u)
        return "BULK alias";
    switch (port - _base)
    {
        case 0x00: return "BULK data";
        case 0x01: return "status";
        case 0x02: return "control";
        case 0x03: return write ? "request" : "reply";
        case 0x04: return "snapshot index";
        case 0x05: return "snapshot data";
        case 0x06: return "error";
        case 0x07: return "GS error";
        case 0x08: return "API major";
        case 0x09: return "API minor";
        case 0x13: return "GS data";
        case 0x1B: return write ? "GS command" : "GS status";
        default: return "";
    }
}

/// endregion </ISA cycles>

/// region <Audio>

void IsaUltraGsCard::SetOutputRate(uint32_t rate)
{
    _rate = rate ? rate : 44100;
}

void IsaUltraGsCard::MixerRows(std::vector<CardMixerRow>& out) const
{
    out.push_back({AudioSourceType::UltraGs, "Ultra GS", false});
}

const int16_t* IsaUltraGsCard::MixerBuffer(AudioSourceType type) const
{
    return type == AudioSourceType::UltraGs && !_output.empty() ? _output.data() : nullptr;
}

void IsaUltraGsCard::FrameEnd(size_t samples)
{
    // The bus's frame boundary came first (PortDecoder::OnFrameEnd), so the card stands at this frame's end
    const uint64_t step = (static_cast<uint64_t>(ULTRAGS_SAMPLE_RATE) << 32) / _rate;
    const size_t need = static_cast<size_t>((_resampler.phase + step * samples) >> 32);
    _input.resize(need * 2);
    const size_t got = need ? UltraGsFetch(_card, _input.data(), need) : 0;

    _output.resize(samples * 2);
    size_t used = 0;
    for (size_t i = 0; i < samples; ++i)
    {
        _resampler.phase += step;
        while (_resampler.phase >= (1ULL << 32))
        {
            _resampler.phase -= 1ULL << 32;
            std::memcpy(_resampler.previous, _resampler.current, sizeof(_resampler.current));
            if (used < got)
            {
                _resampler.current[0] = _input[used * 2];
                _resampler.current[1] = _input[used * 2 + 1];
                ++used;
            }
        }
        const int64_t weight = static_cast<int64_t>(_resampler.phase >> 16);   // 0..65535
        for (int c = 0; c < 2; ++c)
            _output[i * 2 + c] = static_cast<int16_t>(
                _resampler.previous[c] + (_resampler.current[c] - _resampler.previous[c]) * weight / 65536);
    }

    // Frames nobody will hear (turbo, a muted run) must not pile up as latency
    UltraGsStatus status{};
    GetStatus(status);
    if (samples == 0 || status.framesBuffered > kMaxBuffered)
    {
        const uint32_t keep = samples == 0 ? 0 : kKeepBuffered;
        int16_t drop[256 * 2];
        for (uint32_t left = status.framesBuffered; left > keep;)
        {
            const size_t taken = UltraGsFetch(_card, drop, std::min<uint32_t>(left - keep, 256));
            if (!taken)
                break;
            left -= static_cast<uint32_t>(taken);
        }
    }
}

/// endregion </Audio>

/// region <TTD>

void IsaUltraGsCard::CollectDirtyPages()
{
    if (!_regionsArmed)
        return;
    const uint64_t* words = UltraGsDirtyPages(_card);
    for (uint32_t page = 0; page < ULTRAGS_PAGE_COUNT; ++page)
        if (words[page / 64] & (1ULL << (page % 64)))
            _psramTracker.MarkRange(static_cast<size_t>(page) * ULTRAGS_PAGE_BYTES, ULTRAGS_PAGE_BYTES);
    UltraGsClearDirtyPages(_card);
}

void IsaUltraGsCard::TTDRegions(std::vector<ttd::TTDDeviceRegion>& out)
{
    _psramTracker.Bind(_psram.get(), ULTRAGS_PSRAM_BYTES);
    ttd::TTDDeviceRegion r;
    r.desc.id = ttd::TTDRegionId::UltraGsPsram;
    r.desc.name = "ultrags.psram";
    r.desc.ownerType = static_cast<uint16_t>(ttd::PeripheralId::SprinterIsa);
    r.desc.ownerInstance = _regionInstance;
    r.desc.memory = _psram.get();
    r.desc.bytes = ULTRAGS_PSRAM_BYTES;
    r.desc.pieces = _psramTracker.Pieces();
    r.tracker = &_psramTracker;
    out.push_back(r);
}

void IsaUltraGsCard::TTDArmRegions(bool on)
{
    _regionsArmed = on;
    UltraGsClearDirtyPages(_card);
}

size_t IsaUltraGsCard::StateSize() const
{
    return sizeof(_baseUs) + sizeof(_bootedAtUs) + sizeof(uint8_t) + sizeof(Resampler) + UltraGsStateSize(_card);
}

void IsaUltraGsCard::SaveState(uint8_t* dst) const
{
    std::memcpy(dst, &_baseUs, sizeof(_baseUs));
    dst += sizeof(_baseUs);
    std::memcpy(dst, &_bootedAtUs, sizeof(_bootedAtUs));
    dst += sizeof(_bootedAtUs);
    *dst++ = _resetHeld ? 1 : 0;
    std::memcpy(dst, &_resampler, sizeof(_resampler));
    dst += sizeof(_resampler);
    UltraGsSave(_card, dst, UltraGsStateSize(_card));
}

void IsaUltraGsCard::LoadState(const uint8_t* src)
{
    std::memcpy(&_baseUs, src, sizeof(_baseUs));
    src += sizeof(_baseUs);
    std::memcpy(&_bootedAtUs, src, sizeof(_bootedAtUs));
    src += sizeof(_bootedAtUs);
    _resetHeld = *src++ != 0;
    std::memcpy(&_resampler, src, sizeof(_resampler));
    src += sizeof(_resampler);
    UltraGsLoad(_card, src, UltraGsStateSize(_card));
    ++_epoch;
}

/// endregion </TTD>

std::string IsaUltraGsCard::MusicFormat(const UltraGsStatus& s) const
{
    if (s.musicKind == 2)
        return s.isS3m ? "S3M" : "MOD";
    if (s.musicKind == 1)
        return "PCM";
    UltraGsMediaStatus m{};
    UltraGsGetMedia(_card, &m);
    return m.bufferBytes ? MediaFormatName(m.format) : "PCM";   // MEDIA_* or the host's STREAM_*
}

std::string IsaUltraGsCard::SummaryNote() const
{
    UltraGsStatus s{};
    GetStatus(s);
    std::string note = std::string(" -> Ultra GS (music ") + MusicStateName(s.musicState);
    if (s.musicState == 1 || s.musicState == 2)
        note += ": " + MusicFormat(s) + ", " + std::to_string(s.musicChannels) + " channels";
    return note + ")";
}

void IsaUltraGsCard::DescribeMedia(StateNode& card) const
{
    UltraGsMediaStatus m{};
    UltraGsGetMedia(_card, &m);
    StateNode media = StateNode::Object();
    media["available"] = m.fitted;
    if (!m.fitted)
    {
        media["description"] = "the stock firmware has no media player ([ISA] SlotNFirmware=MEDIA fits it)";
        card["media"] = media;
        return;
    }
    static const char* const kDriveStates[] = {"empty", "present", "mounted", "unreadable"};
    static const char* const kFilesystems[] = {"", "fat12", "fat16", "fat32", "exfat"};
    static const char* const kStates[] = {"idle", "ready", "playing", "paused", "ended", "failed", "buffering"};
    static const char* const kReasons[] = {"",          "no medium",   "medium removed", "medium does not read",
                                           "no filesystem", "not found", "not an MP3 or FLAC", "damaged",
                                           "outside the limits", "not enough sample memory", "stopped", "busy"};
    StateNode drives = StateNode::Array();
    for (const auto& drive : _drives)
    {
        const auto& u = m.unit[drive->Unit()];
        StateNode d = StateNode::Object();
        d["slot"] = drive->Descriptor().id;
        d["unit"] = static_cast<int>(drive->Unit());
        d["connection"] = drive->Unit() == ULTRAGS_UNIT_SD ? "sd" : "usb";
        d["state"] = u.state < 4 ? kDriveStates[u.state] : "unknown";
        d["filesystem"] = u.filesystem < 5 ? kFilesystems[u.filesystem] : "unknown";
        d["sectors"] = u.sectors;
        d["changes"] = u.changes;
        drives.push(d);
    }
    media["drives"] = drives;
    media["state"] = m.state < 7 ? kStates[m.state] : "unknown";
    media["reason"] = m.reason < 12 ? kReasons[m.reason] : "unknown";
    if (m.open)
    {
        StateNode track = StateNode::Object();
        std::string format = MediaFormatName(m.format);
        std::transform(format.begin(), format.end(), format.begin(), [](unsigned char c) { return std::tolower(c); });
        track["format"] = format;
        track["source"] = m.fromHost ? "host" : "drive";
        if (!m.fromHost)
            track["unit"] = m.trackUnit;
        track["title"] = FromCp866(m.text[0], sizeof(m.text[0]));
        track["artist"] = FromCp866(m.text[1], sizeof(m.text[1]));
        track["album"] = FromCp866(m.text[2], sizeof(m.text[2]));
        track["rate_hz"] = m.rate;
        track["channels"] = m.channels;
        track["bits"] = m.bits;
        track["bitrate"] = m.bitrate;
        track["position_ms"] = m.positionMs;
        track["duration_ms"] = m.durationMs;
        track["bad_frames"] = m.badFrames;
        media["track"] = track;
    }
    media["buffered_bytes"] = m.bufferedBytes;
    media["buffer_bytes"] = m.bufferBytes;
    media["underruns"] = m.underruns;
    StateNode load = StateNode::Object();
    load["active"] = m.loading;
    load["loaded_bytes"] = m.loadedBytes;
    load["total_bytes"] = m.loadBytes;
    media["module_load"] = load;
    StateNode work = StateNode::Object();
    work["decoded_frames"] = m.decodedFrames;
    work["decode_us"] = m.decodeUs;
    work["decode_max_us"] = m.decodeMaxUs;
    work["read_bytes"] = m.readBytes;
    work["read_us"] = m.readUs;
    work["read_max_us"] = m.readMaxUs;
    work["read_retries"] = m.readRetries;
    media["work"] = work;
    card["media"] = media;
}

void IsaUltraGsCard::Describe(StateNode& out) const
{
    UltraGsStatus s{};
    GetStatus(s);
    StateNode card = StateNode::Object();
    card["card"] = "Ultra GS: PicoGUS firmware mode 8 (witchcraft2001/picogus, branch ultrags), 8 MiB sample memory, "
                   "48 kHz, MOD / S3M, MP3 / FLAC from its USB / SD drives, the General Sound music commands; docs/inprogress/2026-12-27-ultrags";
    card["base"] = Hex(s.basePort, 3);
    card["gs_alias"] = s.gsAliases;
    card["bulk_alias"] = Hex(s.bulkAlias, 3);
    card["mode"] = s.mode;
    card["board"] = _board == UltraGsBoardKind::PicoMem ? "picomem" : "picogus";
    card["status"] = Hex(s.status, 2);
    card["last_error"] = Hex(s.lastError, 2);
    card["gs_status"] = Hex(s.gsStatus, 2);
    card["gs_error"] = Hex(s.gsError, 2);
    card["reset_drv_held"] = _resetHeld;
    card["booting"] = !_resetHeld && Offline();
    card["session"] = Hex(static_cast<unsigned>(s.sessionId & 0xFFFFFFFFu), 8);

    StateNode memory = StateNode::Object();
    memory["pool_bytes"] = s.poolBytes;
    memory["free_bytes"] = s.freeBytes;
    memory["largest_free_bytes"] = s.largestFreeBytes;
    memory["objects"] = s.objectCount;
    memory["transfer_active"] = s.transferActive;
    card["memory"] = memory;

    StateNode music = StateNode::Object();
    music["state"] = MusicStateName(s.musicState);
    std::string format = s.musicState == 0 ? "" : MusicFormat(s);
    std::transform(format.begin(), format.end(), format.begin(), [](unsigned char c) { return std::tolower(c); });
    music["format"] = format;
    music["channels"] = s.musicChannels;
    music["order"] = s.trackOrder;
    music["song_length"] = s.songLength;
    music["row"] = s.trackRow;
    music["speed"] = s.trackSpeed;
    music["bpm"] = s.trackBpm;
    card["music"] = music;
    DescribeMedia(card);

    card["voices_in_use"] = s.voicesInUse;
    card["effects"] = s.effectCount;
    card["music_volume"] = s.musicMaster;
    card["effects_volume"] = s.effectsMaster;
    card["main_volume"] = s.mainVolume;
    card["frames_rendered"] = s.framesRendered;
    out["ultra_gs"] = card;
}

}  // namespace sprinterisa
