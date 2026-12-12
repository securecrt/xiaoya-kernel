#!/bin/sh
# Build mic-vad (static aarch64) into overlay + live NFS rootfs.
# Static: no libasound / vendor glibc dependency (direct ALSA
# PCM ioctl). Run on the desktop build host.
set -eu
cd "$(dirname "$0")"
KERNEL="$HOME/workspace/xiaoya-kernel"
CC="$KERNEL/toolchain/current/bin/aarch64-buildroot-linux-gnu-gcc"
OUT="$KERNEL/rootfs/overlay/usr/local/bin/mic-vad"
"$CC" -O2 -Wall -Wextra -static -o "$OUT" mic-vad.c -lm
aarch64-strip() { "$KERNEL/toolchain/current/bin/aarch64-buildroot-linux-gnu-strip" "$@"; }
aarch64-strip "$OUT" 2>/dev/null || true
chmod +x "$OUT"
if [ -d "$HOME/xiaoya-rootfs/usr/local/bin" ]; then
    cp "$OUT" "$HOME/xiaoya-rootfs/usr/local/bin/mic-vad"
    cp "$KERNEL/rootfs/overlay/usr/local/bin/mic-vad-service" \
       "$HOME/xiaoya-rootfs/usr/local/bin/mic-vad-service"
    chmod +x "$HOME/xiaoya-rootfs/usr/local/bin/mic-vad" \
             "$HOME/xiaoya-rootfs/usr/local/bin/mic-vad-service"
    echo "deployed to live rootfs ~/xiaoya-rootfs/usr/local/bin/"
fi
ls -l "$OUT"
file "$OUT" 2>/dev/null || true
sha256sum "$OUT"
