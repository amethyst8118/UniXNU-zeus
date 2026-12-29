#!/usr/bin/env python3
"""Stage wpa_supplicant and its launchd job for the Data add-on ([payload.runtime] wifi_tool; after UniXNU-sheng's build-wifi-userspace.py).

Usage: build-zeus-wifi-userspace.py OUT TARGET. The supplicant is the one of the Wi-Fi module (ZEUS_WIFI_MODULE or ~/zeus-next/wifi-module),
built by its own tools/build-supplicant.py. Its programs go to the add-on's libexec/, which the kernel shows over /usr/libexec
(patches/xnu-12377/zeus-launchd-cache-overlay.patch). The radio's firmware is private and comes with the owner's add-on, so there is none here."""
import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

out, target = Path(sys.argv[1]).resolve(), sys.argv[2]
if target != 'ios27':
    raise SystemExit(f'unsupported target {target}')
page_size = os.environ.get('UNIXNU_PAGE_SIZE', '4096')
module = Path(os.environ.get('ZEUS_WIFI_MODULE', Path.home() / 'zeus-next/wifi-module')) / 'ath11k'
build = module / 'tools/build-supplicant.py'
text = build.read_text()
if 'arm64e-apple-ios27.0' in text:      # iOS 26.5.2 would refuse a program made for 27
    build.write_text(text.replace('arm64e-apple-ios27.0', 'arm64e-apple-ios26.0'))
subprocess.run([sys.executable, build, '--target', 'ios', '--jobs', '4'], check=True)
for name in ('bin', 'etc/wifi', 'daemons'):
    (out / name).mkdir(parents=True, exist_ok=True)
def sign(binary, identifier):
    subprocess.run(['xcrun', 'strip', '-S', '-x', binary], check=True)
    binary.chmod(0o755)
    entitlements = out / 'entitlements.plist'
    entitlements.write_bytes(plistlib.dumps({'com.apple.private.security.no-container': True}))
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', page_size, '--identifier', identifier,
                    '--entitlements', entitlements, binary], check=True)
    subprocess.run(['codesign', '--verify', '--strict', binary], check=True)
    minimum = subprocess.run(['xcrun', 'vtool', '-show-build', binary], check=True, capture_output=True, text=True).stdout
    assert re.search(r'minos 26\.0', minimum), minimum


# Gives en0 a network service when iOS has none (userspace/unixnu-netsetup.c), so that it asks for an address.
netsetup = out / 'bin/unixnu-netsetup'
sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
subprocess.run(['xcrun', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk, '-Os', '-Wall', '-Wextra', '-Werror', '-framework', 'CoreFoundation',
                '-framework', 'SystemConfiguration', Path(__file__).resolve().parents[1] / 'userspace/unixnu-netsetup.c', '-o', netsetup], check=True)
sign(netsetup, 'org.unixnu.wifi.netsetup')
(out / 'daemons/org.unixnu.wifi.netsetup.plist').write_bytes(plistlib.dumps({
    'Label': 'org.unixnu.wifi.netsetup', 'ProgramArguments': ['/usr/libexec/unixnu-netsetup'], 'RunAtLoad': True, 'UserName': 'root',
    'StandardErrorPath': '/private/var/log/unixnu-netsetup.log', 'ProcessType': 'Interactive'}))
# Installs an IPA the owner downloads as install-*.ipa (userspace/unixnu-ipawatch.m, with AppSync's unixnu-appinst).
ipawatch = out / 'bin/unixnu-ipawatch'
subprocess.run(['xcrun', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk, '-fobjc-arc', '-Os', '-Wall', '-Wextra', '-Werror', '-framework',
                'Foundation', Path(__file__).resolve().parents[1] / 'userspace/unixnu-ipawatch.m', '-o', ipawatch], check=True)
sign(ipawatch, 'org.unixnu.ipawatch')
(out / 'daemons/org.unixnu.ipawatch.plist').write_bytes(plistlib.dumps({
    'Label': 'org.unixnu.ipawatch', 'ProgramArguments': ['/usr/libexec/unixnu-ipawatch'], 'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 30,
    'UserName': 'root', 'EnvironmentVariables': {'TMPDIR': '/private/var/tmp/'}, 'StandardErrorPath': '/private/var/log/unixnu-ipawatch.log'}))
binary = out / 'bin/unixnu-wpa_supplicant'
shutil.copy2(module / 'out/wpa-ios/bin/wpa_supplicant', binary)
sign(binary, 'org.unixnu.wifi.supplicant')
detail = subprocess.run(['codesign', '--display', '--verbose=4', binary], check=True, capture_output=True, text=True).stderr
cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M).group(1)
(out / 'etc/wifi/wpa_supplicant.conf').write_text('# Networks arrive from the native Wi-Fi control channel.\nap_scan=1\n')
job = {'Label': 'org.unixnu.wifi.supplicant',
       'ProgramArguments': ['/usr/libexec/unixnu-wpa_supplicant', '-Dsheng', '-ien0', '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf', '-q', '-s'],
       'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 3, 'UserName': 'root', 'Umask': 0o77, 'ProcessType': 'Interactive'}
(out / 'daemons/org.unixnu.wifi.supplicant.plist').write_bytes(plistlib.dumps(job))
files = [p for name in ('bin', 'etc/wifi', 'daemons') for p in sorted((out / name).rglob('*')) if p.is_file()]
(out / 'report.json').write_text(json.dumps({'built': True, 'target': target, 'cdhash': cdhash, 'daemons_prefix': 'daemons',
    'files': {str(p.relative_to(out)): hashlib.sha256(p.read_bytes()).hexdigest() for p in files}}, indent=2) + '\n')
print(f'ZEUS_WIFI_USERSPACE_OK {binary.stat().st_size} bytes, cdhash {cdhash}')
