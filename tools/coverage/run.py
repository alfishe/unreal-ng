#!/usr/bin/env python3
"""Source coverage (llvm-cov) of a part of the tree: what the tests reach, and what the fuzzers add.

    tools/coverage/run.py                          # configure (once), build, tests + fuzz corpora, report on disk code
    tools/coverage/run.py --fuzz-minutes 10        # fuzz every target 10 minutes first (the corpora grow)
    tools/coverage/run.py --no-build --paths core/src/loaders
    tools/coverage/run.py --no-build --no-run      # the report again from the last profiles

Two build directories of this checkout, clang with -fprofile-instr-generate -fcoverage-mapping, no Qt:
cmake-build-coverage (the tests; core-tests needs the automation) and cmake-build-coverage-fuzz (-DUNREAL_FUZZ=ON
with -DSANITIZE=fuzzer-no-link, no ASan / UBSan, no automation: drogon does not configure under fuzzer-no-link).
llvm-cov joins the two by function. Linux: clang with the newest libstdc++ it can parse, as tools/fuzz/run.py;
macOS: Homebrew llvm.

Profiles of two sets, a profdata per binary in scratch/coverage/profiles/:
- tests: core-tests (sharded over the cores; --filter narrows it) and unreal-disk-tests
- fuzz: every fuzz target over its inputs, -runs=0: scratch/fuzz/<target>/{corpus,seeds} (tools/fuzz/run.py makes
  them; --fuzz-minutes grows them with the coverage build itself) and the saved inputs of testdata/fuzz/
Each binary is read with its own profile (binaries compile some functions differently, their counters do not mix);
the files join line by line. The report (summary.txt) gives per file of --paths the lines and branches
the tests cover, the same with the fuzz inputs too, and the lines no one reaches, the files with most of them first;
uncovered.txt lists those lines per file; coverage.lcov holds the joined coverage for any LCOV viewer. Guide: docs/testing/coverage.md.
"""
import argparse
import glob
import os
import platform
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.join(ROOT, 'cmake-build-coverage')
FUZZ_BUILD = os.path.join(ROOT, 'cmake-build-coverage-fuzz')
OUT = os.path.join(ROOT, 'scratch', 'coverage')
FUZZ_OUT = os.path.join(ROOT, 'scratch', 'fuzz')
DEFAULT_PATHS = ['core/src/emulator/io/fdc', 'core/src/3rdparty/unreal-disk/src']
FLAGS = '-fprofile-instr-generate -fcoverage-mapping'

sys.path.insert(0, os.path.join(ROOT, 'tools', 'fuzz'))
import run as fuzzrun  # noqa: E402  (the target lists, the seeds, the host's clang)

fuzzrun.BUILD = BUILD  # its seed(): HFE and SCP seeds converted by this build's zxdisk


def llvm_tool(name):
    """llvm-profdata / llvm-cov of the clang that built (a profile's format follows the compiler)"""
    cxx = fuzzrun.clang()[1]
    beside = os.path.join(os.path.dirname(os.path.realpath(cxx)), name)
    if os.path.exists(beside):
        return beside
    major = re.search(r'version (\d+)', subprocess.run([cxx, '--version'], capture_output=True, text=True).stdout)[1]
    return shutil.which('%s-%s' % (name, major)) or shutil.which(name) or sys.exit('run.py: %s is needed' % name)


def fuzz_binary(target):
    return os.path.join(FUZZ_BUILD, 'bin', ('unreal-disk-fuzz-' if target in fuzzrun.DISK else 'unreal-core-fuzz-') + target)


