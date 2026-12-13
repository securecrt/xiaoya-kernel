#!/bin/sh
# Build the Xiaoya rescue image for the recovery partition (mtd3).
#
# Rescue = proven mainline kernel + DTB + minimal ramdisk:
# Wi-Fi auto-connect + DHCP + dropbear SSH, serial shell, full
# mtd-utils/UBI toolset. No Xiaoya applications, no NFS rootfs,
# no UBI switch_root, no audio/Bluetooth. Init never writes NAND;
# flashing is a manual operator action.
#
# Inputs (all proven on hardware, reused verbatim):
#   out/kernel.lzma            kernel, same hash as the images
#                              that ran the speaker on 2026-12-12
#   rescue/meson-axg-s420-rescue.dts
#                              rescue DTB: main DTS plus boot+misc
#                              writable (operator decision
#                              2026-12-12); bootloader/tpl stay
#                              read-only. Main-system DTB unchanged.
#   modules-stage/             modules matching that kernel
#   initramfs/firmware/brcm/   Cypress brcmfmac firmware
#   vendor rootfs binaries     busybox/mtd-utils/wpa/glibc
#
# HARD GUARD: the brcmfmac firmware must hash to the proven
# Cypress build. The vendor dhd firmware (ec725135...) does not
# work under brcmfmac; on 2026-12-12 it was left in the staging
# dir by a coexistence experiment and silently poisoned every
# later package, including a recovery flash that booted with no
# Wi-Fi. This script refuses to build with anything else.
set -eu
XK="$HOME/workspace/xiaoya-kernel"
cd "$XK"
R="${VENDOR_ROOTFS:-$HOME/workspace/xiaoya-re/rootfs}"
STAGE="$XK/rescue/.stage"
OUT_RAMDISK="$XK/out/initramfs-rescue.cpio.gz"
OUT_IMG="$XK/out/boot-recovery-rescue.img"
RECOVERY_SIZE=16777216

FW_BIN="$XK/initramfs/firmware/brcm/brcmfmac43430-sdio.bin"
FW_TXT="$XK/initramfs/firmware/brcm/brcmfmac43430-sdio.txt"
FW_CLM="$XK/initramfs/firmware/brcm/brcmfmac43430-sdio.clm_blob"
check_hash() {
    got=$(sha256sum "$1" | awk '{print $1}')
    if [ "$got" != "$2" ]; then
        echo "build-rescue: REFUSING: $1 sha256=$got" >&2
        echo "build-rescue: expected proven $2" >&2
        exit 1
    fi
    echo "firmware ok: $(basename "$1") $got"
}
check_hash "$FW_BIN" 93f3c40c94340c29a40714cb04e3e89974870fcae42a844b8a4544750159f40d
check_hash "$FW_TXT" 8ddfc45542eabd926336c77ea09262cc91eb53c34a386e057d3dfbc4e9015436
check_hash "$FW_CLM" 3376b9c9b32d16bf762e21c7fafb665365070ae240d092498d0d1987c22022aa
[ -x "$R/bin/busybox" ] || { echo "vendor rootfs not found at $R" >&2; exit 1; }
[ -f "$XK/out/kernel.lzma" ] || {
    echo "out/kernel.lzma missing; run package-m1.sh first" >&2; exit 1; }

# --- rescue DTB: main DTS + boot/misc writable ---
RESCUE_DTB="$XK/out/meson-axg-s420-rescue.dtb"
cpp -nostdinc \
    -I "$XK/dts" \
    -I "$XK/src/linux-7.3.8/arch/arm64/boot/dts" \
    -I "$XK/src/linux-7.3.8/arch/arm64/boot/dts/amlogic" \
    -I "$XK/src/linux-7.3.8/include" \
    -undef -x assembler-with-cpp \
    "$XK/rescue/meson-axg-s420-rescue.dts" > "$XK/rescue/.rescue.dts.pre"
