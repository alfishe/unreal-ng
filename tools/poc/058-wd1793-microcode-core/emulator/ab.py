#!/usr/bin/env python3
"""ab.py RUNNER ROM ROUNDS SECONDS NAME=DISK... : host time of whole emulator runs, current controller against the
microcode core (POC 058). The runs alternate, one at a time; a disk with a leading "-" is inserted but not started."""
import os
import re
import statistics
import subprocess
import sys

runner, rom, rounds, seconds = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
print(f"{'workload':<14}{'current ms':>12}{'microcode ms':>14}{'ratio of medians':>18}{'paired, min..max':>22}{'words':>12}")
for item in sys.argv[5:]:
    name, disk = item.split("=", 1)
    options = ["--no-autostart"] if disk[0] == "-" else []
    times, words = {"old": [], "new": []}, "-"
    for i in range(rounds + 1):
        for kind in (("old", "new") if i % 2 else ("new", "old")):
            env = dict(os.environ, NO_FASTDISK="1", VG93_STATS="1")
            env.pop("VG93_ROM", None)
            if kind == "new":
                env["VG93_ROM"] = rom
            r = subprocess.run([runner, "--disk", disk.lstrip("-"), "--seconds", seconds, "--no-status", *options],
                               env=env, capture_output=True, text=True, timeout=100)
            if i:  # the first round warms the caches
                times[kind].append(int(re.search(r"wall (\d+) ms", r.stdout).group(1)))
            if kind == "new":
                words = re.search(r"vg93: (\d+) words", r.stderr).group(1)
    old, new = (statistics.median(times[k]) for k in ("old", "new"))
    pairs = sorted(b / a for a, b in zip(times["old"], times["new"]))
    print(f"{name:<14}{old:>12.0f}{new:>14.0f}{new / old:>18.3f}{pairs[0]:>13.2f}..{pairs[-1]:.2f}{words:>15}", flush=True)
