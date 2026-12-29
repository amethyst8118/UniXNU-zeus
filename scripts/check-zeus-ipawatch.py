#!/usr/bin/env python3
"""Runs userspace/unixnu-ipawatch.m on the Mac with a stand-in installer: only finished install-*.ipa files are taken, once each."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='zeus-ipawatch-') as name:
    work = Path(name)
    tool = work / 'ipawatch'
    subprocess.run(['xcrun', 'clang', '-fobjc-arc', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=address,undefined', '-framework', 'Foundation',
                    root / 'userspace/unixnu-ipawatch.m', '-o', tool], check=True)
    downloads = work / 'groups/ONE/File Provider Storage/Downloads'
    downloads.mkdir(parents=True)
    (work / 'groups/TWO').mkdir()
    installer = work / 'installer'
    installer.write_text(f'#!/bin/sh\necho "$1" >> "{work}/calls"\ncase "$1" in *bad*) echo "refused by test"; exit 1;; esac\n')
    installer.chmod(0o755)
    zipped = b'PK\3\4' + bytes(4096)
    for file, data in (('install-good.ipa', zipped), ('install-bad app.ipa', zipped), ('other.ipa', zipped), ('install-page.ipa', b'<html>' + bytes(4096)),
                       ('install-tiny.ipa', b'PK\3\4'), ('install-x.zip', zipped)):
        (downloads / file).write_bytes(data)
    os.symlink(work / 'groups/ONE/File Provider Storage/Downloads/other.ipa', downloads / 'install-link.ipa')
    growing = downloads / 'install-growing.ipa'
    growing.write_bytes(zipped)
    process = subprocess.Popen([tool, work / 'groups', installer, '9', '1'], stderr=subprocess.PIPE, text=True)
    import time
    end = time.time() + 3.5
    while time.time() < end:                      # still downloading: never taken while it grows
        with growing.open('ab') as stream:
            stream.write(bytes(512))
        time.sleep(0.2)
        assert growing.exists(), 'took an unfinished file'
    # Later: a new group with a file, and a new file in a folder that had been quiet.
    late = work / 'late/File Provider Storage'
    late.mkdir(parents=True)
    (late / 'install-late.ipa').write_bytes(zipped)
    os.rename(work / 'late', work / 'groups/THREE')
    (work / 'groups/ONE/File Provider Storage/install-second.ipa').write_bytes(zipped)
    log = process.communicate(timeout=30)[1]
    assert process.returncode == 0, log
    calls = sorted(Path(line).name for line in (work / 'calls').read_text().splitlines())
    assert calls == ['install-bad app.ipa', 'install-good.ipa', 'install-growing.ipa', 'install-late.ipa', 'install-second.ipa'], calls
    left = sorted(p.name for p in downloads.iterdir())
    assert left == ['install-bad app.ipa.failed', 'install-bad app.ipa.failed.txt', 'install-good.ipa.installed', 'install-growing.ipa.installed',
                    'install-link.ipa', 'install-page.ipa.failed', 'install-page.ipa.failed.txt', 'install-tiny.ipa', 'install-x.zip', 'other.ipa'], left
    assert 'refused by test' in (downloads / 'install-bad app.ipa.failed.txt').read_text()
print('PASS: only finished install-*.ipa archives are installed, each once; links, other names and other types are left alone; reasons are kept')
