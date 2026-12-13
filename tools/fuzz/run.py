#!/usr/bin/env python3
"""libFuzzer runs of the loaders and the floppy controllers: build, seed, fuzz every target at once, one summary.

    tools/fuzz/run.py                          # configure (once), build, 10 minutes on every target
    tools/fuzz/run.py --minutes 60 --fork 2 tzx scp
    tools/fuzz/run.py --no-build --replay      # the saved inputs of testdata/fuzz/ through the fuzz build, then stop

Targets: the disk formats of unreal-disk (unreal-disk-fuzz-<target>: trd scl hobeta fdi udi td0 dsk mgt img rawpc pro
mb02 mdos hfe scp hdd) and the core's loaders (unreal-core-fuzz-<target>: tap tzx rzx spg zxp nex szx without a
machine; sna z80 szxload nexload spgload into machines made once per process; wd1793 upd765: port traffic into the
floppy controllers, no seed files, inputs up to 4 KB). The entries:
core/src/3rdparty/unreal-disk/tests/fuzz/fuzzone.h, core/tests/fuzz/fuzzone.h. Guide: core/tests/fuzz/README.md.

The build directory is cmake-build-fuzz of this checkout: clang, -DSANITIZE=address,undefined,fuzzer-no-link,
-DUNREAL_FUZZ=ON, no automation and no Qt (the loaders need neither), built with tools/build/build.sh. Linux: clang
takes the newest libstdc++ it can parse (--gcc-install-dir; clang 18 does not parse gcc 16's), macOS Homebrew's
clang (Apple's has no libFuzzer).

Per target in scratch/fuzz/<target>/: seeds/ (the files of testdata/ of its format, made once), corpus/ (what libFuzzer
kept: it grows run after run), artifacts/ (crash-, leak-, timeout-, oom- inputs; slow-unit- ones over 10 s, listed
but not failures: the sanitizers' slowdown), log.txt. The summary: per target the
coverage, the corpus, the artifacts and, for each kind of failure, its first frame with an input to reproduce it
(<binary> <input>). A failure worth keeping: minimize it (<binary> -minimize_crash=1 -runs=10000 <input>), fix it, and
put the input under testdata/fuzz/<unreal-disk|core>/<target>/: core-tests and unreal-disk-tests replay it every run.

Exit status 0: no artifacts.
"""
import argparse
import fnmatch
import glob
import hashlib
import os
import platform
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.join(ROOT, 'cmake-build-fuzz')
OUT = os.path.join(ROOT, 'scratch', 'fuzz')

DISK = ['trd', 'scl', 'hobeta', 'fdi', 'udi', 'td0', 'dsk', 'mgt', 'img', 'rawpc', 'pro', 'mb02', 'mdos', 'hfe', 'scp',
        'hdd']
CORE = ['tap', 'tzx', 'rzx', 'spg', 'zxp', 'nex', 'szx', 'sna', 'z80', 'szxload', 'nexload', 'spgload', 'wd1793',
        'upd765']

# The seeds of each target: file name patterns under testdata/ (fnmatch, case-insensitive), or the files themselves
SEEDS = {
    'trd': ['*.trd'], 'scl': ['*.scl'], 'hobeta': ['*.$?'], 'fdi': ['*.fdi'], 'udi': ['*.udi'], 'td0': ['*.td0'],
    'dsk': ['*.dsk'], 'mgt': ['*.mgt'], 'img': ['loaders/mgt/*.img'], 'pro': ['*.pro'], 'mb02': ['*.mb2'],
    'mdos': ['*.d80', '*.md3'], 'rawpc': ['machines/sprinter/*.img'],
    'hdd': ['loaders/isdos/*.img', 'media/chd/*.img', 'loaders/mdos/*.img'],
    'tap': ['*.tap'], 'tzx': ['*.tzx'], 'rzx': ['*.rzx'], 'spg': ['*.spg'], 'zxp': ['*.zxp'], 'nex': ['*.nex'],
    'szx': ['*.szx'], 'sna': ['*.sna'], 'z80': ['*.z80'], 'szxload': ['*.szx'], 'nexload': ['*.nex'],
    'spgload': ['*.spg'],
    'wd1793': [], 'upd765': [],  # the input is port traffic (core/tests/fuzz/fdcfuzz.h): libFuzzer starts from nothing
}
# The input length of the targets whose input is not a file: a step takes a few bytes, 4 KB is a run of ~1000 steps
STREAM_LEN = {'wd1793': 4096, 'upd765': 4096}
FLUX = ['hfe', 'scp']  # no files of these in testdata/: TRD seeds converted by zxdisk
MAX_SEEDS = 60
MAX_SEED_BYTES = 4 << 20


