/// @file ttdinputs.cpp
/// @brief The recorded input of a frame range: events and paired holds. See ttdinputs.h.

#include "debugger/ttd/ttdinputs.h"

#include <algorithm>
#include <array>
#include <map>
#include <utility>

#include "debugger/keyboard/debugkeyboardmanager.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/io/keyboard/pckey.h"
#include "emulator/ports/portdecoder.h"

namespace ttd
{

namespace
{

constexpr std::array<const char*, static_cast<size_t>(kLastTTDInputKind) + 1> kKindNames = {
    "key",          "mouse-move",     "mouse-buttons",      "mouse-wheel", "mouse-counters", "keyboard-reset",
    "gs-command",   "gs-data",        "gs-nmi",             "gs-reset-card", "gs-reset",     "pc-key",
    "net-event",    "net-link-reset", "joystick",           "front-panel-switch", "net-frame", "midi-panic",
    "next-pad",     "connector-state", "host-keys",         "gs-read-data"};

/// The Kempston order every connector device shares (controllertypes.h kRight ... kFire4), then the 12-button pad's
/// upper bits (PortDecoder::PadState: 8 Y, 9 Z, 10 X, 11 MODE)
constexpr std::array<const char*, 12> kConnectorControls = {"right", "left", "down", "up", "fire", "fire2",
                                                            "fire3", "fire4", "y",    "z",  "x",    "mode"};
/// The ZX Next pad (PortDecoder::PadState: zxnext.vhd i_JOY_LEFT / i_JOY_RIGHT)
constexpr std::array<const char*, 12> kPadControls = {"right", "left", "down", "up", "b", "c",
                                                      "a",     "start", "y",   "z",  "x", "mode"};
/// The Kempston mouse buttons, active low (mouse.h: D0 left, D1 right, D2 middle)
constexpr std::array<const char*, 3> kMouseButtons = {"left", "right", "middle"};

/// The ZX matrix: half-row 0..7 (A8..A15), bit 0..4 (D0..D4)
constexpr ZXKeysEnum kMatrix[8][5] = {
    {ZXKEY_CAPS_SHIFT, ZXKEY_Z, ZXKEY_X, ZXKEY_C, ZXKEY_V}, {ZXKEY_A, ZXKEY_S, ZXKEY_D, ZXKEY_F, ZXKEY_G},
    {ZXKEY_Q, ZXKEY_W, ZXKEY_E, ZXKEY_R, ZXKEY_T},          {ZXKEY_1, ZXKEY_2, ZXKEY_3, ZXKEY_4, ZXKEY_5},
    {ZXKEY_0, ZXKEY_9, ZXKEY_8, ZXKEY_7, ZXKEY_6},          {ZXKEY_P, ZXKEY_O, ZXKEY_I, ZXKEY_U, ZXKEY_Y},
    {ZXKEY_ENTER, ZXKEY_L, ZXKEY_K, ZXKEY_J, ZXKEY_H},      {ZXKEY_SPACE, ZXKEY_SYM_SHIFT, ZXKEY_M, ZXKEY_N, ZXKEY_B}};

std::string KeyName(uint8_t key)
{
    return DebugKeyboardManager::GetKeyDisplayName(static_cast<ZXKeysEnum>(key));
}

/// What an event does to the devices' state: its device, the controls it pressed and released
class InputState
{
public:
    void Apply(const TTDInputEvent& e, TTDInputsEvent& out)
    {
        switch (e.kind)
        {
            case TTDInputKind::Key:
                out.device = "keyboard";
                Set(out, "keyboard", KeyName(e.key), e.pressed);
                break;
            case TTDInputKind::KeyboardReset:
                out.device = "keyboard";
                for (const std::string& control : HeldOn("keyboard"))
                    Set(out, "keyboard", control, false);
                break;
            case TTDInputKind::PcKey:
                out.device = "pc-keyboard";
                Set(out, "pc-keyboard", pckey::Name(static_cast<PcKey>(e.key)), e.pressed);
                break;
            case TTDInputKind::FrontPanelSwitch:
                out.device = "panel";
                Set(out, "panel", FrontPanelSwitchName(static_cast<FrontPanelSwitch>(e.key)), e.pressed);
                break;
            case TTDInputKind::Joystick:
                out.device = "kempston";
                Bits(out, "kempston", 0, e.buttonMask, kConnectorControls.data(), 8);
                break;
            case TTDInputKind::MouseButtons:
                // Active low: a pressed button is a 0 bit
                out.device = "mouse";
                Bits(out, "mouse", 0, static_cast<uint8_t>(~e.buttonMask) & 0x07, kMouseButtons.data(),
                     kMouseButtons.size());
                out.state = e.buttonMask;
                break;
            case TTDInputKind::NextPad:
                out.device = e.key == 0 ? "next-pad-left" : "next-pad-right";
                Bits(out, out.device, 0, static_cast<uint16_t>(e.dx) & 0x0FFF, kPadControls.data(), kPadControls.size());
                break;
            case TTDInputKind::ConnectorState:
                out.device = "connector-" + std::to_string(e.key);
                Bits(out, out.device, 0, static_cast<uint16_t>(e.dx) & 0x0FFF, kConnectorControls.data(),
                     kConnectorControls.size());
                break;
            case TTDInputKind::HostKeys:
            {
                out.device = "host-keys";
                if (e.key >= 8)
                    break;
                std::array<const char*, 5> names{};
                std::array<std::string, 5> keep;
                for (size_t bit = 0; bit < 5; ++bit)
                {
                    keep[bit] = KeyName(kMatrix[e.key][bit]);
                    names[bit] = keep[bit].c_str();
                }
                // Each half-row is its own state
                Bits(out, "host-keys", e.key + 1u, static_cast<uint8_t>(e.dx) & 0x1F, names.data(), names.size());
                break;
            }
            case TTDInputKind::MouseMove:
            case TTDInputKind::MouseCounters:
                out.device = "mouse";
                out.dx = e.dx;
                out.dy = e.dy;
                break;
            case TTDInputKind::MouseWheel:
                out.device = "mouse";
                out.wheel = e.wheelSteps;
                break;
            case TTDInputKind::GSCommand:
            case TTDInputKind::GSData:
                out.device = "gs";
                out.hasValue = true;
                out.value = e.value;
                break;
            case TTDInputKind::GSNmi:
            case TTDInputKind::GSResetCard:
            case TTDInputKind::GSReset:
            case TTDInputKind::GSReadData:
                out.device = "gs";
                break;
            case TTDInputKind::NetEvent:
            case TTDInputKind::NetFrame:
                out.device = "net";
                out.netIndex = e.netIndex;
                break;
            case TTDInputKind::NetLinkReset:
                out.device = "net";
                break;
            case TTDInputKind::MidiPanic:
                out.device = "midi";
                break;
        }
    }

