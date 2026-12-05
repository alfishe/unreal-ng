# TTD Studio mockups

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../../../emulator/design/debugger/time-travel-debug/README.md)

Static pictures to agree on the look of [TTD Studio](../README.md) before code. The HTML here is only a drawing
tool for the picture; the application itself is native Qt Widgets painted with `QPainter` (README R7a).

| File | What |
|------|------|
| `ttd-studio-v1.png` | v1 mockup, 2400 x 1400: skim / program monitors, inspector with pending input edits and compare, transport with the speed dial, branch tree lanes (a pending edit lane dashed), filmstrip with a hover card, phases, editable input track (moved, removed, inserted presses), ports, memory activity (read green, write magenta, exec white) |
| `ttd-studio-v1.html` | its source |
| `ttd-studio-v2.png` | v2: v1 with refined controls (owner 2026-12-02: v1 icons and buttons too primitive). Own icon set everywhere, a recessed transport with grouped buttons and a round accent Play / Pause, a step-unit segment (Frame / Line / Instr), a separate Rec from here, toggles (branch here, loop, follow, snap, fit), a jog speed bar with a centre detent, icon + label toolbar in the inspector with the delete apart, a filled primary Apply with key hints, track icons (eye, lock, type) and a branch tree with chevrons |
| `ttd-studio-v2-controls.png` | close-up of the v2 controls at 2x |
| `ttd-studio-v2.html` | its source (reads `icons.js`) |
| `ttd-studio-v3.png` | v3, the current one: v2 with a plain flat record button (the `record` icon, red, no label; owner 2026-12-02) and timeline type: Inter for names and labels, JetBrains Mono with tabular digits for times, frames and keys, ruler in m:ss with whole 5 s marks brighter |
| `ttd-studio-v3-controls.png` | close-up of the v3 transport and track headers at 2x |
| `ttd-studio-v3.html` | its source (reads `icons.js` and `fonts/`) |
| `ttd-studio-v4-find.png` | v4 (README §7.2-7.4, in the look of the built app, 1600 x 1000): Find, the find bar over the timeline (Memory `lives` becomes 0), the Found row and the Found tab with three hits, the playhead on the selected one; Watch tracks under the input track (values, hex values, a graph, values) |
| `ttd-studio-v4-why.png` | v4 Why: the Why tab with the cause chain of `lives = 0` at the playhead (store <- computed <- load <- store ..., a stop at depth with Follow), its links as dots on the Why row |
| `ttd-studio-v4-watch.png` | v4 Watch management: the Add watch form (a label, size, format, view, name; kept with the recording) and a watch's menu (Why is it 0 here?, find next change, move, remove) |
| `ttd-studio-v4.html` | its source; the state by the URL hash `#find`, `#why`, `#watch` |
| `ttd-studio-v5-collapsed.png` | v5 (README §7.0): the timeline collapsed, the default: markers, branch lanes, a large filmstrip; the blocks hidden, no calls but branches and thumbnails |
| `ttd-studio-v5-expanded.png` | v5 expanded (`▾ main` or `E`): the blocks under a smaller filmstrip, each with its header (fold, menu): Input, Phases, Find (folded to its hit ticks), Watches, Counters (OUT #FE, OUT AY, RAM changed: the loader and the music are seen at once), Memory (CPU 64K: write / read / exec; the tape filling RAM, the screen, the game code) |
| `ttd-studio-v5.html` | its source; the state by the URL hash `#collapsed`, `#expanded` |
| `fonts/` | Inter 4.1 (400/500/600) and JetBrains Mono 2.304 (400/500/700), WOFF2, both SIL OFL 1.1 (licence texts beside them). The app bundles the same faces as Qt resources (`QFontDatabase::addApplicationFont`) so the type is the same on every host |
| `icons/` | the icon set, 42 SVGs: 24 x 24 grid, 1.75 px round strokes, `currentColor` (`gen_icons.py` writes them and `icons.js`). The app takes them as Qt resources, recolored per theme token |
| `img/` | ZX screens used in it: `solkey.png`, `example.scr.png` from `testdata` `.scr` files (`scr2png.py`), `boot0.png` and `load0..7.png` (a screen loading from tape) from `genframes.py` |

Render again (headless, no window):

```bash
python3 scr2png.py <file.scr> img/<name>.png <border 0-7>
python3 genframes.py
python3 gen_icons.py
"<Chrome>" --headless=new --hide-scrollbars --allow-file-access-from-files --virtual-time-budget=3000 \
  --window-size=2400,1400 --screenshot="$PWD/ttd-studio-v3.png" "file://$PWD/ttd-studio-v3.html"
```

The numbers in the picture (frames, timings, sizes) are illustrative, not measured.
