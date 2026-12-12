#!/bin/sh
# build-rootfs.sh - build the 晓雅 Mini mainline NFS rootfs.
#
# Target: ~/xiaoya-rootfs (NFS export; speaker mounts it at
# /mnt/nfs today, switch_root's into it once initramfs
# /etc/nfs.conf sets NFS_ROOTFS=1). Reproducible: managed dirs
# are rebuilt from scratch; unrelated files in the export
# (hello.txt, boot-mainline.img) are preserved.
#
# Contents: static busybox 1.37.0 (all enabled applets), static
# dropbear (pubkey-only), vendor glibc-2.23 userland for
# wpa_supplicant/alsa-utils/tinyalsa/kmod (same proven closure
# as initramfs/build-initramfs.sh), AP6212 firmware, kernel
# modules, overlay/ (/sbin/init + helpers led/volume/status/
# mic-test/wifi-auto/ssh-auto).
# No iw: vendor rootfs has none; wpa_cli covers scan/status.
# ip/udhcpc come from busybox.
#
# Wi-Fi credentials injected from ~/workspace/xiaoya-kernel/
# wifi-creds.conf -> etc/wpa_supplicant.conf (600), never printed.
# SSH pubkey injected from ~/.ssh/id_ed25519.pub.
set -eu
cd "$(dirname "$0")"
KERNEL="$HOME/workspace/xiaoya-kernel"
VENDOR_ROOTFS="${VENDOR_ROOTFS:-$HOME/workspace/xiaoya-re/rootfs}"
ROOTFS="${ROOTFS:-$HOME/xiaoya-rootfs}"
R="$VENDOR_ROOTFS"
[ -x "$R/bin/busybox" ] || { echo "vendor rootfs not found at $R" >&2; exit 1; }
mkdir -p "$ROOTFS"

# --- clean managed dirs only (preserve hello.txt etc.) ---
for d in bin sbin usr lib lib64 etc proc sys dev tmp run var root mnt; do
    rm -rf "$ROOTFS/$d"
done
rm -f "$ROOTFS/init"
for d in bin sbin usr/bin usr/sbin usr/local/bin usr/local/share lib \
         usr/lib etc proc sys dev tmp run root mnt/nfs var \
         lib/firmware/brcm usr/share/alsa usr/share/udhcpc \
         root/.ssh etc/dropbear; do
    mkdir -p "$ROOTFS/$d"
done
ln -sf ../run "$ROOTFS/var/run"
chmod 700 "$ROOTFS/root" "$ROOTFS/root/.ssh"
chmod 1777 "$ROOTFS/tmp"

# --- busybox static + ALL enabled applet symlinks ---
# Applet set parsed from generated include/applets.h x busybox.config
# (cannot run aarch64 busybox --list on the x86 build host).
BB="$KERNEL/busybox-build/busybox-1.37.0/busybox"
[ -x "$BB" ] || { echo "static busybox missing: $BB" >&2; exit 1; }
cp "$BB" "$ROOTFS/bin/busybox"; chmod 755 "$ROOTFS/bin/busybox"
python3 - "$KERNEL/busybox-build" "$ROOTFS" <<'PYEOF'
import os, re, sys
bbdir, rootfs = sys.argv[1], sys.argv[2]
cfg = set()
for line in open(os.path.join(bbdir, "busybox.config")):
    m = re.match(r"CONFIG_([A-Z0-9_]+)=y", line)
    if m: cfg.add(m.group(1))
