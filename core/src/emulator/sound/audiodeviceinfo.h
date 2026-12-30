#pragma once

#include <string>

/// Audio source types for device/channel selection (shared with recording)
enum class AudioSourceType
{
    MasterMix,
    Beeper,
    AY1_All,
    AY2_All,
    AY3_All,
    COVOX,
    GeneralSound,
    Moonsound_FM,
    Moonsound_PCM,
    AY1_ChannelA, AY1_ChannelB, AY1_ChannelC,
    AY2_ChannelA, AY2_ChannelB, AY2_ChannelC,
    AY3_ChannelA, AY3_ChannelB, AY3_ChannelC,
    FM1,  // TSFM chip 0 FM-only buffer (design §7.2)
    FM2,  // TSFM chip 1 FM-only buffer
    GeneralSoundMp3, // NeoGS MP3 decoder output (a separate analogue path on the board)
    CdAudio0, CdAudio1, CdAudio2, CdAudio3,  // CD-DA line output of the ATAPI CD drive on IDE unit 0..3 (ide0.master .. ide1.slave)
    // ZX-MultiSound card rows (a slot-built card, emulator/slots/cards/multisound): the board's weights are applied
    // before them, so unity volume is the real board's balance. The YM2203 pair per chip, as the TurboSound FM in the
    // AY socket shows it
    MultiSoundSsg1,  // MS SSG 1: the SSG part of YM2203 chip select 0 (U4)
    MultiSoundSsg2,  // MS SSG 2: the SSG part of chip select 1 (U10)
    MultiSoundFm1,   // MS FM 1: the FM part of chip select 0
    MultiSoundFm2,   // MS FM 2: the FM part of chip select 1
    MultiSoundSaa,   // MS SAA: the SAA1099
    MultiSoundPcm,   // MS PCM: the four shared DACs (General Sound + SounDrive)
    MultiSoundMidi,  // MS MIDI: the SAM2695 General MIDI synthesizer
    // The ZX Spectrum Next's sound (NextAudio, a model audio source with parts): its three AY / YM chips and the
    // four-channel DAC, each a row; the device mixes them in its one buffer at the part's gain
    NextAy1, NextAy2, NextAy3,
    NextDac,
    // Wild Sound card rows (a Sprinter ISA card, emulator/sound/wildsound): the XM player and the two AY chips
    WildSoundXm,     // WS XM: the uploaded module
    WildSoundAy1,    // WS AY 1: chip 0
    WildSoundAy2,    // WS AY 2: chip 1
    // The VDAC4 board's ESP32-S3 (TS-Conf + VDAC4): the firmware's I2S audio player, the apps' PCM
    Vdac4Esp,
    // The Ultra GS card (a Sprinter ISA card): the one 48 kHz stereo stream it mixes itself
    UltraGs,
    // A Covox / SounDrive card on a machine whose own sound takes the COVOX row with a DAC of its own (the Pentagon
    // 2.666's board Covox #FB): the card's DAC, a row of its own
    CovoxCard,
    Custom
};

/// The mixer source of the CD drive on IDE unit 0..3
inline AudioSourceType CdAudioSourceFor(int unit)
{
    return static_cast<AudioSourceType>(static_cast<int>(AudioSourceType::CdAudio0) + unit);
}
/// The IDE unit of a CD audio source, -1 for any other source
inline int CdAudioUnitOf(AudioSourceType type)
{
    const int unit = static_cast<int>(type) - static_cast<int>(AudioSourceType::CdAudio0);
    return unit >= 0 && unit < 4 ? unit : -1;
}

/// Per-device descriptor for the registry-driven mixer
struct AudioDeviceInfo
{
    AudioSourceType type;
    std::string     name;

    // Monitor state (runtime, per emulator instance)
    bool  mute   = false;
    bool  solo   = false;
    float volume = 1.0f;

    // Read-only status for UI (updated each frame)
    float peak           = 0.0f;
    bool  activeRecently = false;
};
