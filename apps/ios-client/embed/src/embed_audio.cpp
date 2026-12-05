#include "embed_audio.h"

#include <algorithm>

#include "emulator/emulator.h"

EmbedAudio::EmbedAudio()
{
    _descriptor.sampleRate.store(48000, std::memory_order_relaxed);
    _descriptor.occupancyFrames.store(0, std::memory_order_relaxed);
}

EmbedAudio::~EmbedAudio()
{
    Detach();
}

bool EmbedAudio::Attach(Emulator* emulator, uint32_t deviceRate)
{
    if (!emulator || deviceRate == 0)
        return false;
    Detach();
    _emulator = emulator;
    _descriptor.sampleRate.store(deviceRate, std::memory_order_release);
    if (_active.load(std::memory_order_acquire))
        Register();
    return true;
}

void EmbedAudio::Register()
{
    _emulator->SetAudioDeviceSampleRate(_descriptor.sampleRate.load(std::memory_order_acquire));
    _emulator->SetAudioCallback(this, &EmbedAudio::Produce, &_descriptor.occupancyFrames, &_descriptor);
}

void EmbedAudio::Detach()
{
    if (_emulator)
    {
        _emulator->ClearAudioCallback();
        _emulator = nullptr;
    }
    _ring.clear();
    _descriptor.occupancyFrames.store(0, std::memory_order_release);
}

void EmbedAudio::SetActive(bool active)
{
    if (_active.exchange(active, std::memory_order_acq_rel) == active || !_emulator)
        return;
    if (active)
    {
        Register();
        return;
    }
    _emulator->ClearAudioCallback();
    _ring.clear();
    _descriptor.occupancyFrames.store(0, std::memory_order_release);
}

void EmbedAudio::PublishOccupancy()
{
    _descriptor.occupancyFrames.store(static_cast<uint32_t>(_ring.getOccupancyStereoFrames()), std::memory_order_release);
}

void EmbedAudio::Produce(void* self, int16_t* samples, size_t numSamples)
{
    auto* audio = static_cast<EmbedAudio*>(self);
    if (!audio->_active.load(std::memory_order_acquire))
        return;
    for (size_t i = 0; i + 1 < numSamples; i += 2)
    {
        samples[i] = static_cast<int16_t>(audio->_dcLeft.filter(samples[i]));
        samples[i + 1] = static_cast<int16_t>(audio->_dcRight.filter(samples[i + 1]));
    }
    audio->_ring.enqueue(samples, numSamples);
    audio->PublishOccupancy();
}

size_t EmbedAudio::PullF32(float* interleaved, size_t frames)
{
    if (!interleaved || frames == 0)
        return 0;
    const size_t wanted = frames * 2;
    size_t got = 0;
    if (_active.load(std::memory_order_acquire))
    {
        int16_t chunk[kPullChunkSamples];
        while (got < wanted)
        {
            const size_t step = std::min(kPullChunkSamples, wanted - got);
            const size_t read = _ring.dequeue(chunk, step);
            for (size_t i = 0; i < read; ++i)
                interleaved[got + i] = static_cast<float>(chunk[i]) / 32768.0f;
            got += read;
            if (read < step)
                break;
        }
        PublishOccupancy();
    }
    for (size_t i = got; i < wanted; ++i)
        interleaved[i] = 0.0f;
    return got / 2;
}
