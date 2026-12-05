#pragma once

/// Pulled audio for an embed host: the core's audio callback (emulation thread) fills a ring, the host's render
/// callback (its audio thread) drains it. The ring's fill is the core's pacing input (DRC), as with the Qt and SDL
/// front-ends' devices.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "common/sound/audiodevicedescriptor.h"
#include "common/sound/audioringbuffer.h"
#include "common/sound/filters/filter_dc.h"
#include "emulator/sound/audio.h"

class Emulator;

class EmbedAudio
{
public:
    EmbedAudio();
    ~EmbedAudio();
    EmbedAudio(const EmbedAudio&) = delete;
    EmbedAudio& operator=(const EmbedAudio&) = delete;

    /// Register with the instance at the host's device rate
    bool Attach(Emulator* emulator, uint32_t deviceRate);
    /// The host's render callback: interleaved stereo float, silence past what is queued; no locks, no allocation
    size_t PullF32(float* interleaved, size_t frames);
    /// Off: detach the producer (an attached ring nobody drains reads "starved" and the machine would free-run)
    void SetActive(bool active);
    void Detach();

private:
    static void Produce(void* self, int16_t* samples, size_t numSamples);
    void Register();
    void PublishOccupancy();

    static constexpr size_t kPullChunkSamples = 1024;   // stereo samples converted per step of a pull

    Emulator* _emulator = nullptr;
    std::atomic<bool> _active{true};
    FilterDC<int16_t> _dcLeft;
    FilterDC<int16_t> _dcRight;
    AudioRingBuffer<int16_t, AUDIO_BUFFER_SAMPLES_PER_FRAME * 8> _ring;
    AudioDeviceDescriptor _descriptor;
};