def configure(build, options):
    if os.path.exists(os.path.join(build, 'CMakeCache.txt')):
        return
    cc, cxx, flags = fuzzrun.clang()
    extra = ' '.join(flags + [FLAGS])
    cmd = ['cmake', '-S', ROOT, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=RelWithDebInfo',
           '-DCMAKE_C_COMPILER=' + cc, '-DCMAKE_CXX_COMPILER=' + cxx, '-DBUILD_QT_APPS=OFF',
           '-DUNREAL_TUI_DEBUGGERS=OFF', '-DUNREAL_TUI_SDL=OFF', '-DCMAKE_EXE_LINKER_FLAGS=' + extra,
           # The libstdc++ choice in CMAKE_CXX_FLAGS too: configure checks (drogon's) compile with it alone
           '-DCMAKE_C_FLAGS=' + ' '.join(flags), '-DCMAKE_CXX_FLAGS=' + ' '.join(flags),
           # No C++ module scan: clang-scan-deps fails drogon's checks (the tree has no modules)
           '-DCMAKE_CXX_SCAN_FOR_MODULES=OFF',
           # The coverage in the build type's flags: core/tests sets CMAKE_CXX_FLAGS anew on Linux
           '-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O2 -g -DNDEBUG ' + extra,
           '-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O2 -g -DNDEBUG ' + extra] + options
    subprocess.run(['tools/build/submodules.sh'], cwd=ROOT, check=False)
    log = build + '.configure.log'
    with open(log, 'w') as f:
        if subprocess.run(cmd, cwd=ROOT, stdout=f, stderr=subprocess.STDOUT).returncode:
            sys.exit('run.py: configure failed: ' + log)
    os.remove(log)


def configure_and_build():
    configure(BUILD, ['-DTESTS=ON'])
    configure(FUZZ_BUILD, ['-DSANITIZE=fuzzer-no-link', '-DUNREAL_FUZZ=ON', '-DENABLE_AUTOMATION=OFF'])
    for build, names in ((BUILD, ['core-tests', 'unreal-disk-tests', 'zxdisk']),
                         (FUZZ_BUILD, [os.path.basename(fuzz_binary(t)) for t in fuzzrun.DISK + fuzzrun.CORE])):
        if subprocess.run(['tools/build/build.sh'] + names, cwd=ROOT, env=dict(os.environ, BUILD_DIR=build)).returncode:
            sys.exit('run.py: build failed: ' + build)


def run_tests(raw, shards, gtest_filter):
    """core-tests on `shards` processes, unreal-disk-tests on one; a profile per process"""
    os.makedirs(raw, exist_ok=True)
    procs = []
    for k in range(shards):
        env = dict(os.environ, GTEST_TOTAL_SHARDS=str(shards), GTEST_SHARD_INDEX=str(k),
                   LLVM_PROFILE_FILE=os.path.join(raw, 'core-%p.profraw'))
        cmd = [os.path.join(BUILD, 'bin', 'core-tests')] + (['--gtest_filter=' + gtest_filter] if gtest_filter else [])
        procs.append(subprocess.Popen(cmd, cwd=os.path.join(BUILD, 'bin'), env=env, stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL))
    disk = os.path.join(BUILD, 'bin', 'unreal-disk-tests')
    procs.append(subprocess.Popen([disk], cwd=os.path.dirname(disk), stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, LLVM_PROFILE_FILE=os.path.join(raw, 'disk-%p.profraw'))))
    failed = [p.args[0] for p in procs if p.wait() != 0]
    # A failing test still leaves its profile: the report counts it, the summary says so
    return sorted(set(os.path.basename(f) for f in failed))


def inputs_of(target):
    side = 'unreal-disk' if target in fuzzrun.DISK else 'core'
    folders = [os.path.join(FUZZ_OUT, target, 'corpus'), os.path.join(FUZZ_OUT, target, 'seeds'),
               os.path.join(ROOT, 'testdata', 'fuzz', side, target)]
    return [f for f in folders if os.path.isdir(f) and os.listdir(f)]


def fuzz(minutes, jobs):
    """Grow every target's corpus for `minutes` with the coverage build (no sanitizers: faster, finds no faults)"""
    junk = os.path.join(OUT, 'fuzzing-profiles')
    os.makedirs(junk, exist_ok=True)
    targets = fuzzrun.DISK + fuzzrun.CORE
    running = []
    for t in targets:
        corpus = os.path.join(FUZZ_OUT, t, 'corpus')
        os.makedirs(corpus, exist_ok=True)
        seeds = fuzzrun.seed(t)
        cmd = [fuzz_binary(t), corpus, seeds, '-max_total_time=%d' % (minutes * 60), '-timeout=20',
               '-rss_limit_mb=4096', '-max_len=%d' % fuzzrun.max_len(t, seeds), '-print_final_stats=0',
            '-artifact_prefix=' + os.path.join(OUT, 'fuzz-artifacts', t) + '-']
        os.makedirs(os.path.join(OUT, 'fuzz-artifacts'), exist_ok=True)
        while len(running) >= jobs:
            running = [p for p in running if p.poll() is None]
            time.sleep(1)
        running.append(subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                        env=dict(os.environ, LLVM_PROFILE_FILE=os.path.join(junk, '%p.profraw'))))
    for p in running:
        p.wait()
    shutil.rmtree(junk, ignore_errors=True)


