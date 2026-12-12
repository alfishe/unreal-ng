# unreal-runner

A Qt-free one-shot runner of the core: one machine, the media, a budget or a test plan, then files (status JSON,
screenshot, checkpoint, WAV) and an exit code. No window, no automation servers, no ports.

```sh
tools/build/build.sh unreal-runner
cmake-build-agent-release/bin/unreal-runner --model 48K game.tzx --seconds 60 --screenshot end.png
```

- `src/runneroptions.*`: the command line (everything refused there is exit 4, before the core starts).
- `src/runner.*`: the run. Media go through the core's loaders, the budget becomes a test plan
  (`core/src/debugger/plan`), and the status is written at the end.
- `src/main.cpp`: the entry point.
- `tests/`: `unreal-runner-tests` (options, output policy, whole runs in the process).

Reference: [docs/emulator/tools/unreal-runner.md](../../docs/emulator/tools/unreal-runner.md).
