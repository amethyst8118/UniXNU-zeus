"""Which pages of the new store the phone can copy from its old one, and which must be sent. usage: store-delta.py DIR DATA_BLOCK (blocks before page 0)
DIR: old.raw new.raw old-bitmap.bin out/{head.bin,data.bin,runs.txt} -> out/delta.bin, out/delta.json"""
import hashlib, json, sys
from pathlib import Path
d = Path(sys.argv[1]); first = int(sys.argv[2]); bitmap = (d / 'old-bitmap.bin').read_bytes(); old_pages = (d / 'old.raw').stat().st_size // 4096
runs = [tuple(map(int, l.split())) for l in (d / 'out/runs.txt').read_text().splitlines()]
has = lambda i: i < old_pages and bitmap[i >> 3] >> (i & 7) & 1
copy, delta, sent = [], [], hashlib.sha256(); whole = hashlib.sha256()
def add(l, i):
    if l and l[-1][0] + l[-1][1] == i: l[-1][1] += 1
    else: l.append([i, 1])
with open(d / 'old.raw', 'rb') as o, open(d / 'out/data.bin', 'rb') as n, open(d / 'out/delta.bin', 'wb') as out:
    for block, count in runs:
        page = block - first; at = 0
        while at < count:
            k = min(1024, count - at); b = n.read(k * 4096); assert len(b) == k * 4096; whole.update(b)
            o.seek((page + at) * 4096); a = o.read(k * 4096); a += bytes(len(b) - len(a))
            for j in range(k):
                i = page + at + j; p = b[j * 4096:j * 4096 + 4096]
                if has(i) and a[j * 4096:j * 4096 + 4096] == p: add(copy, i)
                else: add(delta, i); out.write(p); sent.update(p)
            at += k
    assert not n.read(1)
# short copies between sent pages cost a dd each: that is fine, but keep the numbers sane
assert sum(c for _, c in copy) + sum(c for _, c in delta) == sum(c for _, c in runs)
json.dump(dict(copy=copy, delta=delta, runs=runs, data_sha256=whole.hexdigest(), delta_sha256=sent.hexdigest(), head_sha256=hashlib.sha256((d / 'out/head.bin').read_bytes()).hexdigest()), open(d / 'out/delta.json', 'w'))
print(f'copy {sum(c for _, c in copy) >> 8} MiB in {len(copy)} runs, send {sum(c for _, c in delta) * 4} KiB in {len(delta)} runs: DELTA_OK')
