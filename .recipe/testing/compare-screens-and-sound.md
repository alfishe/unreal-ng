# Recipe: Comparing pictures and sound (SSIM, the WAV comparator)

Goal: say whether two runs look and sound the same when byte equality is too strict: two machines, two emulators,
two builds, a recording against a reference. Pictures by SSIM (one number per frame, 1.0 = identical), sound by
spectrum and envelope with the time shift and drift between the two.

| Question | Use |
|:--|:--|
| Is this frame the reference picture (within flashing / a pixel)? | plan `expect_screen similar` ([test-plans](test-plans.md)), or `unreal-ssim a.png b.png` |
| Two frame sequences (ours vs another emulator), with a time offset? | `unreal-ssim dirA dirB --search` |
| Does the music sound the same on two machines / builds? | `audio_capture to_file` on each, `unreal-wavcmp ref.wav test.wav` |
| Exact equality | `screen_digest` / `expect_screen digest`; `cmp` of the WAVs |

Both tools are in the build's `bin/` (`unreal-ssim`, `unreal-wavcmp`; ported from Inspeccy, the same reports). Answers
captured live (2026-12-11).

## Pictures

The plan's reference picture of Dizzy X after a walk and a jump, and the picture of the same plan without the jump
(both `capture area=screen`, 256 x 192):

```bash
unreal-ssim dizzy-ref.png dizzy-nojump.png
```

```text
1 frames in dizzy-ref.png, 1 in dizzy-nojump.png, 256x192 each
offset +0: 1 frame pairs   mean SSIM 0.6326   median 0.6326   min 0.6326   max 0.6326
   frames above 0.9:  0.0%   above 0.7:  0.0%   below 0.5:  0.0%
```

The same file against itself reads 1.0000. `--min-ssim 0.98` turns the comparison into a check (exit 1 and
`unreal-ssim: mean SSIM 0.6326 below --min-ssim 0.98`).

**Sequences:** two folders of numbered frames (`f001.png` ...). `--search --search-range 20` finds the frame offset
between them (one emulator starts a frame later), `--worst N` lists the worst pairs, `--windows 3` splits the frames
into parts. Inspeccy's `--video-out` BMPs are 352 x 288 with the border: crop them to the 256 x 192 screen at (48, 48)
first, as `tools/verification/headless/ate_acceptance.py` does.

In a plan the same comparison is one step, the live frame against a PNG:

```json
{"op": "expect_screen", "name": "the same room", "similar": {"reference": "/abs/scratch/dizzy-ref.png", "min_ssim": 0.98, "area": "screen"}}
```

## Sound

Capture each run to a WAV while it runs (`to_file`: no 30 s limit), then compare. Across the Edge part 2, 20 s of the
master mix on a Pentagon and on a 128K:

```text
emulator_manage   {"action":"preset","model":"pentagon","replace":true}
load_software     {"path":"/abs/testdata/loaders/sna/across-the-edge-second.sna"}
capture_media     {"action":"audio_capture","seconds":20,"to_file":true,"path":"/abs/scratch/ate2-pentagon.wav"}
control_execution {"action":"run_frames","frames":1010}
```

```text
Audio capture armed to /abs/scratch/ate2-pentagon.wav - run the machine and poll audio_status (file_closed)
```

(the same with `"model":"128k"` into `ate2-128k.wav`), then:

```bash
unreal-wavcmp ate2-pentagon.wav ate2-128k.wav --verbose
```

```text
  win   3.99s  env_r +0.521  shift   +34.8 ms
  win   5.99s  env_r +0.524  shift   +46.4 ms
  ...
spectral corr : 0.3760   (428 frames scored)
envelope corr : 0.2920   (usable)
raw-wave corr : 0.0030   (diagnostic; phase-sensitive)
rms level     : ref 0.0775  test 0.1055  ratio 1.360
drift         : +8.721 ms/s (possible timing drift)

verdict: FAIL (spectral 0.376 vs 0.75, envelope 0.292 vs 0.6)
```

Read it: the music is the same tune, but the 128K plays it faster (`drift +8.7 ms/s`: its 70908 T frames come at
50.08 Hz against the Pentagon's 49.65 Hz, and the player ticks once a frame), so the windows slide apart and the
correlations fall. The level differs too (the presets' sound cards). Two Pentagon runs give byte-identical WAVs and:

```text
spectral corr : 1.0000   (429 frames scored)
envelope corr : 1.0000   (usable)
raw-wave corr : 1.0000   (diagnostic; phase-sensitive)
rms level     : ref 0.0775  test 0.0775  ratio 1.000
drift         : +0.000 ms/s (small measured drift)

verdict: PASS (spectral 1.000 vs 0.75, envelope 1.000 vs 0.6)
```

Options: `--skip-s S` skips a start (a loader's silence), `--max-shift-s S` the shift searched, `--min-spec` /
`--min-env` the pass thresholds. One device instead of the mix: `audio_capture` `source` (`ay1`, `beeper`, `gs`...,
`inspect_state aspects:["audio_mixer"]` lists them).

## Pitfalls

- `audio_capture` without `to_file` keeps the samples in memory and writes its WAV to a temporary folder of the
  emulator's host, not to `path`; with `to_file` the call only arms the capture: run the machine, then read the file.
- A silent device compares as nothing: check `peak` in `inspect_state aspects:["audio_mixer"]` first (Insult part 1
  plays no AY: every register 0).
- SSIM of a whole frame hides a small sprite: compare `area: "screen"`, or crop to the region that matters.
