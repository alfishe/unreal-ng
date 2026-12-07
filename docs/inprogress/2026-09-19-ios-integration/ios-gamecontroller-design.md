# iOS Client — Game Controllers through GameController.framework

**Status:** Phases 1 and 2 implemented; the device run (rumble, light, battery) pending
**Date:** 2026-12-05
**Related docs:**
- [iOS Host Design](ios-host-design.md) (the embed layer, the app)
- [`apps/ios-client/README.md`](../../../apps/ios-client/README.md) (layout, building)
- [Controller manager architecture](../2026-10-17-controller-manager/architecture.md) §3-§5 (backends, device ids,
  `gc:` devices, EndpointMerge), [haptics](../2026-10-17-controller-manager/haptics.md) §9,
  [host APIs research](../2026-10-17-controller-manager/research-host-apis.md) §2.3

## Summary

The iOS client builds the core with `ENABLE_CONTROLLERS=OFF`: the controllers library links IOKit (the IOHID backend,
`usbpresence.cpp`), which the iOS SDK does not offer to apps. GameController.framework is there, and the library
already has a GameController endpoint: `GcCompanion` (`core/controllers/src/platform/macos/gccompanion.mm`). On macOS
it sits next to IOHID, adds outputs to the pads IOHID decodes, and gives the input of a pad IOHID does not see (a `gc:`
device) through `GcPad`. On iOS it becomes the only backend: every pad is a `gc:` device with GameController's input,
motors (CoreHaptics), light and battery.

The library's routing, profiles and connectors are host-independent, so a pad drives the Kempston / Sinclair /
cursor joysticks and the key bindings exactly as in unreal-qt. What unreal-qt's `HostControllers` (Qt) did around
the service without needing Qt now lives in the core's `HostInputSession` (§3.6), which unreal-qt and the embed layer
each drive.

---

## 1. Goals / Non-goals

### Goals

| # | Goal |
|---|------|
| G1 | The controllers library builds for iOS (iphoneos, iphonesimulator) without IOKit; macOS, Linux and Windows unchanged. |
| G2 | A `gamecontroller` backend on iOS: each `GCController` with an extended gamepad profile is a `gc:<vendor>#<n>` device; buttons, sticks, triggers reach the router. |
| G3 | The embed layer runs the `HostInputService`: the built-in device database and profiles, the shipped game profiles, each instance bound to its source; the default play profile maps a pad to the machine's joystick connector. |
| G4 | Pads connect and disconnect while the app runs (Bluetooth, USB-C / Lightning MFi). |
| G5 | Rumble (CoreHaptics), light bar and battery through the same backend (phase 2). |
| G6 | The automation planes' controller verbs (`controllers` on WebAPI / MCP / CLI) see the pads (phase 2). |

### Non-goals

- No IOHID-level features on iOS: GameController hides VID / PID (the database matches by vendor name and product
  category), never reports the Elite paddles or vendor-specific controls, and shows no raw reports.
- No wheels, Surface Dial, Stream Deck, Joy-Con pairing logic beyond what GameController itself does (it pairs
  Joy-Cons into one controller).
- No on-device controller settings UI yet: the profiles come from the built-in set and the shipped game
  profiles; changes go through the automation planes.
- The on-screen touch controls are a separate topic.

---

## 2. What iOS offers

| API | iOS | Use |
|-----|-----|-----|
| `GCController` connect / disconnect notifications, `extendedGamepad` | 7+ (`extendedGamepad` 7, the `GCExtendedGamepad` elements used by `GcPad` up to 14) | input (`GcPad` snapshot) |
| `GCController.haptics` (GCDeviceHaptics) + CoreHaptics | 14+ | motors, DualSense triggers |
| `GCController.light` (GCDeviceLight) | 14+ | DualSense / DualShock 4 light bar |
| `GCController.battery` (GCDeviceBattery) | 14+ | battery level / state |
| `productCategory`, `vendorName` | 13+ | device database lookup |
| IOKit (IOHIDManager), `libproc` | not for apps | — |

The app's deployment target is 16.0, so everything above is available without `@available` branches beyond those
`gccompanion.mm` already has. The simulator forwards the controllers attached to the Mac, so input can be checked
there; haptics and the light need a device.

Info.plist: `GCSupportsControllerUserInteraction = YES` (the app reacts to controllers, the system does not draw its
own controller UI over it) and `GCSupportedGameControllers` with the `ExtendedGamepad` profile.

GameController posts its connect notifications on the main thread: an app has a main run loop, so the companion works
as on macOS (a headless macOS process without one sees no controllers, harmless there).

---

## 3. Design

### 3.1 Build (G1)

`core/controllers/CMakeLists.txt`:

