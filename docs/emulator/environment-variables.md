# Environment variables

Every switch in this project that is set through an environment variable, in one place. Variables are
grouped by the program that reads them: the application itself, the build wrappers, the test program
(`core-tests`), the benchmarks and the verification tools, and packaging / CI. Most of them are for
development only: a normal user of the emulator needs none of them. "Set" below means "present in the
environment"; for most on/off switches the value does not matter (`=1` is the convention), the
exceptions say so.

## How to set a variable

For one command (macOS / Linux, zsh or bash) put it in front of the command; it applies to that command
only:

```bash
UNREAL_WEBAPI_PORT=8190 ./cmake-build-agent-release/bin/unreal-qt.app/Contents/MacOS/unreal-qt
```

For the rest of the terminal session: `export UNREAL_WEBAPI_PORT=8190` (unset with `unset UNREAL_WEBAPI_PORT`).
Windows `cmd`: `set UNREAL_WEBAPI_PORT=8190` and then the command on the next line (PowerShell:
`$env:UNREAL_WEBAPI_PORT = "8190"`).

## Watch out

- **Variables that rewrite files in the repository.** `UNREAL_SNAPSHOT_GOLDEN_UPDATE`,
  `UNREAL_SLOTS_FITTED_UPDATE`, `UNREAL_SLOTS_MATRIX_UPDATE`, `UNREAL_ASM_UPDATE_GOLDEN` and the
  `UNREAL_*_EXPORT` family (`UNREAL_CTPROBE_EXPORT`, `UNREAL_FUSETEST_EXPORT`, `UNREAL_SNOWTEST_EXPORT`,
  `UNREAL_TURBOTEST_EXPORT`, `UNREAL_ZXTIME_EXPORT`) overwrite tracked expected-result files with whatever
  the current code produces. Never leave them exported in a shell; review `git diff` after using one.
- **Variables that turn checks off.** The "print" switches (`UNREALNG_RECORD_CORE_GOLDEN`,
  `UNREALNG_RECORD_FRAME_GOLDEN`, `UNREALNG_RECORD_SPG_GOLDEN`, `UNREALNG_RECORD_TSCONF_EQUIV`,
  `UNREAL_CONTENTION_GOLDEN_PRINT`, `GS_GOLDEN_PRINT`) print new expected values to paste into the source
  and skip the comparison, so those tests pass whatever the code does. The `*_UPDATE` switches also skip
  the comparing tests while they rewrite. A test run with one of them set proves nothing.
- **Two prefixes for the same kind of switch:** `UNREAL_` and `UNREALNG_` (the older one, still used by a
  few test switches). A misspelled or wrongly prefixed name is silently ignored, nothing warns.
- **`UNREAL_SLOTS_...` means two unrelated things:** `UNREAL_SLOTS_DIR` / `UNREAL_SLOTS_BUILD` /
  `UNREAL_SLOTS_TEST` belong to the build wrappers (machine-wide job slots), `UNREAL_SLOTS_FITTED_UPDATE` /
  `UNREAL_SLOTS_MATRIX_UPDATE` to the expansion-slot tests (they rewrite files).