dtc -I dts -O dtb -o "$RESCUE_DTB" "$XK/rescue/.rescue.dts.pre" 2>/dev/null
# Invariant: exactly three read-only properties remain in the
# whole DTB (efuse + bootloader + tpl partitions). Anything
# else means the DTS drifted.
RO_COUNT=$(dtc -I dtb -O dts "$RESCUE_DTB" 2>/dev/null | grep -c "read-only;")
[ "$RO_COUNT" = "3" ] || {
    echo "build-rescue: REFUSING: rescue DTB has $RO_COUNT read-only" >&2
    echo "properties, expected 3 (efuse+bootloader+tpl)" >&2; exit 1; }
echo "rescue DTB ok: $RESCUE_DTB (boot/misc/recovery/system writable)"

rm -rf "$STAGE"
for d in bin sbin usr/bin usr/sbin usr/local/bin lib usr/lib etc \
         proc sys dev tmp run mnt root lib/firmware/brcm; do
    mkdir -p "$STAGE/$d"
done

# --- busybox (static 1.37.0, same as initramfs) + applets ---
BB="$XK/busybox-build/busybox-1.37.0/busybox"
[ -x "$BB" ] || { echo "static busybox missing at $BB" >&2; exit 1; }
cp "$BB" "$STAGE/bin/busybox"; chmod 755 "$STAGE/bin/busybox"
APPLETS="ash sh cat ls cp mv rm mkdir rmdir ln chmod chown chgrp touch sync \
mount umount mountpoint mdev devmem ps top kill killall pidof sleep usleep \
date uptime free df du grep egrep fgrep sed awk head tail cut sort uniq wc \
tr tee find xargs basename dirname readlink realpath echo printf test true \
false yes env printenv id whoami hostname uname clear less more vi hexdump \
od dd cpio tar gzip gunzip zcat md5sum sha1sum sha256sum sha512sum strings \
stty tty setsid start-stop-daemon sysctl watchdog ip ipaddr iplink iproute \
ifconfig route netstat ping nslookup udhcpc tftp wget telnet traceroute arp \
vconfig losetup hdparm hwclock timeout which base64 nc stat diff cmp comm \
expand unexpand fold nl tac rev seq shuf nproc"
for a in $APPLETS; do ln -sf busybox "$STAGE/bin/$a"; done
ln -sf ../bin/busybox "$STAGE/sbin/init"

# --- vendor tools: full MTD/UBI set + Wi-Fi + kmod ---
cp -a --no-preserve=ownership "$R/bin/dmesg" "$STAGE/bin/dmesg"
for t in flash_erase flash_lock flash_unlock flashcp mtdinfo mtd_debug \
         nanddump nandwrite nandtest ubiattach ubidetach ubinfo ubimkvol \
         ubirmvol ubirsvol ubirename ubiupdatevol ubiformat ubinize \
         mkfs.ubifs wpa_supplicant wpa_cli; do
    cp -a --no-preserve=ownership "$R/usr/sbin/$t" "$STAGE/usr/sbin/$t"
done
cp -a --no-preserve=ownership "$R/usr/bin/kmod" "$STAGE/usr/bin/kmod"
for a in modprobe insmod rmmod lsmod depmod modinfo; do
    ln -sf ../usr/bin/kmod "$STAGE/sbin/$a"
    ln -sf kmod "$STAGE/usr/bin/$a"
done

# --- glibc 2.23 + library closure (readelf NEEDED) ---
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
ln -sf libresolv-2.23.so   "$STAGE/lib/libresolv.so.2"
ln -sf lib                 "$STAGE/lib64"
cp -a --no-preserve=ownership "$R/usr/lib/libnl-3.so.200.22.0" \
    "$R/usr/lib/libnl-genl-3.so.200.22.0" \
    "$R/usr/lib/libssl.so.1.0.0" "$R/usr/lib/libcrypto.so.1.0.0" \
    "$R/usr/lib/libz.so.1.2.11" "$R/usr/lib/liblzma.so.5.2.3" \
    "$R/usr/lib/liblzo2.so.2.0.0" "$STAGE/usr/lib/"