def binary(target):
    return os.path.join(BUILD, 'bin', ('unreal-disk-fuzz-' if target in DISK else 'unreal-core-fuzz-') + target)


def clang():
    """The C and C++ compilers and the extra flags of this host"""
    if platform.system() == 'Darwin':
        llvm = '/opt/homebrew/opt/llvm/bin'
        if not os.path.exists(os.path.join(llvm, 'clang++')):
            sys.exit('run.py: Homebrew llvm is needed (brew install llvm): Apple clang has no libFuzzer')
        return os.path.join(llvm, 'clang'), os.path.join(llvm, 'clang++'), []
    cxx = shutil.which('clang++') or sys.exit('run.py: clang++ is needed')
    cc = shutil.which('clang') or 'clang'
    major = int(re.search(r'version (\d+)', subprocess.run([cxx, '--version'], capture_output=True, text=True).stdout)[1])
    flags = []
    gccs = sorted(glob.glob('/usr/lib/gcc/x86_64-linux-gnu/[0-9]*'), key=lambda p: int(os.path.basename(p)))
    # clang N parses the libstdc++ of gcc up to about N - 4 (clang 18: gcc 14)
    usable = [g for g in gccs if int(os.path.basename(g)) <= major - 4]
    if usable and usable[-1] != gccs[-1]:
        flags = ['--gcc-install-dir=' + usable[-1]]
    return cc, cxx, flags


def configure_and_build(targets):
    if not os.path.exists(os.path.join(BUILD, 'CMakeCache.txt')):
        cc, cxx, flags = clang()
        extra = ' '.join(flags)
        cmd = ['cmake', '-S', ROOT, '-B', BUILD, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=RelWithDebInfo', '-DTESTS=OFF',
               '-DCMAKE_C_COMPILER=' + cc, '-DCMAKE_CXX_COMPILER=' + cxx,
               '-DSANITIZE=address,undefined,fuzzer-no-link', '-DUNREAL_FUZZ=ON', '-DENABLE_AUTOMATION=OFF',
               '-DBUILD_QT_APPS=OFF', '-DUNREAL_TUI_DEBUGGERS=OFF', '-DUNREAL_TUI_SDL=OFF']
        if extra:
            cmd += ['-DCMAKE_C_FLAGS=' + extra, '-DCMAKE_CXX_FLAGS=' + extra, '-DCMAKE_EXE_LINKER_FLAGS=' + extra]
        subprocess.run(['tools/build/submodules.sh'], cwd=ROOT, check=False)
        log = BUILD + '.configure.log'
        with open(log, 'w') as f:
            if subprocess.run(cmd, cwd=ROOT, stdout=f, stderr=subprocess.STDOUT).returncode:
                sys.exit('run.py: configure failed: ' + log)
        os.remove(log)
    names = [os.path.basename(binary(t)) for t in targets]
    if 'hfe' in targets or 'scp' in targets:
        names.append('zxdisk')
    env = dict(os.environ, BUILD_DIR=BUILD)
    if subprocess.run(['tools/build/build.sh'] + names, cwd=ROOT, env=env).returncode:
        sys.exit('run.py: build failed')


def seed(target):
    """scratch/fuzz/<target>/seeds: made once from testdata/"""
    folder = os.path.join(OUT, target, 'seeds')
    if os.path.isdir(folder) and os.listdir(folder):
        return folder
    os.makedirs(folder, exist_ok=True)
    testdata = os.path.join(ROOT, 'testdata')
    patterns = SEEDS['trd'] if target in FLUX else SEEDS[target]
    if not patterns:
        return folder
    files = []
    for path in sorted(glob.glob(os.path.join(testdata, '**', '*'), recursive=True)):
        rel = os.path.relpath(path, testdata).lower()
        if os.path.isfile(path) and os.path.getsize(path) <= MAX_SEED_BYTES and any(
                fnmatch.fnmatch(rel if '/' in p else os.path.basename(rel), p.lower()) for p in patterns):
            files.append(path)
    for path in files[:4 if target in FLUX else MAX_SEEDS]:
        name = hashlib.md5(open(path, 'rb').read()).hexdigest()[:16]
        if target in FLUX:
            subprocess.run([os.path.join(BUILD, 'bin', 'zxdisk'), 'convert', path,
                            os.path.join(folder, name + '.' + target)], capture_output=True)
        else:
            shutil.copy(path, os.path.join(folder, name))
    return folder


def max_len(target, seeds):
    if target in STREAM_LEN:
        return STREAM_LEN[target]
    sizes = [os.path.getsize(p) for p in glob.glob(os.path.join(seeds, '*'))]
    return min(max(sizes + [1 << 20]), MAX_SEED_BYTES)


