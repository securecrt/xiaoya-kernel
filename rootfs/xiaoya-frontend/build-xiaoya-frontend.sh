#!/bin/sh
# Build xiaoya-frontend + assemble its runtime bundle into overlay and
# the live NFS rootfs. Run on the desktop build host.
#
# Pure microWakeWord wake design: single wake word, mww model
# is the only wake judge; the daemon neither links nor loads
# sherpa. Bundle (/usr/local/lib/wake/): toolchain glibc +
# libstdc++ (rootfs vendor glibc is 2.23 with no libstdc++),
# libtensorflowlite_c, xiaoya_xiaoya.tflite. The sherpa-onnx
# libs + zh-en-3M model are also kept in the bundle for the
# future local offline-command ASR stage (user decision
# 2026-12-11: sherpa is useful later, just not in the wake
# path). The binary's PT_INTERP and rpath point into the
# bundle, so nothing else in the rootfs changes.
set -eu
cd "$(dirname "$0")"
KERNEL="$HOME/workspace/xiaoya-kernel"
TC="$KERNEL/toolchain/current"
CC="$TC/bin/aarch64-buildroot-linux-gnu-gcc"
CXX="$TC/bin/aarch64-buildroot-linux-gnu-g++"
SYSROOT="$TC/aarch64-buildroot-linux-gnu/sysroot"
EVAL="${WAKE_EVAL_DIR:-/tmp/wake-eval}"
WEBRTC_SRC="${WEBRTC_SRC:-/tmp/aec-webrtc/src/webrtc-audio-processing-2.1}"
WEBRTC_BUILD="${WEBRTC_BUILD:-/tmp/aec-webrtc/build-cross-o3lto}"
SHERPA="$EVAL/sherpa-onnx-v2.0.4-linux-aarch64-shared-cpu"
MODEL="$EVAL/sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20"
OVERLAY="$KERNEL/rootfs/overlay"
BUNDLE="$OVERLAY/usr/local/lib/wake"


mkdir -p "$BUNDLE/model" "$OVERLAY/usr/local/bin" "$OVERLAY/usr/local/share"

# --- binary: interp + rpath into the bundle ---
# SpeexDSP AEC statically linked from ../aec + WebRTC AEC3 from WEBRTC_BUILD
# (compiled with -O3 -mcpu=cortex-a53+crc+crypto -flto=auto -Db_staticpic=false).
AEC="$KERNEL/rootfs/aec"
[ -f "$AEC/libspeexdsp.a" ] || { echo "missing $AEC/libspeexdsp.a" >&2; exit 1; }
[ -f "$WEBRTC_BUILD/webrtc/modules/audio_processing/libwebrtc-audio-processing-2.a" ] || {
    echo "missing $WEBRTC_BUILD/webrtc/modules/audio_processing/libwebrtc-audio-processing-2.a" >&2
    exit 1
}
OBJ_DIR="${TMPDIR:-/tmp}/fe-o3lto-obj"
rm -rf "$OBJ_DIR" && mkdir -p "$OBJ_DIR"
FE_CFLAGS="-O3 -mcpu=cortex-a53+crc+crypto -flto=auto -fno-math-errno -fno-trapping-math -ffunction-sections -fdata-sections -Wall -Wextra -I$AEC/include -I."
FE_CXXFLAGS="-O3 -mcpu=cortex-a53+crc+crypto -flto=auto -fno-math-errno -fno-trapping-math -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections -std=c++17 -I$WEBRTC_SRC -I$WEBRTC_SRC/webrtc -I$WEBRTC_SRC/subprojects/abseil-cpp-20240722.0 -I."
for f in xiaoya-frontend.c frontend.c frontend_config.c fe_common.c capture.c aec_mc.c beam_freq.c selector.c vad.c gain.c wake.c ipc.c mww_model.c mww_frontend.c; do
    "$CC" $FE_CFLAGS -c "$f" -o "$OBJ_DIR/${f%.c}.o"
