#!/usr/bin/env python3
"""A "generic emulator plugin" MCP server (stdio) for the agent A/B: the primitives a typical emulator debugger plugin
offers (load a snapshot, run / pause / step, registers, memory read / write, breakpoints, a screenshot, a key press)
and nothing else: no time travel, no screen text, no analysis, no answer budgets. Each primitive forwards to the
unreal-ng MCP endpoint given on the command line, so the emulator is the same and only the tool surface differs.
Answers are raw JSON, as plugins usually give them."""
import base64
import json
import sys
import urllib.request

MCP_URL = sys.argv[1]
_next_id = [0]


def call(tool, arguments):
    _next_id[0] += 1
    body = json.dumps({'jsonrpc': '2.0', 'id': _next_id[0], 'method': 'tools/call',
                       'params': {'name': tool, 'arguments': dict(arguments, response_format='json')}}).encode()
    request = urllib.request.Request(MCP_URL, data=body, headers={'Content-Type': 'application/json',
                                                                   'Accept': 'application/json'})
    with urllib.request.urlopen(request, timeout=120) as response:
        result = json.loads(response.read())['result']
    return result


def parse_address(value):
    if isinstance(value, int):
        return value
    text = str(value).strip().lower()
    for prefix in ('0x', '$', '#'):
        if text.startswith(prefix):
            return int(text[len(prefix):], 16)
    return int(text)


def strip(data):
    # Our server's session notes are not part of a typical plugin's answer
    if isinstance(data, dict):
        return {k: strip(v) for k, v in data.items() if k != 'automation_session'}
    if isinstance(data, list):
        return [strip(v) for v in data]
    return data


def structured(result):
    if result.get('isError'):
        text = ' '.join(c.get('text', '') for c in result.get('content', []) if c.get('type') == 'text')
        raise RuntimeError(text[:400])
    return strip(result.get('structuredContent', {}))


def raw(data):
    return [{'type': 'text', 'text': json.dumps(data, separators=(',', ':'))}]


def t_load_snapshot(a):
    return raw(structured(call('load_software', {'path': a['path']})))


def t_run_frames(a):
    return raw(structured(call('control_execution', {'action': 'run_frames', 'frames': int(a['frames'])})))


def t_continue(a):
    # Resume until a breakpoint fires or max_frames pass (the plugin's "go")
    data = structured(call('control_execution', {'action': 'run_frames', 'frames': int(a.get('max_frames', 3000))}))
    return raw(data)


def t_step(a):
    return raw(structured(call('control_execution', {'action': 'step_n', 'count': int(a.get('count', 1))})))


def t_pause(a):
    return raw(structured(call('control_execution', {'action': 'pause'})))


def t_get_registers(a):
    return raw(structured(call('inspect_state', {'aspects': ['registers']})))


def t_read_memory(a):
    data = structured(call('inspect_state', {'aspects': ['memory'], 'address': a['address'],
                                             'size': int(a.get('length', 16))}))
    return raw(data)


def t_write_memory(a):
    data = structured(call('invoke_api', {'method': 'POST', 'path': '/api/v1/emulator/{id}/memory/write',
                                          'body': {'address': parse_address(a['address']),
                                                   'data': list(bytes.fromhex(a['bytes']))}}))
    return raw(data)


def t_breakpoint_add(a):
    return raw(structured(call('control_execution', {'action': 'bp_add', 'address': a['address'],
                                                     'type': a.get('type', 'execution')})))


def t_breakpoint_remove(a):
    return raw(structured(call('control_execution', {'action': 'bp_remove', 'bp_id': int(a['id'])})))


def t_breakpoint_list(a):
    return raw(structured(call('control_execution', {'action': 'bp_list'})))


def t_screenshot(a):
    result = call('capture_media', {'action': 'screenshot', 'include_image': True})
    images = [c for c in result.get('content', []) if c.get('type') == 'image']
    if not images:
        raise RuntimeError('no image in the answer')
    return [images[0]]


