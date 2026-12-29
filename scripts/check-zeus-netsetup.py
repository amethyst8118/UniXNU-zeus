#!/usr/bin/env python3
"""Runs the settings logic of userspace/unixnu-netsetup.c on this Mac against test files (never the Mac's own network settings). usage: check-zeus-netsetup.py [PHONE-PREFERENCES.PLIST]"""
import plistlib, subprocess, sys, tempfile
from pathlib import Path
source = Path(__file__).resolve().parents[1] / 'userspace/unixnu-netsetup.c'
bare = {'System': {'System': {'ComputerName': 'iPhone'}}, '__VERSION__': 20191120}
if len(sys.argv) > 1:
    bare = plistlib.loads(Path(sys.argv[1]).read_bytes())
other = dict(bare, NetworkServices={'A': {'Interface': {'DeviceName': 'en2'}}}, CurrentSet='/Sets/S', Sets={'S': {'UserDefinedName': 'Mine', 'Network': {
    'Global': {'IPv4': {'ServiceOrder': ['A']}}, 'Service': {'A': {'__LINK__': '/NetworkServices/A'}}}}})
has = dict(other, NetworkServices={'A': {'Interface': {'DeviceName': 'en0'}, 'IPv4': {'ConfigMethod': 'Manual'}}})
with tempfile.TemporaryDirectory() as d:
    d = Path(d).resolve()
    program = d / 'netsetup'
    subprocess.run(['xcrun', 'clang', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-framework', 'CoreFoundation', '-framework',
                    'SystemConfiguration', source, '-o', program], check=True)
    for name, before in (('bare', bare), ('other', other), ('has', has)):
        f = d / f'{name}.plist'; f.write_bytes(plistlib.dumps(before, fmt=plistlib.FMT_BINARY))
        for _ in range(2):   # the second run must change nothing
            subprocess.run([program, f], check=True, timeout=20)
            after = plistlib.loads(f.read_bytes())
            if name == 'has':
                assert after == before; continue
            new = [k for k, v in after['NetworkServices'].items() if v['Interface']['DeviceName'] == 'en0']
            assert len(new) == 1 and after['NetworkServices'][new[0]]['IPv4'] == {'ConfigMethod': 'DHCP'}
            current = after['Sets'][after['CurrentSet'].removeprefix('/Sets/')]['Network']
            assert current['Service'][new[0]] == {'__LINK__': '/NetworkServices/' + new[0]}
            assert current['Global']['IPv4']['ServiceOrder'] == (['A'] if name == 'other' else []) + new
            assert after['System'] == before['System'] and (name == 'bare' or after['CurrentSet'] == '/Sets/S')
    f.write_bytes(b'broken'); assert subprocess.run([program, f], timeout=20).returncode == 1 and f.read_bytes() == b'broken'
print('PASS: service added once, other settings kept, an existing en0 service untouched')
