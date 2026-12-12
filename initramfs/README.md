# Milestone-1 initramfs — 晓雅 Mini mainline RAM-boot

Minimal debug initramfs: serial root shell, read-only NAND inspection,
Wi-Fi bring-up for either chip, ALSA/tinyalsa audio checks, i2c tools.
**NAND-write tools: only flash_erase + nandwrite** for self-flash into the
recovery trial slot (mtd3, readback-verified; see ../BUILD.md §4).
No ubiformat/ubimkvol. Init never attaches UBI or mounts MTD read-write.

## Build

```sh
./build-initramfs.sh                       # -> initramfs.cpio.gz
MODULES_DIR=/path/to/lib/modules ./build-initramfs.sh   # if brcmfmac=m
```

Userspace = vendor rootfs aarch64 binaries (busybox, glibc 2.23,
mtd-utils, wpa_supplicant/wpa_cli, alsa-utils, tinyalsa, kmod, strace,
i2c-tools). busybox.net has no aarch64 static build (armv8l = 32-bit),
and vendor binaries are proven on this SoC. Override source with
`VENDOR_ROOTFS=...`.

## Contents

- `/init` — mounts proc/sys/devtmpfs/tmpfs, prints kernel/cmdline/mtd/
  SDIO chip ID/sound cards, respawns root shell on serial console.
- Helpers in `/usr/local/bin`: `chip-id` (SDIO id → AP6212 vs AP6255),
  `mtd-info` (read-only MTD/ECC inventory), `ubi-ro-attach <mtd>`
  (ubiattach -r with preconditions in its header — read before use),
  `wifi-up [ssid] [psk]`, `wifi-scan`.
- `/lib/firmware/brcm/` — both chips' brcmfmac .bin/.clm_blob/.txt,
  vendor .bin A/B fallbacks, BT .hcd. See `firmware/MANIFEST.md`.
- Tools: busybox applets (ip, udhcpc, mdev, devmem, watchdog, ...),
  dmesg, ubiattach/ubinfo/ubidetach/mtdinfo/nanddump, wpa_supplicant,
  wpa_cli, arecord/aplay/amixer, tinymix/tinypcminfo/tinyplay/tinycap,
  i2cdetect/i2cdump/i2cget, kmod (modprobe/insmod/lsmod), strace.
- No `iw` (not in vendor rootfs) — use wpa_cli scan/status.
- `config-fragment.txt` — proposed M1 kernel config (brcmfmac=m
  reasoning inside; coordinator merges/trims).

## On-device M1 sequence (KERNEL.md §5)

1. Boot to shell; check banner (mtd list, chip-id, sound cards).
2. `mtd-info`; raw `nanddump` reads + ECC counts BEFORE any attach.
3. `ubi-ro-attach <system-mtd>` only if ECC clean; mount UBIFS ro.
4. `wifi-up` (scan first via `wifi-scan`), then `wifi-up SSID PSK`.
5. Audio: `tinypcminfo`, `cat /proc/asound/pcm`, tinycap/tinyplay.
