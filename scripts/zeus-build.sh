#!/bin/bash
# Build zeus's kernel on a UniXNU checkout (macOS). usage: scripts/zeus-build.sh UNIXNU_DIR [config|kernel]     (default: kernel)
# ZEUS_DATA_SEED names the Data seed. The checkout is reset to HEAD: it holds no work of its own, every change is a patch of this repository.
set -euo pipefail
DEVICE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd); ROOT=$(cd "$1" && pwd); STOP=${2:-kernel}
export ZERO_AR_DATE=1 UNIXNU_DEVICE=$DEVICE
step() { echo; echo "=== $(date +%H:%M:%S) $*"; }
cd "$ROOT"
step "clean tree"
git clean -qfd -e out -e build -e .cache -e cache -e drivers -e kits
python3 "$DEVICE/scripts/zeus-upstream.py" apply "$ROOT" tree
step "configure and fetch"
./unixnu defconfig zeus_ios26_defconfig -D "$DEVICE"
./unixnu fetch -D "$DEVICE"
python3 "$DEVICE/scripts/zeus-upstream.py" apply "$ROOT" components
install -m 0644 "$DEVICE/patches/xnuprelink/fileset-zeus-23F84-symbols.json" kits/XnuPrelink/fixtures/
./unixnu status -D "$DEVICE" | head -40
[ "$STOP" = config ] && { echo NEXT_CONFIG_OK; exit 0; }
step "kernel"
./unixnu build kernel -D "$DEVICE" --data-ramdisk "$ZEUS_DATA_SEED"
# A stubbed or missing target is a kernel function an original kext calls and this kernel does not provide: pin it in patches/xnuprelink.
python3 - <<'PY'
import json, sys
d = json.load(open('out/zeus/ios-26.5.2-23F84/zeus_ios26/kernel/kernel.json'))
stubbed, missing = (sum(len(v) for v in d.get(k, {}).values()) for k in ('stubbed', 'missing'))
print('stubbed_targets', stubbed, 'missing_targets', missing)
sys.exit(1 if stubbed or missing else 0)
PY
echo NEXT_KERNEL_OK
