#!/usr/bin/env python3
"""The headless test runner: unreal-qt --headless --script <file.lua> --exit-on-script ends with the script's exit code,
and unreal-qt --headless --plan <plan.json> [--plan-out report.json] with the plan's (0 passed, 9 failed, 2 not run).

Plan cases (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): the exit codes, the report file, the
output policy, determinism (two runs from one start snapshot give the same report and the same files) and split-run
equivalence (50 frames, checkpoint, 50 frames = the same 50 frames from the checkpoint in a new process).

Each case starts its own unreal-qt on ports of its own (--port-base) and waits for it to exit (~2 s a case).
Usage: test_headless_runner.py <unreal-qt binary> [--port-base 18695]. Exit code 0 = every case passed.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

# (name, script, expected exit code, text expected in stdout or stderr)
CASES = [
    ('an integer result is the exit code', 'return 7', 7, 'script exit code 7'),
    ('true is 0', 'return true', 0, 'script exit code 0'),
    ('false is 1', 'return false', 1, 'script exit code 1'),
    ('an error is 1 with its message', "error('boom')", 1, 'boom'),
    ('print reaches stdout', "print('hello from lua')", 0, 'hello from lua'),
    ('the emulator is up', 'return emu_count() >= 1', 0, 'script exit code 0'),
    ('the emulator is muted', "local m = audio_mixer_get('master'); print('muted', m and m.muted); "
                              "return m ~= nil and m.muted == true", 0, 'muted\ttrue'),
    ('the script runs frames', 'run_frames(2); return 0', 0, 'script exit code 0'),
]


def run_case(binary, port_base, script, scratch):
    path = os.path.join(scratch, 'case.lua')
    with open(path, 'w') as f:
        f.write(script)
    return run_unreal(binary, port_base, ['--script', path, '--exit-on-script'])


def run_unreal(binary, port_base, arguments):
    env = dict(os.environ)
    for name, offset in (('UNREAL_WEBAPI_PORT', 0), ('UNREAL_CLI_PORT', 100), ('UNREAL_MCP_PORT', 200),
                         ('UNREAL_GDB_PORT', 300), ('UNREAL_DEZOG_PORT', 400), ('UNREAL_ZRCP_PORT', 500)):
        env[name] = str(port_base + offset)
    env.setdefault('UNREAL_STREAMDECK_SUPERVISOR', 'off')
    env.setdefault('UNREAL_QT_VIEW_SETTINGS', 'off')
    env.setdefault('UNREAL_RECENT_FILES', 'off')
    process = subprocess.run([binary, '--headless'] + arguments, env=env, capture_output=True, text=True, timeout=120)
    return process.returncode, process.stdout + process.stderr


class PlanCases:
    """The --plan cases: each returns None when it passed, else what went wrong"""

    def __init__(self, binary, port_base, scratch):
        self.binary, self.port_base, self.scratch = binary, port_base, scratch

    def path(self, name):
        return os.path.join(self.scratch, name)

    def run(self, name, plan, out=None):
        """Run a plan written to <name>.json: (exit code, output, report or None)"""
        plan_path = self.path(name + '.json')
        with open(plan_path, 'w') as f:
            json.dump(plan, f)
        arguments = ['--plan', plan_path]
        if out:
            arguments += ['--plan-out', self.path(out)]
        code, output = run_unreal(self.binary, self.port_base, arguments)
        report = None
        if out and os.path.exists(self.path(out)):
            with open(self.path(out)) as f:
                report = json.load(f)
        return code, output, report

    @staticmethod
    def expect(code, output, want_code, want_text):
        if code != want_code or want_text not in output:
            return f'exit {code}, expected {want_code} and {want_text!r}:\n' + '\n'.join(output.strip().splitlines()[-8:])
        return None

    def start(self):
        """The start snapshot every determinism case runs from: the machine as the instance came up, 50 frames on"""
        if not os.path.exists(self.path('start.szx')):
            self.run('make-start', {'version': 1, 'steps': [{'op': 'run_frames', 'frames': 50},
                                                              {'op': 'checkpoint', 'path': self.path('start.szx')}]})
        return {'snapshot': self.path('start.szx')}

    def passed_is_0(self):
        code, output, _ = self.run('pass', {'version': 1, 'steps': [
            {'op': 'write', 'addr': '$9000', 'hex': '2A'},
            {'op': 'expect_memory', 'addr': '$9000', 'hex': '2A'}]})
        return self.expect(code, output, 0, 'plan ok: 2 steps') or self.expect(code, output, 0, 'plan exit code 0')

    def failed_is_9(self):
        code, output, _ = self.run('fail', {'version': 1, 'steps': [
            {'op': 'write', 'addr': '$9000', 'hex': '2A'},
            {'op': 'expect', 'left': {'addr': '$9000'}, 'right': 43}]})
        return self.expect(code, output, 9, 'plan failed at step 1 (expect')

    def invalid_is_2(self):
        code, output, _ = self.run('invalid', {'version': 1, 'steps': [{'op': 'fly'}]})
        return self.expect(code, output, 2, "unknown op 'fly'")

    def report_file(self):
        code, output, report = self.run('report', {'version': 1, 'steps': [{'op': 'read_regs'}]}, out='report-out.json')
        if code != 0 or not report or report.get('ok') is not True or report.get('completed_steps') != 1:
            return f'exit {code}, report {report!r}'
        return None

    def output_never_overwrites_an_input(self):
        code, output, _ = self.run('alias', {'version': 1, 'start': self.start(), 'steps': [
            {'op': 'checkpoint', 'path': self.path('start.szx')}]})
        return self.expect(code, output, 2, 'is an input')

    def invariant_fail_is_9(self):
        """A fail invariant (the plan's own rules) broken during a run fails the plan: exit 9, the rule named, the
        violations in the report"""
        code, output, report = self.run('invariant', {'version': 1,
            'invariants': {'version': 1, 'rules': [{'name': 'tables', 'kind': 'readonly', 'ranges': ['$9000-$90FF'],
                                                    'on_violation': 'fail'}]},
            'steps': [{'op': 'write', 'addr': '$8000', 'hex': 'F33E55321090 18FE'.replace(' ', '')},
                      {'op': 'set', 'registers': {'PC': '$8000', 'SP': '$FF00'}},
                      {'op': 'run', 'tstates': 1000}]}, out='invariant-report.json')
        problem = self.expect(code, output, 9, "invariant 'tables' (code_overwritten)")
        if problem:
            return problem
        violations = (report or {}).get('invariants', {}).get('violations', {})
        if violations.get('failures') != 1:
            return f'report invariants {report.get("invariants") if report else None!r}'
        return None

    @staticmethod
    def stable(report):
        """The report without the artifact paths (two runs write different files)"""
        return {key: value for key, value in report.items() if key != 'artifacts'}

    def same_files(self, a, b):
        with open(self.path(a), 'rb') as fa, open(self.path(b), 'rb') as fb:
            if fa.read() != fb.read():
                return f'{a} and {b} differ'
        return None

    def determinism(self):
        reports = []
        for run in ('a', 'b'):
            code, output, report = self.run('det-' + run, {'version': 1, 'start': self.start(), 'steps': [
                {'op': 'run_frames', 'frames': 100},
                {'op': 'capture', 'path': self.path(f'det-{run}.png')},
                {'op': 'checkpoint', 'path': self.path(f'det-{run}.szx')},
                {'op': 'read_regs'},
                {'op': 'read', 'addr': '$5800', 'length': 64}]}, out=f'det-{run}-report.json')
            if code != 0 or not report:
                return f'run {run}: exit {code}\n' + output[-600:]
            reports.append(self.stable(report))
        if reports[0] != reports[1]:
            return f'the reports differ:\n{reports[0]}\n{reports[1]}'
        return self.same_files('det-a.png', 'det-b.png') or self.same_files('det-a.szx', 'det-b.szx')

    def split_run(self):
        # The whole run checkpoints at 50 too: a checkpoint ends the run timeline (a snapshot cannot hold the last
        # run's carry past its target), so the run that goes on and the run from the file count alike from there
        code, output, whole = self.run('whole', {'version': 1, 'start': self.start(), 'steps': [
            {'op': 'run_frames', 'frames': 50},
            {'op': 'checkpoint', 'path': self.path('whole-mid.szx')},
            {'op': 'run_frames', 'frames': 50},
            {'op': 'capture', 'path': self.path('whole.png')},
            {'op': 'read_regs'}]}, out='whole-report.json')
        if code != 0 or not whole:
            return f'whole: exit {code}\n' + output[-600:]
        code, output, _ = self.run('half1', {'version': 1, 'start': self.start(), 'steps': [
            {'op': 'run_frames', 'frames': 50},
            {'op': 'checkpoint', 'path': self.path('half.szx')}]})
        if code != 0:
            return f'first half: exit {code}\n' + output[-600:]
        code, output, half = self.run('half2', {'version': 1, 'start': {'snapshot': self.path('half.szx')}, 'steps': [
            {'op': 'run_frames', 'frames': 50},
            {'op': 'capture', 'path': self.path('half.png')},
            {'op': 'read_regs'}]}, out='half-report.json')
        if code != 0 or not half:
            return f'second half: exit {code}\n' + output[-600:]
        regs = lambda report: report['observations'][-1]['registers']
        if regs(whole) != regs(half):
            return f"the registers differ:\n{whole['observations'][-1]}\n{half['observations'][-1]}"
        return self.same_files('whole.png', 'half.png')


PLAN_CASES = [
    ('a passed plan is 0', PlanCases.passed_is_0),
    ('a failed step is 9 with the step', PlanCases.failed_is_9),
    ('an invalid plan is 2 with the reason', PlanCases.invalid_is_2),
    ('--plan-out writes the report', PlanCases.report_file),
    ('an output never overwrites an input', PlanCases.output_never_overwrites_an_input),
    ('two runs from one start: the same report and files', PlanCases.determinism),
    ('50, checkpoint, 50 = 50 from the checkpoint', PlanCases.split_run),
    ('a fail invariant broken in a run is 9 with the rule', PlanCases.invariant_fail_is_9),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary')
    parser.add_argument('--port-base', type=int, default=18695)
    args = parser.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    scratch_root = os.path.join(root, 'scratch', 'headless-runner')
    os.makedirs(scratch_root, exist_ok=True)
    failed = 0
    with tempfile.TemporaryDirectory(dir=scratch_root) as scratch:
        for name, script, code, text in CASES:
            got, output = run_case(args.binary, args.port_base, script, scratch)
            ok = got == code and text in output
            failed += 0 if ok else 1
            print(f"  {'ok  ' if ok else 'FAIL'}  {name} (exit {got})")
            if not ok:
                print('        expected exit', code, 'and', repr(text))
                print('        ' + '\n        '.join(output.strip().splitlines()[-8:]))
        plans = PlanCases(args.binary, args.port_base, scratch)
        for name, case in PLAN_CASES:
            problem = case(plans)
            failed += 1 if problem else 0
            print(f"  {'FAIL' if problem else 'ok  '}  plan: {name}")
            if problem:
                print('        ' + '\n        '.join(problem.splitlines()))
    total = len(CASES) + len(PLAN_CASES)
    print(f'{total - failed} of {total} cases passed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