- `CMAKE_SYSTEM_NAME STREQUAL "iOS"`: leave out `platform/macos/iohidbackend.cpp` and `usbpresence.cpp`'s IOKit body
  (`usbpresence.cpp` answers -1, "this host cannot tell", there: only unreal-qt's Stream Deck page asks).
- Link `-framework Foundation -framework GameController -framework CoreHaptics` on iOS (not weak: always present at
  16.0), no `IOKit`, no `CoreFoundation` beyond what Foundation brings.
- `gccompanion.mm` and the new backend compile on both macOS and iOS (`-fobjc-arc`, no PCH as now).

`apps/ios-client/scripts/build.sh` drops `-DENABLE_CONTROLLERS=OFF`.

### 3.2 The `gamecontroller` backend (G2, G4, G5)

`core/controllers/src/platform/macos/gcbackend.{h,cpp}`: `IBackend` over `GcCompanion` alone, used by
`BackendFactory::CreateNative()` when `TARGET_OS_IPHONE`. Plain C++ (the companion's header has no Objective-C
types).

| Companion callback | Backend |
|--------------------|---------|
| `added(pad)` | a new id `gc:<GcSlug(vendorName)>#<n>` (the first free n), `DeviceDatabase::Builtin().Lookup` by name for family and layout, `sink.OnDeviceAdded`, then `SetInput(key, true)` (the state first, then the changes) |
| `removed(key)` | `sink.OnDeviceRemoved(id)` (the router releases its held controls) |
| `control(key, name, value)` | `sink.OnControl({id, name, value, 0})` |
| `pressed` | not used (it feeds EndpointMerge, there is nothing to merge) |

Outputs, each through the companion, never blocking (applied on its queue):

| IBackend | Companion |
|----------|-----------|
| `HasRumble` / `RumbleActuators` / `SetRumble` | `Pad::actuators`, `SetRumble` |
| `Battery` | `Battery` |
| `HasLight` / `SetLight` | `Pad::light`, `SetLight` |
| `Endpoints` | one endpoint: backend `gamecontroller`, role `input`, driver `gamecontroller`, the pad's outputs |

`GcSlug` moves from `iohidbackend.cpp` to a shared header (`gcnames.h`, with `GcDeviceId`: the first free number) so
both backends name `gc:` devices the same way: a profile or alias written on a Mac for `gc:dualsense-wireless-controller#1` means the same pad
on an iPad.

The backend's name is `gamecontroller` (the endpoint backend name the macOS dialog already shows for the companion).

### 3.3 The embed layer runs the service (G3)

`apps/ios-client/embed/src/embed_controllers.{h,cpp}`, `EmbedControllers`: the service and a `HostInputSession`
(§3.6) on one worker thread that owns both.

1. **Start** (`app_init`, after the path overrides): `ProfileStore` with the built-in profiles, the user profiles
   below `<writable_root>/controllers/profiles` (when the folder exists), the shipped game profiles
   (`OpenGames(<resources>/software)`); `HostInputService`; the session with the signature library's hook
   (`swsignature::ProfileSigner`), observing the loads, resets and breakpoints; a `HostInputSessionOwner` registered
   with `HostInputControl` (G6); `StartNative()`.
2. **Bind** (`app_create`): `HostInputSession::Attach` (the instance's source and the router's focus), then Reapply.
3. **Poll** (every 250 ms, as unreal-qt): Reapply when the service's or the `ControllerManager`'s revision moved,
   then `HostInputSession::Poll` (the port-read decision, the haptics gate with the app's foreground state).
4. **Unbind** (`app_destroy`): `Detach` (the source and the haptic feed off, the focus cleared).
5. **Stop** (`app_shutdown`): the owner unregistered, the session gone, `service.Stop()` (every device removed,
   motors stopped), the worker joined.

The host's calls (`Bind`, `Unbind`, `DeviceNames`), the automation verbs (`HostInputControl`'s runner) and the
MessageCenter notifications (the session's `Post`) all run as tasks on the worker, so nothing in the session runs
inside a backend's callback or on two threads at once.

### 3.4 C interface

Controllers start with `app_init` and follow `app_create` / `app_destroy`. One read for the HUD and the app's
foreground state for the haptics gate (H-5):

```c
/* Connected host controllers; names (vendor names) separated by '\n' into names (may be NULL) */
int app_controllers(char* names, size_t size);
/* The app is in the foreground (1) or not (0): the game haptics play only in the foreground */
void app_controllers_set_active(int active);
```

### 3.5 The app

- Info.plist: `GCSupportsControllerUserInteraction`, `GCSupportedGameControllers` (`ExtendedGamepad`).
- The HUD shows the pads (`UNGBridge.controllers`).
- `SceneDelegate` calls `setControllersActive` when the scene becomes active or resigns.
- While a pad is connected the on-screen keyboard is not needed: no change yet.

### 3.6 The shared session (`HostInputSession`)

`core/src/emulator/io/controllers/hostinputsession.{h,cpp}` (in the core, which links the controllers library):
everything unreal-qt's `HostControllers` did around the service that needs no GUI toolkit, moved out unchanged so
the two clients cannot drift.

| Part | What it does |
|------|--------------|
| `Attach` / `Detach` | the instance's `SetHostInputSource`, the router's focus, the haptic feed off on detach |
| `Reapply` | the `ProfileContext` (devices, machine, the program's keys, the manual profile, the debug layer), the player connectors (the auto decision's connector, then next.left, next.right, kempston, sinclair-1, sinclair-2, the keyboard joysticks; a cursor joystick when none), `ProfileStore::Apply`, the haptics trial, the user's connector choices, the connector plans, the haptic feed, the profile's memory markup |
| program context | `OnFileLoaded` / `OnGuestProgram` through a `ProgramSigner` (the signature library's `swsignature::ProfileSigner`; unreal-qt's SHA-256 fallback without it), `OnMachineReset` |
| `Poll` | the port-read auto decision (`DecideAuto`, the menu keys, the mouse buttons) and the haptics gate |
| verbs | `MachineInputs`, `ChoosePlayerConnector`, `SetHapticsTrial`, `KeepAutoDecision`, `SaveUserProfile`, `SaveMarkup` |
| `HostInputSessionOwner` | `IHostInputOwner` over a session, with hooks for an owner that keeps the manual profile and Reapply itself (unreal-qt's settings) |

Threading: one owner thread. `StartObserving(post)` subscribes to `NC_FILE_LOADED`, `NC_GUEST_PROGRAM`,
`NC_SYSTEM_RESET`, `NC_EXECUTION_BREAKPOINT` and hands each handler to `post` (unreal-qt: a queued call on the GUI
thread; the embed: its worker). Its events (`notice`, `autoDecided`, `menuKeysChanged`, `resolved`,
`gameVideoChanged`, `warning`) are plain callbacks: unreal-qt turns them into its signals.

unreal-qt keeps what is about windows and the desk: the settings, the owners queue, the Steam overlay, the wheel
menu, the debugger contexts, the shortcut keys, the arrival / departure toasts, the `controllers.devices` topic.

---

## 4. Phases

| Phase | Content | Done when |
|-------|---------|-----------|
| 1 | §3.1 build, §3.2 backend input, §3.3 service with the built-in and game profiles, §3.4 read, §3.5 plist + HUD | a pad attached to the Mac moves the Kempston joystick of the app in the simulator; macOS / Linux builds and the controllers tests unchanged |
| 2 | §3.6 the shared session: the haptic feed per instance and its gate, the program context (signatures, SHA, file set), the automatic connector decision; `HostInputControl` owner so `controllers` verbs answer on WebAPI / MCP / CLI; light and battery come with the backend (§3.2) | implemented 2026-12-05; left: rumble and the light bar on a device |
| 3 | an on-device controller page (player, connector, profile) if wanted | owner's call |

---

## 5. Testing

- **Unit (every OS):** `GcPad` already has its tests; the `gc:` ids (`gcnames.h`: the slug and the first free number,
  shared by both backends) in `gcnames_test.cpp`. The Objective-C side is the existing companion.
- **Session:** `hostinputsession_test.cpp` on a Pentagon: the first pad on `kempston`, a load of this instance (not
  another's) through the signature hook into the context, the user's "none" and back to automatic through
  `HostInputSessionOwner`, `unavailable` after `Detach`. unreal-qt's `unreal-qt-tests` run over the moved code.
- **Embed:** only the worker and the C calls around the session; no test target of its own, checked in the simulator.
- **Simulator:** a pad on the Mac (Xbox / DualSense over Bluetooth) appears in the HUD, moves the joystick in a
  Kempston test program; WebAPI `state` of the joystick follows.
- **Device:** rumble, light and battery.

---

## 6. Risks

| Risk | Mitigation |
|------|------------|
| `gccompanion.mm` uses an API missing on iOS | it uses GameController / CoreHaptics only, all present since iOS 14; the build in §3.1 shows it |
| A pad without the extended gamepad profile (a Siri Remote, micro gamepad) | not reported by the companion (it watches extended gamepads); harmless |
| GameController delivers input only to the foreground app | the app is in the foreground when it plays; in the background the machine runs without input |
| The same pad named differently on macOS (IOHID id) and iOS (`gc:` id) | profiles bind by family / layout, not by id; a per-device choice made on a Mac follows only `gc:` ids |
