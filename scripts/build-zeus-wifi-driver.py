#!/usr/bin/env python3
"""The Wi-Fi driver objects for zeus: Linux ath11k + mac80211 + cfg80211 on UniXNU's Ath12kWifi module (drivers/Ath11kWifi, from gts8wifi).

usage: build-zeus-wifi-driver.py MODULE OUT     (MODULE: fetch.py's directory; needs ZEUS_LLVM and DEVELOPER_DIR)
Freestanding code (its own headers, no kernel ones), so it is built once, apart from the kernel; build-zeus-legacy-display-26.py links OUT/driver/*.o.
Flags and source handling as in gts8wifi's scripts/build-gts8-wifi.py. Every global gets the prefix nwk, except the calls the board uses."""
import hashlib, json, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
module, OUT = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
llvm = Path(os.environ['ZEUS_LLVM'])
clang = subprocess.check_output(['xcrun', '-f', 'clang'], text=True).strip()
resource = subprocess.check_output([clang, '-print-resource-dir'], text=True).strip() + '/include'
flags = ['-target', 'arm64e-apple-ios26.0', '-mkernel', '-Os', '-g0', '-ffreestanding', '-fno-builtin', '-fno-common', '-fno-strict-aliasing', '-fwrapv',
         '-fno-stack-protector', '-Wno-incompatible-pointer-types', '-Wno-error', '-fno-delete-null-pointer-checks', '-mgeneral-regs-only',
         '-momit-leaf-frame-pointer', '-std=gnu11', '-w', '-DCONFIG_ATH11K_DEBUG', '-DCONFIG_CFG80211=1', '-DCONFIG_MAC80211=1',
         '-DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0', '-DCONFIG_MAC80211_RC_DEFAULT=""', '-nostdinc', '-isystem', module / 'shim/libc', '-isystem', resource,
         '-include', 'lx_pci.h', '-include', 'lx_ath11k.h', '-I', module / 'shim11', '-I', module / 'shim/include', '-I', module / 'include',
         '-I', module / 'out/pinned', '-I', module / 'src', '-I', module / 'out']
trees = {'ath11k': 'ath11k-src', 'mhi': 'mhi-src', 'qmi': 'os-src', 'mac80211': 'mac80211', 'cfg80211': 'cfg80211', 'generated': '', 'crypto': 'crypto'}
raw, renamed = OUT / 'raw', OUT / 'driver'
for d in (raw, renamed):
    d.mkdir(parents=True, exist_ok=True)
    for old in d.glob('*.o'):
        old.unlink()


def tree(*names):
    return [item for name in names for item in ('-I', module / 'out' / name)]


jobs = []
for line in (module / 'tools/sources-ath11k.txt').read_text().splitlines():
    line = line.strip()
    if not line or line.startswith('#'):
        continue
    kind, _, name = line.partition(':') if ':' in line else ('', '', line)
    source = module / 'out' / trees[kind] / name if kind else module / name
    crypto = ['-I', module / 'shim/crypto', *tree('crypto')]
    if name == 'src/nw_fils.c':
        extra = tree('mac80211')
    elif name == 'src/nw_crypto_mac80211.c':
        extra = crypto + tree('mac80211')
    elif name.startswith('src/nw_cfg80211_') or kind == 'generated':
        extra = tree('cfg80211')
    elif kind == 'crypto':
        extra = crypto + (['-Daes_siv_encrypt=nw_aes_siv_encrypt', '-Daes_siv_decrypt=nw_aes_siv_decrypt'] if name == 'aes-siv.c' else [])
    else:
        extra = tree(trees[kind]) if kind else tree('ath11k-src') if name.startswith('src') else []
    jobs.append((source, (kind + '_' if kind else '') + source.stem + '.o', extra))
assert len({j[1] for j in jobs}) == len(jobs), 'object names'


def build(job):
    r = subprocess.run([clang, '-c', *map(str, job[2]), *map(str, flags), str(job[0]), '-o', str(raw / job[1])], capture_output=True, text=True)
    return f'{job[0]}:\n{r.stderr[:3000]}' if r.returncode else None


with ThreadPoolExecutor(8) as pool:
    failed = [e for e in pool.map(build, jobs) if e]
if failed:
    raise SystemExit(f'{len(failed)} of {len(jobs)} failed\n' + '\n'.join(failed[:6]))
keep = {'_nw_control_begin', '_nw_control_put', '_nw_control_decode'}


def symbols(directory, *options):
    text = subprocess.check_output([llvm / 'llvm-nm', '-j', *options, *(directory / j[1] for j in jobs)], text=True)
    return {n for n in text.split() if n.startswith('_')}


names = {n for n in symbols(raw, '-g', '--defined-only') if n not in keep and not n.startswith('_nw_wifi_')}
(OUT / 'names.txt').write_text(''.join(f'{n} _nwk{n}\n' for n in sorted(names)))


def rename(job):
    subprocess.run([llvm / 'llvm-objcopy', f'--redefine-syms={OUT / "names.txt"}', raw / job[1], renamed / job[1]], check=True)


with ThreadPoolExecutor(8) as pool:
    list(pool.map(rename, jobs))
needs = sorted(symbols(renamed, '-u') - symbols(renamed, '-g', '--defined-only'))
digest = hashlib.sha256(b''.join((renamed / j[1]).read_bytes() for j in jobs)).hexdigest()
(OUT / 'report.json').write_text(json.dumps(dict(objects=len(jobs), prefixed=len(names), needs=needs, sha256=digest), indent=1) + '\n')
print(f'WIFI_DRIVER_OK {len(jobs)} objects, {len(names)} names prefixed, sha256 {digest[:12]}, needs {needs}')