# IF_<CFG>(APPLET(name, BB_DIR_XXX, ...)) / APPLET_ODDNAME(name, ...)
pat = re.compile(r"IF_([A-Z0-9_]+)\(\s*APPLET(?:_ODDNAME|_NOEXEC|_NOFORK)?\(\s*([^,\s]+)\s*,\s*(?:[^,]+,\s*)?BB_DIR_([A-Z_]+)")
dirs = {"BIN": "bin", "SBIN": "sbin", "USR_BIN": "usr/bin", "USR_SBIN": "usr/sbin", "ROOT": ""}
n = 0
for line in open(os.path.join(bbdir, "busybox-1.37.0/include/applets.h")):
    m = pat.search(line)
    if not m or m.group(1) not in cfg: continue
    name, d = m.group(2).strip(), dirs.get(m.group(3), "bin")
    if name in ("init", "busybox"): continue  # init=our script; busybox=real binary
    dest = os.path.join(rootfs, d, name)
    if os.path.lexists(dest): os.unlink(dest)
    rel = os.path.relpath(os.path.join(rootfs, "bin/busybox"), os.path.join(rootfs, d))
    os.symlink(rel, dest); n += 1
print(f"busybox applets linked: {n}")
PYEOF

# --- vendor tools: wifi + audio + kmod + debug ---
rm -f "$ROOTFS/bin/dmesg"
cp -a --no-preserve=ownership "$R/bin/dmesg" "$ROOTFS/bin/dmesg"
for t in wpa_supplicant wpa_cli; do
    rm -f "$ROOTFS/usr/sbin/$t"
    cp -a --no-preserve=ownership "$R/usr/sbin/$t" "$ROOTFS/usr/sbin/$t"
done
for t in arecord aplay amixer alsamixer tinymix tinypcminfo tinyplay tinycap kmod strace; do
    rm -f "$ROOTFS/usr/bin/$t"
    cp -a --no-preserve=ownership "$R/usr/bin/$t" "$ROOTFS/usr/bin/$t"
done
for a in modprobe insmod rmmod lsmod depmod modinfo; do
    ln -sf ../usr/bin/kmod "$ROOTFS/sbin/$a"
    ln -sf kmod "$ROOTFS/usr/bin/$a"
done
# MTD tools: inventory (mtdinfo/nanddump/ubinfo) + ONLY the two
# write tools self-flash needs (flash_erase/nandwrite, hard-coded
# to recovery mtd3 with readback verify). Without them the
# autonomous auto-cycle/fallback cannot run from the NFS rootfs.
# No ubi write tools.
for t in mtdinfo nanddump ubinfo flash_erase nandwrite; do
    rm -f "$ROOTFS/usr/sbin/$t"
    cp -a --no-preserve=ownership "$R/usr/sbin/$t" "$ROOTFS/usr/sbin/$t"
done

# --- glibc 2.23 + library closure (same as initramfs) ---
for l in ld-2.23.so libc-2.23.so libm-2.23.so libpthread-2.23.so \
         libdl-2.23.so librt-2.23.so libgcc_s.so.1 \
         libnss_dns-2.23.so libnss_files-2.23.so libresolv-2.23.so; do
    cp -a --no-preserve=ownership "$R/lib/$l" "$ROOTFS/lib/$l"
done
ln -sf ld-2.23.so          "$ROOTFS/lib/ld-linux-aarch64.so.1"
ln -sf libc-2.23.so        "$ROOTFS/lib/libc.so.6"
ln -sf libm-2.23.so        "$ROOTFS/lib/libm.so.6"
ln -sf libpthread-2.23.so  "$ROOTFS/lib/libpthread.so.0"
ln -sf libdl-2.23.so       "$ROOTFS/lib/libdl.so.2"
ln -sf librt-2.23.so       "$ROOTFS/lib/librt.so.1"
ln -sf libnss_dns-2.23.so  "$ROOTFS/lib/libnss_dns.so.2"
ln -sf libnss_files-2.23.so "$ROOTFS/lib/libnss_files.so.2"
ln -sf libresolv-2.23.so   "$ROOTFS/lib/libresolv.so.2"
ln -sf lib                 "$ROOTFS/lib64"
cp -a --no-preserve=ownership "$R/usr/lib/libasound.so.2.0.0"       "$ROOTFS/usr/lib/"
ln -sf libasound.so.2.0.0 "$ROOTFS/usr/lib/libasound.so.2"
cp -a --no-preserve=ownership "$R/usr/lib/libnl-3.so.200.22.0"      "$ROOTFS/usr/lib/"
cp -a --no-preserve=ownership "$R/usr/lib/libnl-genl-3.so.200.22.0" "$ROOTFS/usr/lib/"
ln -sf libnl-3.so.200.22.0      "$ROOTFS/usr/lib/libnl-3.so.200"
ln -sf libnl-genl-3.so.200.22.0 "$ROOTFS/usr/lib/libnl-genl-3.so.200"
cp -a --no-preserve=ownership "$R/usr/lib/libssl.so.1.0.0" "$R/usr/lib/libcrypto.so.1.0.0" "$ROOTFS/usr/lib/"
cp -a --no-preserve=ownership "$R/usr/lib/libz.so.1.2.11" "$R/usr/lib/liblzma.so.5.2.3"    "$ROOTFS/usr/lib/"
ln -sf libz.so.1.2.11    "$ROOTFS/usr/lib/libz.so.1"
ln -sf liblzma.so.5.2.3  "$ROOTFS/usr/lib/liblzma.so.5"
printf '/lib\n/usr/lib\n' > "$ROOTFS/etc/ld.so.conf"

