#include "haptics/profilehaptics.h"

#include <algorithm>

namespace controllers
{

namespace
{
bool Decays(uint8_t shape)
{
    shape &= 0x0F;
    return shape <= 3 || shape == 8 || shape == 9;
}

bool Meets(HapticWhen when, uint8_t before, uint8_t now, uint8_t value)
{
    switch (when)
    {
        case HapticWhen::Changed:
            return true;
        case HapticWhen::Decreased:
            return now < before;
        case HapticWhen::Increased:
            return now > before;
        case HapticWhen::Equal:
            return now == value;
        case HapticWhen::NotEqual:
            return now != value;
        case HapticWhen::Less:
            return now < value;
        case HapticWhen::Greater:
            return now > value;
    }
    return false;
}

RumbleLevels Scaled(const RumbleLevels& levels, float scale)
{
    auto clamp = [scale](float level) { return std::min(1.0f, level * scale); };
    RumbleLevels out = levels;
    out.low = clamp(levels.low);
    out.high = clamp(levels.high);
    out.leftTrigger = clamp(levels.leftTrigger);
    out.rightTrigger = clamp(levels.rightTrigger);
    out.hdLeft = clamp(levels.hdLeft);
    out.hdRight = clamp(levels.hdRight);
    return out;
}
}  // namespace

ProfileHaptics::ProfileHaptics(HapticProfile profile, std::string name, HapticMixer& mixer,
                               std::function<std::vector<HostDeviceId>()> targets,
                               std::function<uint8_t(const HostDeviceId&)> actuators,
                               std::function<int(const HostDeviceId&)> playerOf)
    : _profile(std::move(profile)),
      _name(std::move(name)),
      _mixer(mixer),
      _targets(std::move(targets)),
      _actuators(std::move(actuators)),
      _playerOf(std::move(playerOf))
{
    _states.resize(_profile.sources.size());
    for (size_t index = 0; index < _profile.sources.size(); index++)
    {
        const HapticSource& source = _profile.sources[index];
        State& state = _states[index];
        const std::vector<HapticWatch> wanted = source.Watches();
        if (!wanted.empty())
        {
            // Sources on the same bytes share them (several `==` tests of one byte); the parser refuses more than
            // kMaxWatches distinct bytes
            state.watch = FindWatches(_watches, wanted);
            if (state.watch < 0 && _watches.size() + wanted.size() <= HapticFrame::kMaxWatches)
            {
                state.watch = static_cast<int>(_watches.size());
                _watches.insert(_watches.end(), wanted.begin(), wanted.end());
            }
        }
        if (source.IsBreakpointProbe() && _probes.size() < HapticFrame::kMaxProbes)
        {
            state.probe = static_cast<int>(_probes.size());
            _probes.push_back(source.Probe());
        }
        else if (!source.IsBreakpointProbe() && !source.condition.empty() &&
                 _frameConditions.size() < HapticFrame::kMaxConditions)
        {
            state.condition = static_cast<int>(_frameConditions.size());
            _frameConditions.push_back(source.condition);
        }
        if (source.IsStream())
        {
            auto found = std::find(_streams.begin(), _streams.end(), source.stream);
            if (found == _streams.end() && _streams.size() < HapticFrame::kMaxStreams)
                found = _streams.insert(_streams.end(), source.stream);
            if (found != _streams.end())
                state.stream = static_cast<int>(found - _streams.begin());
            constexpr uint32_t rate = HapticStreamFrame::kRate;
            state.envelope.Configure(source.attackMs, source.releaseMs, rate);
            state.lowband.Configure(source.lowHz, source.highHz, source.attackMs, source.releaseMs, rate);
            state.onset.Configure(source.riseDb, source.withinMs, source.floor, source.releaseMs, rate);
        }
    }
    for (const HapticSource& source : _profile.sources)
        _levels.emplace_back(source.name, 0.0f);
}

std::vector<HapticWatch> ProfileHaptics::Watches() const
{
    return _watches;
}

std::vector<HapticStream> ProfileHaptics::Streams() const
{
    return _streams;
}

std::vector<HapticProbe> ProfileHaptics::Probes() const
{
    return _probes;
}

std::vector<std::string> ProfileHaptics::FrameConditions() const
{
    return _frameConditions;
}

void ProfileHaptics::OnHapticHold(bool held)
{
    _held.store(held, std::memory_order_release);
    if (!held)
        return;
    for (const HostDeviceId& device : _targets())
        _mixer.StopGameEffects(device);
    std::lock_guard<std::mutex> lock(_levelsMutex);
    for (auto& level : _levels)
        level.second = 0;
}

float ProfileHaptics::Evaluate(const HapticSource& source, State& state, const HapticFrame& frame)
{
    constexpr float kRelease = 0.7f;
    constexpr float kFloor = 0.05f;
    constexpr float kBeeperFull = 10.0f;
    const unsigned chips = std::min<unsigned>(frame.ayCount, HapticFrame::kMaxAy);
    switch (source.kind)
    {
        case HapticSourceKind::AyNoise:
        {
            float noise = 0;
            for (unsigned chip = 0; chip < chips; chip++)
            {
                if (!source.anyChip && chip != source.chip)
                    continue;
                for (uint8_t volume : frame.ay[chip].noiseVolume)
                    noise = std::max(noise, volume >= 16 ? 0.8f : volume / 15.0f);
            }
            state.level = std::max(noise, state.level * kRelease);
            if (state.level < kFloor)
                state.level = 0;
            return state.level;
        }
        case HapticSourceKind::AyEnvelope:
            for (unsigned chip = 0; chip < chips; chip++)
            {
                const HapticAyFrame& ay = frame.ay[chip];
                if ((source.anyChip || chip == source.chip) && ay.envelopeRestarts > 0 && ay.envelopeUsed &&
                    Decays(ay.envelopeShape))
                    return 1.0f;
            }
            return 0;
        case HapticSourceKind::BeeperDensity:
        {
            if (frame.frameTStates == 0 || frame.cpuHz == 0)
                return 0;
            const float ms = frame.frameTStates * 1000.0f / static_cast<float>(frame.cpuHz);
            const float rate = frame.beeperEdges / ms;  // edges per ms = kHz
            return rate > source.minRateKhz ? std::min(1.0f, rate / kBeeperFull) : 0.0f;
        }
        case HapticSourceKind::Exec:
        case HapticSourceKind::Read:
        case HapticSourceKind::PortIn:
        case HapticSourceKind::PortOut:
        {
            if (state.probe < 0 || static_cast<unsigned>(state.probe) >= frame.probeCount)
                return 0;
            const auto probe = static_cast<size_t>(state.probe);
            if (source.kind != HapticSourceKind::PortOut || !source.hasValue)
                return frame.probeHits[probe] > 0 ? 1.0f : 0.0f;
            for (unsigned index = 0; index < std::min<unsigned>(frame.probeEventCount, HapticFrame::kMaxProbeEvents); index++)
            {
                const HapticProbeEvent& event = frame.probeEvents[index];
                if (event.probe == probe && (event.value & source.mask) == (source.value & source.mask))
                    return 1.0f;
            }
            return 0;
        }
        case HapticSourceKind::Envelope:
        case HapticSourceKind::Lowband:
        case HapticSourceKind::Onset:
        {
            if (state.stream < 0 || static_cast<unsigned>(state.stream) >= frame.streamCount)
                return 0;
            const HapticStreamFrame& stream = frame.streams[static_cast<size_t>(state.stream)];
            const size_t count = std::min<size_t>(stream.count, HapticStreamFrame::kMaxSamples);
            if (source.kind == HapticSourceKind::Onset)
                return state.onset.Process(stream.samples.data(), count) ? 1.0f : 0.0f;
            const float level = source.kind == HapticSourceKind::Lowband
                                    ? state.lowband.Process(stream.samples.data(), count)
                                    : EnvelopeLevel(state.envelope, stream.samples.data(), count);
            return std::min(1.0f, level * source.scale);
        }
        case HapticSourceKind::Write:
            if (source.eachWrite)
            {
                // Every write the breakpoint probe saw this frame, in order: a change undone within the frame counts
                if (state.probe < 0 || static_cast<unsigned>(state.probe) >= frame.probeCount)
                    return 0;
                for (unsigned index = 0; index < std::min<unsigned>(frame.probeEventCount, HapticFrame::kMaxProbeEvents); index++)
                {
                    const HapticProbeEvent& event = frame.probeEvents[index];
                    if (event.probe == static_cast<size_t>(state.probe) && event.value != event.before &&
                        Meets(source.when, event.before, event.value, source.value))
                        return 1.0f;
                }
                return 0;
            }
            [[fallthrough]];
        case HapticSourceKind::Value:
        case HapticSourceKind::Frame:
        {
            if (state.watch < 0 || static_cast<unsigned>(state.watch) >= frame.watchCount)
                return 0;
            const uint8_t now = frame.watched[static_cast<size_t>(state.watch)];
            const bool seen = state.seen;
            const uint8_t before = state.last;
            state.seen = true;
            state.last = now;
            const unsigned high = source.word && static_cast<unsigned>(state.watch) + 1 < frame.watchCount
                                      ? frame.watched[static_cast<size_t>(state.watch) + 1]
                                      : 0;
            state.value = static_cast<int32_t>(now | (high << 8));
            if (source.kind == HapticSourceKind::Value)
                return std::min(1.0f, static_cast<float>(state.value) * source.scale / 255.0f);
            if (source.kind == HapticSourceKind::Frame)
                return (now & source.mask) == (source.value & source.mask) ? 1.0f : 0.0f;
            // The first frame only learns the byte: a profile attached mid-game does not fire on its old value
            return seen && now != before && Meets(source.when, before, now, source.value) ? 1.0f : 0.0f;
        }
    }
    return 0;
}

void ProfileHaptics::OnHapticFrame(const HapticFrame& frame)
{
    if (_held.load(std::memory_order_acquire))
        return;
    std::vector<float>& levels = _frameLevels;
    levels.assign(_profile.sources.size(), 0.0f);
    for (size_t index = 0; index < _profile.sources.size(); index++)
    {
        // Evaluated first: a gated source still learns its byte and runs its filters
        levels[index] = Evaluate(_profile.sources[index], _states[index], frame);
        const int condition = _states[index].condition;
        if (condition >= 0 && (static_cast<unsigned>(condition) >= frame.conditionCount ||
                               !((frame.conditionsHeld >> condition) & 1u)))
            levels[index] = 0;
    }
    _frameReady = true;
    {
        std::lock_guard<std::mutex> lock(_levelsMutex);
        for (size_t index = 0; index < levels.size(); index++)
            _levels[index].second = levels[index];
    }

    std::vector<std::pair<const HapticRule*, HapticEffect>> effects;
    for (const HapticRule& rule : _profile.rules)
    {
        size_t index = 0;
        while (index < _profile.sources.size() && _profile.sources[index].name != rule.on)
            index++;
        if (index == _profile.sources.size() || levels[index] <= 0)
            continue;
        if (!rule.gate.empty())
        {
            size_t gate = 0;
            while (gate < _profile.sources.size() && _profile.sources[gate].name != rule.gate)
                gate++;
            if (gate == _profile.sources.size() || _states[gate].value != rule.gateValue)
                continue;
        }
        HapticEffect effect;
        if (!BuiltinHapticEffect(rule.play, effect))
            continue;
        const HapticSource& source = _profile.sources[index];
        effect.levels = Scaled(effect.levels, rule.scale * levels[index]);
        if (rule.priority > 0)
            effect.priority = rule.priority;
        if (rule.lowHz != 0)
            effect.levels.lowHz = rule.lowHz;
        if (rule.highHz != 0)
            effect.levels.highHz = rule.highHz;
        if (rule.hdFrequency > 0)
            effect.levels.hdFrequency = rule.hdFrequency;
        if (rule.hdWave)
            effect.levels.hdWave = *rule.hdWave;
        if (!source.IsEvent())
        {
            // A level holds the effect at its peak while it lasts: the envelope would restart every frame
            effect.shape = HapticShape::Pulse;
            effect.durationMs = kContinuousMs;
        }
        effects.emplace_back(&rule, std::move(effect));
    }
    if (effects.empty())
        return;
    for (const HostDeviceId& device : _targets())
    {
        const uint8_t actuators = _actuators ? _actuators(device) : static_cast<uint8_t>(kTargetAll);
        const int player = _playerOf ? _playerOf(device) : 0;
        for (const auto& [rule, effect] : effects)
        {
            if (rule->player != 0 && rule->player != player)
                continue;
            HapticEffect played = effect;
            played.levels = RetargetLevels(effect.levels, rule->TargetFor(actuators));
            _mixer.Play(device, played);
        }
    }
}

std::vector<GameEventInfo> ProfileHaptics::GameEvents() const
{
    std::vector<GameEventInfo> events;
    for (size_t index = 0; index < _profile.sources.size(); index++)
    {
        const HapticSource& source = _profile.sources[index];
        GameEventInfo info;
        info.name = source.name;
        info.level = !source.IsEvent();
        info.condition = source.condition;
        if (!source.condition.empty())
        {
            info.probe = _states[index].probe;
            info.frameCondition = _states[index].condition;
        }
        events.push_back(std::move(info));
    }
    return events;
}

std::string ProfileHaptics::GameEventsProfile() const
{
    return _name;
}

bool ProfileHaptics::TakeGameEvents(GameEventFrame& frame)
{
    if (!_frameReady)
        return false;
    _frameReady = false;
    const size_t count = std::min<size_t>(_frameLevels.size(), GameEventFrame::kMax);
    for (size_t index = 0; index < count; index++)
    {
        frame.level[index] = _frameLevels[index];
        frame.value[index] = _states[index].value;
        if (_frameLevels[index] > 0)
            frame.fired |= 1u << index;
    }
    return true;
}

std::vector<std::pair<std::string, float>> ProfileHaptics::SourceLevels() const
{
    std::lock_guard<std::mutex> lock(_levelsMutex);
    return _levels;
}

}  // namespace controllers
