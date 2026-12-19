#!/usr/bin/env python3
"""A full sanitizer run of a test binary (core-tests, unreal-qt-tests): build, shards in parallel, one summary.

    tools/sanitize/full_run.py tsan                  # configure (once), build, run, summary
    tools/sanitize/full_run.py asan --shards 16
    tools/sanitize/full_run.py ubsan                 # UBSan alone: Linux, where ASan + UBSan does not link
    tools/sanitize/full_run.py tsan --no-build --filter 'Emulator*'
    tools/sanitize/full_run.py tsan --binary unreal-qt-tests   # the Qt front end's tests, offscreen
    tools/sanitize/full_run.py tsan --filter 'Dezog*' --copies 8 --repeat 50   # a flake: 400 runs of each test
    tools/sanitize/full_run.py plain --filter 'Dezog*' --copies 40 --repeat 5  # the same on the plain release build

plain is no sanitizer: the release build of tools/build/test.sh (BUILD_DIR, default cmake-build-agent-release),
without setarch, sanitizer options or a stretched time scale, so its tests wait as in test.sh and CI; a flake that
needs the load of many processes and the release build's speed shows here and not under a sanitizer.

The build directory is cmake-build-<san> of this checkout (tools/sanitize/configure.sh makes it the first time), built
with tools/build/build.sh <binary>. The shards run through the machine's test pool (tools/build/slot.sh test, which
lowers their priority), each with its own log in the output folder (default scratch/sanitize/<san>-full/, emptied
first; scratch/sanitize/<san>-qt/ for unreal-qt-tests, run with QT_QPA_PLATFORM=offscreen).
The core-tests shards are dealt by the times of the previous full run of the same build and tier (bin/test-times or
bin/test-times-long; round-robin the first time, with --filter or --copies).
The summary goes to the terminal and to summary.txt there:

- the exit status of each shard, the tests passed, the tests failed;
- the sanitizer reports (SUMMARY lines, each site once with its count), UBSan's runtime errors;
- TSan: which suppressions of tools/sanitize/tsan.supp matched and how often (an entry that never matches is stale).

A flaky test: --copies M runs M copies of the filtered tests at once instead of shards (the load a flake needs),
--repeat N runs them N times in each process (--gtest_repeat); the summary adds a line per test with its passes and
failures over the M x N runs. Logs in scratch/sanitize/<san>-repeat/ by default.

Exit status 0: every shard passed and nothing was reported. A run takes tens of minutes: start it detached
(nohup / setsid nohup); a background shell command killed at its time limit takes the shards with it.

Defaults per sanitizer (TSAN_OPTIONS / ASAN_OPTIONS / UBSAN_OPTIONS of the caller come after them and win):
TSan halt_on_error=0 (every report, not the first), the repo's suppressions, the matched ones printed; macOS also a
dSYM next to the binary and LLVM's llvm-symbolizer when Homebrew has it (atos under many shards leaves frames <null>,
which escape the suppressions), abort_on_error=0 (exit code 66, not abort() and a crash report). ASan
halt_on_error=1, detect_leaks=0 (abort_on_error=0 on macOS too) (leaks: docs/testing/sanitizers.md section 9);
UBSan print_stacktrace=1 and tools/sanitize/ubsan.supp (test-code patterns only).
UNREAL_TEST_TIME_SCALE=5 unless set (not for plain): the tests' waits stretch under the sanitizer's slowdown with many shards at once.
Linux: the build and the tests under setarch -R (TSan's fixed shadow layout and the kernel's high mmap_rnd_bits).
Guide: docs/testing/sanitizers.md
"""
import argparse
import glob
import os
import platform
import re
import shutil
import signal
import subprocess
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
LINUX = platform.system() == 'Linux'
MACOS = platform.system() == 'Darwin'
SANITIZERS = ['tsan', 'asan', 'ubsan']


