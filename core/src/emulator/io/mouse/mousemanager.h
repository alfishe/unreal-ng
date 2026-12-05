#pragma once

/// @file mousemanager.h
/// @brief One mouse input path per emulator: every source goes in, every mouse
/// device of the machine gets it (docs/inprogress/2026-10-02-mouse-manager/design.md §3.1).
///
/// Sources and threads:
///   - the desktop front end posts MC_MOUSE_* to the message center; this
///     manager is the emulator's only subscriber (worker thread) and hands the
///     input to DebugMouseManager's host methods;
///   - automation (WebAPI, MCP, CLI, Lua, Python) calls DebugMouseManager.
/// DebugMouseManager journals the input and submits it through
/// TimeTravelController; ttd::ApplyInputEvent then calls Apply* here, on the
/// emulator thread, and the manager fans the input out to its sinks. Replayed
/// input takes the same Apply* path.
///
/// Buttons have sources that must not overwrite each other: the host's
/// physical buttons (an absolute set), automation's press / release / click,
/// and host game controllers' mouse buttons (ControllerManager).
/// Each source keeps its own set of held buttons here; what the machine gets is
/// their union (ComposeButtons), so an automation press survives a host button
/// change and the other way round.
///
/// Worked example: automation presses left (automation {L}); the user then
/// presses and releases the right button on the host (host {R}, then {}). The
/// machine sees L, L+R, L: left stays held until automation releases it.

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "emulator/io/mouse/mousedevicestatus.h"

class EmulatorContext;
class IMouseSink;

class MouseManager : public Observer
{
public:
    enum class ButtonSource : uint8_t
    {
        Host,
        Automation,
        Controllers,  ///< host game controllers' mouse targets (ControllerManager)
    };

    explicit MouseManager(EmulatorContext* context);
    ~MouseManager();

    MouseManager(const MouseManager&) = delete;
    MouseManager& operator=(const MouseManager&) = delete;

    /// region <Devices>
    /// A mouse device of the machine. The device unregisters before it goes away
    void AddSink(IMouseSink* sink);
    /// Returns once no other thread calls the sink any more (a dispatch copies the list and calls out of the lock):
    /// its owner may free it right after. Never from inside a sink's callback
    void RemoveSink(IMouseSink* sink);
    /// Some device of the machine can be read: capturing the host mouse makes sense
    bool HasMouseDevice() const;
    /// Some device of the machine can be read right now (a Kempston mouse is not while TR-DOS is active)
    bool IsMouseInUse() const;

    /// The machine's mouse devices, as automation sees them: the wired ones (the machine's ports read
    /// them), fitted or not, in registration order (docs/inprogress/2026-10-03-mouse-api-routing/design.md)
    std::vector<MouseDeviceStatus> DescribeDevices() const;
    /// The device automation reports by default: the first wired, fitted one; nullopt = no mouse fitted
    std::optional<MouseDeviceStatus> DescribeDefaultDevice() const;
    /// A wired device by id ("kempston", "sprinter", "evo-ps2"); nullopt when the machine has none
    std::optional<MouseDeviceStatus> DescribeDevice(const std::string& id) const;
    /// A fitted device a program is reading has not taken the last motion yet (glide pacing)
    bool HasUnreadMotion() const;
    /// The smallest IMouseSink::MotionStepLimit of the fitted devices (127 with none)
    int MotionStepLimit() const;
    /// endregion </Devices>

    /// region <Apply: emulator thread (ttd::ApplyInputEvent), one input to every device>
    void ApplyMotion(int dx, int dy);
    void ApplyButtons(uint8_t activeLowMask);
    void ApplyWheel(int steps);
    void ApplyCounters(uint8_t x, uint8_t y);
    /// endregion </Apply>

    /// region <Buttons from two sources>
    /// Store `pressedBits` (bit set = held: D0 left, D1 right, D2 middle) as the
    /// buttons `source` holds; returns the active-low mask of all the sources together
    uint8_t ComposeButtons(ButtonSource source, uint8_t pressedBits);
    /// The buttons `source` holds (bit set = held)
    uint8_t PressedBits(ButtonSource source) const;
    /// Forget every source (the machine's buttons were set from elsewhere: TTD seek, replay)
    void ClearButtonSources();
    /// endregion </Buttons>

    /// Ignore the front end's MC_MOUSE_* events: a ZX-Poly member gets its
    /// mouse input from its group, at frame boundaries
    void SetHostInputGated(bool gated);

    /// Stop taking the front end's MC_MOUSE_* events for good: the handlers reach the debug manager and the TTD
    /// controller, so the emulator detaches them before those go. Waits for a handler in progress (RemoveObserver)
    void DetachHostInput();

    // Message center callbacks (the desktop front end)
    void OnMouseMove(int id, Message* message);
    void OnMouseButton(int id, Message* message);
    void OnMouseWheel(int id, Message* message);

private:
    bool AcceptsHostEvents() const;
    /// The sinks, copied out of the lock (a sink may ask the manager back), with the dispatch counted until the copy
    /// goes: RemoveSink waits for it, so no sink in the copy is freed while it is called
    class SinkList
    {
    public:
        explicit SinkList(const MouseManager& owner);
        ~SinkList();
        SinkList(const SinkList&) = delete;
        SinkList& operator=(const SinkList&) = delete;
        std::vector<IMouseSink*>::const_iterator begin() const { return _sinks.begin(); }
        std::vector<IMouseSink*>::const_iterator end() const { return _sinks.end(); }

    private:
        const MouseManager& _owner;
        std::vector<IMouseSink*> _sinks;
    };
    SinkList Sinks() const;

    EmulatorContext* _context = nullptr;

    mutable std::mutex _mutex;  // sinks and button sources: emulator, worker and automation threads
    std::vector<IMouseSink*> _sinks;
    mutable unsigned _dispatching = 0;              // SinkList copies alive (under _mutex)
    mutable std::condition_variable _dispatchDone;  // _dispatching went to 0
    uint8_t _hostPressed = 0;
    uint8_t _automationPressed = 0;
    uint8_t _controllersPressed = 0;
    bool _hostInputGated = false;
    bool _hostInputDetached = false;  // DetachHostInput: the owner's thread only
};
