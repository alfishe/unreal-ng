# Base machine configurations and options on top

Status: design for review, 2026-12-13. Nothing here is built yet. Plan row
[#129](../PLAN.md). The work list is in [TODO.md](TODO.md).

## 1. The ask

The owner asked for (2026-12-13):
- **Minimal base configurations**: a machine as it leaves the factory, with no add-on cards and no host-side
  extras.
- **Options on top**: the add-ons, chosen when the machine is created. For example, "a Pentagon 128K, plus an AY,
  plus a NeoGS".
- **Retail configurations untouched.** The `data/configs/<folder>/unreal.ini` files shipped today stay as they are.
  They fit the concept: each one is a base plus a set of options, and that is to be proven, not assumed.

What it is for:
- One-shot and mass runs (`unreal-runner`), tests, analysis instances and agents. They want the machine a program
  needs, not the one the GUI ships with.
- Start-up and memory: [§3](#3-the-measurements).
- A precise answer to "what is this machine": a base name plus a list of options, instead of an 850-key file.

Out of scope:
- A machine variant per combination (a `PENTAGON-AY` would be a stopgap; turned down 2026-12-13).
- Rewriting the retail INIs.
- Qt dialogs. The slot dialog exists; a base / options picker can come later.

## 2. What exists today

| Piece | State | Where |
|:--|:--|:--|
| Model to config | one folder per model (and RAM: `pentagon128k` / `pentagon512k`), `configs/<folder>/unreal.ini` | `Config::GetConfigFolderForModel`, `Config::LoadConfig` |
| Parsing | `Config::ParseConfig(IniFile&)`: about 200 keys in 24 sections, each with a code default when absent | `core/src/emulator/config.cpp` |
| Layering in memory | `IniFile::LoadData`, `IniFile::SetValue`: an INI can be built and changed in memory before parsing | `core/src/common/inifile.h` |
| Cards | `[SLOTS]`: the AY socket, bus slots with options and adapters, switchable built-ins; conflicts refused with reasons; `SlotManager::UseSlots` replaces the whole set before any device exists | `core/src/emulator/slots/` |
| Per-instance override | `std::function<void(CONFIG&)>` applied after the INI and before the devices (`Emulator::SetConfigOverride`) | `EmulatorManager::CreateEmulator*` |
| Create-time choices on the planes | WebAPI / MCP create: `model`, `ram_size`, `ram_power_on`, `slots`, `sound` (2026-12-13), `sprinter`, `profi` | `lifecycle_api.cpp`, `mcp-tools.cpp` |
| Machine variants | a base model plus an `apply(CONFIG&)` (`TSL-VDAC2`, `PROFIPLUS`, `PLUSD`, ...); a loaded machine is reported as the variant it matches | `core/src/emulator/machinevariants.cpp` |
| Sound off at creation | `[SOUND] Enabled = 0` or `config.sound.enabled = 0` (2026-12-13) | `Emulator::Init` |

So the pieces for "base + options" exist: an in-memory INI, a per-instance override and a slot set. What is
missing:
- the base files themselves;
- a named, typed, validated set of options;
- one way to state "base X with options Y" on every surface;
- proof that the retail configs are such pairs.

### 2.1 The retail INIs measured (2026-12-13)

- **Size.** 20 files of about 1,400 lines, about 850 keys each.
- **Duplication.** Against `pentagon128k`, the others differ in 10-41 keys (`p2666` 10, `scorpion` 15,
  `spectrum48` 32, `sprinter` 41). The ATM files are short (about 300 lines) and lean on the code defaults.
- **Dead lines.** About 780 lines of each file are sections the core never reads: `SYSTEM.KEYS`, `ZX.KEYS.*`,
  `COLORS`, `LEDS`, `ARC`, `AUTOLOAD`, and the `VOLTAB.*` / `STEREO.*` tables inside `[AY]`. They are heritage of
  Unreal Speccy's Windows host.
- **Dead or misleading keys.** `[SOUND] Enabled` was read by nothing until 2026-12-13, though every file says
  "Enabled=0 runs at maximum speed". `[AY] Chip` / `Scheme` are marked legacy and not honoured.
- **Sound cards everywhere.** Every model, the 48K included, carries a sound card: the 48K and the Pentagon have
  `ay-socket = tsfm`, and the Pentagon adds a NeoGS, a MoonSound and a SounDrive. The GUI wants these. A run that
  only needs the machine pays for them.

## 3. The measurements

Linux build host, release build, `unreal-runner`, user-space instructions (`perf stat`: the host was loaded, so
wall time was not usable). The machines differ only in their slot set, put in through `SlotManager::UseSlots`.

| Machine | Start-up | 3000 frames | Peak RSS |
|:--|--:|--:|--:|
| Pentagon, retail (TSFM, NeoGS, MoonSound, SounDrive) | 216.6 M | 12.52 G | 40-43 MB |
| the same, sound off | 216.7 M | 10.70 G (-15 %) | 39 MB |
| Pentagon, AY only | 47.7 M (-78 %) | 10.62 G (-15 %) | 33 MB |
| Pentagon, AY only, sound off | 47.8 M | 10.53 G (-16 %) | 32 MB |
| Pentagon, no sound chip, sound off | 36.4 M | 9.62 G (-23 %) | 31 MB |
| 48K, retail (with a TSFM) | 72.3 M | 13.53 G | 35 MB |
| 48K, no sound chip | 39.5 M (-45 %) | 11.99 G (-11 %) | 33 MB |

What the numbers say:
- **Start-up is the cards.** Constructing NeoGS (2 MB RAM, its flash hashed), MoonSound (a 2 MB wave ROM read and
  fingerprinted, the resampler tables) and the TSFM is three quarters of a Pentagon's start-up. Only leaving them
  out removes it.
- **A frame's cost is the cards' synthesis.** Sound off removes most of it with the cards fitted. With no cards,
  sound off gains about 1 % more.

### 3.1 A first prototype (2026-12-13)

A Pentagon INI reduced by hand to 90 keys:
- the sections the parser reads for this machine (`[*]`, `[MISC]`, `[ULA]`, `[BETA128]`, `[HDD]`, `[ROM]` with
  `ROM.pentagon`, `[AY] Stereo`);
- `[SLOTS] ay-socket = ay`;
- nothing else: no `[SOUND]`, no cards' sections, no dead sections.

It was put beside a copy of `unreal-runner`, and Across the Edge was run from its TRD for 20 s on it and on the
retail Pentagon. The result:
- **The same run.** The pictures are identical byte for byte, and the end states have the same PC ($625C) and the
  same T-states.
- **Start-up** took 44.5 M instructions instead of 216.6 M.

So the code defaults carry everything the trimmed sections held, for this machine at least. Step 0 extends this to
the test suites.

## 4. The model

```text
machine = base(model, RAM) + options...
retail  = base(model, RAM) + the retail option set of that model     (the files we ship, unchanged)
```

### 4.1 Base

A base is **the machine as its maker shipped it**. That means:
- the CPU timing, the RAM, the ROMs and the port decoder;
- the devices on its board: the 128K's and the Pentagon's AY, the Beta 128 of a Pentagon, the +3's FDC, the Next's
  own devices, the Sprinter's card set.

Nothing added after the purchase: no TurboSound, no General Sound, no IDE controller unless the board has one, no
network card. No host preference either: the audio rate, the video presentation and the keyboard mapping come
from the code defaults or the front end's own settings.

- **Where the bases live.** One file per model, `data/configs/base/<folder>.ini`, holding only the keys whose
  values differ from the code defaults, and `[SLOTS]` with the board's own devices. Expected size: 10-60 keys.
- **A base without any sound** is an option on the base (`ay-socket = none`, or `sound = off`), not another base.
  This keeps one fact true: a base is a real machine.

> **Q1 (owner).** The ask says "Pentagon 128K without any sound". Two readings:
> - **(a)** The base is the factory Pentagon with its AY on the board, and "no sound" is the option
>   `ay-socket = none`. Recommended: the base stays a real machine, and one option gives the silent one.
> - **(b)** The base has no sound chip at all, and the AY is an option.

### 4.2 Options

An option is a named change of the base, of one of four kinds. Every one is checked before the machine is made.

| Kind | Example | What it changes | Checked by |
|:--|:--|:--|:--|
| **Card** (a slot) | `zxbus.1 = neogs`, `zxbus.1.ram = 4m`, `ay-socket = tsfm`, `edge.1 = plusd` | the slot set, through `SlotManager` | the slot planner: the bus takes the card, conflicts, the fit |
| **Built-in switch** | `builtin.covox = off` | a switchable device of the board | the machine's slot declaration |
| **Setting** | `ram = 512`, `ram_power_on = zero`, `sound = off`, `beta128.fast = 1`, `rom.set = gluk` | a typed field of the configuration | a table of settings: name, INI key, type, range, the models it applies to |
| **Preset** | `retail` | a named list of options | its items |

- **Settings are typed, not raw INI keys.** The table maps a name (`beta128.fast`) to its INI key (`[BETA128]
  Fast`), type, range, models and one line of help. So surfaces can list and validate options, and a misspelled
  option is an error, not a silently ignored key.
- **Raw `[SECTION] Key = value` stays possible** behind an explicit escape (`ini.BETA128.Fast = 1`). It covers keys
  the table does not have yet, and every report marks it as raw.
- **Presets.**
  - `retail` is the shipped file's set for that model (§5), so `PENTAGON` today means `PENTAGON + retail`.
  - Other presets can be added the same way, as named lists (for example `quiet`: `sound = off`, `ay-socket = none`).
- **Order.** The base comes first, then the options in the order given; a later option wins over an earlier one.
  For cards this is `UseSlots` on the merged set, so a card given twice in one slot is the last one, and a
  conflict between two slots is refused.

### 4.3 Naming a machine

| Form | Meaning |
|:--|:--|
| `PENTAGON` | the retail Pentagon 128K, as today (base + `retail`) |
| `PENTAGON:base` | the base alone |
| `PENTAGON:base + zxbus.1=neogs + sound=off` | the base with options |
| `PENTAGON + zxbus.2=none` | retail with one card taken out |

- **On the planes.** The model name stays as it is, and the options are a separate field:

  ```json
  {"model": "PENTAGON", "base": true, "options": {"zxbus.1": "neogs", "sound": "off"}}
  ```

  The existing `slots`, `sound` and `ram_power_on` fields become shorthands for options.
- **In `unreal-runner`.** `--base` (the base, not retail) and `--option KEY=VALUE` (repeatable).
- **One string form**, `MODEL[:base][+key=value...]`, is accepted wherever a model name is (CLI, runner,
  `--model`). It is what reports print, so a machine description can be copied back into a create request.

### 4.4 What a machine reports

Every identity block (WebAPI `GET /emulator/{id}`, the runner's status, the TTD and snapshot metadata that record the
model) gains:
- `base`: the model and its RAM;
- `options`: the list as applied;
- `preset`: when the set equals a preset (`retail`), its name;
- `source`: `base` or `retail`, for the files read.

A snapshot does not record options yet; a later step could, so that a load can recreate the card set (the slots
work's carry rules, R-OP-9, already move cards between machines).

## 5. Retail configurations in the model

The retail files are not edited. They are read by the loader exactly as today. Two things are added around them.

1. **A derivation**, built and checked by a test: `retail(model) = base(model) + options(model)`. The test does
   this for every model and RAM size:
   1. parse the retail file into `CONFIG_r`;
   2. parse the base file into `CONFIG_b`;
   3. compute the options that take `CONFIG_b` to `CONFIG_r` (the slot set by `SlotManager::ConfigOf`, the settings
      by comparing the fields of the settings table);
   4. apply them to the base and require a `CONFIG` equal to `CONFIG_r`, field by field, the slot plan included.

   A field that differs and that no option covers fails the test, naming the field. Then either the settings table
   gets an entry, or the base gets the key. This test is what "retail fits the concept" means, and it keeps it true
   when someone edits a retail file.
2. **The derived option set** is written to `data/configs/base/<folder>.retail` as a generated file. It is read by
   the reports, so they can print `preset: retail` and list what retail adds. The test checks the file is current
   (`--update` rewrites it).

The retail files' dead sections and misleading comments stay as they are. A cleanup of the retail files is a
separate decision.

## 6. Loading

1. `Config::LoadConfig(folder)` keeps reading `configs/<folder>/unreal.ini` for a retail machine: unchanged.
2. A machine with `base` reads `configs/base/<folder>.ini` into an `IniFile`, then `ParseConfig`. Every key it lacks
   takes the code default, as the ATM files already do today.
3. The options are applied to the resulting `CONFIG` through one override (`Options::Apply(CONFIG&)`):
   - settings write their fields;
   - cards and built-ins go through `SlotManager::UseSlots` on the merged slot set;
   - raw `ini.*` keys are the one exception. They are set into the `IniFile` before `ParseConfig`, because some
     fields are derived while parsing.
4. The caller's own override (`configOverride`) still runs last, as now.

Validation happens before any device exists. An unknown option, a value out of range, an option the model does not
take, or a slot conflict refuses the create with every reason at once, as the slot planner does today.

## 7. Surfaces

| Surface | Change |
|:--|:--|
| Core | `machines::Resolve` takes `MODEL[:base][+k=v...]`. `EmulatorManager::CreateEmulator*` takes a `MachineSpec {model, ram, base, options}` beside today's arguments |
| WebAPI / MCP | create / start / model switch take `base` and `options`; `GET /emulator/options?model=X` lists the options a model takes, with types and help; identities report `base`, `options`, `preset` |
| CLI | `create MODEL[:base][+k=v...]`, `options MODEL` |
| `unreal-runner` | `--base`, `--option k=v`; `--model` takes the string form; the status reports the spec. Its default stays retail, so existing commands give the same machine |
| Qt | unchanged at first: the GUI opens retail machines. A later "Machine > New with options..." can reuse the options listing |
| Docs | `docs/emulator/design/core/machine-configuration.md` (the model, the option table, the string form), the runner reference, the recipes |

## 8. Risks

| Risk | Answer |
|:--|:--|
| A base that is not the real machine (a key forgotten, a code default that differs from the hardware) | The derivation test compares every field with the retail file. Each machine's base also runs its machine's existing timing and boot tests once (`*_Test` suites created through `base` + `retail` must give the same results as retail) |
| Code defaults that make sense only for the GUI (audio rate, presentation) | Those are host settings. They are not options: the base leaves them to the front end, as retail does |
| Two ways to name the same machine diverge (`PENTAGON` vs `PENTAGON:base + retail`) | One code path: the retail machine is built from its file as now, and the derivation test proves equality |
| Option sprawl | The settings table starts with what the derivation needs and what callers asked for. Anything else is `ini.*`, marked raw |
| Snapshots and TTD recordings made on an optioned machine | They record the model today. The options join the identity (§4.4); restoring options from a snapshot is a later step |

## 9. Steps

| Step | What | Check |
|:--|:--|:--|
| 0 | A prototype: hand-written `base/pentagon128k.ini` and `base/spectrum48.ini`, loaded by a test hook; the boot and timing suites of both models on them | the suites pass; the start-up numbers of §3 |
| 1 | `CONFIG` field comparison (`ConfigDiff`): every field of `CONFIG`, the slot plan included | unit tests |
| 2 | The settings table (the keys the derivation needs) and `Options::Apply` | unit tests per kind |
| 3 | Base files for every model, written from the retail files: keys equal to the code default dropped, add-on cards dropped | the derivation test (§5) for every model and RAM size |
| 4 | `MachineSpec` in `EmulatorManager`, the string form in `machines::Resolve`, validation with every reason | tests of the refusals |
| 5 | Surfaces: WebAPI / MCP / CLI fields and the options listing, `unreal-runner` `--base` / `--option`, identities | plane tests; the runner's tests |
| 6 | Docs: the configuration reference, the runner, the recipes; `.retail` files generated | `fix-absolute-paths`, the derivation test |

Steps 0-3 can land without any surface change: they prove the model.

## 10. Open questions

- **Q1**: what the base of a machine with a sound chip on the board holds ([§4.1](#41-base)).
- **Q2**: the string form `MODEL[:base][+k=v]`. Is it needed beside the structured `base` / `options` fields, or
  are the fields enough? Recommended: both, because the runner and the CLI want one token.
- **Q3**: should snapshots carry the options, so that a load recreates the card set? Recommended: later, with the
  slots' carry rules.
- **Q4**: the default of `unreal-runner`: stay retail (recommended, so commands keep their machine), or switch to
  base?