cp -a --no-preserve=ownership "$R/lib/libuuid.so.1" "$STAGE/lib/libuuid.so.1"
ln -sf libnl-3.so.200.22.0      "$STAGE/usr/lib/libnl-3.so.200"
ln -sf libnl-genl-3.so.200.22.0 "$STAGE/usr/lib/libnl-genl-3.so.200"
ln -sf libz.so.1.2.11    "$STAGE/usr/lib/libz.so.1"
ln -sf liblzma.so.5.2.3  "$STAGE/usr/lib/liblzma.so.5"
ln -sf liblzo2.so.2.0.0  "$STAGE/usr/lib/liblzo2.so.2"
printf '/lib\n/usr/lib\n' > "$STAGE/etc/ld.so.conf"

# --- Wi-Fi firmware (hash-guarded above) ---
cp "$FW_BIN" "$FW_TXT" "$FW_CLM" "$STAGE/lib/firmware/brcm/"

# --- helpers: rescue init + proven helpers from initramfs overlay ---
cp -a --no-preserve=ownership "$XK/rescue/overlay/." "$STAGE/"
# ssh-auto comes from rescue/overlay (passwordless variant),
# the rest are the proven initramfs helpers.
for h in wifi-auto wifi-scan wifi-up wifi-ps chip-id mtd-info \
         reboot poweroff; do
    cp -a --no-preserve=ownership \
        "$XK/initramfs/overlay/usr/local/bin/$h" "$STAGE/usr/local/bin/$h"
