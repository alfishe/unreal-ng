#!/usr/bin/env python3
"""Install the Unreal NG agent skills (plugins/unreal-ng-skills) into Claude Code and/or Codex.

  python3 tools/install_agent_skills.py [--client claude|codex|both] [--destination DIR] [--update]

The skills link into this checkout's .recipe/ and docs/ by relative path. An installed copy lives outside the
checkout, so its links are rewritten to this checkout's absolute path; loading the package as a plugin
(claude --plugin-dir plugins/unreal-ng-skills) keeps the relative links.

Adapted from Inspeccy's tools/install_agent_skills.py (BSD 2-Clause, see tools/compare/LICENSE-inspeccy):
every destination is checked before anything is copied; a file is never deleted, a symlink never followed; an
existing different file is kept unless --update is given and a previous installation recorded it unchanged.
"""
import argparse
import hashlib
import json
from pathlib import Path
import sys

PACKAGE = 'unreal-ng-skills'
RECORD = '.unreal-ng-skills-install.json'
REPO = Path(__file__).resolve().parents[1]
# a SKILL.md sits at plugins/unreal-ng-skills/skills/<skill>/SKILL.md: four levels below the checkout
REPO_PREFIX = '../../../../'


def digest(data):
    return hashlib.sha256(data).hexdigest()


def rewrite(content, root):
    """The skill file as installed: links into the checkout made absolute (root), other bytes unchanged"""
    return content.replace(b'](' + REPO_PREFIX.encode(), b'](' + (root.as_posix().rstrip('/') + '/').encode())


def skill_files(package, root):
    """{skill name: {relative path: bytes as installed}}"""
    source = package.resolve() / 'skills'
    skills = sorted(p for p in source.iterdir() if p.is_dir() and (p / 'SKILL.md').is_file())
    if not skills:
        raise ValueError(f'no skills in {source}')
    result = {}
    for skill in skills:
        files = {}
        for path in sorted(skill.rglob('*')):
            if path.is_symlink():
                raise ValueError(f'source skill contains a symlink: {path}')
            if path.is_file():
                data = path.read_bytes()
                files[path.relative_to(skill).as_posix()] = rewrite(data, root) if path.suffix == '.md' else data
        result[skill.name] = files
    return result


def install(package, destinations, update=False, root=REPO):
    """Preflight every destination before copying; never delete or follow symlinks."""
    skills = skill_files(package, root)
    jobs = []
    for destination in destinations:
        destination = destination.expanduser().resolve()
        for name, files in skills.items():
            target = destination / name
            if target.is_symlink():
                raise ValueError(f'refusing symlinked skill destination: {target}')
            previous = {}
            record = target / RECORD
            if record.exists():
                data = json.loads(record.read_text(encoding='utf-8'))
                if data.get('package') != PACKAGE or data.get('version') != 1:
                    raise ValueError(f'unrecognised installation record: {record}')
                previous = data['files']
            for relative, content in files.items():
                path = target / relative
                # every path component: a nested link cannot redirect an update outside this skill directory
                if not path.resolve().is_relative_to(target.resolve()):
                    raise ValueError(f'destination escapes skill directory: {path}')
                if path.is_symlink() or any(p.is_symlink() for p in path.parents if p != destination):
                    raise ValueError(f'refusing a symlink in destination: {path}')
                if path.exists() and path.read_bytes() != content:
                    if not update or relative not in previous:
                        raise ValueError(f'existing different file preserved: {path}; use --update for an owned installation')
                    if digest(path.read_bytes()) != previous[relative]:
                        raise ValueError(f'locally edited skill preserved: {path}')
            if record.is_symlink() or not record.resolve().is_relative_to(target.resolve()):
                raise ValueError(f'invalid installation record path: {record}')
            jobs.append((target, files))
    for target, files in jobs:
        for relative, content in files.items():
            path = target / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            if not path.exists() or path.read_bytes() != content:
                path.write_bytes(content)
        (target / RECORD).write_text(json.dumps(dict(version=1, package=PACKAGE, root=str(root),
            files={name: digest(content) for name, content in files.items()}), indent=2) + '\n', encoding='utf-8')
    return [str(target) for target, _ in jobs]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--client', choices=('codex', 'claude', 'both'), default='both')
    parser.add_argument('--destination', type=Path, help='an explicit skill directory, for one client only')
    parser.add_argument('--package', type=Path, default=REPO / 'plugins' / PACKAGE)
    parser.add_argument('--root', type=Path, default=REPO, help='the checkout the links point into (default: this one)')
    parser.add_argument('--update', action='store_true')
    args = parser.parse_args()
    if args.destination and args.client == 'both':
        parser.error('--destination requires one --client')
    home = Path.home()
    roots = dict(codex=home / '.agents/skills', claude=home / '.claude/skills')
    destinations = [args.destination] if args.destination else [roots[c] for c in ('codex', 'claude') if args.client in (c, 'both')]
    try:
        paths = install(args.package, destinations, args.update, args.root.resolve())
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(str(error), file=sys.stderr)
        return 1
    print(json.dumps(dict(installed=paths, next_step='Start a new client session to discover the skills.'), indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
