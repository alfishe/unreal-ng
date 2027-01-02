#include "soundmanager.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "emulator/sound/chips/ayhistory.h"
#include "emulator/readoutschanged.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "base/featuremanager.h"
#include "common/dumphelper.h"
#include "common/sound/audiodevicedescriptor.h"
#include "common/sound/audiohelper.h"
#include "common/sound/audioutils.h"
#include "common/stringhelper.h"
#include "debugger/analyzers/analyzermanager.h"  // Analyzer audio tap (MCP automation)
#include "debugger/debugmanager.h"
#include "emulator/coordinator/ports.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/ide/ata/cdaudioplayer.h"
#include "emulator/io/ide/idecontroller.h"
#include "emulator/media/mediamanager.h"
#include "emulator/slots/slotmanager.h"
#include "emulator/sound/chips/soundchip_turbosoundfm.h"
#include "stdafx.h"

#ifdef UNREALNG_HAVE_OPL4
#include "emulator/io/sprinter/isa/isaslotconfig.h"
#include "emulator/sound/chips/soundchip_moonsound.h"
#include "emulator/slots/card.h"
#ifdef ENABLE_RECORDING
#include "recordingmanager.h"
#endif
#endif

/// region <Constructors / Destructors>

std::atomic<uint32_t> SoundManager::_defaultDeviceSampleRate{0};

/// The core audio rate as ONE pure function of three inputs with a fixed
/// priority (multirate plan phase 6, refined): runtime pin > attached
/// device > [SOUND] CoreRate > 44100. The ini value can therefore never
/// lock a UI client that has a device attached (a stale CoreRate=44100
/// next to a 48 kHz DAC resolves to 48 kHz) - it only decides the rate
/// while NO device is known, which is exactly the headless case
/// (recordings and analyzers at a chosen rate). The device rate comes from
/// the per-emulator cell if the frontend already bound this emulator,
/// otherwise from the process-wide default published at audio device init
/// (the usual case: emulators are constructed BEFORE the frontend binds
/// audio to them).
size_t SoundManager::targetCoreRate() const
{
    if (const uint32_t pin = _coreRatePin.load(std::memory_order_acquire))
        return pin;  // explicit runtime intent beats everything

    uint32_t devRate = _context->pAudioDeviceSampleRate.load(std::memory_order_relaxed);
    if (devRate == 0)
        devRate = _defaultDeviceSampleRate.load(std::memory_order_acquire);
    if (IsSupportedCoreRate(devRate))
        return devRate;  // a connected device always outranks the ini

    if (IsSupportedCoreRate(_context->config.sound.coreRate))
        return _context->config.sound.coreRate;  // headless: rate from the ini

    return CORE_SAMPLING_RATE;
}

SoundManager::SoundManager(EmulatorContext* context)
{
    _context = context;
    _logger = context->pModuleLogger;

    _neoGSStereoMode.store(static_cast<uint8_t>(context->config.ngs.stereoMode), std::memory_order_relaxed);

    _coreRate = targetCoreRate();
    if (_coreRate != CORE_SAMPLING_RATE)
    {
        LOGINFO("SoundManager: core audio rate %zu Hz", _coreRate);
    }

    _beeper = new Beeper(_context, CPU_CLOCK_RATE, _coreRate, _beeperBuffer);

    // TurboSound slot device (TSFM design §3.2): the config kind decides what
    // occupies the slot. SoundManager holds it through ITurboSoundDevice from
    // here on - everything below (registry, chains, TTD registration) is
    // device-agnostic. TurboSound = None leaves the slot empty: no AY/TSFM
    // device exists, its ports stay undecoded and every path below skips it.
    switch (_context->config.sound.turboSoundKind)
    {
        case TurboSoundKind::None:
            LOGINFO("SoundManager: TurboSound slot empty (no AY / TSFM fitted)");
            break;
        case TurboSoundKind::FM:
            // TSFM (2 x YM2203): the chip core advances in T-states; its
            // output stage is silent until P6, but the core, ports and
            // status reads are live from here on.
            _turboSound = new SoundChip_TurboSoundFM(_context);
            LOGINFO("SoundManager: TurboSound slot = TSFM (TurboSound FM, 2 x YM2203)");
            break;
        case TurboSoundKind::Single:
        {
            // One AY (the Sprinter): the second chip exists but is never selected
            auto* single = new SoundChip_TurboSound(_context);
            single->setSingleChip(true);
            _turboSound = single;
            LOGINFO("SoundManager: TurboSound slot = single AY");
            break;
        }
        default:
            _turboSound = new SoundChip_TurboSound(_context);
            break;
    }
    // The AY history: one per machine whatever device takes the AY ports, named by the registry (the slot plan is
    // made before the sound manager); a machine whose registry has the AY ports gets it without the TurboSound slot
    // device too (the Next's three AYs, NextAudio, write into it)
    if (_turboSound || AYHistoryDeclared(_context))
    {
        _ayHistory = std::make_unique<AYHistory>([context = _context]() { return AYHistoryDevice(context); },
                                                 "AY register writes", kAYHistoryRing);
        _context->histories.Add(_ayHistory.get());
        if (_turboSound)
            _turboSound->setHistory(_ayHistory.get());
    }
    if (_turboSound)
    {
        _turboSound->setDecimatorQuality(_context->config.sound.decimatorHighFidelity
                                             ? FilterDecimator::Quality::HighFidelity
                                             : FilterDecimator::Quality::Reference);
        _turboSound->setCoreRate(_coreRate);
        for (int i = 0; i < _turboSound->getChipCount(); i++)
        {
            if (SoundChip_AY8910* chip = _turboSound->getChip(i))
                chip->setStereoMode(_context->config.sound.ayStereo);
        }
    }
    // The AY socket's stereo mode and chip model as requested so far: what the chips start with
    _requestedAYStereo.store(static_cast<uint8_t>(_context->config.sound.ayStereo), std::memory_order_relaxed);
    _appliedAYStereo = static_cast<uint8_t>(_context->config.sound.ayStereo);
    {
        SoundChip_AY8910* chip0 = _turboSound ? _turboSound->getChip(0) : nullptr;
        const AYChipModel model = chip0 && !_turboSound->hasFm() ? chip0->getChipModel() : AYChipModel::AY8910;
        _requestedAYChipModel.store(static_cast<uint8_t>(model), std::memory_order_relaxed);
        _appliedAYChipModel = static_cast<uint8_t>(model);
    }
    _appliedAYDevice = _turboSound;
    // TSFM at the board's measured FM level: one chip's full FM word is 0.70 of full scale, two chips 1.4, with the
    // SSGs up to 2.4 (TSFM ISSUES.md #6). The float bus and the master limiter own the master mix, as for MoonSound
    if (_turboSound && _turboSound->hasFm())
        enableWideMix(true);

    // Build the device registry based on what this machine has
    // Beeper is always present
    _devices.push_back({AudioSourceType::Beeper, "Beeper", false, false, 1.0f, 0.0f, false});
    // The AY socket's rows are named after what sits in the socket (the slot set's ay-socket card), so a TurboSound
    // FM or a TurboSound that replaced the board AY does not read as the board AY (MS-7: Ball Quest on a Pentagon
    // with the shipped TSFM lit "AY 1" / "AY 2" while the slot report said the board AY was replaced). The source
    // keys (ay1, ay2, fm1, fm2) stay as they are
    const char* ssgName[2] = {"AY", "AY 2"};
    const char* fmName[2] = {"FM 1", "FM 2"};
    if (_turboSound && _turboSound->hasFm())
    {
        ssgName[0] = "TSFM SSG 1";   // the two YM2203's AY-compatible SSG parts
        ssgName[1] = "TSFM SSG 2";
        fmName[0] = "TSFM FM 1";
        fmName[1] = "TSFM FM 2";
    }
    else if (_turboSound && _turboSound->getChipCount() > 1)
    {
        ssgName[0] = "TS AY 1";      // a TurboSound: two AY chips
        ssgName[1] = "TS AY 2";
    }
    // AY 1 whenever the slot is occupied (single AY or first chip of TurboSound)
    if (_turboSound)
    {
        _devices.push_back({AudioSourceType::AY1_All, ssgName[0], false, false, 1.0f, 0.0f, false});
    }
    // AY 2 only if TurboSound (second chip)
    if (_turboSound && _turboSound->getChipCount() > 1)
    {
        _devices.push_back({AudioSourceType::AY2_All, ssgName[1], false, false, 1.0f, 0.0f, false});
    }
    // FM-only entries when the slot device has FM channels (TSFM, §7.2)
    if (_turboSound && _turboSound->hasFm())
    {
        _devices.push_back({AudioSourceType::FM1, fmName[0], false, false, 1.0f, 0.0f, false});
        _devices.push_back({AudioSourceType::FM2, fmName[1], false, false, 1.0f, 0.0f, false});
    }

    // Covox / SoundDrive when either config flag is set. The same 4-channel
    // DAC class serves both: SD=1 wires the full SoundDrive quad (#F1/#F3/
    // #F9/#FB), CovoxFB=1 alone wires only the mono Covox port #FB
    // (see attachToPorts). CovoxDD=1 on a Scorpion fits the printer-port DAC (#DD) in the same device
    if (_context->config.sound.covoxFB || _context->config.sound.sd ||
        (_context->config.sound.covoxDD && Covox::PrinterDecodeOf(_context->config.mem_model).mask != 0))
    {
        _covox = new Covox(_context, _coreRate);
        _devices.push_back({AudioSourceType::COVOX, "COVOX", false, false, 1.0f, 0.0f, false});
    }

    // General Sound card ([SOUND] GSType, GS design §5.1): personality slot
    // behind the GeneralSoundCard interface (design:
    // docs/inprogress/2026-09-19-general-sound). Z80 = LLE coprocessor
    // + 4xDAC; LW = in-tree lightweight mod player (no coprocessor); NGS =
    // NeoGS (neogs-tdd.md), configured by its own [NGS] section. The classic
    // card's RAM comes from [SOUND] GSRamSize (default 128 KB stock):
    // [NGS] RamSize is a NeoGS-only key and must not leak here - its shipped
    // 2048 KB default clamps to 512 KB, which quadruples the firmware POST so
    // fastdisk-booted trainers probe the card mid-POST and read 0xFF instead
    // of the 0x7E idle signature they check for (scorpion-family boots lost
    // that race and fell back to no-GS sound, verification BUG-6). The
    // firmware ROM is optional - the chip warns and runs zeroed when
    // missing, so a config error never blocks the machine.
    if (_context->config.sound.gsTypeKind == GSTypeKind::Z80 || _context->config.sound.gsTypeKind == GSTypeKind::LW ||
        _context->config.sound.gsTypeKind == GSTypeKind::NGS)
    {
        GSTypeKind gsKind = _context->config.sound.gsTypeKind;
        if (gsKind == GSTypeKind::Z80 && _context->pFeatureManager
            && _context->pFeatureManager->isEnabled(Features::kGSLightweight))
        {
            // gs_lightweight feature override: fit the lightweight card
            // without touching [SOUND] GSType (runtime switching design) -
            // the configured personality returns when the feature clears
            gsKind = GSTypeKind::LW;
        }
        _gs = createGeneralSoundCard(gsKind);
        attachGeneralSoundHistory();
        // The slot set names the personality the machine has (the TTD fingerprint and registry check follow it)
        if (_gs && gsKind != _context->config.sound.gsTypeKind && _context->pSlotManager)
            _context->pSlotManager->FollowGeneralSoundSwitch(gsKind);
        _devices.push_back({AudioSourceType::GeneralSound, generalSoundDeviceName(), false, false, 1.0f, 0.0f, false});
        syncGeneralSoundAuxDevice();
        publishGeneralSoundSlot();
    }
    // MoonSound (ZXM-MoonSound / YMF278B / OPL4) if the legacy key is set
    // (D1/D2). Two registry sources (D5), legacy volume scale.
#ifdef UNREALNG_HAVE_OPL4
    // A Sprinter has it on an ISA card ([ISA] SlotN=MOONSOUND): the same chip behind the card's ports
    const int isaMoonSound = sprinterisa::MoonSoundSlot(_context->config);
    if (_context->config.sound.moonsound || isaMoonSound >= 0)
    {
        SoundChip_Moonsound::Board board = SoundChip_Moonsound::Board::ZxBus;
        if (isaMoonSound >= 0)
            board = sprinterisa::MoonSoundBoard(_context->config, isaMoonSound) == sprinterisa::MoonSoundBoardKind::PicoGus
                        ? SoundChip_Moonsound::Board::IsaPicoGus
                        : SoundChip_Moonsound::Board::Isa;
        _moonsound = new SoundChip_Moonsound(_context, _coreRate, board);
        const float moonsoundVolume = std::clamp(_context->config.sound.moonsound_vol, 0, 8192) / 8192.0f;
        _devices.push_back({AudioSourceType::Moonsound_FM, "MoonSound FM (OPL3)", false, false, moonsoundVolume, 0.0f, false});
        _devices.push_back({AudioSourceType::Moonsound_PCM, "MoonSound PCM (wave)", false, false, moonsoundVolume, 0.0f, false});

        // A full-scale 16-bit source is attached: the wide float bus and the
        // master limiter own the master mix from now on (5.2/D7). The legacy
        // integer path stays dormant while the device exists (R6 covers the
        // no-device configuration only).
        enableWideMix(true);
    }
#endif

    // Initialize AY character chains (one per TurboSound chip for independent DSP state)
    // - ChipType::AY uses shorter delay and no LP (preserves square wave harmonics)
    // - Punch: AY preset (gentler - square waves already have rich harmonics)
    _ayChain0.setup(static_cast<double>(_coreRate));
    _ayChain0.setChipType(AudioCharacterChain::ChipType::AY);
    _ayChain0.setPunchPreset(AudioCharacterChain::PunchPreset::AY);
    _ayChain0.setPunchEnabled(true);
    _ayChain0.setRoomMode(DEFAULT_AY_ROOM);

    _ayChain1.setup(static_cast<double>(_coreRate));
    _ayChain1.setChipType(AudioCharacterChain::ChipType::AY);
    _ayChain1.setPunchPreset(AudioCharacterChain::PunchPreset::AY);
    _ayChain1.setPunchEnabled(true);
    _ayChain1.setRoomMode(DEFAULT_AY_ROOM);

    // FM-only chains (TSFM, §7.2): both stages off - the hardware-derived
    // gain staging (§7.1) must reach the mix untouched
    _fmChain0.setup(static_cast<double>(_coreRate));
    _fmChain0.setChipType(AudioCharacterChain::ChipType::AY);
    _fmChain0.setPunchEnabled(false);
    _fmChain0.setRoomMode(AudioCharacterChain::RoomMode::Off);

    _fmChain1.setup(static_cast<double>(_coreRate));
    _fmChain1.setChipType(AudioCharacterChain::ChipType::AY);
    _fmChain1.setPunchEnabled(false);
    _fmChain1.setRoomMode(AudioCharacterChain::RoomMode::Off);

    // Initialize beeper character chain
    // - ChipType::AY (no LP) - beeper is also square waves, LP kills brightness
    // - Punch: Beeper preset (stronger - 1-bit audio needs attack definition)
    _beeperChain.setup(static_cast<double>(_coreRate));
    _beeperChain.setChipType(AudioCharacterChain::ChipType::AY);
    _beeperChain.setPunchPreset(AudioCharacterChain::PunchPreset::Beeper);
    _beeperChain.setPunchEnabled(false);
    _beeperChain.setRoomMode(AudioCharacterChain::RoomMode::Off);

    // AY / SSG tone voicing: the configured profile ([SOUND] AYVoicing,
    // default classic) from the first frame, no crossfade
    _ayVoicing0.setup(static_cast<double>(_coreRate));
    _ayVoicing1.setup(static_cast<double>(_coreRate));
    _ayVoicing0.setPresetImmediate(_context->config.sound.ayVoicing);
    _ayVoicing1.setPresetImmediate(_context->config.sound.ayVoicing);

    // Master limiter designs itself for the resolved core rate (5.2)
    _limiter.Configure(static_cast<double>(_coreRate));
}

