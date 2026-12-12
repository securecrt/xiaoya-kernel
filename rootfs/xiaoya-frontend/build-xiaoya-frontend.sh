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
SYSROOT="$TC/aarch64-buildroot-linux-gnu/sysroot"
EVAL="${WAKE_EVAL_DIR:-/tmp/wake-eval}"
SHERPA="$EVAL/sherpa-onnx-v2.0.4-linux-aarch64-shared-cpu"
MODEL="$EVAL/sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20"
OVERLAY="$KERNEL/rootfs/overlay"
BUNDLE="$OVERLAY/usr/local/lib/wake"


mkdir -p "$BUNDLE/model" "$OVERLAY/usr/local/bin" "$OVERLAY/usr/local/share"

# --- binary: interp + rpath into the bundle ---
# SpeexDSP AEC statically linked from ../aec (docs/AEC-EVAL.md);
# rebuild with ../aec/build-aec.sh if the lib is missing.
AEC="$KERNEL/rootfs/aec"
[ -f "$AEC/libspeexdsp.a" ] || { echo "missing $AEC/libspeexdsp.a" >&2; exit 1; }
"$CC" -O3 -mcpu=cortex-a53 -Wall -Wextra -I"$AEC/include" -o "$OVERLAY/usr/local/bin/xiaoya-frontend" xiaoya-frontend.c frontend.c frontend_config.c fe_common.c capture.c aec_mc.c beam_freq.c selector.c vad.c gain.c wake.c ipc.c mww_model.c mww_frontend.c \
    -Wl,--dynamic-linker,/usr/local/lib/wake/ld-linux-aarch64.so.1 \
    -Wl,-rpath,/usr/local/lib/wake -Wl,--gc-sections \
    -L"$EVAL/tflite-kit/lib" -ltensorflowlite_c "$AEC/libspeexdsp.a" -lm -ldl
"$TC/bin/aarch64-buildroot-linux-gnu-strip" "$OVERLAY/usr/local/bin/xiaoya-frontend" || true
chmod +x "$OVERLAY/usr/local/bin/xiaoya-frontend"

# --- glibc/libstdc++ closure from the toolchain sysroot ---
for l in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libdl.so.2 \
         libpthread.so.0 librt.so.1 libgcc_s.so.1; do
    cp -L "$SYSROOT/lib/$l" "$BUNDLE/$l"
done
cp -L "$SYSROOT/usr/lib/libstdc++.so.6" "$BUNDLE/libstdc++.so.6"

cp "$EVAL/tflite-kit/lib/libtensorflowlite_c.so" "$BUNDLE/"
cp "$KERNEL/mww-train/trained_models/xiaoya_beam3/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite" "$BUNDLE/model/xiaoya_xiaoya.tflite"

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