def t_key_press(a):
    return raw(structured(call('type_input', {'action': 'tap', 'key': a['key'], 'frames': int(a.get('frames', 5))})))


def schema(properties, required=()):
    return {'type': 'object', 'properties': properties, 'required': list(required)}


ADDR = {'type': ['integer', 'string'], 'description': 'Z80 address (number or "0x8000")'}
TOOLS = [
    ('load_snapshot', 'Load a .sna / .z80 snapshot file into the emulator.', schema({'path': {'type': 'string'}}, ['path']), t_load_snapshot),
    ('run_frames', 'Run the emulator for N frames (50 frames = 1 second), then stop.', schema({'frames': {'type': 'integer'}}, ['frames']), t_run_frames),
    ('continue', 'Continue execution until a breakpoint is hit or max_frames pass.', schema({'max_frames': {'type': 'integer'}}), t_continue),
    ('pause', 'Pause the emulator.', schema({}), t_pause),
    ('step', 'Execute N instructions.', schema({'count': {'type': 'integer'}}), t_step),
    ('get_registers', 'Read the Z80 registers.', schema({}), t_get_registers),
    ('read_memory', 'Read memory bytes.', schema({'address': ADDR, 'length': {'type': 'integer'}}, ['address']), t_read_memory),
    ('write_memory', 'Write memory bytes (hex string, e.g. "3E01C9").', schema({'address': ADDR, 'bytes': {'type': 'string'}}, ['address', 'bytes']), t_write_memory),
    ('breakpoint_add', 'Add a breakpoint. type: execution | read | write.', schema({'address': ADDR, 'type': {'type': 'string', 'enum': ['execution', 'read', 'write']}}, ['address']), t_breakpoint_add),
    ('breakpoint_remove', 'Remove a breakpoint by id.', schema({'id': {'type': 'integer'}}, ['id']), t_breakpoint_remove),
    ('breakpoint_list', 'List breakpoints.', schema({}), t_breakpoint_list),
    ('screenshot', 'Take a screenshot of the emulator screen (PNG).', schema({}), t_screenshot),
    ('key_press', 'Press a key (e.g. "O", "P", "SPACE") for N frames.', schema({'key': {'type': 'string'}, 'frames': {'type': 'integer'}}, ['key']), t_key_press),
]
HANDLERS = {name: handler for name, _, _, handler in TOOLS}


def respond(message_id, result=None, error=None):
    message = {'jsonrpc': '2.0', 'id': message_id}
    if error is not None:
        message['error'] = error
    else:
        message['result'] = result
    sys.stdout.write(json.dumps(message) + '\n')
    sys.stdout.flush()


def main():
    call('control_execution', {'action': 'take_control', 'client': 'emulator-plugin'})
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        message = json.loads(line)
        method = message.get('method')
        message_id = message.get('id')
        if message_id is None:
            continue
        if method == 'initialize':
            respond(message_id, {'protocolVersion': message['params'].get('protocolVersion', '2025-06-18'),
                                 'capabilities': {'tools': {}},
                                 'serverInfo': {'name': 'emulator-plugin', 'version': '1.0'}})
        elif method == 'tools/list':
            respond(message_id, {'tools': [{'name': n, 'description': d, 'inputSchema': s} for n, d, s, _ in TOOLS]})
        elif method == 'tools/call':
            name = message['params']['name']
            arguments = message['params'].get('arguments') or {}
            try:
                content = HANDLERS[name](arguments)
                respond(message_id, {'content': content})
            except Exception as error:  # noqa: BLE001 - a tool error goes back to the agent as text
                respond(message_id, {'content': [{'type': 'text', 'text': f'error: {error}'}], 'isError': True})
        elif method == 'ping':
            respond(message_id, {})
        else:
            respond(message_id, error={'code': -32601, 'message': f'unknown method {method}'})


if __name__ == '__main__':
    main()
