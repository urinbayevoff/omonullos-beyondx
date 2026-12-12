#!/bin/bash
# Builds zrn-haptic.ko and zrn-flash.ko for the Galaxy S10 5G (7.1.0-zboot)
# against the prepared 7.1 tree, gently on the little cores (-j1).
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
B=${B:-$HOME/omonullos-src/build} K=$B/linux-7.1 M=${M:-$B/haptics-bx}
export PATH=$B/hostbin:$B/toolchain/arm-gnu-toolchain-14.2.rel1-$(uname -m)-aarch64-none-linux-gnu/bin:$PATH
export LC_ALL=C ARCH=arm64 CROSS_COMPILE=aarch64-none-linux-gnu- KBUILD_MODPOST_WARN=1
O=out-beyondx
[ -x "$K/$O/scripts/mod/modpost" ] || O=out-snd
mkdir -p "$M"
cp "$ROOT/haptics/zrn_haptic_main.c" "$ROOT/haptics/dev_main.c" "$ROOT/leds/zrn-flash.c" "$M/"
cat <<'KBUILD' > "$M/Kbuild"
obj-m += zrn-haptic.o
zrn-haptic-y := zrn_haptic_main.o
obj-m += zrn-haptic-dev.o
zrn-haptic-dev-y := dev_main.o
CFLAGS_dev_main.o := -DZH_DEV
obj-m += zrn-flash.o
KBUILD
taskset -c 0-3 nice -n 19 make -s -j1 -C "$K" O=$O M="$M" modules 2>&1 | grep -E "error|warning|undefined" || true
ls -lh "$M/zrn-haptic.ko" "$M/zrn-haptic-dev.ko" "$M/zrn-flash.ko"