done
chmod +x "$STAGE/init" "$STAGE"/usr/local/bin/*
for s in "$STAGE/init" "$STAGE"/usr/local/bin/wifi-auto \
         "$STAGE"/usr/local/bin/ssh-auto "$STAGE"/usr/local/bin/mtd-info; do
    sh -n "$s"
done
# SSH login: passwordless root (operator decision 2026-12-12).
# Empty root password + dropbear -B in ssh-auto means
# ssh root@<ip> logs straight in from any machine; no key is
# baked in and no password is asked. Rescue is LAN-only and
# the serial console is passwordless root anyway.
cat > "$STAGE/etc/passwd" <<'EOF'
root::0:0:root:/root:/bin/sh
EOF
echo "ssh: passwordless root login (no key, no password)"
cat > "$STAGE/etc/group" <<'EOF'
root:x:0:
EOF
printf 'hosts: files dns\n' > "$STAGE/etc/nsswitch.conf"
printf '127.0.0.1 localhost\n' > "$STAGE/etc/hosts"
: > "$STAGE/etc/resolv.conf"

# Wi-Fi credentials injected at package time, never printed.
WIFI_CREDS="${WIFI_CREDS:-$XK/wifi-creds.conf}"
[ -f "$WIFI_CREDS" ] || { echo "no $WIFI_CREDS; rescue must auto-connect" >&2; exit 1; }
cp "$WIFI_CREDS" "$STAGE/etc/wpa_supplicant.conf"
chmod 600 "$STAGE/etc/wpa_supplicant.conf"
echo "wifi: credentials injected (contents not shown)"

mkdir -p "$STAGE/usr/share/udhcpc"
cp -a --no-preserve=ownership \
    "$XK/rootfs/overlay/usr/share/udhcpc/default.script" \
    "$STAGE/usr/share/udhcpc/default.script"
chmod +x "$STAGE/usr/share/udhcpc/default.script"

# --- dropbear SSH (rescue build: blank-password login) ---
DB="$XK/rescue/bin"
if [ ! -x "$DB/dropbear" ] \
   || [ "$XK/rescue/crypt-sha512.c" -nt "$DB/dropbear" ] \
   || [ "$XK/rescue/build-dropbear.sh" -nt "$DB/dropbear" ]; then
    "$XK/rescue/build-dropbear.sh"
fi
cp "$DB/dropbear" "$DB/dropbearkey" "$STAGE/usr/sbin/"
echo "ssh: rescue dropbear (passwordless root login)"

# --- kernel modules: Wi-Fi chain only, dependency closure ---
KVER=$(cat "$XK/build/include/config/kernel.release")
mkdir -p "$STAGE/lib/modules"
cp -a --no-preserve=ownership "$XK/modules-stage/lib/modules/$KVER" \
    "$STAGE/lib/modules/"
python3 - "$STAGE/lib/modules/$KVER" <<'PYEOF'
import os, sys
root = sys.argv[1]
# brcmfmac-{cyw,wcc,bca}.ko are fwvid plugins loaded via
# request_module() at attach; not in modules.dep, keep explicitly.
keep_names = {"cfg80211.ko", "brcmutil.ko", "brcmfmac.ko",
              "brcmfmac-cyw.ko", "brcmfmac-wcc.ko", "brcmfmac-bca.ko",
              "rfkill.ko", "libarc4.ko", "ecdh_generic.ko", "ecc.ko",
              "ccm.ko", "cmac.ko", "aes-neon-blk.ko", "sha256-arm64.ko"}
deps = {}
for ln in open(os.path.join(root, "modules.dep")):
    if ":" not in ln: continue
    mod, rest = ln.split(":", 1)
    deps[mod.strip()] = rest.split()
keep, stack = set(), [m for m in deps if os.path.basename(m) in keep_names]
while stack:
    m = stack.pop()
    if m in keep: continue
    keep.add(m); stack.extend(deps.get(m, []))
removed = 0
for dirpath, _, files in os.walk(root):
    for f in files:
        if f.endswith(".ko"):
            rel = os.path.relpath(os.path.join(dirpath, f), root)
            if rel not in keep:
                os.remove(os.path.join(dirpath, f)); removed += 1
print(f"modules pruned: kept {len(keep)}, removed {removed}")
for m in sorted(keep): print("  keep", m)
PYEOF
depmod -b "$STAGE" "$KVER"
rm -f "$STAGE/lib/modules/$KVER"/modules.builtin* \
      "$STAGE/lib/modules/$KVER"/modules.order

# --- pack ramdisk: newc cpio, root-owned, gzip -9 ---
if command -v cpio >/dev/null 2>&1; then
    ( cd "$STAGE" && find . -print0 | cpio --null -o -H newc \
        --owner 0:0 --quiet ) | gzip -9 > "$OUT_RAMDISK"
else
    echo "host cpio missing" >&2; exit 1
fi
echo "ramdisk: $OUT_RAMDISK $(stat -c %s "$OUT_RAMDISK") bytes"
echo "stage uncompressed: $(du -sh "$STAGE" | cut -f1)"

# --- pack boot image (Android v0, stock addresses) ---
python3 "$XK/package/mkbootimg.py" pack \
    --kernel "$XK/out/kernel.lzma" \
    --ramdisk "$OUT_RAMDISK" \
    --second "$RESCUE_DTB" \
    --cmdline "earlycon=meson,mmio32,0xff803000,115200n8 console=ttyAML0,115200 loglevel=7" \
    --out "$OUT_IMG"
python3 "$XK/package/mkbootimg.py" unpack "$OUT_IMG"
SIZE=$(stat -c %s "$OUT_IMG")
echo "image: $OUT_IMG $SIZE bytes (recovery partition $RECOVERY_SIZE)"
[ "$SIZE" -le "$RECOVERY_SIZE" ] || {
    echo "build-rescue: image exceeds recovery partition" >&2; exit 1; }
sha256sum "$OUT_IMG" "$OUT_RAMDISK" "$XK/out/kernel.lzma" \
    "$RESCUE_DTB"
