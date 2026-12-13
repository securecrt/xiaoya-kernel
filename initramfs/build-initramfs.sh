#!/bin/sh
# Build the Milestone-1 initramfs for 晓雅 Mini mainline RAM-boot.
#
# Userspace strategy: reuse the vendor rootfs's own aarch64 binaries
# (busybox + glibc 2.23 + mtd-utils/wpa_supplicant/alsa-utils/tinyalsa).
# Rationale: busybox.net publishes no aarch64 static build (armv8l is
# 32-bit), and vendor binaries are proven on this exact SoC. glibc 2.23
# on a 7.x kernel is fine (UAPI backward compat, KERNEL.md §3g).
#
# NAND-write tools: ONLY flash_erase + nandwrite for the self-flash
# helper (recovery mtd3, sole writable partition). No ubiformat/
# ubimkvol/ubiupdatevol/mtd_debug. Read tools: ubiattach, ubinfo,
# ubidetach, mtdinfo, nanddump.
#
# Env:
#   VENDOR_ROOTFS  default ~/workspace/xiaoya-re/rootfs
#   MODULES_DIR    optional: dir containing lib/modules/<ver>/... to
#                  inject (needed if brcmfmac=cfg80211=m; see
#                  config-fragment.txt). modules.dep must be present
#                  (run depmod on the build host against that tree).
#   OUT            default ./initramfs.cpio.xz next to this script
set -eu
cd "$(dirname "$0")"
VENDOR_ROOTFS="${VENDOR_ROOTFS:-$HOME/workspace/xiaoya-re/rootfs}"
OUT="${OUT:-$PWD/initramfs.cpio.xz}"
SLIM_UBI="${SLIM_UBI:-0}"
STAGE="$PWD/.stage"
R="$VENDOR_ROOTFS"
[ -x "$R/bin/busybox" ] || { echo "vendor rootfs not found at $R" >&2; exit 1; }

rm -rf "$STAGE"
for d in bin sbin usr/bin usr/sbin usr/local/bin lib usr/lib etc proc sys dev tmp run mnt root lib/firmware/brcm usr/share/alsa; do
    mkdir -p "$STAGE/$d"
done

# --- busybox + applet symlinks (applet set = vendor rootfs's own links) ---
# Prefer static busybox 1.37.0 (busybox-build/busybox.config), vendor fallback.
BB="$HOME/workspace/xiaoya-kernel/busybox-build/busybox-1.37.0/busybox"
if [ -x "$BB" ]; then cp "$BB" "$STAGE/bin/busybox"; chmod 755 "$STAGE/bin/busybox"; echo "busybox: static 1.37.0"; else cp -a --no-preserve=ownership "$R/bin/busybox" "$STAGE/bin/busybox"; echo "busybox: WARNING vendor fallback"; fi
APPLETS="ash sh cat ls cp mv rm mkdir rmdir ln chmod chown chgrp touch sync \
mount umount mountpoint pivot_root switch_root mdev devmem ps top kill \
killall pidof sleep usleep date uptime free df du grep egrep fgrep sed \
awk head tail cut sort uniq wc tr tee find xargs basename dirname readlink \
realpath echo printf test true false yes env printenv id whoami hostname \
uname clear less more vi hexdump od dd cpio tar gzip gunzip zcat md5sum \
sha1sum sha256sum strings stty tty setsid start-stop-daemon sysctl watchdog \
ip ipaddr iplink iproute ifconfig route netstat ping nslookup udhcpc \
tftp wget telnet traceroute arp vconfig losetup hdparm hwclock \
timeout which base64 nc i2cget i2cset i2cdetect i2cdump i2ctransfer \
sha512sum stat diff cmp comm expand unexpand fold nl tac rev seq \
shuf nproc \
"
# NOTE: no dmesg/module applets here - vendor dmesg is util-linux and
# module tools are kmod (both copied below). Copying a real binary over
# a busybox symlink would follow it and clobber busybox itself.
for a in $APPLETS; do ln -sf busybox "$STAGE/bin/$a"; done
ln -sf ../bin/busybox "$STAGE/sbin/init"  # fallback only; /init is real init

