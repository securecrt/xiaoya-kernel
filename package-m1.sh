#!/bin/sh
# Package M1 boot.img: mainline Image (LZMA-Alone + u32-LE size tail,
# stock format) + initramfs (with modules) + DTB, Android boot v0.
set -eu
. "$HOME/workspace/xiaoya-kernel/build-env.sh"
cd "$XK"
mkdir -p out modules-stage

# 0. kernel Image MUST be rebuilt here: packaging alone silently
#    shipped a stale Image on 2026-12-10 (meson_nand.c edited after
#    link, modules_install recompiled .o but nothing relinked).
$MAKE -j32 Image modules

# 1. modules -> staging, depmod, strip debug to save initramfs space
rm -rf modules-stage/lib
$MAKE modules_install INSTALL_MOD_PATH="$XK/modules-stage" INSTALL_MOD_STRIP=1 >/tmp/modinstall.log 2>&1
KVER=$(cat build/include/config/kernel.release)
# prune: defconfig left hundreds of junk modules; keep only M1 set + deps
python3 - "$XK/modules-stage/lib/modules/$KVER" <<'PYEOF'
import os, sys
root = sys.argv[1]
# brcmfmac-{cyw,wcc,bca}.ko: fwvid vendor plugins, loaded via
# request_module() at attach time; no Kconfig symbol, not in
# modules.dep of brcmfmac.ko -- pruning them breaks attach
# (seen on HW 2026-12-10: mod=cyw failed 256).
keep_names = {"cfg80211.ko","brcmutil.ko","brcmfmac.ko",
              "brcmfmac-cyw.ko","brcmfmac-wcc.ko","brcmfmac-bca.ko","bluetooth.ko",
              "hci_uart.ko","leds-group-multicolor.ko",
              "rfkill.ko","libarc4.ko","ecdh_generic.ko",
              "ecc.ko","ccm.ko","cmac.ko","aes-neon-blk.ko","sha256-arm64.ko"}
deps = {}
for ln in open(os.path.join(root, "modules.dep")):
    if ":" not in ln: continue
    mod, rest = ln.split(":", 1)
    deps[mod.strip()] = rest.split()
keep = set()
stack = [m for m in deps if os.path.basename(m) in keep_names]
while stack:
    m = stack.pop()
    if m in keep: continue
    keep.add(m)
    stack.extend(deps.get(m, []))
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
depmod -b "$XK/modules-stage" "$KVER"
# shrink: builtin-module metadata not needed at runtime
rm -f "$XK/modules-stage/lib/modules/$KVER"/modules.builtin \
      "$XK/modules-stage/lib/modules/$KVER"/modules.builtin.bin \
      "$XK/modules-stage/lib/modules/$KVER"/modules.builtin.alias.bin \
      "$XK/modules-stage/lib/modules/$KVER"/modules.builtin.modinfo \
      "$XK/modules-stage/lib/modules/$KVER"/modules.order
echo "modules: $(find modules-stage/lib/modules -name '*.ko*' | wc -l) kver=$KVER"
du -sh modules-stage/lib/modules

# 2. initramfs with modules injected (SLIM_UBI=1 for production boot;
#    full Wi-Fi/SSH rescue lives in recovery mtd3)
cd "$XK/initramfs"
SLIM_UBI="${SLIM_UBI:-1}" MODULES_DIR="$XK/modules-stage/lib/modules" OUT="$XK/out/initramfs-m1.cpio.xz" ./build-initramfs.sh
ls -la "$XK/out/initramfs-m1.cpio.xz"

# 3. DTB (rebuild in case DTS changed)
cp "$XK/dts/meson-axg-s420.dts" "$XK/src/linux-7.3.8/arch/arm64/boot/dts/amlogic/"
$MAKE -j4 amlogic/meson-axg-s420.dtb >/tmp/dtb.log 2>&1
cp "$XK/build/arch/arm64/boot/dts/amlogic/meson-axg-s420.dtb" "$XK/out/meson-axg-s420.dtb"

# 4. kernel LZMA-Alone + size tail (stock: props 0x5d dict 32MiB, EOS, tail)
cd "$XK/out"
cp "$XK/build/arch/arm64/boot/Image" Image
xz --format=lzma --lzma1=preset=9,dict=32MiB -c Image > kernel.lzma
python3 -c "
import struct,os
sz=os.path.getsize('Image')
open('kernel.lzma','ab').write(struct.pack('<I',sz))
print('Image',sz,'lzma+tail',os.path.getsize('kernel.lzma'))
"
# sanity: decompress round-trip (strip tail first)
python3 -c "
d=open('kernel.lzma','rb').read()
open('kernel.lzma.notail','wb').write(d[:-4])
"
xz --format=lzma -dc kernel.lzma.notail | cmp - Image && echo "LZMA round-trip OK"
rm -f kernel.lzma.notail

# 5. pack boot.img (stock addrs; cmdline in DTS chosen + here)
python3 "$XK/package/mkbootimg.py" pack \
  --kernel kernel.lzma \
  --ramdisk initramfs-m1.cpio.xz \
  --second meson-axg-s420.dtb \
  --cmdline "earlycon=meson,mmio32,0xff803000,115200n8 console=ttyAML0,115200 loglevel=4 xiaoya_root=ubi" \
  --out boot-mainline.img
python3 "$XK/package/mkbootimg.py" unpack boot-mainline.img
SIZE=$(stat -c %s boot-mainline.img)
echo "boot image: $SIZE bytes (boot partition 10485760)"
[ "$SIZE" -le 10485760 ] || {
    echo "package-m1: REFUSING: image exceeds boot partition" >&2
    exit 1; }
sha256sum boot-mainline.img Image initramfs-m1.cpio.xz meson-axg-s420.dtb
ls -la boot-mainline.img