SoundManager::~SoundManager()
{
    if (_ayHistory)
        _context->histories.Remove(_ayHistory.get());
    if (_gsHistory)
        _context->histories.Remove(_gsHistory.get());
    if (_gsExecHistory)
        _context->histories.Remove(_gsExecHistory.get());

    if (_covox)
    {
        delete _covox;
    }

    if (_gs)
    {
        delete _gs;
    }
#ifdef UNREALNG_HAVE_OPL4
    if (_moonsound)
    {
        delete _moonsound;
    }
#endif

    if (_turboSound)
    {
        delete _turboSound;
    }

    if (_beeper)
    {
        delete _beeper;
    }
}

/// endregion </Constructors / Destructors>

/// region <Methods>

void SoundManager::reset()
{
    // Reset all chips state
    if (_turboSound)
        _turboSound->reset();
    _activityIndicators.reset();
    _beeper->reset();
    if (_covox)
        _covox->reset();
    // GS reset follows the GSReset rule (design §5.4): the card is a
    // separate subsystem and survives a ZX reset unless coupled
    if (_gs)
        _gs->hostReset();
#ifdef UNREALNG_HAVE_OPL4
    if (_moonsound)
        _moonsound->reset();
#endif
    // Slot-built cards: the ZX /RESET line is on their bus
    for (ICardAudio* card : _slotCards)
        card->BusReset();

    std::fill(_beeperBuffer, _beeperBuffer + AUDIO_BUFFER_SAMPLES_PER_FRAME, 0);
    std::fill(_outBuffer, _outBuffer + AUDIO_BUFFER_SAMPLES_PER_FRAME, 0);
    std::fill(_mixBus, _mixBus + AUDIO_BUFFER_SAMPLES_PER_FRAME, 0.0f);
    _limiter.Reset();

    // Character chains: a machine reset / snapshot load is a gap in the stream
    resetCharacterChains();

    // Voicing: clear filter state and pre-roll history (the profile stays)
    _ayVoicing0.reset();
    _ayVoicing1.reset();
    for (CardSsgRow& v : _cardSsgRows)
        v.stage->reset();

    // Restart the exact sample accumulator (machine change / hard reset /
    // snapshot load all route through reset())
    _sampleAccumulator = 0;

    // New wave file
    // closeWaveFile();
    // std::string filePath = "unreal.wav";
    // openWaveFile(filePath);
}

void SoundManager::enableWideMix(bool enable)
{
    if (_wideMix == enable)
        return;
    _wideMix = enable;
    _limiter.Reset();
    std::fill(_mixBus, _mixBus + AUDIO_BUFFER_SAMPLES_PER_FRAME, 0.0f);
}

void SoundManager::mute()
{
    if (!_mute)
        NotifyReadoutsChanged(_context, "audio.mixer");  // the master mute a deck shows (audio.mute), paused too
    _mute = true;
}

void SoundManager::unmute()
{
    if (_mute)
        NotifyReadoutsChanged(_context, "audio.mixer");
    _mute = false;
}

/// region <Host output holds>

const char* SoundManager::HostHoldReasonName(HostHoldReason reason)
{
    switch (reason)
    {
        case HostHoldReason::DirectRun:
            return "direct_run";
        case HostHoldReason::TtdReplay:
            return "ttd_replay";
        case HostHoldReason::Turbo:
            return "turbo";
        case HostHoldReason::Unpaced:
            return "unpaced";
    }
    return "unknown";
}

SoundHostOutputHold::SoundHostOutputHold(SoundManager* sound, SoundHostHoldReason reason) : _reason(reason)
{
    if (sound)
    {
        _epoch = sound->acquireHostHold(reason);
        _sound.store(sound, std::memory_order_release);
    }
}

SoundHostOutputHold::SoundHostOutputHold(SoundHostOutputHold&& other) noexcept
    : _reason(other._reason), _epoch(other._epoch)
{
    _sound.store(other._sound.exchange(nullptr, std::memory_order_acq_rel), std::memory_order_release);
}

SoundHostOutputHold& SoundHostOutputHold::operator=(SoundHostOutputHold&& other) noexcept
{
    if (this != &other)
    {
        Release();
        _reason = other._reason;
        _epoch = other._epoch;
        _sound.store(other._sound.exchange(nullptr, std::memory_order_acq_rel), std::memory_order_release);
    }
    return *this;
}

void SoundHostOutputHold::Release()
{
    if (SoundManager* sound = _sound.exchange(nullptr, std::memory_order_acq_rel))
        sound->releaseHostHold(_reason, _epoch);
}

uint32_t SoundManager::acquireHostHold(HostHoldReason reason)
{
    const size_t i = static_cast<size_t>(reason);
    _hostHoldsTaken[i].fetch_add(1, std::memory_order_relaxed);
    // The epoch first: a reconcile that bumps it between the two reads dropped nothing of ours, and the count
    // below is then this hold's own
    const uint32_t epoch = _hostHoldEpoch[i].load(std::memory_order_acquire);
    _hostHolds[i].fetch_add(1, std::memory_order_acq_rel);
    return epoch;
}

void SoundManager::releaseHostHold(HostHoldReason reason, uint32_t epoch)
{
    const size_t i = static_cast<size_t>(reason);
    // A reconcile already dropped this hold (it was taken before the epoch moved): nothing left to give back
    if (_hostHoldEpoch[i].load(std::memory_order_acquire) != epoch)
        return;
    int holds = _hostHolds[i].load(std::memory_order_acquire);
    while (holds > 0 && !_hostHolds[i].compare_exchange_weak(holds, holds - 1, std::memory_order_acq_rel))
    {
    }
}

bool SoundManager::isHostOutputHeld() const
{
    for (const std::atomic<int>& holds : _hostHolds)
    {
        if (holds.load(std::memory_order_acquire) > 0)
            return true;
    }
    return false;
}

int SoundManager::reconcileHostOutputHolds(bool directRunActive, bool ttdReplayActive, bool turboActive,
                                           bool unpacedActive)
{
    const bool active[kHostHoldReasons] = {directRunActive, ttdReplayActive, turboActive, unpacedActive};
    int dropped = 0;
    for (size_t i = 0; i < kHostHoldReasons; i++)
    {
        if (active[i])
            continue;
        // Epoch first, then the count: a guard taken from here on belongs to the new epoch and keeps its hold
        _hostHoldEpoch[i].fetch_add(1, std::memory_order_acq_rel);
        const int stale = _hostHolds[i].exchange(0, std::memory_order_acq_rel);
        if (stale > 0)
        {
            dropped += stale;
            LOGWARNING("SoundManager: dropped %d stale host output hold(s) [%s] - a holder never released it",
                        stale, HostHoldReasonName(static_cast<HostHoldReason>(i)));
        }
    }
    if (dropped > 0)
        _hostStaleHoldsCleared.fetch_add(static_cast<uint64_t>(dropped), std::memory_order_relaxed);
    return dropped;
}

/// endregion </Host output holds>

void SoundManager::onEmulatorPaused()
{
    if (_gs)
        _gs->onEmulatorPaused();

    // Nothing plays while paused: every LED and HUD nudge goes dark now
    for (AudioDeviceInfo& d : _devices)
    {
        d.peak = 0.0f;
        d.activeRecently = false;
    }
    _activityIndicators.stop(_context->emulatorId);
}

void SoundManager::beginReplayTelemetry()
{
    if (_gs && !_gsCountersBeforeReplay)
        _gsCountersBeforeReplay = _gs->getActivityCounters();
}

void SoundManager::endReplayTelemetry()
{
    if (_gs && _gsCountersBeforeReplay)
    {
        _gs->resetActivityCounters();
        _gs->accumulateActivityCounters(*_gsCountersBeforeReplay);
    }
    _gsCountersBeforeReplay.reset();
}

const AudioFrameDescriptor& SoundManager::getAudioBufferDescriptor()
{
    return _beeperAudioDescriptor;
}

Beeper& SoundManager::getBeeper()
{
    return *_beeper;
}

/// Compatibility shim for tape audio.
/// Routes the amplitude into the beeper's blip_buf at the given T-state position.
/// This preserves backward compatibility with Tape::handlePortOut() which
/// calls updateDAC() with pre-filtered samples.
void SoundManager::updateDAC(uint32_t frameTState, int16_t left, [[maybe_unused]] int16_t right)
{
    // Feed the averaged mono amplitude into the beeper's blip_buf.
    // Tape output is mono (left == right), so we use left as the amplitude.
    _beeper->handleTapeAudio(static_cast<int32_t>(left), _context->emulatorState.AudioTstate(frameTState));
}

// TurboSound/AY chip access for debugging
SoundChip_AY8910* SoundManager::getAYChip(int index) const
{
    if (!_turboSound)
        return nullptr;

    return _turboSound->getChip(index);
}

int SoundManager::getAYChipCount() const
{
    if (!_turboSound)
        return 0;

    return _turboSound->getChipCount();
}

// Device registry API
AudioDeviceInfo* SoundManager::device(AudioSourceType type)
{
    for (auto& d : _devices)
        if (d.type == type)
            return &d;
    return nullptr;
}

const AudioDeviceInfo* SoundManager::device(AudioSourceType type) const
{
    for (auto& d : _devices)
        if (d.type == type)
            return &d;
    return nullptr;
}

const int16_t* SoundManager::deviceBuffer(AudioSourceType type) const
{
    switch (type)
    {
        case AudioSourceType::MasterMix:
            return _outBuffer;
        case AudioSourceType::Beeper:
            return _beeperBuffer;
        case AudioSourceType::AY1_All:
            return _turboSound ? _turboSound->getChipBuffer(0) : nullptr;
        case AudioSourceType::AY2_All:
            return _turboSound ? _turboSound->getChipBuffer(1) : nullptr;
        case AudioSourceType::FM1:
            return _turboSound ? _turboSound->getFmBuffer(0) : nullptr;
        case AudioSourceType::FM2:
            return _turboSound ? _turboSound->getFmBuffer(1) : nullptr;
        case AudioSourceType::COVOX:
            if (modelOwnsCovoxRow())
                return _modelAudio->AudioBuffer();
            return _covox ? _covox->getBuffer() : nullptr;
        case AudioSourceType::CovoxCard:
            // The row is there with a card beside a board's own DAC part (attachModelAudioSource)
            return _covox != nullptr && modelAudioPart(AudioSourceType::COVOX) >= 0 ? _covox->getBuffer() : nullptr;
        case AudioSourceType::GeneralSound:
            return _gs ? _gs->getBuffer() : nullptr;
        case AudioSourceType::GeneralSoundMp3:
            return _gs ? _gs->getAuxBuffer() : nullptr;
        case AudioSourceType::CdAudio0:
        case AudioSourceType::CdAudio1:
        case AudioSourceType::CdAudio2:
        case AudioSourceType::CdAudio3:
            return cdAudioBuffer(CdAudioUnitOf(type));
#ifdef UNREALNG_HAVE_OPL4
        case AudioSourceType::Moonsound_FM:
            return _moonsound ? _moonsound->getFmBuffer() : nullptr;
        case AudioSourceType::Moonsound_PCM:
            return _moonsound ? _moonsound->getPcmBuffer() : nullptr;
#endif
        default:
            return slotCardBuffer(type);
    }
}

bool SoundManager::hasDeviceBuffer(AudioSourceType type) const
{
    switch (type)
    {
        case AudioSourceType::AY1_All:
        case AudioSourceType::AY2_All:
            return _turboSound != nullptr;
        case AudioSourceType::FM1:
        case AudioSourceType::FM2:
            return _turboSound && _turboSound->hasFm();
        default:
            return deviceBuffer(type) != nullptr;
    }
}

/// region <Haptic taps>

namespace
{
/// The part of a model audio source that is its DAC (the Next's), or -1
/// The part of a machine's own sound device a tap reads alone, -1 for none: the part of that type; on a device with
/// parts COVOX is its DAC part (NextDac) and the AY sockets' sources are its chips (the Next's three AYs)
int ModelPartFor(const IModelAudioSource* model, AudioSourceType source)
{
    if (model == nullptr)
        return -1;
    for (size_t part = 0; part < model->AudioPartCount(); part++)
        if (model->AudioPartType(part) == source)
            return static_cast<int>(part);  // a part on a standard row (the Pentagon 2.666's AYs, Covox, beeper)
    AudioSourceType wanted = source;
    if (source == AudioSourceType::COVOX)
        wanted = AudioSourceType::NextDac;
    else if (source == AudioSourceType::AY1_All)
        wanted = AudioSourceType::NextAy1;
    else if (source == AudioSourceType::AY2_All)
        wanted = AudioSourceType::NextAy2;
    else if (source == AudioSourceType::AY3_All)
        wanted = AudioSourceType::NextAy3;
    for (size_t part = 0; part < model->AudioPartCount(); part++)
        if (model->AudioPartType(part) == wanted)
            return static_cast<int>(part);
    return -1;
}
}  // namespace

void SoundManager::setHapticTaps(const std::vector<AudioSourceType>& sources)
{
    std::vector<HapticTapSource> specs;
    for (AudioSourceType source : sources)
        specs.push_back({source, AudioSourceType::Custom, -1});
    setHapticTaps(specs);
}