# --- vendor tools ---
if [ "$SLIM_UBI" = "1" ]; then
    echo "initramfs mode: SLIM_UBI (production boot: busybox + ubiattach + kmod + fw + modules)"
    cp -a --no-preserve=ownership "$R/usr/sbin/ubiattach" "$STAGE/usr/sbin/ubiattach"
    cp -a --no-preserve=ownership "$R/usr/bin/kmod"       "$STAGE/usr/bin/kmod"
    for a in modprobe insmod rmmod lsmod depmod modinfo; do
        ln -sf ../usr/bin/kmod "$STAGE/sbin/$a"
        ln -sf kmod "$STAGE/usr/bin/$a"
    done

    # Minimal glibc + kmod/ubiattach closure (verified via readelf -d NEEDED)
    for l in ld-2.23.so libc-2.23.so libpthread-2.23.so; do
        cp -a --no-preserve=ownership "$R/lib/$l" "$STAGE/lib/$l"
    done
    ln -sf ld-2.23.so         "$STAGE/lib/ld-linux-aarch64.so.1"
    ln -sf libc-2.23.so       "$STAGE/lib/libc.so.6"
    ln -sf libpthread-2.23.so "$STAGE/lib/libpthread.so.0"
    ln -sf lib                "$STAGE/lib64"
    cp -a --no-preserve=ownership "$R/usr/lib/libz.so.1.2.11" "$R/usr/lib/liblzma.so.5.2.3" "$STAGE/usr/lib/"
    ln -sf libz.so.1.2.11    "$STAGE/usr/lib/libz.so.1"
    ln -sf liblzma.so.5.2.3  "$STAGE/usr/lib/liblzma.so.5"
    printf '/lib\n/usr/lib\n' > "$STAGE/etc/ld.so.conf"
else
    # Full M1 dev/rescue set (MTD + wifi + audio + debug)
    cp -a --no-preserve=ownership "$R/bin/dmesg"            "$STAGE/bin/dmesg"
    for t in ubiattach ubidetach ubinfo mtdinfo nanddump flash_erase nandwrite \
             wpa_supplicant wpa_cli; do
        cp -a --no-preserve=ownership "$R/usr/sbin/$t" "$STAGE/usr/sbin/$t"
    done
    for t in arecord aplay amixer tinymix tinypcminfo tinyplay tinycap kmod strace; do
        cp -a --no-preserve=ownership "$R/usr/bin/$t" "$STAGE/usr/bin/$t"
    done
    for a in modprobe insmod rmmod lsmod depmod modinfo; do
        ln -sf ../usr/bin/kmod "$STAGE/sbin/$a"
        ln -sf kmod "$STAGE/usr/bin/$a"
    done
    # Deliberately NOT included: ubiformat, ubimkvol, ubiupdatevol,
    # mtd_debug, wl (dhd-ioctl only, useless with brcmfmac),
    # hostapd (AP mode is post-M1).

    # --- glibc 2.23 + library closure (verified via readelf NEEDED) ---
    # /lib: loader, libc, libm, libpthread, libdl, librt, libgcc_s, NSS
    for l in ld-2.23.so libc-2.23.so libm-2.23.so libpthread-2.23.so \
             libdl-2.23.so librt-2.23.so libgcc_s.so.1 \
             libnss_dns-2.23.so libnss_files-2.23.so libresolv-2.23.so; do
        cp -a --no-preserve=ownership "$R/lib/$l" "$STAGE/lib/$l"
    done
    ln -sf ld-2.23.so          "$STAGE/lib/ld-linux-aarch64.so.1"
    ln -sf libc-2.23.so        "$STAGE/lib/libc.so.6"
    ln -sf libm-2.23.so        "$STAGE/lib/libm.so.6"
    ln -sf libpthread-2.23.so  "$STAGE/lib/libpthread.so.0"
    ln -sf libdl-2.23.so       "$STAGE/lib/libdl.so.2"
    ln -sf librt-2.23.so       "$STAGE/lib/librt.so.1"
    ln -sf libnss_dns-2.23.so  "$STAGE/lib/libnss_dns.so.2"
    ln -sf libnss_files-2.23.so "$STAGE/lib/libnss_files.so.2"
    ln -sf libresolv-2.23.so    "$STAGE/lib/libresolv.so.2"
    ln -sf lib                  "$STAGE/lib64"
    # /usr/lib: alsa, nl, ssl/crypto (wpa_supplicant), z/lzma (kmod)
    cp -a --no-preserve=ownership "$R/usr/lib/libasound.so.2.0.0"       "$STAGE/usr/lib/"
    ln -sf libasound.so.2.0.0 "$STAGE/usr/lib/libasound.so.2"
    cp -a --no-preserve=ownership "$R/usr/lib/libnl-3.so.200.22.0"      "$STAGE/usr/lib/"
    cp -a --no-preserve=ownership "$R/usr/lib/libnl-genl-3.so.200.22.0" "$STAGE/usr/lib/"
    ln -sf libnl-3.so.200.22.0      "$STAGE/usr/lib/libnl-3.so.200"
    ln -sf libnl-genl-3.so.200.22.0 "$STAGE/usr/lib/libnl-genl-3.so.200"
    cp -a --no-preserve=ownership "$R/usr/lib/libssl.so.1.0.0" "$R/usr/lib/libcrypto.so.1.0.0" "$STAGE/usr/lib/"
    cp -a --no-preserve=ownership "$R/usr/lib/libz.so.1.2.11" "$R/usr/lib/liblzma.so.5.2.3"    "$STAGE/usr/lib/"
    ln -sf libz.so.1.2.11    "$STAGE/usr/lib/libz.so.1"
    ln -sf liblzma.so.5.2.3  "$STAGE/usr/lib/liblzma.so.5"
    # ld.so.conf so the loader finds /usr/lib without ld.so.cache
    printf '/lib\n/usr/lib\n' > "$STAGE/etc/ld.so.conf"

    # --- alsa config (minimal: alsa.conf only; use hw:X,Y explicitly) ---
    cp -a --no-preserve=ownership "$R/usr/share/alsa/alsa.conf" "$STAGE/usr/share/alsa/alsa.conf"
