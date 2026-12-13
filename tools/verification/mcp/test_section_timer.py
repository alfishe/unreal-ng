#!/usr/bin/env python3
"""analyze_performance section_timer: a section of fixed length timed at full speed as an agent reads it (the table
in the text, the net time exact with the frame interrupt landing inside, the passes on request), the pause at the
exit of a slow pass, the refusals, the feature that gates it, the opcode markers and the live edits of the pairs"""

import re
import sys

from mcplib import expect, main

# EI; Work: LD B,64; DJNZ $; Work.End: NOP; JR Work  -  Work takes 7 + 63 * 13 + 8 = 834 T, uncontended
LOOP = 'FB 06 40 10 FE 00 18 F9'
WORK_T = 834


def timer(s, op, ok=True, **options):
    return s.call('analyze_performance', dict(action='section_timer', op=op, **options), ok=ok)


# DI; op1: LD B,B; 10 NOPs; LD C,C; JR back  -  op1 takes 4 + 10 * 4 = 44 T
OPCODE_LOOP = 'F3 40 00 00 00 00 00 00 00 00 00 00 49 18 F2'


def feature(s, on):
    return s.call('emulator_manage', {'action': 'feature', 'name': 'sectiontimer', 'enabled': on})


def load(s, code):
    s.call('control_execution', {'action': 'pause'})
    s.call('memory_access', {'action': 'write', 'address': '0x8000', 'hex': code})
    s.call('invoke_api', {'method': 'PUT', 'path': '/api/v1/emulator/{id}/registers/pc', 'body': {'value': 0x8000}})


def start_loop(s, **options):
    load(s, LOOP)
    feature(s, True)
    r = timer(s, 'start', sections=['Work=0x8001:0x8005'], opcodes=False, **options)
    expect('Work' in r.text and r.structured['active'], 'started, the section in the table', r.text)


def test_table_and_exact_net_time(s):
    start_loop(s)
    s.call('control_execution', {'action': 'run_frames', 'frames': 5})
    r = timer(s, 'status')
    # count, min, median, p95, avg, max, net max, int, max % (of the budget), over
    row = re.search(r'^Work\s+#8001\.\.#8005\s+(\d+)\s+(\d+)\s+\d+\s+\d+\s+\d+\s+(\d+)\s+(\d+)\s+(\d+)\s+[\d.]+%\s+\d+$',
                    r.text, re.M)
    expect(row, 'a text row for the section', r.text)
    count, low, high, net_max, interrupted = (int(x) for x in row.groups())
    expect(count > 300 and low == WORK_T, 'every pass counted, the shortest one exact', r.text)
    expect(net_max == WORK_T, 'net time exact: the interrupts that landed inside are left out', r.text)
    expect(interrupted >= 3 and high > WORK_T, 'the frame interrupt lands inside some passes', r.text)
    expect(r.structured['passes'] == [], 'no passes unless asked for', r.structured['passes'][:3])
    r = timer(s, 'status', limit=3)
    expect(len(r.structured['passes']) == 3 and r.structured['passes'][0][0] == 'Work', 'the passes on request',
           r.structured['passes'])
    timer(s, 'stop')


def test_break_if_pauses_at_the_slow_pass(s):
    start_loop(s, break_if=['Work>{}'.format(WORK_T)])
    # run_frames skips the breakpoints, so it would not stop; a run that honours them does
    r = s.call('control_execution', {'action': 'run_until', 'condition': 'FRAME < 0', 'max_frames': 10,
                                     'breakpoints': True})
    expect('breakpoint' in r.text or r.structured.get('outcome') == 'breakpoint', 'the run ended at the stop', r.text)
    r = timer(s, 'status')
    stopped = r.structured['stopped']
    expect(stopped and stopped['section'] == 'Work' and stopped['net'] == WORK_T and stopped['elapsed'] > WORK_T,
           'stopped at the first interrupted pass', stopped)
    expect('stopped on Work>834' in r.text, 'the stop said in the text', r.text)
    pc = s.call('invoke_api', {'method': 'GET', 'path': '/api/v1/emulator/{id}/registers'}).structured
    expect('8005' in str(pc).upper() or '32773' in str(pc), 'paused at the exit, before its instruction', pc)
    timer(s, 'stop')