def run_fuzz_inputs(raw, jobs):
    """Every target over its inputs, -runs=0: a profile per target"""
    os.makedirs(raw, exist_ok=True)
    running, everyone, counts = [], [], {}
    for t in fuzzrun.DISK + fuzzrun.CORE:
        fuzzrun.seed(t)  # the files of testdata/ of its format, made once
        folders = inputs_of(t)
        if not folders:
            continue
        counts[t] = sum(len(os.listdir(f)) for f in folders)
        while len(running) >= jobs:
            running = [p for p in running if p.poll() is None]
            time.sleep(0.5)
        proc = subprocess.Popen([fuzz_binary(t), '-runs=0', '-timeout=60', '-rss_limit_mb=4096'] + folders,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                env=dict(os.environ, LLVM_PROFILE_FILE=os.path.join(raw, t + '-%p.profraw')))
        proc.target = t
        running.append(proc)
        everyone.append(proc)
    # A target that stops on an input (a fault the sanitized fuzz build finds) writes no profile: named in the summary
    failed = sorted(p.target for p in everyone if p.wait() != 0)
    return counts, failed


def merge(profdata, raws, profiles):
    """A profdata per binary (profiles/<binary>.profdata) from the raw profiles it wrote (<prefix>-<pid>.profraw):
    two binaries compile some functions differently, and one profdata of both mismatches their counters"""
    shutil.rmtree(profiles, ignore_errors=True)
    os.makedirs(profiles)
    groups = {}
    for r in raws:
        for f in glob.glob(os.path.join(r, '*.profraw')):
            groups.setdefault(binary_of_prefix(os.path.basename(f).rsplit('-', 1)[0]), []).append(f)
    for binary, files in groups.items():
        out = os.path.join(profiles, os.path.basename(binary) + '.profdata')
        listing = out + '.inputs'
        with open(listing, 'w') as f:
            f.write('\n'.join(files) + '\n')
        subprocess.run([profdata, 'merge', '-sparse', '-f', listing, '-o', out], check=True)
        os.remove(listing)


def binary_of_prefix(prefix):
    if prefix == 'core':
        return os.path.join(BUILD, 'bin', 'core-tests')
    if prefix == 'disk':
        return os.path.join(BUILD, 'bin', 'unreal-disk-tests')
    return fuzz_binary(prefix)


def tests_objects():
    bins = [os.path.join(BUILD, 'bin', 'core-tests'), os.path.join(BUILD, 'bin', 'unreal-disk-tests')]
    return [b for b in bins if os.path.exists(b)]


def fuzz_objects():
    return [b for b in (fuzz_binary(t) for t in fuzzrun.DISK + fuzzrun.CORE) if os.path.exists(b)]


def object_args(bins):
    return [bins[0]] + [a for b in bins[1:] for a in ('-object', b)]


def lcov(cov, profiles, bins, paths):
    """lcov_one of every binary with its own profile, joined line by line"""
    out = {}
    for b in bins:
        profile = os.path.join(profiles, os.path.basename(b) + '.profdata')
        if os.path.exists(profile):
            out = join(out, lcov_one(cov, profile, [b], paths))
    return out


