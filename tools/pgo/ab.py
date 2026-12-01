#!/usr/bin/env python3
"""A/B of two unreal-qt packages on the PGO held-out set: the scenarios of corpus.py the training never ran.

Each round starts A, then B (the order flips every round), headless, and times every held-out scenario: the machine
is created and loaded, runs `warmup` frames untimed, then `frames` timed. The answer per scenario is the best round
of each package, the change B against A, and the spread of A's own rounds (its A/A noise): a change inside the spread
is no change. The change of the medians is printed beside it (a host whose clock ramps slowly can spoil the best
round of either package; the median is the steadier figure there).

Usage: ab.py <A unreal-qt> <B unreal-qt> [--rounds 3] [--port-base 18920] [--only <text>]
       A is the reference (the plain LTO package), B the candidate (the PGO package of the same commit).
Guide: tools/pgo/README.md
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import corpus  # noqa: E402

WAIT_SCRIPT = 'io.read("*l")\nreturn 0\n'


def time_package(binary, scenarios, port_base, scratch):
    """One round of one package: ms per frame for every scenario (None when it failed)"""
    script = os.path.join(scratch, 'wait.lua')
    with open(script, 'w') as f:
        f.write(WAIT_SCRIPT)
    times = {}
    log_path = os.path.join(scratch, 'ab-unreal-qt.log')
    with open(log_path, 'w') as log:
        process = subprocess.Popen([binary, '--headless', '--script', script, '--exit-on-script'],
                                   env=corpus.app_env(port_base), stdin=subprocess.PIPE, stdout=log,
                                   stderr=subprocess.STDOUT)
        try:
            api = corpus.Api(port_base)
            api.wait_up(process)
            corpus.pause_all(api)
            for scenario in scenarios:
                name = corpus.label(scenario)
                try:
                    with corpus.Machine(api, scenario) as machine:
                        if scenario.get('warmup'):
                            machine.run_frames(scenario['warmup'])
                        start = time.perf_counter()
                        machine.run_frames(scenario['frames'])
                        times[name] = 1000.0 * (time.perf_counter() - start) / scenario['frames']
                        machine.check_expected()
                except RuntimeError as error:
                    print(f'  {name}: FAILED: {error}', file=sys.stderr)
                    times[name] = None
        finally:
            process.stdin.close()
            try:
                process.wait(timeout=120)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    return times


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('a', help='reference unreal-qt (plain LTO)')
    parser.add_argument('b', help='candidate unreal-qt (PGO)')
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument('--port-base', type=int, default=18920)
    parser.add_argument('--only', help='only the held-out scenarios whose path or model contains this text')
    parser.add_argument('--raw', help='also write every round\'s ms per frame to this JSON file')
    args = parser.parse_args()

    scenarios = [s for s in corpus.SCENARIOS if s['set'] == 'holdout']
    if args.only:
        scenarios = [s for s in scenarios if args.only in corpus.label(s)]
    if not scenarios:
        parser.error('no held-out scenario matches')
    results = {'A': [], 'B': []}
    with tempfile.TemporaryDirectory(prefix='pgo-ab-') as scratch:
        for round_index in range(args.rounds):
            order = ('A', 'B') if round_index % 2 == 0 else ('B', 'A')
            for which in order:
                binary = args.a if which == 'A' else args.b
                print(f'round {round_index + 1}/{args.rounds}: {which}', flush=True)
                results[which].append(time_package(binary, scenarios, args.port_base, scratch))

    if args.raw:
        with open(args.raw, 'w') as f:
            json.dump(results, f, indent=1)

    def median(values):
        values = sorted(values)
        middle = len(values) // 2
        return values[middle] if len(values) % 2 else (values[middle - 1] + values[middle]) / 2

    print()
    print(f"{'scenario':52} {'A ms':>8} {'B ms':>8} {'change':>8} {'A spread':>9} {'median':>8}")
    changes, median_changes = [], []
    for scenario in scenarios:
        name = corpus.label(scenario)
        a = [r[name] for r in results['A'] if r.get(name) is not None]
        b = [r[name] for r in results['B'] if r.get(name) is not None]
        if not a or not b:
            print(f'{name:52} {"failed":>8}')
            continue
        best_a, best_b = min(a), min(b)
        change = 100.0 * (best_b - best_a) / best_a
        spread = 100.0 * (max(a) - min(a)) / best_a
        median_change = 100.0 * (median(b) - median(a)) / median(a)
        changes.append(change)
        median_changes.append(median_change)
        flag = '  slower beyond the spread' if change > spread else ''
        print(f'{name:52} {best_a:8.3f} {best_b:8.3f} {change:+7.1f}% {spread:8.1f}% {median_change:+7.1f}%{flag}')
    if changes:
        print(f"{'mean change':52} {'':8} {'':8} {sum(changes) / len(changes):+7.1f}% {'':9} "
              f"{sum(median_changes) / len(median_changes):+7.1f}%")
    return 0


if __name__ == '__main__':
    sys.exit(main())