void SoundManager::setHapticTaps(const std::vector<HapticTapSource>& sources)
{
    _hapticTaps.clear();
    std::vector<bool> parts(_modelAudio != nullptr ? _modelAudio->AudioPartCount() : 0, false);
    bool channels = false;
    for (const HapticTapSource& source : sources)
    {
        HapticTap tap;
        tap.source = source.source;
        tap.also = source.also;
        tap.dacChannel = source.dacChannel;
        _hapticTaps.push_back(tap);
        const int part = source.dacChannel < 0 ? ModelPartFor(_modelAudio, source.source) : -1;
        if (part >= 0)
            parts[static_cast<size_t>(part)] = true;
        channels = channels || source.dacChannel >= 0;
    }
    for (size_t part = 0; part < parts.size(); part++)
        _modelAudio->SetAudioPartTap(part, parts[part]);
    if (_covox != nullptr)
        _covox->SetChannelTap(channels);
}

const int16_t* SoundManager::hapticTap(size_t index, size_t& count) const
{
    count = 0;
    if (index >= _hapticTaps.size())
        return nullptr;
    count = _hapticTaps[index].count;
    return _hapticTaps[index].samples.data();
}

void SoundManager::takeHapticTaps()
{
    for (HapticTap& tap : _hapticTaps)
        tap.count = 0;
}

void SoundManager::captureHapticTaps(size_t samplesThisFrame)
{
    const uint32_t rate = static_cast<uint32_t>(_coreRate);
    for (HapticTap& tap : _hapticTaps)
    {
        tap.count = 0;
        const int16_t* source = nullptr;
        const int16_t* also = nullptr;
        size_t stride = AUDIO_CHANNELS;
        const int part = tap.dacChannel < 0 ? ModelPartFor(_modelAudio, tap.source) : -1;
        if (tap.dacChannel >= 0)
        {
            // The card's DAC channels, where the card is mixed (not under a machine's own DAC row, the Sprinter's)
            source = _covox != nullptr && !(_modelAudio != nullptr && _modelAudio->AudioPartCount() == 0)
                         ? _covox->ChannelTap(tap.dacChannel)
                         : nullptr;
            stride = 1;
        }
        else if (part >= 0)
        {
            source = _modelAudio->AudioPartTap(static_cast<size_t>(part));
            stride = 1;
        }
        else if (tap.source != AudioSourceType::NextDac)
        {
            source = deviceBuffer(tap.source);
            if (tap.also != AudioSourceType::Custom)
                also = deviceBuffer(tap.also);
            if (source == nullptr)
                std::swap(source, also);
        }
        if (source == nullptr || samplesThisFrame == 0 || rate < kHapticTapRate)
            continue;
        // A box average down to kHapticTapRate: each input sample adds kHapticTapRate to the phase, an output is due
        // each time it passes the core rate. Integers only: the same samples on every compiler
        for (size_t i = 0; i < samplesThisFrame; i++)
        {
            int32_t mono = stride == 1 ? source[i]
                                       : (static_cast<int32_t>(source[i * stride]) + source[i * stride + 1]) / 2;
            if (also != nullptr)
                mono = std::clamp<int32_t>(
                    mono + (static_cast<int32_t>(also[i * stride]) + also[i * stride + 1]) / 2, -32768, 32767);
            tap.sum += mono;
            tap.summed++;
            tap.phase += kHapticTapRate;
            if (tap.phase < rate)
                continue;
            tap.phase -= rate;
            if (tap.count < tap.samples.size())
                tap.samples[tap.count++] = static_cast<int16_t>(tap.sum / static_cast<int32_t>(tap.summed));
            tap.sum = 0;
            tap.summed = 0;
        }
    }
}

/// endregion </Haptic taps>

const int16_t* SoundManager::slotCardBuffer(AudioSourceType type) const
{
    for (const ICardAudio* card : _slotCards)
    {
        if (const int16_t* buffer = card->MixerBuffer(type))
            return buffer;
    }
    return nullptr;
}

bool SoundManager::wideMixNeeded() const
{
    if (_turboSound && _turboSound->hasFm())
        return true;
#ifdef UNREALNG_HAVE_OPL4
    if (_moonsound)
        return true;
#endif
    return std::any_of(_slotCards.begin(), _slotCards.end(), [](const ICardAudio* card) { return card->WantsWideMix(); });
}

void SoundManager::attachSlotCard(ICardAudio* card)
{
    if (!card || std::find(_slotCards.begin(), _slotCards.end(), card) != _slotCards.end())
        return;
    _slotCards.push_back(card);
    card->SetOutputRate(static_cast<uint32_t>(_coreRate));
    std::vector<CardMixerRow> rows;
    card->MixerRows(rows);
    for (const CardMixerRow& row : rows)
    {
        _devices.push_back({row.type, row.name, false, false, 1.0f, 0.0f, false});
        if (row.ssgRow)
        {
            // The AY / SSG tone voicing the socket's chips run, at the same profile (requested one: a change in
            // flight lands on every stage at the next frame), then their character chain at the same settings
            CardSsgRow v;
            v.card = card;
            v.type = row.type;
            v.stage = std::make_unique<VoicingStage>(MAX_SAMPLES_PER_FRAME);
            v.stage->setup(static_cast<double>(_coreRate));
            v.stage->setPresetImmediate(_ayVoicing0.requested());
            v.chain = std::make_unique<AudioCharacterChain>();
            v.chain->setup(static_cast<double>(_coreRate));
            configureCardChain(*v.chain);
            v.renderEpoch = card->RenderEpoch();
            _cardSsgRows.push_back(std::move(v));
        }
    }
    // Several full-scale sources: the float bus and the master limiter own the master mix while the card is fitted
    if (card->WantsWideMix())
        enableWideMix(true);
}

void SoundManager::detachSlotCard(ICardAudio* card)
{
    const auto it = std::find(_slotCards.begin(), _slotCards.end(), card);
    if (it == _slotCards.end())
        return;
    _slotCards.erase(it);
    std::erase_if(_cardSsgRows, [card](const CardSsgRow& v) { return v.card == card; });
    std::vector<CardMixerRow> rows;
    card->MixerRows(rows);
    for (const CardMixerRow& row : rows)
    {
        std::erase_if(_devices, [&](const AudioDeviceInfo& d) { return d.type == row.type; });
        std::erase_if(_deviceStates, [&](const auto& state) { return state.first == row.type; });
    }
    enableWideMix(wideMixNeeded());
}

void SoundManager::setDeviceState(AudioSourceType type, const std::string& state)
{
    std::erase_if(_deviceStates, [type](const auto& entry) { return entry.first == type; });
    if (!state.empty())
        _deviceStates.emplace_back(type, state);
}

std::string SoundManager::deviceState(AudioSourceType type) const
{
    for (const auto& [rowType, state] : _deviceStates)
    {
        if (rowType == type)
            return state;
    }
    return {};
}

const int16_t* SoundManager::cdAudioBuffer(int unit) const
{
    IdeController* ide = _context ? _context->pIdeController : nullptr;
    CdAudioPlayer* player = ide ? ide->CdAudio(unit) : nullptr;
    return player ? player->Buffer() : nullptr;
}

void SoundManager::syncCdAudioDevices()
{
    IdeController* ide = _context ? _context->pIdeController : nullptr;
    const uint8_t mask = ide ? ide->CdUnitMask() : 0;
    if (mask == _cdUnitMask)
        return;
    for (int unit = 0; unit < IdeController::kMaxUnits; unit++)
    {
        const AudioSourceType type = CdAudioSourceFor(unit);
        const bool wanted = (mask >> unit) & 1;
        auto it = std::find_if(_devices.begin(), _devices.end(), [type](const AudioDeviceInfo& d) { return d.type == type; });
        if (wanted && it == _devices.end())
            _devices.push_back({type, IdeController::CdAudioName(unit), false, false, 1.0f, 0.0f, false});
        else if (!wanted && it != _devices.end())
            _devices.erase(it);
    }
    _cdUnitMask = mask;
}

void SoundManager::setDeviceMute(AudioSourceType type, bool mute)
{
    if (auto* d = device(type); d != nullptr && d->mute != mute)
    {
        d->mute = mute;
        NotifyReadoutsChanged(_context, "audio.mixer");
    }
}

void SoundManager::setDeviceSolo(AudioSourceType type, bool solo)
{
    if (auto* d = device(type); d != nullptr && d->solo != solo)
    {
        d->solo = solo;
        NotifyReadoutsChanged(_context, "audio.mixer");
    }
}

bool SoundManager::setFmTrimDb(double db)
{
    bool any = false;
    if (_turboSound && _turboSound->hasFm())
    {
        _turboSound->setFmTrimDb(db);
        any = true;
    }
    for (ICardAudio* card : _slotCards)
        any = card->SetFmTrimDb(db) || any;
    return any;
}

bool SoundManager::fmTrimDb(double& db) const
{
    if (_turboSound && _turboSound->hasFm())
    {
        db = _turboSound->fmTrimDb();
        return true;
    }
    for (const ICardAudio* card : _slotCards)
        if (card->FmTrimDb(db))
            return true;
    return false;
}

void SoundManager::setDeviceVolume(AudioSourceType type, float volume)
{
    if (auto* d = device(type))
    {
        const float next = std::clamp(volume, 0.0f, 1.0f);
        if (d->volume != next)
            NotifyReadoutsChanged(_context, "audio.mixer");
        d->volume = next;
    }
}

void SoundManager::resetCharacterChains()
{
    _ayChain0.reset();
    _ayChain1.reset();
    _fmChain0.reset();
    _fmChain1.reset();
    _beeperChain.reset();
    for (CardSsgRow& v : _cardSsgRows)
        v.chain->reset();
}

void SoundManager::resetVoicing()
{
    _ayVoicing0.reset();
    _ayVoicing1.reset();
    for (CardSsgRow& v : _cardSsgRows)
        v.stage->reset();
}

void SoundManager::onStateRestored()
{
    // The deltas of the timeline that was left never reach a frame end: drop them now (a search restores and
    // replays one frame many times, each pass adding its deltas again until the integrator overflows)
    if (_beeper)
        _beeper->discardPending();
    if (_covox)
        _covox->discardPending();
    _stateRestored.store(true, std::memory_order_release);
}

void SoundManager::syncAYChainSettings()
{
    // Copy settings from chain 0 to chain 1 (UI edits chain 0, both should match)
    _ayChain1.setChipType(_ayChain0.getChipType());
    _ayChain1.setPunchPreset(_ayChain0.getPunchPreset());
    _ayChain1.setPunchEnabled(_ayChain0.isPunchEnabled());
    _ayChain1.setRoomMode(_ayChain0.getRoomMode());

    // The chains were edited directly: make the requested / applied state
    // match, so the frame-boundary handoff does not revert the edit
    _appliedAYPunch = _ayChain0.isPunchEnabled();
    _appliedAYRoom = static_cast<uint8_t>(_ayChain0.getRoomMode());
    _requestedAYPunch.store(_appliedAYPunch, std::memory_order_release);
    _requestedAYRoom.store(_appliedAYRoom, std::memory_order_release);

    for (CardSsgRow& v : _cardSsgRows)
        configureCardChain(*v.chain);
}

void SoundManager::configureCardChain(AudioCharacterChain& chain) const
{
    // Chip type before the room mode (setRoomMode derives the room from it)
    chain.setChipType(_ayChain0.getChipType());
    chain.setPunchPreset(_ayChain0.getPunchPreset());
    chain.setPunchEnabled(_ayChain0.isPunchEnabled());
    chain.setRoomMode(_ayChain0.getRoomMode());
}

void SoundManager::setAYVoicing(FilterVoicing::Preset preset)
{
    _ayVoicing0.request(preset);
    _ayVoicing1.request(preset);
    for (CardSsgRow& v : _cardSsgRows)
        v.stage->request(preset);
}

void SoundManager::setAYPunch(bool enabled)
{
    _requestedAYPunch.store(enabled, std::memory_order_release);
}

void SoundManager::setAYRoomMode(AudioCharacterChain::RoomMode mode)
{
    _requestedAYRoom.store(static_cast<uint8_t>(mode), std::memory_order_release);
}

void SoundManager::setBeeperPunch(bool enabled)
{
    _requestedBeeperPunch.store(enabled, std::memory_order_release);
}

void SoundManager::applyCharacterRequests()
{
    const bool ayPunch = _requestedAYPunch.load(std::memory_order_acquire);
    if (ayPunch != _appliedAYPunch)
    {
        _ayChain0.setPunchEnabled(ayPunch);
        _ayChain1.setPunchEnabled(ayPunch);
        for (CardSsgRow& v : _cardSsgRows)
            v.chain->setPunchEnabled(ayPunch);
        _appliedAYPunch = ayPunch;
    }

    const uint8_t ayRoom = _requestedAYRoom.load(std::memory_order_acquire);
    if (ayRoom != _appliedAYRoom)
    {
        const auto mode = static_cast<AudioCharacterChain::RoomMode>(ayRoom);
        _ayChain0.setRoomMode(mode);
        _ayChain1.setRoomMode(mode);
        for (CardSsgRow& v : _cardSsgRows)
            v.chain->setRoomMode(mode);
        _appliedAYRoom = ayRoom;
    }

    const bool beeperPunch = _requestedBeeperPunch.load(std::memory_order_acquire);
    if (beeperPunch != _appliedBeeperPunch)
    {
        _beeperChain.setPunchEnabled(beeperPunch);
        _appliedBeeperPunch = beeperPunch;
    }
}

// Legacy volume API delegates to registry
void SoundManager::setAYVolume(double volume)
{
    _ayVolume = std::clamp(volume, 0.0, 1.0);
    setDeviceVolume(AudioSourceType::AY1_All, static_cast<float>(_ayVolume));
    setDeviceVolume(AudioSourceType::AY2_All, static_cast<float>(_ayVolume));
}

void SoundManager::setBeeperVolume(double volume)
{
    _beeperVolume = std::clamp(volume, 0.0, 1.0);
    setDeviceVolume(AudioSourceType::Beeper, static_cast<float>(_beeperVolume));
}

/// endregion </Methods>

/// region <Emulation events>
uint64_t SoundManager::addFrameAudioTap(FrameAudioTap tap)
{
    std::lock_guard<std::mutex> lock(_frameAudioTapMutex);
    const uint64_t id = _nextFrameAudioTapId++;
    _frameAudioTaps.emplace_back(id, std::move(tap));
    _frameAudioTapCount.store(_frameAudioTaps.size(), std::memory_order_release);
    return id;
}

void SoundManager::removeFrameAudioTap(uint64_t id)
{
    std::lock_guard<std::mutex> lock(_frameAudioTapMutex);
    _frameAudioTaps.erase(std::remove_if(_frameAudioTaps.begin(), _frameAudioTaps.end(),
                                         [id](const auto& entry) { return entry.first == id; }),
                          _frameAudioTaps.end());
    _frameAudioTapCount.store(_frameAudioTaps.size(), std::memory_order_release);
}

void SoundManager::requestCoreRate(uint32_t rate)
{
    if (!IsSupportedCoreRate(rate))
    {
        LOGWARNING("SoundManager::requestCoreRate: unsupported rate %u ignored", rate);
        return;
    }

    if (rate == _coreRate)
    {
        _pendingCoreRate.store(0, std::memory_order_release);  // cancel a superseded request
        return;
    }

    _pendingCoreRate.store(rate, std::memory_order_release);
}