def lcov_one(cov, profile, bins, paths):
    """{file: ({line: count}, {(line, n): taken})} of the files under `paths`, from llvm-cov export -format=lcov.
    A binary's own profile only: binaries compile some functions differently (the two builds, unreal-disk-tests
    building unreal-disk itself), so their counters do not mix; files join line by line"""
    real = os.path.realpath(ROOT)
    prefixes = [os.path.join(real, p) for p in paths]
    run = subprocess.run([cov, 'export', '-format=lcov', '-instr-profile=' + profile] + object_args(bins) + prefixes,
                         capture_output=True, text=True)
    if run.returncode:
        sys.exit('run.py: llvm-cov export failed: ' + run.stderr[-2000:])
    if 'mismatched' in run.stderr:
        print('run.py: %s: %s' % (os.path.basename(bins[0]), run.stderr.strip()), file=sys.stderr)
    files, name, lines, branches, per_line = {}, None, None, None, {}
    for row in run.stdout.splitlines():
        if row.startswith('SF:'):
            path = os.path.realpath(row[3:])
            name = os.path.relpath(path, real) if any(path.startswith(p) for p in prefixes) else None
            lines, branches, per_line = {}, {}, {}
        elif name is None:
            continue
        elif row.startswith('DA:'):
            line, count = row[3:].split(',')[:2]
            lines[int(line)] = lines.get(int(line), 0) + int(count)
        elif row.startswith('BRDA:'):
            line, _, _, taken = row[5:].split(',')
            n = per_line.get(int(line), 0)
            per_line[int(line)] = n + 1
            branches[(int(line), n)] = taken not in ('-', '0')
        elif row == 'end_of_record':
            old = files.get(name)
            if old:  # the same file in two binaries' records: join
                for k, v in lines.items():
                    old[0][k] = old[0].get(k, 0) + v
                for k, v in branches.items():
                    old[1][k] = old[1].get(k, False) or v
            else:
                files[name] = (lines, branches)
    return files


def join(a, b):
    out = {}
    for name in set(a) | set(b):
        la, ba = a.get(name, ({}, {}))
        lb, bb = b.get(name, ({}, {}))
        out[name] = ({k: la.get(k, 0) + lb.get(k, 0) for k in set(la) | set(lb)},
                     {k: ba.get(k, False) or bb.get(k, False) for k in set(ba) | set(bb)})
    return out


def counts_of(entry):
    """(lines, lines missed, branches, branches missed)"""
    lines, branches = entry
    return (len(lines), sum(1 for v in lines.values() if not v), len(branches),
            sum(1 for v in branches.values() if not v))


def ranges(numbers):
    out, start, prev = [], None, None
    for n in sorted(numbers):
        if start is not None and n == prev + 1:
            prev = n
            continue
        if start is not None:
            out.append('%d' % start if start == prev else '%d-%d' % (start, prev))
        start = prev = n
    if start is not None:
        out.append('%d' % start if start == prev else '%d-%d' % (start, prev))
    return out


def pct(total, missed):
    return 100.0 * (total - missed) / total if total else 100.0


