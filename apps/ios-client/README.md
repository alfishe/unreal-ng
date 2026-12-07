# Unreal-NG for iOS and iPadOS

A native iPhone / iPad front-end of the emulator: the core runs in the app process behind a small C interface,
the screen is drawn with Metal, the sound is pulled by a RemoteIO audio unit, and the automation planes (WebAPI, MCP,
CLI) listen on the device like in unreal-qt, so the instance is driven over the network.

Ported from the `ios-client` branch (September 2026) onto the current core in December 2026.

## Layout

```
apps/ios-client/
├── embed/                 the embed library (C interface over the core), built by CMake
│   ├── include/unrealng_embed.h
│   └── src/               embed_api.cpp (instances, frame, keys), embed_audio.* (pulled audio)
├── UnrealNG.xcodeproj     the app (Swift, Objective-C++ bridge, Metal)
├── UnrealNG/
│   ├── App/               AppDelegate (starts the core and a Pentagon), SceneDelegate
│   ├── Audio/             AVAudioSession + RemoteIO, pulls from the core
│   ├── Bridge/            UNGBridge: Objective-C++ over unrealng_embed.h
│   └── Screen/            ScreenViewController (CADisplayLink, Metal, CRT shader, gestures, keyboard)
├── scripts/build.sh       core + xcframework + data + app
└── build/                 everything built (git-ignored)
```

## Building

Needs a Mac with Xcode (the iOS SDKs), CMake 3.20+ and Ninja.

```bash
apps/ios-client/scripts/build.sh               # simulator app, unsigned
apps/ios-client/scripts/build.sh --run         # ... installed and started in an iPhone simulator
DEVELOPMENT_TEAM=<team id> apps/ios-client/scripts/build.sh --device   # signed device app too
apps/ios-client/scripts/build.sh --core-only   # only the xcframework and the data (then build in Xcode)
```

The script:

1. configures the repository for iOS twice, `cmake-build-ios-device` (iphoneos, arm64) and `cmake-build-ios-sim`
   (iphonesimulator, arm64), with Qt, tests, Python and TLS off, and builds `unrealng_embed` and `runtime-data`;
2. merges each slice's static libraries into one `libUnrealNGCore.a` and bundles both into
   `build/UnrealNGCore.xcframework` with `embed/include` as its headers;
3. stages the runtime data (`rom`, `configs`, `fonts`, `symbols`, `boot`, `software`, the test media, the WebAPI pages)
   in `build/data`; the Xcode project copies it into the app as `data/`;
4. builds the app with `xcodebuild`.

In Xcode: run `--core-only` once, open `UnrealNG.xcodeproj`, pick a team under Signing & Capabilities for a device.
The team is not stored in the project.

On macOS the normal build compiles the embed library too (`UNREAL_EMBED`, on by default on Apple hosts), so a core
change that breaks it shows up without Xcode.

## The embed interface

`embed/include/unrealng_embed.h`, all calls from the host's threads:

| Call | What it does |
|------|--------------|
| `app_init` / `app_shutdown` | data roots (`FileHelper` overrides), ports (`UNREAL_WEBAPI_PORT`, `UNREAL_CLI_PORT`), automation planes |
| `app_create` / `app_start` / `app_destroy` | an instance of a model through `EmulatorManager`; start runs it on its own thread and unmutes it |
| `app_frame_info` / `app_copy_frame` | the presented frame (`Screen::SnapshotPresented`: pixels and geometry together, A/V synced), packed RGBA8 |
| `app_audio_attach_pull` / `app_audio_pull_f32` / `app_audio_set_active` | the core's audio callback fills a ring the render callback drains without locks; the ring's fill paces the machine (DRC) |
| `app_keyboard_press` / `_release` / `_release_all` | ZX keys by the WebAPI key names, posted to the instance through the MessageCenter |
| `app_controllers` | the connected game controllers (the service starts with `app_init`, binds the instance of `app_create`) |
| `app_controllers_set_active` | the app's foreground state: the game haptics play only in the foreground |

## Game controllers

Pads connected to the device (Bluetooth, MFi) go through GameController.framework: the controllers library's
`gamecontroller` backend (`core/controllers/src/platform/macos/gcbackend.cpp`) reports each as a `gc:<vendor>#<n>`
device, and the embed layer (`embed/src/embed_controllers.*`) runs its `HostInputService` and the core's
`HostInputSession` (the same one unreal-qt drives) for the instance `app_create` made last: a pad drives the machine's
Kempston / Sinclair / cursor joystick as in unreal-qt, a loaded program's game profile applies (its signatures, its
haptics), the port reads choose the joystick, and the `controllers` verbs answer on the WebAPI / CLI / MCP
(`GET /api/v1/controllers/devices`). The HUD lists the pads (`app_controllers`). The simulator forwards the pads
connected to the Mac. Design and phases: [`ios-gamecontroller-design.md`](../../docs/inprogress/2026-09-19-ios-integration/ios-gamecontroller-design.md).

## Remote control

With the app running, the WebAPI is on port 8090 of the device (the simulator: the Mac's own address), the CLI on
8765. `UNREAL_WEBAPI_PORT` / `UNREAL_CLI_PORT` / `UNREAL_MCP_PORT` move them; `build.sh --run` passes them from its
own environment to the simulated app (`SIMCTL_CHILD_*`), so a Mac that already runs unreal-qt on 8090 is no
conflict:

```bash
UNREAL_WEBAPI_PORT=18990 UNREAL_CLI_PORT=18991 UNREAL_MCP_PORT=18992 apps/ios-client/scripts/build.sh --run
```


```bash
curl http://<device>:8090/api/v1/emulator
curl -X POST "http://<device>:8090/api/v1/emulator/<id>/snapshot/load" \
  -H "Content-Type: application/octet-stream" -H "X-Filename: game.sna" --data-binary @game.sna
```

iOS asks once for local network access (`NSLocalNetworkUsageDescription`).

## Notes

- iOS forbids `system()`: Lua is built with `LUA_USE_IOS` (`core/automation/lua/lib/lua/CMakeLists.txt`).
- iOS apps may not map executable memory: the Xtensa (ESP32) core runs its interpreter there, not its JIT
  (`UNREAL_XTENSA_JIT 0` in `xtensa-cpu.h`); same results, slower. A custom serial baud rate is refused (no serial
  devices for apps).
- The merged library is one relocatable object (`ld -r`), not an archive of the build's archives: those hold
  members with the same name (`machines.cpp.o` of the core and of Lua).
- The app writes only below Application Support (`writable_root`); the bundle is read-only.
- In the background the audio producer is detached (`app_audio_set_active(0)`), so the machine runs on its own clock
  instead of reading an undrained ring as starved.
