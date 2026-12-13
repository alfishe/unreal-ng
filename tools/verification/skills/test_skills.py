#!/usr/bin/env python3
"""Checks of the agent skill package (plugins/unreal-ng-skills) and its installer. No build, no emulator.

  python3 tools/verification/skills/test_skills.py

- both manifests parse, name the package and point at ./skills/; the versions agree
- every skill has front matter with `name` (= its folder) and `description`, and stays under the size limit
- every relative link in a skill resolves inside the checkout, and an anchor names a heading of the target
- the installer: a fresh install, links made absolute, a repeat is a no-op, a foreign file and a local edit are kept
"""
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
PACKAGE = REPO / 'plugins' / 'unreal-ng-skills'
SKILLS = sorted(p for p in (PACKAGE / 'skills').iterdir() if p.is_dir())
MAX_LINES = 80
LINK = re.compile(r'\]\(([^)\s]+)\)')

sys.path.insert(0, str(REPO / 'tools'))
import install_agent_skills  # noqa: E402


def front_matter(text):
    if not text.startswith('---\n'):
        return None
    end = text.find('\n---\n', 4)
    if end < 0:
        return None
    fields = {}
    for line in text[4:end].splitlines():
        key, _, value = line.partition(':')
        fields[key.strip()] = value.strip()
    return fields


def github_anchor(heading):
    """GitHub's anchor of a markdown heading: lower case, punctuation dropped, spaces to dashes"""
    text = re.sub(r'[`*_]', '', heading.strip().lower())
    text = re.sub(r'[^\w\- ]', '', text)
    return text.replace(' ', '-')


def anchors(path):
    return {github_anchor(m.group(1)) for m in re.finditer(r'^#+\s+(.*)$', path.read_text(encoding='utf-8'), re.M)}


class Package(unittest.TestCase):
    def test_manifests(self):
        claude = json.loads((PACKAGE / '.claude-plugin' / 'plugin.json').read_text(encoding='utf-8'))
        codex = json.loads((PACKAGE / '.codex-plugin' / 'plugin.json').read_text(encoding='utf-8'))
        for manifest in (claude, codex):
            self.assertEqual(manifest['name'], 'unreal-ng-skills')
            self.assertEqual(manifest['skills'], './skills/')
            self.assertTrue(manifest['description'])
        self.assertEqual(claude['version'], codex['version'])
        self.assertTrue(codex['interface']['displayName'])

    def test_skills(self):
        self.assertEqual([p.name for p in SKILLS],
                         ['unreal-debug', 'unreal-media', 'unreal-regression', 'unreal-reverse', 'unreal-speed'])
        for skill in SKILLS:
            text = (skill / 'SKILL.md').read_text(encoding='utf-8')
            fields = front_matter(text)
            self.assertIsNotNone(fields, skill.name)
            self.assertEqual(fields.get('name'), skill.name)
            self.assertGreater(len(fields.get('description', '')), 40, skill.name)
            self.assertLessEqual(len(text.splitlines()), MAX_LINES, f'{skill.name}: keep SKILL.md short, link recipes')

    def test_links_resolve(self):
        for skill in SKILLS:
            for match in LINK.finditer((skill / 'SKILL.md').read_text(encoding='utf-8')):
                link = match.group(1)
                if re.match(r'[a-z]+://', link):
                    continue
                path, _, anchor = link.partition('#')
                target = (skill / path).resolve()
                with self.subTest(skill=skill.name, link=link):
                    self.assertTrue(target.is_relative_to(REPO), 'a link leaves the checkout')
                    self.assertTrue(target.is_file(), 'the target does not exist')
                    if anchor:
                        self.assertIn(anchor, anchors(target), 'no such heading')


class Installer(unittest.TestCase):
    def test_install_update_and_refusals(self):
        with tempfile.TemporaryDirectory() as tmp:
            destination = Path(tmp) / 'skills'
            installed = install_agent_skills.install(PACKAGE, [destination])
            self.assertEqual(len(installed), len(SKILLS))
            debug = destination / 'unreal-debug' / 'SKILL.md'
            text = debug.read_text(encoding='utf-8')
            self.assertNotIn('](../../../../', text)
            self.assertIn('](' + REPO.as_posix() + '/.recipe/', text)
            for match in LINK.finditer(text):
                path = match.group(1).partition('#')[0]
                if path.startswith('/'):
                    self.assertTrue(Path(path).is_file(), path)

            install_agent_skills.install(PACKAGE, [destination])            # the same files: nothing to do
            with self.assertRaisesRegex(ValueError, 'locally edited'):
                debug.write_text(text + '\nmine\n', encoding='utf-8')
                install_agent_skills.install(PACKAGE, [destination], update=True)
            debug.write_text(text, encoding='utf-8')

            foreign = Path(tmp) / 'other'
            (foreign / 'unreal-speed').mkdir(parents=True)
            (foreign / 'unreal-speed' / 'SKILL.md').write_text('someone else\n', encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'existing different file'):
                install_agent_skills.install(PACKAGE, [foreign], update=True)
            self.assertFalse((foreign / 'unreal-debug').exists(), 'nothing is copied when a destination is refused')


if __name__ == '__main__':
    unittest.main(verbosity=2)
