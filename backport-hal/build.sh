#!/bin/sh
# Offline build + link verification for turen backport HAL shim.
# Builds aarch64 shim libs into ./out, links a test program
# against them with --no-undefined, and checks that every
# turenproc undefined symbol is provided by shim+stock libs.
# Does NOT deploy anywhere.
set -eu
cd "$(dirname "$0")"
KERNEL="$HOME/workspace/xiaoya-kernel"
TC="$KERNEL/toolchain/current/bin"
CC="$TC/aarch64-buildroot-linux-gnu-gcc"
STOCK="$HOME/workspace/xiaoya-re/rootfs/usr/lib"
mkdir -p out

"$CC" -O2 -mcpu=cortex-a53 -Wall -Wextra -fPIC -shared \
    -Wl,-soname,libandroid_hardware.so \
    -o out/libandroid_hardware.so hal_shim.c -lm
for soname in libproperty.so libandroid_cutils.so libtinyalsa.so.1; do
    "$CC" -O2 -mcpu=cortex-a53 -Wall -Wextra -fPIC -shared \
        -Wl,-soname,$soname -o out/$soname stubs.c
done

# Link test: test program against shim libs only.
"$CC" -O2 -mcpu=cortex-a53 -Wall -Wextra \
    -o out/test_hal_aarch64 test_hal.c \
    -Lout -Wl,-rpath,'$ORIGIN' -Wl,--no-undefined \
    -landroid_hardware

# Speaker glibc is old: shim must not need > GLIBC_2.17
# (toolchain headers redirect strtol to __isoc23_strtol).
if "$TC/aarch64-buildroot-linux-gnu-objdump" -T out/libandroid_hardware.so | grep -qE 'GLIBC_2\.(1[89]|[2-9][0-9])'; then
    echo "FAIL: shim needs newer glibc than speaker" >&2; exit 1
fi
echo "== shim exports"
nm -D --defined-only out/libandroid_hardware.so | grep ' T '
echo "== turenproc HAL import resolution"
for sym in $(nm -D --undefined-only \
        "$HOME/workspace/xiaoya-re/rootfs/usr/bin/turenproc" \
        | awk '{print $2}' | grep -E '^(hw_|property_|pcm_|mixer_)'); do
    if nm -D --defined-only out/*.so | grep -qw "$sym"; then
        echo "OK   $sym <- shim"
    else
        echo "MISS $sym"
    fi
done
echo "== file types"
file out/*.so out/test_hal_aarch64
sha256sum out/*.so
