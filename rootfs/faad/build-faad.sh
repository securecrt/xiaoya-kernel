#!/bin/sh
# Build the static aarch64 faad (AAC decoder) the speaker music
# player pipes ADTS into. Source: faad2 2.11.2 (GPL), built with
# the buildroot toolchain so the binary is self-contained and does
# not depend on the rootfs glibc version.
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TOOLCHAIN="$HOME/workspace/xiaoya-kernel/bluez-build/buildroot-2026.11/output/host/bin"
export PATH="$TOOLCHAIN:$PATH"
WORK="${TMPDIR:-/tmp}/faad2-build"
mkdir -p "$WORK"
cd "$WORK"
if [ ! -d faad2-2.11.2 ]; then
    curl -fsSL -o faad2.tar.gz \
        https://github.com/knik0/faad2/archive/refs/tags/2.11.2.tar.gz
    tar xzf faad2.tar.gz
fi
cd faad2-2.11.2
rm -rf build
FAAD_CFLAGS="-O3 -mcpu=cortex-a53+crc+crypto -flto=auto -fno-math-errno -fno-trapping-math -ffunction-sections -fdata-sections -DNDEBUG"
cmake -B build \
    -DCMAKE_SYSTEM_NAME=Linux \
    -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-buildroot-linux-gnu-gcc \
    -DCMAKE_AR="$TOOLCHAIN/aarch64-buildroot-linux-gnu-gcc-ar" \
    -DCMAKE_RANLIB="$TOOLCHAIN/aarch64-buildroot-linux-gnu-gcc-ranlib" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS_RELEASE="$FAAD_CFLAGS" \
    -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_EXE_LINKER_FLAGS="-static -flto=auto -Wl,--gc-sections"
cmake --build build -j"$(nproc)"
aarch64-buildroot-linux-gnu-strip build/faad
cp build/faad "$SCRIPT_DIR/../overlay/usr/local/bin/faad"
echo "installed overlay/usr/local/bin/faad"
