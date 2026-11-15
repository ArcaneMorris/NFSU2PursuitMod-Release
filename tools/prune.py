"""Prune superseded evidence and backups (lists by default; --apply deletes).

usage: python tools/prune.py [--apply] [--before YYYY-MM-DD]

- logs/ and logs/shots/: tracked files/folders that no document (*.md, tools, src, logs/*.md reports) names any
  more, dated before --before (default: today), are removed with `git rm -r` (still in git history).
- backup/: local-only folders/files not in KEEP and not named by a document are deleted for good (git ignores backup/).
Run tools/cleanup.py --all for the test scratch (career copies, shots in the game's scripts folder, caches).
"""
import datetime
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEEP_BACKUP = {'CARS', 'GLOBAL'}   # U2 originals the converters and docs use


def docs_text():
    text = []
    for root, dirs, files in os.walk(REPO):
        dirs[:] = [d for d in dirs if d not in ('.git', 'out', 'backup', 'dist', 'build', 'shots', 'ext')]
        for f in files:
            if f.endswith(('.md', '.py', '.ps1', '.bat', '.cpp', '.h')) and f != 'prune.py':
                text.append(open(os.path.join(root, f), encoding='utf-8', errors='ignore').read())
    return '\n'.join(text)


def named(text, entry):
    stem = os.path.splitext(entry)[0]
    return entry in text or stem in text


def main():
    apply = '--apply' in sys.argv
    before = sys.argv[sys.argv.index('--before') + 1] if '--before' in sys.argv else datetime.date.today().isoformat()
    text = docs_text()
    tracked = subprocess.run(['git', '-C', REPO, 'ls-files', 'logs'], capture_output=True, text=True).stdout.split('\n')
    logs, total = [], 0
    for sub in ('logs', os.path.join('logs', 'shots')):
        for e in sorted(os.listdir(os.path.join(REPO, sub))):
            rel = os.path.join(sub, e).replace('\\', '/')
            if e in ('shots', 'live') or named(text, e):
                continue
            if e[:10] >= before and e[:4].isdigit():
                continue   # dated today or later: current evidence
            if not any(t == rel or t.startswith(rel + '/') for t in tracked):
                continue
            logs.append(rel)
    backups = []
    bdir = os.path.join(REPO, 'backup')
    for e in sorted(os.listdir(bdir)) if os.path.isdir(bdir) else []:
        if e in KEEP_BACKUP or named(text, e) or e.startswith('best-'):
            continue
        backups.append(os.path.join('backup', e))

    def size(rel):
        p = os.path.join(REPO, rel)
        return os.path.getsize(p) if os.path.isfile(p) else sum(os.path.getsize(os.path.join(r, f)) for r, _, fs in os.walk(p) for f in fs)

    for rel in logs + backups:
        total += size(rel)
        print(('remove ' if apply else 'would remove ') + rel)
    print('prune: %d logs/shots (git rm), %d backups (deleted), %.0f MB%s' % (len(logs), len(backups), total / 1e6,
                                                                             '' if apply else ' (dry run; --apply)'))
    if not apply:
        return
    for i in range(0, len(logs), 50):
        subprocess.run(['git', '-C', REPO, 'rm', '-r', '-q', '--'] + logs[i:i + 50], check=True)
    for rel in backups:
        p = os.path.join(REPO, rel)
        shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)


if __name__ == '__main__':
    main()
