#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 theghostonline
"""Is server/peacock/PS5-CHANGES.md the whole truth? AGPL-3.0 wants a modified version to say that it is one and what
changed. Compares the folder with the newest commit that holds Peacock's own files ("Peacock <version>, unmodified").

  scripts/check-peacock.py      exit 1, with every file it doesn't name, one it names that isn't changed, or a wrong version
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DIR = 'server/peacock'


def git(*args):
    return subprocess.run(['git', '-C', str(ROOT), *args], check=True, capture_output=True, text=True).stdout


def main():
    base, _, subject = git('log', '-1', '--format=%H %s', '--grep', '^Peacock .*, unmodified$').strip().partition(' ')
    if not base:
        sys.exit('no commit named "Peacock <version>, unmodified" in this history')
    text = (ROOT / DIR / 'PS5-CHANGES.md').read_text()
    changed = [line.split('\t')[-1][len(DIR) + 1:] for line in git('diff', '--name-status', '--no-renames', base, '--', DIR).splitlines()]
    named = set(re.findall(r'`([\w./-]+)`', text))
    folders = tuple(n for n in named if n.endswith('/'))
    bad = [f'changed and not named: {f}' for f in changed if f not in named and not f.startswith(folders or '\0')]
    bad += [f'named and not changed: {n}' for n in sorted(named)
            if '/' in n and not n.startswith('scripts/') and n not in changed and not any(f.startswith(n) for f in changed)]
    if subject not in ' '.join(text.split()):
        bad.append(f'it does not name the commit "{subject}"')
    commit = re.search(r'Peacock ([0-9a-f]{7,})', subject)
    if commit and f'`{commit[1]}`' not in text:
        bad.append(f'it says another upstream commit than {commit[1]}')
    print('\n'.join(bad) or f'PS5-CHANGES.md names all {len(changed)} changed files against "{subject}"')
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
