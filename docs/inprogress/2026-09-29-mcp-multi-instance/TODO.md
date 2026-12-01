# TODO — MCP Bridge Multi-Instance Support

Status: phase 1 done (the MCP port override); the bridge's `manage_instances` and the
rest are not started, nobody on them.

See [proposal.md](proposal.md) for goals, design, and open questions.

## Remaining

- [ ] Resolve open question #1 (bridge-side intercept vs. JSON-RPC layer)
      before starting implementation.
- [x] Phase 1: `UNREAL_MCP_PORT` env-var override in
      `core/automation/mcp/src/automation-mcp.cpp` (`a5e594912`, 2026-10-02); the
      port plan with `--port-base auto` gives each process its own ports
      (`2d4e8cc5a`, 2026-11-25).
- [ ] Phase 2: `manage_instances` tool (`list`/`select`/`add`/`remove`),
      in-memory candidate list.
- [ ] Phase 3: config-file-backed candidate persistence.
- [ ] Documentation: `docs/features/mcp/README.md`, `.recipe/mcp/multi-instance.md`,
      `docs/emulator/design/control-interfaces/cli-interface.md`,
      `core/automation/mcp/README.md`.