fi

# --- firmware: AP6212/BCM43438 only (SDIO 0xa9a6 confirmed on
# stock 2026-12-10; AP6255/43455 set dropped to shrink image) ---
# HARD GUARD: brcmfmac firmware must be the proven Cypress
# build; the vendor dhd firmware does not work under brcmfmac
# and silently poisoned packages on 2026-12-12.
for spec in \
  "brcmfmac43430-sdio.bin 93f3c40c94340c29a40714cb04e3e89974870fcae42a844b8a4544750159f40d" \
  "brcmfmac43430-sdio.txt 8ddfc45542eabd926336c77ea09262cc91eb53c34a386e057d3dfbc4e9015436" \
  "brcmfmac43430-sdio.clm_blob 3376b9c9b32d16bf762e21c7fafb665365070ae240d092498d0d1987c22022aa"
do
    set -- $spec
    got=$(sha256sum "firmware/brcm/$1" | awk '{print $1}')
    [ "$got" = "$2" ] || {
        echo "build-initramfs: REFUSING: firmware/brcm/$1" >&2
        echo "sha256=$got, expected proven $2" >&2; exit 1; }
done
echo "firmware ok: Cypress brcmfmac set"
for f in brcmfmac43430-sdio.bin brcmfmac43430-sdio.txt \
         brcmfmac43430-sdio.clm_blob BCM43430A1.hcd; do
    cp -a --no-preserve=ownership "firmware/brcm/$f" "$STAGE/lib/firmware/brcm/"
done
# cfg80211 regulatory database (signed; kernel regdb keys).
# Without it Wi-Fi falls back to the restrictive world domain.
cp -a --no-preserve=ownership firmware/regulatory.db \
    firmware/regulatory.db.p7s "$STAGE/lib/firmware/"

# --- overlay: /init, helpers, /etc ---
if [ "$SLIM_UBI" = "1" ]; then
    cp -a --no-preserve=ownership overlay/init "$STAGE/init"
    chmod +x "$STAGE/init"
