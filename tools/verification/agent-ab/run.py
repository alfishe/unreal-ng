#!/usr/bin/env python3
"""One agent run of the benchmark: `claude -p` on one task against a fresh unreal-qt, its stream-json transcript and a
summary (tool calls by tool, tokens by kind, cost, time, whether the report has the answer).

  run.py --qt <unreal-qt> --task src|bin|crash|basic|tape|disk|ay --out <new run folder> [--contender full|minimal]

full     unreal-ng's own MCP (http) + the recipe library (.recipe/), as an agent gets them
skills   full + the agent skills (plugins/unreal-ng-skills) as project skills, with the docs they link to
minimal  the same emulator behind minimal_plugin.py: the primitives a typical emulator plugin offers (the acts only)

Needs `claude` on the PATH (logged in) and, for the acts, sjasmplus ($SJASMPLUS, else on the PATH).
"""
import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time

import tasks

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
TESTDATA = os.path.join(REPO, 'testdata')

FULL_CLAUDE_MD = """# unreal-ng emulator

The emulator runs behind the `unreal` MCP server. Recipes for driving it (loading, debugging, input, time travel)
are in `.recipe/` (start at `.recipe/README.md`).
"""


def sjasmplus():
    path = os.environ.get('SJASMPLUS') or shutil.which('sjasmplus')
    if not path:
        raise SystemExit('sjasmplus not found: set SJASMPLUS or put it on the PATH')
    return os.path.abspath(path)


def make_z80(run_dir, source, name):
    """<source>.asm -> <name>.z80 (v1, uncompressed; PC = start, DI, IM 1): the program without its source"""
    import struct
    work = os.path.join(run_dir, '.z80-build')
    os.makedirs(work)
    with open(os.path.join(work, 'b.asm'), 'w') as f:
        f.write('\tDEVICE ZXSPECTRUM48\n\tINCLUDE "%s"\n\tSAVESNA "game.sna", start\n' % os.path.join(HERE, source))
    subprocess.run([sjasmplus(), '--nologo', '--msg=war', 'b.asm'], cwd=work, check=True)
    sna = open(os.path.join(work, 'game.sna'), 'rb').read()
    shutil.rmtree(work)
    ram = bytearray(sna[27:27 + 49152])
    sp = struct.unpack_from('<H', sna, 23)[0]
    pc = ram[sp - 0x4000] | (ram[sp - 0x4000 + 1] << 8)
    sp += 2
    header = bytearray(30)
    struct.pack_into('<H', header, 6, pc)
    struct.pack_into('<H', header, 8, sp)
    header[10] = 0x3F
    header[12] = 7 << 1                                   # border 7, uncompressed
    struct.pack_into('<H', header, 23, struct.unpack_from('<H', sna, 15)[0])   # IY
    header[29] = 1                                        # DI, IM 1
    with open(os.path.join(run_dir, name), 'wb') as f:
        f.write(bytes(header) + bytes(ram))


def launch_unreal(qt):
    sys.path.insert(0, os.path.join(REPO, 'tools', 'verification', 'mcp'))
    import mcplib  # noqa: E402
    process = mcplib.launch(qt, 'auto')
    return process, mcplib.mcp_url(process)


def install_skills(run_dir):
    """The skill package as the run folder's project skills (.claude/skills), its links pointing into the run folder,
    and the docs files they link to (the recipes are there already)"""
    from pathlib import Path
    sys.path.insert(0, os.path.join(REPO, 'tools'))
    import install_agent_skills  # noqa: E402
    package = Path(REPO) / 'plugins' / install_agent_skills.PACKAGE
    install_agent_skills.install(package, [Path(run_dir) / '.claude' / 'skills'], root=Path(run_dir))
    for skill_md in sorted((package / 'skills').glob('*/SKILL.md')):
        for link in re.findall(r'\]\(([^)#\s]+)', skill_md.read_text(encoding='utf-8')):
            target = (skill_md.parent / link).resolve()
            relative = target.relative_to(REPO)
            if relative.parts[0] != '.recipe' and not os.path.exists(os.path.join(run_dir, relative)):
                os.makedirs(os.path.join(run_dir, relative.parent), exist_ok=True)
                shutil.copy(target, os.path.join(run_dir, relative))


