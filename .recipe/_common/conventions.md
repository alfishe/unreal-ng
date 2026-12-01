# Conventions used by every recipe

The transport notes, notation and session rules every recipe assumes. Start at the [agent entry](../README.md); the
full catalog is [INDEX.md](../INDEX.md).

Battle-tested, copy-pasteable recipes for AI agents (and humans) driving the
Unreal-NG emulator through its two automation surfaces:

- **WebAPI** — REST over HTTP, `http://localhost:8090/api/v1/...`
- **MCP** — Model Context Protocol, `POST http://localhost:8092/mcp`
  (or the stdio bridge `cmake-build-release/bin/unreal-mcp-bridge`, already
  wired in the repo root `.mcp.json`)

Every recipe carries two sections — **MCP (preferred)** and **WebAPI** — plus
a short transport note at the top. **MCP is the preferred transport**: start
with the MCP section. Use the WebAPI section only when a step runs through
host-side Python tools (they speak plain HTTP) or when MCP is unavailable
(server/bridge fault). Recipes show the exact requests, the response fields
worth asserting on, and the pitfalls that actually bite (409s, feature gates,
drive restrictions, pause races).

- `EMU_ID` is the instance UUID returned by `POST /api/v1/emulator/start`.
  MCP recipes pass `target: "auto"` instead and let the server resolve it.
- `BASE` is `http://localhost:8090/api/v1` for WebAPI recipes.
- Shell examples are bash + `jq`; MCP examples are raw JSON-RPC 2.0 bodies for
  `curl -X POST http://localhost:8092/mcp`.
- **MCP notation:** recipes write MCP calls compactly as `tool {"args"}` —
  expand into the standard `tools/call` envelope shown in
  [_common/transports.md](transports.md).
- Every file path passed to the emulator must be **readable by the emulator
  process** (it loads it server-side). The MCP bridge can additionally upload
  a file that exists on the *agent's* machine (embedded content).
- Test artifacts (`.trd`, `.tap`, `.sna`, traces, `.ttd` dumps) belong in
  `scratch/` — never in the project root.
- **Automation sessions.** For a long automated job, take run control first: MCP
  `control_execution {"action":"take_control","client":"<your name>"}`, WebAPI
  `POST $BASE/emulator/$EMU_ID/control/session` (then the returned id in the
  `X-Unreal-Session` header), CLI `session take <name>`, Lua / Python
  `take_control("<name>")`. The user sees it in the GUI and can **take control
  back**. A client that changes the machine without one gets a session
  implicitly (the automation gate): the reply says so (`automation_session`, the
  `X-Unreal-Session*` headers, an MCP note) and advises taking it explicitly. An
  explicit take takes over another client's implicit session (never an explicit
  one); a refusal `held_by_other` names the holder and how to resolve it, and a
  release without the id ends your own implicit session
  ([transports](transports.md)). If the user takes control back, the
  session's calls answer `revoked_by_user` (WebAPI 409,
  `retry: false`; Python `ControlRevoked`). **Stop. Do not retry, do not take
  control again by yourself - ask the user.** A re-take by the same client is
  refused (`revoked_cooldown`) until the user allows it.
- **Companion clients are the user, not you.** A device the user paired at the
  GUI (`companion_manage list`) acts as the user's hands: its changes open no
  session. An agent never acts as one, never asks to pair, and revokes one only
  when the user asks. A companion may take control back from your session, as
  the GUI can: you then get `revoked_by_user` as above.