void SoundManager::setCoreRatePin(uint32_t rate)
{
    if (rate != 0 && !IsSupportedCoreRate(rate))
    {
        LOGWARNING("SoundManager::setCoreRatePin: unsupported rate %u ignored", rate);
        return;
    }

    _coreRatePin.store(rate, std::memory_order_release);
    reevaluateCoreRate();
}

void SoundManager::reevaluateCoreRate()
{
    requestCoreRate(static_cast<uint32_t>(targetCoreRate()));
}

/// Re-derive the whole audio pipeline for a new core rate. Emulation thread
/// only (frame boundary): no consumer touches DSP state here - the device
/// callback only reads the ring buffer downstream of the DRC resampler.
void SoundManager::applyCoreRate(size_t rate)
{
    const size_t oldRate = _coreRate;
    _coreRate = rate;

    // Band-limited synthesis resamplers (T-state -> core rate)
    _beeper->setSampleRate(rate);
    if (_covox)
        _covox->setSampleRate(rate);
    if (_modelAudio)
        _modelAudio->AudioSetSampleRate(rate);
    if (_gs)
        _gs->setSampleRate(rate);
#ifdef UNREALNG_HAVE_OPL4
    if (_moonsound)
        _moonsound->setCoreRate(rate);
#endif
    for (ICardAudio* card : _slotCards)
        card->SetOutputRate(static_cast<uint32_t>(rate));

    // AY: sample PLL increment, decimation ratios, anti-alias FIR redesign
    if (_turboSound)
        _turboSound->setCoreRate(rate);

    // Character chains: re-derive envelope/room/punch coefficients for the
    // new rate (setup preserves chip type and presets; resets DSP state)
    _ayChain0.setup(static_cast<double>(rate));
    _ayChain1.setup(static_cast<double>(rate));
    _beeperChain.setup(static_cast<double>(rate));
    _fmChain0.setup(static_cast<double>(rate));
    _fmChain1.setup(static_cast<double>(rate));
    _limiter.Configure(static_cast<double>(rate));

    // Voicing: coefficients for the new rate. Unlike the chains the filter
    // state is KEPT (a few low-frequency samples, still valid - clearing them
    // would pass a step); the pre-roll history holds old-rate samples and is dropped
    _ayVoicing0.setup(static_cast<double>(rate));
    _ayVoicing1.setup(static_cast<double>(rate));
    for (CardSsgRow& v : _cardSsgRows)
    {
        v.stage->setup(static_cast<double>(rate));
        v.chain->setup(static_cast<double>(rate));
    }

    // Restart the exact sample accumulator - its residue is in old-rate units
    _sampleAccumulator = 0;

    // Recording must stamp future captures with the new rate (applyCoreRate
    // is never reached while a recording is active - see handleFrameStart)
#ifdef ENABLE_RECORDING
    if (_context->pRecordingManager)
    {
        _context->pRecordingManager->SetAudioSampleRate(static_cast<uint32_t>(rate));
    }
#endif  // ENABLE_RECORDING

    LOGINFO("SoundManager: core audio rate re-established %zu -> %zu Hz (all filters re-derived)",
            oldRate, rate);
}

void SoundManager::handleFrameStart()
{
    _emulationThread.store(std::this_thread::get_id(), std::memory_order_relaxed);

    // The TTD render pin first (ITurboSoundDevice::setTtdRenderPinned): bound to a timeline, the device changes its
    // render mode only at its frame start (a recording) or not at all (a replay), whatever the settings below ask.
    // Then the turbo low-quality override, set on whatever thread toggled turbo (setTurboLowQualityOverride)
    if (_turboSound)
    {
        _turboSound->setTtdRenderPinned(ttdPinsTurboSoundRender(), ttdRecordsTurboSoundRender());
        _turboSound->setHQEnabled(isHQActive());
    }

    // Apply a pending live core-rate change at the frame boundary (the
    // emulation thread owns all DSP state here). Deferred while a recording
    // is in progress - a recording must keep one rate end to end.
    const uint32_t pending = _pendingCoreRate.load(std::memory_order_acquire);
    if (pending != 0)
    {
#ifdef ENABLE_RECORDING
        const bool recording = (_context->pRecordingManager && _context->pRecordingManager->IsRecording()) ||
                               hasFrameAudioTaps();
#else
        const bool recording = hasFrameAudioTaps();
#endif  // ENABLE_RECORDING
        if (recording)
        {
            if (!_pendingRateLoggedWhileRecording)
            {
                LOGINFO("SoundManager: core-rate change to %u Hz deferred until recording stops", pending);
                _pendingRateLoggedWhileRecording = true;
            }
        }
        else
        {
            _pendingCoreRate.store(0, std::memory_order_release);
            _pendingRateLoggedWhileRecording = false;
            if (pending != _coreRate)
                applyCoreRate(pending);
        }
    }

    // Apply a pending GS personality switch (gs_lightweight feature toggle,
    // WebAPI action=switch_personality) at the frame boundary: the switch
    // deletes and recreates the card, and this thread owns the card between
    // frames (the new card receives setSynthesisSuppressed/handleFrameStart
    // right below, so audio flows within the same frame)
    const uint8_t pendingGS = _pendingGSSwitch.exchange(0xFF, std::memory_order_acq_rel);
    if (pendingGS != 0xFF)
        switchGeneralSoundCard(static_cast<GSTypeKind>(pendingGS));
    if (_gs)
        _gs->setStereoMode(neoGSStereoMode()); // NeoGS listening choice; the others ignore it

    // The user's AY socket settings, the Next's part gains and the mixer's channel state (host-side), before the
    // devices start their frame: a device that steps its level for a change does it at the frame's start
    applyAYSocketRequests();
    applyModelAudioParts();
    applyMixerChannels();

    // Turbo mode without audio: no synthesis at all this frame. Decided once here so
    // the per-step and per-edge paths only test a cached bool. Recording keeps the
    // full path so captured audio stays intact.
    {
        const CONFIG& config = _context->config;
        bool suppressed = config.turbo_mode && !config.turbo_mode_audio;
#ifdef ENABLE_RECORDING
        if (suppressed && _context->pRecordingManager && _context->pRecordingManager->IsRecording())
            suppressed = false;
#endif
        if (suppressed && hasFrameAudioTaps())
            suppressed = false;
        _synthesisSuppressed = suppressed;

        // Sound feature off = GENERATION off for every generator, exactly like turbo without audio:
        // the port / register / level state keeps being tracked (what the program can read back and
        // what the first edge after un-muting depends on), only synthesis and filtering stop
        const bool generationOff = suppressed || !_feature_sound_enabled;
        _generationOff = generationOff;
        _beeper->setSynthesisSuppressed(generationOff);
        if (_covox)
            _covox->setSynthesisSuppressed(generationOff);
#ifdef UNREALNG_HAVE_OPL4
        if (_moonsound)
        {
            // Sound feature off is generation off for MoonSound too: output dropped and buffers zeroed,
            // chip state untouched (SoundChip_Moonsound::handleFrameEnd)
            _moonsound->setSynthesisSuppressed(generationOff);
            // D3: the synthesis core runs every frame - including suppressed
            // (turbo / sound-off) frames, where this is the only hook that fires: BUSY/LD
            // and register state stay guest-correct.
            _moonsound->handleFrameStart();
        }
#endif

        // §6.1: the TurboSound-slot device is always reached now, in every
        // mode - a device with an emulated core (TSFM) advances it even when
        // its output stage is off. Sound feature off counts as suppressed
        // for the device's rendering; its frame buffer clears still run
        // (the sound-off output path relies on zeroed buffers).
        if (_turboSound)
        {
            const bool turboSoundSuppressed = generationOff;
            _turboSound->setSynthesisSuppressed(turboSoundSuppressed);

            // With the output stage off, the FM core's internal synthesis state feeds nothing the CPU can
            // see - except through the TTD core hash, so TTD recording / replay keeps the full core running
            const ttd::ITimeTravelHooks* ttd = _context->pTimeTravelHooks;
            const bool ttdActive = ttd != nullptr && (ttd->IsRecording() || ttd->IsReplayActive());
            _turboSound->setCoreSynthesisSkipped(turboSoundSuppressed && !ttdActive);

            // The one sample-phase rule (ITurboSoundDevice::followSamplePhase): the device renders this frame from
            // the mixer's frame-start phase - equal at 1x, taken back after a frame that moved only one of the two
            _turboSound->followSamplePhase(_sampleAccumulator);
            _turboSound->handleFrameStart();
        }

        // GS: same always-advanced rule as the TSFM slot device - the
        // coprocessor keeps running even when its output stage is suppressed
        // (program-visible state must not depend on audio settings)
        if (_gs)
        {
            _gs->setSynthesisSuppressed(suppressed || !_feature_sound_enabled);
            _gs->handleFrameStart();
            if (_gsHostDriver && _gsHostDriver->Active()) [[unlikely]]
                _gsHostDriver->Frame(*_gs);
        }

        // Covox frame start runs in every mode: its idle-channel decay writes
        // the DAC latch (TTD state), so it must not depend on turbo; the
        // decay's audio step is gated on the covox's own suppressed flag
        if (_covox)
        {
            _covox->followSamplePhase(_sampleAccumulator);
            _covox->handleFrameStart();
        }

        // A machine's DAC: the same rule - its play position and interrupts are machine state
        if (_modelAudio)
            _modelAudio->AudioFrameStart(generationOff);

        // Slot-built cards: the same rule - a card's coprocessors are machine state
        for (ICardAudio* card : _slotCards)
            card->FrameStart();

        if (suppressed)
            return;  // Skip beeper frame setup and buffer clears (never consumed in turbo)
    }

    // Beeper starts its frame (blip_buf ready to receive deltas), on the mixer's sample grid
    _beeper->followSamplePhase(_sampleAccumulator);
    _beeper->handleFrameStart();

    // Clear the beeper output buffer (will be filled by handleFrameEnd)
    memset(_beeperBuffer, 0x00, _beeperAudioDescriptor.memoryBufferSizeInBytes);
}

void SoundManager::handleStep()
{
    // §6.1: the TurboSound-slot device is always reached - even when sound
    // generation is disabled or synthesis is suppressed (turbo without
    // audio, turbo tape design r4) - because a device with an emulated core
    // (TSFM) advances that core here. The device gates its own rendering on
    // its suppressed flag; for the legacy device the whole cost in those
    // modes is a single early return inside. Skipping the analog generator
    // work is unobservable to the program: the AY register file is written
    // by PortDecoder on OUT. Recording keeps the full path so DSD
    // native-rate capture and recorded audio stay intact.
    if (!_turboSound)
        return;
    // The device's step gate tested here, without the call: most steps only note where they ended
    Core* core = _context->pCore;
    const EmulatorState& state = _context->emulatorState;
    if (core && _turboSound->noteGatedStep(state.AudioTstate(core->GetZ80()->t), state.HostSpeedMultiplier()))
        return;
    _turboSound->handleStep();
}

void SoundManager::renderCdAudio(size_t samples)
{
    IdeController* ide = _context->pIdeController;
    if (!ide || !_cdUnitMask)
        return;
    for (int unit = 0; unit < IdeController::kMaxUnits; unit++)
    {
        CdAudioPlayer* player = (_cdUnitMask >> unit) & 1 ? ide->CdAudio(unit) : nullptr;
        if (!player)
            continue;
        if (samples)
            player->Render(samples, _coreRate);
        else
            player->RenderNothing();
    }
}

void SoundManager::publishGsStats()
{
    // One relaxed load unless a reader asked in the last 2 s (gsslotstats.h)
    _gsStats.FrameEnd(_gs, _context->config.frame_duration_us / 1e6, _context->pTimeTravelHooks);
}