def first_frame(target, artifact):
    """The failure's first line and the first frame of ours: what groups the artifacts"""
    run = subprocess.run([binary(target), artifact], capture_output=True, text=True, errors='replace',
                         env=dict(os.environ, ASAN_OPTIONS='detect_leaks=1', UBSAN_OPTIONS='print_stacktrace=1'),
                         timeout=120)
    text = run.stdout + run.stderr
    kind = re.search(r'(ERROR: \w+Sanitizer: [\w-]+|runtime error: [^:\n]{0,60}|ERROR: libFuzzer: [\w-]+)', text)
    frame = re.search(r'#\d+ 0x[0-9a-f]+ in (\S+).*?(core/\S+?:\d+)', text)
    return '%s at %s (%s)' % (kind[1] if kind else 'no report (fixed?)', frame[2] if frame else '?',
                              frame[1] if frame else '?')


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('targets', nargs='*', help='targets (default: all)')
    parser.add_argument('--minutes', type=float, default=10)
    parser.add_argument('--fork', type=int, default=1, help='libFuzzer processes per target')
    parser.add_argument('--no-build', action='store_true')
    parser.add_argument('--replay', action='store_true', help='only run testdata/fuzz/ through the fuzz build')
    args = parser.parse_args()
    targets = args.targets or DISK + CORE
    for t in targets:
        if t not in DISK + CORE:
            sys.exit('run.py: no target ' + t)
    if not args.no_build:
        configure_and_build(targets)

    if args.replay:
        bad = 0
        for t in targets:
            folder = os.path.join(ROOT, 'testdata', 'fuzz', 'unreal-disk' if t in DISK else 'core', t)
            inputs = sorted(glob.glob(os.path.join(folder, '*')))
            if not inputs:
                continue
            run = subprocess.run([binary(t)] + inputs, capture_output=True, text=True, errors='replace')
            print('%-7s %d inputs: %s' % (t, len(inputs), 'ok' if run.returncode == 0 else 'FAILED'))
            bad += run.returncode != 0
        return 1 if bad else 0

    procs = {}
    for t in targets:
        seeds = seed(t)
        base = os.path.join(OUT, t)
        for sub in ('corpus', 'artifacts'):
            os.makedirs(os.path.join(base, sub), exist_ok=True)
        cmd = ['nice', '-n', '10', binary(t), os.path.join(base, 'corpus'), seeds,
               '-artifact_prefix=' + os.path.join(base, 'artifacts') + '/', '-max_len=%d' % max_len(t, seeds),
               '-max_total_time=%d' % int(args.minutes * 60), '-timeout=20', '-rss_limit_mb=4096',
               '-print_final_stats=1']
        if args.fork > 1:
            cmd += ['-fork=%d' % args.fork, '-ignore_crashes=1', '-ignore_timeouts=1', '-ignore_ooms=1']
        env = dict(os.environ, ASAN_OPTIONS='detect_leaks=1:allocator_may_return_null=1',
                   UBSAN_OPTIONS='print_stacktrace=1')
        procs[t] = subprocess.Popen(cmd, cwd=base, env=env, stdout=open(os.path.join(base, 'log.txt'), 'w'),
                                    stderr=subprocess.STDOUT)
    started = time.time()
    for p in procs.values():
        p.wait()

    failures = 0
    print('%d targets, %.0f min' % (len(targets), (time.time() - started) / 60))
    for t in targets:
        base = os.path.join(OUT, t)
        log = open(os.path.join(base, 'log.txt'), errors='replace').read()
        cov = re.findall(r'cov: (\d+)', log)
        found = sorted(glob.glob(os.path.join(base, 'artifacts', '*')))
        # slow-unit-: an input over 10 s, under the time limit (no hang): a sanitizer build runs 10-20 times slower,
        # a big image read whole is slow there and nowhere else. Listed, not a failure
        slow = [a for a in found if os.path.basename(a).startswith('slow-unit-')]
        artifacts = [a for a in found if a not in slow]
        print('%-7s cov %s, corpus %d, artifacts %d%s' % (
            t, cov[-1] if cov else '?', len(os.listdir(os.path.join(base, 'corpus'))), len(artifacts),
            ', slow inputs %d (e.g. %s)' % (len(slow), slow[0]) if slow else ''))
        groups = {}
        for a in artifacts[:20]:  # the first 20 tell the kinds: one fault floods a fork run with copies
            groups.setdefault(first_frame(t, a), a)
        for what, example in groups.items():
            print('        %s: %s %s' % (what, binary(t), example))
        failures += len(artifacts)
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
