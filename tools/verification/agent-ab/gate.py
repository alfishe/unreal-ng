#!/usr/bin/env python3
"""The agent benchmark as a gate: every task a few rounds (each run its own unreal-qt), the means against the limits
(a regression fails the gate) and the targets (the efficiency plan's goals, reported), optionally beside an earlier
run of the gate.

  gate.py --qt <unreal-qt> --tag <name> [--rounds 3] [--tasks src,bin,...] [--parallel 4] [--baseline <tag>]
  gate.py --report <tag> [--baseline <tag>]          the table of runs made before, nothing run

Runs land in <repo>/scratch/agent-ab/<tag>/<task>-<round>/ (show.py reads one). A full gate (8 tasks x 3 rounds) costs
about $13 of model use and 20 minutes with 4 runs at a time. Exit code 0: every run solved and every limit kept.
"""
import argparse
import concurrent.futures
import json
import os
import subprocess
import sys

import tasks

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
RESULTS = os.path.join(REPO, 'scratch', 'agent-ab')


def run_one(qt, tag, task, round_, extra):
    out = os.path.join(RESULTS, tag, f'{task}-{round_}')
    if os.path.exists(os.path.join(out, '.ab-summary.json')):
        return out   # kept from an interrupted gate
    log = out + '.log'
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(log, 'w') as f:
        subprocess.run([sys.executable, os.path.join(HERE, 'run.py'), '--qt', qt, '--task', task, '--out', out, *extra],
                       stdout=f, stderr=subprocess.STDOUT)
    return out


def load(tag):
    """{task: [summary, ...]} of a gate's runs"""
    runs = {}
    folder = os.path.join(RESULTS, tag)
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        path = os.path.join(folder, name, '.ab-summary.json')
        if os.path.exists(path):
            summary = json.load(open(path))
            runs.setdefault(summary['task'], []).append(summary)
    return runs


def mean(runs, key):
    return sum(r.get(key) or 0 for r in runs) / len(runs)


def report(tag, baseline, outs=()):
    """The table; False when a run failed, a limit was missed, a run of `outs` left no summary or there was no run"""
    runs, base = load(tag), load(baseline) if baseline else {}
    failures = []
    for out in outs:
        if not os.path.exists(os.path.join(out, '.ab-summary.json')):
            # The run never got to the agent (the emulator did not start, sjasmplus missing): its log says why
            lines = open(out + '.log').read().strip().splitlines() if os.path.exists(out + '.log') else []
            failures.append(f"{os.path.relpath(out, RESULTS)}: no result ({lines[-1] if lines else 'no log'})")
    if not runs:
        failures.append(f'no run of {tag} has a result')
    width = max(8, len(tag), len(baseline or ''))   # the whole tags: two that share a prefix stay apart
    print(f"{'task':6} {'gate':{width}} {'solved':>6} {'cost':>7} {'calls':>6} {'req':>5} {'time':>6}  {'limit':>12}  {'target':>12}"
          f"  per-run cost")
    for task in tasks.TASKS:
        for name, group in ((baseline, base.get(task)), (tag, runs.get(task))):
            if not group:
                continue
            cost, calls = mean(group, 'cost_usd'), mean(group, 'tool_calls')
            solved = sum(1 for r in group if r.get('ok'))
            limit, target = tasks.LIMITS.get(task), tasks.TARGETS.get(task)
            marks = ''
            if name == tag:
                if solved < len(group):
                    failures.append(f'{task}: {len(group) - solved} of {len(group)} runs not solved')
                if limit and (cost > limit[0] or calls > limit[1]):
                    failures.append(f'{task}: ${cost:.2f} / {calls:.0f} calls over the limit ${limit[0]:.2f} / {limit[1]}')
                    marks += ' LIMIT'
                if target and (cost > target[0] or calls > target[1]):
                    marks += ' (target missed)'
            print(f"{task:6} {name:{width}} {solved:>3}/{len(group):<2} ${cost:6.2f} {calls:6.1f} {mean(group, 'model_requests'):5.1f}"
                  f" {mean(group, 'duration_s'):5.0f}s  {'$%.2f/%d' % limit if limit else '-':>12}"
                  f"  {'$%.2f/%d' % target if target else '-':>12}  "
                  + ' '.join('$%.2f' % (r.get('cost_usd') or 0) for r in group) + marks)
    total = sum(r.get('cost_usd') or 0 for group in runs.values() for r in group)
    print(f'\n{tag}: {sum(len(g) for g in runs.values())} runs, ${total:.2f}')
    for failure in failures:
        print('FAIL ' + failure)
    if not failures:
        print('PASS: every run solved, every limit kept')
    return not failures


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--qt', help='unreal-qt binary')
    parser.add_argument('--tag', help='the name of this gate run (its folder under scratch/agent-ab/)')
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument('--tasks', default=','.join(tasks.TASKS))
    parser.add_argument('--parallel', type=int, default=4)
    parser.add_argument('--baseline', help='an earlier gate tag shown beside this one')
    parser.add_argument('--report', metavar='TAG', help='only print the table of an earlier gate run')
    parser.add_argument('--model', default='opus')
    parser.add_argument('--contender', choices=['full', 'skills', 'minimal'], default='full',
                        help='minimal: the acts against a typical plugin\'s primitives (a comparison, not a gate)')
    args = parser.parse_args()

    if args.report:
        return 0 if report(args.report, args.baseline) else 1
    if not args.qt or not args.tag:
        parser.error('--qt and --tag are required to run the gate')
    chosen = [t for t in args.tasks.split(',') if t]
    unknown = [t for t in chosen if t not in tasks.TASKS]
    if unknown:
        parser.error(f'unknown tasks {unknown}; tasks: {",".join(tasks.TASKS)}')
    qt = os.path.abspath(args.qt)
    jobs = [(task, r) for r in range(1, args.rounds + 1) for task in chosen]
    outs = []
    with concurrent.futures.ThreadPoolExecutor(args.parallel) as pool:
        for out in pool.map(lambda job: run_one(qt, args.tag, job[0], job[1], ['--model', args.model, '--contender', args.contender]), jobs):
            print('done', os.path.relpath(out, RESULTS), flush=True)
            outs.append(out)
    return 0 if report(args.tag, args.baseline, outs) else 1


if __name__ == '__main__':
    sys.exit(main())