def parse():
    cores = os.cpu_count() or 2
    p = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    p.add_argument('sanitizer', choices=SANITIZERS + ['plain'], help='plain: the release build of test.sh')
    p.add_argument('--shards', type=int, default=min(24, max(2, cores // 2)),
                   help='shards at once (default: half the cores, at most 24)')
    p.add_argument('--binary', choices=['core-tests', 'unreal-qt-tests'], default='core-tests')
    p.add_argument('--build-dir', help='default: cmake-build-<sanitizer> of this checkout; plain: BUILD_DIR or '
                                       'cmake-build-agent-release')
    p.add_argument('--no-build', action='store_true', help='run the binary as it is')
    p.add_argument('--filter', help='--gtest_filter for every shard')
    p.add_argument('--out', help='default: scratch/sanitize/<sanitizer>-full (-qt, -repeat)')
    p.add_argument('--copies', type=int, default=0,
                   help='run this many copies of the --filter tests at once instead of shards (a flake hunt)')
    p.add_argument('--repeat', type=int, default=1, help='--gtest_repeat of each shard or copy (default 1)')
    p.add_argument('--shard-timeout', type=int, default=5400, help='seconds before a shard is killed (default 5400)')
    p.add_argument('--in-slot', action='store_true', help=argparse.SUPPRESS)
    args = p.parse_args()
    if args.copies and not args.filter:
        p.error('--copies repeats the --filter tests: give --filter')
    if args.copies < 0 or args.repeat < 1:
        p.error('--copies >= 0, --repeat >= 1')
    return args


def setarch(args):
    if args.sanitizer == 'plain':
        return []  # TSan's shadow layout needs it; a plain run is test.sh's, which does not
    return ['setarch', platform.machine(), '-R'] if LINUX and shutil.which('setarch') else []


def build(args, build_dir):
    if args.sanitizer != 'plain' and not os.path.exists(os.path.join(build_dir, 'CMakeCache.txt')):
        if os.path.abspath(build_dir) != os.path.join(ROOT, 'cmake-build-' + args.sanitizer):
            sys.exit('full_run: %s is not configured (tools/sanitize/configure.sh makes cmake-build-%s)'
                     % (build_dir, args.sanitizer))
        print('== configure: tools/sanitize/configure.sh %s' % args.sanitizer, flush=True)
        if subprocess.call([os.path.join(ROOT, 'tools', 'sanitize', 'configure.sh'), args.sanitizer], cwd=ROOT):
            sys.exit('full_run: configure failed')
    print('== build: %s in %s' % (args.binary, build_dir), flush=True)
    env = dict(os.environ, BUILD_DIR=build_dir)
    rc = subprocess.call(setarch(args) + [os.path.join(ROOT, 'tools', 'build', 'build.sh'), args.binary], cwd=ROOT,
                         env=env)
    if rc:
        sys.exit('full_run: the build failed (%d)' % rc)


def options(args, binary):
    """The sanitizer environment of every shard: the defaults, then the caller's"""
    env = {}
    if args.sanitizer == 'plain':
        pass  # the caller's environment as it is, UNREAL_TEST_TIME_SCALE too
    elif args.sanitizer == 'tsan':
        tsan = ['halt_on_error=0', 'print_suppressions=1',
                'suppressions=' + os.path.join(ROOT, 'tools', 'sanitize', 'tsan.supp')]
        if MACOS:
            llvm = None
            if shutil.which('brew'):
                try:
                    prefix = subprocess.run(['brew', '--prefix', 'llvm'], capture_output=True, text=True).stdout.strip()
                    llvm = os.path.join(prefix, 'bin', 'llvm-symbolizer') if prefix else None
                except OSError:
                    llvm = None
            if llvm and os.path.exists(llvm):
                tsan.append('external_symbolizer_path=' + llvm)
        if args.binary == 'unreal-qt-tests' and not MACOS:
            # Qt's libraries are not instrumented and hand work between their pool threads through futexes TSan
            # cannot see: the new / delete / malloc they call would be reported as races between Qt's own threads.
            # macOS ignores the interceptors called from non-instrumented modules by default; Linux the same here
            tsan.append('ignore_noninstrumented_modules=1')
        if MACOS:
            # macOS defaults to abort_on_error=1: a run with reports ends in abort() (exit -6 and a crash report in
            # DiagnosticReports) instead of TSan's exit code 66 as on Linux
            tsan.append('abort_on_error=0')
        env['TSAN_OPTIONS'] = ':'.join(tsan + [os.environ.get('TSAN_OPTIONS', '')]).rstrip(':')
    else:
        if args.sanitizer == 'asan':
            asan = ['halt_on_error=1', 'detect_leaks=0']
            if MACOS:
                asan.append('abort_on_error=0')  # exit code 1 as on Linux, not abort() and a crash report
            env['ASAN_OPTIONS'] = ':'.join(asan + [os.environ.get('ASAN_OPTIONS', '')]).rstrip(':')
        # asan carries UBSan on macOS; ubsan is UBSan alone (Linux, where the two do not fit one binary)
        ubsan = ['print_stacktrace=1', 'suppressions=' + os.path.join(ROOT, 'tools', 'sanitize', 'ubsan.supp')]
        env['UBSAN_OPTIONS'] = ':'.join(ubsan + [os.environ.get('UBSAN_OPTIONS', '')]).rstrip(':')
    if args.sanitizer != 'plain':
        env['UNREAL_TEST_TIME_SCALE'] = os.environ.get('UNREAL_TEST_TIME_SCALE', '5')
    if args.binary == 'unreal-qt-tests':
        env['QT_QPA_PLATFORM'] = os.environ.get('QT_QPA_PLATFORM', 'offscreen')
        lavapipe = '/usr/share/vulkan/icd.d/lvp_icd.json'
        if args.sanitizer == 'tsan' and not MACOS and os.path.exists(lavapipe) and 'VK_DRIVER_FILES' not in os.environ:
            # The GPU driver (NVIDIA's) crashes under TSan (a SEGV in the driver's own threads): the Vulkan tests run
            # on Mesa's software rasterizer, which also leaves a shared GPU alone
            env['VK_DRIVER_FILES'] = lavapipe
            env['VK_ICD_FILENAMES'] = lavapipe
    return env


def run_shards(args, binary, out):
    if MACOS and args.sanitizer == 'tsan':
        print('== dsymutil %s' % args.binary, flush=True)
        subprocess.call(['dsymutil', binary, '-o', binary + '.dSYM'], stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL)
    env = dict(os.environ, **options(args, binary))
    # Copies: every process runs all the filtered tests (no sharding); shards: gtest splits the tests between them
    processes = args.copies or args.shards
    if not args.copies:
        env['GTEST_TOTAL_SHARDS'] = str(args.shards)
    # core-tests deals its shards by the times of the previous run of the same binary and tier (TestSchedule, as
    # test.sh does): dealt round-robin, the TSan long tier's 24 shards ended between 17.7 and 61.4 min, dealt by the
    # times between 35.6 and 39.9 (Linux build host, 2026-12-09)
    times = scheduled_times(args, binary)
    dealt_by_times = bool(times) and bool(glob.glob(os.path.join(times, 'current', '*.txt')))
    if times:
        env['UNREAL_TEST_TIMES'] = times
        shutil.rmtree(os.path.join(times, 'next'), ignore_errors=True)
    else:
        env.pop('UNREAL_TEST_TIMES', None)
    extra = ['--gtest_filter=' + args.filter] if args.filter else []
    if args.repeat > 1:
        extra.append('--gtest_repeat=%d' % args.repeat)
    print('== %d %s, logs in %s' % (processes, 'copies' if args.copies else 'shards', out), flush=True)
    started = time.time()
    shards = []
    for k in range(processes):
        log = open(os.path.join(out, 's%02d.log' % k), 'w')
        shard_env = dict(env) if args.copies else dict(env, GTEST_SHARD_INDEX=str(k))
        # Each shard in its own process group: a timeout kills the shard and what it started
        proc = subprocess.Popen(setarch(args) + [binary, '--gtest_color=no'] + extra,
                                cwd=os.path.dirname(binary), env=shard_env, stdin=subprocess.DEVNULL, stdout=log,
                                stderr=subprocess.STDOUT, start_new_session=True)
        shards.append((k, proc, log))

    # Stopped (the slot's cancel, Ctrl-C): the shards go too, they are in groups of their own
    def stop(signum, _frame):
        for _, proc, _ in shards:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
        sys.exit(128 + signum)

    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(sig, stop)
    # Polled, not waited in order: each shard's own end time goes into the summary
    results = {}
    durations = {}
    deadline = started + args.shard_timeout
    running = list(shards)
    while running:
        for item in list(running):
            k, proc, log = item
            rc = proc.poll()
            if rc is None and time.time() >= deadline:
                os.killpg(proc.pid, 9)
                proc.wait()
                rc = 'timeout'
            if rc is not None:
                results[k] = rc
                durations[k] = time.time() - started
                log.close()
                running.remove(item)
        if running:
            time.sleep(1)
    # This run's times become the next run's deal once every shard wrote its file (a crashed shard writes none)
    if times:
        written = glob.glob(os.path.join(times, 'next', 'shard-*.txt'))
        if len(written) == processes:  # a report's exit status (66) still wrote its times
            shutil.rmtree(os.path.join(times, 'current'), ignore_errors=True)
            os.rename(os.path.join(times, 'next'), os.path.join(times, 'current'))
    return results, time.time() - started, durations, dealt_by_times


def scheduled_times(args, binary):
    """The times folder of a scheduled run (None: GoogleTest's own sharding): core-tests shards, no filter (the
    binary ignores the times under an explicit filter), one per sanitizer build and tier"""
    if args.copies or args.filter or args.binary != 'core-tests':
        return None
    long_tier = os.environ.get('UNREAL_LONG_TESTS') == '1'
    return os.path.join(os.path.dirname(binary), 'test-times' + ('-long' if long_tier else ''))


def short_site(line):
    # "SUMMARY: ThreadSanitizer: data race /long/path/core/src/x.cpp:12 in F" -> "... core/src/x.cpp:12 in F"
    return re.sub(r'\S*/((?:core|lib|unreal-qt|apps|debuggers)/)', r'\1', line.strip())


def summarize(args, results, seconds, out, durations=None, dealt_by_times=False):
    passed = 0
    failed = {}
    sites = {}
    suppressions = {}
    runtime_errors = {}
    runs = {}  # test -> [passed, failed], from the per-test result lines (one per run)
    for k in sorted(results):
        # TSan prints its matched suppressions at exit, the same block twice: the last block of each process counts
        blocks = {}
        with open(os.path.join(out, 's%02d.log' % k), encoding='utf-8', errors='replace') as f:
            matched = None
            for line in f:
                m = re.match(r'^\[ +(OK|FAILED) +\] ([A-Za-z_][\w/.]*\.[\w/]+)(?:, where .*)? \(\d+ ms\)$', line)
                if m:
                    runs.setdefault(m.group(2), [0, 0])[m.group(1) == 'FAILED'] += 1
                m = re.match(r'^\[  PASSED  \] (\d+) test', line)
                if m:
                    passed += int(m.group(1))
                m = re.match(r'^\[  FAILED  \] ([A-Za-z_][\w/.]*\.[\w/]+)(?:,| \(|$)', line)
                if m:
                    failed[m.group(1)] = failed.get(m.group(1), 0) + 1
                if line.startswith('SUMMARY: '):
                    site = short_site(line)
                    sites[site] = sites.get(site, 0) + 1
                if 'runtime error:' in line:
                    site = short_site(line.split(' runtime error:')[0])
                    runtime_errors[site] = runtime_errors.get(site, 0) + 1
                m = re.match(r'^ThreadSanitizer: Matched \d+ suppressions \(pid=(\d+)\)', line)
                if m:
                    matched = blocks[m.group(1)] = {}
                    continue
                if matched is not None:
                    m = re.match(r'^\s*(\d+)\s+(\S+)$', line)
                    if m:
                        matched[m.group(2)] = int(m.group(1))
                    else:
                        matched = None
        for block in blocks.values():
            for rule, n in block.items():
                suppressions[rule] = suppressions.get(rule, 0) + n
    codes = {}
    for rc in results.values():
        codes[rc] = codes.get(rc, 0) + 1
    rev = subprocess.run(['git', '-C', ROOT, 'log', '--oneline', '-1'], capture_output=True, text=True).stdout.strip()
    kind = 'copies' if args.copies else 'shards'
    lines = ['%s %s of %s: %s' % (args.sanitizer, 'repeat run' if args.copies or args.repeat > 1 else 'full run',
                                  args.binary, rev),
             '%s: %d%s, %d min; exit status: %s' % (kind, len(results),
                                                  ' x %d repeats' % args.repeat if args.repeat > 1 else '',
                                                  round(seconds / 60),
                                                    ', '.join('%s x%d' % (rc, n) for rc, n in sorted(
                                                        codes.items(), key=lambda kv: str(kv[0])))),
             'tests passed: %d, failed: %d' % (passed, len(failed))]
    if durations and not args.copies:
        ends = sorted(durations.values())
        dealt = 'by the previous run\'s times' if dealt_by_times else 'round-robin (GoogleTest)'
        lines.insert(2, 'shard ends: first %.1f, median %.1f, last %.1f min; dealt %s' % (
            ends[0] / 60, ends[len(ends) // 2] / 60, ends[-1] / 60, dealt))
    lines += ['  FAILED %s' % name for name in sorted(failed)]
    if args.copies or args.repeat > 1:
        lines.append('runs per test (passed / failed):')
        lines += ['  %6d / %-4d %s' % (ok, bad, name) for name, (ok, bad) in sorted(runs.items())]
    lines.append('sanitizer reports: %d' % sum(sites.values()))
    lines += ['  %4d  %s' % (n, s) for s, n in sorted(sites.items(), key=lambda kv: -kv[1])]
    if runtime_errors:
        lines.append('UBSan runtime errors: %d' % sum(runtime_errors.values()))
        lines += ['  %4d  %s' % (n, s) for s, n in sorted(runtime_errors.items(), key=lambda kv: -kv[1])[:40]]
    if args.sanitizer == 'tsan':
        lines.append('suppressions matched:' + ('' if suppressions else ' none'))
        lines += ['  %4d  %s' % (n, s) for s, n in sorted(suppressions.items(), key=lambda kv: -kv[1])]
    clean = all(rc == 0 for rc in results.values()) and not failed and not sites and not runtime_errors
    lines.append('CLEAN' if clean else 'NOT CLEAN')
    text = '\n'.join(lines) + '\n'
    with open(os.path.join(out, 'summary.txt'), 'w') as f:
        f.write(text)
    sys.stdout.write(text)
    return 0 if clean else 1


def main():
    args = parse()
    default_dir = (os.environ.get('BUILD_DIR') or os.path.join(ROOT, 'cmake-build-agent-release')
                   if args.sanitizer == 'plain' else os.path.join(ROOT, 'cmake-build-' + args.sanitizer))
    build_dir = os.path.abspath(args.build_dir or default_dir)
    folder = args.sanitizer + ('-repeat' if args.copies or args.repeat > 1 else
                               '-full' if args.binary == 'core-tests' else '-qt')
    out = os.path.abspath(args.out or os.path.join(ROOT, 'scratch', 'sanitize', folder))
    if not args.in_slot:
        if not args.no_build:
            build(args, build_dir)
        # The shards and the summary in the machine's test pool: one test run at a time
        argv = [sys.executable, os.path.abspath(__file__)] + [a for a in sys.argv[1:] if a != '--no-build'] + \
               ['--no-build', '--in-slot', '--build-dir', build_dir, '--out', out]
        os.execv(os.path.join(ROOT, 'tools', 'build', 'slot.sh'),
                 [os.path.join(ROOT, 'tools', 'build', 'slot.sh'), 'test', '--'] + argv)
    binary = os.path.join(build_dir, 'bin', args.binary)
    if not os.path.exists(binary):
        sys.exit('full_run: no %s' % binary)
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    results, seconds, durations, dealt_by_times = run_shards(args, binary, out)
    return summarize(args, results, seconds, out, durations, dealt_by_times)


if __name__ == '__main__':
    sys.exit(main())