else
    cp -a --no-preserve=ownership overlay/. "$STAGE/"
    chmod +x "$STAGE/init" "$STAGE"/usr/local/bin/*
fi
cat > "$STAGE/etc/passwd" <<'EOF'
root:x:0:0:root:/root:/bin/sh
EOF
cat > "$STAGE/etc/group" <<'EOF'
root:x:0:
EOF
printf 'hosts: files dns\n' > "$STAGE/etc/nsswitch.conf"
printf '127.0.0.1 localhost\n' > "$STAGE/etc/hosts"
: > "$STAGE/etc/resolv.conf"
if [ "$SLIM_UBI" != "1" ]; then
cat > "$STAGE/etc/asound.conf" <<'EOF'
# M1: PCM indices on mainline are NOT the vendor hw:0,2/hw:0,3.
# Check /proc/asound/pcm, then use aplay/arecord -D hw:<card>,<dev>,
# or tinypcminfo/tinyplay/tinycap (tinyalsa, no config needed).
pcm.!default { type hw card 0 }
ctl.!default { type hw card 0 }
EOF
# Wi-Fi credentials: injected at package time from a local file
# OUTSIDE the repo (default ~/workspace/xiaoya-kernel/wifi-creds.conf,
# gitignored; override with WIFI_CREDS=/path). Format: a complete
# wpa_supplicant.conf, copied verbatim to /etc/wpa_supplicant.conf.
# It should contain ctrl_interface=/tmp/wpa_ctrl and a network={}
# block. Contents are never printed by this script.
WIFI_CREDS="${WIFI_CREDS:-$HOME/workspace/xiaoya-kernel/wifi-creds.conf}"
if [ -f "$WIFI_CREDS" ]; then
    cp "$WIFI_CREDS" "$STAGE/etc/wpa_supplicant.conf"
    chmod 600 "$STAGE/etc/wpa_supplicant.conf"
    echo "wifi: injected credentials from $WIFI_CREDS (contents not shown)"
else
    echo "wifi: no $WIFI_CREDS - template config, auto-connect disabled"
    cat > "$STAGE/etc/wpa_supplicant.conf" <<'EOF'
# Template only - no wifi-creds.conf at package time.
ctrl_interface=/tmp/wpa_ctrl
network={
    ssid="CHANGE_ME"
    psk="CHANGE_ME"
}
EOF
fi
# udhcpc default script: reuse the rootfs no-flush script
# (single source of truth; never flushes the address, so a
# udhcpc re-run after the NFS mount cannot sever the rootfs).
mkdir -p "$STAGE/usr/share/udhcpc"
cp -a --no-preserve=ownership "$HOME/workspace/xiaoya-kernel/rootfs/overlay/usr/share/udhcpc/default.script" "$STAGE/usr/share/udhcpc/default.script"
chmod +x "$STAGE/usr/share/udhcpc/default.script"

# --- dropbear SSH (static aarch64, pubkey-only; built in
# dropbear-build/, password auth compiled out) ---
DB="$HOME/workspace/xiaoya-kernel/dropbear-build/dropbear-2024.86"
if [ -x "$DB/dropbear" ]; then
    cp "$DB/dropbear" "$DB/dropbearkey" "$STAGE/usr/sbin/"
    mkdir -p "$STAGE/root/.ssh"
    chmod 700 "$STAGE/root/.ssh"
    if [ -f "$HOME/.ssh/id_ed25519.pub" ]; then
        cp "$HOME/.ssh/id_ed25519.pub" "$STAGE/root/.ssh/authorized_keys"
        chmod 600 "$STAGE/root/.ssh/authorized_keys"
        echo "ssh: dropbear + desktop pubkey injected"
    else
        echo "ssh: WARNING no desktop pubkey - ssh login impossible"
    fi
else
    echo "ssh: WARNING dropbear binary missing - no SSH service"
fi
fi

# --- optional kernel modules ---
if [ -n "${MODULES_DIR:-}" ]; then
    echo "injecting modules from $MODULES_DIR"
    mkdir -p "$STAGE/lib/modules"
    cp -a --no-preserve=ownership "$MODULES_DIR"/. "$STAGE/lib/modules/"
fi

# --- pack: newc cpio, root-owned ---
# SLIM_UBI=1 uses gzip -6 (~9x faster kernel unpack than xz -9 while
# staying well under the 10MiB boot partition); full dev mode uses xz -9.
if [ "$SLIM_UBI" = "1" ]; then
    COMPRESS_CMD="gzip -6"
else
    COMPRESS_CMD="xz -9 --check=crc32"
fi
if command -v cpio >/dev/null 2>&1; then
    ( cd "$STAGE" && find . -print0 | cpio --null -o -H newc --owner 0:0 --quiet ) \
        | $COMPRESS_CMD > "$OUT"
else
    python3 - "$STAGE" <<'PYEOF' | $COMPRESS_CMD > "$OUT"
import os, stat, sys
root = sys.argv[1]
out = sys.stdout.buffer
ino = 1
def entry(name, mode, data=b"", nlink=1):
    global ino
    nb = name.encode() + b"\0"
    hdr = b"070701" + b"".join(b"%08x" % v for v in
        (ino, mode, 0, 0, nlink, 0, len(data), 0, 0, 0, 0, len(nb), 0))
    ino += 1
    out.write(hdr + nb)
    out.write(b"\0" * ((4 - (len(hdr) + len(nb)) % 4) % 4))
    out.write(data)
    out.write(b"\0" * ((4 - len(data) % 4) % 4))
for dirpath, dirnames, filenames in os.walk(root):
    dirnames.sort(); filenames.sort()
    for n in dirnames + filenames:
        p = os.path.join(dirpath, n)
        rel = os.path.relpath(p, root)
        st = os.lstat(p)
        if stat.S_ISLNK(st.st_mode):
            entry(rel, st.st_mode, os.readlink(p).encode())
        elif stat.S_ISDIR(st.st_mode):
            entry(rel, st.st_mode, b"", 2)
        elif stat.S_ISREG(st.st_mode):
            with open(p, "rb") as f:
                entry(rel, st.st_mode, f.read())
        # device nodes/fifos: none needed (devtmpfs populates /dev)
entry("TRAILER!!!", 0)
PYEOF
fi
echo "built $OUT"
ls -l "$OUT"
echo "uncompressed stage size: $(du -sh "$STAGE" | cut -f1)"
echo "file count: $(find "$STAGE" | wc -l)"