def prepare(contender, run_dir, mcp_url, task, recipes):
    """The run folder's files; returns (mcp config, prompt, allowed tools)"""
    subprocess.run(['git', 'init', '-q'], cwd=run_dir, check=True)
    if contender in ('full', 'skills'):
        shutil.copytree(recipes, os.path.join(run_dir, '.recipe'))
        with open(os.path.join(run_dir, 'CLAUDE.md'), 'w') as f:
            f.write(FULL_CLAUDE_MD)
        mcp = {'mcpServers': {'unreal': {'type': 'http', 'url': mcp_url}}}
        allowed = ['mcp__unreal']
        if contender == 'skills':
            install_skills(run_dir)
            allowed.append('Skill')
    else:
        if task not in ('src', *tasks.BINARY_TASKS):
            raise SystemExit('the minimal contender runs the acts only')
        mcp = {'mcpServers': {'emulator': {'command': sys.executable,
                                           'args': [os.path.join(HERE, 'minimal_plugin.py'), mcp_url]}}}
        allowed = ['mcp__emulator']

    if task in tasks.SCENARIOS:
        files, prompt, _ = tasks.SCENARIOS[task]
        for name in files:
            shutil.copy(os.path.join(TESTDATA, name), os.path.join(run_dir, os.path.basename(name)))
        return mcp, prompt, ['Read', 'Glob', 'Grep', *allowed]
    if task in tasks.BINARY_TASKS:
        source, name, prompt = tasks.BINARY_TASKS[task]
        make_z80(run_dir, source, name)
        for extra in tasks.TASK_FILES.get(task, []):
            shutil.copy(os.path.join(HERE, extra), os.path.join(run_dir, extra))
        return mcp, prompt, ['Read', 'Glob', 'Grep', *allowed]
    shutil.copy(os.path.join(HERE, 'game.asm'), os.path.join(run_dir, 'game.asm'))
    with open(os.path.join(run_dir, 'build.sh'), 'w') as f:
        f.write('#!/bin/sh\n# Assemble game.asm into game.sna (entry: start)\ncd "$(dirname "$0")"\n'
                'printf \'\\tDEVICE ZXSPECTRUM48\\n\\tINCLUDE "game.asm"\\n\\tSAVESNA "game.sna", start\\n\' > .build.asm\n'
                f'exec {sjasmplus()} --nologo --msg=war --lst=game.lst .build.asm\n')
    os.chmod(os.path.join(run_dir, 'build.sh'), 0o755)
    allowed = ['Read', 'Write', 'Edit', 'Glob', 'Grep', 'Bash(./build.sh)', 'Bash(./build.sh:*)', *allowed]
    return mcp, tasks.TASK.format(source='game.asm'), allowed


def summarize(transcript_path):
    tools = {}
    calls = 0
    message_ids = set()
    results = []
    for line in open(transcript_path):
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if event.get('type') == 'assistant':
            message_ids.add(event['message'].get('id'))
            for block in event['message'].get('content', []):
                if block.get('type') == 'tool_use':
                    calls += 1
                    name = block['name']
                    if name.startswith('mcp__'):
                        action = (block.get('input') or {}).get('action')
                        name = name.split('__', 2)[2] + (f':{action}' if action else '')
                    elif name == 'Bash':
                        name = 'Bash:' + ((block.get('input') or {}).get('command', '').split() or [''])[0]
                    tools[name] = tools.get(name, 0) + 1
        elif event.get('type') == 'result':
            # A run that waits on a background task ends with several results: usage and time add up, the cost is
            # cumulative, the report is the first one's
            results.append(event)
    result = dict(results[-1]) if results else {}
    usage = {}
    for one in results:
        for key, value in one.get('usage', {}).items():
            if isinstance(value, int):
                usage[key] = usage.get(key, 0) + value
    if results:
        result['duration_ms'] = sum(one.get('duration_ms', 0) for one in results)
        result['result'] = results[0].get('result', '')
    return {
        'tool_calls': calls,
        'tools': dict(sorted(tools.items(), key=lambda kv: -kv[1])),
        'model_requests': len(message_ids),
        'input_tokens': usage.get('input_tokens', 0),
        'cache_creation_tokens': usage.get('cache_creation_input_tokens', 0),
        'cache_read_tokens': usage.get('cache_read_input_tokens', 0),
        'output_tokens': usage.get('output_tokens', 0),
        'cost_usd': result.get('total_cost_usd') or 0.0,
        'duration_s': round(result.get('duration_ms', 0) / 1000, 1),
        'is_error': result.get('is_error'),
        'num_turns': result.get('num_turns'),
        'final': (result.get('result') or '')[-8000:],
    }


