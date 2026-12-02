#!/usr/bin/env python3
"""PGO training run: drive an instrumented unreal-qt (-DUNREAL_PGO=GENERATE) through a fixed workload, let it exit
cleanly so the profile is written, and leave the profile ready for -DUNREAL_PGO=USE.

The workload is the training set of corpus.py (real software from testdata, by family: RZX gameplay, tape at real
speed, multicolor demos, TR-DOS disks, sound cards, clones, VDAC4) after every creatable model boots, each for a frame
count that stands for its share of a plain build's CPU time (corpus.REFERENCE_MS, from --calibrate). The held-out set
of the same table is for ab.py, never trained on.

unreal-qt runs headless with a Lua script that waits for a line on stdin (--script, --exit-on-script): closing stdin
ends the script and the application quits through its own shutdown, the only way every toolchain writes the profile
(MSVC .pgc beside the .pgd, GCC .gcda, Clang .profraw). Clang's raw files are then merged into default.profdata.

Usage: train.py <unreal-qt binary> --profile-dir <UNREAL_PGO_DIR> [--port-base 18900] [--quick] [--only <text>]
       train.py --list
       train.py <plain unreal-qt> --calibrate [FRAMES]   (prints the REFERENCE_MS table of corpus.py)
Exit code 0 = the workload ran and a profile is there. Guide: tools/pgo/README.md
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import corpus  # noqa: E402

# The waiting script: one line on stdin (or its end) and it returns 0
WAIT_SCRIPT = 'io.read("*l")\nreturn 0\n'


def print_mix():
    """The training mix: what runs, how many frames, and the plain-build seconds that stands for"""
    for family, share in corpus.FAMILY_SHARE.items():
        print(f'{family:9} {share * 100:4.0f} %  {corpus.TRAINING_SECONDS * share:5.1f} s of a plain build')
        for scenario in corpus.SCENARIOS:
            if scenario['family'] == family and scenario['set'] == 'train':
                print(f'            {corpus.training_frames(scenario):6} frames  {corpus.label(scenario)}')
    print('boot: every creatable model, frames from its reference ms (train.py --calibrate)')
    held = [s for s in corpus.SCENARIOS if s['set'] == 'holdout']
    print(f'held out  {len(held)} scenarios for ab.py, never trained on')


def run_timed(machine, frames):
    """Run `frames` (the scenario's keys on the way); returns ms per frame"""
    start = time.perf_counter()
    machine.run_frames(frames)
    return 1000.0 * (time.perf_counter() - start) / frames


def workload(api, quick, only=None):
    scale = 0.1 if quick else 1.0
    corpus.pause_all(api)
    models = [] if only else corpus.creatable_models(api)
    for model in models:
        # A model that cannot start here (a ROM the build machine lacks) only narrows the profile
        try:
            with corpus.Machine(api, {'kind': 'boot', 'model': model}) as machine:
                frames = max(10, int(corpus.boot_frames(model, models) * scale))
                ms = run_timed(machine, frames)
                print(f'  boot {model:12} {frames:6} frames {ms:7.2f} ms/frame', flush=True)
        except RuntimeError as error:
            print(f'  boot {model:12} skipped: {error}', flush=True)
    failed = []
    for scenario in corpus.SCENARIOS:
        if scenario['set'] != 'train':
            continue
        name = corpus.label(scenario)
        if only and only not in name:
            continue
        try:
            with corpus.Machine(api, scenario) as machine:
                frames = max(10, int(corpus.training_frames(scenario) * scale))
                ms = run_timed(machine, frames)
                if not quick:
                    machine.check_expected()
                print(f"  {scenario['family']:9} {name:52} {frames:6} frames {ms:7.2f} ms/frame  {machine.progress()}",
                      flush=True)
        except RuntimeError as error:
            # One scenario that does not load narrows the profile; the run goes on and says so at the end
            print(f"  {scenario['family']:9} {name:52} FAILED: {error}", flush=True)
            failed.append(name)
    if failed:
        raise RuntimeError(f'{len(failed)} training scenarios failed: ' + ', '.join(failed))


def calibrate(api, frames):
    """Reference ms per frame on a plain build: every model's boot and every training scenario, from its start (as the
    training runs it) over `frames`; printed as the REFERENCE_MS table of corpus.py"""
    corpus.pause_all(api)
    reference = {}
    jobs = [{'kind': 'boot', 'model': m} for m in corpus.creatable_models(api)]
    jobs += [s for s in corpus.SCENARIOS if s['set'] == 'train']
    for job in jobs:
        key = corpus.label(job)
        try:
            with corpus.Machine(api, job) as machine:
                if job.get('start'):
                    machine.run_frames(job['start'])
                reference[key] = run_timed(machine, frames)
                machine.check_expected()
                print(f'  {key:52} {reference[key]:7.3f} ms/frame', file=sys.stderr, flush=True)
        except RuntimeError as error:
            print(f'  {key:52} skipped: {error}', file=sys.stderr, flush=True)
    print('REFERENCE_MS = {')
    for key, ms in reference.items():
        print(f"    '{key}': {ms:.3f},")
    print('}')


def merge_clang_profile(profile_dir, llvm_profdata):
    raw = glob.glob(os.path.join(profile_dir, '*.profraw'))
    if not raw:
        return
    if llvm_profdata:
        tool = [llvm_profdata]
    elif sys.platform == 'darwin':
        tool = ['xcrun', 'llvm-profdata']
    else:
        tool = [shutil.which('llvm-profdata') or 'llvm-profdata']
    output = os.path.join(profile_dir, 'default.profdata')
    subprocess.run(tool + ['merge', '-o', output] + raw, check=True)
    print(f'merged {len(raw)} .profraw into {output}')


def print_log_tail(path, lines=60):
    """The end of the application's log (on the CI the file stays on the runner)"""
    try:
        with open(path, errors='replace') as f:
            tail = f.read().splitlines()[-lines:]
    except OSError:
        return
    print(f'--- the last {len(tail)} lines of {path}', file=sys.stderr)
    for line in tail:
        print(line, file=sys.stderr)


def run_calibration(args):
    with tempfile.TemporaryDirectory(prefix='pgo-calibrate-') as scratch:
        script = os.path.join(scratch, 'wait.lua')
        with open(script, 'w') as f:
            f.write(WAIT_SCRIPT)
        with open(os.path.join(scratch, 'unreal-qt.log'), 'w') as log:
            process = subprocess.Popen([args.binary, '--headless', '--script', script, '--exit-on-script'],
                                       env=corpus.app_env(args.port_base), stdin=subprocess.PIPE, stdout=log,
                                       stderr=subprocess.STDOUT)
            try:
                api = corpus.Api(args.port_base)
                api.wait_up(process)
                calibrate(api, args.calibrate)
            finally:
                process.stdin.close()
                process.wait(timeout=300)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('binary', nargs='?', help='the instrumented unreal-qt executable')
    parser.add_argument('--profile-dir', help='UNREAL_PGO_DIR of the build')
    parser.add_argument('--port-base', type=int, default=18900)
    parser.add_argument('--llvm-profdata', help='llvm-profdata of the compiler (default: xcrun on macOS, else PATH)')
    parser.add_argument('--quick', action='store_true', help='a tenth of the frames (checking the script itself)')
    parser.add_argument('--calibrate', type=int, metavar='FRAMES', nargs='?', const=1000,
                        help='with a plain (not instrumented) build: measure the reference ms per frame, print REFERENCE_MS')
    parser.add_argument('--list', action='store_true', help='print the training mix and exit')
    parser.add_argument('--only', help='checking a scenario: only the training scenarios whose path contains this text, no boots')
    args = parser.parse_args()
    if args.list:
        print_mix()
        return 0
    if not args.binary or not (args.profile_dir or args.calibrate):
        parser.error('the binary and --profile-dir are required')
    if args.calibrate:
        return run_calibration(args)

    profile_dir = os.path.abspath(args.profile_dir)
    os.makedirs(profile_dir, exist_ok=True)
    # A profile of an earlier run would mix in: GCC adds its counts to the .gcda files there, Clang and MSVC keep their
    # older files beside the new ones. The MSVC .pgd stays (the GENERATE link wrote it; the USE link needs it)
    stale = [path for pattern in ('*.profraw', 'default.profdata', '*.gcda', '*.pgc')
             for path in glob.glob(os.path.join(profile_dir, '**', pattern), recursive=True)]
    stale += glob.glob(os.path.join(os.path.dirname(os.path.abspath(args.binary)), '*.pgc'))
    for path in stale:
        os.remove(path)
    if stale:
        print(f'removed {len(stale)} profile files of an earlier run')
    env = corpus.app_env(args.port_base)
    # MSVC: the instrumented binary writes its .pgc files where VCPROFILE_PATH says (else beside the executable);
    # the USE link reads them beside the .pgd, which is in the profile directory
    env['VCPROFILE_PATH'] = profile_dir

    with tempfile.TemporaryDirectory(prefix='pgo-train-', dir=profile_dir) as scratch:
        script = os.path.join(scratch, 'wait.lua')
        with open(script, 'w') as f:
            f.write(WAIT_SCRIPT)
        log_path = os.path.join(profile_dir, 'train-unreal-qt.log')
        started = time.time()
        with open(log_path, 'w') as log:
            process = subprocess.Popen([args.binary, '--headless', '--script', script, '--exit-on-script'], env=env,
                                       stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT)
            try:
                api = corpus.Api(args.port_base)
                api.wait_up(process)
                workload(api, args.quick, args.only)
            except BaseException:
                crashed = process.poll()   # None: still running (the script failed), else how it ended
                process.kill()
                process.wait()
                state = 'still running' if crashed is None else f'exit code {crashed:#x}'
                print(f'training failed, unreal-qt {state}', file=sys.stderr)
                print_log_tail(log_path)
                raise
            process.stdin.close()   # the script returns, the application quits and writes the profile
            code = process.wait(timeout=300)
        print(f'unreal-qt exited with {code} after {time.time() - started:.0f} s')
        if code != 0:
            print_log_tail(log_path)
            return 1

    # .pgc files left beside the executable (an MSVC runtime that ignores VCPROFILE_PATH) go to the .pgd
    for stray in glob.glob(os.path.join(os.path.dirname(os.path.abspath(args.binary)), '*.pgc')):
        shutil.move(stray, os.path.join(profile_dir, os.path.basename(stray)))
    merge_clang_profile(profile_dir, args.llvm_profdata)
    found = {pattern: len(glob.glob(os.path.join(profile_dir, '**', pattern), recursive=True))
             for pattern in ('*.pgc', '*.gcda', 'default.profdata')}
    print('profile files: ' + ', '.join(f'{n} {p}' for p, n in found.items()))
    if not any(found.values()):
        print(f'no profile in {profile_dir}: was the binary built with -DUNREAL_PGO=GENERATE?', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