    /// Spans opened by this event: (device, control) pairs to open now; closed: to close now
    std::vector<std::pair<std::string, std::string>> opened, closed;

private:
    void Set(TTDInputsEvent& out, const std::string& device, const std::string& control, bool down)
    {
        if (control.empty())
            return;
        auto& held = _held[device];
        const auto it = std::find(held.begin(), held.end(), control);
        if (down && it == held.end())
        {
            held.push_back(control);
            out.pressed.push_back(control);
            opened.emplace_back(device, control);
        }
        else if (!down && it != held.end())
        {
            held.erase(it);
            out.released.push_back(control);
            closed.emplace_back(device, control);
        }
    }

    /// A whole-state write: the bits that changed against the state before (all up at the start)
    void Bits(TTDInputsEvent& out, const std::string& device, uint32_t slot, uint32_t state, const char* const* names,
              size_t count)
    {
        uint32_t& before = _state[{device, slot}];
        out.hasState = true;
        out.state = state;
        for (size_t bit = 0; bit < count; ++bit)
        {
            const uint32_t mask = 1u << bit;
            if ((before ^ state) & mask)
                Set(out, device, names[bit], (state & mask) != 0);
        }
        before = state;
    }

    std::vector<std::string> HeldOn(const std::string& device) const
    {
        const auto it = _held.find(device);
        return it == _held.end() ? std::vector<std::string>{} : it->second;
    }

    std::map<std::string, std::vector<std::string>> _held;          ///< per device, in press order
    std::map<std::pair<std::string, uint32_t>, uint32_t> _state;    ///< whole-state kinds: the last state per slot
};

void AddDevice(std::vector<std::string>& devices, const std::string& device)
{
    if (!device.empty() && std::find(devices.begin(), devices.end(), device) == devices.end())
        devices.push_back(device);
}

}  // namespace

const char* TTDInputKindName(TTDInputKind kind)
{
    const size_t index = static_cast<size_t>(kind);
    return index < kKindNames.size() ? kKindNames[index] : "";
}

bool TTDInputKindByName(const std::string& name, TTDInputKind& out)
{
    for (size_t i = 0; i < kKindNames.size(); ++i)
        if (name == kKindNames[i])
        {
            out = static_cast<TTDInputKind>(i);
            return true;
        }
    return false;
}

TTDInputsResult TTDCollectInputs(const std::vector<TTDInputEvent>& lineage, const TTDInputsQuery& query)
{
    TTDInputsResult result;
    result.fromFrame = query.fromFrame;
    result.toFrame = query.toFrame;
    auto wanted = [&](TTDInputKind kind) {
        return query.kinds == 0 || (query.kinds & (uint64_t{1} << static_cast<unsigned>(kind))) != 0;
    };

    struct Open
    {
        TTDInputsSpan span;
        TTDInputKind kind;
    };
    std::vector<Open> spans;                                       ///< every span of the lineage, by start
    std::map<std::pair<std::string, std::string>, size_t> open;   ///< (device, control) -> its index in spans
    InputState state;
    for (const TTDInputEvent& e : lineage)
    {
        TTDInputsEvent info;
        info.time = e.time;
        info.kind = e.kind;
        state.opened.clear();
        state.closed.clear();
        state.Apply(e, info);
        for (const auto& key : state.closed)
            if (const auto it = open.find(key); it != open.end())
            {
                spans[it->second].span.to = e.time;
                spans[it->second].span.held = false;
                open.erase(it);
            }
        for (const auto& key : state.opened)
        {
            Open o{{key.first, key.second, e.time, {}, true}, e.kind};
            open[key] = spans.size();
            spans.push_back(std::move(o));
        }
        if (e.time.frame < query.fromFrame || e.time.frame > query.toFrame || !wanted(e.kind))
            continue;
        ++result.eventCount;
        if (result.events.size() < query.limit)
        {
            AddDevice(result.devices, info.device);
            result.events.push_back(std::move(info));
        }
    }
    for (Open& o : spans)
    {
        // Overlapping the range: pressed by its end, released (if ever) at or after its start
        if (!wanted(o.kind) || o.span.from.frame > query.toFrame || (!o.span.held && o.span.to.frame < query.fromFrame))
            continue;
        if (result.spans.size() >= query.limit)
        {
            result.moreSpans = true;
            break;
        }
        AddDevice(result.devices, o.span.device);
        result.spans.push_back(std::move(o.span));
    }
    return result;
}

}  // namespace ttd