# --- alsa config (full share tree; rootfs has room) ---
cp -a --no-preserve=ownership "$R/usr/share/alsa/." "$ROOTFS/usr/share/alsa/"
cat > "$ROOTFS/etc/asound.conf" <<'EOF'
# PCM indices on mainline: playback hw:0,0..2 (amp path hw:0,2
# after audio-route), capture hw:0,3 = PDM 4ch S32_LE (mic-test),
# hw:0,4 = playback loopback reference, hw:0,5 free.
pcm.!default { type hw card 0 }
ctl.!default { type hw card 0 }
EOF

# --- firmware: AP6212/BCM43438 only ---
for f in brcmfmac43430-sdio.bin brcmfmac43430-sdio.txt \
         brcmfmac43430-sdio.clm_blob BCM43430A1.hcd; do
    cp -a --no-preserve=ownership "$KERNEL/initramfs/firmware/brcm/$f" "$ROOTFS/lib/firmware/brcm/"
done

# --- kernel modules (if staged) ---
if [ -d "$KERNEL/modules-stage/lib/modules" ]; then
    mkdir -p "$ROOTFS/lib/modules"
    cp -a --no-preserve=ownership "$KERNEL/modules-stage/lib/modules/." "$ROOTFS/lib/modules/"
    echo "modules: copied $(find "$ROOTFS/lib/modules" -name '*.ko' | wc -l) .ko"
fi

# --- overlay: /sbin/init + helpers (this dir) ---
cp -a --no-preserve=ownership overlay/. "$ROOTFS/"
# Reuse proven initramfs helpers verbatim.
# reboot/poweroff: busybox reboot only signals PID 1, which is
# our shell-script init - it never reboots (seen on HW 2026-12-11,
# auto-cycle U-Boot wait timed out). Sysrq helpers actually reboot.
for h in audio-route amp-test wifi-scan chip-id mtd-info self-flash reboot poweroff; do
    cp -a --no-preserve=ownership "$KERNEL/initramfs/overlay/usr/local/bin/$h" "$ROOTFS/usr/local/bin/$h"