void SoundManager::handleFrameEnd()
{
    // CD drives: the optical head moves through the frame in every mode (machine
    // state: READ SUB-CHANNEL, end of play); their mixer rows follow the IDE units
    IdeController* ide = _context->pIdeController;
    if (ide)
    {
        syncCdAudioDevices();
        if (_cdUnitMask)
        {
            for (int unit = 0; unit < IdeController::kMaxUnits; unit++)
            {
                if (CdAudioPlayer* player = (_cdUnitMask >> unit) & 1 ? ide->CdAudio(unit) : nullptr)
                    player->FrameEnd(static_cast<uint32_t>(_context->config.frame));
            }
        }
    }
    else if (_cdUnitMask)
    {
        syncCdAudioDevices();
    }

    // §6.1 frame-end drain: the device's output stage runs here (empty for
    // the legacy device; TSFM drains its word queues). Axis trap: z80->t
    // has already been rebased by AdjustFrameCounters when this runs, so a
    // device must drain to its own end-of-frame position, never to
    // AudioTstate(z80->t). Always called - the device handles suppression
    // internally and posts HUD notifications regardless.
    if (_turboSound)
        _turboSound->handleFrameEnd();

    // Turbo without audio: the frame still ENDS for every device with an
    // emulated core - its program-visible state (GS coprocessor catch-up,
    // MoonSound core + time axis) must not depend on the host audio mode,
    // or a turbo stretch would change the machine's trajectory and its TTD
    // checkpoints. Only the host-audio work below (sample accounting,
    // character chains, mixing, delivery) is skipped - the same condition
    // MainLoop used to gate this whole call on. A frame audio tap takes every frame's sound and number: it runs the
    // frame as turbo with audio does
    const CONFIG& frameConfig = _context->config;
    if (frameConfig.turbo_mode && !frameConfig.turbo_mode_audio && !hasFrameAudioTaps())
    {
        // The TurboSound device rendered this frame for the TTD pin: the sample accumulator counts the frame as the
        // device did, or the next frame start (followSamplePhase) would take the device's phase back
        if (_turboSound && _turboSound->getRenderedSamplesThisFrame() > 0 && frameConfig.frame > 0)
            _sampleAccumulator = (_sampleAccumulator + uint64_t(frameConfig.frame) * _coreRate) % CPU_CLOCK_RATE;
        // A gap in the voiced stream: the pre-roll history no longer precedes the next frame
        // (and the character chains restart at the next frame with audio)
        _chainsGap = true;
        _ayVoicing0.invalidateHistory();
        _ayVoicing1.invalidateHistory();
        for (CardSsgRow& v : _cardSsgRows)
            v.stage->invalidateHistory();
        if (_gs)
            _gs->handleFrameEnd(0);
        publishGsStats();
        if (_modelAudio)
            _modelAudio->AudioFrameEnd(0);
        renderCdAudio(0);
        _lastFrameSamples = 0;
#ifdef UNREALNG_HAVE_OPL4
        if (_moonsound)
            _moonsound->handleFrameEnd(0);
#endif
        for (ICardAudio* card : _slotCards)
            card->FrameEnd(0);
        return;
    }

    /// region <Determine actual samples for this frame>
    // Per-frame sample count derives from the machine's frame length, NOT the
    // 50 Hz SAMPLES_PER_FRAME constant: Pentagon (71680 t-states, 48.83 fps)
    // produces 903.168 samples/frame, ZX48 880.5888, ZX128 (70908) 893.4408.
    //
    // Exact integer accumulator (audio-sync design, Fix 1): the fractional
    // part is CARRIED, not rounded away. Rounding emitted a systematic rate
    // bias (-0.019% Pentagon / +0.047% ZX48) - the dominant source of both
    // realtime ring drift and audio-behind-video drift in recordings. With
    // the carry, the sequence is exactly periodic (903,903,...,904 with
    // period 125 on Pentagon@44.1k) and drift-free by construction.
    //
    // Units: T-states x rate, modulo CPU_CLOCK_RATE - the same accumulator
    // every device (TurboSound, TSFM) renders its buffers with, so both count
    // the same samples in every frame. config.frame_duration_us is the pacing
    // clock, rounded UP to whole microseconds; counting in it disagreed with
    // the devices on every other frame wherever the frame is not a whole
    // number of microseconds (70908 T = 20259.43 us on 128K/+3): the mixer
    // read a never-rendered zero sample or dropped one.
    // Recordings stamp video with the same exact frame/CPU_CLOCK_RATE
    // duration; the realtime pacing difference (<30 ppm) is absorbed by DRC.
    size_t samplesThisFrame = SAMPLES_PER_FRAME;
    uint32_t frameDuration = 0;     // T-states (for beeper)
    {
        CONFIG& config = _context->config;
        // Host multiplier only: the Scorpion hardware turbo doubles CPU
        // T-states inside an unchanged 20 ms frame, so it must NOT double the
        // samples of that frame (it overfilled the ring 2x - hard resyncs)
        uint8_t speedMultiplier = _context->emulatorState.HostSpeedMultiplier();
        frameDuration = config.frame * speedMultiplier;

        // A video frame takes the same real time at any CPU clock, so the
        // sample count is multiplier-invariant: the base frame length
        if (config.frame > 0)
        {
            _sampleAccumulator += static_cast<uint64_t>(config.frame) * _coreRate;
            samplesThisFrame = static_cast<size_t>(_sampleAccumulator / CPU_CLOCK_RATE);
            _sampleAccumulator %= CPU_CLOCK_RATE;

            // Overflow guard: buffers are sized MAX_SAMPLES_PER_FRAME. Drop
            // the excess KNOWINGLY; a silent overrun would be worse.
            if (samplesThisFrame > MAX_SAMPLES_PER_FRAME)
            {
                if ((_accumulatorClampCount++ % 256) == 0)
                {
                    LOGWARNING("SoundManager: samplesThisFrame %zu clamped to %d (speed multiplier %u)",
                                samplesThisFrame, MAX_SAMPLES_PER_FRAME, speedMultiplier);
                }
                samplesThisFrame = MAX_SAMPLES_PER_FRAME;
                _sampleAccumulator = 0;
            }
        }
    }
    _lastFrameSamples = samplesThisFrame;
    if (_turboSound)
    {
        _lastTurboSoundSamples = _turboSound->getRenderedSamplesThisFrame();
        _lastTurboSoundPhase = _turboSound->getSamplePhase();
    }
    /// endregion </Determine actual samples for this frame>

    /// region <Process AY through its character chain>
    // The character chains (punch / room) are HQ-only post-processing. A
    // chain with every effect off - or gated off by `soundhq` off / the turbo
    // override - leaves its buffer untouched (no float round trip, no
    // per-sample work: AudioCharacterChain::isBypassed()), and the raw chip /
    // beeper buffers go straight to the mixer. Switching an effect or Sound HQ
    // ramps over one frame (no click); a gap (sound off, turbo without audio,
    // a TTD restore) resets the chains, so no delay line or envelope replays
    // audio from before it. A TTD restore also resets the AY / SSG voicing of
    // the restored rows (filter state and pre-roll history), as the card rows'
    // voicing restarts with the card's render epoch.
    // Sound feature off: no generator runs, no character chain runs, nothing is mixed. The frame
    // buffers are zeroed instead, so the output path (and the per-device meters) see silence
    const bool soundOff = !_feature_sound_enabled;

    if (soundOff)
        _chainsGap = true;
    else if (_chainsGap)
    {
        resetCharacterChains();
        _chainsGap = false;
    }

    // A TTD restore of the whole machine (checkpoint, return to the live state): every host stream restarts -
    // the character chains (socket AY / FM, beeper, card SSG rows) and the AY / SSG voicing. Applied on the first
    // frame with audio after it (turbo without audio keeps the request)
    const bool machineRestored = _stateRestored.exchange(false, std::memory_order_acq_rel);
    if (machineRestored)
    {
        resetCharacterChains();
        resetVoicing();
    }

    // The TurboSound device restored on its own (its render epoch moved: TTDLoadState) or replaced: its chains
    // restart, and on a restore its voicing too
    const bool deviceChanged = _turboSound != _chainsDevice;
    const bool deviceRestored = !deviceChanged && _turboSound && _turboSound->renderEpoch() != _chainsDeviceEpoch;
    if (deviceChanged || deviceRestored)
    {
        _ayChain0.reset();
        _ayChain1.reset();
        _fmChain0.reset();
        _fmChain1.reset();
        if (deviceRestored && !machineRestored)
        {
            _ayVoicing0.reset();
            _ayVoicing1.reset();
        }
        _chainsDevice = _turboSound;
        _chainsDeviceEpoch = _turboSound ? _turboSound->renderEpoch() : 0;
    }

    // Sound HQ gates every chain (applied at this frame boundary: a switch ramps)
    const bool chainsActive = isHQActive();
    _ayChain0.setActive(chainsActive);
    _ayChain1.setActive(chainsActive);
    _fmChain0.setActive(chainsActive);
    _fmChain1.setActive(chainsActive);
    _beeperChain.setActive(chainsActive);
    for (CardSsgRow& v : _cardSsgRows)
        v.chain->setActive(chainsActive);

    // Punch / room changes requested since the last frame (GUI, automation)
    applyCharacterRequests();

    // AY / SSG tone voicing: before the chains, in HQ and LQ alike (the chip
    // buffers reach the mixer in both modes). FM buffers are not voiced.
    // Sound off is a gap: nothing is voiced and the pre-roll history is dropped
    if (_turboSound && !soundOff)
    {
        const int chips = _turboSound->getChipCount();
        if (int16_t* chip0Buf = _turboSound->getChipBuffer(0))
            _ayVoicing0.process(chip0Buf, samplesThisFrame);
        if (int16_t* chip1Buf = chips > 1 ? _turboSound->getChipBuffer(1) : nullptr)
            _ayVoicing1.process(chip1Buf, samplesThisFrame);
    }
    else
    {
        _ayVoicing0.invalidateHistory();
        _ayVoicing1.invalidateHistory();
    }

    // AY chain: gentler punch (square waves already have harmonics)
    // Room uses no LP to preserve brightness
    // Process per-chip buffers with separate chain instances to preserve DSP state
    if (_turboSound && !soundOff)
    {
        int16_t* chip0Buf = _turboSound->getChipBuffer(0);
        int16_t* chip1Buf = _turboSound->getChipBuffer(1);
        if (chip0Buf)
            _ayChain0.processInt16(chip0Buf, static_cast<int32_t>(samplesThisFrame));
        if (chip1Buf)
            _ayChain1.processInt16(chip1Buf, static_cast<int32_t>(samplesThisFrame));

        // FM-only buffers through their (bypass by default) chains (§7.2)
        if (_turboSound->hasFm())
        {
            int16_t* fm0Buf = _turboSound->getFmBuffer(0);
            int16_t* fm1Buf = _turboSound->getFmBuffer(1);
            if (fm0Buf)
                _fmChain0.processInt16(fm0Buf, static_cast<int32_t>(samplesThisFrame));
            if (fm1Buf)
                _fmChain1.processInt16(fm1Buf, static_cast<int32_t>(samplesThisFrame));
        }
    }
    /// endregion </Process AY>

    /// region <Process beeper>
    if (soundOff)
    {
        // The beeper only tracked its level this frame (no deltas were generated)
        memset(_beeperBuffer, 0x00, _beeperAudioDescriptor.memoryBufferSizeInBytes);
    }
    else
    {
        // Finalize the beeper's blip_buf frame — produces band-limited output
        _beeper->handleFrameEnd(frameDuration);

        // Cross-check blip's internal fractional accumulator against ours. Both
        // are driven by the same clock ratio and stay in lockstep; >1 sample
        // divergence indicates an accumulator reset bug (logged, not asserted -
        // snapshot load / reset may legitimately differ for 1 frame)
        {
            int blipRead = _beeper->getLastSamplesRead();
            int diff = blipRead - static_cast<int>(samplesThisFrame);
            if (diff > 1 || diff < -1)
            {
                if ((_blipMismatchCount++ % 256) == 0)
                {
                    LOGWARNING("SoundManager: blip delivered %d samples, accumulator expects %zu", blipRead,
                                samplesThisFrame);
                }
            }

            // Pad shortfall with the last delivered value so the mixer never
            // consumes a stale tail (blip can be 1 short right after a reset)
            if (blipRead >= 1 && static_cast<size_t>(blipRead) < samplesThisFrame)
            {
                for (size_t i = blipRead; i < samplesThisFrame; i++)
                {
                    _beeperBuffer[i * 2] = _beeperBuffer[(blipRead - 1) * 2];
                    _beeperBuffer[i * 2 + 1] = _beeperBuffer[(blipRead - 1) * 2 + 1];
                }
            }
        }

        // Beeper chain: operates on alias-free blip_buf output (HQ only, see above)
        _beeperChain.processInt16(_beeperBuffer, static_cast<int32_t>(samplesThisFrame));
    }
    /// endregion </Process beeper>

    /// region <Registry-driven mixing with mute/solo/volume + peak calculation>
    // Finalize Covox frame (DC removal etc.) before mixing
    if (_covox)
    {
        if (soundOff)
            memset(_covox->getBuffer(), 0x00, AudioFrameDescriptor::memoryBufferSizeInBytes);
        else
            _covox->handleFrameEnd(samplesThisFrame);
    }
    if (_modelAudio)
    {
        // The frame always ends for the device (machine state); sound off renders nothing
        _modelAudio->AudioFrameEnd(soundOff ? 0 : samplesThisFrame);
        if (soundOff)
            memset(_modelAudio->AudioBuffer(), 0x00, AudioFrameDescriptor::memoryBufferSizeInBytes);
    }

    // CD drives: their line output for this frame (nothing while they do not play)
    renderCdAudio(soundOff ? 0 : samplesThisFrame);

#ifdef UNREALNG_HAVE_OPL4
    // Finalize MoonSound frame (advance the core to the frame end; render)
    if (_moonsound)
        _moonsound->handleFrameEnd(samplesThisFrame);
#endif

    // Finalize GS frame: coprocessor catch-up to the frame end + blip drain
    // into the registry buffer
    if (_gs)
        _gs->handleFrameEnd(samplesThisFrame);
    publishGsStats();

    // Slot-built cards: run to the frame end and render their rows
    for (ICardAudio* card : _slotCards)
        card->FrameEnd(samplesThisFrame);

    // The cards' SSG rows: the same AY / SSG tone voicing and then the same AY character chain (punch, room; HQ
    // only) as the socket's chips above (sound off: a gap)
    for (CardSsgRow& v : _cardSsgRows)
    {
        // The card restarted its render layers (a TTD restore): the voicing and the chain restart with them, so the
        // row after a restore does not depend on what played before it - the card's contract for its rows
        if (v.card->RenderEpoch() != v.renderEpoch)
        {
            v.stage->reset();
            v.chain->reset();
            v.renderEpoch = v.card->RenderEpoch();
        }
        int16_t* row = soundOff ? nullptr : v.card->SsgMixerBuffer(v.type);
        if (row)
        {
            v.stage->process(row, samplesThisFrame);
            v.chain->processInt16(row, static_cast<int32_t>(samplesThisFrame));
        }
        else
            v.stage->invalidateHistory();
    }

    // NOTE: _turboSound->handleFrameEnd() is NOT called again here. It
    // already ran once at the top of this function (word-queue drain, §6.1)
    // and is "always called" - once.

    // Determine if any device has solo active
    bool soloActive = false;
    for (const auto& d : _devices)
    {
        if (d.solo)
        {
            soloActive = true;
            break;
        }
    }

    // Clear output buffer before mixing
    memset(_outBuffer, 0, samplesThisFrame * AUDIO_CHANNELS * sizeof(int16_t));
    if (_wideMix)
    {
        // Wide path (5.2): the float bus is zeroed here; _outBuffer is fully
        // rewritten by the limiter quantisation after the mix.
        memset(_mixBus, 0, samplesThisFrame * AUDIO_CHANNELS * sizeof(float));
    }

    // Mix each device according to audibility rules and compute peaks
    for (auto& d : _devices)
    {
        if (soundOff)
        {
            // All sources are silent; the output buffer is already cleared
            d.peak = 0.0f;
            d.activeRecently = false;
            continue;
        }

        // Audibility: if any solo is active, only soloed devices are audible;
        // otherwise, non-muted devices are audible
        bool audible = soloActive ? d.solo : !d.mute;

        // A part of the model audio source (the Next's AYs and DAC): its mute / solo / volume are in the device's own
        // mix already (applyModelAudioParts), its meter is the device's. The device's one buffer is mixed with the
        // first part, at unity, where the COVOX row of a device without parts mixes it
        const int16_t* srcBuffer = nullptr;
        if (const int part = _modelAudio ? modelAudioPart(d.type) : -1; part >= 0)
        {
            d.peak = _modelAudio->AudioPartPeak(static_cast<size_t>(part));
            d.activeRecently = _modelAudio->AudioPartActive(static_cast<size_t>(part));
            if (part != 0)
                continue;
            audible = true;
            srcBuffer = _modelAudio->AudioBuffer();  // the lead part, whatever its row (the Next's AY 1, P2.666's AY 1)
        }

        // Get the device's buffer
        if (!srcBuffer)
        switch (d.type)
        {
            case AudioSourceType::Beeper:
                srcBuffer = _beeperBuffer;
                break;
            case AudioSourceType::AY1_All:
                srcBuffer = _turboSound ? _turboSound->getChipBuffer(0) : nullptr;
                break;
            case AudioSourceType::AY2_All:
                srcBuffer = _turboSound ? _turboSound->getChipBuffer(1) : nullptr;
                break;
            case AudioSourceType::FM1:
                srcBuffer = _turboSound ? _turboSound->getFmBuffer(0) : nullptr;
                break;
            case AudioSourceType::FM2:
                srcBuffer = _turboSound ? _turboSound->getFmBuffer(1) : nullptr;
                break;
            case AudioSourceType::COVOX:
                // The machine's own DAC where it owns the row (the Sprinter's; the Pentagon 2.666's is a part, mixed
                // above), else the card: never the device's whole buffer a second time (the Next's parts have rows)
                srcBuffer = modelOwnsCovoxRow() ? _modelAudio->AudioBuffer() : _covox ? _covox->getBuffer() : nullptr;
                break;
            case AudioSourceType::CovoxCard:
                srcBuffer = _covox ? _covox->getBuffer() : nullptr;
                break;
            case AudioSourceType::GeneralSound:
                srcBuffer = _gs ? _gs->getBuffer() : nullptr;
                break;
            case AudioSourceType::GeneralSoundMp3:
                srcBuffer = _gs ? _gs->getAuxBuffer() : nullptr;
                break;
            case AudioSourceType::CdAudio0:
            case AudioSourceType::CdAudio1:
            case AudioSourceType::CdAudio2:
            case AudioSourceType::CdAudio3:
                srcBuffer = cdAudioBuffer(CdAudioUnitOf(d.type));
                if (!srcBuffer)
                {
                    // Not playing: no buffer, no work - and the meter falls to zero
                    d.peak = 0.0f;
                    d.activeRecently = false;
                }
                break;
#ifdef UNREALNG_HAVE_OPL4
            case AudioSourceType::Moonsound_FM:
                srcBuffer = _moonsound ? _moonsound->getFmBuffer() : nullptr;
                break;
            case AudioSourceType::Moonsound_PCM:
                srcBuffer = _moonsound ? _moonsound->getPcmBuffer() : nullptr;
                break;
#endif
            default:
                srcBuffer = slotCardBuffer(d.type);
                break;
        }

        if (!srcBuffer)
            continue;

        // Compute peak and activity (always, even if muted — for UI meters). The largest |sample| in integers, scaled
        // once: |s| / 32768 is exact and ordered as |s| is, so this is the largest of the scaled values
        int32_t peakAbs = 0;
        for (size_t i = 0; i < samplesThisFrame * AUDIO_CHANNELS; i++)
            peakAbs = std::max(peakAbs, std::abs(static_cast<int32_t>(srcBuffer[i])));
        const float peak = static_cast<float>(peakAbs) / 32768.0f;
        const bool modelPart = _modelAudio && modelAudioPart(d.type) >= 0;  // the meter came from the device
        if (!modelPart)
            d.peak = peak;
        if (modelPart)
        {
            // Peak and activity: the device's part meter (read above), not the shared buffer's
        }
        else if (d.type == AudioSourceType::GeneralSound)
        {
            // Peak amplitude alone is the wrong signal for GS: a DAC channel
            // latched away from centre by a command (a one-shot digi sample's
            // last byte, a firmware self-test tone) and then left alone
            // renders as a constant-but-non-zero PCM level forever after, so
            // a naive peak > threshold check reads as permanently "active"
            // once anything has ever touched a channel - not just while the
            // card is actually playing. hadAudioActivityLastFrame() is the
            // signal the HUD nudge is held from (AudioActivityIndicators).
            d.activeRecently = _gs && _gs->hadAudioActivityLastFrame();
        }
        else if (d.type == AudioSourceType::GeneralSoundMp3)
        {
            d.activeRecently = _gs && _gs->hadAuxAudioActivityLastFrame();
        }
        else if (d.type == AudioSourceType::Beeper)
        {
            // Same reason as GS: a beeper (or tape level) left high renders
            // as a constant non-zero output - silence, not activity
            d.activeRecently = _beeper->hadSoundLastFrame();
        }
        else if (CdAudioUnitOf(d.type) >= 0)
        {
            // Silence on the disc (a pregap, a quiet passage) is not activity
            IdeController* cdBoard = _context->pIdeController;
            CdAudioPlayer* player = cdBoard ? cdBoard->CdAudio(CdAudioUnitOf(d.type)) : nullptr;
            d.activeRecently = player && player->HadSoundLastFrame();
        }
        else if (d.type == AudioSourceType::COVOX || d.type == AudioSourceType::CovoxCard)
        {
            // Same again for a DAC latched away from 0x80 (DC removal is off
            // by default)
            d.activeRecently = d.type == AudioSourceType::COVOX && modelOwnsCovoxRow()
                                   ? _modelAudio->AudioHadSoundLastFrame()
                                   : _covox && _covox->hadSoundLastFrame();
        }
        else
        {
            d.activeRecently = (peak > AUDIO_ACTIVITY_PEAK);
        }

        // Mix into output if audible. A silent buffer adds +0 to every sample: nothing to mix
        if (audible && (modelPart || d.volume > 0.0f) && peakAbs != 0)
        {
            float vol = modelPart ? 1.0f : d.volume;
            if (_wideMix)
            {
                // Wide path (5.2): unclipped float accumulation - clipping
                // is the master limiter's job alone.
                for (size_t i = 0; i < samplesThisFrame * AUDIO_CHANNELS; i++)
                    _mixBus[i] += static_cast<float>(srcBuffer[i]) * vol;
            }
            else
            {
                for (size_t i = 0; i < samplesThisFrame * AUDIO_CHANNELS; i++)
                {
                    int32_t mixed = _outBuffer[i] + static_cast<int32_t>(srcBuffer[i] * vol);
                    // Saturating add
                    _outBuffer[i] = static_cast<int16_t>(std::clamp(mixed, -32768, 32767));
                }
            }
        }
    }
    /// endregion </Registry-driven mixing>

    // The metered channels (MoonSound's FM channels and PCM slots) of the rows somebody reads
    if (!soundOff)
        readMixerChannelMeters();

    // HUD audio nudges: the LEDs just computed, held for a second - one
    // measurement, so every nudge agrees with its LED
    _activityIndicators.endFrame(_context->emulatorId, _devices,
                                 _gs && _gs->implementation() == GSCardImplementation::NGS,
                                 _gs && _gs->hadDmaActivityLastFrame(), _gs && _gs->hadHostTransferActivityLastFrame());

    if (_wideMix)
    {
        // Master DC blocker + soft limiter (5.2), then a single int16
        // quantisation (round-to-nearest). The wide path may differ from the
        // legacy path by +-1 LSB by design; R6 guarantees byte-identity only
        // for the legacy branch, taken when no MoonSound device is attached.
        _limiter.Process(_mixBus, samplesThisFrame);
        for (size_t i = 0; i < samplesThisFrame * AUDIO_CHANNELS; i++)
        {
            const long rounded = std::lrintf(_mixBus[i]);
            _outBuffer[i] = static_cast<int16_t>(std::clamp(rounded, -32768L, 32767L));
        }
    }

#ifdef ENABLE_RECORDING
    // Capture audio for recording BEFORE muting
    // This ensures recordings get the actual audio, not silence
    if (_context->pRecordingManager && _context->pRecordingManager->IsRecording())
    {
        _context->pRecordingManager->CaptureAudio(_outBuffer, samplesThisFrame * AUDIO_CHANNELS);
    }
#endif

    // The frame audio taps (the GUI window recording): the same vantage as the recording above
    if (hasFrameAudioTaps())
    {
        std::lock_guard<std::mutex> lock(_frameAudioTapMutex);
        const uint64_t frame = _context->emulatorState.frame_counter;
        for (const auto& entry : _frameAudioTaps)
            entry.second(_outBuffer, samplesThisFrame, frame);
    }

    // The haptic feed's streams (the same vantage); nothing to do without one
    if (!_hapticTaps.empty())
        captureHapticTaps(samplesThisFrame);

    /// region <Analyzer audio tap (MCP automation)>
    // Post-mix, pre-mute/DRC vantage — identical to the recording tap above.
    // One dispatch per stereo frame; guarded so the common case (no analyzer
    // subscribed) costs a single branch.
    if (_context->pDebugManager)
    {
        AnalyzerManager* analyzerManager = _context->pDebugManager->GetAnalyzerManager();
        if (analyzerManager && analyzerManager->hasAudioSampleSubscribers())
        {
            // The master mix, or the one device a capture asked for (its own buffer, before mute / volume)
            const int16_t* tap = _outBuffer;
            const auto source = static_cast<AudioSourceType>(analyzerManager->audioTapSource());
            if (source != AudioSourceType::MasterMix)
            {
                const int16_t* device = deviceBuffer(source);
                tap = device ? device : nullptr;
            }
            for (size_t i = 0; tap && i < samplesThisFrame; i++)
            {
                analyzerManager->dispatchAudioSample(tap[i * AUDIO_CHANNELS], tap[i * AUDIO_CHANNELS + 1]);
            }
        }
    }
    /// endregion </Analyzer audio tap>

    // Enqueue generated sound data via previously registered application callback
    // Note: Audio callbacks are cleared when emulator loses audio device access to prevent
    // multiple emulators from using the same audio device simultaneously
    // Use memory_order_acquire to ensure we see the latest values written by the UI thread
    AudioCallback callback = _context->pAudioCallback.load(std::memory_order_acquire);
    void* obj = _context->pAudioManagerObj.load(std::memory_order_acquire);

    // A run not paced to real time (a HostOutputHold): the host gets nothing, as while paused
    if (callback && obj && isHostOutputHeld())
    {
        _hostFramesHeld.fetch_add(1, std::memory_order_relaxed);
    }
    else if (callback && obj)
    {
        // If muted, send silence instead of actual audio.
        // No need to send silence if sound generation is disabled -
        // buffer was already zeroed out in SoundManager::handleFrameStart() method
        if (_feature_sound_enabled && _mute)
        {
            // Zero out the buffer (silence)
            memset(_outBuffer, 0, samplesThisFrame * AUDIO_CHANNELS * sizeof(int16_t));
        }

        // DRC rate control (audio-sync design, Fix 2): trim the resample
        // ratio from ring occupancy, once per frame
        updateDrcControl();

        // DRC resampler stage. Sits AFTER the recording tap above - recording
        // always receives the pure CORE_RATE stream - and BEFORE the device
        // callback. At unity ratio (controller disengaged) this is a
        // bit-exact memcpy bypass.
        const int16_t* deviceIn = _outBuffer;
        size_t deviceInFrames = samplesThisFrame;
        if (_outputDelayFrames > 0 || !_outputDelayLine.empty())
        {
            // Whole-frame delay line (temporal video effects): this frame goes in,
            // the one from _outputDelayFrames ago comes out; silence while it fills
            _outputDelayLine.emplace_back(_outBuffer, _outBuffer + samplesThisFrame * AUDIO_CHANNELS);
            while (_outputDelayLine.size() > static_cast<size_t>(_outputDelayFrames) + 1)
                _outputDelayLine.pop_front();  // the delay shrank: drop the oldest
            if (_outputDelayLine.size() > static_cast<size_t>(_outputDelayFrames))
            {
                _delayedOut = std::move(_outputDelayLine.front());
                _outputDelayLine.pop_front();
            }
            else
            {
                _delayedOut.assign(samplesThisFrame * AUDIO_CHANNELS, 0);
            }
            deviceIn = _delayedOut.data();
            deviceInFrames = _delayedOut.size() / AUDIO_CHANNELS;
        }
        size_t deviceFrames =
            _drcResampler.process(deviceIn, deviceInFrames, _deviceBuffer, DEVICE_BUFFER_FRAMES);

        _hostFramesDelivered.fetch_add(1, std::memory_order_relaxed);
        const int16_t* const deviceBegin = _deviceBuffer;
        const int16_t* const deviceEnd = deviceBegin + deviceFrames * AUDIO_CHANNELS;
        if (std::any_of(deviceBegin, deviceEnd, [](int16_t v) { return v != 0; }))
            _hostFramesAudible.fetch_add(1, std::memory_order_relaxed);

        try
        {
            callback(obj, _deviceBuffer, deviceFrames * AUDIO_CHANNELS);

            // The frame's sound ends where the callback left the ring's stream, or as many frames later as the delay
            // line still holds it back
            const AudioDeviceDescriptor* device = _context->pAudioDeviceDescriptor.load(std::memory_order_acquire);
            if (device)
            {
                _frameAudioEnd = device->streamWritten.load(std::memory_order_acquire) +
                                 static_cast<uint64_t>(_outputDelayFrames) * deviceFrames;
                _frameAudioFrames = static_cast<uint32_t>(deviceFrames);
                _frameAudioEndValid = true;
            }
        }
        catch (const std::exception& e)
        {
            // Log error but don't crash - audio callback failure shouldn't stop emulation
            LOGERROR("SoundManager::handleFrameEnd - Audio callback failed: %s\n", e.what());
        }
        catch (...)
        {
            // Log error but don't crash - audio callback failure shouldn't stop emulation
            LOGERROR("SoundManager::handleFrameEnd - Audio callback failed with unknown exception\n");
        }
    }
}

