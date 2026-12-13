#!/usr/bin/env bash
# pack-rootfs-ubifs.sh — reproducibly pack the speaker's live underlying
# ubi0:rootfs into a clean, verified UBIFS image matching ubi0_0 geometry:
#   -m 2048  (min I/O unit size)
#   -e 126976 (LEB size, 124 KiB)
#   -c 579   (max LEB count = 579 LEBs = 73,519,104 bytes)
#
# Uses a temporary bind mount (`mount --bind / /tmp/root-bind`) on the
# speaker so only the underlying ubi0:rootfs filesystem is captured (zero
# /proc, /sys, /dev, /tmp, /run, /data, or bind-mounted /etc/{xiaoya,dropbear,
# wpa_supplicant.conf}), and runs mkfs.ubifs inside Docker debian:bookworm-slim
# as root so every uid/gid/permission/symlink is preserved faithfully.
#
# Usage:
#   ./rootfs/pack-rootfs-ubifs.sh [speaker_ssh_host] [output_ubifs_path]
set -euo pipefail

SPEAKER="${1:-xiaoya}"
OUT="${2:-/tmp/rootfs-xiaoya-$(date +%Y%m%d-%H%M%S).ubifs}"
OUT_DIR="$(cd "$(dirname "$OUT")" && pwd)"
OUT_BASE="$(basename "$OUT")"

MAX_BYTES=73519104   # 579 LEBs * 126976 bytes/LEB

TMP_TAR="$(mktemp /tmp/xiaoya-rootfs-snap.XXXXXX.tar)"
trap 'rm -f "$TMP_TAR"' EXIT

echo "[1/3] Snapshotting underlying ubi0:rootfs from $SPEAKER via bind mount..."
ssh "$SPEAKER" '
  export PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
  mkdir -p /tmp/root-bind
  trap "umount /tmp/root-bind 2>/dev/null || true; rmdir /tmp/root-bind 2>/dev/null || true" EXIT
  mount --bind / /tmp/root-bind
  tar -C /tmp/root-bind -cf - .
' > "$TMP_TAR"

ls -lh "$TMP_TAR"

echo "[2/3] Extracting, verifying, and running mkfs.ubifs inside Docker..."
docker run --rm \
  -v "$TMP_TAR:/work/rootfs.tar:ro" \
  -v "$OUT_DIR:/out" \
  debian:bookworm-slim \
  bash -euo pipefail -c "
    apt-get update -qq
    apt-get install -y -qq mtd-utils >/dev/null
    mkdir -p /stage
    tar -C /stage -xf /work/rootfs.tar

    # Prune known stray pre-cleanup backups if present.
    rm -f /stage/sbin/init.pre-cleanup /stage/usr/local/bin/*.bak /stage/usr/local/bin/*.new

    # Mandatory sanity checks before packing.
    for req in sbin/init usr/local/bin/xiaoya-ai usr/local/bin/xiaoya-frontend usr/local/bin/bluez-service usr/local/bin/faad etc/shadow; do
      if [ ! -e \"/stage/\$req\" ]; then
        echo \"ERROR: missing required file /\$req in rootfs snapshot\" >&2
        exit 1
      fi
    done

    # Ensure virtual/data mountpoint directories exist and are empty.
    for d in proc sys dev tmp run data mnt; do
      mkdir -p \"/stage/\$d\"
    done

    mkfs.ubifs -r /stage -m 2048 -e 126976 -c 579 -x zlib -F -o \"/out/$OUT_BASE\"
    chmod 644 \"/out/$OUT_BASE\"
  "

echo "[3/3] Verifying output image size and sha256..."
SIZE="$(stat -c %s "$OUT")"
if [ "$SIZE" -gt "$MAX_BYTES" ]; then
  echo "ERROR: $OUT is $SIZE bytes > ubi0_0 limit $MAX_BYTES bytes" >&2
  exit 1
fi
SHA="$(sha256sum "$OUT" | awk '{print $1}')"
echo "$SHA  $OUT_BASE" > "${OUT}.sha256"
echo "PACK OK: $OUT ($SIZE bytes / max $MAX_BYTES bytes, sha256=$SHA)"