done
cp -a --no-preserve=ownership "$KERNEL/initramfs/overlay/usr/local/share/sine440.wav" "$ROOTFS/usr/local/share/"
chmod +x "$ROOTFS/sbin/init" "$ROOTFS"/usr/local/bin/*
ln -sf sbin/init "$ROOTFS/init"

# --- /etc basics ---
cat > "$ROOTFS/etc/passwd" <<'EOF'
root:x:0:0:root:/root:/bin/sh
EOF
cat > "$ROOTFS/etc/group" <<'EOF'
root:x:0:
EOF
printf 'hosts: files dns\n' > "$ROOTFS/etc/nsswitch.conf"
printf '127.0.0.1 localhost xiaoya\n' > "$ROOTFS/etc/hosts"
# Seed fallback DNS (gateway + public): the adopted initramfs
# lease does not carry resolv.conf into the rootfs, and empty
# DNS broke NTP-by-hostname. udhcpc script overwrites this on
# every bound/renew with the DHCP-provided servers.
printf 'nameserver 10.0.0.1\nnameserver 1.1.1.1\n' > "$ROOTFS/etc/resolv.conf"
printf 'xiaoya\n' > "$ROOTFS/etc/hostname"
cat > "$ROOTFS/etc/profile" <<'EOF'
export PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
export HOME=/root
export PS1='xiaoya# '
export TZ=PST8PDT,M3.2.0,M11.1.0
alias ll='ls -l'
EOF
# TI-RPC + protocols: busybox mount -t nfs needs these
# (verified on HW 2026-12-10, see initramfs overlay).
cp -a --no-preserve=ownership "$KERNEL/initramfs/overlay/etc/netconfig" "$ROOTFS/etc/netconfig"
cp -a --no-preserve=ownership "$KERNEL/initramfs/overlay/etc/protocols" "$ROOTFS/etc/protocols"
cp -a --no-preserve=ownership "$KERNEL/initramfs/overlay/etc/nfs.conf" "$ROOTFS/etc/nfs.conf"
cp -a --no-preserve=ownership "$KERNEL/initramfs/overlay/etc/nfs.conf.example" "$ROOTFS/etc/nfs.conf.example"

# --- Wi-Fi credentials (never printed) ---
WIFI_CREDS="${WIFI_CREDS:-$KERNEL/wifi-creds.conf}"
if [ -f "$WIFI_CREDS" ]; then
    cp "$WIFI_CREDS" "$ROOTFS/etc/wpa_supplicant.conf"
    chmod 600 "$ROOTFS/etc/wpa_supplicant.conf"
    echo "wifi: injected credentials (contents not shown)"
else
    echo "wifi: WARNING no $WIFI_CREDS - template, auto-connect disabled"
    cat > "$ROOTFS/etc/wpa_supplicant.conf" <<'EOF'
ctrl_interface=/run/wpa_supplicant
network={
    ssid="CHANGE_ME"
    psk="CHANGE_ME"
}
EOF
    chmod 600 "$ROOTFS/etc/wpa_supplicant.conf"
fi

# --- udhcpc script: overlay/usr/share/udhcpc/default.script ---
# (copied with the overlay above; it must NEVER flush the
# interface address - NFS root rides on wlan0. The old
# inline heredoc flushed on deconfig and is gone.)
chmod +x "$ROOTFS/usr/share/udhcpc/default.script"

# --- dropbear SSH (static, pubkey-only) ---
DB="$KERNEL/dropbear-build/dropbear-2024.86"
[ -x "$DB/dropbear" ] || { echo "dropbear missing: $DB" >&2; exit 1; }
cp "$DB/dropbear" "$DB/dropbearkey" "$ROOTFS/usr/sbin/"
chmod 755 "$ROOTFS/usr/sbin/dropbear" "$ROOTFS/usr/sbin/dropbearkey"
if [ -f "$HOME/.ssh/id_ed25519.pub" ]; then
    cp "$HOME/.ssh/id_ed25519.pub" "$ROOTFS/root/.ssh/authorized_keys"
    chmod 600 "$ROOTFS/root/.ssh/authorized_keys"
    echo "ssh: dropbear + desktop pubkey injected"
else
    echo "ssh: WARNING no desktop pubkey - ssh login impossible" >&2
fi

chmod 755 "$ROOTFS" "$ROOTFS"/bin "$ROOTFS"/sbin "$ROOTFS"/usr "$ROOTFS"/etc "$ROOTFS"/lib
echo "built rootfs at $ROOTFS"
echo "size: $(du -sh "$ROOTFS" | cut -f1)  files: $(find "$ROOTFS" | wc -l)"
ls -la "$ROOTFS"
