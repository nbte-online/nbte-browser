#!/usr/bin/env bash
# Build Browser: the bridge daemon (browser-qnx), the HMI plugin (libBrowser.so -> Browser), check the plugin's
# imports against the firmware, and stage the plugin folder (default ../../packages/Browser, or the folder given).
# The web engine is not built or staged here: it lives outside the repo (see README.md, "Engine").
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
cc -std=c11 -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -Wall -Wextra -Werror -I src tests/test_core.c src/br_core.c \
    -o build/test_core
build/test_core
source vendor/nbte/c/qnx-build.sh
qnx_exe build/browser-qnx src/browser.c src/br_core.c vendor/nbte/c/nbte_draw.c vendor/nbte/c/nbte_touch.c
qnx_plugin build/Browser libBrowser.so src/browser_app.cpp src/br_core.c
# access / ftruncate / kill / mkdir / spawn are reported missing: they live in libc.so.3 in the boot IFS, which the
# check does not see without a probe on the unit (HUD Tach and ID6Term use the same calls)
PYTHONPATH=vendor python3 -m nbte.check_symbols --no-probe "$PWD/build/Browser" | tail -n 2 || true
OUT=${1:-../../packages/Browser}
mkdir -p "$OUT"
cp res/browser.conf "$OUT/browser.defaults.conf"
cp build/Browser build/browser-qnx res/Browser.xml res/Browser.manifest res/nbtapp.ini "$OUT/"
cp VERSION "$OUT/version.txt"
chmod 755 "$OUT/Browser" "$OUT/browser-qnx"
echo "staged in $OUT"
