"""Grows the APFS container of a raw Data disk to N GiB on this Mac, never mounting it, and checks the file system before and after.
After UniXNU's scripts/seed-data-grow.py. The input is not changed. usage: grow-disk.py IN.raw OUT.raw GIB"""
import os, plistlib, re, subprocess, sys, time
src, out, gib = sys.argv[1], sys.argv[2], int(sys.argv[3])
run = lambda *a: subprocess.run(a, capture_output=True, text=True)
if os.path.exists(out): sys.exit('OUT exists')
if run('cp', '-c', src, out).returncode: sys.exit('clone failed')   # an APFS clone: no copy, IN stays
def attach():
    r = run('hdiutil', 'attach', '-imagekey', 'diskimage-class=CRawDiskImage', '-nomount', '-nobrowse', out)
    if r.returncode: sys.exit('attach: ' + r.stderr)
    disk = re.match(r'/dev/(disk\d+)', r.stdout)[1]
    for _ in range(40):
        for c in plistlib.loads(subprocess.check_output(['diskutil', 'apfs', 'list', '-plist']))['Containers']:
            if any(s['DeviceIdentifier'].startswith(disk) for s in c['PhysicalStores']): return disk, c['ContainerReference'], [v['DeviceIdentifier'] for v in c['Volumes']]
        time.sleep(.5)
    run('hdiutil', 'detach', disk, '-force'); sys.exit('no APFS container on ' + disk)
def fsck(when):
    disk, container, volumes = attach()
    try:
        r = run('fsck_apfs', '-n', '-l', '/dev/r' + container)
        text = r.stdout + r.stderr; print(f'fsck {when}: exit {r.returncode};', '; '.join(l.strip() for l in text.splitlines() if re.search('appears|corrupt|rror|warning|invalid', l))[:600])
        return r.returncode == 0
    finally: run('hdiutil', 'detach', disk, '-force')
before = fsck('before')
os.truncate(out, gib << 30); disk, container, volumes = attach()
try:
    r = run('diskutil', 'apfs', 'resizeContainer', container, '0'); print('resize:', r.returncode, (r.stdout + r.stderr).strip().splitlines()[-1][:200])
finally: run('hdiutil', 'detach', disk, '-force')
if r.returncode: print(r.stdout[-1500:], r.stderr[-800:]); sys.exit(1)
with open(out, 'rb') as f: h = f.read(4096)
size = int.from_bytes(h[40:48], 'little') * 4096
after = fsck('after'); print('container', size / 2**30, 'GiB,', os.stat(out).st_blocks * 512 >> 20, 'MiB on disk')
sys.exit(0 if h[32:36] == b'NXSB' and size == gib << 30 and after else 'STOP: not as asked')
