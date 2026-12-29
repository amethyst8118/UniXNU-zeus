#!/usr/bin/env python3
"""Keep zeus on UniXNU's main line. Everything zeus changes outside its own files is a patch below patches/:

  patches/unixnu/              UniXNU's own tree
  patches/components/<Name>/   a pinned driver or kit: a submodule of this repository, or drivers/<Name>, kits/<Name> of UniXNU
  patches/from-sheng.toml      the XNU patches taken from UniXNU-sheng, unedited or with whole hunks left out
  board.toml [kernel]          the XNU patch series

  scripts/zeus-upstream.py apply UNIXNU tree        reset UniXNU's checkout, then patches/unixnu (before "unixnu fetch")
  scripts/zeus-upstream.py apply UNIXNU components  reset every patched component to its pin, then its patches (after "unixnu fetch")
  scripts/zeus-upstream.py check UNIXNU [REF]       do the patches apply to REF (default upstream/main) with REF's own pins, and to the
                                                    newest commit of this repository's submodules? changes nothing
  scripts/zeus-upstream.py sheng SHENG [--write]    compare the patches of patches/from-sheng.toml with a UniXNU-sheng checkout;
                                                    --write regenerates them and records the checkout's commit
  scripts/zeus-upstream.py drift SIBLING...         files that share a name with a sibling device repository: identical, or how different

UNIXNU needs a remote "upstream" (https://github.com/UniXNU/UniXNU.git) for check. "already there" in check: upstream has the change, delete the patch. The XNU series itself is tested by "unixnu build kernel".
"""
import re
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]


def git(repo, *args, check=True, **kw):
    r = subprocess.run(['git', '-C', str(repo), *args], capture_output=True, text=True, **kw)
    if check and r.returncode:
        raise SystemExit(f'git {" ".join(args)} in {repo}: {r.stderr.strip()}')
    return r


def groups():
    """(label, path below UNIXNU or '', patches in order)"""
    out = [('unixnu', '', sorted((DEVICE / 'patches/unixnu').glob('*.patch')))]
    base = DEVICE / 'patches/components'
    for d in sorted(p for p in base.iterdir() if p.is_dir()) if base.is_dir() else []:
        out.append((d.name, d.name, sorted(d.glob('*.patch'))))
    return [g for g in out if g[2]]


def component(root, name, ref):
    """(checkout, pinned commit, belongs to this repository)"""
    for kind in ('drivers', 'kits'):
        line = git(DEVICE, 'ls-files', '-s', f'{kind}/{name}').stdout.split()
        if line and line[0] == '160000':
            return DEVICE / kind / name, line[1], True
        line = git(root, 'ls-tree', ref, f'{kind}/{name}').stdout.split()
        if line and line[1] == 'commit':
            return root / kind / name, line[2], False
    raise SystemExit(f'no pinned component {name}')


def need(root, ref, repo, commit):
    """Have commit in repo, from the URL that UniXNU's .gitmodules records at ref when the checkout's own origin lacks it."""
    if not git(repo, 'cat-file', '-e', commit + '^{commit}', check=False).returncode:
        return
    path = f'{repo.parent.name}/{repo.name}'
    modules = git(root, 'show', f'{ref}:.gitmodules').stdout
    url = re.search(r'path = ' + re.escape(path) + r'\n\s*url = (\S+)', modules)
    git(repo, 'fetch', '-q', url.group(1) if url else 'origin', commit)


def apply(root, what):
    head = git(root, 'rev-parse', 'HEAD').stdout.strip()
    for label, name, patches in groups():
        if bool(name) != (what == 'components'):
            continue
        repo, pin = component(root, name, head)[:2] if name else (root, head)
        git(repo, 'reset', '-q', '--hard')
        if name:
            need(root, head, repo, pin)
            git(repo, 'checkout', '-q', '--detach', pin)
        for p in patches:
            if name:    # a file the patch creates outlives the reset above: remove the last run's copy, nothing else
                for new in re.findall(r'^--- /dev/null\n\+\+\+ b/(\S+)$', p.read_text(errors='replace'), re.M):
                    if git(repo, 'ls-files', '--error-unmatch', new, check=False).returncode:
                        (repo / new).unlink(missing_ok=True)
            git(repo, 'apply', str(p))
            print(f'applied {label}/{p.name}')


def try_patches(repo, commit, label, patches):
    failed = 0
    with tempfile.TemporaryDirectory(prefix='zeus-upstream-') as tmp:
        work = Path(tmp) / 'w'
        git(repo, 'worktree', 'add', '-q', '--detach', str(work), commit)
        try:
            for p in patches:
                if not git(work, 'apply', str(p), check=False).returncode:
                    state = 'ok'
                elif not git(work, 'apply', '-R', '--check', str(p), check=False).returncode:
                    state = 'already there'
                else:
                    state = 'CONFLICT'
                    failed += 1
                print(f'{state:14} {label}/{p.name} ({commit[:8]})')
        finally:
            git(repo, 'worktree', 'remove', '--force', str(work))
    return failed