done
"$CXX" $FE_CXXFLAGS -c aec_webrtc.cpp -o "$OBJ_DIR/aec_webrtc.o"
TFLITE_LIB_DIR="$EVAL/tflite-kit/lib"
[ -f "$TFLITE_LIB_DIR/libtensorflowlite_c.so" ] || TFLITE_LIB_DIR="$BUNDLE"
"$CXX" -O3 -mcpu=cortex-a53+crc+crypto -flto=auto -fno-math-errno -fno-trapping-math \
    -o "$OVERLAY/usr/local/bin/xiaoya-frontend" \
    "$OBJ_DIR"/*.o \
    -Wl,--dynamic-linker,/usr/local/lib/wake/ld-linux-aarch64.so.1 \
    -Wl,-rpath,/usr/local/lib/wake -Wl,--gc-sections \
    -Wl,--start-group \
    "$WEBRTC_BUILD/webrtc/modules/audio_processing/libwebrtc-audio-processing-2.a" \
    "$WEBRTC_BUILD/webrtc/api/liblibapi.a" \
    "$WEBRTC_BUILD/webrtc/common_audio/libcommon_audio.a" \
    "$WEBRTC_BUILD/webrtc/modules/third_party/fft/liblibfft.a" \
    "$WEBRTC_BUILD/webrtc/rtc_base/liblibbase.a" \
    "$WEBRTC_BUILD/webrtc/system_wrappers/libsystem_wrappers.a" \
    "$WEBRTC_BUILD/webrtc/third_party/pffft/liblibpffft.a" \
    "$WEBRTC_BUILD/webrtc/third_party/rnnoise/liblibrnnoise.a" \
    "$WEBRTC_BUILD/subprojects/abseil-cpp-20240722.0"/libabsl_*.a \
    -Wl,--end-group \
    -L"$TFLITE_LIB_DIR" -ltensorflowlite_c "$AEC/libspeexdsp.a" -lm -ldl -lpthread -lrt
rm -rf "$OBJ_DIR"
"$TC/bin/aarch64-buildroot-linux-gnu-strip" "$OVERLAY/usr/local/bin/xiaoya-frontend" || true
chmod +x "$OVERLAY/usr/local/bin/xiaoya-frontend"

# --- glibc/libstdc++ closure from the toolchain sysroot ---
for l in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libdl.so.2 \
         libpthread.so.0 librt.so.1 libgcc_s.so.1; do
    cp -L "$SYSROOT/lib/$l" "$BUNDLE/$l"
done
cp -L "$SYSROOT/usr/lib/libstdc++.so.6" "$BUNDLE/libstdc++.so.6"

cp "$EVAL/tflite-kit/lib/libtensorflowlite_c.so" "$BUNDLE/"
cp "$KERNEL/mww-train/trained_models/xiaoya_beam6/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite" "$BUNDLE/model/xiaoya_xiaoya.tflite"

# --- sherpa-onnx retained for future offline-command ASR ---
# Not linked or loaded by xiaoya-frontend; kept complete in rootfs.
[ -d "$SHERPA/lib" ] || { echo "missing $SHERPA" >&2; exit 1; }
[ -d "$MODEL" ] || { echo "missing $MODEL" >&2; exit 1; }
cp "$SHERPA/lib/libsherpa-onnx-c-api.so" "$BUNDLE/"
cp "$SHERPA/lib/libonnxruntime.so" "$BUNDLE/"
"$TC/bin/aarch64-buildroot-linux-gnu-strip" \
    "$BUNDLE/libsherpa-onnx-c-api.so" "$BUNDLE/libonnxruntime.so" || true
cp "$MODEL/encoder-epoch-13-avg-2-chunk-16-left-64.int8.onnx" "$BUNDLE/model/encoder.int8.onnx"
cp "$MODEL/decoder-epoch-13-avg-2-chunk-16-left-64.onnx"      "$BUNDLE/model/decoder.onnx"
cp "$MODEL/joiner-epoch-13-avg-2-chunk-16-left-64.int8.onnx"  "$BUNDLE/model/joiner.int8.onnx"
cp "$MODEL/tokens.txt" "$BUNDLE/model/tokens.txt"

# --- service script + beep (880 Hz, 0.18 s, -18 dBFS, 48k stereo) ---
cp xiaoya-frontend-service "$OVERLAY/usr/local/bin/xiaoya-frontend-service"
chmod +x "$OVERLAY/usr/local/bin/xiaoya-frontend-service"
python3 - "$OVERLAY/usr/local/share/wake-beep.wav" <<'PYEOF'
import math, struct, sys, wave
rate, dur, freq, amp = 48000, 0.18, 880.0, 0.126  # -18 dBFS, 48k stereo: playback rate must match the 48k AEC loopback or open fails EINVAL
def sample(i):
    env = min(1.0, i / 480, (rate * dur - i) / 2400)
    return int(32767 * amp * math.sin(2 * math.pi * freq * i / rate) * env)
frames = b"".join(struct.pack("<hh", sample(i), sample(i))
                  for i in range(int(rate * dur)))
w = wave.open(sys.argv[1], "wb")
w.setnchannels(2); w.setsampwidth(2); w.setframerate(rate)
w.writeframes(frames); w.close()
PYEOF

# --- deploy to live NFS rootfs ---
if [ -d "$HOME/xiaoya-rootfs/usr/local/bin" ]; then
    mkdir -p "$HOME/xiaoya-rootfs/usr/local/lib/wake/model" \
             "$HOME/xiaoya-rootfs/usr/local/share"
    cp "$OVERLAY/usr/local/bin/xiaoya-frontend" "$OVERLAY/usr/local/bin/xiaoya-frontend-service" \
       "$HOME/xiaoya-rootfs/usr/local/bin/"
    cp -a "$BUNDLE/." "$HOME/xiaoya-rootfs/usr/local/lib/wake/"
    cp "$OVERLAY/usr/local/share/wake-beep.wav" "$HOME/xiaoya-rootfs/usr/local/share/"
    chmod +x "$HOME/xiaoya-rootfs/usr/local/bin/xiaoya-frontend" \
             "$HOME/xiaoya-rootfs/usr/local/bin/xiaoya-frontend-service"
    echo "deployed to live rootfs ~/xiaoya-rootfs (usr/local/{bin,lib/wake,share})"
fi
du -sh "$BUNDLE"
ls -l "$OVERLAY/usr/local/bin/xiaoya-frontend"
sha256sum "$OVERLAY/usr/local/bin/xiaoya-frontend"
