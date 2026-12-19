# Base machine configurations: TODO

Design: [design.md](design.md). Plan row: [#129](../PLAN.md).

| Step | What | State |
|:--|:--|:--|
| — | Prerequisites, landed with the design: `[SOUND] Enabled` read at creation (WebAPI / MCP `sound: false`, `unreal-runner` sound off without `--audio`); features.ini no longer written by every switch | done |
| — | Owner's answers to Q1-Q4 | todo |
| 0 | Prototype bases for `pentagon128k` and `spectrum48`, their boot and timing suites | in progress: a 90-key Pentagon ran Across the Edge identically to retail (design §3.1); the suites and the 48K are left |
| 1 | `ConfigDiff`: field-by-field `CONFIG` comparison, the slot plan included | todo |
| 2 | Settings table, `Options::Apply` | todo |
| 3 | Base files for every model; the derivation test retail = base + options | todo |
| 4 | `MachineSpec` in `EmulatorManager`, the string form, validation | todo |
| 5 | Surfaces: WebAPI / MCP / CLI, `unreal-runner` `--base` / `--option`, identities | todo |
| 6 | Docs and generated `.retail` files | todo |