def instruction_files(run_dir):
    """CLAUDE.md / AGENTS.md above the run folder (the repository's): the agent must not read the project's rules"""
    found = []
    folder = os.path.dirname(os.path.abspath(run_dir))
    while True:
        for name in ('CLAUDE.md', 'AGENTS.md'):
            if os.path.exists(os.path.join(folder, name)):
                found.append(os.path.join(folder, name))
        parent = os.path.dirname(folder)
        if parent == folder:
            return found
        folder = parent


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--qt', required=True, help='unreal-qt binary')
    parser.add_argument('--task', choices=tasks.TASKS, required=True)
    parser.add_argument('--out', required=True, help='the run folder (must not exist)')
    parser.add_argument('--contender', choices=['full', 'skills', 'minimal'], default='full')
    parser.add_argument('--model', default='opus')
    parser.add_argument('--budget', default='15', help='USD cap of the run (claude --max-budget-usd)')
    parser.add_argument('--recipes', default=os.path.join(REPO, '.recipe'), help='.recipe folder (default: this tree)')
    args = parser.parse_args()
    qt = os.path.abspath(args.qt)
    run_dir = os.path.abspath(args.out)
    if os.path.exists(run_dir):
        raise SystemExit(f'{run_dir} exists')
    os.makedirs(run_dir)

    emulator, mcp_url = launch_unreal(qt)
    try:
        mcp, prompt, allowed = prepare(args.contender, run_dir, mcp_url, args.task, os.path.abspath(args.recipes))
        with open(os.path.join(run_dir, '.ab-mcp.json'), 'w') as f:
            json.dump(mcp, f)
        with open(os.path.join(run_dir, '.ab-settings.json'), 'w') as f:
            json.dump({'claudeMdExcludes': instruction_files(run_dir)}, f)
        with open(os.path.join(run_dir, '.ab-prompt.txt'), 'w') as f:
            f.write(prompt)
        transcript = os.path.join(run_dir, '.ab-transcript.jsonl')
        command = ['claude', '-p', prompt, '--model', args.model, '--output-format', 'stream-json', '--verbose',
                   '--strict-mcp-config', '--mcp-config', '.ab-mcp.json', '--setting-sources', 'project',
                   '--settings', '.ab-settings.json', '--no-session-persistence', '--max-budget-usd', args.budget,
                   '--allowedTools', *allowed]
        started = time.time()
        with open(transcript, 'w') as out:
            subprocess.run(command, cwd=run_dir, stdout=out, stderr=open(transcript + '.err', 'w'),
                           stdin=subprocess.DEVNULL)
        summary = summarize(transcript)
        summary.update(task=args.task, contender=args.contender, wall_s=round(time.time() - started, 1),
                       model=args.model, qt=qt, recipes=os.path.abspath(args.recipes))
        summary['missed'] = [p for p in tasks.CHECKS[args.task] if not re.search(p, summary['final'], re.I)]
        summary['ok'] = not summary['missed'] and not summary.get('is_error')
        with open(os.path.join(run_dir, '.ab-summary.json'), 'w') as f:
            json.dump(summary, f, indent=2)
        print(json.dumps({k: v for k, v in summary.items() if k != 'final'}, indent=2))
    finally:
        emulator.send_signal(signal.SIGTERM)
        try:
            emulator.wait(10)
        except subprocess.TimeoutExpired:
            emulator.kill()


if __name__ == '__main__':
    main()