- **Port switches:** the six server ports each have their own variable. To run a second instance beside a
  first one, move all of them (example in [`tools/verification/unreal-asm/README.md`](../../tools/verification/unreal-asm/README.md)),
  or let unreal-qt do it: [`--port-base`](#all-six-ports-at-once---port-base-and---ports-file).

### All six ports at once: `--port-base` and `--ports-file`

`unreal-qt --port-base N` sets the six port variables for its own process from one number, over whatever the
environment holds: WebAPI N (its WebSocket endpoints too), CLI N+100, MCP N+200, GDB N+300, DeZog N+400, ZRCP N+500
(N from 1 to 65035).

`unreal-qt --port-base auto` picks N itself, so parallel instances (agents, tests) need no bases handed out: the
first base of 20000, 20600, ... 32000 whose six ports can all be bound at that moment (each is bound on all
interfaces and released). The search starts at a base taken from the process id and wraps around, so instances
started together do not try the same base first. A port another process takes between this check and a server's own
start is reported by that server as before ("Port N is already in use"; the application goes on without it). When no
base is free the application says so on stderr and exits with code 2.

`--ports-file <path>` (with `--port-base`, a number or `auto`) writes the choice as one JSON object, through a
temporary file beside it and a rename, so a reader sees no file or the whole one:

```json
{"port_base": 20600, "webapi": 20600, "cli": 20700, "mcp": 20800, "gdb": 20900, "dezog": 21000, "zrcp": 21100, "pid": 4242}
```

The file appears when the ports are decided, before the window exists; the servers come up a moment later (poll the
port, as `mcplib.launch` does). A port is listed whether or not this build has its server. A file that cannot be
written, a wrong `--port-base` value or `--ports-file` without `--port-base` end the application with code 2.

```bash
unreal-qt --headless --port-base auto --ports-file scratch/ports.json &
```

Code: `core/src/common/network/portplan.h` (the search and the file), `unreal-qt/src/main.cpp` (`ApplyPortPlan`).

## 1. The application at run time

Read by the emulator process: `unreal-qt` and every other program built on the core library (the
automation servers live inside it).

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `UNREAL_WEBAPI_PORT` | 1-65535 (8090) | Port of the WebAPI (HTTP/REST) server. Invalid values are ignored. The MCP server's internal client follows it too. | WebAPI server, `core/automation/webapi/src/automation-webapi.cpp:204`; MCP's client `core/automation/mcp/src/webapi-client.cpp:39` |
| `UNREAL_RECENT_FILES` | a file path, or `off` (unset: `<user data>/recent-files.json`) | Where unreal-qt keeps the files opened lately (File > Recent Files, every plane's `recent` list, [media.md → Recent files](../features/media.md#recent-files)); `off` keeps the list in memory for this run. `tools/verification/mcp/mcplib.py` sets `off` for the instances it launches | unreal-qt, `unreal-qt/src/mainwindow.cpp` (`RecentFiles::SetStoreFile`) |
| `UNREAL_WEBAPI_PORTS` | `8090-8099` or `8090,8190` (8090-8099) | Where the example scripts look for a running emulator (after `UNREAL_WEBAPI_PORT`). The emulator itself does not read it. | `data/examples/lib/unreal_webapi.py` |
| `UNREAL_WEBAPI_URL` | a WebAPI base URL (none) | The example scripts talk to this one emulator only, e.g. on another host: `http://192.168.1.5:8090/api/v1`. The emulator itself does not read it. | `data/examples/lib/unreal_webapi.py` |
| `UNREAL_MCP_PORT` | 1-65535 (8092) | Port of the MCP server (for AI agents). | `core/automation/mcp/src/automation-mcp.cpp:111` |
| `UNREAL_MCP_SCHEMAS` | `full` (unset: compact) | `full` makes the MCP server's `tools/list` carry the full tool schemas instead of the compact view (short descriptions, `time_travel`'s rarer arguments left out; `help` gives the rest), [features/mcp → compact listing](../features/mcp/README.md). Read on every `tools/list`. | `core/automation/mcp/src/mcp-compact.cpp` (`compact::Enabled`) |
| `UNREAL_CLI_PORT` | 1-65535 (8765, the CLI module's default) | Port of the text command-line (telnet-style) server. | `core/automation/cli/src/automation-cli.cpp:81` |
| `UNREAL_GDB_PORT` | 1-65535 (2000) | Port of the GDB remote debugging server. | `core/automation/gdb/src/automation-gdb.cpp:26` |
| `UNREAL_DEZOG_PORT` | 1-65535 (12000) | Port of the DeZog debugger server (DZRP protocol). Used when the caller does not pass a port. | `core/automation/dezog/src/automation-dezog.cpp:33`, name in `core/automation/dezog/include/automation-dezog.h:47` |
| `UNREAL_COMPANION_TOKENS` | `name:token[:scope,scope]` entries separated by `;` (none) | Companion clients of a headless instance: devices acting as the user's hands, whose changes open no session ([companion clients](../inprogress/2026-10-16-companion-client/design.md#53-the-environment)). A token has at least 16 characters; scopes `run`, `input`, `media`, `machine`, `rewind`, `debug`, `takeback` or `all` (default: all). Read once when automation starts; never stored. | `core/src/emulator/execution/companionregistry.cpp:828`, called from `core/automation/automation.cpp` |
| `UNREAL_WS_HIGH_WATER_BYTES` | bytes > 0 (262144) | The high-water mark of `/api/v1/ws` backpressure: above it a connection gets control messages only, its values wait for the latest and its events drop the oldest ([websocket-interface.md §4.1](design/control-interfaces/websocket-interface.md#41-backpressure)). Read when the WebAPI starts; `mcplib.launch` sets 16384. | `core/automation/webapi/src/automation-webapi.cpp` (`AutomationWebAPI::start`) |
| `UNREAL_WS_SLOW_CONSUMER_MS` | milliseconds > 0 (10000) | How long a `/api/v1/ws` connection may stay above the high-water mark before it is sent `slow_consumer` and closed. Read when the WebAPI starts; `mcplib.launch` sets 1500 (and `test_ws_surface.py` reads it to know how long to wait). | `core/automation/webapi/src/automation-webapi.cpp` (`AutomationWebAPI::start`) |
| `UNREAL_DEZOG_TARGET_WAIT_MS` | 1-60000 ms (2000) | How long the DeZog server waits for an emulator instance before a connection fails. Mainly for tests that want a short failure. | `core/automation/dezog/src/automation-dezog.cpp:59` |
| `UNREAL_DEZOG_HISTORY` | `0` = off, anything else = on (on) | Turns off the step-back history that DeZog's reverse debugging uses. | `core/automation/dezog/src/dezogdebugadapter.cpp:60` |
| `UNREAL_ZRCP_PORT` | 1-65535 (10000) | Port of the ZEsarUX-compatible remote control server (ZRCP). Used when the caller does not pass a port. | `core/automation/zesarux/src/automation-zesarux.cpp:33`, name in `core/automation/zesarux/include/automation-zesarux.h:48` |
| `UNREAL_SYMBOL_BUNDLES` | `0` = off, anything else = on (on) | Turns off the symbol bundles: the labels of known ROMs (`data/symbols/manifest.json`, shipped as `symbols/` next to `rom/`) that each new instance and each ROM reload imports as sets of origin `bundle`. | `core/src/emulator/emulator.cpp:3752` |
| `UNREAL_DATA_DIR` | a folder (unset) | [unreal-runner](tools/unreal-runner.md): where `configs/` and `rom/` are when they are not beside the binary; `--data-dir` wins. unreal-runner also sets `UNREAL_SYMBOL_BUNDLES=0` for itself unless a plan or `--until-if` may name ROM symbols (a value given by the caller wins) | `apps/unreal-runner/src/runner.cpp` (`ApplyDataDir`) |
| `UNREAL_AUDIO_DIAG` | set / unset (off) | Temporary diagnostics: prints frame timing lateness and audio buffer fill to stderr about every 5 seconds. | `core/src/emulator/mainloop.cpp:92` |
| `UNREAL_XTENSA_JIT` | `0` / `1` (unset: the `esp_jit` feature, default on) | TS-Conf + VDAC4: the ESP32 code through the JIT (`1`) or the interpreter (`0`), over the `esp_jit` feature; for A/B measurements. | `core/src/emulator/platforms/tsconf/vdac4/vdac4board.cpp` |
| `UNREAL_XTENSA_JIT_HOT` | entries (default `8`) | Entries of a block before the JIT compiles a region from it. | `core/src/3rdparty/unreal-xtensa/xtensa-jit.inc` |
| `UNREAL_XTENSA_JIT_WINDOWED` | `0` / `1` (default `1`) | The region JIT's windowed calls: `Exec` runs an ENTRY heading a region and a block that is one RETW on their fast paths, without a one-instruction block (`0`: the interpreter runs them); for A/B measurements. | `core/src/3rdparty/unreal-xtensa/xtensa-jit.inc` |
| `UNREAL_XTENSA_JIT_SHARE` | `0` / `1` (default `1`) | A region ends at a block that heads a region of its own and exits to it instead of compiling a copy (`0`: every region holds all it reaches); for A/B measurements. | `core/src/3rdparty/unreal-xtensa/xtensa-jit.inc` |
| `UNREAL_XTENSA_JIT_CHAIN` | `0` / `1` (default `1`) | arm64 region JIT: an exit looks the next region up and branches into it, a RETW and a CALLn's ENTRY run natively on their fast paths (`0`: every exit returns to `Exec`); for A/B measurements. | `core/src/3rdparty/unreal-xtensa/xtensa-jit.inc` |
| `UNREAL_XTENSA_JIT_STATS` | set | Prints the JIT's counters (native share, regions, refused entries) to stderr every 100000 runs. | `core/src/3rdparty/unreal-xtensa/xtensa-cpu.cpp` |
| `UNREAL_VDAC4_ESP_THREAD` | `0` / `1` (unset: `[VDAC4] EspThread`, default `1`) | TS-Conf + VDAC4: the ESP app's jobs on a worker thread (`1`) or on the emulation thread (`0`). The machine behaves the same either way ([design §7.5](../inprogress/2026-11-15-tsconf-vdac4/design.md#75-quantum-model-implemented-jobs)); for A/B measurements. | `core/src/emulator/platforms/tsconf/vdac4/vdac4board.cpp:102` |
| `UNREAL_VDAC4_FT_THREAD` | `0` / `1` (unset: `[VDAC4] FtThread`, default `0`) | TS-Conf + VDAC4: the Tang / FT812 work the ESP app's jobs hand over on a thread of its own (`1`) or on the job's thread (`0`). Same behaviour either way. | `core/src/emulator/platforms/tsconf/vdac4/vdac4board.cpp:107` |
| `UNREAL_VDAC2_FT_DRAW_THREAD` | `0` / `1` (unset: `[VDAC2] FtDrawThread`, default `1`) | TS-Conf + VDAC2: the FT812's drawing on the library's renderer thread (`1`, `EveSetAsyncDrawing`) or on the emulation thread (`0`). The same picture, line costs and metrics either way; off while a bus capture is written and in a TTD replay. For A/B runs of one build. |
| `UNREAL_VDAC2_FT_DRAW_THREADS` | `0`..`64` (unset: `[VDAC2] FtDrawThreads`, default `1`) | TS-Conf + VDAC2: threads drawing the FT812's lines side by side, the drawing thread included (`EveSetDrawThreads`); `1` = one (the default); `0` = half the host's cores, at most 4. The same picture, REG_TAG, line costs and metrics either way. For A/B runs of one build. |
| `UNREAL_VDAC4_FT_DRAW_THREAD` | `0` / `1` (unset: `[VDAC4] FtDrawThread`, default `1`) | TS-Conf + VDAC4: the FT812's drawing on the library's renderer thread (`1`, `EveSetAsyncDrawing`) or where the FT812 runs (`0`). The same picture, line costs and metrics either way; off while a bus capture is written and in a TTD replay. For A/B runs of one build. |
| `UNREAL_VDAC4_FT_DRAW_THREADS` | `0`..`64` (unset: `[VDAC4] FtDrawThreads`, default `1`) | TS-Conf + VDAC4: threads drawing the FT812's lines side by side, the drawing thread included (`EveSetDrawThreads`); `1` = one (the default); `0` = half the host's cores, at most 4. The same picture, REG_TAG, line costs and metrics either way. For A/B runs of one build. |
| `UNREAL_VDAC4_ESP_LATENCY` | 1-16 ms (unset: `[VDAC4] EspLatencyMs`, default 4) | TS-Conf + VDAC4: how many emulated ms after its job the ESP app's outputs (events, sound, log) reach the firmware; the worker may run that far behind. Part of the emulated behaviour: a different value is a different (still deterministic) run. | `core/src/emulator/platforms/tsconf/vdac4/vdac4board.cpp:112` |
| `UNREAL_VDAC4_TTD_KEYFRAME` | captures, `1`..`1000` (unset: 25 in slot 0 and the FT812, 50 while the Quake II core runs) | TS-Conf + VDAC4 time travel: the ESP's keyframe interval, the same for every personality; other values are ignored. Only what is stored and the seek's time change ([ttd-design §9.5](../inprogress/2026-11-15-tsconf-vdac4/ttd-design.md#95-k-per-personality-the-quake-ii-core-at-50-2026-11-27)). Read once per TTD device; for A/B runs of one build. | `core/src/debugger/ttd/tsconf/ttdvdac4.cpp`, `TTDVdac4EspCpu::TTDVdac4EspCpu` |
| `UNREAL_VDAC4_TTD_MEMORY_CHECK` | `1` on (unset or `0`: off) | TS-Conf + VDAC4 time travel: every capture also hashes the whole ESP memory and compares it with the hash kept from the written pieces; a page the write watch missed goes to stderr (`vdac4 ttd: the write watch missed ...`) and counts in the device's `watchMisses`. A check of the watch for new ESP code, about 0.5 ms per frame ([ttd-design §6.3](../inprogress/2026-11-15-tsconf-vdac4/ttd-design.md#63-the-esp-memory-check-2026-11-27)). Read once per TTD device. | `core/src/debugger/ttd/tsconf/ttdvdac4.cpp`, `TTDVdac4EspCpu::TTDVdac4EspCpu` |
| `UNREAL_VDAC4_Q2_TIMING` | `0` off (unset or other: on) | TS-Conf + VDAC4: the Quake II core's command queue runs by the ESP's time and the core's draw cost (fitted to the core's RTL), so the game waits for a full queue and the frame swap as on the board (32-37 fps in the demo). `0`: every command runs when its last word arrives, the queue never fills (about 78 fps); for A/B runs of one build ([quake2.md §8.4](../inprogress/2026-11-15-tsconf-vdac4/quake2.md#84-the-cores-draw-cost-timed-queue)). Part of the emulated behavior. | `core/src/emulator/platforms/tsconf/vdac4/vdac4board.cpp` |
| `UNREAL_VDAC4_PSRAM_RESERVE_KB` | KB, `0` up to half the PSRAM (unset: `1440`) | TS-Conf + VDAC4: PSRAM the emulated firmware holds before an app starts (its own buffers on the real board), so an app finds as much free PSRAM as on the board (the author of Quake II measured 1440 KB on the board; the game sizes its level area from what is free, [quake2.md](../inprogress/2026-11-15-tsconf-vdac4/quake2.md)). Part of the emulated behavior. | `core/src/emulator/platforms/tsconf/vdac4/esp/espapphost.cpp` |
| `ZXDLSS_THREADS` | number >= 1 (logical cores, at most 8) | Number of threads for the ZX-DLSS GigaScreen de-flicker filter (`mod-tpgw`). | `core/src/emulator/video/zxdlss/mod_tpgw.cpp:78` |
| `UNREAL_QT_STRESS_WINDOWS` | comma list of `debugger`, `ttd`, `media`, `network`, `slots`, `nextlayers`, `traffic`, `midi`, `tape`, `log`, `keyboard` (the on-screen keyboard), or `all` (unset) | unreal-qt only, for the sanitizer stress: opens the listed windows at startup so their refresh paths run while instances are created and removed (`tools/sanitize/stress_round.sh --busy-gui` sets `all`). Unknown names are logged and skipped. | `unreal-qt/src/mainwindow.cpp:693` |
| `UNREAL_HANDHELD` | `1` / `0` (unset: on in Steam Deck Game Mode, `XDG_CURRENT_DESKTOP=gamescope`) | unreal-qt handheld mode: the controller menu over the picture (`handheld.menu`, Menu on the Deck; [handheld menu design](../inprogress/2026-11-12-handheld-menu/README.md)). `1` turns it on on a desktop to test it (arrows, Enter, Escape, X, Y, Q / E drive it), `0` off even in Game Mode. | `unreal-qt/src/handheld/handheldmode.cpp`, `handheld::IsHandheldMode` |
| `UNREAL_GPU_ALLOW_SOFTWARE` | `1` (unset: off) | unreal-qt screen window: a software GL rasterizer (Mesa llvmpipe / softpipe, Microsoft Basic Render) is taken as a GPU instead of falling back to the CPU path. Slower than the CPU path; for checking the GL path and the presenters where no other GL exists (a container on Xvfb, a VM). | `unreal-qt/src/widgets/devicescreenglwindow.cpp`, the GPU probe |
| `UNREAL_PRESENTER` | `gl` (unset: native where there is one) | unreal-qt screen window: `gl` keeps the GL present (`swapBuffers` on the vblank) instead of the native presenter. On macOS the native one is Metal: GL draws into an IOSurface, a `CAMetalLayer` shows it with `presentDrawable:atTime:` at the frame's audio time. On Windows it is DXGI: GL draws into a D3D11 texture shared through `WGL_NV_DX_interop2`, a presenter thread presents a flip-discard swap chain at the frame's time (no extension or no D3D11: GL). On Linux (X11, Wayland) it is the timed GL swap (`gl-timed`): GL draws into shared textures, a present thread with its own context on the window swaps each frame at its time; with no screen times (Wayland / EGL: no `GLX_OML_sync_control`) the window keeps the GL swap unless `present_policy` is `vrr`. | `unreal-qt/src/widgets/devicescreenglwindow.cpp`, `UseNativePresenter` |
| `UNREAL_RENDERER` | `gl`, `vulkan` (unset: View > Renderer, else GL) | unreal-qt screen window, at start (over View > Renderer / the automation's `renderer`, which take over from there): `vulkan` draws every pass (composition, beam models, custom shader, shader presets, HUD) with the Vulkan backend of the GPU layer and presents through `gpu::VulkanPresenter` (a swapchain, a present thread at the frame's time; built by default on Linux, macOS / Windows with `-DUNREAL_VULKAN=ON`). A build without Vulkan and glslang, a machine without a Vulkan 1.3 GPU, or a failure: GL. See `docs/inprogress/2026-11-19-vulkan-renderer`. | `unreal-qt/src/widgets/devicescreenglwindow.cpp`, `WantedRenderer` |
| `UNREAL_VULKAN_DEVICE` | part of a GPU name, e.g. `nvidia`, `intel`, `llvmpipe` | the Vulkan renderer's GPU: the first whose name holds it (any case); unset: for the window on Linux the GPU the display hangs on (`boot_vga`, the compositor's), then a discrete GPU before an integrated one before a software one | `unreal-qt/src/gpu/vulkandevice.cpp` |
| `UNREAL_VULKAN_VALIDATION` | `1` | the Vulkan renderer's instance with the Khronos validation layer (its messages on stderr) | `unreal-qt/src/gpu/vulkandevice.cpp` |
| `UNREAL_GPU_COMPARE_OUTPUT` | a directory | `unreal-qt-tests` `GpuCompare_Test`: both backends' pictures kept as PNGs (`<name>-gl.png`, `<name>-vk.png`) | `unreal-qt/tests/qt/gpucompare_test.cpp` |
| `UNREAL_PRESENT_POLICY` | `auto`, `vrr`, `vsync` (unset: `[VIDEO] PresentPolicy`, default `auto`) | Native presenter, overrides `[VIDEO] PresentPolicy` and the window setting `present_policy` (a bad value is logged and ignored). macOS (Metal): `vrr` presents each frame at its time, `vsync` on the refresh grid, `auto` by whether the display has a refresh range. Linux (`gl-timed`): `vrr` swap interval 0 at the frame's time, `vsync` interval 1 at the time, `auto` VRR where `vrr_support` is yes (X11 RandR `vrr_capable`, fullscreen window), back to interval 1 by the Windows rule below. Windows: `vrr` presents with `Present(0, ALLOW_TEARING)` at the frame's time (a G-Sync / FreeSync display starts its refresh there), `vsync` with `Present(0)` without tearing (the newest frame presented before a refresh shows there; a G-Sync panel with G-Sync on for windows follows the frames this way too, measured on an AW3821DW). `auto` starts with VRR when tearing is supported and turns to vsync once the kernel vblanks stay on the display's grid while the frames do not (a fixed display). | `unreal-qt/src/widgets/devicescreenglwindow.cpp`, `DeviceScreenGLWindow::setFrameSource`; `unreal-qt/src/platform/windows/dxgipresenter.cpp`, `DxgiPresenter::CheckVrr` |
| `UNREAL_PRESENT_LEAD_MS` | 1-40 ms (unset: macOS one display refresh + 6 ms, adapted to the load between + 4 and + 20 ms: a present shown a refresh late adds 1 ms, 600 on time in a row take 1 ms back; Windows 8 ms adapted the same way between 4 and 20 ms) | Native presenter: how long before a frame's target it is drawn and handed over. The window server composes a refresh ahead, so less than a refresh shows frames one refresh late (60 Hz: 6 ms gave 19.5 ms on-screen error p50, 18 ms 8.4 ms); the draw comes on top (GL fence waits up to 10 ms on a busy GPU: under load 18 ms left 15 % of frames a refresh late, 23 ms 2 %). Frames latch some 60 ms before their target, so a longer lead costs nothing until it reaches frames not emulated yet. | `unreal-qt/src/widgets/devicescreenglwindow.cpp`, `DeviceScreenGLWindow::presentLeadNs` |
| `UNREAL_PRESENT_LOG` | set / unset (off) | Native presenter: logs its statistics every 5 s (presents, shown, dropped, on-screen error p50 / p99 / max against the time asked for, GL fence wait (Windows: the interop unlock), `nextDrawable` wait (Windows: the swap chain's waitable object), the display's refresh range, occlusion). | `unreal-qt/src/widgets/devicescreenglwindow.cpp`, `DeviceScreenGLWindow::renderNative` |
| `UNREAL_PRESENT_DISPLAY_LINK` | `0` (unset: on) | Native presenter (Metal), a fixed display (`b-vsync`): `0` keeps the window's present timer (each frame at its target, the lead adapted) in place of the display link (macOS 14+), whose ticks draw the frame due at each refresh and present it for that refresh. For A/B checks of the two. | `unreal-qt/src/platform/macos/metalpresenter.mm`, `MetalPresenter::SetRefreshHandler` |
| `UNREAL_PRESENT_DUMP` | a file path (none) | Native presenter (Metal): a drawable as it goes to the screen (from the 200th present; delete the file for another), read back and written as a binary PPM (the layer stops being framebuffer-only while set): checks the picture is upright with the right colours where a screen capture is not allowed. | `unreal-qt/src/platform/macos/metalpresenter.mm`, `EncodeDump` |
| `UNREAL_PRESENT_TRACE` | a file path (none) | Native presenter (Metal, DXGI, Linux `gl-timed`, Vulkan): one line per present, `serial asked submitted onScreen latched planned woke drawableWait` in steady-clock ns (`asked` 0 = at once, `onScreen` 0 = dropped; `planned` / `woke`: the wake the presenter set and the one that drew it; `drawableWait`: how long `nextDrawable` / the waitable object blocked; DXGI's `onScreen` is the first kernel vblank after the present, less one scan-out under VRR; `gl-timed` the `GLX_OML_sync_control` UST of the swap, 0 without it; Vulkan the time `VK_EXT_present_timing`, `VK_KHR_present_wait` or `VK_GOOGLE_display_timing` gives), for the on-screen timing analysis. The first presenter of the process truncates the file, a presenter made anew (a GPU reset, a restart) appends. | `unreal-qt/src/platform/macos/metalpresenter.mm`, `unreal-qt/src/platform/windows/dxgipresenter.cpp`, `unreal-qt/src/platform/linux/gltimedpresenter.cpp`, `unreal-qt/src/gpu/vulkanpresenter.cpp` |
| `UNREAL_TEST_GPU_HANG` | `d3d:<s>`, `gl:<s>` (unset: off) | Test only, compiled in only with the CMake option `UNREAL_TEST_HOOKS` (default: the value of `TESTS`): `<s>` seconds after the start the screen's GPU work never ends, so the system resets the GPU (Windows TDR) and the window has to recover. `d3d`: a compute shader on the DXGI presenter's D3D11 device (Windows); `gl`: a vertex shader in the screen window's GL context (on NVIDIA, .101 driver 32.0.16.1088, the driver's own thread then crashes after the reset: a test of the driver, not of the window). The window then makes its GL context, GL objects and native presenter anew (`DeviceScreenGLWindow::recreateLostContext`, the presenter made again, a new native window when the old device keeps the swap chain). | `unreal-qt/src/platform/windows/dxgipresenter.cpp`, `unreal-qt/src/widgets/devicescreenglwindow.cpp` |
| `UNREAL_TEST_PRESENT_FAIL` | seconds (unset: off) | Test only, `UNREAL_TEST_HOOKS` builds: `<s>` seconds after the start every native `BeginFrame` fails, so the screen window walks its recovery: the presenter restarted after 2 s of failures, more than 3 restarts in 60 s fall back to GL `swapBuffers` for the window's life (macOS: the window's surface switched to OpenGL). | `unreal-qt/src/widgets/devicescreenglwindow.cpp`, `unreal-qt/src/platform/presenterrecovery.h` |
| `UNREAL_TEST_PRESENT_RATE` | Hz (unset: off) | Test only, `UNREAL_TEST_HOOKS` builds: the back-pressure test. The screen window hands over the frame on screen as a new frame at that rate, each at its own time, on the timer path (not the display link, not smooth motion); the machine's frames are not presented meanwhile. Frames faster than the display, which no machine makes on a 60 Hz display (README 1.2 of the presenter stabilization). | `unreal-qt/src/widgets/devicescreenglwindow.cpp` |
| `UNREAL_TEST_PRESENT_SLOT` | `0` (unset: on) | Test only, `UNREAL_TEST_HOOKS` builds: `0` turns the window's back-pressure (`PresentSlot`) off, the other side of an A/B with `UNREAL_TEST_PRESENT_RATE`. | `unreal-qt/src/widgets/devicescreenglwindow.cpp` |
| `UNREAL_EFFECTS_DEVICE` | `gpu`, `cpu` (unset: `[VIDEO] EffectsDevice`, default `gpu`) | unreal-qt GPU screen: where smooth motion's blend, motion search and composition run. `gpu`: fragment passes over integer textures (GL 3.3 core), the picture read back for the CRT grading; `cpu`: the integer reference. The same bits either way (unreal-qt-tests `SmoothMotionGPU_Test`); a GPU that fails to build its passes falls back to the CPU with a warning. The software screen is always the CPU. | `unreal-qt/src/widgets/smoothmotiongpu.cpp`, `DeviceScreenGLWindow::setFrameSource` |
| `UNREAL_SMOOTH_MOTION` | `off`, `blend`, `interpolate`, `interpolate-lite`, `auto` (unset: `[VIDEO] SmoothMotion`, default `off`) | unreal-qt screen (GPU and software): the picture between two frames on a fixed display. `off` shows the frame due (the 50-on-60 beat), `blend` mixes the two frames around each refresh's time, `interpolate` draws every pixel from the moving layer that explains it at that time (`LayerFlow`: the 8x8 blocks' motion vectors fitted per pixel, decided per block; the nearer frame where nothing fits), `auto` (View > Video Synchronization) interpolates only while the display has neither VRR nor a rate fitting the machine's (the software screen with `interpolate-lite`); a game profile's `video:` section steps between the game's own pictures. On a refresh grid (Metal: the last `presentedTime`, DXGI: the kernel vblanks) every refresh gets its picture; on VRR each frame is shown at its time as it is. Integer CPU reference, the same bits on every compiler. | `core/src/emulator/video/smoothmotion.h`, `unreal-qt/src/widgets/devicescreenglwindow.cpp`, `DeviceScreenGLWindow::setFrameSource` unreal-videowall: the wall's smooth motion at start (View > Smooth Motion, `tilegrid.smooth_motion`; `auto` is `interpolate-lite` there), GPU grid only |
| `UNREAL_SMOOTH_FIELDS` | `cpu`, `gpu` (unset: `cpu`) | unreal-qt GPU screen, `interpolate`: where the 8x8 blocks' motion field is estimated. `gpu` runs the search in GL fragment passes (the same bits as the CPU); the CPU on the engine's pool is faster on real content (M1 Ultra: 0.3-1.1 ms p50 vs 3.4-4.5 ms), so it is the default. Read when the GPU smooth motion is made. | `unreal-qt/src/widgets/smoothmotiongpu.cpp` |
| `UNREAL_SMOOTH_THREADS` | 1-32 (unset: half the cores, at most 8, the caller included) | Smooth motion's CPU passes (the motion fields, interpolate's per-vector and per-pixel passes) split over a pool of this many threads; 1 runs them on the caller alone. The pictures are the same at any count (every part writes only its own pixels). | `core/src/emulator/video/smoothmotion.cpp`, `SmoothMotion::Pool` |
| `UNREAL_SMOOTH_TRACE` | a folder (none) | unreal-qt screen window (GPU): smooth motion's live trace for `tools/verification/smoothmotion/live` - from the first refresh after a file `start` appears in the folder, smooth motion reset, every frame pushed and every refresh's plan and picture (`events.tsv`, `frames.rgba`, `refreshes.rgba`), held in memory and written at the end. | `core/src/emulator/video/smoothtrace.h`, `unreal-qt/src/widgets/devicescreenglwindow.cpp` |
| `UNREAL_SMOOTH_TRACE_SKIP` | refreshes (0) | With `UNREAL_SMOOTH_TRACE`: refreshes after `start` appears before the trace starts. | `core/src/emulator/video/smoothtrace.h` |
| `UNREAL_SMOOTH_TRACE_REFRESHES` | refreshes (600) | With `UNREAL_SMOOTH_TRACE`: refreshes traced (about 0.8 MB of memory each at 352 x 288). | `core/src/emulator/video/smoothtrace.h` |
| `UNREAL_RECORDING_FFMPEG_SCALE` | set (unset: off) | Content recording (`video record`) through ffmpeg with a fixed frame (1080p, 720p...): ffmpeg builds the frame from the source picture (conversion, nearest scaling, 4:2:0, bars). Unset, the frame (1080p, 1440p, 4K) is built as NV12 on the encoder's writer thread (`FrameScaler::ScaleIntoNv12`) and ffmpeg only encodes. For A/B runs. Read at each recording's start. | `core/recording/src/encoders/ffmpeg_pipe_encoder.cpp`, `Start` |
| `UNREAL_RECORDING_FFMPEG_NVENC` | set (unset: off) | NVENC through ffmpeg instead of the in-process `NvencSession`: Linux content recording (`video record`) with a fixed frame (ffmpeg encodes the NV12 frames from the FIFO, `h264_nvenc` / `hevc_nvenc`), and the window recording with transfer nv12 on Linux / Windows (ffmpeg takes the NV12 frames and the sound while recording). Any value counts, an empty one too. For A/B runs. Read at each recording's start. | `core/recording/src/encoders/ffmpeg_pipe_encoder.cpp`, `Start`; `unreal-qt/src/widgets/windowrecorder.cpp`, `begin` |
| `UNREAL_WINDOW_RECORDER_TIMING` | set, not `0` (unset: off) | unreal-qt window recording (Record > Window...): every picture's time on the recorder's writer thread on stderr, `window-recorder frame <how> <ms> ms`, `<how>` = `native` (the Mac's writer), `nv12` (built in NV12 for `transfer nv12`), `composed` (composed and sent), `same` (unchanged, not sent). Read once per recording. `tools/verification/recording/` reads it. | `unreal-qt/src/widgets/windowrecorder.cpp`, `pictureHandled` |
| `UNREAL_START_MUTED` | `1` (unset or `0`: off) | A windowed unreal-qt leaves every instance muted from its first sample: the GUI does not unmute the instance it binds (it does without this). Agents' and tests' runs with a window set it, so nothing is heard before a mute call could land; the user or `PUT /audio/mixer/master {"muted":false}` unmutes. A windowless session is silent anyway (`UNREAL_WINDOWLESS_DEVICES`); `tools/verification/mcp/mcplib.py` sets it for the instances it launches all the same | `unreal-qt/src/mainwindow.cpp` (`bindEmulatorAudio`) |
| `UNREAL_WINDOWLESS_DEVICES` | comma list of `sound`, `controllers`, `streamdeck`, or `all` (unset: none) | What a windowless unreal-qt (the `offscreen` or `minimal` platform, `--headless`: agents' and tests' instances) uses all the same. Without it such a session touches nothing of the person's: the sound is silent (the audio device still runs, it paces the emulation; the speakers get zeros), no gamepad, HID device or Surface Dial is opened, no Stream Deck daemon is started. A session with windows uses everything. `tools/verification/streamdeck/acceptance.py` sets `streamdeck` | `unreal-qt/src/platform/windowlesssession.h` |
| `UNREAL_QT_VIEW_SETTINGS` | `off` (unset: on) | unreal-qt neither reads nor writes the picture it keeps across sessions (QSettings `View/*`: GPU, CRT profile and parameters, blending, scale, HUD and theme; never overscan / viewport: a new Pentagon starts without them): the window starts with the defaults and leaves the user's settings alone. `tools/verification/mcp/mcplib.py` sets it for the instances it launches ([command-interface.md](design/control-interfaces/command-interface.md#gui-window-display-settings)). | `unreal-qt/src/mainwindow_picture.cpp`, `MainWindow::restoreViewSettings` |
| `UNREAL_GUI_CONTROL_PORT` | 0-65535 (unset: no TCP listener; 0: any free port) | The GUI control plane's TCP listener in unreal-qt and unreal-videowall, besides its local socket, without authentication ([gui-control](design/gui-control/README.md#8-settings)). `--gui-control-port` wins. | `guicontrol/src/host.cpp` (`HostOptions::FromEnvironment`) |
| `UNREAL_GUI_CONTROL_BIND` | an address (unset: all interfaces) | The address of that TCP listener. `--gui-control-bind` wins. | `guicontrol/src/host.cpp` (`HostOptions::FromEnvironment`) |
| `UNREAL_GUI_CONTROL_DIR` | a directory (`<runtime dir>/unreal-ng/gui`) | Where GUI programs write their discovery files and `unreal-gui` looks for them; tests point it at scratch. | `guicontrol/src/discovery.cpp` (`discovery::Directory`) |
| `XDG_CURRENT_DESKTOP` | set by the session; `gamescope` = Steam Deck Game Mode | Under `gamescope` unreal-qt starts full screen without its menu, toolbars and status bar, keeps it so, and starts a Pentagon 128K when the command line names no file ([install/steamdeck/README.md](../../install/steamdeck/README.md#game-mode)); the Steam Deck launcher `unreal-ng.sh` then sets `QT_QPA_PLATFORM=xcb`. Linux only | unreal-qt, `unreal-qt/src/platform/linux/steamdeckgamemode.cpp`; `install/steamdeck/unreal-ng.sh` |
| `QT_WAYLAND_FRAME_CALLBACK_TIMEOUT` | milliseconds, `0` = none (unreal-qt sets `0` on Linux when unset; Qt's default 100) | Qt's own variable: how long a Wayland window may wait for its frame callback before Qt marks it hidden. unreal-qt turns the clock off: full screen, the opaque emulator screen covers the main window and a compositor may send that window no frame callback at all (GNOME under a remote desktop); Qt then hid it for good, the screen (its subsurface) with it, and the picture stopped. A GL swap still waits at most 100 ms for the screen's own callback. A value set outside wins | unreal-qt, `unreal-qt/src/main.cpp` (`main`), read by Qt's Wayland plugin |
| `UNREAL_MCP_URL` | URL (`http://127.0.0.1:8092/mcp`) | Where the `unreal-mcp-bridge` (stdio-to-HTTP bridge for MCP clients) connects. The `--url` argument wins. | `core/automation/mcp/bridge/src/main.cpp:34` |

Docs: ports in [`.recipe/_common/setup.md`](../../.recipe/_common/setup.md) and
[`core/automation/gdb/README.md`](../../core/automation/gdb/README.md); the bridge in
[`core/automation/mcp/bridge/README.md`](../../core/automation/mcp/bridge/README.md); DeZog history in
[`reverse-debugging.md`](../inprogress/2026-08-27-dezog-integration/reverse-debugging.md); the TTD
backend in [`testdata/ttd/README.md`](../../testdata/ttd/README.md).

## 2. Building and the build / test wrappers

Read by the scripts in `tools/build/` ([`tools/build/README.md`](../../tools/build/README.md)).

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `BUILD_DIR` | a folder (`cmake-build-agent-release` in the repository root) | Build directory to configure and build in. | `tools/build/build.sh:28`, `tools/build/test.sh:12` |
| `UNREAL_CMAKE_ARGS` | CMake options, space-separated, no space inside a value (none) | More options for the configure `build.sh` runs (and `test.sh` through it), after its own, so they can override them: `-DENABLE_RECORDING=OFF`, `-DBENCHMARKS=ON`. A new value configures again; the CMake cache keeps them, so later runs without the variable build the same variant. Give a variant its own `BUILD_DIR`. See [`tools/build/README.md`](../../tools/build/README.md#what-agents-run). | `tools/build/build.sh:50` |
| `UNREAL_CONFIGURE` | `1` = force (configure when the files changed) | Makes `build.sh` run the CMake configure step even though the set of files, its options and CMake are those of the last configure (`<build dir>/configure.stamp`). | `tools/build/build.sh:68` |
| `UNREAL_DEBUG_INFO` | `full`, `lines`, `none` (`lines`) | Debug info of the build `build.sh` configures, passed as `-DUNREAL_DEBUG_INFO`: `lines` = line tables only (backtraces keep files and lines; MSVC: none), `full` for variables in a debugger. A plain CMake configure defaults to `full`. See [`tools/build/README.md`](../../tools/build/README.md#debug-info). | `tools/build/build.sh:45` |
| `UNREAL_JOBS` | number (half the logical cores, at least 1) | Parallel compile jobs (`ninja -j`) and the job count of the parallel test run. | `tools/build/build.sh:30`, `tools/build/test.sh:14` |
| `UNREAL_NO_CONFIGURE` | `1` = skip (configure when the files changed) | Skips the CMake configure step that `build.sh` runs when the set of files, its options or CMake changed since the last configure. Only for a tight edit-compile loop on a tree that did not change. | `tools/build/build.sh:39` |
| `UNREAL_NO_LINT` | `1` = skip (check every time) | Skips the source checks of the CI lint job (`tools/verification/gui-instance-reads.sh`) that `build.sh` runs before every build. They take a fraction of a second and never stop the build; a failure is printed. | `tools/build/build.sh:77` |
| `UNREAL_NICE` | `0` = normal priority (lowered, `nice 10`) | Runs builds and tests at normal priority. For benchmarks / timing runs on a quiet machine. | `tools/build/slot.py:225` |
| `UNREAL_SLOTS_BUILD`, `UNREAL_SLOTS_TEST`, `UNREAL_SLOTS_<POOL>` | positive number (build 2, test 1, others 1) | How many builds / test runs may run at once machine-wide. Not to be confused with the slot tests' variables (section 4). | `tools/build/slot.py:58` |
| `UNREAL_SLOTS_DIR` | a folder (`$XDG_CACHE_HOME/unreal-ng/slots`, else `~/.cache/unreal-ng/slots`) | Where the lock files of the build / test slots live. Everything sharing a folder shares the limits. | `tools/build/slot.py:50` |
| `TEST_SHARDS` | number or `auto` (`auto` = logical cores) | Number of parallel shards; the script's second argument wins. | `scripts/run-tests-parallel.sh:40` ([`core/tests/README.md`](../../core/tests/README.md)) |
| `UNREAL_TEST_TIMEOUT` | seconds (900; 3600 with `UNREAL_LONG_TESTS=1`) | The parallel runners' hang guard: a test process still running after it is killed and the run fails naming it "timed out". The bash runner prints the process's threads' stacks first (`sample` on macOS, `gdb` on Linux, with `sudo -n` when ptrace of a sibling is not allowed). | `scripts/run-tests-parallel.sh`, `scripts/run-tests-parallel.ps1` ([`core/tests/README.md`](../../core/tests/README.md#parallel-test-execution)) |
| `UNREAL_TEST_TIMES` | a folder or `off` (`test-times/` beside the test binary) | The parallel runners' per-test times: the shards split the tests by the previous run's times in `current/` and write theirs to `next/`. `off`: GTest deals the tests by count. | `scripts/run-tests-parallel.sh`, `core/tests/_helpers/testschedule.h` ([`core/tests/README.md`](../../core/tests/README.md#parallel-test-execution)) |
| `UNREAL_TUI_SDL` | `ON`, `OFF` (`OFF`) | Whether the build `build.sh` configures gives the terminal debuggers their SDL3 pixel window, passed as `-DUNREAL_TUI_SDL`. Off by default: SDL's compiler checks cost about 30 s of a new build directory's configure; CI and the release packages build the window. A plain CMake configure defaults to `ON`. | `tools/build/build.sh:45` |

CMake reads a few standard variables while configuring: `VCPKG_ROOT` (Windows dependencies,
`cmake/ToolchainDetection.cmake:268`, `cmake/DependencyCheck.cmake:20`), `QT_INSTALL_PATH`, `QTDIR`,
`Qt6_DIR`, `CMAKE_PREFIX_PATH` (finding Qt, `cmake/QtDiscovery.cmake`, `cmake/WinDeployQt.cmake`),
`OPENSSL_ROOT_DIR` (`core/automation/webapi/CMakeLists.txt:50`), `MACOSX_DEPLOYMENT_TARGET`
(`cmake/MacOSDeploymentTarget.cmake:8`), `CC` and the Visual Studio variables (`VSINSTALLDIR`,
`VCToolsInstallDir`, `VSCMD_ARG_TGT_ARCH`) for compiler detection (`cmake/ToolchainDetection.cmake:137`), and
`DESTDIR` at install time (`cmake/LinuxPackaging.cmake:21`). These have their usual CMake meaning.

## 3. core-tests: switches that change behavior

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `UNREAL_TEST_SCRATCH_DIR` | a folder (`scratch/` in the repository root) | Moves the tests' scratch folder off the project tree. The Linux Docker build sets it (`docker/linux/build.sh:92`) because some file operations fail on a macOS shared folder. | `core/tests/_helpers/testpathhelper.h:277` ([`docker/linux/README.md`](../../docker/linux/README.md)) |
| `UNREAL_TEST_KEEP_SCRATCH` | set / unset (deleted) | Keeps each run's per-process scratch folder at exit, to look at what the tests wrote. | `core/tests/_helpers/testpathhelper.h:56` ([`core/tests/README.md`](../../core/tests/README.md)) |
| `UNREAL_FUNCTIONAL_TESTS` | exactly `1` (off: skipped) | The functional tier of `core-tests`: tests that need what a unit test must not touch (the real clock or a real timer, threads whose pace decides the outcome, the kernel, a boot bounded by a deadline) skip themselves unless it is set. Their suite names end in `_Functional` (files in `core/tests/functional/`): `UNREAL_FUNCTIONAL_TESTS=1 core-tests --gtest_filter='*_Functional.*'`. Not part of the default run or of CI. Among them `LinuxUhid_Functional.*` (Linux, needs root): the evdev backend against the kernel's own drivers with pads emulated through `/dev/uhid` (DualSense, DualSense Edge, Xbox Wireless, Luna, GameCube adapter, Switch Pro, Joy-Cons); the emulated pads appear on the machine for a few seconds. Replaces `UNREAL_UHID_TESTS`. | `core/tests/_helpers/testtier.h` (`TestTier::Functional`, `SKIP_UNLESS_FUNCTIONAL`) ([`core/tests/README.md`](../../core/tests/README.md#the-functional-suite-_functional)) |
| `UNREAL_TEST_TIME_SCALE` | a factor ≥ 1 (1) | Multiplies the timeout of every `TestWait` wait (and the deadlines built with `TestWait::Scaled`), for runs many times slower than native: valgrind (`tools/sanitize/valgrind.sh` sets 20). A passing wait still returns as soon as its condition holds. | `core/tests/_helpers/testwaithelper.h` ([sanitizers.md](../testing/sanitizers.md)) |
| `UNREAL_TEST_TTD_CRASH_PATH` | a file path (unset) | Set by `TTDSessionWriterDeathTest` itself on Windows, where a death test's child is a new process with its own scratch folder: the child writes the crashed session where the parent reads it. Not for setting by hand. | `core/tests/debugger/ttd/engine/ttdsessionfile_test.cpp` |
| `UNREAL_LONG_TESTS` | exactly `1` (off) | The long tier: tests that prove their claim on a short scenario by default (a few frames, one replay, a sample of a corpus) run the full one too (every file, whole boots, thousands of frames). CI's full run sets it (`build-gcc-latest`). New long variants use this variable, not a new one. | `core/tests/_helpers/testtier.h` (`TestTier::Long`) ([`core/tests/README.md`](../../core/tests/README.md#the-budget)) |
| `UNREAL_TIMING_SUITES` | set / unset (off) | Turns on the long timing suites (contention probe sweeps, the full 128K timing suite, ctprobe / snowtest machine sweeps). Seconds to minutes. | `core/tests/emulator/video/contentionprobe_test.cpp:247`, `ctprobe_test.cpp:839`, `snowtest_test.cpp:349` |
| `UNREAL_TAPE_SWEEP` | set / unset (off) | Creates the tape loading sweep cases (every tape on 48K and Pentagon). Normally run through `tools/verification/tape/tape-sweep.sh`. | `core/tests/emulator/io/tape/tapeloadingsweep_integration_test.cpp:68` |
| `MOONSOUND_FULL_SWEEP` | set / unset (fast subset) | Runs the full 11-patch MoonSound sweep with long windows instead of the fast subset. | `core/tests/emulator/sound/chips/soundchip_moonsound_test.cpp:1657` |
| `PAIR_LONG_RUN_FRAMES` | number (1000) | Length of the YM2203 pair long-run drift test. | `core/tests/emulator/sound/tsfm/ym2203pair_test.cpp:892` |
| `UNREAL_RZX_FULL` | exactly `1` (off) | Plays the whole RZX Archive recordings (minutes) instead of the first 300 frames. | `core/tests/emulator/rzx/rzxsession_test.cpp:824` |
| `UNREAL_RZX_CORPUS` | a folder of `.rzx` files (test skipped) | Plays every recording in the folder to the end (and the TTD seek check on them). | `core/tests/emulator/rzx/rzxsession_test.cpp:855`, `core/tests/debugger/ttd/timetravelcontroller_rzxplayback_test.cpp:294` ([`tools/verification/rzx/README.md`](../../tools/verification/rzx/README.md)) |
| `UNREAL_RZX_FILE`, `UNREAL_RZX_ORACLE`, `UNREAL_RZX_STOP` | `.rzx` path, `.z80` path, frame count (skipped; STOP 0 = whole) | Plays one recording up to a frame and compares the machine with a reference snapshot (finding the first frame where two emulators disagree). | `core/tests/emulator/rzx/rzxsession_test.cpp:960` |
| `UNREAL_BENCH_HISTORIES` | `all`, or device ids separated by commas (`cpu`, `zxbus.1.cpu,board.ports`); unset: all off | The device histories `BM_HostFrame_*` records into while it runs (rings of their default size), for the off / one on / all on cost of the histories (docs/emulator/design/debugger/device-history.md). The label names them. | `core/benchmarks/emulator/memory/hostbusoverlay_benchmark.cpp` |
| `UNREAL_BENCH_TIMELINE` | `1`; unset: off | Arms the GS debugger's twin timeline (a lease without a timeout) for `BM_HostFrame_*` and `BM_HostFrame_NeoGS_*`: the off / armed cost of the timeline (docs/inprogress/2026-09-27-gs-debugger/design.md §5.4). The label says ` + timeline armed`. | `core/benchmarks/emulator/memory/hostbusoverlay_benchmark.cpp` |
| `UNREAL_SPRINTER_HDD` | path to the raw `sp_hdd_sys.img` (tests skipped) | Sprinter hard-disk boot tests, Flex Navigator and ZX-mode tests with the MAME pack's system disk; the demo exactness tests (`SprinterFastPathsDemo_Test`) and the demo benchmarks (`BM_SprinterDemo_*`, skipped with an error without it). | `core/tests/emulator/machines/sprinter/sprinter_boot_test.cpp:962`, `sprinterzxsession.h`, `sprinteridlecycles_test.cpp`, `core/benchmarks/emulator/machines/sprinter_demo_benchmark.cpp` |
| `UNREAL_SPRINTER_HDD_MEDIA` | path (`sp_hdd_media.img` next to the system disk) | Data disk for drive D in the Flex Navigator test. | `sprinter_boot_test.cpp:1565` |
| `UNREAL_SPRINTER_HDD_VHD` | path to `sp_disk1.vhd` (skipped) | DSS 1.62 boot from a ZXMAK2 VHD image. | `sprinter_boot_test.cpp:984` |
| `UNREAL_SPRINTER_HDD_CHD` | path to `sp_hdd_sys.chd` (skipped) | DSS 1.71 boot straight from the MAME CHD image. | `sprinter_boot_test.cpp:1055` |
| `UNREAL_TTD_DIVERGENCE` | any value (unset) | Diagnosis in the Sprinter DSS session tests: the network kits record with a whole-session write journal, and before the replay checks the first checkpoint where a replay from the start leaves the recording is printed - the CPU, every device and memory region that differ, the first port-journal divergence, sync misses, the media read cursors and the first memory write of the frame before that differs. | `core/tests/emulator/machines/sprinter/sprinterzxsession.h` (`FirstDivergence`), `sprinternetworkkit_test.cpp` |
| `UNREAL_SPRINTER_ZX_BIOS` | path to a BIOS image (the repository's 3.06) | Another BIOS for the Sprinter ZX-mode session tests (exploration). | `core/tests/emulator/machines/sprinter/sprinterzxsession.h:156` |
| `UNREAL_SPRINTER_ZX_FULLSTART` | set / unset (fast start) | Runs the Sprinter's full firmware start in the ZX-mode tests. | `sprinterzxsession.h:173` |
| `UNREAL_SPRINTER_NGS_FLASH` | path to a NeoGS flash image (built-in) | Uses another NeoGS firmware in the ProPlay sound tests (comparison with MAME). | `core/tests/emulator/machines/sprinter/sprintergeneralsound_test.cpp:314` |
| `UNREAL_NEXT_TESTS` | a ZXSpectrumNextTests folder with `release/!Z80N.snx` and `release/!Z80Nc2.snx` (tests skipped) | Real-board acceptance of the Z80N CPU library: runs the two programs (checked on real boards) on a bare host and expects no `ERR` result. Sub-second. | `core/tests/3rdparty/unreal-next-z80/z80nrealboard_test.cpp` |
| `UNREAL_NEXT_TESTS` (also) | the same folder | `NextRealBoard_Test`: the real-board programs (`release/*.snx`) on the whole NEXT machine - NextReg defaults without error cells, NextReg #69 with its ports (border green), Z80N rows without ERR. Skipped without it. | `core/tests/emulator/machines/next/nextrealboard_test.cpp` |
| `UNREAL_CHDMAN` | path to MAME's `chdman` (skipped) | Checks that `chdman` accepts the CHD files we write. | `core/tests/emulator/io/storage/chd/chdwriter_test.cpp:228` ([`chd.md`](../file-formats/disk-images/chd.md)) |
| `UNREAL_EXEC_FUZZ_SEED` | a seed number (the fixed sets) | Replays one seed (functional suite, `UNREAL_FUNCTIONAL_TESTS=1`) of the execution arbiter fuzz and of its machine fuzz (also the TTD variant); a failure prints the value to use. | `core/tests/emulator/execution/executionarbiter_fuzz_test.cpp`, `executionarbiter_machinefuzz_test.cpp` ([design §8](../inprogress/2026-10-09-execution-arbiter/design.md)) |
| `UNREAL_EXEC_FUZZ_ITERATIONS` | a number (12 for the arbiter fuzz, 3 for the machine fuzz) | How many seeds the two fuzz tests run, from seed 1. 3000 arbiter seeds take about 3 minutes; a machine seed boots a Pentagon (about 80 ms, capped at 200). | same files |
| `UNREAL_TTD_SEEK_SCALING`, `UNREAL_TTD_SEEK_JOURNAL`, `UNREAL_TTD_SEEK_FOLDER`, `UNREAL_TTD_SEEK_COVERAGE`, `UNREAL_TTD_SEEK_LIMIT`, `UNREAL_TTD_SEEK_SAMPLES`, `UNREAL_TTD_SEEK_ROOT`, `UNREAL_TTD_SEEK_LOOP`, `UNREAL_TTD_SEEK_AB`, `UNREAL_TTD_SEEK_SIDES`, `UNREAL_TTD_SEEK_ROUNDS` | comma list of session lengths in frames (unset: the test skips); `1` / `0` (journal on, folder on, coverage off); frames kept in memory (15000); seeks per kind (40); folder root (a unique scratch path); `<kind>:<seconds>` (off); comma list of switches (none); `<name>=<switches>;...` (one recording with `UNREAL_TTD_SEEK_AB`); rounds of the sides (1) | `TTDSeekScaling_Test.Measure`, the long-session seek harness (P1.S10 follow-up): records a Pentagon playing a game with keys to each length, then reports pause + seek, seeks inside the memory window (`near/*`, `step/back`), over the whole session (`far/*`) and into evicted history only (`evicted/*`), frame-aligned and inside a frame, each with p50 / p95 / p99 and a split (read back from the disk tier, memory decode, the rest of the restore, the picture), the timeline, the memory, and an evicted segment file's bytes per stream. `UNREAL_TTD_SEEK_LOOP` repeats one kind (`near/frame`, ..., or `timeline`) at the last length for a profiler. `UNREAL_TTD_SEEK_AB` gives the other side of an A/B, one switch a mechanism: `nowindow` (an evicted segment is read from its file's start, no seek index used), `noindex` (segment files written without piece tables and seek index), `nobaselinereuse` (a baseline stores every piece anew), `stride=<n>` (the piece store's skip stride; 1: every version builds on the previous one), `coverage` (the coverage index on). `UNREAL_TTD_SEEK_SIDES` runs an A/B in one process (one build, one wait for the test slot): each side a name and its switches (`-`: none), measured `UNREAL_TTD_SEEK_ROUNDS` times one after another, the order reversed every other round, each recording's lines after its `# side=<name> round=<n> load=<host load>` line. | `core/tests/debugger/ttd/ttdseekscaling_test.cpp` |
| `UNREAL_TTD_WRITE_SEEK_FIXTURES` | set (unset) | `TTDSegmentWindow_Test.TheCommittedSegmentFilesReadBackInStretches` writes `testdata/ttd/v2/seek/` (a trunk and a branch segment file with piece tables and seek index) before it reads them: by hand after a format change, then `git add -f`. | `core/tests/debugger/ttd/engine/ttdsegmentwindow_test.cpp` |
| `UNREAL_TTD_REPLAY_SWEEP_KEEP`, `UNREAL_TTD_REPLAY_SWEEP_FROM` | a folder (unset: neither) | `TTDReplayCheckSweep_Test`: KEEP keeps each case's session file there (`replay-check-<case>.ttd`); FROM checks the files of that folder instead of recording, every case, so a recording made on one host or compiler is replayed on another (a missing file fails). | `core/tests/debugger/ttd/ttdreplaychecksweep_test.cpp` |
| `UNREAL_TTD_SOAK_MINUTES`, `UNREAL_TTD_SOAK_SEED` | minutes per model (unset: the tests skip); a seed (1) | `TTDSoak_Test`, the P1.S10 TSL soak in the process: TSL + `slideshow.spg` and a Pentagon control, a recording folder with a 64 MiB limit (the disk tier evicts), branch / switch / resume-at-the-trunk-end cycles, random seeks with the seek check on, revisits, dumps loaded into a fresh instance; prints every count, fails on any divergence or read-back failure. | `core/tests/debugger/ttd/ttdsoak_test.cpp` |
| `UNREAL_FDC_FUZZ_SEEDS`, `UNREAL_FDC_FUZZ_FIRST`, `UNREAL_FDC_FUZZ_TRACE` | last seed (200; 15 in a TSan build, where the single-threaded fuzz has no race to find), first seed (1), set / unset (off) | The WD1793 (Beta 128) and uPD765 (+3) port-traffic fuzzes (long tier, `UNREAL_LONG_TESTS=1`; the steps of `core/tests/fuzz/fdcfuzz.h`, which the libFuzzer targets `wd1793` / `upd765` take from their input): seeds FIRST..SEEDS, 20 000 steps each; replay one with FIRST = SEEDS = n and a `--gtest_filter` naming the fuzz. TRACE prints every step on stderr, so a sanitizer report follows the step that caused it (the uPD765 fuzz also prints per run the execution-phase bytes it moved), in the tests and the libFuzzer targets alike. Run them in an ASan build (`tools/sanitize/configure.sh asan`). | `core/tests/fuzz/fdcfuzz.cpp`, `core/tests/_helpers/fdcfuzzseeds.h` |
| `UNREAL_ASM_CRUNCH_FIXTURES` | a folder with `manifest.tsv`, `inputs/`, `expected/` (`testdata/compress` of unreal-asm) | Points the `CrunchFixtures` tests of `unreal-asm-tests` at another fixture set of the same layout, as `crunchcheck.py --fuzz` writes. | `core/src/3rdparty/unreal-asm/tests/compress_test.cpp` (`FixtureDir`) ([README](../../tools/verification/unreal-asm/README.md)) |
| `COEMU_OUT`, `COEMU_PROGRAM`, `COEMU_MACHINES`, `COEMU_MAX_FRAMES` | out folder, program base path, machine list (`48k`), frames (60000) | The co-emulation runner test; skipped without the first two. Set by `tools/verification/coemu/unreal-ng/run.sh`. | `core/tests/emulator/coemurunner_test.cpp:85` |
| `UNREAL_QT_TEST_PLATFORM` | a Qt platform plugin: `cocoa`, `xcb`, `windows` (unset: `offscreen`) | `unreal-qt-tests` runs every suite on that platform instead of `offscreen` (it becomes `QT_QPA_PLATFORM`): real fonts and metrics for the checks that depend on them (`InkCentre_Test`), and a GL 3.3 core context for `SmoothMotionGPU_Test` on macOS (`cocoa`; it skips without one). | `unreal-qt/tests/qt/qttestmain.cpp:12` (`unreal-qt-tests`) |

Set by the test programs themselves (not switches): `core-tests` pins `TZ=EST5EDT` for the whole process
(`core/tests/main.cpp:56`) so the real-time-clock pictures match on any machine; `unreal-qt-tests` sets
`QT_QPA_PLATFORM=offscreen` unless `UNREAL_QT_TEST_PLATFORM` names another (`unreal-qt/tests/qt/qttestmain.cpp:13`). `GTEST_TOTAL_SHARDS` (set by the sharded
run) relaxes a wall-clock budget in `core/tests/common/timehelper_test.cpp:48`.

## 4. Regenerating expected results (golden files) - rewrite or print

All off by default. "Rewrites" = writes tracked files; "prints" = prints values to paste into the source
and skips the comparison.

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `UNREAL_SNAPSHOT_GOLDEN_UPDATE` | set / unset | **Rewrites** `testdata/loaders/golden/commit-digests.txt` and `save-digests.txt`; the comparing tests skip. Run with `--gtest_filter='SnapshotGolden*Rewrite*'`. | `core/tests/loaders/snapshot/snapshotgolden_test.cpp:145`, `snapshotsavegolden_test.cpp:168` ([`testdata/loaders/golden/README.md`](../../testdata/loaders/golden/README.md)) |
| `UNREAL_SLOTS_FITTED_UPDATE` | set / unset | **Rewrites** each folder's block in `testdata/slots/fitted-devices.txt` (the test then skips). | `core/tests/emulator/slots/slotmanager_test.cpp:217` |
| `UNREAL_SLOTS_MATRIX_UPDATE` | set / unset | **Rewrites** the generated tables in the slot compatibility matrix document. | `core/tests/emulator/slots/slotmatrix_test.cpp:90` ([`compatibility-matrix.md`](../inprogress/2026-10-03-zx-bus-slots/compatibility-matrix.md)) |
| `UNREAL_ASM_UPDATE_GOLDEN` | set / unset | **Rewrites** the assembler's expected `dialects/thelink/*.asm` test data. | `core/src/3rdparty/unreal-asm/tests/dialects_test.cpp:296` (`unreal-asm-tests`) |
| `UNREAL_UPDATE_GOLDEN` | set / unset | **Rewrites** the golden text files of the label loader (`testdata/debugger/labels/*.golden.txt`) and of the Next report formats (`core/tests/automation/golden/next/*.txt`, helper `core/tests/_helpers/goldentext.h`); the comparing tests write instead of comparing. | `core/tests/debugger/labelmanager_test.cpp`, `core/tests/_helpers/goldentext.h` |
| `UNREAL_PRINT_NEXT_RECIPE` | set / unset | **Prints** the output the Next recipe quotes (`state next dma`, `video`, `ports`, `nextreg`, `journal`, `palette`, `pixel`) from a scripted story; nothing is rewritten. | `core/tests/automation/cli-next-format_test.cpp` (`CliNextReports_Test.RecipeStory`, `CliNextReports_Test.RecipeWhichLayerDrawsThisPixel`) |
| `UNREAL_CTPROBE_EXPORT` | set / unset | **Rewrites** `tools/verification/contention/ctprobe/ctprobe.tap/.trd/.sym` from the source. | `core/tests/emulator/video/ctprobe_test.cpp:800` |
| `UNREAL_CTPROBE_EXPORT_DIR` | a folder (the files above) | With `UNREAL_CTPROBE_EXPORT`: writes there instead, to try a change. | `ctprobe_test.cpp:809` |
| `UNREAL_FUSETEST_EXPORT` | set / unset | **Rewrites** `tools/verification/contention/fusetest/fusetest-coemu.*`. | `core/tests/emulator/video/fusetest_test.cpp:342` |
| `UNREAL_SNOWTEST_EXPORT` | set / unset | **Rewrites** `tools/verification/contention/snowtest/snowtest.*`. | `core/tests/emulator/video/snowtest_test.cpp:265` |
| `UNREAL_TURBOTEST_EXPORT` | set / unset | **Rewrites** `tools/verification/contention/turbotest/turbotest.*`. | `core/tests/emulator/memory/scorpion/turbotest_test.cpp:385` |
| `UNREAL_ZXTIME_EXPORT` | set / unset | **Rewrites** `testdata/machines/sprinter/zx-timing/zxtime.*`. | `core/tests/emulator/machines/sprinter/sprinterzxtiming_test.cpp:127` |
| `UNREALNG_RECORD_CORE_GOLDEN` | set / unset | **Prints** the CPU/RAM golden table of every model; no comparison. | `core/tests/emulator/cpu/core_golden_test.cpp:128` |
| `UNREALNG_RECORD_FRAME_GOLDEN` | set / unset | **Prints** the rendered-frame hashes of every classic model; no comparison. | `core/tests/emulator/video/screenzxframes_test.cpp:130` |
| `UNREALNG_RECORD_SPG_GOLDEN` | set / unset | **Prints** the depacked `.spg` block hashes; no comparison. | `core/tests/emulator/machines/tsconf/loaderspg_test.cpp:75` |
| `UNREALNG_RECORD_TSCONF_EQUIV` | set / unset | **Prints** the TS-Conf renderer hash; no comparison. | `core/tests/emulator/machines/tsconf/screentsconf_test.cpp:434` |
| `UNREAL_CONTENTION_GOLDEN_PRINT` | set / unset | **Prints** the per-model timing fingerprint table; no comparison. | `core/tests/emulator/video/contentionregression_test.cpp:283` |
| `GS_GOLDEN_PRINT` | set / unset | **Prints** the General Sound digests; no comparison. | `core/tests/emulator/sound/chips/soundchip_gs_golden_test.cpp:222` |
| `UNREALNG_SZX_EXPORT_DIR` | a folder (skipped / not copied) | Saves our `.szx` / `.z80` files there for the libspectrum interoperability check. | `core/tests/loaders/snapshot/szx/loaderszx_test.cpp:304`, `loader_z80_test.cpp:938` ([`tools/verification/szx/README.md`](../../tools/verification/szx/README.md)) |

## 5. Diagnostics and probes inside tests

These only add output (pictures, dumps, traces) or drive manual probes; results are not affected.

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `UNREALNG_DUMP_TSCONF_FRAMES` | set / unset | Saves TS-Conf frames as raw RGBA to the test scratch folder. | `core/tests/emulator/machines/tsconf/tsconf_boot_test.cpp:110`, `loaderspg_test.cpp:265` |
| `UNREAL_FUSETEST_PRINT` | set / unset | Prints the whole fusetest report screen. | `core/tests/emulator/video/fusetest_test.cpp:255` |
| `UNREAL_HALT2INT_PRINT` | set / unset | Prints the HALT2INT result screen. | `core/tests/emulator/video/contentionprobe_test.cpp:558` |
| `TURBOTEST_SCREEN` | set / unset | Prints the turbo test's screen. | `core/tests/emulator/memory/scorpion/turbotest_test.cpp:312` |
| `SNOWTEST_DUMP` | file path | Writes a raw RGBA frame of the snow test there. | `core/tests/emulator/video/snowtest_test.cpp:171` |
| `ZXPOLY_DUMP_PNG` | set / unset | Saves ZX-Poly composed pictures as PNG to scratch. | `core/tests/emulator/zxpoly/zxpolygroup_test.cpp:80` |
| `ZXPOLY_PORT_CHECK` | set / unset | Turns on the ZX-Poly port-read consistency check. | `zxpolygroup_test.cpp:187` |
| `ZXPOLY_M1_TRACE` | set / unset | Turns on the ZX-Poly instruction trace. | `zxpolygroup_test.cpp:270` |
| `UNREAL_MOUSE_DUMP_DIR` | a folder | Saves Sprinter mouse-test pictures as PNG there. | `core/tests/emulator/machines/sprinter/sprinter_boot_test.cpp:1390` |
| `UNREAL_SPRINTER_ZX_SHOTS` | a folder (scratch) | Keeps Sprinter ZX-mode screenshots and video RAM dumps there. | `sprinterzxsession.h:286`, `sprinterzxtiming_test.cpp:343` |
| `UNREAL_SPRINTER_PROPLAY_WAV` | a folder | Saves the ProPlay General Sound capture as WAV there. | `sprintergeneralsound_test.cpp:396` |
| `UNREAL_SPRINTER_NET_TRACE` | set / unset | Prints screens and network exchanges of the Sprinter network kit tests. | `sprinternetworkkit_test.cpp:71` |
| `SPRINTER_BIOS_PROBE_DIR` | folder of BIOS images (skipped) | Manual probe: boots every BIOS image in the folder (minutes each). | `sprinterbiosversions_test.cpp:275` |
| `SPRINTER_BIOS_PROBE_FRAMES` | number (3000) | Frames per image for the probe above. | `sprinterbiosversions_test.cpp:286` |
| `SPRINTER_BIOS_PROBE_OUT` | a folder (scratch) | Keeps the probe's screenshots there. | `sprinterbiosversions_test.cpp:264` |
| `TSFM_DIAG_WAV`, `TSFM_DIAG_FRAMES` | WAV path (skipped), frames (750) | Renders a TurboSound FM tune to a WAV file. | `core/tests/emulator/sound/tsfm/tsfm_render_diag_test.cpp:47` |
| `PROFI3_PROBE_ROM`, `PROFI3_PROBE_KEYS` | ROM path, key list | Disabled Profi v3 probes: another BIOS ROM, keys to tap in the menu. | `core/tests/emulator/profi3_boot_test.cpp:255` |
| `PROFI_PROBE_DISK`, `PROFI_PROBE_KEYS` | disk path, key list | Disabled Profi v5 probes: boot with a disk; keys to tap in the BIOS menu. | `core/tests/emulator/profi_boot_test.cpp:244`, `:419` |
| `FT812_CHART_PNG`, `FT812_CHART_SCALED_PNG` | PNG path | Saves the FT812 line-budget chart pictures. | `unreal-qt/tests/qt/ft812linebudgetview_test.cpp:111` (`unreal-qt-tests`) |
| `UNREAL_CONTROLLERS_UI_PNG` | a folder (scratch) | Saves the controllers dialog pieces' grabs (patch cords, test panel, toast, hotspot editor, a user photo picture) as PNG there. | `unreal-qt/tests/qt/controllersui_test.cpp:39` (`unreal-qt-tests`) |
| `UNREAL_VIDEOSYNC_UI_PNG` | an existing folder (scratch) | Saves the Tools > Video Synchronization window's grabs, quiet and busy (`videosync-quiet.png`, `videosync-busy.png`), as PNG there, to look at the fixed cells. | `unreal-qt/tests/qt/videosyncwindow_test.cpp:79` (`unreal-qt-tests`) |
| `UNREAL_TIMELINE_PNG_DIR` | a folder (scratch; created) | Saves the debugger's twin timeline strip as PNG there: paused, zoomed out, after a step, at a card stop, running, light and dark (`timeline-*.png`), for the gui-card-debugger C03 review. | `unreal-qt/tests/qt/twintimelineview_test.cpp` (`unreal-qt-tests`) |

**Profi program runner** (`ProfiBoot_Test.DISABLED_RunProgram`, `core/tests/emulator/profi_boot_test.cpp:440`;
run with `--gtest_also_run_disabled_tests`). Runs a program on a Profi as a user would:

| Variable | Values (default) | What it does |
|---|---|---|
| `PROFI_PROGRAM` | `.tap`/`.tzx`/`.trd`/`.udi`/`.fdi`/`.td0` path, or `none` (skipped) | The program to load; `none` = only the BIOS. |
| `PROFI_MODEL` | `PROFI`, `PROFI3`, or another model (`PROFI`) | The machine. |
| `PROFI_ROM` | ROM path | Another system ROM. |
| `PROFI_HDD` | image path | Hard disk on `ide0.master` (the image is written to: pass a copy). |
| `PROFI_TURBO`, `PROFI_CPM` | `1` | Press the TURBO / CP/M front-panel switch. |
| `PROFI_CONTENTION` | `0` | Turns memory wait states off. |
| `PROFI_BOOT_FRAMES` | number (600) | Frames to wait in the BIOS menu. |
| `PROFI_BOOT_KEYS`, `PROFI_REF_KEYS` | key list (Enter; the reference machine's menu) | Menu keys for a boot disk / for a reference machine. |
| `PROFI_KEYS`, `PROFI_KEYS_AT`, `PROFI_KEYS_EVERY` | key list, frame (0 = at once), frames (0 = once) | Keys to tap after the load, when, and how often. |
| `PROFI_FRAMES` | number (1500) | Frames to run after the load starts. |
| `PROFI_SHOTS`, `PROFI_NAME` | comma list of frames, name (`program`) | Screenshots `scratch/profi/<name>-<frame>.png`. |
| `PROFI_PORTTRACE` | file path | Writes every IN / OUT there. |
| `PROFI_FDCTRACE` | set | Prints floppy controller register changes. |
| `PROFI_BDOSLOG`, `PROFI_BDOSLOG_ENTRY`, `PROFI_BDOSLOG_MATCH` | file path, number (1), hex bytes | Logs CP/M BDOS calls of a `.COM` program. |
| `PROFI_UNTIL_PC`, `PROFI_UNTIL_HIT` | hex address, number (1) | Keeps stepping until PC reaches the address (the N-th time). |
| `PROFI_TRACE` | number of steps | Instruction trace after the frames. |
| `PROFI_WATCH`, `PROFI_WATCH_RECT`, `PROFI_WATCH_PAGES` | set, `col,row,w,h`, hex pages (`6,3A`) | Steps until a hi-res screen area changes, printing PC and registers. |
| `PROFI_DUMP`, `PROFI_DUMP_PAGES`, `PROFI_DUMP_RAM`, `PROFI_DUMP_MEM` | set, file prefix, file, file | Dumps registers / screen pages / all RAM / the 64K view at the end. |
| `UNREAL_NEXT_FIRMWARE` | folder path (`testdata/machines/zxnext/card`) | The SD card folder of the ZX Spectrum Next firmware tests (TBBLUE.FW, `machines/next`, `nextzxos`, ...): another distribution's tree instead of the one in the repository. | `core/tests/emulator/machines/next/nextfirmware_test.cpp` |
| `UNREAL_NEXT_HUNT` | frames (unset: tests skip) | Runs the personality-ROM bring-up hunts (`NextFirmware_Test.PersonalityRomStallHunt` / `PersonalityRomRestartHunt`): frames to run after the firmware's soft reset; they print the registers and ports the ROM uses to stderr. | `core/tests/emulator/machines/next/nextfirmware_test.cpp` |
| `UNREAL_NEXT_DUMP` | folder path | With the stall hunt: writes the ULA screen, the Layer 2 banks and RAM page 7 as raw files there (scratch conversion to PNG). | `core/tests/emulator/machines/next/nextfirmware_test.cpp` |
| `UNREAL_NEXT_SPACE` | frames after the soft reset | With the stall hunt: holds SPACE for 8 frames from there (the NextZXOS welcome screen's "start"). | `core/tests/emulator/machines/next/nextfirmware_test.cpp` |
| `UNREAL_NEX` | path to a `.nex` | `LoaderNexRun_Test`: runs the file on the NEXT machine (`UNREAL_NEX_FRAMES`, default 200; `UNREAL_NEX_OUT` = folder for `frame.rgba`). | `core/tests/loaders/nex/loadernex_test.cpp` |
| `UNREAL_NEX_NR` | `6B=00,15=1C` | `LoaderNexRun_Test`: NextREG writes (hex) before the frame is taken, to look at one layer. | `core/tests/loaders/nex/loadernex_test.cpp` |
| `UNREAL_NEX_SPRITES` | any | `LoaderNexRun_Test`: prints sprite 0-3 attributes, pattern RAM use, the DMA state, the PC and the stack at the end. | `core/tests/loaders/nex/loadernex_test.cpp` |
| `UNREAL_NEXB` | path to a `.nex` | `NexBrowserRun_Test` (tests skip without it and `UNREAL_NEXB_CARD`): the real chain - boot ROM, TBBLUE.FW, NextZXOS, the Browser (keyboard), the run steps of the file's extension - so NEXLOAD loads the file; the file is copied into the card as `zz.nex`. The navigation's keys and frames come from `testdata/machines/zxnext/browser-navigation.json`. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_CARD` | folder path (a writable copy of `testdata/machines/zxnext/card`) | The SD card folder `NexBrowserRun_Test` boots from; the NEX is copied into it (not with `UNREAL_NEXB_INPLACE`). | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_NAME` | `cube`, `demos/cube` | Name (and folders) of the copy of the file in the card, without the extension (default `zz`). | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_SEARCH` | `CUB`, `D/N/CUBE` | What is typed into the Browser's search (`H`) instead of the shortest unique prefix found in the card's listing: one text per folder level, separated by `/` (letters as plain letter keys, a space is the SPACE key). Unset: each level is found by the rule of `testdata/machines/zxnext/browser-navigation.json`. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_INPLACE` | any | The card already holds the file (a card with the whole collection): nothing is copied into it. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_DIRECT` | any | Load the file with the direct loader after the OS has booted, instead of the Browser path. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_FRAMES` | frames (500) | Frames to run after the file was started. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_OUT` | folder path | Writes `frame.rgba` (width, height, RGBA), `pre.rgba` (the Browser as ENTER runs the file) and `ram.bin` (the 64K the Z80 sees) there. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_JITTER` | frames | Waits that many frames before the last ENTER (the file starts at another instant of the frame). | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_AFTER` | `300:R,20:ENTER` | After the start: wait that many frames, then tap the key (a letter, ENTER or SPACE); a list. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_NRLOG` | `1` or a hex list (`12,50`) | Logs the NextREG writes after the start: every one (the first 400, the last 200 with `UNREAL_NEXB_NRTAIL`) or only the registers listed; always prints the count per register. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_NRTAIL` | any | With `UNREAL_NEXB_NRLOG=1`: the last 200 writes. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_PORTS` | any | Prints the ports no part of the machine answered (count, last value). | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_BANKS` | any | Prints how many bytes of each of the 32 RAM banks are non-zero at the end. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_SAMPLE` | frames | Prints Layer 2 bank use, the lit pixels and the PC every that many frames. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXB_TRACE` | frames | Prints the PC, SP, speed and the MMU slots every that many frames. | `core/tests/loaders/nex/nexbrowser_test.cpp` |
| `UNREAL_NEXT_COSIM` | folder path (unset: test skips) | `NextCosim_Test`: writes the boot trace in the co-simulation format (`tools/machines/next/cosim/trace-format.md`) to that folder; with `UNREAL_NEXT_FIRMWARE` the card. | `core/tests/emulator/machines/next/nextcosim_test.cpp` |
| `UNREAL_NEXT_COSIM_FRAMES` | frames (1500) | Length of the co-simulation run. | `core/tests/emulator/machines/next/nextcosim_test.cpp` |
| `UNREAL_PLUSD_SYSTEM_TAPE` | path to the Plus D System Tape v2a `.tzx` (unset: tests skip) | `PlusDSystemDisk_Test.ConfigWritesTheSystemDisk` runs `CONFIG` from the tape on a `48K-PLUSD` and writes the system disk ([`data/boot/plusd/README.md`](../../data/boot/plusd/README.md)). | `core/tests/emulator/slots/cards/plusd/plusdsystemdisk_test.cpp` |
| `UNREAL_PLUSD_SYSTEM_OUT` | file path (the test scratch folder) | With `UNREAL_PLUSD_SYSTEM_TAPE`: where the written system disk goes. | `core/tests/emulator/slots/cards/plusd/plusdsystemdisk_test.cpp` |
| `UNREAL_DISCIPLE_SYSTEM_TAPE` | path to the GDOS 3d system tape `.tzx` (unset: test skips) | `DiscipleSystemDisk_Test.ConfigWritesTheSystemDisk` runs `CONFIG` from the tape on a `48K-DISCIPLE` and writes the system disk ([`data/boot/disciple/README.md`](../../data/boot/disciple/README.md)). | `core/tests/emulator/slots/cards/plusd/disciplesystemdisk_test.cpp` |
| `UNREAL_DISCIPLE_SYSTEM_OUT` | file path (the test scratch folder) | With `UNREAL_DISCIPLE_SYSTEM_TAPE`: where the written system disk goes. | `core/tests/emulator/slots/cards/plusd/disciplesystemdisk_test.cpp` |
| `UNREAL_PLUSD_ONE` | path to an `.mgt` (unset: test skips) | `PlusDAutostart_Image.One`: the autostart of one image, for a closer look. | `core/tests/emulator/slots/cards/plusd/plusdautostart_test.cpp` |
| `UNREAL_PLUSD_MODEL` | `48K` / `128K` (`48K`) | With `UNREAL_PLUSD_ONE`: the machine (the card in `edge.1`). | `core/tests/emulator/slots/cards/plusd/plusdautostart_test.cpp` |
| `UNREAL_PLUSD_BASIC` | `48` / `128` (the machine's own) | With `UNREAL_PLUSD_ONE`: the BASIC of the autostart's reset. | `core/tests/emulator/slots/cards/plusd/plusdautostart_test.cpp` |

## 6. Benchmarks and verification tools

**TTD benchmark matrix** (`core-benchmarks`, `core/benchmarks/debugger/ttd/ttd_matrix_benchmark.cpp`; full
description in [`tools/verification/ttd-bench/README.md`](../../tools/verification/ttd-bench/README.md)):

| Variable | Values (default) | What it does |
|---|---|---|
| `UNREAL_TTD_BENCH_SET` | `ci`, `turbo`, `full` (`ci`) | Which set of configurations to measure. |
| `UNREAL_TTD_BENCH_ENGINE` | `controller`, `all`, or a comma list (`controller`, the only one since v1 was deleted) | Which recorders to measure. |
| `UNREAL_TTD_BENCH_PERIPHERALS` | `none` or a list like `ay+gs512+moon` (the matrix's own) | Peripheral overlay for every configuration. |
| `UNREAL_TTD_BENCH_FRAMES` | number (each workload's own) | Recorded frames. |
| `UNREAL_TTD_BENCH_SEEKS` | number (40 for `ci`, else 200) | Random seek positions. |
| `UNREAL_TTD_BENCH_OVERHEAD` | `0` = skip (on) | The recording-overhead measurement (four extra runs per case). |
| `UNREAL_TTD_BENCH_DIRTY` | `1` = on (off) | Adds the dirty-page sweep. |
| `UNREAL_TTD_BENCH_KEEP_SESSIONS` | a folder (deleted) | Keeps each case's saved `.ttd` session. |
| `UNREAL_TTD_BENCH_JOURNAL_MB` | number of MB (0) | Journal size limit for the run. |
| `UNREAL_TTD_E7_DIR` | a folder (off) | Registers experiment E7 benchmarks for the sessions in it. |
| `UNREAL_TTD_BENCH_SLOW_FRAMES` | number (0) | Prints the N slowest captures to stderr (`core/src/debugger/ttd/bench/ttdbench.cpp:262`). |
| `UNREAL_TTD_BENCH_DEVICE_BYTES` | set | Prints each device's stored bytes to stderr (`ttdbench.cpp:727`). |
| `UNREAL_TTD_ENGINE_SNAPSHOT_INTERVAL` | number (engine default) | Full reference table every N checkpoints, to compare settings (`ttdbench.cpp:673`). |

The last three are in the shared bench code, so they also act in `core-tests`' `ttdbench_test`.

**MCP live verification** (`tools/verification/mcp`):

| Variable | Values (default) | What it does |
|---|---|---|
| `UNREAL_COMPANION_VERIFY_TOKEN` | a token (`unc_verification-companion-0001`) | The companion `mcplib.launch` provisions (`UNREAL_COMPANION_TOKENS=verify:<token>:all`, unless that is set) and `test_companion.py` acts with (`tools/verification/mcp/mcplib.py:37`). |

**Scripts and tools:**

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `UNREAL_API_URL` | URL (`http://localhost:8090`) | Emulator the WebAPI pytest suite talks to. | `tools/verification/webapi/src/conftest.py:13` ([README](../../tools/verification/webapi/README.md)) |
| `UNREAL_WEBAPI_URL` | URL (`http://127.0.0.1:8090`) | Emulator the Wireshark capture plugin talks to. | `tools/wireshark/unreal-ng-extcap.py:26` ([README](../../tools/wireshark/README.md)) |
| `UNREAL_ASM_EMULATOR_URL` | URL (default `http://localhost:<--port>`, port 8090) | Emulator the assembler scripts talk to (another host); `--port` is enough on this one. | `tools/verification/unreal-asm/lib/emulator.py` |
| `UNREAL_ASM_ZXASM`, `UNREAL_ASM_SJASMPLUS`, `UNREAL_ASM_PASMO`, `UNREAL_ASM_Z80ASM` | binary paths (names on `PATH`; in `unreal-asm-tests` the tests skip) | External assemblers for the cross-checks, in `tools/verification/unreal-asm/*/*.py` and in `unreal-asm-tests`. | `tools/verification/unreal-asm/checks/crosscheck.py:115`, `core/src/3rdparty/unreal-asm/tests/*_test.cpp` ([README](../../core/src/3rdparty/unreal-asm/README.md)) |
| `UNREAL_ASM_RASM` | path to a rasm 3.3.x binary (`--rasm`; in `unreal-asm-tests` the tests skip) | The rasm run as the oracle: `crunchcheck.py` (the crunchers' fixtures, fuzz), `dialectcheck.py rasm`, `rasmcheck.py` and `RasmBackend_Test` (the rasm backend's output assembled by rasm). | `tools/verification/unreal-asm/checks/crunchcheck.py:241`, `core/src/3rdparty/unreal-asm/tests/rasmbackend_test.cpp` ([README](../../tools/verification/unreal-asm/README.md)) |
| `UNREAL_BUILD` | build folder (`cmake-build-agent-release`) | Build with `core-tests` for the co-emulation runner. | `tools/verification/coemu/unreal-ng/run.sh:8` |
| `PROGRAM`, `OUT`, `MAX_FRAMES` | program base path (the contention probe), out folder, frames (60000) | Co-emulation harness: what to run, where results go, when to give up. | `tools/verification/coemu/common/common.sh:23` |
| `FUSE_BIN`/`FUSE_DIR`, `MAME_BIN`/`MAME_ROMPATH`, `ZESARUX_BIN`/`ZESARUX_PORT`, `XPECCY_DIR`, `XPECCY_UPSTREAM_DIR`/`XPECCY_ROMS`, `ZXMAK2_DIR`/`ZXMAK2_BIN`, `KOZYNAX_DIR`/`KOZYNAX_BIN`, `SPEC_CHUM_DIR`/`SPEC_CHUM_BIN`, `SKOOLKIT_PYTHON`, `M8XXX_DIR`/`M8XXX_ROMS`, `CHROME_BIN`, `*_BUILD` | paths | Where each co-emulation runner finds the other emulator and builds its harness. | `tools/verification/coemu/*/run.sh` ([coemu README](../../tools/verification/coemu/README.md)) |
| `SPC_*` (`SPC_MODE`, `SPC_OUT`, `SPC_END`, `SPC_ROM`, `SPC_BIOS`, `SPC_FLOP1/2`, `SPC_HARD1/2`, `SPC_WAV`, ...), `ZXK_*`, `MAME_BIN`, `MAME_ROMPATH` | various | Sprinter capture scripts for MAME (reference recordings). | `tools/machines/sprinter/mame-capture/*.sh`, `*.lua` ([README](../../tools/machines/sprinter/mame-capture/README.md)) |
| `NEXT_COSIM_BUILD`, `NEXT_COSIM_CARDS`, `NEXT_COSIM_IMG`, `NEXT_COSIM_CLONES` | paths (required, no default) | Next co-simulation scripts: built reference emulators, card folders, an SD image (default `$NEXT_COSIM_CARDS/full.img`), source clones. | `tools/machines/next/cosim/*.sh` ([cosim README](../../tools/machines/next/cosim/README.md)) |
| `MM_SKOOL`, `JSW_SKOOL` | paths to skoolkid `mm.skool` / `jsw.skool` (unset: those tests skip) | Analysis score tests against skoolkid's Manic Miner / Jet Set Willy disassemblies. | `tools/verification/analysis/test_score_draft.py` |
| `TSCONF_RTL_DIR`, `TSU_CYCLES`, `CPU_SIM_PIN_DELAY` | RTL source path; set; number | TS-Conf hardware-description simulator: source folder, sprite cycle print, CPU pin delay. | `tools/machines/tsconf/rtl-sim/build.sh:14`, `harness.cpp:599`, `cpuharness.cpp:933` ([README](../../tools/machines/tsconf/rtl-sim/README.md)) |
| `MCP_URL` | URL (`http://localhost:8092/mcp`) | MCP endpoint for the curl example. | `docs/features/mcp/examples/curl-session.sh:14` |

**Smooth-motion measuring tools** ([`tools/verification/smoothmotion`](../../tools/verification/smoothmotion/README.md),
[POC 047](../../tools/poc/047-smoothing-filters/README.md)):

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `FILTERS_ONLY` | comma list of filter names (all) | The filters harness renders only these, in this order, into one grid video (no single videos). | `tools/verification/smoothmotion/filters.cpp` |
| `FILTERS_GRID` | a name (`grid`, or `grid-<filters>` with `FILTERS_ONLY`) | The grid video's file name. | `tools/verification/smoothmotion/filters.cpp` |
| `FILTERS_RAW` | set / unset | Also writes every filter's refreshes as raw RGBA (`<filter>.rgba`), the input of `smoothness.py` and `truthscore`. | `tools/verification/smoothmotion/filters.cpp` |
| `MRF_DUMP`, `SHARE_DUMP`, `SHARE_ALL`, `TRUST_DUMP` | a frame number (`SHARE_ALL`: -1 = every frame) | Debug prints of POC 047's `mrf*` experiments for that frame (block labels, regions, ink shares) to stderr. | `tools/verification/smoothmotion/filters.cpp` |
| `CXX`, `CXXFLAGS` | compiler (`clang++`), flags (`-O2`) | The compiler and flags `compile-tool.sh` builds a measuring tool with. | `tools/verification/smoothmotion/compile-tool.sh` |
| `TRUTH_DIR`, `TRUTH_TAG` | a folder (`scratch/smoothmotion-truth`), a name (none) | `truth/truth.sh`: the work folder (the truth is made once per scene and kept), and a tag that keeps one run's renders and scores apart. | `tools/verification/smoothmotion/truth/truth.sh` |
| `TRUTH_ELEMENTS`, `TRUTH_REF` | set; `<render.rgba[@hz[@start]]>` | `truthscore`: the pursuit per element; the pursuit reference taken from that render (the 60 Hz truth) instead of the truth. | `tools/verification/smoothmotion/truth/truthscore.cpp` |
| `SUITE_SCORE_ONLY` | set / unset | `suite.py` scores the outputs a previous run left, without rendering. | `tools/poc/047-smoothing-filters/suite.py` |
| `FRAMES`, `SHORT` | a folder (`scratch/2026-10-26-poc-046/frames`), filter list (`off,blend-narrow,interpolate,interp-rows`) | POC 047 `run.sh`: the captures to render, and the shortlist grid's filters. | `tools/poc/047-smoothing-filters/run.sh` |

**Stream Deck companion** (`unreal-streamdeck`, `sdctl`, `unreal-streamdeck-studio`; built with `-DUNREAL_STREAMDECK=ON`,
[design](../inprogress/2026-10-19-streamdeck-integration/README.md)):

| Variable | Values (default) | What it does |
|---|---|---|
| `SDCTL_NO_MIRROR` | any value (unset) | A real deck alone: no mirror to a running Stream Deck Studio, as `--no-mirror` (`companions/streamdeck/cli/cli.cpp:49`). |
| `UNREAL_STREAMDECK_BIN` | path (unset: beside the studio, its bundle or the suite's bundle, then `PATH`; for unreal-qt the `binary` setting, then beside unreal-qt) | The `unreal-streamdeck` executable Stream Deck Studio starts when no daemon answers at launch, or for the editor's Run (`companions/streamdeck/studio/daemoncontrol.cpp`, `DaemonControl::Path`), and the one unreal-qt's supervisor starts (it wins over the `binary` setting: `core/src/emulator/companions/streamdecksupervisor.cpp`, `Supervisor::BinaryPath`; [daemon.md §7](../inprogress/2026-10-19-streamdeck-integration/daemon.md#7-supervision-by-unreal-qt)). |
| `UNREAL_STREAMDECK_SUPERVISOR` | `off` (unset: the setting) | unreal-qt starts no Stream Deck daemon in this run whatever Tools > Stream Deck... says (the setting is kept; a windowless session starts none either, see `UNREAL_WINDOWLESS_DEVICES`); `streamdeck status` says `off`. `tools/verification/mcp/mcplib.py` sets it for the instances it launches (`unreal-qt/src/controllers/streamdeckpage.cpp`, `StreamDeckSupervision`). |
| `UNREAL_STREAMDECK_USB` | `off` (unset: USB decks are opened) | `unreal-streamdeck run` opens no USB deck: own (software) decks only, so a test rig runs beside the user's daemon and physical deck (`companions/streamdeck/daemon/runcommand.cpp`, `UsbOff`; [daemon.md](../companions/streamdeck/daemon.md#the-idle-scenario)). |
| `UNREAL_STREAMDECK_LOCK` | a file path (unset: `unreal-streamdeck.lock` in `$XDG_RUNTIME_DIR`, else `$TMPDIR`, else `/tmp/unreal-streamdeck-<uid>.lock`; `%LOCALAPPDATA%\unreal-streamdeck\` on Windows) | The daemon's single-instance lock: one `unreal-streamdeck run` per lock file; a second start hands its `--parent` to the holder and exits 0. A test or a second daemon on other ports names its own (`--lock FILE` wins; `--no-lock` takes none) (`companions/streamdeck/lib/src/daemonlife.cpp`, `DefaultLockPath`; [daemon.md](../companions/streamdeck/daemon.md#one-daemon-and-its-starters)). |
| `UNREAL_STREAMDECK_DATA` | a folder holding `streamdeck/` (unset: the app bundle's `Contents/Resources`, beside the executable, `../share/unreal-ng`, then the source tree's `data/`) | The companion's data directory, `$data` in scenario paths: the idle screen's theme (`streamdeck/themes/unrealng`) and every `$data/...` / `$icons/...` picture. Taken when it has a `streamdeck/` folder, else the usual lookup ([daemon.md](../companions/streamdeck/daemon.md#data-directory); `companions/streamdeck/lib/src/datadir.cpp`, `data::Root`). |

## 7. Packaging, release and CI

| Variable | Values (default) | What it does | Read by |
|---|---|---|---|
| `UNREAL_PACKAGE_VERSION` | `YYYYMMDD.HHMMSS` (required) | Version of the Linux AppImage (and the `VERSION` file of the Steam Deck bundle, `install/steamdeck/package.sh`); the release workflow sets it and also passes it to CMake. | `tools/package-appimage.sh:31`, `.github/workflows/release.yml:118` ([README](../../README.md)) |
| `UNREAL_DEPLOY_BUILD_HOST` | an SSH target (none) | The x86_64 Linux host that builds the Steam Deck bundle; `--host` overrides it. | `tools/deploy/steamdeck/remote-build.sh` ([README](../../tools/deploy/steamdeck/README.md)) |
| `UNREAL_DEPLOY_BUILD_DIR` | a folder on that host, relative to its home or absolute (none) | Your own checkout there (clone or worktree with submodules) that the bundle is built in; `--dir` overrides it. | `tools/deploy/steamdeck/remote-build.sh` |
| `UNREAL_DEPLOY_DECK` | an SSH target (none) | The Steam Deck to install on; `--deck` / the second argument overrides it. | `tools/deploy/steamdeck/remote-build.sh`, `deploy.sh` |
| `UNREAL_DEPLOY_SSH` | an ssh command (`ssh`) | The ssh the deploy tools run, and rsync's transport: `ssh -i <key>` when `~/.ssh/config` does not have the key. | `tools/deploy/steamdeck/remote-build.sh`, `deploy.sh` |
| `CI_MIN_INTERVAL_MINUTES` | minutes (60; 0 = off) | GitHub repository variable: pushes to master build at most once per interval. | `.github/workflows/cmake-ci.yml:44` |
| `BUILD_TYPE`, `QT_VERSION`, `MACOS_DEPLOYMENT_TARGET`, `OPENSSL_VERSION`, `OPENSSL_SHA256`, `PACKAGE_SYMBOLS` | Release, 6.9.3, 12.0, ... | Workflow-level settings of the CI and release builds (edited in the workflow, not set by hand). | `.github/workflows/cmake-ci.yml:26`, `release.yml:77` |
| `REGISTRY`, `IMAGE_NAME` | `ghcr.io`, the repository | Where the Docker build image is pushed. | `.github/workflows/docker-build.yml:10` |

The CI Docker image (`docker/Dockerfile.universal:105`) sets `CC`, `CXX`, `QT_ROOT_DIR`, `QT_INSTALL_PATH`,
`Qt6_DIR`, `CMAKE_PREFIX_PATH` and `APPIMAGE_EXTRACT_AND_RUN` for the builds inside it.

Not listed as switches: operating-system variables read only to find folders or programs (`HOME`,
`USERPROFILE`, `HOMEDRIVE`/`HOMEPATH`, `TMPDIR`, `XDG_CACHE_HOME`, `PATH`, `SystemRoot`), and the throwaway
experiments under `tools/poc/` and `docs/inprogress/*/tools/`.