def test_refusals_and_stop(s):
    start_loop(s)
    r = timer(s, 'start', ok=False, sections=['NoSuchLabel'])
    expect(r.is_error and 'no label' in r.text, 'an unknown label is refused with the reason', r.text)
    r = timer(s, 'start', ok=False, sections=['Work=0x8001:0x8005'], break_if=['Work~5'])
    expect(r.is_error and 'break condition' in r.text, 'a bad condition is refused', r.text)
    r = timer(s, 'status')
    expect(r.structured['active'], 'a refused start leaves the running timer as it was', r.structured)
    r = timer(s, 'jump', ok=False)
    expect(r.is_error, 'an unknown op is refused', r.text)
    s.call('control_execution', {'action': 'run_frames', 'frames': 1})
    r = timer(s, 'stop')
    expect(not r.structured['active'] and r.structured['passes_total'] > 0, 'stopped, the results kept', r.text)
    r = timer(s, 'clear')
    expect(r.structured['passes_total'] == 0, 'clear drops them', r.structured)


def test_feature_gates_the_timer_and_names_the_markers(s):
    feature(s, False)   # the tests before left it on
    r = timer(s, 'start', ok=False, sections=['Work=0x8001:0x8005'])
    expect(r.is_error and "feature 'sectiontimer' is off" in r.text, 'off: start refused naming the feature', r.text)
    load(s, OPCODE_LOOP)
    r = feature(s, True)
    expect('op1 = LD B,B (#40) start / LD C,C (#49) end' in r.text and 'op2 = LD D,D (#52)' in r.text,
           'switching it on says which opcode markers are on', r.text)
    expect(r.structured['opcode_markers']['enabled'] and r.structured['active'], 'and the fields say it too',
           r.structured)
    s.call('control_execution', {'action': 'run_frames', 'frames': 1})
    r = timer(s, 'status', limit=2)
    op1 = [x for x in r.structured['sections'] if x['name'] == 'op1'][0]
    expect(op1['kind'] == 'opcode' and op1['min'] == 44 and op1['max'] == 44 and op1['count'] > 1000,
           'the code\'s own LD B,B .. LD C,C timed exactly', op1)
    row = r.structured['passes'][0]
    expect(len(row) == 9 and row[7] == 0x8001 and row[8] == row[2],
           'a pass row: SP, the start marker\'s address, TTD tinframe (= t on 48K)', r.structured['passes'])
    r = feature(s, False)
    r = timer(s, 'status')
    expect(not r.structured['active'] and r.structured['passes_total'] == 0 and r.structured['sections'] == [],
           'off: stopped, everything freed', r.structured)


def test_live_edits_of_the_pairs(s):
    load(s, OPCODE_LOOP)
    feature(s, True)
    r = timer(s, 'add', kind='address', pair='nops=0x8002:0x800C')
    expect('nops' in r.text and 'op1' in r.text, 'the answer lists the pairs', r.text)
    s.call('control_execution', {'action': 'run_frames', 'frames': 1})
    r = timer(s, 'markers')
    names = [p['name'] for p in r.structured['pairs']]
    expect(names == ['nops', 'op1', 'op2'] or sorted(names) == ['nops', 'op1', 'op2'], 'markers lists all three',
           r.structured)
    r = timer(s, 'status')
    nops = [x for x in r.structured['sections'] if x['name'] == 'nops'][0]
    expect(nops['min'] == 40 and nops['count'] > 1000, 'the address pair beside the opcode markers', nops)
    r = timer(s, 'opcodes', opcodes=False)
    expect('opcode markers off' in r.text, 'opcode markers off said', r.text)
    r = timer(s, 'remove', name='nops')
    r = timer(s, 'markers')
    expect(r.structured['pairs'] == [], 'nothing left', r.structured)
    r = timer(s, 'remove', ok=False, name='nops')
    expect(r.is_error, 'an unknown pair is refused', r.text)
    r = timer(s, 'opcodes', opcodes=True)
    r = timer(s, 'markers')
    expect([p['name'] for p in r.structured['pairs']] == ['op1', 'op2'], 'the opcode pairs come back', r.structured)
    feature(s, False)


if __name__ == '__main__':
    sys.exit(main(globals()))
