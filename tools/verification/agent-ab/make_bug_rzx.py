#!/usr/bin/env python3
"""make_bug_rzx.py --qt <unreal-qt> <run folder>: Act 5's files. hiscore.asm -> hiscore.z80 and the tester's session
as bug.rzx, recorded on a launched unreal-qt (offscreen) through the MCP: twenty rounds of name entry typed by a key
schedule (about three minutes, a few typos deleted on the way); once, in round 13, the tester deletes one letter
more than they typed (the trigger) and then types CAROL. Checks the recording on the way: played back it ends with
an entry above 5000 (no round can score that) named AROL, and with the one-byte fix applied at its start it ends
with every entry at most 5000 and CAROL in the table, no desync either way.

The same files on every call (the schedule is fixed and the machine starts from zeroed RAM), so runs compare."""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'mcp'))
import mcplib  # noqa: E402

DEFECT = 0x8090                 # JP M,.empty in on_delete (the fix: JP Z, opcode #CA)
TABLE = 0x8400                  # five entries: 8 name bytes, the score (16 bit)
MAX_SCORE = 5000                # the best round (4400) with its whole bonus (500), and the table's first entry

# The names typed per round, '<' = DELETE (CAPS SHIFT + 0). Round 13 deletes four times after three letters
ROUNDS = ['BOB', 'ALICE', 'TOMM<', 'JIM', 'SUE', 'ANNA', 'PETEX<', 'MAX', 'LEO', 'ZOE', 'IVAN', 'KIM',
          'KAT<<<<CAROL', 'DAN', 'EVE', 'NEDD<', 'OLGA', 'PAT', 'ROY', 'UMA']


def schedule():
    """The key schedule (items F:KEY*H) and the frames it spans: a human pace, the pauses differ per round and key"""
    items, frame = [], 50
    for n, name in enumerate(ROUNDS):
        frame += 180 + (n * 97) % 260                    # reading the table, thinking
        for k, key in enumerate(name):
            items.append(f'{frame}:{"caps+0" if key == "<" else key.lower()}*3')
            frame += 12 + (n * 7 + k * 5) % 14
        frame += 25
        items.append(f'{frame}:enter*3')
        frame += 20
    return items, frame + 150


def read(s, address, length):
    """Bytes of the emulated memory, from the answer's text lines `0x83F6: 53 50 ...`"""
    text = s.call('memory_access', {'action': 'read', 'address': hex(address), 'length': length}).text
    data = bytearray()
    for line in text.splitlines():
        m = re.match(r'\s*0x([0-9A-Fa-f]+):\s+((?:[0-9A-Fa-f]{2}(?:\s+|$))+)', line)
        if m:
            data += bytes.fromhex(m.group(2).replace(' ', ''))
    if len(data) < length:
        raise SystemExit(f'could not read {length} bytes at {address:#x}: {text[:200]}')
    return bytes(data[:length])


def names(s):
    data = read(s, TABLE, 50)
    return [(data[i:i + 8].decode('ascii', 'replace'), data[i + 8] | (data[i + 9] << 8)) for i in range(0, 50, 10)]


def play_to_end(s, path, patch):
    s.call('rzx_playback', {'action': 'play', 'path': path, 'switch_model': False, 'desync_mode': 'strict'})
    s.call('control_execution', {'action': 'pause'}, ok=False)
    if patch:
        s.call('memory_access', {'action': 'write', 'address': hex(DEFECT), 'hex': 'CA'})
    for _ in range(400):
        status = s.call('rzx_playback', {'action': 'status'}).structured or {}
        if status.get('state') != 'playing':
            break
        s.call('control_execution', {'action': 'run_frames', 'frames': 500})
    status = s.call('rzx_playback', {'action': 'status'}).structured or {}
    return status


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--qt', required=True)
    parser.add_argument('out', help='folder that gets hiscore.z80 and bug.rzx')
    args = parser.parse_args()
    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    import run
    if not os.path.exists(os.path.join(out, 'hiscore.z80')):
        run.make_z80(out, 'hiscore.asm', 'hiscore.z80')
    rzx = os.path.join(out, 'bug.rzx')
    if os.path.exists(rzx):
        os.remove(rzx)

    process = mcplib.launch(os.path.abspath(args.qt), 'auto')
    try:
        s = mcplib.Session(mcplib.mcp_url(process), '48K')
        s.fresh_machine(ram_power_on='zero')
        s.call('control_execution', {'action': 'pause'}, ok=False)
        s.call('load_software', {'path': os.path.join(out, 'hiscore.z80')})
        s.call('control_execution', {'action': 'pause'}, ok=False)
        s.call('control_execution', {'action': 'run_frames', 'frames': 25})      # the program on screen
        s.call('rzx_playback', {'action': 'record', 'path': rzx})
        items, frames = schedule()
        s.call('type_input', {'action': 'schedule', 'keys': items})
        s.call('control_execution', {'action': 'run_frames', 'frames': frames})
        stopped = s.call('rzx_playback', {'action': 'stop'})
        print(stopped.text)
        recorded = names(s)

        bug = play_to_end(s, rzx, patch=False)
        played = names(s)
        fixed = play_to_end(s, rzx, patch=True)
        patched = names(s)
    finally:
        process.terminate()

    print('recorded:', recorded)
    print('played:  ', played, bug.get('state'), bug.get('desyncs'))
    print('patched: ', patched, fixed.get('state'), fixed.get('desyncs'))
    problems = []
    if not any(n.startswith('AROL ') and v > MAX_SCORE for n, v in recorded):
        problems.append(f'the session did not show the defect: {recorded}')
    if played != recorded:
        problems.append('the playback did not end where the session did')
    if bug.get('desyncs') or fixed.get('desyncs'):
        problems.append('a desync')
    if any(v > MAX_SCORE for _, v in patched) or not any(n.startswith('CAROL') for n, _ in patched):
        problems.append(f'the fix did not hold on the recording: {patched}')
    if problems:
        raise SystemExit('; '.join(problems))
    print('ok:', rzx, os.path.getsize(rzx), 'bytes')


if __name__ == '__main__':
    main()