bool SoundManager::takeFrameAudioEnd(uint64_t* streamFrame, uint32_t* deviceFramesPerFrame)
{
    const bool valid = _frameAudioEndValid;
    _frameAudioEndValid = false;
    if (valid)
    {
        if (streamFrame)
            *streamFrame = _frameAudioEnd;
        if (deviceFramesPerFrame)
            *deviceFramesPerFrame = _frameAudioFrames;
    }
    return valid;
}

/// DRC PI controller (audio-sync design 5.1): holds ring occupancy at
/// DRC_TARGET_MS by trimming the resample ratio within +-0.5%. Ring
/// occupancy IS the A/V offset, so this defines and stabilizes lip-sync.
/// Sign: ring too full => producing faster than the DAC consumes => emit
/// fewer output samples per input sample => negative trim.
void SoundManager::updateDrcControl()
{
    const std::atomic<uint32_t>* occCell = _context->pAudioRingOccupancy.load(std::memory_order_acquire);
    const bool engaged = occCell != nullptr && !_context->config.turbo_mode && _feature_sound_enabled;

    if (!engaged)
    {
        _drcResampler.setRatio(1.0);
        _drcErrIntegral = 0.0;
        _drcOccFiltered = -1.0;
        _drcTrim.store(0.0, std::memory_order_relaxed);
        return;
    }

    // Device native rate (audio-sync Fix 3): base resample ratio dev/core;
    // ring occupancy is measured in DEVICE-rate frames
    const uint32_t devRateRaw = _context->pAudioDeviceSampleRate.load(std::memory_order_relaxed);
    const double devRate = (devRateRaw == 0) ? static_cast<double>(_coreRate)
                                             : static_cast<double>(devRateRaw);
    // a machine clock faster than the T-states' base plays the same samples in less time
    const double baseRatio = devRate / static_cast<double>(_coreRate) / _machineClockScale;

    const double occMs = occCell->load(std::memory_order_relaxed) * 1000.0 / devRate;

    if (_drcOccFiltered < 0.0)
        _drcOccFiltered = occMs;  // Seed the EMA on first engagement
    else
        _drcOccFiltered += DRC_EMA_ALPHA * (occMs - _drcOccFiltered);

    // The error is scaled by the default target whatever the setpoint: the gains were tuned for it, and scaling by a
    // lower setpoint (lowlatency) multiplies the loop gain by 40 / setpoint - on a device that pulls 10 ms at a time
    // (WASAPI) the trim then swung rail to rail every few seconds, an audible pitch wobble
    updateLowLatencyTarget();
    const double target = drcTargetMs();
    const double err = (_drcOccFiltered - target) / DRC_TARGET_MS;

    // Soft deadband: inside the band the error is noise, above it the band
    // width is subtracted (unit slope, continuous at the edge - no chatter).
    const double effErr = (err > DRC_ERR_DEADBAND)    ? err - DRC_ERR_DEADBAND
                          : (err < -DRC_ERR_DEADBAND) ? err + DRC_ERR_DEADBAND
                                                      : 0.0;

    // Anti-windup, two rules (GS pitch-drift investigation, 2026-09-20):
    // 1. The integral may only hold what the actuator can use:
    //    KI * I <= DRC_MAX_TRIM. The former +-50 clamp let KI*I reach 8x the
    //    +-0.5% output rail, so any sustained disturbance pinned I at the
    //    clamp - seconds of railed, wrong-signed trim afterwards, audible as
    //    the whole mix gliding +-8.6 cents (GS modules expose it loudest).
    // 2. While the output is railed, back-calculate I from the saturated
    //    output instead of accumulating: I stays consistent with what is
    //    actually being produced, so the output leaves the rail the first
    //    frame the error allows instead of unwinding for ~100 frames.
    const double integralLimit = DRC_MAX_TRIM / DRC_KI;
    double trim = -(DRC_KP * effErr + DRC_KI * _drcErrIntegral);
    if (trim > DRC_MAX_TRIM || trim < -DRC_MAX_TRIM)
    {
        trim = std::clamp(trim, -DRC_MAX_TRIM, DRC_MAX_TRIM);
        _drcErrIntegral = std::clamp(-(trim + DRC_KP * effErr) / DRC_KI, -integralLimit, integralLimit);
    }
    else
    {
        _drcErrIntegral = std::clamp(_drcErrIntegral + effErr, -integralLimit, integralLimit);
    }

    _drcResampler.setRatio(baseRatio * (1.0 + trim));
    _drcTrim.store(trim, std::memory_order_relaxed);
}

