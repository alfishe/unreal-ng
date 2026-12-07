#!/usr/bin/env python3
"""Pass a build's output through and list its warnings at the end.

    ninja ... 2>&1 | tools/build/listwarnings.py [--ignore FILE]

The output goes on as it comes. At the end the warnings the build printed (compiler, linker; gcc, clang, Apple ld,
MSVC), each once, are listed, unless one of the patterns in the ignore file matches the line
(default: warnings-ignore.txt next to this script). The project builds with zero warnings, so a listed one is to be
fixed before the commit; the ignore file holds what comes from the host and not from the project.

On a terminal ninja's progress lines ([12/345] ...) overwrite each other, as ninja does itself when it writes to a
terminal (behind a pipe it prints one line each). The exit status is always 0: the caller keeps the build's own.
"""
import argparse
import os
import re
import sys

# A diagnostic line: "file:line:col: warning: ..." (gcc, clang), "ld: warning: ..." (Apple ld, lld, GNU ld),
# "file(line): warning C4100: ..." (MSVC). Not ninja's own "ninja: warning:"
WARNING = re.compile(r'(?<![\w-])warning(?:: | [A-Z]+\d+: ?)')
NINJA_OWN = re.compile(r'^ninja: ')
PROGRESS = re.compile(r'^\[\d+/\d+\] ')
ESCAPE = re.compile(r'\x1b\[[0-9;]*[A-Za-z]')


def load_ignore(path):
    patterns = []
    try:
        with open(path, encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith('#'):
                    patterns.append(re.compile(line))
    except OSError:
        pass
    return patterns


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--ignore', default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                         'warnings-ignore.txt'))
    args = parser.parse_args()
    ignore = load_ignore(args.ignore)

    out = sys.stdout
    if hasattr(out, 'reconfigure'):
        out.reconfigure(errors='replace')  # a console code page without some character of the output (Windows)
    terminal = out.isatty()
    progress_shown = False
    warnings = []
    seen = set()
    stdin = open(sys.stdin.fileno(), encoding='utf-8', errors='replace', newline='\n', closefd=False)
    for raw in stdin:
        line = raw.rstrip('\r\n')
        if terminal and PROGRESS.match(line):
            out.write('\r\x1b[K' + line)
            out.flush()
            progress_shown = True
            continue
        if progress_shown:
            out.write('\n')
            progress_shown = False
        out.write(line + '\n')
        out.flush()
        plain = ESCAPE.sub('', line)
        if NINJA_OWN.match(plain) or not WARNING.search(plain):
            continue
        if any(p.search(plain) for p in ignore):
            continue
        if plain not in seen:
            seen.add(plain)
            warnings.append(plain)
    if progress_shown:
        out.write('\n')
    if warnings:
        out.write('== %d warning%s (fix before the commit; host noise goes to tools/build/warnings-ignore.txt):\n'
                  % (len(warnings), '' if len(warnings) == 1 else 's'))
        for w in warnings:
            out.write(w + '\n')
    out.flush()
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
