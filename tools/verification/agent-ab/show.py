#!/usr/bin/env python3
"""show.py <run folder>: each tool call of a benchmark run with its arguments and the start of its answer, then the
final report. Where an agent spent its calls, what an answer told it."""
import json
import sys


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    uses = {}
    final = ''
    for line in open(sys.argv[1].rstrip('/') + '/.ab-transcript.jsonl'):
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if event.get('type') == 'result' and not final:
            final = event.get('result') or ''
        message = event.get('message')
        if not isinstance(message, dict) or not isinstance(message.get('content'), list):
            continue
        for block in message['content']:
            if block.get('type') == 'tool_use':
                name = block['name'].split('__', 2)[-1]
                uses[block['id']] = name + ' ' + json.dumps(block['input'])[:200]
            elif block.get('type') == 'tool_result' and block.get('tool_use_id') in uses:
                body = block.get('content')
                text = body if isinstance(body, str) else ' '.join(
                    part.get('text', '[image]') for part in body or [] if isinstance(part, dict))
                print(uses[block['tool_use_id']])
                print('    ->', text.replace('\n', ' ')[:240])
    print('\n--- report\n' + final)


if __name__ == '__main__':
    main()