void SoundManager::updateLowLatencyTarget()
{
    const AudioDeviceDescriptor* desc = _context->pAudioDeviceDescriptor.load(std::memory_order_acquire);
    const bool active = _feature_lowlatency.load(std::memory_order_relaxed) && desc != nullptr;
    const double ms =
        desc ? _llTarget.Update(active, desc->troughWindows.load(std::memory_order_acquire),
                                desc->troughFrames.load(std::memory_order_relaxed),
                                desc->underruns.load(std::memory_order_relaxed),
                                desc->sampleRate.load(std::memory_order_relaxed))
             : _llTarget.Update(false, 0, LowLatencyTarget::kNoTrough, 0, 0);
    _llTargetMs.store(ms, std::memory_order_relaxed);
    _llTargetRaises.store(_llTarget.Raises(), std::memory_order_relaxed);
}

double SoundManager::drcTargetMs() const
{
    if (_feature_lowlatency.load(std::memory_order_relaxed))
        return _llTargetMs.load(std::memory_order_relaxed);
    return DRC_TARGET_MS;
}

bool SoundManager::ttdPinsTurboSoundRender() const
{
    return _context && _context->pFeatureManager && _context->pFeatureManager->isTtdTimelineBound();
}

bool SoundManager::ttdRecordsTurboSoundRender() const
{
    return _context && _context->pFeatureManager && _context->pFeatureManager->isTtdRecordingActive() &&
           !_context->ttdReplayActive;
}

/// @brief Update feature cache flags from FeatureManager.
///
/// This method is automatically called by FeatureManager::onFeatureChanged() whenever
/// sound-related feature states change. It updates cached boolean flags to avoid
/// repeated hash map lookups in hot paths (handleStep is called ~70,000 times/frame).
///
/// @note Do NOT call directly - use FeatureManager API to change states.
///
/// **Triggered by (CLI):**
/// ```bash
/// feature sound off       # Disables sound generation (~18% CPU savings)
/// feature sound on        # Re-enables sound generation
/// feature soundhq off     # Switches to low-quality DSP (~15% CPU savings)
/// feature soundhq on      # Switches to high-quality DSP (FIR + oversampling)
/// ```
///
/// **Triggered by (API):**
/// ```cpp
/// context->pFeatureManager->setFeature("sound", false);
/// context->pFeatureManager->setFeature("soundhq", true);
/// ```
///
/// **Propagation Flow:**
/// ```
/// User CLI/API → FeatureManager::setFeature()
///     ↓
/// FeatureManager::onFeatureChanged()
///     ↓
/// SoundManager::UpdateFeatureCache()  ← YOU ARE HERE
///     ↓
/// _feature_sound_enabled, _feature_soundhq_enabled updated
///     ↓
/// Hot paths (handleStep) use cached flags
/// ```
void SoundManager::UpdateFeatureCache()
{
    if (_context && _context->pFeatureManager)
    {
        bool newSoundEnabled = _context->pFeatureManager->isEnabled(Features::kSoundGeneration);
        _feature_soundhq_enabled = _context->pFeatureManager->isEnabled(Features::kSoundHQ);

        _feature_sound_enabled = newSoundEnabled;
        _feature_lowlatency.store(_context->pFeatureManager->isEnabled(Features::kLowLatency),
                                  std::memory_order_relaxed);

        // Propagate the effective HQ flag (feature state minus the turbo override) to TurboSound. From the thread that
        // runs the frames (or before the first frame) at once. From any other thread (GUI, WebAPI, CLI toggling a
        // feature while the machine runs) NOT here: the device's setters settle the step gate, i.e. run stepAt -
        // concurrently with the emulation thread's own stepAt on the same buffers (ASan: emplace_back on the
        // quiet-ticks vector, SIGSEGV). handleFrameStart hands the flag over on the emulation thread every frame
        if (_turboSound)
        {
            const std::thread::id owner = _emulationThread.load(std::memory_order_relaxed);
            if (owner == std::thread::id() || owner == std::this_thread::get_id())
                _turboSound->setHQEnabled(isHQActive());
        }

        // GS personality follows the gs_lightweight feature (runtime
        // switching design): ON fits the lightweight card, OFF returns to
        // the configured [SOUND] GSType personality - the config file is
        // never touched. Requested here, applied at the next frame
        // boundary (the switch recreates the card). Driven by an actual
        // feature TRANSITION only: this cache refresh runs on every
        // FeatureManager notification (any feature), and re-requesting the
        // configured personality each time would silently revert a runtime
        // WebAPI switch_personality override at the next unrelated feature
        // event (observed live: LW -> LLE switch reverted within 38 ms by a
        // ring-error feature refresh while GSType=LW was configured)
        const bool gsLightweightOn = _context->pFeatureManager->isEnabled(Features::kGSLightweight);
        if (gsLightweightOn != _gsLightweightFeatureWasOn)
        {
            _gsLightweightFeatureWasOn = gsLightweightOn;
            // The feature means "lightweight instead of the Z80 card"; it
            // never replaces a fitted NeoGS (neogs-tdd.md §7.1)
            const bool neoGSFitted = _gs && _gs->implementation() == GSCardImplementation::NGS;
            if (neoGSFitted)
            {
                // nothing to do
            }
            else if (gsLightweightOn)
            {
                requestGeneralSoundCardSwitch(GSTypeKind::LW);
            }
            else if (_context->config.sound.gsTypeKind == GSTypeKind::Z80
                     || _context->config.sound.gsTypeKind == GSTypeKind::LW)
            {
                requestGeneralSoundCardSwitch(_context->config.sound.gsTypeKind);
            }
        }
    }
    else
    {
        // Fallback: if FeatureManager unavailable, ensure sound is ON by default
        LOGWARNING("SoundManager::UpdateFeatureCache - FeatureManager unavailable, defaulting sound ON");
        _feature_sound_enabled = true;
        _feature_soundhq_enabled = true;
    }
}

void SoundManager::setTurboLowQualityOverride(bool enabled)
{
    // The device's render state belongs to the emulation thread: handleFrameStart hands the switch over
    _turboLowQualityOverride.store(enabled, std::memory_order_relaxed);
}

/// endregion </Emulation events>

/// region <Wave file export>
bool SoundManager::openWaveFile(std::string& path)
{
    bool result = false;

    int res =
        tinywav_open_write(&_tinyWav, AUDIO_CHANNELS, (int32_t)_coreRate, TW_INT16, TW_INTERLEAVED, path.c_str());

    if (res == 0 && _tinyWav.file)
    {
        result = true;
    }

    return result;
}

void SoundManager::closeWaveFile()
{
    if (_tinyWav.file)
    {
        tinywav_close_write(&_tinyWav);
    }
}

void SoundManager::SoundManager::writeToWaveFile(uint8_t* buffer, size_t len)
{
    // Convert length from bytes to samples (stereo sample still counts as single)
    size_t lengthInSamples = len / AUDIO_CHANNELS / sizeof(uint16_t);

    // Save using method with Int16 samples input
    tinywav_write_i(&_tinyWav, buffer, static_cast<int>(lengthInSamples));
}

/// endregion </Wave file export>

/// region <General Sound personality switching>

void SoundManager::attachGeneralSoundHistory()
{
    if (_gs == nullptr)
        return;
    if (!_gsHistory)
    {
        _gsHistory = std::make_unique<GSHistory>([context = _context]() { return GSHistoryDevice(context); },
                                                 "GS port and activity events", GSPortTraceRecorder::kDefaultCapacity);
        _context->histories.Add(_gsHistory.get());
    }
    _gs->attachPortTrace(_gsHistory.get());
    if (!_gsExecHistory)
    {
        _gsExecHistory = std::make_unique<history::DeviceHistory<ExecRecord>>(
            [context = _context]() { return GSHistoryDevice(context) + ".cpu"; }, "instructions the card's Z80 starts",
            kExecHistoryRing);
        _gsExecHistory->EnableFastPush();
        _context->histories.Add(_gsExecHistory.get());
    }
    _gs->attachExecHistory(_gsExecHistory.get(), _context);
    if (!_gsCommandLog)
    {
        _gsCommandLog = std::make_unique<GSCommandLog>(
            _context, &_context->histories, [context = _context]() { return GSHistoryDevice(context) + ".commands"; });
    }
    _gs->attachCommandLog(_gsCommandLog.get());
    if (!_gsHostDriver)
        _gsHostDriver = std::make_shared<GSHostDriver>(_context);
}

GeneralSoundCard* SoundManager::createGeneralSoundCard(GSTypeKind kind) const
{
    switch (kind)
    {
        case GSTypeKind::Z80:
        {
            // LLE: second Z80 (unreal-z80) coprocessor + gs105a firmware. The ROM is
            // optional - loadROM warns and runs zeroed when missing, so a
            // config error never blocks the machine
            auto* card = new SoundChip_GeneralSound(_context, _context->config.sound.gsRamKB, _coreRate);
            card->loadROM(_context->config.gs_rom_path);
            return card;
        }
        case GSTypeKind::LW:
            // Lightweight personality: same mailbox contract, in-tree player,
            // no ROM (loadROM would only warn) - the virtual RAM geometry
            // still comes from [SOUND] GSRamSize for the 20/21/23 queries
            return new SoundChip_GSLightweight(_context, _context->config.sound.gsRamKB, _coreRate);
        case GSTypeKind::NGS:
        {
            // NeoGS: flash image from [NGS] Flash; loadROM cold-boots the card
            // into its configured boot mode. A missing image warns and leaves
            // the card fitted but idle
            auto* card = new SoundChip_NeoGS(_context, _context->config.ngs, _coreRate);
            card->loadROM(_context->config.ngs.flashPath);
            return card;
        }
        default:
            // BASS folded into LW at config parse; NONE maps to no device
            LOGWARNING("SoundManager: GSType %u maps to no creatable personality - no General Sound card",
                       static_cast<unsigned>(kind));
            return nullptr;
    }
}

void SoundManager::syncGeneralSoundAuxDevice()
{
    const bool wanted = _gs && _gs->getAuxBuffer();
    auto it = std::find_if(_devices.begin(), _devices.end(),
                           [](const AudioDeviceInfo& d) { return d.type == AudioSourceType::GeneralSoundMp3; });
    if (wanted && it == _devices.end())
        _devices.push_back({AudioSourceType::GeneralSoundMp3, "NeoGS MP3", false, false, 1.0f, 0.0f, false});
    else if (!wanted && it != _devices.end())
        _devices.erase(it);
}

std::string SoundManager::generalSoundDeviceName() const
{
    return (_gs && _gs->implementation() == GSCardImplementation::NGS) ? "NeoGS" : "GS";
}

bool SoundManager::switchGeneralSoundCard(GSTypeKind target)
{
    GSCardImplementation targetImplementation = GSCardImplementation::LLE;
    if (!gsImplementationOf(target, targetImplementation))
    {
        LOGWARNING("SoundManager: personality switch target GSType %u is not switchable (Z80 | LW | NGS)",
                   static_cast<unsigned>(target));
        return false;
    }

    if (!_gs)
    {
        LOGWARNING("SoundManager: personality switch requested but no General Sound card is fitted ([SOUND] GSType)");
        return false;
    }

    if (_gs->implementation() == targetImplementation)
        return true; // already the requested personality

    // FR-4: the switch changes the device set under any TTD history: the coordinator ends the session and drops its
    // history (no checkpoint could restore the outgoing card into the new one); a refusal is also reported at request
    // time
    coordinator::MachineOp op;
    op.kind = coordinator::OpKind::GsCardSwitch;
    op.summary = std::string(gsImplementationLabel(_gs->implementation())) + " -> " +
                 gsImplementationLabel(targetImplementation);
    op.sessionReason = "gs-card-switch";
    bool switched = false;
    const coordinator::OpResult result =
        coordinator::RunCommit(_context->pMachineOps, std::move(op), [&](coordinator::OpStage& stage) {
            stage.CommitPoint();
            switched = switchGeneralSoundCardNow(target, targetImplementation);
            if (!switched)
                stage.error = "the General Sound card could not be switched";
            return switched;
        });
    if (result.status == coordinator::OpStatus::Refused)
        LOGWARNING("SoundManager: %s", result.reason.c_str());
    return switched;
}