def check(root, ref):
    if '/' in ref:
        git(root, 'fetch', '-q', ref.split('/')[0])
    sha = git(root, 'rev-parse', ref).stdout.strip()
    print(f'{ref} = {git(root, "log", "-1", "--format=%h %cs %s", sha).stdout.strip()}; '
          f'{git(root, "rev-list", "--count", f"HEAD..{sha}").stdout.strip()} commits newer than this checkout')
    failed = 0
    for label, name, patches in groups():
        repo, pin, own = component(root, name, sha) if name else (root, sha, False)
        if name and not own:
            need(root, sha, repo, pin)
        if own:
            git(repo, 'fetch', '-q', 'origin')
            newest = git(repo, 'rev-parse', 'origin/HEAD').stdout.strip()
            print(f'{label}: pinned {pin[:8]}, {git(repo, "rev-list", "--count", f"{pin}..{newest}").stdout.strip()} commits behind its main')
            pin = newest
        failed += try_patches(repo, pin, label, patches)
    print(f'{failed} conflicts')
    return 1 if failed else 0


def reduce_patch(text, drop_files, drop_hunks):
    """The patch without whole files and without hunks that contain one of the given strings."""
    out = []
    parts = re.split(r'(?m)^(?=diff --git |--- a/)', text)[1:]   # [0] is the description before the first file
    for i, part in enumerate(parts):
        if part.startswith('diff --git ') and '\n+++ b/' not in part:   # a git header: it belongs to the "--- a/" part that follows
            parts[i + 1] = part + parts[i + 1]
            continue
        m = re.search(r'(?m)^\+\+\+ b/(\S+)', part)
        if m.group(1) in drop_files:
            continue
        head, *hunks = re.split(r'(?m)^(?=@@ )', part)
        kept = [h for h in hunks if not any(s in h for s in drop_hunks)]
        if kept:
            out.append(head + ''.join(kept))
    return ''.join(out)


def sheng(repo, write):
    listing = DEVICE / 'patches/from-sheng.toml'
    text = listing.read_text()
    config = tomllib.loads(text)
    head = git(repo, 'rev-parse', 'HEAD').stdout.strip()
    print(f'recorded {config["commit"][:8]}, checkout {head[:8]}')
    used, changed = set(), 0
    for name, rule in config['patch'].items():
        used.add(name)
        source = (repo / 'patches/xnu-12377' / name).read_text()
        if rule.get('drop_files') or rule.get('drop_hunks'):
            source = (f'UniXNU-sheng patches/xnu-12377/{name} with hunks left out (patches/from-sheng.toml); do not edit, regenerate with\n'
                      f'scripts/zeus-upstream.py sheng. BSD-2-Clause-Patent, Copyright (c) 2026 UniXNU contributors.\n'
                      + reduce_patch(source, rule.get('drop_files', []), rule.get('drop_hunks', [])))
        target = DEVICE / 'patches/xnu-12377' / name
        same = target.is_file() and target.read_text() == source
        changed += not same
        print(f'{"same" if same else "CHANGED":8} {name}')
        if write and not same:
            target.write_text(source)
    series = (repo / 'patches/xnu-12377/series').read_text().split('\n')
    ignored = set(config.get('not_used', {}))
    for name in (l.strip() for l in series):
        if name.endswith('.patch') and name not in used | ignored:
            print(f'NEW      {name} (in sheng\'s series, not decided here)')
    if write:
        listing.write_text(re.sub(r'(?m)^commit = "[0-9a-f]*"', f'commit = "{head}"', text))
    return 0 if write or not changed else 1


def drift(siblings):
    areas = ('package', 'drivers', 'patches/xnu', 'patches/xnu-12377')
    mine = {p.relative_to(DEVICE).as_posix(): p for a in areas for p in (DEVICE / a).rglob('*') if p.is_file()}
    for s in map(Path, siblings):
        same, changed = [], []
        for rel, p in sorted(mine.items()):
            q = s / rel
            if not q.is_file() and rel.endswith('.patch'):
                q = next(iter(s.glob('patches/*/' + p.name)), q)
            if q.is_file():
                (same if q.read_bytes() == p.read_bytes() else changed).append((rel, q))
        print(f'== {s.name}: {len(same)} shared files identical, {len(changed)} differ')
        for rel, q in changed:
            r = subprocess.run(['diff', str(q), str(mine[rel])], capture_output=True, text=True, errors='replace').stdout
            print(f'{sum(l[:1] in "<>" for l in r.splitlines()):6} lines  {rel}')


if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == 'apply' and a[2] in ('tree', 'components'):
        apply(Path(a[1]).resolve(), a[2])
    elif len(a) in (2, 3) and a[0] == 'check':
        sys.exit(check(Path(a[1]).resolve(), a[2] if len(a) == 3 else 'upstream/main'))
    elif len(a) in (2, 3) and a[0] == 'sheng' and a[2:] in ([], ['--write']):
        sys.exit(sheng(Path(a[1]).resolve(), len(a) == 3))
    elif len(a) > 1 and a[0] == 'drift':
        drift(a[1:])
    else:
        sys.exit(__doc__)