def report(cov, profiles, paths, failed, counts):
    a = lcov(cov, profiles, tests_objects(), paths)
    f = lcov(cov, profiles, fuzz_objects(), paths)
    b = join(a, f)
    rev = subprocess.run(['git', '-C', ROOT, 'log', '--oneline', '-1'], capture_output=True, text=True).stdout.strip()
    lines = ['coverage of %s: %s' % (', '.join(paths), rev),
             'tests: core-tests, unreal-disk-tests; failed (their profiles count, a crashed fuzz target\'s is lost): %s' % (
                 ', '.join(failed) if failed else 'none'),
             'fuzz inputs: %d over %d targets' % (sum(counts.values()), len(counts)), '']

    def total(d):
        c = [counts_of(v) for v in d.values()]
        return [sum(x[i] for x in c) for i in range(4)]
    ta, tb = total(a), total(b)
    lines.append('%-60s %13s  %13s  %7s' % ('', 'tests', '+ fuzz', 'missed'))
    lines.append('%-60s %5.1f%% %5.1f%%  %5.1f%% %5.1f%%  %7d' % (
        'TOTAL lines / branches', pct(ta[0], ta[1]), pct(ta[2], ta[3]), pct(tb[0], tb[1]), pct(tb[2], tb[3]), tb[1]))
    lines.append('')
    lines.append('%-60s %6s %6s  %6s %6s  %7s' % ('file (most lines missed first)', 'lines', 'branch', 'lines',
                                                 'branch', 'lines'))
    order = sorted(b, key=lambda n: (-counts_of(b[n])[1], n))
    for name in order:
        ca, cb = counts_of(a.get(name, ({k: 0 for k in b[name][0]}, {k: False for k in b[name][1]}))), counts_of(b[name])
        lines.append('%-60s %5.1f%% %5.1f%%  %5.1f%% %5.1f%%  %7d' % (
            name if len(name) <= 60 else '...' + name[-57:], pct(ca[0], ca[1]), pct(ca[2], ca[3]), pct(cb[0], cb[1]),
            pct(cb[2], cb[3]), cb[1]))
    text = '\n'.join(lines) + '\n'
    with open(os.path.join(OUT, 'summary.txt'), 'w') as out:
        out.write(text)
    sys.stdout.write(text)
    # The lines no one reaches, per file: where a test or a fuzz target would add
    with open(os.path.join(OUT, 'uncovered.txt'), 'w') as out:
        for name in order:
            missed = [k for k, v in b[name][0].items() if not v]
            if missed:
                out.write('%s (%d): %s\n' % (name, len(missed), ' '.join(ranges(missed))))
    # The joined coverage as LCOV: any viewer of it (an editor's coverage gutter, genhtml) shows it line by line
    with open(os.path.join(OUT, 'coverage.lcov'), 'w') as out:
        for name in sorted(b):
            lines_, branches = b[name]
            out.write('SF:%s\n' % os.path.join(os.path.realpath(ROOT), name))
            for k in sorted(lines_):
                out.write('DA:%d,%d\n' % (k, lines_[k]))
            for (line, n) in sorted(branches):
                out.write('BRDA:%d,0,%d,%s\n' % (line, n, '1' if branches[(line, n)] else '0'))
            out.write('end_of_record\n')
    print('uncovered lines: %s\nLCOV: %s' % (os.path.join(OUT, 'uncovered.txt'), os.path.join(OUT, 'coverage.lcov')))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--paths', nargs='+', default=DEFAULT_PATHS, help='files or folders of the report (repo-relative)')
    p.add_argument('--filter', default='', help='gtest filter of core-tests (default: all)')
    p.add_argument('--shards', type=int, default=0, help='core-tests processes (default: the cores, at most 24)')
    p.add_argument('--fuzz-minutes', type=int, default=0, help='grow the corpora first, minutes per target')
    p.add_argument('--no-build', action='store_true')
    p.add_argument('--no-run', action='store_true', help='report from the last profiles')
    args = p.parse_args()
    cores = os.cpu_count() or 4
    shards = args.shards or min(24, cores)
    os.makedirs(OUT, exist_ok=True)
    if platform.system() == 'Darwin' and not args.no_build:
        print('run.py: macOS builds the coverage tree with Homebrew llvm', file=sys.stderr)
    if not args.no_build:
        configure_and_build()
    profdata, cov = llvm_tool('llvm-profdata'), llvm_tool('llvm-cov')
    raw_tests, raw_fuzz = os.path.join(OUT, 'raw-tests'), os.path.join(OUT, 'raw-fuzz')
    profiles = os.path.join(OUT, 'profiles')
    failed, counts = [], {}
    if not args.no_run:
        for r in (raw_tests, raw_fuzz):
            shutil.rmtree(r, ignore_errors=True)
        if args.fuzz_minutes:
            print('== fuzzing %d min per target' % args.fuzz_minutes, flush=True)
            fuzz(args.fuzz_minutes, max(1, cores // 2))
        print('== tests on %d shards' % shards, flush=True)
        failed = run_tests(raw_tests, shards, args.filter)
        print('== fuzz inputs', flush=True)
        counts, fuzz_failed = run_fuzz_inputs(raw_fuzz, max(1, cores // 2))
        failed += ['fuzz target ' + t for t in fuzz_failed]
        merge(profdata, [raw_tests, raw_fuzz], profiles)
        for r in (raw_tests, raw_fuzz):
            shutil.rmtree(r, ignore_errors=True)
    else:
        counts = {t: sum(len(os.listdir(f)) for f in inputs_of(t)) for t in fuzzrun.DISK + fuzzrun.CORE if inputs_of(t)}
    report(cov, profiles, args.paths, failed, counts)


if __name__ == '__main__':
    main()
