# Lua Bindings - Lightweight Scripting

## Overview

The Lua bindings provide a lightweight, fast scripting interface to the emulator. Perfect for macros, event handlers, quick automation, and embedded logic.

**Status**: ✅ Implemented
**Implementation**: `core/automation/lua/`
**Binding Library**: sol2 (C++/Lua bridge)
**Lua Version**: 5.4

**Note**: See [command-interface.md](./command-interface.md) for the complete command reference that these Lua bindings implement.  

## Architecture

```
┌──────────────────────────────┐
│   Lua Scripts                │
│   (macro.lua, event.lua)     │
└───────────┬──────────────────┘
            │ Lua C API
            ▼
┌──────────────────────────────┐
│   sol2 Bindings              │
│   • Emulator userdata        │
│   • Memory userdata          │
│   • Z80 userdata             │
└───────────┬──────────────────┘
            │ Direct calls
            ▼
┌──────────────────────────────┐
│   C++ Emulator Core          │
└──────────────────────────────┘
```

## Key Advantages

1. **Lightweight**: Minimal memory footprint (~200KB)
2. **Fast Execution**: JIT compilation possible with LuaJIT
3. **Easy to Learn**: Simple, clean syntax
4. **Sandboxed**: Safe execution environment
5. **Hot Reload**: Reload scripts without restarting emulator
6. **Embeddable**: Scripts can be embedded in save states

## Basic Usage

### Hello World
```lua
-- hello.lua
print("Hello from Lua!")

-- Access emulator
local emu = get_emulator()
print("Emulator ID: " .. emu:get_id())

-- Read registers
local cpu = emu:get_cpu()
print(string.format("PC = 0x%04X", cpu:get_pc()))
```

