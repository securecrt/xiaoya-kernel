#!/bin/sh
# Build trimmed SpeexDSP (echo + preprocess only) for the speaker
# (aarch64 static lib) and the host (x86_64, for aec-test).
# Run on the desktop build host. Does NOT touch the speaker or
# the live NFS rootfs; products land in this directory:
#   libspeexdsp.a          aarch64 static, echo+preprocess only
#   include/speex/*.h      speex_echo.h, speex_preprocess.h, types
#   build-host/aec-test    host synthetic-echo test binary
#
# Trimming: upstream has no configure switch to drop modules, so
# configure only generates config.h / type headers
# (--disable-examples --disable-shared --enable-static,
# floating-point + smallft FFT, the upstream defaults) and we
# compile just the objects echo+preprocess need:
#   mdf.c (AEC) preprocess.c (denoise/AGC/VAD/residual echo)
#   fftwrap.c filterbank.c smallft.c (their dependencies)
# Excluded: jitter.c resample.c buffer.c scal.c (decorrelator).
# Note: speex_decorrelate* (scal.c) is therefore NOT in the lib.
set -eu
cd "$(dirname "$0")"
KERNEL="$HOME/workspace/xiaoya-kernel"
TC="$KERNEL/toolchain/current/bin"
CROSS_CC="$TC/aarch64-buildroot-linux-gnu-gcc"
CROSS_AR="$TC/aarch64-buildroot-linux-gnu-gcc-ar"
CROSS_RANLIB="$TC/aarch64-buildroot-linux-gnu-gcc-ranlib"
CROSS_SIZE="$TC/aarch64-buildroot-linux-gnu-size"

VER=1.2.1
TARBALL="speexdsp-$VER.tar.gz"
URL="https://ftp.osuosl.org/pub/xiph/releases/speex/$TARBALL"
SHA256=8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d
SRCS="mdf preprocess fftwrap filterbank smallft"
CROSS_CFLAGS="-O3 -mcpu=cortex-a53+crc+crypto -flto=auto -ffat-lto-objects -fno-math-errno -fno-trapping-math -ffunction-sections -fdata-sections -Wall"
HOST_CFLAGS="-O3 -fno-math-errno -fno-trapping-math -ffunction-sections -fdata-sections -Wall"

if [ ! -f "$TARBALL" ]; then
    echo "downloading $URL"
    curl -fL -o "$TARBALL" "$URL"
fi
echo "$SHA256  $TARBALL" | sha256sum -c -

# build_one <name> <cc> <ar> <ranlib> <cflags> <configure-host-args...>
build_one() {
    name=$1; cc=$2; ar=$3; ranlib=$4; cflags=$5; shift 5
    dir="build-$name"
    rm -rf "$dir"
    mkdir -p "$dir"
    tar xzf "$TARBALL" -C "$dir"
    src="$dir/speexdsp-$VER"
    # xiaoya fork: per-mic residual echo (stock libr2aec
    # preprocess_run mic_idx); see patches/
    patch -s -p1 -d "$src" < patches/per-mic-residual.patch
    ( cd "$src" && CC="$cc" CFLAGS="$cflags" ./configure \
        --disable-examples --disable-shared --enable-static \
        --with-fft=smallft "$@" > ../configure.log 2>&1 )
    objs=""
    for s in $SRCS; do
        # shellcheck disable=SC2086
        "$cc" $cflags -DHAVE_CONFIG_H \
            -I"$src" -I"$src/include" -I"$src/libspeexdsp" \
            -c "$src/libspeexdsp/$s.c" -o "$dir/$s.o"
        objs="$objs $dir/$s.o"
    done
    rm -f "$dir/libspeexdsp.a"
    # shellcheck disable=SC2086
    "$ar" rcs "$dir/libspeexdsp.a" $objs
    "$ranlib" "$dir/libspeexdsp.a"
}

echo "== cross aarch64 =="
build_one cross "$CROSS_CC" "$CROSS_AR" "$CROSS_RANLIB" "$CROSS_CFLAGS" \
    --host=aarch64-buildroot-linux-gnu
cp build-cross/libspeexdsp.a ./libspeexdsp.a
mkdir -p include/speex
cp "build-cross/speexdsp-$VER/include/speex/speex_echo.h" \
   "build-cross/speexdsp-$VER/include/speex/speex_preprocess.h" \
   "build-cross/speexdsp-$VER/include/speex/speexdsp_types.h" \
   "build-cross/speexdsp-$VER/include/speex/speexdsp_config_types.h" \
   include/speex/
cp "build-cross/speexdsp-$VER/COPYING" ./COPYING.speexdsp

echo "== host x86_64 + test =="
build_one host gcc ar ranlib "$HOST_CFLAGS"
# shellcheck disable=SC2086
gcc $HOST_CFLAGS -Iinclude -o build-host/aec-test aec-test.c \
    build-host/libspeexdsp.a -lm
./build-host/aec-test

echo "== products =="
ls -l libspeexdsp.a include/speex/
"$CROSS_SIZE" libspeexdsp.a
sha256sum libspeexdsp.a
echo "link:  <app>.c -Irootfs/aec/include rootfs/aec/libspeexdsp.a -lm"
echo "       (add -Wl,--gc-sections to drop unused preprocess parts)"
