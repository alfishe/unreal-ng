#!/usr/bin/env python3
"""analyze_performance: frame cost and profiler status in the text, coverage over a run and its export"""

import sys

from mcplib import expect, main


def test_frame_cost_and_profiler_status(s):
    for action in ('frame_cost', 'profile_status'):
        r = s.call('analyze_performance', {'action': action})
        expect('=' in r.text, f'{action}: fields in the text', r.text)
    r = s.call('analyze_performance', {'action': 'frame_cost'})
    expect('frame_seconds' in r.text, 'frame_cost: the frame length in time', r.text)


def test_coverage_over_a_run(s):
    s.call('analyze_performance', {'action': 'coverage_start'})
    s.call('control_execution', {'action': 'run_frames', 'frames': 5})
    s.call('analyze_performance', {'action': 'coverage_stop'})
    r = s.call('analyze_performance', {'action': 'coverage_read'})
    expect(r.structured, 'coverage data', r.text)
    expect(any(ch.isdigit() for ch in r.text), 'numbers in the text', r.text[:300])
    # The same coverage as SkoolKit's code execution map: one $HHHH line per instruction start
    r = s.call('analyze_performance', {'action': 'coverage_export', 'format': 'skoolkit-map'})
    lines = (r.structured or {}).get('map', '').splitlines()
    expect(lines and all(len(l) == 5 and l[0] == '$' for l in lines), 'a $HHHH line per address', r.text[:300])
    expect(r.structured.get('count') == len(lines), 'count = lines', r.text[:300])
    expect(lines[0] in r.text, 'the map in the text', r.text[:300])
    r = s.call('analyze_performance', {'action': 'coverage_export', 'format': 'fuse'}, ok=False)
    expect(r.is_error, 'an unknown format is refused', r.text[:300])



def test_waits_count_a_poll_loop(s):
    """di; loop: in a,(#FE); jr loop at 0x8000: all of the frame is a poll of port #xxFE (the port source); frame_cost
    then says the active time is wait, not work"""
    s.fresh_machine()
    s.call('control_execution', {'action': 'pause'})
    s.call('memory_access', {'action': 'write', 'address': '0x8000', 'hex': 'F3 DB FE 18 FC'})
    s.call('invoke_api', {'method': 'PUT', 'path': '/api/v1/emulator/{id}/registers/pc', 'body': {'value': 0x8000}})
    r = s.call('analyze_performance', {'action': 'waits', 'op': 'start', 'ports': '0x00FE/0x00FF', 'max_gap': 200})
    expect(r.structured.get('on') is True and 'Wait accounting started' in r.text, 'started', r.text)
    s.call('control_execution', {'action': 'run_frames', 'frames': 3})
    r = s.call('analyze_performance', {'action': 'waits', 'op': 'report', 'top': 3})
    top = (r.structured or {}).get('top') or [{}]
    expect(top[0].get('source') == 'port' and top[0].get('address', 0) & 0xFF == 0xFE, 'the port is the top status',
           r.text)
    expect(top[0].get('wait_share', 0) > 0.9, 'nearly all the time is the poll', r.text)
    expect('#8001' in r.text, 'the IN is the PC', r.text)
    r = s.call('analyze_performance', {'action': 'frame_cost'})
    expect('tstates_wait' in r.text and 'tstates_work' in r.text, 'frame_cost: wait and work while on', r.text)
    r = s.call('analyze_performance', {'action': 'waits', 'op': 'stop'})
    expect(r.structured.get('on') is False, 'stopped', r.text)
    r = s.call('analyze_performance', {'action': 'frame_cost'})
    expect('tstates_wait' not in r.text, 'frame_cost: no wait once off', r.text)
    r = s.call('analyze_performance', {'action': 'waits', 'op': 'pause'}, ok=False)
    expect(r.is_error and 'start, stop, clear' in r.text, 'an unknown op is refused', r.text)


if __name__ == '__main__':
    sys.exit(main(globals()))
