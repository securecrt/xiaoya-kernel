#!/bin/sh
# Cross-build webrtc-audio-processing 2.1 (AEC3) for A113X aarch64 and
# measure sizes. Evaluation only -- see ../../docs/AEC-WEBRTC-EVAL.md.
# Does not touch wake-demo. Build trees land in ${WORK:-/tmp/aec-webrtc}.
set -eu
WORK=${WORK:-/tmp/aec-webrtc}
TC=$HOME/workspace/xiaoya-kernel/toolchain/current/bin
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$WORK/src" && cd "$WORK"

# meson is not installed system-wide on the desktop; use a venv.
[ -x venv/bin/meson ] || { python3 -m venv venv; ./venv/bin/pip -q install meson; }

cd src
if [ ! -d webrtc-audio-processing-2.1 ]; then
  curl -sL -o wap-2.1.tar.xz \
    https://freedesktop.org/software/pulseaudio/webrtc-audio-processing/webrtc-audio-processing-2.1.tar.xz
  echo "ae9302824b2038d394f10213cab05312c564a038434269f11dbf68f511f9f9fe  wap-2.1.tar.xz" | sha256sum -c -
  tar xf wap-2.1.tar.xz
fi
cd "$WORK"
# abseil-cpp 20240722.0 comes in via the bundled meson wrap
# (subprojects/abseil-cpp.wrap, wrapdb patch); no system abseil needed.
cp "$HERE/cross-aarch64.ini" .
SRC=src/webrtc-audio-processing-2.1
ARGS="--cross-file cross-aarch64.ini --buildtype=minsize -Ddebug=false -Db_ndebug=true --wrap-mode=forcefallback"
FF="-ffunction-sections -fdata-sections -mcpu=cortex-a53"

./venv/bin/meson setup build-cross-static "$SRC" $ARGS -Ddefault_library=static \
  -Dcpp_args="$FF" -Dc_args="$FF" >/dev/null
ninja -C build-cross-static -j"$(nproc)" >/dev/null

./venv/bin/meson setup build-cross-lto "$SRC" $ARGS -Ddefault_library=static -Db_lto=true \
  -Dcpp_args="$FF" -Dc_args="$FF" >/dev/null
ninja -C build-cross-lto -j"$(nproc)" >/dev/null

./venv/bin/meson setup build-cross-shared "$SRC" $ARGS -Ddefault_library=shared \
  -Dcpp_args="-mcpu=cortex-a53" -Dc_args="-mcpu=cortex-a53" >/dev/null
ninja -C build-cross-shared -j"$(nproc)" >/dev/null

# Link the synthetic test against the LTO static libs (gc-sections) and
# report stripped size -- this is the marginal cost inside wake-demo,
# whose bundle already ships the toolchain glibc + libstdc++.
INC="-I$SRC -I$SRC/webrtc -Ibuild-cross-lto -I$SRC/subprojects/abseil-cpp-20240722.0"
$TC/aarch64-linux-g++ -Os -flto -mcpu=cortex-a53 -std=c++17 $FF $INC \
  "$HERE/aec3-test.cpp" -o aec3-test-cross \
  -Wl,--gc-sections -Wl,--start-group $(find build-cross-lto -name '*.a') \
  -Wl,--end-group -lpthread -ldl -lm
cp aec3-test-cross aec3-test-cross.stripped
$TC/aarch64-linux-strip aec3-test-cross.stripped
ls -l aec3-test-cross.stripped
$TC/aarch64-linux-size aec3-test-cross.stripped
$TC/aarch64-linux-readelf -d aec3-test-cross.stripped | grep NEEDED