### Machine Identity and Lifecycle
`machines([all], [id])` returns the machines grouped family -> machine -> RAM size as a table, the same tree as WebAPI
`GET /api/v1/emulator/machines` (with `id`, `current` places that instance's machine).

The Lua bindings operate on the existing emulator instance (`get_emulator()`); they do not expose model-selecting instance creation or model switching. For lifecycle operations with strict model validation (`creatable` flags, reason-carrying failures) use the WebAPI (`POST /api/v1/emulator/create`, `GET /api/v1/emulator/models`) or the CLI (`create`/`start <model>`). Machine identity of the current instance is observable through state endpoints (e.g. TTD status reports `model_id`/`model_ram_pages`).

**Preset machine** (a ready machine for a reproducible run in one call, `MachinePreset`;
[command-interface.md, Preset machine](command-interface.md#preset-machine)):
```lua
local preset, why = machine_preset{model = "48K", cards = {"edge.1=kempston"}, features = {kempstonmouse = false}}
if not preset then error(why) end        -- a refusal names the valid values; no instance is left behind
print(preset.text)                       -- the effective settings, line by line
print(preset.id, preset.paused, preset.position.frame, preset.cards[1].slot, preset.control.held)
```
Defaults: `ram = "zero"`, `muted = true`, `paused = true` (at power-on), `fast_tape = false`,
`take_control = true` (this script's session, as `take_control()`), `replace = false`. The new machine becomes the
selected one (a script with no bound instance works on it from then on).

**ZX-Poly** (four synchronized instances of one model, through the same
`EmulatorManager::CreateZXPolyMachine` every surface uses):
```lua
local id, err = zxpoly_start("ZXPOLY-PENTAGON", "/path/to/Alien8.zxp")  -- model and file optional; id = the master
local id2 = zxpoly_start("ZXPOLY-48K", nil, "zero")  -- third argument: power-on RAM of all four modules, "random" | "zero"
local status = zxpoly_status(id)   -- nil if not a ZX-Poly machine
print(status.locked, status.video_mode, status.diverged, status.modules[2].registers[1])
print(status.parallel_slaves, status.pipelined_slaves)   -- how the slaves are scheduled
```
The model is a configuration name (`ZXPOLY-48K`, `ZXPOLY-128K`,
`ZXPOLY-PENTAGON`) or a base model such as `PENTAGON`.

### Running Scripts

#### From Command Line (the headless runner)
```bash
unreal-qt --headless --script check.lua --exit-on-script [snapshot.sna]
echo $?    # the script's exit code
```

- `--script <file>` runs the file once the Lua interpreter and the emulator are up (a file to open on the command
  line is opened first; without one the runner starts the Machine menu's machine, as Start does). The window's sole
  emulator becomes the selected one, the one the script acts on. Its `print` goes to stdout. The script runs on the interpreter's thread; deferred
  callbacks run when it calls `callbacks_run()`.
- `--exit-on-script` quits when the script ends. The exit code is the chunk's result: an integer as is, `true` 0,
  `false` 1, nothing 0; an error (also a missing file, or an interpreter that did not start within 30 s) is 1, with
  the message on stderr. Return the code; `os.exit` ends the process without the emulator's shutdown.
- `--headless` uses the offscreen platform (no windows; an explicit `QT_QPA_PLATFORM` wins) and mutes the emulator
  (the mixer's master) before the script runs.
- `--plan <plan.json> [--plan-out report.json]` instead of `--script` runs a [test plan](command-interface.md#test-plans-plan)
  the same way (as `return plan_run(path).ok and 0 or 9`) and quits: 0 passed, 9 a step failed, 2 not run.

```lua
-- check.lua: all four DAC channels of the General Sound play within 100 frames
gs_on_dac_fetch([[return function(hit) shared_set("ch" .. hit.arg, true) end]], {mode = "sync"})
run_frames(100)
for ch = 0, 3 do
    if not shared_get("ch" .. ch) then print("channel " .. ch .. " silent"); return 1 end
end
return 0
```

#### From CLI Interface
```
> script run macro.lua
```

#### Programmatically (C++)
```cpp
AutomationLua* lua = new AutomationLua();
lua->start();
lua->executeScript("macro.lua");
```

## API Reference

**Which emulator a function acts on.** Every emulator function (registers, memory, pages, assembler, breakpoints, stepping, features, speed, tape, disk, mouse, TTD, ...) acts on the emulator the interpreter is bound to, or, when the interpreter is not bound to one, on the selected emulator (for example, a script run through the WebAPI interpreter, `POST /api/v1/lua/exec` or `/api/v1/lua/file`). A bound emulator always wins.

### Global Functions

```lua
-- Get main emulator instance
emu = get_emulator()

-- Print to console
print(message)

-- Sleep (milliseconds)
sleep(100)

-- Get current timestamp
time = os.time()
```

### Tape Operations

Global functions mirroring the CLI `tape` commands and the WebAPI `/tape/*` endpoints one-to-one (same names, states and catalog indices).

```lua
-- Load / eject
local ok, why = tape_load("/path/to/game.tap")  -- A tape (.tap/.tzx/.spc/.sta/.ltp/.zxt) or a folder
local ok = tape_eject()                     -- The tape leaves the tape slot (while TTD records: at the next frame boundary)

-- Transport (same semantics as `tape play|pause|stop|rewind|seek`)
local ok, report = tape_play()  -- resumes in place when frozen in a block; a playing tape is left as it is; else starts
                 -- at the first block with a signal from the cursor on; queued for a tape still landing.
                 -- ok: false without a tape. report: the deck after the call (report.result, .playing, .state,
                 -- .reason, .position.block, .block.kind, .skipped_blocks, .text): command-interface.md "The play answer"
tape_pause()     -- freeze mid-block (idempotent); false when not playing
tape_stop()      -- terminal stop: invalidates the loaded image
tape_rewind()    -- rewind to block 0, image kept
tape_seek(4)     -- position head at catalog block 4

-- Inspection
local inserted = tape_is_inserted()
local path     = tape_get_path()
local pos      = tape_pos()      -- nil without a tape, else
                                 -- {state="playing", block=4, pulse=1234,
                                 --  seconds_into_block=1.2,
                                 --  block_total_seconds=4.5,
                                 --  cursor=5, block_count=12}
local blocks   = tape_blocks()   -- nil without a tape, else array of tables
                                 -- {index, kind, name, type, declared_length,
                                 --  param1, param2, paired_header_index,
                                 --  paired_data_index,
                                 --  speed={profile, baud}, checksum_valid,
                                 --  checksum_applicable, seconds, raw_size,
                                 --  playable, fast_load="yes"|"<reason>"}
local info     = tape_info()     -- nil without a tape subsystem, else
                                 -- {status, file, format, state, cursor,
                                 --  block_count, total_seconds, fast_tape,
                                 --  turbo_tape, fast_load={verdict,
                                 --  eligible_blocks, accelerated_seconds,
                                 --  total_seconds, summary}}

-- Audio bridge (pure file conversions, no emulator state touched)
local result = tape_render("game.tzx", "out.wav")  -- whole tape, 44100 Hz
local result = tape_render("game.tzx", "out.flac", {
    first_block = 2, last_block = 5, sample_rate = 48000,
    amplitude = 0.8, invert_level = false })
-- result = {ok, error, duration_sec, samples, blocks, encoder, warnings}

local result = tape_import("recording.wav", "imported.tzx")   -- hysteresis optional
local result = tape_import("recording.wav", "imported.tap", 0.25)
-- result = {ok, error, decoder, sample_rate, samples_decoded,
--          signal_edges, blocks_recognized, blocks_written,
--          output_path, warnings}
```

Playback `state` is one of `"idle"`, `"playing"`, `"paused"`, `"ended"` — identical strings across CLI, WebAPI, Lua and Python.

### Media (every slot)

Floppy drives, the SD card and every other slot through one set of functions — the same verbs,
slot names, options and errors as the WebAPI, CLI, MCP and Python. Full reference:
[docs/features/media.md](../../../features/media.md).

```lua
media_list()                                            -- slots + detached media
media_insert("A", "/games/elite-1.trd")                 -- slot: fdd.a, A, a:, floppy:0, tag:...; "auto"
media_insert("sd", "/home/me/zx/sdcard", {fs = "fat32"})
media_insert("cd", "/home/me/music/album", {format = "audio-cd"})  -- MP3 / FLAC / WAV files as an audio CD
media_swap("A", "/games/elite-2.trd", {save = true})    -- a dirty disk needs save / export / discard
media_eject("B", {export = "/tmp/b.trd"})
media_info("sd"); media_formats("floppy"); media_save("A"); media_export("sd", "/tmp/card.img")
media_targets("/discs/dna_nemo.iso")                    -- where a file can go: file, targets, default, refusal
media_discard("A"); media_rescan("sd"); media_create("B"); media_protect("A", true)
media_volumes("hd")                                     -- the file systems: TR-DOS, +3DOS, iS-DOS / TASiS, ATM CP/M, MB-02, MDOS, FAT partitions
media_files("A", "SHELL", {recursive = true})           -- a directory's entries; {volume = "p1"} picks a volume
media_read("A", "read_me.txt", {out = "/tmp/r.txt"})    -- base64 data, or written to out
local bytes, why = media_read_bytes("hd", "AUTOEXEC.BAT", "p1")  -- the bytes as a string, or nil and the reason
media_write("A", "PROG.C", "\243\201", {start = 0x8000})  -- onto any file system of the disk; nil, {["in"] = "prog.bin"} a host file
media_rename("A", "PROG.C", "GAME.C")                   -- a bare name stays in its directory; "/x" moves a file or a directory (iS-DOS, FAT)
media_delete("hd", "OLD.TXT", {volume = "p1"})
media_mkdir("hd", "GAMES/NEW", {parents = true})         -- a FAT directory, an iS-DOS catalogue
media_mkdir("A", "WORK", {continuous = true, blocks = 4}) -- an iS-DOS continuous catalogue of 4 blocks
media_delete("hd", "GAMES", {recursive = true})          -- a directory with its contents
media_attrib("hd", "GAME.COM", {attributes = "+R-H", time = "2026-10-26 14:30"})  -- FAT RHSA, iS-DOS RWHD, +3DOS RSA
media_label("hd", "WORK DISK")                           -- FAT label, TR-DOS title, iS-DOS device name
media(verb, slot, path, opts)                           -- any verb
```

Each returns the result table: `ok`, `error`, `message`, `slot`, `pending`, `revision`, `report`
and the verb's fields (`slots`, `info`, `formats`, `targets`, ...).

### ZX-bus Slots

The cards on the machine's buses through one set of functions - the same verbs, options and replies as the CLI
`slots`, the WebAPI `/slots`, MCP and Python ([command-interface.md section 14](./command-interface.md#14-zx-bus-slots),
user guide [docs/features/slots.md](../../../features/slots.md)).

```lua
r = slots_state()          -- buses, slots (card, options, adapter, fit, state), built-ins, plan log
c = slots_catalog()        -- every card: options, functions, ports, media, thisMachine {slot, fit, outcome, removes}
c = slots_catalog("zxbus.1")  -- the same, each card planned into that slot (thisMachine.inSlot: the card there now)
m = slots_matrix("cards")  -- the compatibility tables as markdown (all without an argument)

r = slots_plug("zxbus.next", "multisound", {dry_run = true})                -- the plan only
r = slots_plug("zxbus.next", "multisound", {replace = true, gsRam = "2m"})  -- applied: the machine restarts
r = slots_set("zxbus.1", {ctrlMask = "classic"})                            -- options merged over the current ones
r = slots_remove("zxbus.1", {media = "discard"})                            -- unsaved sd.ngs writes: save | discard
r = slots_gs("neogs")                                                       -- the General Sound personality
ok, why = gs_switch_personality("lw")                                       -- the same as slots_gs("gs-lw")
```

`opts`: `replace` (allow the removals the plan lists, Q1), `dry_run`, `media` (`save` / `discard`), `adapter`,
`options = "dip=ym,saa"` or `options = {dip = "ym,saa"}`; for `slots_plug` / `slots_set` any other key is a card
option (`dip = {"ym", "saa"}` works too). Each returns the reply table every surface returns: `ok`, `status`
(`applied`, `dry-run`, `refused`, `recording`, `no-machine`, `failed`, `bad-request`), `message`, and for a change
`plan` (`removed` with each card's `undo`, `shadowed`, `lostFunctions`, `media`, `lines`, ...), `restart`
(`restarted`, `previousEmulatorId`, `emulatorId`, `started`) and `media`. A change restarts the machine: a script bound
to the old instance follows it to the new one; the selection follows too.

### Game Controllers

The machine's joystick connectors and the host's game controllers - the same verbs, options and replies as the CLI
`controllers`, the WebAPI `/controllers`, MCP and Python ([command-interface.md section 15](./command-interface.md#15-game-controllers)).

```lua
controllers("list")                                     -- the selected machine's connectors
controllers("plug", "auto", "kempston-joystick")
controllers("input", "kempston", nil, {press = "up+fire"})
controllers_host("bindings", {layer = "play"})          -- any host verb with its options as a table

local h = controllers_haptics()                         -- devices: available / reason, actuators, effects
for _, device in ipairs(h.devices) do
    if device.available then controllers_rumble(device.id, "clicks") end
end
```

A control surface's outputs (the Surface Dial; [command-interface.md §15](./command-interface.md#15-game-controllers)):
`controllers_output(dial, "buzz")`, `controllers_output(dial, {steps = 36, clicks = "off"})`,
`controllers_output(dial, {marks = "second,edge"})`.

Battery, light and notice: `controllers_host("devices").devices[i]` has `battery` (`text` is `unknown` when the OS
says nothing), `light.available` and `notice`; `controllers_light(device, "#ff8000")` (or `"255,128,0"`, `"off"`) sets
the light.

`controllers(verb, [connector], [device], [opts])`, `controllers_host(verb, [opts])`, `controllers_haptics([device])`,
`controllers_rumble(device, [effect])` (`identify` by default), `controllers_output(device, pattern | {steps, clicks,
marks})`, `controllers_light(device, color)`. Each returns the reply table: `ok`, `error`, `message`
and the verb's fields. The host side needs the Qt client (a headless process answers `unavailable`).

### Host Actions

Global functions over the core `ActionRegistry` - the same ids, values and errors as the CLI `action`, the WebAPI
`/controllers/actions`, MCP `actions` and Python ([command-interface.md section 16](./command-interface.md#16-host-actions)).
A changing action passes the script gate as the script's own control calls.

```lua
for _, a in ipairs(actions().actions) do print(a.id, a.available, a.reason) end
action("run.pause_toggle")                 -- a press
local r = action("run.step_in")            -- {ok = true, result = {pc = ..., state = "paused", ...}}
action("ttd.jog_frames", -10)              -- a delta: signed steps
action("run.turbo_hold", false)            -- the release of a held action
action("run.n_scanlines", nil, {count = 8})
```

`actions()`, `action(id, [value], [params])`; value nil (a press), a boolean, a number (steps or a 0..1 level), a
string or a table `{pressed, delta, rate, level, text}`. Each returns a table: `ok`, `error`, `message`, `result`.

The control-surface actions and the context (control surfaces phase S2):

```lua
local r = action("ttd.seek_by", {delta = -3, rate = 18}, {unit = "seconds"})
for _, m in ipairs(r.result.marks) do print(m.kind, m.frame) end   -- second, ten_seconds, bookmark, edge, barrier
action("run.step_by", -4)                  -- back through the history (forward: step in), 16 at most
action("ctx.set", "ttd.timecode")          -- the last setter wins; "" returns to the default
print(context().context, context().by)     -- {ok, instance, context, set, by, default}
```

The control surface targets, readouts and activity (`surfaces(verb, {args})`,
[command-interface.md §16.1](./command-interface.md#161-surface-targets-readouts-activity)):

```lua
local v = surfaces("views")                -- {ok, followed = {instance, index, model, view, mode, pin, source}, views}
local s = surfaces("session_open", {name = "my script"}).session.id
surfaces("pin", {session = s, target = "view:v1"})       -- follow | view:<id> | instance:<id|index>
print(surfaces("target", {session = s}).target.instance)
local r = surfaces("readouts", {names = {"run.state", "media.*"}})   -- r.values["run.state"].state
local a = surfaces("activity", {since = 0})                          -- a.entries, a.last, a.dropped
surfaces("session_close", {session = s})
```

The Stream Deck daemon (`streamdeck(verb, {args})`,
[command-interface.md §16.2](./command-interface.md#162-the-stream-deck-daemon)):

```lua
local st = streamdeck("status").status     -- st.state ("running", "waiting", ...), st.pid, st.daemon.version
streamdeck("settings", {mode = "always", activity = "line"})
streamdeck("pair")                         -- the user approves it at the GUI
streamdeck("brightness", {deck = "A1B2C3", value = 40})
local packs = streamdeck("packs").packs    -- packs[1].name, packs[1].title
streamdeck("pack", {deck = "A1B2C3", pack = "os4"})   -- pack = "scenario": its scenario's again
```

Monitoring (`monitor(name, {instance = })`, [command-interface.md §17](./command-interface.md#17-monitoring)); an
instance's name reads this emulator unless `instance` names another:

```lua
local stats = monitor("emulator.stats")       -- stats.fps, stats.speed_percent, stats.cpu.mhz, stats.interrupts_per_frame
local host = monitor("host.stats")            -- host.cpu_percent, host.rss_bytes, host.threads
local groups = bp_groups().groups             -- {{name, total, active, ids}}
```

### Disk Operations

Global functions for the four floppy drives (0-3 / A-D), mirroring the CLI `disk` commands
and the WebAPI `/disk/{drive}/*` endpoints.

```lua
-- Load / eject (path: .trd/.scl/.fdi/.udi/.dsk/.td0/.mgt/.img, auto-detected)
local r = disk_load("/path/to/game.trd")          -- insert into drive 0 (A)
-- r = {success, started=false, message}
local r = disk_load("/path/to/game.trd", 0, true) -- + autostart: quick-reset into TR-DOS
                                                    -- and run the disk (same as the Qt UI's
                                                    -- drag-and-drop autostart / WebAPI
                                                    -- "autostart":true / CLI "disk insert
                                                    -- <drive> <file> autostart) - drive 0 only
-- r = {success, started, message}; message explains what autostart did
local r = disk_load("/path/to/work.mgt", 0, true, "48") -- an .mgt on the MGT +D: its plan, the
                                                    -- reset in 48 BASIC ("" = the machine's own,
                                                    -- "128" refused on a 48K); r adds plan, command, dos, basic
--     (e.g. "Autostart: boot", "No BASIC programs on disk - mounted only")
local ok = disk_eject(0)

-- A non-zero `drive` is accepted but currently still mounts into drive 0 - a pre-existing
-- limitation of the underlying LoadDisk/AutostartDisk (not specific to Lua); disk_load
-- adds a `warning` field to the result in that case rather than silently mis-inserting.

-- Blank disk
local ok = disk_create(1, 80, 2)   -- drive 1 (B), 80 cylinders, 2 sides

-- Inspection
local inserted = disk_is_inserted(0)
local path     = disk_get_path(0)
local drives   = disk_list()   -- array of {id, letter, inserted, path}
local info     = disk_info(0)  -- nil without a disk, else geometry/catalog details

-- Raw sector access (read-only)
local sector = disk_read_sector(0, 0, 0, 1)      -- drive 0, cyl 0, side 0, sector 1
local hex    = disk_read_sector_hex(0, 0, 1)      -- drive 0, track 0, sector 1
-- Write into a sector's data field (SectorWrite: CRC recalculated, image modified, TTD tool edit). The sector
-- number is 0-based like disk_read_sector's (ID - 1); data is a string of bytes or a table; optional offset
ok, err = disk_write_sector(0, 0, 0, 8, "MYDISK", 245)   -- TR-DOS sector ID 9: the disk title -> true
ok, err = disk_write_sector(1, 0, 0, 0, {0x42})          -- nil, "no disk in drive B"
```

### Mouse Input

> **Status**: ✅ Implemented (2026-09). Source: `core/automation/lua/src/emulator/lua_emulator.h`
> (`mouse_*` functions; helpers `mouseIntArg`, `mouseStateTable`, `mouseResult`).

Global functions that drive the machine's own mouse (Kempston interface, Sprinter serial mouse,
ZX-Evo / TS-Conf PS/2 mouse), mirroring the CLI `mouse` commands.
Units, limits and reasoning: [command-interface.md §11](./command-interface.md#11-mouse-input-injection).
They act on the bound emulator, or on the selected one when the script is not bound to an
instance (for example, a script started through the WebAPI interpreter).

The mouse is **relative**: `mouse_move(10, -5)` means "travelled 10 pixels right and 5 down".
`dy` positive = **up**.

```lua
mouse_move(dx, dy)                 --> state | nil, err    (-127..127 each, not both 0)
mouse_glide(dx, dy)                --> state | nil, err    (-4096..4096; one step per frame, later input queues)
mouse_busy()                       --> true while a glide (and the input queued behind it) is in progress
mouse_devices()                    --> { device, ... }      (the machine's mouse devices)
mouse_press(button)                --> state | nil, err    ("left"/"right"/"middle" or "l"/"r"/"m")
mouse_release(button)              --> state | nil, err
mouse_click(button [, frames=2])   --> state | nil, err    (hold 1..65535 frames)
mouse_buttons({"left","middle"})   --> state | nil, err    ({} = none)
mouse_wheel(steps)                 --> state | nil, err    (-7..7, not 0)
mouse_release_all()                --> state | nil, err
mouse_set_counters(x, y)           --> state | nil, err    (debug: raw 0..255)
mouse_status([device])             --> state | nil, err    (device: "kempston" | "sprinter" | "evo-ps2" | "amx")
mouse_click_pending()              --> true while a click is still holding its button
mouse_button_names()               --> {"left","right","middle"}
```

`state` is a table with the same key names as the WebAPI state object: `x`, `y`,
`buttons = {left, right, middle}`, `button_mask` (active-low: 254 = left down), `wheel`,
`wheel_enabled`, `present`, `ports = {FADF, FBDF, FFDF}`, `pending_click`
(`{button, frames_left}`, or **absent** when no click is pending), `ttd_journal`,
`mouse_fitted`, `device` (the machine's mouse, absent when none is fitted: `id`, `name`, `kind`,
`fitted`, `in_use`, `wheel`, `buttons`, `x`, `y`, `button_mask`, `ports`, and `serial` or `ps2` -
the WebAPI `device` object), `devices`, `queue = {ops, glide_remaining = {dx, dy}}`, plus `warning`
when a wheel step was sent with no wheel fitted. On a machine with no mouse fitted every changing
function returns `nil, "no mouse fitted on this machine: ..."`.

`mouse_status()` additionally carries `routing = {ports_decoded, note}` — the same live
answer as the WebAPI `GET /mouse/status` routing object: whether a mouse port read is decoded
right now, and the reason when it is shadowed (mouse not fitted, TR-DOS ports accessible, a
registered peripheral claims the port family, or model-specific gating — Scorpion DOS
trigger / Shadow Monitor). The changing functions (`mouse_move` etc.) do not carry it, also
matching the WebAPI.

> [!NOTE]
> `ports` values are integers, the same as in Python and the WebAPI.

Errors do not raise: the function returns `nil, "message"`, so a call can be wrapped in
`assert(...)`. A non-integer number (`mouse_move(1.5, 0)`) returns
`nil, "dx must be an integer"` instead of being truncated. During TTD replay every changing
function returns `nil, "TTD replay in progress; live mouse input refused"`.

```lua
-- run_frames pauses a running emulator first, so the sequence below is reproducible
run_frames(1)
local st = assert(mouse_move(10, -5))
print(st.x, st.y)                  -- 41   80   (from reset X=31 Y=85)
assert(mouse_click("left", 2))
run_frames(3)                      -- 2 frames held + 1 for the program to react
print(mouse_status().buttons.left) -- false

local ok, err = mouse_wheel(12)
print(ok, err)                     -- nil   steps=12 out of range -7..7
```

### Joystick Input

> **Status**: ✅ Implemented (2026-10). Source: `core/automation/lua/src/emulator/lua_emulator.h`
> (`joystick_*` functions; helpers `joystickStateTable`, `joystickResult`, `joystickNamesArg`).

Global functions that drive the emulated Kempston joystick, mirroring the CLI `joystick` commands.
Semantics, units and limits: [command-interface.md §13](./command-interface.md#13-joystick-input-injection).
They act on the bound emulator, or on the selected one, like the mouse functions. (The design note
spells them `emu:joystickPress`; the Lua API is global snake-case functions, so they are named like `mouse_*`.)

```lua
joystick_press(buttons)            --> state | nil, err    ("up+fire", "up,fire" or {"up","fire"})
joystick_release(buttons)          --> state | nil, err
joystick_set(state)                --> state | nil, err    (a byte 0..255, a name string, or a table; {} = none)
joystick_tap(buttons [, frames=2]) --> state | nil, err    (hold 1..65535 frames)
joystick_state()                   --> state | nil, err
joystick_tap_pending()             --> true while a tap is still holding its buttons
joystick_button_names()            --> {"up","down","left","right","fire","b5","b6","b7"}
```

`state` has the same key names as the WebAPI state object: `available`, `present`, `wired`, `fit`
(`""` when wired, else how to fit the slot card `kempston`), `state` (the byte), `port_value` (what `IN #1F` returns), `buttons = {up=..., ...}`, `pressed`
(array of names), `button_names`, `keys`, `pending_tap` (`{mask, frames_left}`, or **absent**),
plus `warning` when the guest cannot see the buttons.

Errors do not raise: the function returns `nil, "message"` with the shared wording
(`state=300 out of range 0..255`, `unknown joystick button 'jump' (...)`, `TTD replay in progress ...`).

```lua
run_frames(1)
local st = assert(joystick_press("up+fire"))
print(st.state, st.port_value)        -- 24   24
assert(joystick_tap("left", 3))
run_frames(4)
print(joystick_state().buttons.left)  -- false
print(joystick_set(300))              -- nil   state=300 out of range 0..255
```

### Feature Management

`feature_list()` enumerates every registered runtime feature dynamically (the same list the CLI `feature` table and the WebAPI `/features` endpoint return), keyed by feature id:

```lua
local features = feature_list()
-- { sound = true, fasttape = true, turbotape = true, calltrace = false, ... }

if features.turbotape == nil then
    print("turbo tape not available in this build")
end

feature_set("fasttape", false)     -- same switch as `setting fast_tape off`
print(feature_get("turbotape"))    -- true
feature_set("turbomode", true)     -- turbo mode (same switch as `setting speed unlimited`)
```

`feature_list()` and `feature_get()` report the state in effect. Time-travel debugging holds some features off: `turbomode` while a recording runs, and `fasttape`, `turbotape`, `fastdisk` while a recording runs, history is replayed, or the machine sits in history. A held feature reads as `false`, and `feature_set(name, true)` on it returns `false`. The full list of features, aliases and defaults: [command-interface.md §5](./command-interface.md#5-feature-management--configuration).

### Speed and Turbo

Global functions, the same switches as CLI `setting speed` and the WebAPI `speed` setting.

```lua
set_speed(4)          --> bool  -- host speed multiplier: 1, 2, 4, 8 or 16 (applied at the next frame)
                                -- false for any other value, and false for 2..16 while TTD records
get_speed()
-- --> { multiplier   = 4,      -- the host multiplier set above
--       effective    = 4,      -- what runs, including the machine's own hardware turbo (ATM, Scorpion)
--       turbo_mode   = false,  -- the turbomode feature (switch it with feature_set("turbomode", true))
--       turbo_active = false,  -- the engine runs unthrottled now: turbo mode, or turbo tape warping a load
--       turbo_audio  = false } -- audio kept on in turbo mode
```

Changing the speed on a stopped or loaded TTD session drops that session's history (frame timing is part of the recording); re-selecting the current speed changes nothing.

### Device State Reports

The same reports the WebAPI, Python, CLI and MCP return
([command-interface.md §3.3](./command-interface.md#33-device-state-reports-ay--ssg-turbosound-fm-beta-disk-fdc)),
as Lua tables (arrays are 1-based sequences):

```lua
ay  = audio_ay_state()      -- overview: available_chips, slot_device, psg_clock_hz, active_chip, chips[] (latched_register)
ay0 = audio_ay_state(0)     -- one chip: registers, latched_register (+ name), selected, channels[3], envelope, noise, mixer, io_ports
fm  = audio_fm_state()      -- TurboSound FM: board latches + chips[2] summaries
fm1 = audio_fm_state(1)     -- one YM2203 FM half: mode, timers, channels[3].operators[4] ...
gs  = gs_state()            -- General Sound / NeoGS: the WebAPI /state/audio/gs report ("neogs" block on NeoGS)
an  = gs_analysis("on", {cpu = "gs", decay = 8})  -- card CPU coverage / heat map: status|on|off|reset|release (off by default, free while off)
cov = gs_coverage({space = "ram", page = 3})     -- code/data log per physical page: spaces[i].page_list, handlers.executed, never_written.rows {address, page, offset, pc}
hm  = gs_heatmap({recent = "dac", frames = 50, format = "none"})  -- RAM heat per channel (fetch, read, write, dac, sd_dma, zx_dma); recent.channels[i].ranges
zx  = gs_zxdma(256, 0)      -- NeoGS ZX-DMA trace (while gsporttrace captures): rows[i] = {seq, frame, host_t, card_time, direction, card_address, page, value, wait, host_pc, dropped}; last_seq for the next 'since'
gs_profile_control("start", "gs")  -- the card CPU's profiler: "start" (cleared, then on) / "stop" / "clear"; "ms": the ZX-MultiSound's GS
pf  = gs_profile("gs", 32, 256)      -- isr.last_frame / since_start {count, min, avg, max, headroom_pct, overruns, latency_max, lost}, commands[], routines[] (top 32), activity[] (256 frames)
ev  = gs_events("gs", 0, 0, 16)     -- the last frame per interrupt period: rows[i] = {period, start, isr[] {accept, end, length}, events[] {cycle, kind, value, detail}}
cv  = audio_covox_state()   -- Covox / SoundDrive: fitment, ports, shared_with_beta128, channels[4]
zm  = multisound_state()   -- ZX-MultiSound: options, shadowed built-ins, CPLD, ym.chips[2] {ssg, fm}, saa, gs, dac, midi
md  = midi_state()         -- its MIDI line + SAM2695: parts[16] {program, preset, volume, pan, active_voices, notes}, counters
ok, msg = midi_panic()     -- every voice stops (a TTD live input)
ms  = audio_moonsound_state()       -- MoonSound OPL4: NEW/NEW2, latches, mix, wave_memory, keyed channels/slots
msf = audio_moonsound_state("fm")   -- its 18 FM channels, timers, register banks
msp = audio_moonsound_state("pcm")  -- its 24 wavetable slots, envelopes, register file
dev = devices_state()       -- the reports this machine has: reports[i] = {id, title, available, summary, route, cli, script, mcp}; devices_state(true): the absent ones too, with description
fdc = fdc_state()           -- Beta Disk WD1793: registers, status_bits, fsm_state, signals, drives[4], history
-- Device histories by registry id (../debugger/device-history.md): off / ring / capture, a JSON Lines stream
history_list()
history("beta128", 8)       -- stats + the newest 8 records
history_config("beta128", {mode = "capture", limit = 0, stream = "scratch/fdc.jsonl"})
history_clear("beta128")
history_pause("zxbus.1")    -- hold the GS history (nothing recorded, the records kept); history_pause("zxbus.1", false) goes on
ide = ide_state()           -- IDE board: scheme, adapter latches, units[2] (task_file, command, atapi)
cd = cdaudio_state()        -- CD drives' audio: drives[] (slot, disc + tracks, audio status / head / track / index, drive_volume, mixer)
r = cdaudio("play", "", {track=2})   -- verbs: status, play (track/to, lba/frames, msf/end), pause, resume, stop, volume, mixer
r = cdaudio("volume", "ide0.slave", {left=128, route="mono"})   -- reply: ok, error, message, drive
ts = tsconf_state()         -- TS-Conf: memory map, video (mode, geometry, TSU, the engine's line with its tile graphics pages), interrupts, DMA (live and programmed addresses, ctrl decoded), clock, sys_config / cache_en, SD, regs (the register file #00-#47)
tsu = tsconf_tsu()          -- TS-Conf TSU objects for debug views: tile_layers, sprites (85 decoded), cram (256 cells)
v4 = vdac4_state(20)         -- TS-Conf VDAC4 board: tang {personality, ft_cfg, ...}, esp {phase, boots, last_error, clock_restarts, ...}, app {running, name, version, error, ...}, link, packets {count, recent}, audio {input_rate, underruns, ...}, threads {esp_thread, ft_thread, ft_draw_thread, ft_draw_threads, esp_latency_ms, esp_jobs, esp_wait_ms, ft_ops, ...}, log (last 20 ESP lines; default 50, max 256); {error="..."} without the board
m = vdac4_esp_memory(0x3fc8a000, 64, true)  -- the VDAC4 ESP's memory (size default 16, at most 4096; true: an address of the running app's ELF image, as a haptic probe `cpu: esp` takes it): {address, size, app, bytes, hex} or {error}
sp = sprinter_state()       -- Sprinter Sp2000: pld (module Standard / Game, selected_by, why, game), decoder, windows, registers, cells, clock, frame, video, z84c15, fdc, cmos, ide, bios
tbl, err = sprinter_ports{map=0, dos=1, rw="w"}  -- the decoded port table (page #40); omitted keys = the current state
lk, err = sprinter_port(0x21BC, {rw="w"})        -- one port: index, code, name (or the Z84C15); also sprinter_port("21BC")
txt = sprinter_text()       -- the screen text of the mode table's text squares (80 x 32: BIOS SETUP, DSS)
vid, err = sprinter_video{page=1, all=false, squares=false}  -- the mode table: map (G 320, g 640, T text 40, t text 80, Z Spectrum cell, B border, . blank, * INT), hold, frame, rgmod, port_y, palettes_used, squares
pal, err = sprinter_palette(4)    -- palettes (0-7, "all", default "used"): pens n / rgb "#RRGGBB" (R,G,B as stored) / vram
ring = sprinter_sound_ring()      -- the Covox-Blaster ring: rows (16 words, [ ] playing, < > next write), words[256]
zx = sprinter_zx_mode()           -- the ZX mode: active, config.best_match.file ("SP.ZX"), options, clock, frame.int, rom, ports; sprinter_zx_mode(false) skips the RAM search
n = next_state()                  -- the ZX Spectrum Next: machine (type, timing, cpu_clock_hz, speed_ratio), mmu, divmmc, interrupts, ctc, spi; next_regs() the NextREG table, next_mmu() the 8K slots; available=false on other machines
next_reg_journal_control{enabled=true, clear=true, capacity=65536}  -- switch (off by default) / clear / resize the NextREG write journal
j, err = next_reg_journal{regs="07,02", sources="nextreg,copper", since=0, from=0, to=999, limit=50}  -- who wrote which NextREG: events {seq, frame, t, pc, source, reg, name, value, previous, decoded}; the copper makes no port cycle, so the port trace never sees its writes (it shows the NEXTREG instruction as OUT #243B / #253B)
next_sd_journal_control{enabled=true, clear=true, capacity=16384}  -- switch (off by default) / clear / resize the SD journal
sd, err = next_sd{kinds="command,read", card=0, since=0, from=0, to=999, limit=50}  -- the Next SD cards (type SDSC|SDHC, state, blocks), the SPI engine and the SD journal: events {seq, frame, t, pc, card, kind, command, argument, r1, crc_valid | block, ok}
buses, err = bus_list()                                      -- the bus analyzer: buses (zc.spi, next.spi, divmmc.spi, neogs.*, ATA ide0 / ide1), devices, trace / checks state
bus_control("all", {enabled=true, checks=true, clear=true, capacity=65536, protocol_only=true})  -- trace / checks on (off by default); observes only; protocol_only: no single bytes, data words or status reads
ev, err = bus_events("zc.spi", {kinds="sd", slot=0, since=0, from=0, to=999, limit=50})  -- events {seq, frame, t, pc, source, slot, kind, mosi, miso, read | command, argument, r1, crc_valid | block, ok | register, value | word, write}; kinds also reg_read, reg_write, ata_command, data (group ata)
f, err = bus_findings("zc.spi", {rules="dma_collision,command_while_busy", since=0, limit=50})  -- findings {seq, event_seq, frame, t, pc, source, slot, rule, severity, value, detail}
bus_sd_timing("zc.spi", {profile="slow", seed=1, slot=0})       -- SD card timing: ideal | realistic | slow (changes the machine)
vcd, err = bus_export("zc.spi", {format="vcd", since=0})         -- the trace as VCD (SPI wires) or JSON lines (format="jsonl")
next_divmmc_journal_control{enabled=true, clear=true, capacity=16384}  -- switch (off by default) / clear / resize the DivMMC journal
dm, err = next_divmmc{kinds="map_in,esx_call", since=0, from=0, to=999, limit=50}  -- the Next DivMMC: state, entries (NR #B8-#BB decoded) and the journal events {seq, frame, t, pc, kind, address, entry, map | call, name, return_address, basic_rom, af, bc, de, hl}
mp = next_magic_port{since=0, limit=50}; next_magic_port_control{enabled=true, port=0x00FF, mode="line", clear=true}  -- the program's debug console (jnext --magic-port): items {seq, frame, t, pc, text}; off by default
next_nmi_journal_control{enabled=true, clear=true, capacity=16384}  -- switch (off by default) / clear / resize the interrupt / NMI / reset journal
nm, err = next_nmi{kinds="int_ack,nmi_request", since=0, from=0, to=999, limit=50}  -- the Next NMI sources {name, via, modelled, enabled, would_fire, blocked_by}, in_service, multiface, nr_02, stackless_nmi, reset {bits, last}, interrupts {mode, pending, in_service, vector_base} and the journal events {seq, frame, t, pc, kind, source, vector | accepted, reason | reset_bits, reset_last}
au = next_audio()                -- the Next's sound as configured: config {chip_model, stereo_mode, turbosound, dac, nr_06, nr_08, nr_09}, selected_chip, chips[3] {pan, mono, registers[16], tone_periods, noise_period, mixer, volumes, envelope_period, envelope_shape}, dac {a, b, c, d, left_sum, right_sum}
ip = next_input()                 -- the Next's joystick modes: joystick_modes {nr_05, left / right {code, name, port}}, io_mode {nr_0b, enabled, mode}, kempston_1f {value, bits, selected_by_nr_05, answers_here, note}, kempston_37 {value, answers_here}, extended_keys {nr_b0, nr_b1, pressed}, md_pad_extra {nr_b2, left / right {mode, x, y, z}, host_keys}
u = next_uart()                  -- the Next's two UARTs: selected, ports {enabled}, channels[2] {name, prescaler, baud, frame, rts, rx / tx {count, capacity, preview_hex}, status, bytes, interrupts, peer {attached, kind, target}}
d = next_dma()                    -- the Next's DMA as programmed and running: mode (zxn|z80), enabled, waiting, burst, prescaler, a/b {address, type, step, timing}, direction, block_length, counter, src/dst (+ src_kind/dst_kind: the 8K slot they hit, 'rom' = a write into ROM), holds_bus, status, zxnddma (+ ddma {physical, two_d, transparent, fill, layer2_xy, hidden, ext_a, ext_b, src, dst, row_length, rows, stride_a, stride_b, row, column, transparent_value, fill_value, layer2 {x, y}, sram {board, bytes, range}} on the NEXT-DDMA core); reading never advances its read sequence
v = next_video()                  -- layer_order {value, name}, ula {mode, port_ff, scroll, clip}, layer2 {resolution, bank, scroll, clip}, tilemap {columns, map_bank, map_offset, ...}, sprites, transparency, raster {hc, vc, frame_t}, timing
p, err = next_palette{palette="sprites_1", range="0-15"}  -- the 9-bit palettes (default: the selected one, all 256 entries; palette=0..7|name|"all"): selected, transparent, palettes[{name, entries[{index, rgb9, red, green, blue, priority}]}]; no index moves
w, err = next_ports(0x6B, "w")    -- the internal port enable word (NR #82-#85) and which device answers the port: device, decoded_by, enabled, enabled_by {nr, bit}, enforced, side_effect (a number is the port, a string hex text)
r, err = next_nextreg(0x07)       -- one NextREG without side effects: value, stored, access, reset, decoded; next_nextreg() all of them, next_nextreg(nil, true) only those that differ from their reset
w, err = next_nextreg_write(0x07, 3, "nextreg")  -- write a NextREG through the board's write choke point (door "nextreg" (default) | "port" | "internal"); returns {ok, reg, value, previous, after, door, moment}
c, err = next_copper{from=0, count=64, raw=true}  -- the copper list as a disassembly: control {mode, name}, running, address (write pointer, never stepped by the report), pc, list_length, instructions[{index, word, op=wait|move|halt|nop, reg, reg_name, value | hpos, vpos, text, current}], around_pc when the pc is outside the window, raw (hex)
sp, err = next_sprites{from=0, count=128, all=true}  -- enabled, over_border, clip, flags {collision, too_many} (not cleared), visible_count, sprites[{index, kind=basic|anchor|relative, x, y, pattern, four_bit, palette_offset, x_mirror, y_mirror, rotate, scale_x, scale_y, visible, bytes, anchor/offset_x/offset_y}], pattern_memory {non_zero_bytes, used_patterns_8bit, used[]}
px, err = next_pixel(105, 87)     -- the pixel inspector of the last captured frame (x 0-319, y 0-255, optional sub-pixel 0|1): winner {layer, id}, colour {rgb9, rgb}, layer_order, layers.{ula,layer2,tilemap,sprites} = {opaque, rgb9, rgb, wins, why, source}; nil + error when the capture is off / no frame yet / not a Next
c, err = next_layer_capture_control{enabled=true}  -- switch (on by default) or, with no argument, report the per-layer record of the Next screen: {available, enabled, frames, last_frame, bytes}
shot, err = capture_screen_layer("tilemap", {format="png", alpha=true, path="scratch/tiles.png"})  -- ONE LAYER of the last completed Next frame ("ula" "layer2" "tilemap" "sprites" "ids"): {layer, format, alpha, width=640, height=512, size, frame={sequence, frame_number}, data = PNG (or raw RGBA, format="rgba") as a string | file, legend for "ids"}; alpha 0 where the layer does not paint, alpha=false flattens
j, err = sprinter_pld_journal{kinds="cnf,port_1ffd", source="live"}  -- who changed the PLD setup: events {frame, t, pc, kind, port, value, text}; source="ttd": the recording
sprinter_pld_journal_control{enabled=true, clear=true}            -- switch / clear the PLD journal
bios = sprinter_bios()            -- BIOS images (file, alias, crc32, present, loaded, selected, known_issues), loaded, known_issues, reload_pending, options
r, err = sprinter_bios_select{bios="3.06", fast_start=false, reset=true}  -- the image loads at the reset (now unless reset=false)
regs = memory_regions()           -- device memory regions: {name="sprinter.vram", aliases={"vram"}, ttd_region="sprinter.vram", size=262144, pages=16, ...} on the Sprinter; "tsconf.cram" / "tsconf.sfile" (512 bytes each) on TS-Conf; "rtc.cmos" with a CMOS clock; "evo-avr.eeprom" (4 KiB) on ZX-Evo; and every memory time travel records ("neogs.ram", "gs.ram", "moonsound.wave", "evo.flash", ...). Old short names still work
bytes, err = region_read("vram", 0x17F0, 3)     -- table of bytes; region_write("vram", 0x17F0, "0000A8") / {0,0,0xA8}
ok, err = region_save("vram", "vram.bin")       -- region_load("vram", "vram.bin" [, offset])
ch = video_changes(2)             -- video change log: frames[] {start, writes[] (t, line, t_in_line, pc, changes), tables}
fb, err = framebuffer("index")    -- {width, height, format, encoding, data = string}: "rgba" (R,G,B,A) or "index" (Sprinter pens)
shot, err = screenshot{area="screen", format="png", source="live", path="scratch/shot.png"}
          -- screenshot; every field optional: area "full" (default, the whole frame with border) or "screen" (the
          -- working picture), format "png" (default) or "gif", source "presented" (default, the finished frame the
          -- window shows) or "live" (as drawn now; a paused machine adds frame.partial and frame.beam = {line, tstate}). Returns {format, area, width,
          -- height, size, crop = {x,y,width,height}, screen_window = {...}, frame = {width, height, mode, source,
          -- frame_number}, data = the encoded image as a string of bytes} (`file` instead of `data` with a path);
          -- nil, err for a bad word or no frame. screenshot() = the whole frame as PNG
mx = audio_mixer()                -- per-device mixer: master, devices[] (source, muted, solo, volume, gain_db, peak, active)
mx, err = audio_mixer_set("covox", {muted=true})  -- solo=, volume=0..1, gain_db=; "master" takes muted
mx, err = audio_mixer_set("ay1.b", {solo=true})  -- a channel "<row>.<channel>": ay1.a, gs.3, moonsound_fm.7, ms_midi.10, next_dac.c (solo within its row)
ch, err = audio_mixer_get("ay1.a")            -- one row (with its channels) or channel
lv = audio_levels()                           -- every row's and channel's peak, active, mute, solo (the topic audio.mixer)
-- get_sound_character() / set_sound_character(name, value): ay_stereo, ay_chip, fm_trim_db, neogs_stereo, covox_dc_removal, fir_filter too
r = audio_capture_start(1.0, "covox")             -- capture one device's own buffer (default: the master mix)
r = audio_capture_start(600, "", "out.wav")       -- a WAV file written while the samples come (up to 86400 s; closes at the target; status: file_closed)
r, err = section_timer_start{sections = {"Plasma", "spark=#8000:#8010,#8020"}, break_if = {"net:Plasma>53400"}}
                                                  -- section timing at full speed (command-interface 5.5c): the results
                                                  -- without the passes, or nil and the reason; extra, recursive,
                                                  -- frame_t, capacity, spans_file (Inspeccy) too; no sections = every
                                                  -- X with an X.End; "name=ENTRY:" a period, "...@T" a budget
r = section_timer_result()                        -- active, sections {name, entry, exits, period, budget, count, min,
                                                  -- median, p95, max, avg, net_*, percentiles, budget_t, over_budget,
                                                  -- max_tstate_abs, interrupted, last, max_frame, max_t}, notes, passes {name, frame, t,
                                                  -- elapsed, net, interrupts}, hits, orphan, dropped, open, stopped
print(section_timer_text())                       -- the table; section_timer_json([offset [, limit]]) the JSON
section_timer_stop()                              -- results stay; section_timer_clear() drops them
rtc = rtc_state()           -- CMOS clock: chip, ports, time_mode, time, register_a..d, alarm, dump
exe = execution_state()     -- execution arbiter: phase, intent + intent_set_by, serving, queue, claim, driver_violations
take_control("my script")   -- automation session: the GUI shows it; after the user takes control back, control calls raise revoked_by_user - stop, do not retry. Takes over another client's implicit session, never an explicit one. Code sent by POST /api/v1/lua/exec or /lua/file acts in the sender's session on a machine the sender holds (an MCP agent's too): no take needed, release_control() leaves that session in place
release_control()
c = companions()            -- companion clients (devices acting as the user's hands): {companions = {...}, pairings = {...}, approval_available}
n = companion_revoke("Desk panel")   -- revoke by id or name ("all": every one); the number revoked. A script never pairs or acts as a companion
r = gui_list()                       -- the GUI control plane (command-interface.md §16.4): every GUI program, its windows and views
r = gui_catalogue()                  -- the GUI interfaces, their commands and parameters
r = gui_state("main/screen")         -- a node's state: {ok = true, body = {target, interfaces, state, instance}}
r = gui_call("memory.goto", {addr = "0x6000"}, "debugger/memory")  -- a GUI command: {ok, body} or {ok = false, error, message}; waits up to 15 s
profi = profi_state()       -- ZX Profi board chips: port_map (ext_ports, dos_latch, cpm, rom14, extended_map), ppi8255, pit8253.counters[], usart8251; available=false on other machines
net = network_state()       -- network adapters: card (ZXNETUSB, W5300 sockets), com_port (UART, peer), virtual network (leases, sockets, activity); available=false without one
r, err = network_configure{card="zxnetusb", host_access=true, hosts="name=10.0.2.50"}  -- change [NETWORK] settings: the reply table (nil, err, reply when refused); a ZX-bus card change (zxnetusb / zxwifi) is a slot change applied by a restart (owner decision Q11: r.status "applied", r.restart.emulatorId; the other keys go to the restarted machine), else "accepted" (in place)
r = network_configure({card="zxwifi"}, {replace=true, dry_run=true})  -- the flags of slots_plug: replace (removals / an unrealistic fit), dry_run (the plan only), media
ok, err = network_configure{remote_access=false}   -- guest servers listen on 127.0.0.1 only (true, default: 0.0.0.0, the LAN can connect); alone it keeps every connection; network_state().virtual_network.listen_address
route, err = key_route("ps2")          -- where keys go: "auto" | "matrix" | "ps2" | "both"; key_route() queries
ok, err = network_configure{com_port="tcp:127.0.0.1:2323"}          -- the machine's own serial port (ZX-Evo AVR, ATM Turbo 2+ keyboard controller): none | loopback | tcp:host:port | serial:device[,baud] | espnet[,baud] | at[,firmware][,baud] (firmware esp32 | esp8266 | esp8266-at221 | esp8266-at222 for this module alone; an ESP module's baud defaults to the port's: 38400 on ATM2, else 115200); com_modem_lines=true|false; esp_chip="esp32"|"esp8266"|"esp8266-at221"|"esp8266-at222" (the Sprinter's SprinterESP takes an ESP8266 build, else esp8266-at222); isa1_peer / isa2_peer="at"|"modem[,guest port]"|"loopback"|"tcp:host:port"|"serial:device[,baud]" (Sprinter: a UART card's line; network_state().slots[n].esp shows the SprinterESP's module, .modem the ISA modem's mode / call / lines / journal); isa1_peer_b / isa2_peer_b (SprinterSerial COM2, slots[n].channel_b); modem_phonebook="5551234=host:port,..." (the numbers a Hayes modem peer dials; com_port="modem" puts one on any machine's serial port)
ok, err = network_configure{card="zxwifi", zx_wifi="espnet"}          -- cards: none | zxnetusb | zxwifi | atm2ioesp (ATM Turbo 2+ INTERNAL I/O; atm2ioesp="espnet", atm2ioesp_address="0xF0") or a list "zxnetusb,zxwifi"; zx_wifi: what the ZX-WiFi card's 16550 is wired to (default "at"); avr_firmware="ts2013" etc. (ZX-Evo, [EVO] Avr= names); kbc_firmware="v41" etc. (ATM Turbo 2+ keyboard controller, [ATM] Kbc= names; com_port is its RS-232 from v31); zifi="at" (TS-Conf / ZX-Evo TS firmware: the ZiFi board's ESP, default "none"; "at,esp8266-at222" = ESP-AT 2.2.2 on the ESP-01, "zifi-native[,s3|esp01s]" = the 2026 native firmware; network_state().zifi has the API registers and rings)
cells, err = rtc_read(0x0E, 4)      -- CMOS cells {b1, b2, ...} as the guest reads them (nil, err without a clock)
ok, err = rtc_write(0x40, {0x12, 0x34})  -- write cells like the guest (time registers set the clock)
isa = isa_state()           -- ISA slots (Sprinter): latch, window, slots[] (configured, card, summary_line, not_fitted, counters, irq_line = the IRQ line: level, driver, PIO port B bit, PIO setup, pending, reaches_cpu; the ZX-bus adapter's zx_bus = the General Sound / NeoGS behind it: cards[1].personality, .status, .cpu_addresses, .machine_reset, reset_held), pio_port_b, irq_summary; a 3C509B adds resources.id_port (#100-#1F0, its isolation state) and network_state().slots[n] its ID port, window, FIFOs, EEPROM, link state, events, summary; available=false elsewhere
v, err = isa_io_read(2, "#30A")      -- one ISA I/O cycle in slot 2 at ISA #30A (the RTL8019AS ID byte #50); isa_io_write(slot, addr, v), isa_io_peek(slot, addr)
ok, err = isa_reset()                -- one RESET DRV pulse to both slots; isa_mem_read / isa_mem_write, isa_latch(v) as well
j = isa_journal(16)                  -- the last 16 ISA accesses: entries[] (frame, t, pc, access, cpu_address, what = register name, value); event="irq" entries: line edges, PIO requests, INT acknowledged, RETI (also j.irq_events, a ring polling does not flush)
f = network_frames("isa2.eth", 8)    -- the Ethernet gateway's capture: frames[] (index, frame, direction, port, summary, hex); "" = every card
ok, err = network_inject_frame("isa2.eth", "FFFFFFFFFFFF...")   -- a frame towards the card, offered at the next frame boundary
ints = interrupts_state()   -- tracking, accepted_total, raised, accepted, retriggered, missed, missed_by_reason{di,di_halt,ei_shadow,iff1_set,nmi}, masked, latency{min,max,mean}
con = contention_state()    -- rule, switch, effective, memory_interface, io_rule, slots[4], even_m1, scorpion_turbo_logic (Scorpion), atm710_turbo_waits (ATM Turbo 2+ v7.10: active / off / contention_off), statistics (debug mode)
scr = screen_state()        -- video_mode, resolution, active_screen, active_ram_page(s), contention, flash_inverted
scv = screen_state(true)    -- + screen_0/screen_1 (z80_access, ula_display) and port_0x7FFD
mode = screen_mode()        -- picture format, memory_layout, active_ram_pages, eff7/dffd/ff77
fl  = screen_flash()        -- flash_phase, frames_until_toggle, flash_cycle_position
-- screen fields: [command-interface.md §6.6](./command-interface.md#66-screen-configuration); screen_video_state() is the former name of screen_mode()

if not fm1.available then print(fm1.description) end
for i, ch in ipairs(fm1.channels) do
  if ch.key_on then
    print(string.format("ch%d %.1f Hz alg %d", ch.index, ch.frequency_hz, ch.algorithm))
    for _, op in ipairs(ch.operators) do
      print("  " .. op.slot .. " " .. op.envelope_state .. " " .. op.attenuation_db .. " dB")
    end
  end
end
```

### Emulator Object

```lua
-- Create new emulator
emu = Emulator.new()
emu = Emulator.new("symbolic_id")

-- Initialize
success = emu:init()

-- Control
emu:reset()                -- soft: the reset button (the ZX Next restarts NextZXOS at once)
emu:reset{hard = true}     -- hard: a power cycle (the ZX Next runs its boot ROM and firmware); emu:reset(true) too
emu:pause()   -- "paused", "queued: behind <command>" (applies when it ends) or "refused: <why>"
emu:resume()
r = emu:step(false)      -- one instruction, breakpoints honored (default true skips them)
r = emu:steps(count)     -- up to N instructions; a breakpoint ends the run early
-- r = {executed, stopped, breakpoint_id, address, access}: an execution breakpoint stops
-- before its instruction, a memory / port one after it (.recipe/analysis/breakpoints-and-events.md)
emu:run_frame()          -- Run exactly one video frame
r = emu:run_frames(count [, skip_breakpoints = true])  -- N video frames on the run timeline (split-independent)
r = emu:run_tstates(count [, skip_breakpoints = true]) -- N t-states on the same timeline
-- r = {count, unit, frames_run, tstates_run, frame, t, stop = {cpu, reason = done|breakpoint|stopped, ...}, message}
-- (command-interface.md, Counted runs)

-- Registers (global functions, the bound or selected emulator)
regs = get_registers()   -- pc sp af bc de hl ix iy af_ bc_ de_ hl_ i r memptr q im iff1 iff2 halted boundary t
-- r with bit 7 as last written; memptr = the internal WZ latch; q = the flag capture register;
-- boundary = what the next INT / NMI sampling sees (none, prefix_dd, prefix_fd, int_shadow, ld_a_ir, nmi_ack);
-- t = CPU T-states since the frame's start
v = get_register("memptr")        -- any name of the register table, nil when unknown
ok = set_register("im", 2)        -- false for an unknown name or im > 2 / iff1, iff2 > 1
-- The sound card CPU (General Sound / NeoGS; "ms": the MultiSound's): the CPU name last. get_registers has
-- card_time instead of t; an unknown name or a card CPU that is not there is a script error
regs = get_registers("gs");  pc = get_register("pc", "gs");  set_register("a", 0x10, "gs")
b = mem_read(0x4000, "gs");  mem_write(0x4000, 1, "gs");  lines = disasm(-1, 8, "gs")  -- from the card's PC
w = memory_map("gs")              -- {cpu, windows = {{start, size, kind = "rom"|"ram"|"none", page, offset}, ...}}
-- Its steps: the machine runs until the card's step ends, then is paused; {ok, stop = {cpu, reason, cpu_pc, ...},
-- pc, sp, main_pc, main_sp, state}, or {ok = false, error}
r = step("gs");  r = steps(10, false, "gs");  r = stepover("gs");  r = step_out("gs")
-- Its runs to a moment (cpu "gs" by default): card cycle 120000 of the frame, its next interrupt, the host's next
-- command, the main CPU's T 30000; adds until, hit, target_cycle / target_t, card_cycle, main_t, frame (command: command)
r = card_run_to("cycle", 120000);  r = card_run_to("int");  r = card_run_to("command", 0, "gs");  r = card_run_to("main_t", 30000)
-- The CPU the front-ends show: a card shown follows the main CPU's steps of the paused machine; {cpu, follows}
c = select_cpu("gs");  c = selected_cpu();  select_cpu("main")
-- The CPUs a debugger can name now: {selected, targets = {{cpu, available, card}, ...}}
t = debug_targets()
-- cpu last on the block, page, find, assemble and breakpoint-note functions; opts.cpu on the snapshot
b = mem_read_block(0x4000, 16, "gs");  mem_write_block(0x4000, {1, 2}, "gs");  w = mem_read_word(0x4000, "gs")
v = page_read("ram", 1, 0, "gs");  i = memory_info("gs");  r = mem_find("DEADBEEF", 0, 0xFFFF, 1, 4, nil, nil, "gs")
a = assemble("ld a,1", 0x4010, true, "gs");  bp_note(id, "text", "gs");  bp_select("group:g", "disable", "gs")
s, err, code = debug_snapshot({cpu = "gs", stack = 4})   -- s.cpu == "z80", s.debug_cpu == "gs"; nil, error, code
-- A card CPU is refused (the error ends with "(code: not_supported)"): page_write*, disasm_page; snapshot pchist

-- Properties
id = emu:get_id()
sym_id = emu:get_symbolic_id()
emu:set_symbolic_id("name")
state = emu:get_state()  -- "running", "paused", "stopped"
ram = emu:ram_power_on()  -- RAM contents at creation: "random" | "zero" ([MISC] RAMPowerOn / ram_power_on)

-- Subsystems
cpu = emu:get_cpu()
mem = emu:get_memory()
debug_mgr = emu:get_debug_manager()
bp_mgr = emu:get_breakpoint_manager()

-- Cleanup
emu:release()
```

### CPU Object (Z80)

```lua
cpu = emu:get_cpu()

-- Register access
af = cpu:get_af()
cpu:set_af(0x44C4)

bc = cpu:get_bc()
cpu:set_bc(0x3F00)

-- Individual registers (16-bit pairs)
cpu:get_de()
cpu:get_hl()
cpu:get_ix()
cpu:get_iy()
cpu:get_sp()
cpu:get_pc()

-- 8-bit register access
a = cpu:get_a()
f = cpu:get_f()
b = cpu:get_b()
c = cpu:get_c()
-- etc.

-- Flags
flags = cpu:get_flags()  -- Returns table
-- flags.S, flags.Z, flags.H, flags.P, flags.N, flags.C

-- Execution
cycles = cpu:execute(instruction_count)
```

### Memory Object

```lua
mem = emu:get_memory()

-- Byte access
value = mem:read(0x8000)
mem:write(0x8000, 0x42)

-- Word access (16-bit, little-endian)
word = mem:read_word(0x8000)
mem:write_word(0x8000, 0x1234)

-- Block operations
bytes = mem:read_bytes(0x8000, 256)  -- Returns string
mem:write_bytes(0x8000, data_string)

mem:fill(0x8000, 256, 0xFF)  -- Fill with value

-- Helper to get RAM/ROM size
ram_size = mem:get_ram_size()
rom_size = mem:get_rom_size()
```

### Physical Page Access

> **Status**: ✅ Implemented (2026-01)

Access physical memory pages directly, bypassing Z80 paging. Useful for ROM patching, shadow memory inspection, and cache/misc memory access.

```lua
-- Read/write single byte from physical page
-- type: "ram", "rom", "cache", "misc"
-- page: page number (0-255 for RAM, 0-63 for ROM, etc.)
-- offset: offset within 16KB page (0-16383)
value = page_read("ram", 5, 0x100)
page_write("ram", 5, 0x100, 0xFF)

-- Block operations
data = page_read_block("rom", 2, 0, 256)    -- Read 256 bytes from ROM page 2
bytes = mem_read_bytes(0, 65536)            -- the whole CPU view as one Lua string (wraps at #FFFF)
bytes = mem_read_bytes(0x1800, 768, "ram5") -- a page window ("ram5", "rom2", "cache0"; "ram" = all RAM pages; or a region: "sprinter.vram", "neogs.ram", ...)
bytes, err = mem_read_bytes(0, 1, "ram9")   -- nil, "this machine has no page ram9"
page_write_block("ram", 7, 0x1000, data)    -- Write block to RAM page 7

-- A port write through the machine's decoder, like a CPU OUT (paging, TS-Conf registers, AY, border), without
-- breakpoints or device waits, recorded by TTD as a tool edit; paused, stopped or running
ok, err = port_out(0x13AF, 0x20)            -- TS-Conf: RAM page #20 into window 3 -> true

-- The GS debugger's twin timeline: main CPU and card CPU on one clock; the call takes the script's lease (until
-- timeline_arm(false)) that arms the histories it reads, so blocks come once the machine ran armed
tl = timeline({cpu = "gs", span = 200, recent = 32})  -- {state, armed, cpu, lanes, now {frame, t, gap_t}, recent {main, gs},
                                                      --  next, markers, density, text}
print(tl.text)                                         -- NOW, the gap, each lane's blocks (at, width T, PC, instruction)
timeline_arm(false)                                    -- release (true[, lease_ms]: take it without a read)

-- PC history: the newest instructions with their window's page; the first call starts recording
h = pc_history(16)                          -- {armed, started_now, total, capacity, entries = {{address, kind, page}, ...}}
pc_history_arm(false)                       -- stop (true: restart empty); debug_snapshot{pchist = 16} carries it too

-- Long-poll: block until the debugger snapshot's seq moves past `since` (default: now) or the timeout (ms)
w = debug_wait(snap.seq, 5000)              -- {seq, changed, state, pause = {reason, breakpoint_id, address}}
ok, err = port_out(0x7FFD, 256)             -- nil, "bad value '256' (0..#FF)"

-- Get memory configuration
info = memory_info()
-- Returns: {
--   pages = {ram_count=256, rom_count=64, cache_count=4, misc_count=4},
--   z80_banks = {{bank=0, start=0, end=16383, mapping="ROM0"}, ...}
-- }
```

**Writes during a time-travel recording.** While a TTD recording runs, every memory write (`mem_write`, `mem_write_word`, `mem_write_block`), physical page write (`page_write`, `page_write_block`) and assembler write (`assemble` with write on) records a `debugger_edit` marker, a replay barrier, and briefly pauses a running emulator for the edit, so the recording sees the change. A write by Z80 address into a ROM bank leaves the ROM unchanged, as a CPU write would. No marker is written when no recording runs.

### Breakpoints

Global functions on the bound or selected emulator (breakpoints fire while debug mode is on; what
stops where: [.recipe/analysis/breakpoints-and-events.md](../../../../.recipe/analysis/breakpoints-and-events.md)).

```lua
id = bp(0x8000)                -- execution breakpoint, returns its id (-1 when refused)
id = bp(0x8000, {to=0x80FF})   -- a range #8000-#80FF (one check per access, however many ranges)
id = bp(0x0038, {hits=50})     -- stop on the 50th hit only; '>=50' from the 50th on, '%50' every 50th
id = bp(0xC000, "ram32")       -- physical: RAM page 32, offset #0000, in whatever slot shows it ("rom3", "cache0"; "vram1" = the Sprinter's video RAM #4000-#7FFF, read / write watchpoints)
id = bp(0xC000, {page="ram32", slot_only=true})  -- only through slot 3 (#C000)
id = bp_read(0x4000)           -- memory read; the same options
id = bp_write(0x4000, {to=0x57FF})  -- memory write: the screen bitmap
id = bp_port_in(0xFE, {mask=0x00FF})  -- port IN on #FE with any high byte; options {mask=, hits=}
id = bp_port_out(0x7FFD)
id = bp_nextreg_write(0x07)    -- ZX Next: a write of NR #07 by any door; bp_nextreg_read, bp_nextreg (both)
id = bp_nextreg_write(0x40, {to=0x44, doors="copper", value=0x01, vmask=0x03, hits=">=2"})  -- options {to=, doors=, value=, vmask=, hits=}
id = bp_magic("ed_ff")         -- ZX Next: stop after the magic opcode ED FF (or "dd_01") ran
id = bp_beam(99, {hc=255})     -- ZX Next: the beam passes line 99 (the copper's counter) at pixel clock 255
id = bp_copper(12, {to=14})    -- ZX Next: the copper completes list instruction 12..14
id = bp(0x0038, {cpu="gs"})    -- the sound card CPU's (General Sound / NeoGS); bp_remove(id, "gs"), bp_list("gs") ...
                               -- cpu="ms": the MultiSound card's General Sound, the same way
id, why = bp_event("card_command", {value=0x23})  -- a GS protocol event: int, nmi, reset, page, card_command, card_data,
                               -- card_reply, dac_fetch, clock_change, dma_start, dma_done, gscfg0 (the card's), host_command,
                               -- host_data, host_reply and the ZX Next's machine events (cpu_int, cpu_nmi, esxdos_call,
                               -- divmmc_map, zxndma_start, ...: the main CPU's); cpu= defaults to the side
id = gs_on_dac_fetch(fn, {mode="sync"})  -- a card event callback (hit.arg its detail); also gs_on_command, gs_on_data,
                               -- gs_on_reply, gs_on_int, gs_on_nmi, gs_on_page, gs_on_clock_change, gs_on_dma_start,
                               -- gs_on_dma_done, gs_on_gscfg0, gs_on_port_in(port, fn), gs_on_port_out(port, fn); {cpu="ms"} the
                               -- MultiSound's
kinds = event_kinds()          -- every event kind and chip: {available, events = {{name, id, cpu, side, fires, requires,
                               -- description, value, arg}, ...}, chips = {{name, id, first, last, fitted, units,
                               -- description}, ...}}; fires / fitted: possible on this machine
id, why = bp_chipreg("ay", 7, {value=0x3F, vmask=0x3F})  -- a sound chip register write by the main CPU: ay, fm,
                               -- saa, opl4, opl4wave, dac, cbl; to= a range end, unit= one chip of the kind
bp_reset_hits(id[, cpu])       -- hit counter back to 0 and the per-hit record emptied (no id: all)
bp(0x0038, {stop=false})       -- only counts its hits, never stops (bp, bp_read, bp_write, bp_port_in/out)
bp(0x0038, {stop=false, hit_log=100, hit_log_keep="last"})  -- ... and records the newest 100 hits (default the first
                               -- 1000; 0 none)
bp_hits(id)                    -- the hit count; -1 for an unknown id
r = bp_hit_log(id, {cpu=, from=, limit=})  -- the per-hit record, as GET .../breakpoints/{bp_id}/hits: r.hit_count,
                               -- r.log {capacity, keep, total, stored, dropped, oldest}, r.hits[i] {index, hit,
                               -- frame, t, pc, address, value, kind, cpu_time}, r.more / r.next_from
bp_remove(id); bp_clear()
bp_enable(id); bp_disable(id)
bp_note(id, "main loop")       -- annotation (empty clears); false for an unknown id
id, why = bp_write(0x5C78, {condition = "VAL == 0"})  -- a condition (any bp / bp_read / bp_write / bp_port_*; dialect = "c");
                               -- refused: -1 and the reason
ok, why = bp_condition(id, "VAL == 80")  -- change it ("" clears): true, or false and the reason (the old one stays)
bp_group(id, "game")           -- group, created on use; switched on / off together (CLI bpgroup)
id = bp_key("space")           -- keyboard: the first keyboard read that sees SPACE go down; {on="release"|"both", hits=, group=, note=}; "any"
bp_select("group:game", "disable")  -- a selection (all, an id, a kind, group:<name>): enable | disable | toggle | remove
                               -- -> {select, selected, changed, active}; a refusal: ok = false, error
bp_groups()                    -- {ok, instance, groups = {{name, total, active, ids}, ...}}
doc = bp_export()              -- every CPU's user breakpoints as the JSON document (a table); {cpu=, select=} keeps to
bp_export("bps.json")          -- one CPU / a selection; a path writes the file -> {ok, path, count}
r = bp_import(doc)             -- a table, JSON text or a path; {replace=true, cpu=, select=}: all or nothing ->
                               -- {ok, imported, removed, skipped, ids}; refused: ok = false, code, errors {{index, code, message}}
trace("opcode", "start")       -- profilers and traces (tracecontrol): opcode, memory, calltrace, coverage, porttrace,
trace("audio", "start", {seconds = 2, source = "ay1"})  -- gsporttrace, pchist, aylog, audio, all; start | stop | toggle |
                               -- pause | resume | pause_toggle | clear | status -> {name, state, can_pause}
analyzer_list(); analyzer_enable("trdos"); analyzer_disable("trdos"); analyzer_active("trdos")
n = bp_count()
print(bp_list())               -- the text table: range "to 0x80FF", "in ram32", "mask 0x00FF", "hits >=50", "(hit 12x)"
st = bp_status()               -- the last hit: {valid, id, type, address, access, active, note, group, hit_count, page = {kind, page}}
                               -- with a condition also condition, match_count (every match), condition_error
```

### Analyzer Management

```lua
-- List registered analyzers
local names = analyzer_list()  -- → {"trdos"}

-- Enable/disable analyzer
analyzer_enable("trdos")   -- → true
analyzer_disable("trdos")  -- → true

-- Get analyzer status
local status = analyzer_status("trdos")
-- status.enabled = true
-- status.state = "IN_TRDOS"
-- status.event_count = 42

-- Get captured events (optional limit parameter)
local events = analyzer_events("trdos", 50)
-- → {"[0001234] TR-DOS Entry (PC=$3D00)", ...}

-- Clear analyzer events
analyzer_clear("trdos")
```

**TRDOSAnalyzer States:**
- `IDLE` - Not in TR-DOS ROM
- `IN_TRDOS` - In TR-DOS ROM but not executing command
- `IN_COMMAND` - Executing TR-DOS command
- `IN_SECTOR_OP` - Sector read/write in progress
- `IN_CUSTOM` - Custom sector operation

### Debug Commands (Direct Methods)

> **Status**: ✅ Implemented (2026-01)

The `Emulator` object exposes these debug methods directly:

```lua
-- Breakpoint Status (Last Triggered)
local status = emu:bp_status()  -- Returns table with type-specific fields:
-- Memory: {valid=bool, id=int, type='memory', address=int,
--          execute=bool, read=bool, write=bool, active=bool, note=str, group=str}
-- Port:   {valid=bool, id=int, type='port', address=int,
--          in_=bool, out=bool, active=bool, note=str, group=str}
emu:bp_clear_last()  -- Clear last triggered breakpoint ID

-- Disassembly
local lines = disasm()                   -- Disassemble from PC (default 10 lines)
local lines = disasm(0x8000, 20)         -- Disassemble from address, count
local lines = disasm(0x8000, 20, 8)      -- 8 rows above the address first (the virtual window's backward sync)
local lines = disasm_page("rom", 2, 0, 20)   -- Disassemble physical ROM page (e.g., TR-DOS)
local lines = disasm_page("ram", 5, 0x100, 10)  -- Disassemble physical RAM page
-- Returns: table with entries: {offset, bytes, mnemonic, size, label,
--          target/targetLabel (jumps and calls), displacement/effectiveAddress/effectiveAddressLabel (IX/IY+d)}
-- Mnemonics print both label and address when a label exists at the target: 'call TEST_ROUTINE (#8010)'

-- Debug Mode (via feature manager)
emu:feature_set("debugmode", true)   -- Enable debug mode
emu:feature_set("debugmode", false)  -- Disable debug mode
local enabled = emu:feature_get("debugmode")
```

> [!NOTE]
> Memory counters and watches: `memory_counters`, `memory_counter`, `memory_watch_*` (see Memory Profiler below). The call trace (`calltrace`) is available via CLI and WebAPI.

### Opcode Profiler

> **Status**: ✅ Implemented (2026-01)

Track Z80 opcode execution statistics and capture execution traces for crash forensics.

```lua
-- Session control
profiler_start()    -- Enable feature, clear data, start capture
profiler_stop()     -- Stop capture (data preserved)
profiler_pause()    -- Pause capture (retain data)
profiler_resume()   -- Resume paused capture
profiler_clear()    -- Clear all profiler data

-- Status query
local status = profiler_status()
-- status.feature_enabled = true
-- status.capturing = true
-- status.session_state = "capturing"  -- "stopped", "capturing", "paused"
-- status.total_executions = 15234567
-- status.trace_size = 10000
-- status.trace_capacity = 10000

-- Get opcode execution counters (optional limit parameter, default 100)
local counters = profiler_counters(100)
-- Each entry: {prefix=0, opcode=126, count=2156789, mnemonic="LD A,(HL)"}

-- Get recent execution trace (for crash forensics)
local trace = profiler_trace(500)
-- Each entry: {pc=0x1234, prefix=0, opcode=0x7E, flags=0x44, a=0x42, frame=1200, tstate=45000}
```

### Memory Profiler

> **Status**: ✅ Implemented (2026-01)

Track memory access patterns across all physical memory pages (RAM/ROM/Cache).

```lua
-- Session control (tracecontrol): trace("memory", "start"), also stop / pause / resume / clear / status
trace("memory", "start")

-- Per-address counters (MemoryCounters, docs/emulator/design/debugger/memory-counters.md): a table or nil, error
local hot = memory_counters{space = "cpu", view = "top", kinds = "x", limit = 16}
for _, cell in ipairs(hot.cells) do            -- cell = {address, reads, writes, executes}
    print(string.format("%04X r=%d w=%d x=%d", cell[1], cell[2], cell[3], cell[4]))
end
local banks = memory_counters{space = "phys", view = "top", kinds = "w"}   -- cell[1] // 0x4000 = absolute page
local cells = memory_counters{addresses = "0x5C00,0x5C08,0x8000-0x800F"}  -- or a table of addresses
local r, w, x = memory_counter(0x5C08)          -- one cell; memory_counter(0x1C08, "ram5")

-- Watches (MemoryWatch): true or nil, error
memory_watch_add("sysvars", 0x5C00, 0xC0, {callers = true})
memory_watch_port("kempston", 0x1F, 0x00FF, {values = true})   -- every port with low byte 0x1F
for _, watch in ipairs(memory_watches()) do     -- {name, kind, start, length / port, mask, reads, writes, executes, callers, values}
    print(watch.name, watch.reads, watch.writes)
end
memory_watch_remove("sysvars")
memory_watch_clear()
```

### Call Trace Profiler

> **Status**: ✅ Implemented (2026-01)

Track CPU control flow events (CALL, RET, JP, JR, RST, etc.).

```lua
-- Session control
calltrace_profiler_start()    -- Enable feature, start capture
calltrace_profiler_stop()     -- Stop capture
calltrace_profiler_pause()    -- Pause capture (retain data)
calltrace_profiler_resume()   -- Resume paused capture
calltrace_profiler_clear()    -- Clear all data

-- Status query
local status = calltrace_profiler_status()
-- status.feature_enabled, status.capturing, status.session_state
-- status.entry_count, status.buffer_capacity

-- Data retrieval
local entries = calltrace_profiler_entries(100)  -- Get trace entries
local stats = calltrace_profiler_stats()    -- Get call/return statistics
```

### Unified Profiler Control

> **Status**: ✅ Implemented (2026-01)

Control all profilers (opcode, memory, calltrace) simultaneously.

```lua
-- Start all profilers (enables features automatically)
profilers_start_all()

-- Pause all profilers (retain data)
profilers_pause_all()

-- Resume all paused profilers
profilers_resume_all()

-- Stop all profilers
profilers_stop_all()

-- Clear all profiler data
profilers_clear_all()

-- Get status of all profilers
local status = profilers_status_all()
-- status.opcode.session_state = "capturing"
-- status.opcode.total_executions = 15234567
-- status.memory.session_state = "capturing"
-- status.calltrace.session_state = "capturing"
-- status.calltrace.entry_count = 450
```

### RZX Playback

Play RZX input recordings: the start snapshot loads, then every `IN` returns the recorded value and the interrupts follow the recording until its end, a desync (strict mode) or `rzx_stop()`; the machine then runs live. Terms and conventions: [command-interface.md §12](./command-interface.md#12-rzx-playback-and-recording).

| Function | Returns | Description |
| :--- | :--- | :--- |
| `rzx_play(path [, options])` | table `{ok, error, message, emulator_id, model_switched, model, required_model, summary}` | Play a recording. `options`: `desync_mode` (`"strict"` / `"tolerant"`), `ei_short_frame_blocks_int`, `ld_air_parity_quirk`, `ignore_later_snapshots`, `switch_model` (default `true`). The model switches only when the interpreter follows the selected machine; an interpreter bound to one machine gets `error = "model_mismatch"` and `required_model` instead (its machine is never replaced under it). |
| `rzx_seek(frame)` | `ok, reason` | Move to the boundary after `frame` frames (back through keyframes, forward by playing on). |
| `rzx_record(path)` | `ok, path_or_reason` | Record from the machine's state now into `path` (§12); `rzx_stop()`, a reset or a snapshot load writes it. |
| `rzx_stop()` | boolean | Stop the recording (`true`: written) or the playback; `false` when nothing ran. |
| `rzx_status()` | table | `loaded`, `active`, `summary`, `path`, `creator`, `state` (`playing` / `finished` / `desynced` / `stopped`), `frame`, `total_frames`, `block`, `blocks`, `interrupts`, `desyncs`, `drift`, `max_drift`, `snapshots_applied`, `keyframes`, `keyframe_bytes`, `reason`, `first_desync` `{kind, frame, expected, actual, pc}`; `recording`, and after a recording `record_path`, `record_frames`, `record_summary`. |

`snapshot_load("game.rzx")` plays a recording on the machine as it is. `snapshot_load(path [, commit | {commit = name, switch_model = bool}])` returns `ok, reason, emulator_id`: a TS-Conf program (`.spg`) on another model switches the machine to TS-Conf first unless `switch_model = false` (`emulator_id` is then the new instance). An `.szx` of another model, or a `.z80` / `.sna` the machine cannot hold (a 128K file on a 48K), switches with `switch_model = true` (or `[SNAPSHOT] SwitchModel=1` in the configuration) and is refused with the machine it needs otherwise. A script bound to one machine never switches: such a file is refused with the reason.

```lua
local r = rzx_play("games/ericfloaters.rzx", {desync_mode = "tolerant"})
if not r.ok then print(r.message) end
run_frames(500)
print(rzx_status().summary)   -- playing frame 500 / 32315 (1.5%), block 1 / 1, 0 desyncs
```

### Machine State Transfer

`transfer_state{...}` moves this machine's running state (the selected one, or the machine the interpreter is bound to)
into another instance, in memory - the verb of every plane (`StateTransferControl`; WebAPI `POST
/emulator/{id}/snapshot/transfer`, CLI `snapshot transfer`, [automation.md](../../../features/automation.md#machine-state-transfer)).

| Key | Meaning |
|:--|:--|
| `to` | an existing instance (id) |
| `model`, `ram_size`, `symbolic_id` | or a new instance of that model (RAM in KB, default the model's) |
| `check` | with `to`: only report what would move, nothing changes |
| `keep_frame_position` | keep the in-frame position when both models share the frame geometry (default `true`) |
| `start` | new instance: start it (default: when this machine runs and is not paused) |

It returns the WebAPI's report as a table - `ok`, `mode` (`"clone"` / `"cross-model"`), `reason`, `items`
(`{name, status, detail}`, status `copied` / `dropped` / `refused` / `note`), `copied`, `dropped`, `refused`,
`summary`, `source_id`, `target_id`, `created`, `state`, `model`, `ram_kb` - with `ok = false` for a refused transfer
(nothing changed). Without a report (no such target, the machine state coordinator refuses, a bad request) it returns
`nil, "<error>: <message>"`.

```lua
local r = transfer_state{to = other_id, check = true}
if r.ok then r = transfer_state{to = other_id} end
print(r.summary)
local fork = transfer_state{model = "PENTAGON", ram_size = 512}
print(fork.target_id, fork.mode, fork.copied, fork.dropped)
```

### Time-Travel Debugging

The TTD functions are **global functions** (like the mouse functions), not methods on the emulator object. They act on the bound emulator, or on the selected one when the script is not bound to an instance. Bindings: `core/automation/lua/src/emulator/lua_emulator.h`. Command semantics and background: [command-interface.md §8](./command-interface.md#8-time-travel-debugging-ttd).

**Session rules** — read [command-interface.md → TTD Session Rules](./command-interface.md#ttd-session-rules). In short: states are `idle`, `recording`, `detached`; seek/step/find-last/reverse functions are refused while recording (`ttd_seek` returns `reached = false` and `error` = the reason, the boolean functions return `false`), so call `ttd_stop()` first; a seek or a step leaves the machine paused at the target, and `ttd_resume()` runs it again (the same on every surface); `ttd_start()` switches the `timetravel` feature on by itself; while recording (a snapshot load is part of the recording), `ttd_invalidate`, `ttd_set_journal_enabled` are refused (a tape / disk / media change is an event of the recording at the next frame boundary, the others end the session) and return `false, reason`; on a stopped session loads, disk create, ROM reload, a host speed change and `ttd_invalidate()` drop the history, while a reset keeps it; `feature_set` switching `timetravel` / `debugmode` off stops the recording cleanly (history kept, `last_stop_reason` in `ttd_status()`); while recording, the host speed is locked to 1x and turbo / fast tape / turbo tape / fast disk are off; `tinframe` counts T-states at the machine's top CPU clock (plain T-states without a hardware turbo, ×2 on Scorpion/ATM Turbo 2+, ×4 on ZX-Evo - see Time in the session rules).

```lua
local ok, reason = tape_load("game.tap")
if not ok then print(reason) end   -- a refused call returns false and the reason
```

Unlike the WebAPI, the Lua functions do not pause the emulator for you: pause it before browsing history. Errors never raise; they come back as `false` (plus a reason for a TTD refusal), an empty table, or a table with an `error` string. When the build has no TTD engine every function returns `false` / an empty or `error` table.

**Session lifecycle:**

```lua
ttd_start()                  --> bool   -- keeps the ttd_set_journal_enabled choice (off by default)
ttd_start(true)              --> bool   -- also record the write journal
ttd_start(false, true, 2)    --> bool   -- the black box: the last 2 minutes (default 5), turbo free
ttd_set_journal_enabled(b)   --> ok, reason  -- switch the write journal at any moment, also while recording
                                       --   (each on-off span is a segment; status.write_journal_segments)
ttd_build_journal([from_frame], [to_frame])  --> {ok, error, cancelled, frames_built, frames_covered,
                                       --   frames_refused, records}: build it by replaying frames from..to
                                       --   (default: the whole session), about 2-4 ms per frame; not while recording
ttd_cancel_journal_build()   --> {cancelled}  -- stop a build that runs (another thread's call)
ttd_set_history_limit(frames, bytes)   --> frames, bytes  -- keep only the newest history in memory
                                       --   (0 = no limit, nil keeps a value; status: history_* fields;
                                       --   with a recording folder the rest stays seekable on disk:
                                       --   evicted_to_disk_*, read_back_* fields; without one it is released)
ttd_get_journal_enabled()    --> bool
ttd_stop()                             -- stop recording, keep history
ttd_invalidate([reason])               -- drop all history (default reason "lua invalidate")
```

**Status:**

```lua
local status = ttd_status()
-- status.ttd_available         = true
-- status.state                 = "idle"   -- idle | recording | detached
--
-- Provenance: recorded here, or opened from a file?
-- status.loaded_from_file      = true
-- status.source_path           = "/sessions/bug-1274.ttd"
-- status.captured_at_unix_ms   = 1755712345678  -- 0 for a live recording
--
-- Machine
-- status.model_id              = 0
-- status.model_ram_pages       = 8    -- BOUND, not a count (48K reports 6)
-- status.machine               = { model = "PENTAGON", model_id, ram_page_bound, rom_signature = "0x...",
--                                  peripheral_mask, peripherals = { "betadisk", ... }, not_recorded = { "gs-lw" } or {},
--                                  general_sound = "none"|"z80"|"lw"|"ngs", turbo_sound = "none"|"turbosound"|"tsfm" }
--                                  -- the recorded machine; nil while there is no session
-- status.recorded_by           = "emu-..."  -- the instance that recorded a loaded file; nil for a live one
--
-- Timeline
-- status.session_start_frame   = 98
-- status.current_end_frame     = 397
-- status.checkpoint_count      = 301
--
-- Sections
-- status.write_journal_enabled = true
-- status.write_journal_complete = true  -- one span over the whole session
-- status.write_journal_segments = { {from_frame = 98, from_tinframe = 4, to_frame = 397, to_tinframe = 11} }
--                                       -- the spans it covers; outside them a write search replays one frame
-- status.bookmark_count        = 2
-- status.write_journal_records = 729025
-- status.write_journal_bytes   = 8748300
-- status.coverage_index_frames = 300  -- 0 => reverse queries replay instead
-- status.coverage_index_bytes  = 13926
-- status.input_event_count     = 10
-- status.external_event_count  = 0
-- status.input_history_complete = true
-- status.port_journal_active   = true   -- replay needs no media or host device
-- status.port_journal_off_reason = nil  -- set when off (e.g. NeoGS in the GS slot)
-- status.port_read_count       = 8225
-- status.port_write_count      = 15520
-- status.port_journal_bytes    = 9234
-- status.port_replay_value_mismatches = 0  -- > 0: a device answered otherwise on replay
-- status.port_replay_divergences = 0     -- > 0: execution left the recording
--
-- Memory
-- status.page_store_bytes         = 40960
-- status.page_store_used_bytes    = 665600
-- status.baseline_frames_captured = 2159
-- status.session_heap_bytes       = 1043968
--
-- status.last_drop_reason         = "snapshot-load"  -- "" until a history is dropped
-- status.unavailable_reason       = nil  -- set when this machine has no time travel (a ZX-Poly member)
```

`source_path` is filled by `ttd_load` (the path it was given).

**Navigation:**

```lua
ttd_seek(4823)                   -- frame 4823's end (state and picture of {4824, 0})
ttd_seek(4823, 14982)            -- seek to (frame, tinframe); ttd_seek(4823, 0) is the frame's start
-- --> { reached = true, arrived_at = {frame = 4823, tinframe = 14982},
--       halt_reason = "target",          -- "target" | "external_event" | "out_of_range"
--       blocking_marker = {frame, tinframe, kind, reason},  -- only for external_event
--       state = "detached",
--       check = {status = "exact", message = "", issues = {}} }  -- "not_bit_exact": other settings or a
--                                         -- medium written since, each issue {kind, severity, device, detail}
-- ttd_status() carries check while detached (the boolean step functions: read it there)
-- The machine stays paused at the target; ttd_resume() records again and runs it.
-- While recording: { reached = false, ok = false, error = "<why>" }

ttd_step_back()                  --> bool  -- one frame back (same position inside the frame)
ttd_step_forward()               --> bool  -- one frame forward, inside recorded history
ttd_step_instruction_back()      --> bool
ttd_step_instruction_forward()   --> bool

ttd_resume()                     --> bool  -- record again from the exact current position (frame and tinframe)
ttd_resume(4823, 0)              --> bool  -- ...or from (frame, tinframe; tinframe defaults to 0); a new branch forks there, the old future stays
                                            -- fails from idle: seek first

ttd_position()   -- current, session_end, first_frame, history, state, paused, fps; never parks the machine
-- --> { current = {frame, tinframe}, session_end = {frame, tinframe} }
```

**Reverse execution:**

```lua
ttd_reverse_step()               --> bool  -- one instruction back
ttd_reverse_step(10)             --> bool  -- ten instructions back
ttd_reverse_step_tstates(5000)   --> bool  -- back 5000 t-states (nearest instruction start)
ttd_reverse_step_scanlines(2)    --> bool  -- back 2 scanlines of the machine (t_line each)
ttd_reverse_step_over()          --> bool  -- back over a routine when the instruction before is its return,
                                          --    otherwise one instruction back (the debuggers' Shift+F8)

local r = ttd_reverse_continue({0x8000, 0x8010})
-- --> { matched = true, pc = 0x8000, frame = 4700, tinframe = 812 }
--     frame/tinframe are present only when matched.
--     A replay barrier met on the way adds
--     blocked_by_marker = {kind, reason, frame, tinframe}  (as the WebAPI does)
--     covered_from, covered_from_tinframe, covered_to, covered_to_tinframe:
--     the searched span (command-interface.md -> Search window)

-- Options (second table): phys_page (0..255 or "rom"), all, limit, before_frame / before_tin or before (machine T),
-- from_frame. all = true: every hit newest first, the machine stays
local hits = ttd_reverse_continue({0xC000}, { phys_page = 3, all = true, limit = 500 })

-- On a sound card's CPU ("gs" / "neogs", "ms" / "multisound"; command-interface.md -> TTD on a sound card's CPU):
-- each answers the TTDControl reply as a table: cpu, status, reached, from, target, card, frame, tinframe, ...
ttd_card_seek("gs", 123456)          --> the card at its instruction count 123456; the main CPU follows by replay
ttd_card_step("gs", -5)              --> 5 card instructions back (positive n: forward; default 1)
ttd_card_step_over("gs")             --> the card's step over through the history (as a live card step would go;
                                     --    its breakpoints end it first: breakpoint = {...}; history_end = true:
                                     --    not ended in the history, the card at its end; at the end: "at_end")
ttd_card_step_out("gs")              --> the card's step out through the history (the same reply)
ttd_card_run_to_cursor("gs", 0x4020) --> the card's run to the cursor through the history: its next instruction at
                                     --    #4020 (hit = true, cursor); its breakpoints first (hit = false); not
                                     --    reached (in the history or in max_frames, the 3rd argument, default
                                     --    1000): reached = false, status "no_hit", nothing moved
ttd_card_reverse_step_over("gs")     --> one card instruction back, or past a whole card routine to its CALL / RST
                                     --    when that instruction is its return: over_call, skipped, text
ttd_card_reverse_continue("gs", 200) --> back to the card's previous breakpoint hit, at most 200 frames searched;
                                     --    breakpoint = {id, kind, address}; status "no_hit" / "no_breakpoints"
ttd_card_position("gs")              --> { cpu, known, instruction, pc, card_position, caught_up,
                                     --    main = {frame, tinframe, pc, t_offset, inside} }; nil: no such card
ttd_card_position()                  --> every card CPU (an array)
-- A bad request (unknown cpu) answers { ok = false, error = "..." }
-- --> { hits = { {frame, tinframe, t, pc, phys_page}, ... }, count, truncated, next_before, ... }
-- first_per_pc = true: one hit per PC (its newest), the walk ends once each has one; pcs_without_hit names the rest
local last = ttd_reverse_continue({0x8200, 0x9A10, 0xC000}, { first_per_pc = true })
-- condition: only hits where a breakpoint condition holds at the instruction's start
local hit = ttd_reverse_continue({0x8200}, { condition = "A == 5 && M(#5C78) > 3" })
```

**Reverse search:**

```lua
-- Positional form: addr, access, value, pc_from, pc_to, before_frame, before_tin,
--                  phys_page, addr_from, addr_to, space
local r = ttd_find_last(0x5800, "write")
-- Not while recording, and the access must be write, read, execute or io:
-- otherwise { found = false, ok = false, error = "<why>" }

-- Table form (snake_case or camelCase keys: addr_from/addrFrom, pc_from/pcFrom, phys_page/physPage):
local r2 = ttd_find_last{
    addr_from = 0x4000,        -- or addr = 0x5800 for one address
    addr_to   = 0x8000,
    access    = "write",       -- "write" (default) | "read" | "execute" | "io"
    value     = 0x07,
    pc_from   = 0x4000,        -- pc_to defaults to 0xFFFF
    pc_to     = 0x8000,
    before_frame = 4823,       -- search at or before this point (default: current position)
    before_tin = 0,
    phys_page = 5              -- 0..255 or "rom": one physical RAM page
}
-- Every write that changed the byte, newest first, with the byte it replaced (table form); the machine stays
local changes = ttd_find_last{ addr = 0x5B00, changes_only = true, all = true, limit = 500 }
-- --> { hits = { {frame, tinframe, t, pc, value, old_value, ...}, ... }, count, truncated, next_before }
--     more keys: before (machine T), from_frame
-- The Sprinter's video RAM / fast RAM: space = "vram" | "cache" (table form), addr = an offset in it
local v = ttd_find_last{ addr = 0x4805, space = "vram" }
-- --> { found = true, pc, space = "vram", offset = 0x4805, phys_page = nil, ... }
-- --> { found = false }  (no match)  or
--     { found = true, frame, tinframe, pc, value, phys_page, access }  or
--     { found = false, blocked = true, marker_frame, marker_tinframe,
--       marker_kind, marker_reason }  (a replay barrier stopped the search first)
--     phys_page is absent (nil) for ROM / no RAM page.
--     Every answer also carries covered_from / covered_from_tinframe /
--     covered_to / covered_to_tinframe: the part of history searched.
--     For writes the write journal answers when it holds every write of the session;
--     otherwise the search replays history (see command-interface.md "When the write journal answers").
```

**When did the program ... (port events):** `ttd_port_events(event, [arg], [options])` searches the port journals - every IN and OUT with its time and PC - without replay. Events, arguments and options: [command-interface.md → Port events](./command-interface.md).

Output below is from the recorded fixture `testdata/ttd/port-journals/engine/dizzyx.ttd` (Dizzy X):

```lua
local r = ttd_port_events("key", "space")          -- when the game saw SPACE pressed
-- r.ok = true, r.count = 1, r.truncated = false, r.scanned = 7905, r.direction = "in"
-- r.hits[1] = { index = 6082, frame = 430, tinframe = 7824, port = 0x7FFE, value = 0xFE, pc = 0x72B2 }

local w = ttd_port_events("ay-write", 7, { limit = 3 })
-- w.count = 3, w.truncated = true; w.hits[1]: frame 50, tinframe 9202, pc 0xD86E, value 0x18, ay_register 7

local f = ttd_port_events("key", "q", { file = "testdata/ttd/port-journals/engine/dizzyx.ttd" })
-- a saved session, searched without loading it: f.hits[1].frame = 365

local j = ttd_port_events("in", nil, { port = 0x1F, port_mask = 0xFF, match = "any-set", value_mask = 0x1F })
-- Kempston joystick reads with a direction or fire down
if not j.ok then print(j.error) end                 -- no journals, recording running, bad option
```

**Markers and bookmarks:**

```lua
for _, m in ipairs(ttd_markers()) do        -- replay barriers
    print(m.frame, m.tinframe, m.kind, m.reason)
end   -- kind: tape_control | disk_write | debugger_edit | other
      -- (hardware_reset is a reserved kind, never written: a reset stops the recording instead)

ttd_bookmark_add("before crash")            -- at the current position
ttd_bookmark_add("umt entry", 4823, 14982)  -- at (frame, tinframe)
ttd_bookmark_add("lives", 212, 31540, {note = "the life counter drops", tags = {"lives"}, watch = {"#A13C"}})
ttd_bookmark_add("here", {note = "...", context = false})  -- the options table may stand in for the frame
-- --> { added = true, label, frame, tinframe, bookmark, text }  or  { added = false, error = "..." }
-- bookmark.context = { pc, sp, af, ..., instruction, text } taken once (another moment: one silent seek)
for _, bm in ipairs(ttd_bookmarks()) do     -- time-sorted; ttd_bookmarks("lives"): one tag
    print(bm.frame, bm.tinframe, bm.label, bm.note)
end
ttd_bookmark_note("lives", {note = "only on contact", append = true, add_tags = {"enemy"}})
-- also tags = {...}, remove_tags = {...}, rename = "..."; --> { updated = true, bookmark, text } or { updated = false, error }
local e = ttd_bookmark_export{format = "markdown", tag = "lives", title = "Green Beret"}   -- or "profile", "json"
print(e.text)                               -- path = "..." writes it too: e.path, e.bytes
ttd_bookmark_delete("before crash")        --> bool
ttd_seek_bookmark("umt entry")
-- --> same table as ttd_seek (blocking_marker included when a marker stops it)
--     plus bookmark = "umt entry" (error = "..." for an unknown label)
```

Bookmarks are advisory and never stop a seek; markers do.

**Branches** (a resume in the past records on a new branch, named by its time from the trunk start such as
`+00:01:25.150`, and the old future stays on the parent; the first history is the
`trunk`, id 0; a branch is named by its id, its GUID or its name):

```lua
local b = ttd_branches()                    -- or ttd_branches{scope = "lineage", tag = "boss", pinned = true, limit = 20, offset = 0}
-- more filters: run = "r1", created_by = "lua", name_prefix = "p", min_length = 5, max_length = 100,
--   created_after = <unix s>, created_before = <unix s>
-- --> { branches = { {id, guid, name, parent, fork = {frame, tinframe} | nil, ["end"] = {...}, length, created_by,
--       reason, tags, note, pinned, children, active, on_lineage}, ... }, total, count, active, viewed,
--       lineage = { {branch, from = {frame, tinframe}}, ... }, text }   (no branches: an empty list)
for _, br in ipairs(b.branches) do print(br.id, br.name, br.length, br.active) end
ttd_branch_switch("+00:00:25.150")               -- at its end; ttd_branch_switch(1, 4830, 0): a moment on it
-- --> { switched = true, branch, arrived_at, state, check, text }  or  { switched = false, error = "..." }
ttd_branch_switch_to("previous")            -- the branch left last (again: further back); "next_sibling" / "prev_sibling":
-- the next / previous branch at the nearest fork (the reply adds fork_frame, siblings); error for another word
ttd_branch_update("+00:00:25.150", {name = "boss fight", note = "...", add_tags = {"boss"}, pinned = true})
-- also tags = {...} (replace), remove_tags = {...}, color = 0..31 or "none" (the tag palette's index, as a bookmark's);
-- kept on disk at once; --> { updated = true, branch, text } or { updated = false, error }
ttd_branch_delete("boss fight", true)       -- force: pinned ones too; its descendants go with it
-- --> { deleted = true, removed = {ids}, removed_names = {...}, text }  or  { deleted = false, error = "..." }
ttd_branch_info("probe")                    -- --> {branch, children, ancestors, files, file_bytes, folder, active, text}
-- An explicit branch that stays while empty; with run_frames a what-if probe in one call (created_by "lua"):
local p = ttd_branch_create{name = "probe", frame = 4823, run = "r1", run_frames = 50,
                            input = {"0:a", "10:caps+5:4"}, read = {"#5C00:16"}, go_back = true}
-- input: "frame:key[+key][:hold|:down|:up]" from the branch start (hold default 2 frames, 1..1000), "5:joy.fire:down",
-- "9:release_all"; read: "addr[:len]"; poke = {"#8100=5"} and regs = {"a=1"} change the branch first (tool edits)
-- --> {created, branch, parent, at, ran_frames, aborted, end, reads = {{address, length, bytes, hex}}, returned_to,
--      media, state, text}  or  {created = false, error = "..."}  (media = "ask": needs_decision with the media)
ttd_branch_prune{run = "r1"}                -- a dry run: {dry_run, would_delete, kept, frames, file_bytes, text}
ttd_branch_prune{run = "r1", dry_run = false}   -- deletes; the active lineage and pinned ones stay (kept, with why)
```

**Sessions on disk:**

```lua
ttd_dump("/tmp/session.ttd")               --> true; every branch
ttd_dump("/tmp/line.ttd", true)            --> true; only the active branch's lineage, one linear history
-- A failure: false and the reason, the system's words ("... cannot create: Permission denied"; "disk full" only
-- for a full disk); the partial file (<path>.partial) is removed and a file already under the name stays
local ok, why = ttd_dump("/no/such/folder/s.ttd")   --> false, "Cannot open file: ... No such file or directory)"
ttd_load("/tmp/session.ttd")
-- --> { ok = true, checkpoint_count, session_start_frame, current_end_frame }
--     or { ok = false, error = "..." }  (e.g. recorded on a different model: both model ids named)
-- After a load the session is idle: use ttd_seek to position the emulator.

ttd_file_info("/tmp/session.ttd")
-- A .ttd file read without loading it (headers only, no emulator needed):
-- --> { ok = true, path, file_bytes, schema_version, flags, captured_at_unix_ms, recorded_by,
--       session_state, session_start_frame, session_end_frame, checkpoint_count, page_slot_count,
--       sections = { write_journal, coverage_index, input_journal, port_journals, ... },
--       machine = { model, general_sound, turbo_sound, peripherals, rom_signature, ... },
--       peripherals_from_header }
--     or { ok = false, path, error = "..." }
-- Provision the machine it needs first: its model, its General Sound card (machine.general_sound).

-- Frames from..to as a lossless clip in a directory (final picture, plane B when zxdlss
-- is on, frame meta), one call instead of a seek and a capture per frame; not while recording
ttd_export_clip(1200, 1500, "/tmp/clip")         --> {ok, frames, bytes, planeb, width, height, seconds, path}
ttd_export_clip(1200, 1500, "/tmp/clip", 250)    -- 250 frames per zstd chunk (default 500)
-- failure: {ok = false, error = "<why>"}
```

**Coverage index queries:**

```lua
local probe = ttd_coverage_probe{frame = 100, kind = "executed", addr_from = 0x0038, addr_to = 0x0040}
-- { frame = 100, kind = "executed", touched = true, index_available = true }
-- Frames outside the covered window: index_available = false, touched = false

local scan = ttd_coverage_scan{kind = "executed", addr_from = 0x0038, addr_to = 0x0040,
                               from_frame = 1, to_frame = 200, limit = 200}
-- { kind = "executed", frames = {18, 19, 20}, first_match = 18, last_match = 20,
--   matching_frames = 3, scanned_frames = 183, truncated = false,
--   covered_from = 18, covered_to = 197, index_available = true }

-- order = "newest": the newest matches first; ranges = true: runs {from, to}; a cut list carries next_from_frame
-- (oldest order) or next_to_frame (newest); exact = false without phys_page (the offset matched on every page)
local runs = ttd_coverage_scan{kind = "executed", addr_from = 0x8200, addr_to = 0x8200, phys_page = 2,
                               order = "newest", ranges = true, limit = 50}

-- The Sprinter's video RAM by its own offsets (space = "vram" / "cache": inside one 16 KB page)
local written = ttd_coverage_scan{kind = "written", space = "vram", addr_from = 0x4805, addr_to = 0x4805}

-- Rare code in one call: addresses executed in at most max_frames frames, as blocks with those frames
local rare = ttd_coverage_rare{max_frames = 2, addr_from = 0x8000, addr_to = 0xFFFF, limit = 50}
-- { rare_keys = 41, distinct_keys = 2310, rare_blocks = 6, truncated = false,
--   blocks = { {addr_from = "0x9A10", addr_to = "0x9A2C", phys_page = 2, page_offset_from = "0x1A10", ...,
--               keys = 11, frame_count = 1, frames = {1834}}, ... } }

-- In which frames did a game profile's probes fire: a replay of the window, the machine put back
local probes = ttd_probe_frames({{probe = "exec", address = 0x8A14},
                                 {probe = "write", address = 0x5F20, ["if"] = "VAL < MDT"}}, {from_frame = 100})
-- { from_frame = 100, to_frame = 2400, replayed_frames = 2301, pruned_frames = 0, truncated = false,
--   probes = { {probe = "exec", address = "0x8A14", frame_count = 14, hit_count = 14, frames = {120, 388, ...},
--               hits = {1, 1, ...}}, ... } }
-- One probe: ttd_probe_frames{probe = "port-out", address = 0xFE, port_mask = 0x01}; limit = N frames per probe

-- A memory at a past checkpoint, and what changed between two - from the store, no seek
local at = ttd_memory_at{space = "ram5", frame = 150, offset = 0x1C78, length = 2}   -- tinframe = T: inside the frame (ram, vram, cache)
-- { space = "ram", offset = 89208, length = 2, frame = 150, at_frame = 150, exact = true, hex = "6500" }
-- ram / ramN offsets are physical; space = "cpu": Z80 addresses as the CPU saw them, with banks = {{window, addr,
-- kind, page, name}, ...}
local cpu = ttd_memory_at{space = "cpu", frame = 150, tinframe = 20000, offset = 0xC000, length = 16}
-- Without frame: the machine now (live = true, at_tinframe), no recording needed
local now = ttd_memory_at{space = "cpu", offset = 0x5C00, length = 64}
local diff = ttd_memory_diff{space = "neogs.ram", from_frame = 150, to_frame = 600}
-- { space = "neogs.ram", changed_bytes = ..., ranges = { {offset = 4096, length = 64}, ... }, truncated = false }
-- memory_at names its moment: moment = "frame_start" (before the frame's first instruction) | "inside_frame" | "now",
-- at_tinframe (where the CPU stood), moment_text

-- Memory over many frames in one walk of the checkpoints (no seek per frame); every row equals memory_at there
local s = ttd_memory_series{ranges = {"0x5C78:2", {space = "ram", page = 5, offset = 0x1B00, length = 32}},
                            from_frame = 100, to_frame = 400, step = 10, changes_only = true, format = "hex"}
-- { rows = { {frame = 100, exact = true, at_tinframe = 7, data = {"6500", "..."}}, {frame = 110, changed = {0}, ...} },
--   row_count = ..., frames_read = 31, truncated = false, ... }   -- frames = {F, ...} instead of from/to/step;
--   limit (rows), max_bytes; truncated with next_from_frame past them
-- A past frame's screen, the machine put back
local shot = ttd_screen_at{frame = 150}                       -- the final picture: data (PNG, base64), mime
local attrs = ttd_screen_at{frame = 150, which = "shadow", format = "attributes", encoding = "hex"}
-- shot.shown = { at_start = {screen = "normal", page = 5, p7ffd = 16}, at_end = {...}, changed_during_frame = false,
--                flips = {} }

local timeline = ttd_timeline{min_phase_ms = 500}   -- also from_frame, to_frame, buckets, limit, bucket_size, ports
local saved = ttd_timeline{file = "/path/run.ttd", branch = "1"}   -- a file or a recording's folder, not loaded
-- { from_frame = ..., to_frame = ..., phases = { {frame_start = ..., frame_end = ...,
--   tags = {"halt", "input"}, executed = ..., keys = {"A"}, busiest_frame = ..., ...}, ... },
--   events = {...}, missing = { {fact = "writes", reason = "the write journal is off"} }, ... }

-- Where a value came from: a Z80 address (a number) or a register name; options frame, tinframe, phys_page,
-- depth (default 4), max_links (32), max_frames (50), flags (follow F), text (the indented lines too)
local chain = ttd_cause_chain(0x5C78, {depth = 6})
-- { target = {kind = "memory", name = "(#5C78 RAM 5)", ...}, links = { {id = 0, parent = -1, depth = 0,
--   kind = "store", name = "(#5C78 RAM 5)", value = 3, frame = ..., pc = 0x8A14, text = "LD (HL),A",
--   inputs = {"A=#03"}}, ... }, stops = 0, frames_traced = 2, ms = ... }
local why = ttd_cause_chain("HL", {frame = 150, tinframe = 20000})

-- The call stack at a moment (default: the current position); options frame, tinframe, max_depth (16),
-- max_slots (256), text
local bt = ttd_backtrace{frame = 150, tinframe = 20000, text = true}
-- { at = {frame = 150, tinframe = 20000}, pc = 0x8020, sp = 0xBFFA, routine = 0x8020,
--   frames = { {depth = 1, kind = "call", slot = 0xBFFA, return_address = 0x8014, caller_pc = 0x8011,
--   text = "CALL #8020", frame = 149, tinframe = ..., callee = 0x8020, routine = 0x8010, data_words = 0}, ... },
--   stop = "before_session", stop_slot = 0xC000, slots_scanned = 3, data_words = 1, text = "#0  pc #8020 ..." }

-- When did it happen: kind mem / screen / exec / port / border / key, options as the WebAPI query
-- (cond, addr, phys_page, size, value, bit, exact, min_changed, addr_to, dir, port, port_mask, value_mask, key,
-- pressed, order = "first" | "last", from_frame, to_frame, limit, max_frames, text)
local down = ttd_find_event("mem", {addr = 0xA130, cond = "decreased", limit = 3})
-- { event = {kind = "mem", cond = "decreased", order = "first", addr = 41264, phys_page = 2},
--   hits = { {frame = 1834, tinframe = 21980, pc = 0x8A14, text = "ld (hl),a", before = 3, after = 2,
--   why = "(#A130 RAM 2) #03 -> #02  decreased"}, ... }, more = true, next_from_frame = ..., ms = ... }
local scene = ttd_find_event("screen", {min_changed = 60})
local fire = ttd_find_event("key", {key = "SPACE"})

-- What one frame did: frame (default the current one), options sections ("time,routines,..."), limit (8), text
local f = ttd_explain_frame(1204, {sections = "time,routines,memory", limit = 4})
-- { frame = 1204, frame_t = 69888, end_t = 69888, instructions = 18312, time = {isr = 6210, halt = 21700, code = ...},
--   routines = { {pc = 0x8A14, calls = 1, t = 31220, own_t = 2110, insns = 4812, caller = 0x8003}, ... },
--   memory = { {region = "screen pixels", addr = 0x4800, changed = 1024, writers = { {pc = 0x9A12,
--   text = "ld (hl),a", count = 1024} }}, ... }, more_memory = 2, frames_replayed = 1, ms = ... }

-- The recorded input of a frame range: from_frame, to_frame (default the whole history), branch (default the active
-- one), kinds ("key,joystick,..."), limit (1000), text
local inp = ttd_inputs{from_frame = 100, to_frame = 200, kinds = "key"}
-- { branch = 0, from_frame = 100, to_frame = 200, count = 3,
--   events = { {frame = 120, tinframe = 300, kind = "key", device = "keyboard", pressed = {"Q"}}, ... },
--   spans = { {device = "keyboard", control = "Q", from = {frame = 120, tinframe = 300},
--   to = {frame = 131, tinframe = 41000}}, {device = "kempston", control = "fire", from = {...}, held = true} },
--   devices = {"keyboard", "kempston"}, ms = ... }

-- Memory activity as an address x time grid (the coverage index): from_frame, to_frame (default the whole history),
-- columns (200), rows (cpu bands over 64 KB, 32), page_rows (ram bands per page, 8), space ("auto", "cpu", "ram"),
-- kinds ("executed,written,read"), text
local act = ttd_activity{from_frame = 0, to_frame = 749, columns = 250, space = "ram"}
-- { space = "ram", from_frame = 0, to_frame = 749, bucket_size = 3, columns = 250, covered = true,
--   rows = { {page = 0, from = 0, to = 2047, label = "RAM 0 +#0000-#07FF"}, ..., {page = "rom", ...} },
--   grid = { written = { {0, 12, 3, ...}, {}, ... }, read = {...}, executed = {...} },
--   max = {written = 2048, read = 1907, executed = 412}, unmapped_frames = 0, ms = ... }

-- The session's watch list (TTD Studio's watch tracks, at most 16, kept with the recording): action ("list" default,
-- "add", "update", "remove", "move", "set", "clear"), name, new_name, space ("cpu", "ram7", ...), address, page, size,
-- signed, format ("dec", "hex", "bin"), view ("values", "graph"), position, list (set: a JSON array)
local w = ttd_watches{action = "add", name = "lives", address = "0x5C3A"}
-- { watches = { {name = "lives", space = "cpu", address = 23610, page = nil, size = 1, signed = false,
--   format = "dec", view = "values", range = "cpu:0x5C3A:1"} }, count = 1, max = 16, revision = 1, text = "..." }
ttd_watches{action = "move", name = "lives", position = 0}

-- What differs between two moments: from_frame (+ from_tinframe), to_frame (+ to_tinframe; default the current
-- position), options sections ("cpu,paging,memory,screen,devices,between"), limit (16), writers (true), text
local d = ttd_diff{from_frame = 1201, to_frame = 1204, sections = "cpu,memory"}
-- { from = {frame = 1201, tinframe = 0}, to = {frame = 1204, tinframe = 0}, backwards = false,
--   registers = { {name = "PC", before = 0x8008, after = 0x8009}, ... },
--   memory = {changed = 2, pages = 1, ranges = { {region = "ram", page = 2, offset = 0x2000, address = 0xA000,
--   length = 1, changed = 1, before = {3}, after = {6}, last_write = {frame = 1203, tinframe = 71, pc = 0x800C,
--   address = 0xA000, text = "inc (hl)"}}, ... }, more = 0}, writer_searches = 2, ms = ... }
-- With sections "devices": devices = {changed = { {name = "ay-socket.ts", bytes = 325, changed = 9, counters_only = false,
--   fields = { {name = "ay0.R8", offset = 9, size = 1, changed = 1, before = 0, after = 15},
--   {name = "ay0.tone_a.counter", ..., counter = true}, ... }}, ... }, same = 4, counters_only = 2}

local summary = ttd_coverage_summary{from_frame = 1, to_frame = 500, bucket_size = 50, limit = 100}
-- { from_frame = 1, to_frame = 500, covered_from = 18, covered_to = 497,
--   bucket_size = 50, bucket_count = 10, index_available = true,
--   buckets = { {frame_start = 1, frame_end = 50, executed_distinct = 412,
--                written_distinct = ..., read_distinct = ..., has_keyframe = true}, ... } }
```

`kind` is `executed`, `written` or `read` (an unknown kind falls back to `executed`; `summary` without `kind` counts all three). `to_frame` defaults to the session end; `phys_page` above 255 returns a table with `error`.

### Analysis, Capture & Assembly

> **Status**: ✅ Implemented (2026-09)

Analysis, capture and assembly functions mirroring the WebAPI endpoints of the
same names (see [command-interface.md](./command-interface.md)). All functions
return a result table; on failure the table carries an `error` string.

```lua
-- Stepping helpers
emu.step_out()                       -- run until the current subroutine returns
emu.skip_until(0x8000)               -- fast-forward until PC == target (breakpoints skipped)
emu.skip_until("0x8000", 70000000)   -- optional explicit t-state budget
emu.skip_until(0x4010, "gs")         -- the sound card CPU to the cursor (a breakpoint ends it; the card step's table + hit)

-- Frame watches (command-interface.md, "Run until, and frame watches"): rules checked at every frame end
run_until{text = "PRESS", max_frames = 500}   -- {met, outcome, frames, frame, pc, ms, hit = {reasons, text_line}, text}
run_until{["if"] = "M(#5C3A)==1", screen = "stable", stable_frames = 50, match = "all"}
-- Test plans (command-interface.md, "Test plans"): a table, JSON text or a file; the report as a table
local r = plan_run({version = 1, steps = {{op = "call", pc = "$8000", return_pc = "$7000", tstates = 1000}}})
print(r.ok, r.completed_steps, r.failure and r.failure.message)
plan_validate("tests/lives.json")             -- {ok, valid, steps, expanded_steps}
-- Live invariants (command-interface.md, "Live invariants"): rules checked as the program runs
invariants("load", {version = 1, rules = {{name = "stack", kind = "sp_within", lo = "$FE00", hi = "$FFFF"}}})
local v = invariants("violations", {since = 0})   -- {violations = {...}, next, records = {{rule, bug, address, pc, ...}}}
invariants("clear")
-- Peephole hints (command-interface.md, "Peephole hints"): what executed code did not need to do
peephole("start")
local h = peephole("report", {top = 10})          -- {findings = {{rule, address, instruction, suggestion, saved_t, ...}}, ...}
peephole("stop")
-- Frame INT diagnostics (command-interface.md, "Frame INT diagnostics"): missed pulses, why, where
irq("start", {version = 1, events = {"missed", "late"}, late_t = 100, guards = {{name = "busy", at = "$5C78"}}})
local q = irq("report", {top = 10})               -- {missed, missed_by_reason, events = {{kind, pc, frame, ...}}, locations, ...}
irq("stop")
-- Wait accounting (command-interface.md, "Wait accounting"): the CPU time in poll loops, per status
waits("start", {max_gap = 2000})                  -- or {ports = "0x00FE/0x00FF"}, {sources = "all"}
local w = waits("report", {top = 5})              -- {wait_share, top = {{source, name, wait_tstates, pcs, ...}}, text}
waits("stop")
-- FT812 display log (docs/emulator/analysis/display-log.md): the VDAC2 / VDAC4 card's display list swaps
displaylog("start", {capacity = 8192})
local d = displaylog("report", {last = 16})       -- {applied, unchanged, hold = {...}, events_shown = {{kind, held, pc, ...}}, text}
displaylog("list", {which = "pending", max = 256})  -- the list walked: {end, steps, steps_shown = {{index, text, x, y, ...}}, text}
displaylog("list", {frame = 1234})  -- the list shown in FT812 frame 1234, from the lists the log keeps
displaylog("start", {hazards = true})  -- also the RAM_G blocks a frame drew from and the host / coprocessor wrote in it
displaylog("stop")
watch_add{text = "GAME OVER", label = "over"}  -- {id, watch, text}; a hit pauses at that frame end
watches()                                       -- {count, watches = {...}, text}
watch_remove(1)                                 -- or watch_remove("all")

-- The paced run (core RunPacer, command-interface.md §2.1): a frame / lines / an instruction per interval,
-- stops at a breakpoint. The reply: the body with `pace` and ok (false: error = the message)
pace()                               -- {preset, label, unit, count, interval_ms, effective_ms, running, ticks,
                                     --  stop_reason, presets}
pace_set("5fps")                     -- full, 25fps, 5fps, 1fps, frame, 100lines, 10lines, 1line, 1op
pace_set("1op", 200)                 -- and the interval of frame .. 1op (1..5000 ms)
pace_interval(50)
pace_next() pace_prev()              -- finer / coarser
pace_start() pace_stop() pace_toggle()
pace_step()                          -- one step at the pace

-- Memory search
emu.mem_find("AF 3C")                -- hex pattern as string (spaces optional)
emu.mem_find(0xAF3C)                 -- or as a number
emu.mem_find("AF 3C", 0x8000, 0xFFFF, 2, 32)  -- start, end, alignment, max matches
emu.mem_find("CD ?? 00")             -- ?? = any byte, "A?" = any low nibble

-- One coherent debugger snapshot (the same as GET /debug/snapshot): read at one moment, paused or between frames
snap, err = debug_snapshot{disasm = 21, stack = 8, memory = {"cpu:0x8000:256", "ram5:0:6912"}}
-- snap.seq, snap.state, snap.pause.reason, snap.consistency, snap.regs.special.pc, snap.prev_regs,
-- snap.pages[1].kind, snap.stack.words, snap.time.frame, snap.disasm[1].mnemonic,
-- snap.memory[1].bytes (a Lua string), snap.memory[2].error when a window cannot be read
emu.mem_find("C3", nil, nil, 1, 64, "ram")         -- every RAM page: matches as page {kind, page} + offset
emu.mem_find("C3 00 80", 0, 0x3FFF, 1, 64, "ram5") -- one page (offsets), also "rom2", "cache0", or a region by name ("vram", "neogs.ram": offsets in it)
emu.mem_find("21 00 40", nil, nil, 1, 64, "cpu", "FF FF F0")  -- mask: 1 bits must match
-- Result: {space, count, truncated, matches = {{address | page, offset, context_start, context}}};
-- context = 4 bytes before, the match, 4 after; {error = "..."} when refused

-- Screen state
emu.screen_digest()                  -- digest screen area (0x4000-0x5AFF), border folded in
emu.screen_digest(0x4000, 0x5AFF, false)       -- explicit range, border folding off
emu.screen_digest(nil, nil, nil, "active")      -- hash the surface the video mode displays now
                                               -- (ATM modes follow the 7FFD bit-plane pair);
                                               -- result carries active_surface = {video_mode, pages}
emu.ports_map()                      -- static port map + live routing flags (P1-5 + P1-2 tags):
                                     -- { model, entries = {{port, mask, match, device, gate?,
                                     --                      tags = {"memory","rom",...}, latch?,
                                     --                      latch_value?, latch_fields?}},  -- e.g. pFE: {border, mic, ear}
                                     --   live = {trdos_active, mouse_ports_decoded,
                                     --           mouse_routing_note, shadow_monitor_paged?} }
                                     -- tags: semantic categories (keyboard/memory/rom/screen/storage/
                                     --   mouse/joystick/system + sound members sound_ay/sound_covox/...);
                                     --   a row can carry several (Pentagon #FB = covox AND sounddrive).
                                     -- latch: live-value binding name (p7FFD, p1FFD, pDFFD, ...) when the
                                     --   row is a paging latch; key absent otherwise.
emu.paging_state()                   -- tagged paging latches + bank table (P1-2):
                                     -- { model, paging_locked, trdos_active,
                                     --   latches = {{port, latch, tags, device?, gate?, value,
                                     --               decoded = {ram_bank=.., shadow_screen=.., ...}}},
                                     --   banks = {{bank, address_range, type, page,
                                     --             name?, role?, signature?, contended?,
                                     --             writable}} }  -- writable: a CPU write reaches the page
                                     -- ROM bank rows carry the §5.2 identification: name = recognized
                                     -- content (SHA-256 catalog), role = the model's layout slot; a
                                     -- role/name mismatch is the one-glance wrong-ROM signal.
emu.beam_position()                  -- { frame, line, tstate, zone, ..., layers = {{id, x, x_end, y}} }
emu.video_layout()                   -- layers (surface, beam window, dots_per_t), framebuffer placement, family
emu.video_pixel(x, y [, layer])      -- sources (space, page, offset, bit_mask, role, z80), colour_index, rgb, rendered_rgb
emu.video_pixel_at(t)                -- the same for the point under the beam at frame T (layer pixel or border)
emu.video_address(page, offset)      -- areas a RAM byte feeds; emu.video_address_z80(addr) through current paging
emu.video_address_in(space, offset [, page]) -- "ram", "sprite_ram" (attribute word, byte offset) or "palette" (cell, byte offset)
emu.video_text([layer])              -- exact text grid of ATM / ZX-Evo text modes (lines: text, codes, attrs)
emu.video_temporal()                 -- ZX DLSS de-flicker status: { algorithm ("" = off), active, inactive_reason, applicable,
                                     --   video_delay_frames, video_delay_ms, audio_extra_delay_frames, processed,
                                     --   correcting, showing_processed, corrected_frames, written, shown_raw, late, restarts,
                                     --   last_ms, average_ms, shown_frame / last_frame = {pattern, period2..period5,
                                     --   field, field_stage, whole_paper, scene_average},
                                     --   algorithms = {...},
                                     --   default_algorithm = "mod-tpgwafsd" }
emu.video_temporal_set("mod-tpgwafsd") -- switch it on; "off" or "" switches it off. Returns the new status,
                                     --   or { ok = false, error = "..." } for an unknown name. While on, the
                                     --   picture is shown later by the algorithm's look-ahead (7 frames for
                                     --   mod-tpgwafsd with the default A/V delay of 2) and the sound is delayed
                                     --   by the difference (audio_extra_delay_frames, 5 here) to stay in sync.
emu.window_display()                 -- GUI window display settings: { backend ("gpu" / "software"), gpu_available,
                                     --   gpu, renderer ("gl" / "vulkan"), renderers (offered), renderer_active
                                     --   (what draws: "gl" / "vulkan", "" software),
                                     --   crt, crt_profile, crt_profiles = {...}, blending (temporal blending),
                                     --   blending_frames (2..5), blending_weights ("equal" / "exponential"),
                                     --   blending_decay (0.1..0.9), smooth_motion ("off" / "blend" /
                                     --   "interpolate" / "auto"), effects_device ("gpu" / "cpu"), present_policy
                                     --   ("auto" / "vrr" / "vsync"), display_rate ("keep" / "match"),
                                     --   lip_sync_offset_ms (-200..200),
                                     --   present = { presenter, vrr, vrr_support = { state, reason }, clock, timing = { delay_clamped, max_delay_ms, clamped_frames, early, carried, cuts, carry_ms }, late, beat = { frames, off }, lead_ms, error_ms, sound_offset_ms = { p50, p99 }, gpu_wait_ms, gpu_ms = { smooth, smooth_cpu, picture = { p50, max, longest, measured } }, sync = { mode, reason }, smooth = { mode, renders, interpolated, ... },
                                     --   display = { state, reason, hz, ... } }
                                     --   (the frame presenter's timing), emulator (the instance the window shows),
                                     --   fullscreen, view ("full" / "screen" / "content"), views, scale (1..4, 0 = resized by hand), toolbar, status_bar, hud,
                                     --   hud_theme, hud_themes, hud_notices = {id = shown}, osd_keyboard,
                                     --   osd_keyboard_picture, osd_keyboard_pictures, osd_keyboard_style,
                                     --   osd_keyboard_styles, next_layers, next_layers_mode,
                                     --   next_layers_shown = {ula, layer2, tilemap, sprites} }; headless
                                     --   { ok = false, error, kind = "no-window" }
emu.window_display_set({crt_profile = "basic", blending = true})  -- any of gpu, renderer ("vulkan": one of
                                     --   renderers; re-creates the GPU screen), crt, blending, fullscreen,
                                     --   integer_scale, toolbar, status_bar, hud, osd_keyboard, next_layers (boolean),
                                     --   crt_profile (one of crt_profiles: none, basic, ...,
                                     --   shader:<name> (a preset or a custom shader) with the GPU; other
                                     --   than none switches CRT on), blending_frames, blending_weights,
                                     --   blending_decay (0.3), smooth_motion ("interpolate"), effects_device
                                     --   ("gpu" / "cpu"), present_policy ("vsync"), display_rate ("match"),
                                     --   lip_sync_offset_ms (-40),
                                     --   view ("full" / "screen" / "content"), scale (1..4), hud_theme, hud_notices = {["ram-page"]
                                     --   = false}, osd_keyboard_picture, osd_keyboard_style ("photo" / "schematic" /
                                     --   "hybrid"), next_layers_mode ("layers" / "composed" /
                                     --   "winner"), next_layers_shown = {sprites = false}; applied the way the View
                                     --   menu does. Returns the settings after the change, or
                                     --   { ok = false, error, kind = "bad-parameter" / "no-window" / "unavailable" }
emu.window_crt_params()              -- the active CRT profile's parameters: { profile, kind ("preset" / "profile" /
                                     --   "none"), parameters = {{name, description, value, initial, minimum,
                                     --   maximum, step}, ...} }; headless { ok = false, error, kind = "no-window" }
emu.window_crt_params_set({CRTgamma = 2.4}, {steps = {curvature = 2}, reset = true})  -- set values (clamped),
                                     --   move by a dial's steps, reset all (true) or one ("name"); returns the
                                     --   parameters after it, or { ok = false, error, kind }
emu.window_record("/abs/demo.mp4", {keyboard = "default", codec = "h264"})  -- record the GUI window as drawn (CRT,
                                     --   the on-screen keyboard, the machine's sound, one video frame per emulated
                                     --   frame); options: keyboard ("default", a picture id, false), codec ("prores" /
                                     --   "h264"), audio (boolean), fps (1..100, audio = false only), scale (1..4),
                                     --   hardware, fit, picture_height (0..4320: the CRT at that height), width / height
                                     --   (the frame), layout ("below" / "side"), transfer ("auto" / "picture" / "nv12" / "yuv444":
                                     --   what ffmpeg gets; auto = nv12 where the file is 4:2:0 anyway, yuv444 for a 4:4:4 encoder up to 1080p). Returns { recording, path, keyboard, frames, width, height, fps,
                                     --   audio, sample_rate, audio_samples, frames_pending, writer_start_ms, encoder_ready_ms, first_frame_ms,
                                     --   slowest_frame_ms, transfer }, or { ok = false, error, kind }
emu.window_record_frames(100)        -- a paused machine runs 100 frames, every one recorded; the status with ran
emu.window_record_stop()             -- finish the file (waits for ffmpeg, muxes the sound in); its last status
emu.window_record_status()           -- the recording's status; headless { ok = false, error, kind = "no-window" }
emu.video_viewport()                 -- the overscan frame and its crop: { overscan, overscan_available, viewport,
                                     --   viewports, framebuffer, display, video_mode } (the machine's: headless too)
emu.video_viewport_set("standard")   -- full / symmetric / standard / screen_only / next / prev; a crop other than
                                     --   full needs overscan on (feature "overscan"); { ok = false, error } refused
emu.frame_cost()                     -- per-frame halt/run cost accounting
emu.operations([since [, limit]])    -- the operation log (reset, autostart, snapshot load, media insert / eject /
                                     --   discard, blank disk; refusals too): { mode, last_seq, capacity,
                                     --   entries = {{seq, frame, t_in_frame, wall_ms, kind, source, mode, status,
                                     --   effect, summary, detail}} } oldest first; since: after that seq; limit:
                                     --   the newest N (0 = all). Fields: command-interface.md, Operation log

-- Coverage analyzer
emu.coverage_start()                 -- start clean; emu.coverage_start(true) keeps old data
emu.coverage_stop()
emu.coverage_status()                -- executed count + first ranges
emu.coverage_gaps()                  -- executed ranges and gaps over the full 64K
emu.coverage_gaps(0x8000, 0xFFFF, 10)
emu.coverage_export()                -- SkoolKit map text: { success, format, start, end, count, map, message }
emu.coverage_export("/abs/run.map", {start = 0x6000, merge = true})   -- written: { ..., path, merged }

-- AY register log
emu.ay_log_start()                   -- default capacity; emu.ay_log_start(8192) to override
emu.ay_log_stop()
emu.ay_log_status()
emu.ay_log_dump()                    -- last 16 entries; emu.ay_log_dump(32, 100) = count, offset

-- Audio capture
emu.audio_capture_start(2.5)         -- capture 2.5 s of stereo audio
emu.audio_capture_status()
emu.audio_capture_result()           -- sample stats + per-channel peak/RMS
emu.audio_capture_result("out.wav")  -- additionally export a 16-bit WAV file

-- Core audio rate (same switch as CLI 'setting audio_rate' and WebAPI
-- PUT settings/audio_rate): pin 44100..192000 for this run - never persisted.
-- 0 = auto: follow the resolution chain device rate > [SOUND] CoreRate >
-- 44100. Applied at the next frame boundary; deferred while a recording is
-- in progress.
emu.set_audio_rate(96000)            -- true when the pin took effect
emu.set_audio_rate(0)                -- release the pin (auto)
emu.get_audio_rate()                 -- { pin = 96000, core_rate = 96000, target_rate = 96000 }

-- Video recording (requires a build with ENABLE_RECORDING)
emu.video_record("start", {format = "gif", fps = 50, scale = 2})  -- opts table optional
emu.video_record("start", {audio_rate = 48000})  -- pin the core rate first (number or "auto");
                                     -- waits up to 1 s for the rate before recording starts,
                                     -- errors if the emulator is paused
emu.video_record("start", {format = "h264", filename = "run.mp4", audio = "aac"})  -- with the sound
                                     -- track (audio = true means aac; video_bitrate / audio_bitrate
                                     -- in kbps). Omit audio for video only. gif + audio is refused
emu.video_record("start", {format = "h264", filename = "run.mkv", profile = "4k", acceleration = "software"})
                                     -- profile: "native" (default) | "1080p" | "1440p" | "4k": a fixed frame, the
                                     -- picture fitted into it (aspect kept, nearest, black bars; h264 /
                                     -- h265 only). acceleration: "auto" | "hardware" | "software"
emu.video_record("start", {preset = "gameplay"})  -- a core preset (recording_presets() lists them); fields win
emu.video_record("start", {mode = "audio", container = "flac"})  -- audio only; mode "multi": a track per source
emu.video_record("toggle")           -- stop a running recording, else start one
emu.video_record("stop")             -- also "pause" / "resume"
recording_presets()                  -- {{id = "gameplay", title = "Gameplay (MP4)", mode, format, container, audio, ...}, ...}
recent_files("tape")                 -- the files opened lately: {kind, files = {{index, kind, name, path, time}, ...}}
recent_clear()                       -- forget them (a kind, or all); open one: action("media.open_recent", nil, {index = 0})
emu.video_record_status()             -- recording state + live stats (frames, duration, fps,
                                     -- audio, audio_codec, audio_sample_rate, audio_duration)

-- Assembler
emu.assemble("ld a,2\nout (254),a", 0x8000)          -- assemble, listing only
emu.assemble("ld a,2\nout (254),a", "0x8000", true)  -- + write bytes to RAM

-- Label resolution
emu.label_resolve("main_loop")       -- by name
emu.label_resolve(0x8100)            -- by address: exact, aliases, nearest below/above

-- Source-level debug info (sjasmplus .lst or .sld; the bodies of the WebAPI listing routes, plus ok / error)
emu.listing_load("game.sld")         -- the .lst beside it read too: pages, columns, macro lines, the build's bytes
emu.listing_status()                 -- what is loaded, check: matching / differing / unmapped bytes
emu.listing_source_at()              -- source line at PC in the page mapped there; emu.listing_source_at(0x8100, 2)
emu.listing_step_line()              -- run until the source line changes (~2 s budget)
emu.listing_run_to_line(120)         -- run to first code byte of line 120 (~10 s budget)
```

### Analysis layers

The L0 access facts, the L1 build and the L2 structure of the [analysis layers](../../analysis/analysis-layers.md) through the shared
core handler (`analysis::Execute`): the answer is a table of its fields plus `text` (the CLI's lines); a refusal is
`{ ok = false, error = <why> }`.

```lua
emu.analysis("start")                                -- level facts, mode z80, a fresh session
emu.analysis("start", {level = "counters", mode = "physical"})
emu.analysis("start", "counters")                    -- a string: the level
emu.analysis("status")                               -- { state, level, mode, frame, facts, text }
local r = emu.analysis("explain", "$80BC")           -- a string: the address (or a label)
print(r.text)
emu.analysis("explain", {address = 0xC000, page = "ram:3"})   -- physical mode: the page
emu.analysis("stop")                                 -- the facts stay readable

-- L1: record, build from the recording (a job), then routine fact sheets
emu.analysis("start", {record = true})               -- also a TTD recording
emu.analysis("build", {wait = 20000})                -- { job, state, bundle, progress, ready, text }; frames, path
emu.analysis("build", {from_frame = 1200, from_tinframe = 3500, to_frame = 4000})  -- a window: one stage (analysis-layers.md#stages-and-windows)
emu.analysis("build", {sessions = "level1.ttd,level2.ttd,current", ignore_readers = "5B00-5BFF"})  -- one L1 over several recordings (analysis-layers.md#several-sessions)
emu.analysis("build", "500")                         -- a string: the frames to replay
local sheet = emu.analysis("explain", "$0038")       -- L1 ready: { what = "routine", routine, text = the sheet }
emu.analysis("explain", {address = 0x38, what = "byte"})
emu.analysis("cancel")                               -- a running build; refused when none runs

-- L2 (made by the build): the detectors' claims and the draft
emu.analysis("query", {kind = "records", range = "8000-83FF", limit = 20})  -- { kind, range, regions, count, truncated, text }
emu.analysis("query", "conflicts")                   -- a string: the kind
local ctl = emu.analysis("export", "ctl")            -- a string: the format; ctl.content is the file
emu.analysis("export", {format = "skool", path = "game.skool", ranges = "5900-59FF,8000-FFFF", width = 8})
emu.analysis("gallery", {kind = "sprite"})           -- the graphics found: { regions, count, truncated, text }
local g = emu.analysis("gallery", "$8200")           -- a string: the address; g.png is the PNG (base64)
emu.analysis("gallery", {address = 0x8200, scale = 4, path = "sprite.png"})
emu.analysis("trace", {path = "scratch/pass.uatr", from_frame = 1001, to_frame = 1003})  -- the CPU access trace

-- L3 (the review): findings register, review queue, experiments on muted clones, directed coverage
emu.analysis("findings", {kind = "bug"})             -- { count, total, by_kind, by_status, findings, text }
local item = emu.analysis("review")                  -- the next item: { item, sheet, sheet_bytes, queue, text }
emu.analysis("review", {op = "resolve", id = item.item.id, verdict = "ok", label = "MainLoop"})
emu.analysis("experiment", '{"poke": {"$8100": 5}, "frames": 50, "expect": {"mem:$8101": "$AA"}}')  -- the spec as JSON text
-- keep_branch: replayed as a TTD branch of this machine afterwards (result.branch {created, guid, reproduced})
emu.analysis("experiment", {spec = '{"poke": {"$8100": 5}, "frames": 50, "keep_branch": "mode 5"}', run = "r7"})
emu.analysis("cover", "32")                          -- a string: the budget
```

### Jobs

The long verbs as jobs ([jobs.md](./jobs.md), PLAN #122 S2) through `jobs::Execute`: `emu.jobs(action, opts)`; the
answer is a table of the reply's fields plus `text`, a refusal `{ ok = false, error = <why> }`. `wait` blocks the
script until the job ends or `wait_ms` is up. A search over a long window as a job:
`emu.jobs("start", {domain = "ttd", verb = "find-last", addr = 0x5B00, access = "read", all = true})` or
`verb = "reverse-continue", pcs = "0x8000", all = true` (the verbs' own option names); its `progress` counts the
frames of the window and the `hits` so far, a cancel ends it with what it found (`result.cancelled`,
`result.next_before`).

```lua
local j = emu.jobs("start", {domain = "ttd", verb = "dump", path = "/tmp/a.ttd"})   -- {job, state, status_url, text}
local r = emu.jobs("wait", {job = j.job, wait_ms = 60000})   -- {state, ended, status, result, text}
print(r.state, r.result.bytes)
emu.jobs("status", j.job)                     -- a number or string: the job id
emu.jobs("list")                              -- the selected instance's; {instance = "all", state = "active"}
emu.jobs("cancel", j.job)
local b = emu.analysis("build", {async = true})   -- the build as a job: b.job (trace, experiment, cover too)
```

### Memory markup

The [memory markup](../../../inprogress/2026-11-05-software-metadata-profile/README.md) through the shared core handler (`markup::Execute`): the answer is a table of its fields
plus `text`; a refusal is `{ ok = false, error = <why> }`. A string second argument is the action's main option
(show, mark, unmark: the range; comment: the address; clear: the layer; save: the profile).

```lua
emu.markup("mark", {range = "8000-80FF", kind = "sprite", title = "hero"})  -- the user layer
local m = emu.markup("show", "8000-81FF")            -- { from, to, spans, anchors, comments, count, truncated, text }
emu.markup("comment", {address = "$8010", text = "frame 2"})
emu.markup("unmark", "8040-80FF")
emu.markup("layers")                                 -- { layers, runtime, revision, text }
emu.markup("clear", "user")
emu.markup("save", {analysis = {"code", "sprite"}, keep = true})  -- unreal-qt: into the game's software profile
```

### CPU time profile

The [CPU time profile](../../analysis/cpu-profile.md) through the shared core handler (`profile::Execute`): a table of
the answer's fields plus `text`; a refusal is `{ok = false, error = <why>}`. A string as the second argument is the
mark's name (`mark`), the top (`report`), the last (`frames`) or the format (`export`).

```lua
emu.cpuprofile("start")                                -- cells + call stack + per-frame series
emu.cpuprofile("start", {beam = true, reset = true})
emu.run_frames(500)
local r = emu.cpuprofile("report", {top = 10})       -- { window, routines = {{name, entry, self, inclusive, ...}}, text }
print(r.text)
emu.cpuprofile("mark", "level2")
emu.cpuprofile("report", {since = "level2"})
emu.cpuprofile("export", {format = "kit", path = "work/p1/profile-l1.json"})
emu.cpuprofile("stop")
```

## Usage Examples

### Register Dump Macro

```lua
-- dump_regs.lua
function dump_registers()
    local emu = get_emulator()
    local cpu = emu:get_cpu()
    
    print(string.format("AF = 0x%04X", cpu:get_af()))
    print(string.format("BC = 0x%04X", cpu:get_bc()))
    print(string.format("DE = 0x%04X", cpu:get_de()))
    print(string.format("HL = 0x%04X", cpu:get_hl()))
    print(string.format("PC = 0x%04X", cpu:get_pc()))
    print(string.format("SP = 0x%04X", cpu:get_sp()))
    
    local flags = cpu:get_flags()
    print(string.format("Flags: S=%d Z=%d H=%d P=%d N=%d C=%d",
        flags.S and 1 or 0,
        flags.Z and 1 or 0,
        flags.H and 1 or 0,
        flags.P and 1 or 0,
        flags.N and 1 or 0,
        flags.C and 1 or 0))
end

dump_registers()
```

### Memory Scanner

```lua
-- find_pattern.lua
function find_pattern(pattern, start_addr, end_addr)
    local emu = get_emulator()
    local mem = emu:get_memory()
    
    local pattern_len = #pattern
    local found = {}
    
    for addr = start_addr, end_addr - pattern_len do
        local match = true
        for i = 1, pattern_len do
            if mem:read(addr + i - 1) ~= pattern[i] then
                match = false
                break
            end
        end
        
        if match then
            table.insert(found, addr)
        end
    end
    
    return found
end

-- Find all occurrences of: 0xCD 0x00 0x00 (CALL 0x0000)
local pattern = {0xCD, 0x00, 0x00}
local results = find_pattern(pattern, 0x4000, 0xFFFF)

print(string.format("Found %d occurrences:", #results))
for _, addr in ipairs(results) do
    print(string.format("  0x%04X", addr))
end
```

### Breakpoint Automation

```lua
-- auto_bp.lua
function on_breakpoint_hit(bp_id, address)
    local emu = get_emulator()
    local cpu = emu:get_cpu()
    local mem = emu:get_memory()
    
    print(string.format("Breakpoint %d hit at 0x%04X", bp_id, address))
    
    -- Dump registers
    print(string.format("  AF=0x%04X BC=0x%04X DE=0x%04X HL=0x%04X",
        cpu:get_af(), cpu:get_bc(), cpu:get_de(), cpu:get_hl()))
    
    -- Read instruction bytes
    local op1 = mem:read(address)
    local op2 = mem:read(address + 1)
    print(string.format("  Opcode: %02X %02X", op1, op2))
    
    -- Continue execution
    emu:resume()
end

-- Set up breakpoints
local emu = get_emulator()
local bp_mgr = emu:get_breakpoint_manager()

bp_mgr:add_execution_bp(0x0562)  -- Tape load routine
bp_mgr:add_execution_bp(0x0E9B)  -- Print routine

print("Breakpoints set. Resuming...")
emu:resume()
```

### Frame Counter

```lua
-- frame_counter.lua
local frame_count = 0
local emu = get_emulator()

function on_frame()
    frame_count = frame_count + 1
    
    if frame_count % 50 == 0 then  -- Every second (50 fps)
        print(string.format("Frame: %d", frame_count))
        
        local cpu = emu:get_cpu()
        print(string.format("  PC: 0x%04X", cpu:get_pc()))
    end
end

-- Register frame callback
emu:set_frame_callback(on_frame)

print("Frame counter started. Press Ctrl+C to stop.")
while true do
    sleep(100)
end
```

### Auto-Save Macro

```lua
-- autosave.lua
local emu = get_emulator()
local save_interval = 60  -- seconds
local save_count = 0

while true do
    sleep(save_interval * 1000)
    
    save_count = save_count + 1
    local filename = string.format("autosave_%03d.z80", save_count)
    
    emu:pause()
    emu:save_snapshot(filename)
    print(string.format("Auto-saved to %s", filename))
    emu:resume()
end
```

### Cheat Code Injector

```lua
-- cheat.lua
-- Infinite lives cheat for a hypothetical game

local emu = get_emulator()
local mem = emu:get_memory()

local LIVES_ADDR = 0x8000  -- Address storing lives count

function apply_cheat()
    local lives = mem:read(LIVES_ADDR)
    if lives < 9 then
        mem:write(LIVES_ADDR, 9)
        print("Lives set to 9")
    end
end

-- Apply cheat every frame
emu:set_frame_callback(apply_cheat)

print("Cheat activated: Infinite lives")
```

### Disassembler Output

```lua
-- disasm.lua
function disassemble(start_addr, count)
    local emu = get_emulator()
    local mem = emu:get_memory()
    
    -- Simple Z80 disassembler (subset)
    local opcodes = {
        [0x00] = "NOP",
        [0x3E] = "LD A,#",
        [0x06] = "LD B,#",
        [0xC3] = "JP nn",
        [0xCD] = "CALL nn",
        [0xC9] = "RET",
        -- ... more opcodes
    }
    
    local addr = start_addr
    for i = 1, count do
        local opcode = mem:read(addr)
        local mnemonic = opcodes[opcode] or string.format("DB 0x%02X", opcode)
        
        print(string.format("0x%04X: %02X  %s", addr, opcode, mnemonic))
        
        addr = addr + 1
    end
end

-- Disassemble 16 instructions from current PC
local emu = get_emulator()
local cpu = emu:get_cpu()
disassemble(cpu:get_pc(), 16)
```

## Event Callbacks

A script is called back on a tap (a memory or port access, with an optional condition; it never stops the machine),
on a breakpoint's stop, or on a game event of the controller profile. The emulation thread notes each hit with a
snapshot of the registers; the function runs later on this interpreter's thread (deferred mode). A string instead
of a function is a chunk (Lua source that returns the function) for the emulator's hook state: it runs on the
emulation thread inside the access (`mode = "sync"`) or at the frame end (`"frame"`), with an instruction budget.
Full reference:
[docs/features/script-callbacks.md](../../../features/script-callbacks.md).

```lua
-- One of exec, read, write, port_in, port_out names the address; to=, page=, mask=, ["if"]=, dialect=
id, err = on_tap({write = 0x5C78, ["if"] = "MDT < 5"}, function(hit)
    print(hit.frame, hit.pc, hit.value, hit.regs.hl)
end, {label = "lives"})                      -- options: policy (suspend | disable | ignore), budget_us, ring, label
id, err = on_tap({event = "fdc_command", value = 0x80, vmask = 0xE0}, fn)  -- a machine event; hit.arg the detail
id, err = on_tap({chip = "ay", reg = 7}, fn)  -- a sound chip's register write; to=, unit=, value=, vmask=, ["if"]=
id, err = on_breakpoint(3, function(hit) print("stop at", hit.pc) end)  -- the breakpoint still stops
id, err = on_game_event("died", function(hit) print(hit.event, hit.value) end)

for _, cb in ipairs(callbacks()) do          -- id, on, owner, label, target, policy, state, reason, stats
    print(cb.id, cb.target, cb.state, cb.hits, cb.calls, cb.max_us)
end
callback_resume(id)                          -- a suspended callback again, statistics reset
callback_policy(id, "ignore")
callback_remove(id)
callbacks_run()                              -- run the waiting hits now (a script looping without returning)

-- The hook state: peek, peek16, poke, reg, set_reg, frame, tstate, shared_get, shared_set
id, err = on_tap({write = 0x5C78}, [[return function(hit) shared_set("lives", hit.value) end]],
                 {mode = "sync", instructions = 5000})  -- policy may also be "unpaced"
-- role "logic": the writes land at the next instruction boundary and TTD records them (a replay applies them)
id, err = on_tap({write = 0x5C78}, [[return function(hit) poke(0x5C78, 5) end]], {mode = "sync", role = "logic"})
print(shared_get("lives"))                   -- values shared with the hooks: nil, boolean, number, string
callback_hooks()                             -- {unpaced, unpaced_spans, last_frame_us, max_frame_us, frames_over_share}
```

A registration returns the id, or `-1` and the reason. The callbacks go when the interpreter stops.

## Lua Standard Library

Available Lua modules:
- `base` - Basic functions (print, tonumber, etc.)
- `string` - String manipulation
- `table` - Table operations
- `math` - Mathematical functions
- `io` - File I/O (sandboxed)
- `os` - OS functions (time, date)

**Note**: Unsafe functions are disabled in sandboxed mode:
- `os.execute()` - Execute shell commands (disabled)
- `io.popen()` - Pipe to process (disabled)
- `loadfile()` - Load arbitrary files (restricted)
- `dofile()` - Execute arbitrary files (restricted)

## Performance

- **Function Call Overhead**: ~100-200ns
- **Memory Access**: Comparable to C (no GC overhead for reads)
- **Script Load Time**: <1ms for typical scripts
- **Memory Usage**: ~200KB base + script size

### Optimization Tips

1. **Cache emulator objects**:
   ```lua
   local emu = get_emulator()  -- Once
   local mem = emu:get_memory()  -- Once
   
   for i = 1, 1000 do
       mem:read(0x8000)  -- Fast
   end
   ```

2. **Use local variables**:
   ```lua
   local mem = emu:get_memory()  -- Faster than global
   ```

3. **Batch operations**:
   ```lua
   -- Slow: individual reads
   for addr = 0x8000, 0x8100 do
       local val = mem:read(addr)
   end
   
   -- Fast: block read
   local data = mem:read_bytes(0x8000, 256)
   ```

4. **Avoid frequent table creation**:
   ```lua
   -- Reuse tables instead of creating new ones
   local result = {}
   for i = 1, 1000 do
       table.insert(result, mem:read(0x8000 + i))
   end
   ```

## Error Handling

```lua
-- Protected call
local success, result = pcall(function()
    local emu = get_emulator()
    emu:init()
    -- ... operations that might fail
end)

if not success then
    print("Error: " .. result)
end

-- Error with context
local function safe_read(addr)
    if addr < 0 or addr > 0xFFFF then
        error("Invalid address: " .. addr)
    end
    return emu:get_memory():read(addr)
end
```

## Debugging Lua Scripts

### Print Debugging
```lua
print("Debug: PC = " .. cpu:get_pc())
print(string.format("Debug: 0x%04X", value))
```

### Interactive Debugging
```lua
-- Simple REPL
while true do
    io.write("> ")
    local line = io.read()
    if line == "quit" then break end
    
    local func, err = load("return " .. line)
    if func then
        print(func())
    else
        print("Error: " .. err)
    end
end
```

### Using MobDebug (with ZeroBrane Studio)
```lua
-- Install MobDebug
require("mobdebug").start()

-- Script will pause here for debugger
local emu = get_emulator()
-- Set breakpoints in ZeroBrane
```

## Integration with Emulator

### Loading Scripts at Startup
```bash
unreal-emulator --lua-init init.lua --lua-script main.lua
```

### Hot Reload
```lua
-- reload.lua
function reload_script(script_name)
    package.loaded[script_name] = nil
    require(script_name)
    print("Reloaded: " .. script_name)
end

-- Usage
reload_script("my_module")
```

### Persistent State
```lua
-- Save Lua state with snapshot
emu:save_snapshot("save.z80", {
    lua_state = true,
    include_scripts = true
})

-- Load restores Lua state
emu:load_snapshot("save.z80")
-- Scripts automatically resumed
```

## See Also

### Interface Documentation
- **[Command Interface Overview](./command-interface.md)** - Core command reference and architecture
- **[CLI Interface](./cli-interface.md)** - TCP-based text protocol for interactive debugging
- **[WebAPI Interface](./webapi-interface.md)** - HTTP/REST API for web integration
- **[Python Bindings](./python-interface.md)** - Direct C++ bindings for automation and AI/ML

### Advanced Interfaces (Future)
- **[GDB Protocol](./gdb-protocol.md)** - Professional debugging with standard GDB/LLDB clients
- **[Universal Debug Bridge](./udb-protocol.md)** - High-performance analysis and profiling

### Navigation
- **[Interface Documentation Index](./README.md)** - Overview of all control interfaces

### External Resources
- **[Lua 5.4 Reference Manual](https://www.lua.org/manual/5.4/)** - Lua programming language specification
- **[sol2 Documentation](https://sol2.readthedocs.io/)** - C++/Lua binding library