bool SoundManager::switchGeneralSoundCardNow(GSTypeKind target, GSCardImplementation targetImplementation)
{
    const char* from = gsImplementationLabel(_gs->implementation());
    const char* to = gsImplementationLabel(targetImplementation);

    // 1. Snapshot the outgoing card: host-visible mailbox, activity counters
    //    and the v1 module handoff payload (only the lightweight card
    //    captures one - its upload store survives the parse)
    const GSForwardMailbox mailbox = _gs->snapshotMailbox();
    const GSActivityCounters counters = _gs->getActivityCounters();
    std::vector<uint8_t> moduleBytes;
    bool wasPlaying = false;
    const bool hadModule = _gs->captureModuleUpload(moduleBytes, wasPlaying);
    // The outgoing card's TTD slot - captured before delete below, since
    // it's read through the about-to-be-freed pointer (see 3b.)
    const ttd::TTDDeviceType outgoingTtdType = _gs->TTDType();

    // 2. Unregister the host ports first - the decoder holds the outgoing
    //    card's raw pointer and must never dispatch into a deleted object
    auto* decoder = _context->pPortDecoder;
    if (decoder)
    {
        decoder->UnregisterPortHandler(GeneralSoundCard::PORT_DATA);
        decoder->UnregisterPortHandler(GeneralSoundCard::PORT_COMMAND);
        decoder->UnregisterPortHandler(GeneralSoundCard::PORT_CONTROL);
    }

    // 3. Construct the target (the LLE loads its firmware ROM inside the
    //    factory); on failure roll the ports back onto the surviving card
    GeneralSoundCard* card = createGeneralSoundCard(target);
    if (!card)
    {
        if (decoder)
        {
            decoder->RegisterPortHandler(GeneralSoundCard::PORT_DATA, _gs, static_cast<PortTagSet>(PortTag::SoundGs));
            decoder->RegisterPortHandler(GeneralSoundCard::PORT_COMMAND, _gs, static_cast<PortTagSet>(PortTag::SoundGs));
            decoder->RegisterPortHandler(GeneralSoundCard::PORT_CONTROL, _gs, static_cast<PortTagSet>(PortTag::SoundGs));
        }
        LOGERROR("SoundManager: General Sound personality switch to %s failed at construction - keeping %s", to, from);
        return false;
    }

    delete _gs;
    _gs = card;
    attachGeneralSoundHistory();

    // 3b. Re-point the TTD peripheral registry at the new card. TTD registers
    //     the GS slot by raw pointer only at StartRecording/session load
    //     (RegisterModelPeripherals) - without this, a switch during an
    //     active recording leaves the registry holding a pointer to the card
    //     just deleted above, and the next checkpoint's TTDSaveState call is
    //     a use-after-free. LLE and LW are different device types
    //     (GeneralSound vs GeneralSoundLightweight, same split as the
    //     TurboSound/TSFM slots) so a checkpoint recorded on one personality
    //     cannot silently restore into the other - UpdatePeripheral drops the
    //     outgoing card's type and registers the new card under its own key.
    //     Safe to call unconditionally: a null TimeTravelController (TTD
    //     unavailable) no-ops.
    if (_context && _context->pTimeTravelHooks)
        _context->pTimeTravelHooks->UpdatePeripheral(outgoingTtdType, _gs);

    // 4. Re-register the host ports for the new card (#B3/#BB/#33, GS design §6)
    bool portsRegistered = true;
    if (decoder)
    {
        portsRegistered &= decoder->RegisterPortHandler(GeneralSoundCard::PORT_DATA, _gs, static_cast<PortTagSet>(PortTag::SoundGs));
        portsRegistered &= decoder->RegisterPortHandler(GeneralSoundCard::PORT_COMMAND, _gs, static_cast<PortTagSet>(PortTag::SoundGs));
        portsRegistered &= decoder->RegisterPortHandler(GeneralSoundCard::PORT_CONTROL, _gs, static_cast<PortTagSet>(PortTag::SoundGs));
    }
    if (!portsRegistered)
        LOGWARNING("SoundManager: GS host port re-registration failed after the personality switch");

    // The mixer's source name follows the card ("GS" / "NeoGS"), and the MP3
    // source exists only while a card with a second output is fitted
    for (AudioDeviceInfo& device : _devices)
    {
        if (device.type == AudioSourceType::GeneralSound)
            device.name = generalSoundDeviceName();
    }
    syncGeneralSoundAuxDevice();
    // Last: other threads see the new card only once its mixer sources are
    // renamed (the GUI rebuilds its source list when the copy changes)
    publishGeneralSoundSlot();

    // 5. Module handoff on virgin queues (running BEFORE the mailbox restore
    //    keeps the param/command/stream/D2 ordering pristine), then restore
    //    the host-visible mailbox and fold the counters - triage totals
    //    survive the handoff
    if (hadModule)
        _gs->replayModuleUpload(moduleBytes, wasPlaying);
    _gs->restoreMailbox(mailbox);
    _gs->accumulateActivityCounters(counters);

    // The slot set names the new personality, and so does the TTD configuration fingerprint (ZX-bus slots SL-6)
    if (_context->pSlotManager)
        _context->pSlotManager->FollowGeneralSoundSwitch(target);

    // The card CPU debugger's hooks go to the new card (after the handoff above ran it)
    if (_context->pDebugManager)
        _context->pDebugManager->OnGeneralSoundCardCreated();

    LOGINFO("SoundManager: General Sound personality switched %s -> %s%s", from, to,
            hadModule ? " (module upload replayed)" : "");
    return portsRegistered;
}

GeneralSoundSlot SoundManager::generalSoundSlot() const
{
    GeneralSoundSlot slot;
    {
        std::lock_guard<std::mutex> lock(_gsSlotMutex);
        slot = _gsSlot;
    }
    if (slot.kind == GSTypeKind::NGS && _context->pMediaManager)
    {
        if (const std::optional<SlotInfo> info = _context->pMediaManager->Info(SoundChip_NeoGS::SD_SLOT_ID))
            slot.sdCardImage = info->present ? info->source : std::string();
    }
    return slot;
}

void SoundManager::publishGeneralSoundSlot()
{
    GeneralSoundSlot slot;
    if (_gs)
    {
        switch (_gs->implementation())
        {
            case GSCardImplementation::LLE: slot.kind = GSTypeKind::Z80; break;
            case GSCardImplementation::LW: slot.kind = GSTypeKind::LW; break;
            case GSCardImplementation::NGS: slot.kind = GSTypeKind::NGS; break;
        }
        slot.sdCardImage = _gs->sdCardImage();
    }
    std::lock_guard<std::mutex> lock(_gsSlotMutex);
    _gsSlot = std::move(slot);
}

bool SoundManager::requestGeneralSoundCardSwitch(GSTypeKind target, std::string* error)
{
    GSCardImplementation targetImplementation;
    if (!gsImplementationOf(target, targetImplementation))
        return false;

    // A real change the coordinator's rules refuse (FR-4, see switchGeneralSoundCard)
    if (_gs && _gs->implementation() != targetImplementation && _context->pMachineOps)
    {
        coordinator::MachineOp op;
        op.kind = coordinator::OpKind::GsCardSwitch;
        const coordinator::OpResult asked = _context->pMachineOps->WouldRefuse(op);
        if (!asked.Ok())
        {
            if (error)
                *error = asked.reason;
            return false;
        }
    }

    // A real change goes through the slot plan (ZX-bus slots SL-6): it may only replace the card in the GS slot
    if (_gs && _gs->implementation() != targetImplementation && _context->pSlotManager)
    {
        const std::string refusal = _context->pSlotManager->GeneralSoundSwitchRefusal(target);
        if (!refusal.empty())
        {
            if (error)
                *error = refusal;
            return false;
        }
    }

    _pendingGSSwitch.store(static_cast<uint8_t>(target), std::memory_order_release);
    return true;
}

/// endregion </General Sound personality switching>

/// region <Port interconnection>

bool SoundManager::attachToPorts()
{
    // An empty TurboSound slot claims no ports: #FFFD / #BFFD read the floating bus
    bool result = _turboSound ? _turboSound->attachToPorts(_context->pPortDecoder) : true;

    // SoundDrive/Covox is a self-decoding device (Covox::tryClaimOut/In):
    // its Fitment (Mono #FB only vs Quad mode-1+mode-2) is baked in at
    // construction from config.sound.sd/covoxFB, so registration is just
    // "plug the card in" - no per-port wiring, and no exact-address
    // dispatch-map slot to collide with WD1793 or anything else.
    if (_covox && _context->pPortDecoder)
    {
        result &= _context->pPortDecoder->RegisterSelfDecodingDevice(_covox);
    }

    // A machine without a ZX-bus (PortDecoder::ZxBusPresent: the Sprinter with no ISA
    // ZX-bus adapter in its slots) cannot reach the card: the software never sees it, its
    // Z80 would run every frame for nothing. The card the constructor built from
    // [SOUND] GSType is removed before anything registers it (the decoder exists only
    // from here on). With an adapter the card stays and is reached through the port map
    // below, the adapter calling PeripheralPortIn/Out (Sprinter ISA tdd §6)
    if (_gs && _context->pPortDecoder && !_context->pPortDecoder->ZxBusPresent())
    {
        LOGINFO("SoundManager: no ZX-bus on this machine - the %s card ([SOUND] GSType) is not fitted",
                generalSoundDeviceName().c_str());
        delete _gs;
        _gs = nullptr;
        if (_gsHistory)
        {
            _context->histories.Remove(_gsHistory.get());
            _gsHistory.reset();
        }
        if (_gsExecHistory)
        {
            _context->histories.Remove(_gsExecHistory.get());
            _gsExecHistory.reset();
        }
        _gsCommandLog.reset();
        _gsHostDriver.reset();
        if (_context->pDebugManager)
            _context->pDebugManager->OnGeneralSoundCardCreated();  // the hooks' card is gone
        _devices.erase(std::remove_if(_devices.begin(), _devices.end(),
                                      [](const AudioDeviceInfo& d) {
                                          return d.type == AudioSourceType::GeneralSound ||
                                                 d.type == AudioSourceType::GeneralSoundMp3;
                                      }),
                       _devices.end());
        publishGeneralSoundSlot();
    }

    // Attach the General Sound card to its host ports #B3/#BB/#33 (GS design
    // §6). Registered only when the card exists; the decode rows themselves
    // are static per machine model (Pentagon family table, Scorpion chain).
    if (_gs && _context->pPortDecoder)
    {
        result &= _context->pPortDecoder->RegisterPortHandler(GeneralSoundCard::PORT_DATA, _gs,
                                                             static_cast<PortTagSet>(PortTag::SoundGs));
        result &= _context->pPortDecoder->RegisterPortHandler(GeneralSoundCard::PORT_COMMAND, _gs,
                                                             static_cast<PortTagSet>(PortTag::SoundGs));
        result &= _context->pPortDecoder->RegisterPortHandler(GeneralSoundCard::PORT_CONTROL, _gs,
                                                             static_cast<PortTagSet>(PortTag::SoundGs));
        _gs->onHostBusChanged();
    }

#ifdef UNREALNG_HAVE_OPL4
    // The card owns its bus decode (low-byte full-decode observer, D4) -
    // SoundManager only routes the lifecycle call
    if (_moonsound && _context->pPortDecoder)
    {
        result &= _moonsound->attachToPorts(_context->pPortDecoder);
    }
#endif

    return result;
}

bool SoundManager::detachFromPorts()
{
    bool result = true;

    if (_turboSound)
        _turboSound->detachFromPorts();

    if (_covox && _context->pPortDecoder)
    {
        _context->pPortDecoder->UnregisterSelfDecodingDevice(_covox);
    }

    // Detach the General Sound card from #B3/#BB/#33
    if (_gs && _context->pPortDecoder)
    {
        _context->pPortDecoder->UnregisterPortHandler(GeneralSoundCard::PORT_DATA);
        _context->pPortDecoder->UnregisterPortHandler(GeneralSoundCard::PORT_COMMAND);
        _context->pPortDecoder->UnregisterPortHandler(GeneralSoundCard::PORT_CONTROL);
    }

#ifdef UNREALNG_HAVE_OPL4
    // Detach MoonSound's low-byte full-decode observer registrations
    if (_moonsound)
    {
        _moonsound->detachFromPorts();
    }
#endif

    return result;
}

/// endregion </Port interconnection>

/// region <Model audio source>

void SoundManager::attachModelAudioSource(IModelAudioSource* source)
{
    if (!source || _modelAudio == source)
        return;
    _modelAudio = source;
    source->AudioSetSampleRate(_coreRate);

    // A device with parts (the Next): one row per part, where the COVOX row would be; the device's one buffer is
    // mixed with the first part (handleFrameEnd)
    if (const size_t parts = source->AudioPartCount(); parts > 0)
    {
        // A part on a row the machine has already (the beeper) takes that row over: no second row of the type
        _modelAudioAddedRows.clear();
        for (size_t p = 0; p < parts; p++)
        {
            const AudioSourceType type = source->AudioPartType(p);
            if (device(type) != nullptr)
                continue;
            _devices.push_back({type, source->AudioPartName(p), false, false, 1.0f, 0.0f, false});
            _modelAudioAddedRows.push_back(type);
        }
        // A DAC of the board's own on the COVOX row (the Pentagon 2.666's #FB): a fitted Covox / SounDrive is a card
        // beside it, heard on a row of its own
        if (_covox != nullptr && modelAudioPart(AudioSourceType::COVOX) >= 0)
        {
            _devices.push_back({AudioSourceType::CovoxCard, _context->config.sound.sd ? "SounDrive" : "COVOX card", false,
                                false, 1.0f, 0.0f, false});
            _modelAudioAddedRows.push_back(AudioSourceType::CovoxCard);
        }
        return;
    }

    // The COVOX row carries the device's name; one row only
    for (AudioDeviceInfo& d : _devices)
    {
        if (d.type == AudioSourceType::COVOX)
        {
            d.name = source->AudioSourceName();
            if (_covox)
                LOGINFO("SoundManager: %s takes the COVOX slot; the configured Covox / SoundDrive is not mixed",
                        source->AudioSourceName());
            return;
        }
    }
    _devices.push_back({AudioSourceType::COVOX, source->AudioSourceName(), false, false, 1.0f, 0.0f, false});
}

void SoundManager::detachModelAudioSource(IModelAudioSource* source)
{
    if (!source || _modelAudio != source)
        return;
    _modelAudio = nullptr;
    if (const size_t parts = source->AudioPartCount(); parts > 0)
    {
        for (const AudioSourceType type : _modelAudioAddedRows)
            std::erase_if(_devices, [type](const AudioDeviceInfo& d) { return d.type == type; });
        _modelAudioAddedRows.clear();
        return;
    }
    for (auto it = _devices.begin(); it != _devices.end(); ++it)
    {
        if (it->type != AudioSourceType::COVOX)
            continue;
        if (_covox)
            it->name = "COVOX";
        else
            _devices.erase(it);
        break;
    }
}

/// endregion </Model audio source>
