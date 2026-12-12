# 晓雅 Mini (axg_s420_v1) — vendor boot.img / DTB extraction notes

Source: `~/workspace/xiaoya-re/fw/boot.img` (10 MiB, sha256
961504e9de0e0a05c81a32197e040133a571995f112faa09f40b5e4c753c5477).
Extracted pieces in `stock/`: `kernel.bin`, `ramdisk.bin`,
`second.dtb`, plus decompressed `kernel.Image`, `ramdisk.cpio`,
and decompiled `vendor.dts` (via `fdt_dump.py`, no dtc on VM;
phandles shown as raw cells).

## boot.img header (Android boot v0)

| field | value |
|---|---|
| magic | `ANDROID!` |
| page_size | 2048 |
| header_version / os_version | 0 / 0 |
| name / extra_cmdline | empty |
| cmdline | `root=/dev/mtdblock5 rootfstype=squashfs ro init=/sbin/init` |
| kernel | 5,046,900 B @ load 0x1080000, file off 0x800 |
| ramdisk | 3,071,326 B @ load 0x1000000, file off 0x4d1000 |
| second (DTB) | 36,042 B @ load 0xf00000, file off 0x7bf000 |
| tags_addr | 0x100 |
| id | 7d20d3a2…e380 + zero padding (SHA1-style) |
| trailing | 2,326,528 B of 0xFF padding to 10 MiB (boot partition size; NAND-erased pattern) |

All three sizes/addrs match KERNEL.md §2 exactly.

## Kernel compression verdict

**Raw LZMA-Alone stream, no uImage wrapper, no appended DTB.**
First bytes `5d 00 00 00 02 ff…`: props 0x5d (lc=3, lp=0, pb=2),
dict 32 MiB, uncompressed-size field = 0xFF…FF (unknown/streamed,
EOS marker used). Decompresses cleanly to a 17,809,920 B arm64
Image (`ARM\x64` magic @56, text_offset 0x1080000, image_size
0x11fe000, flags 0xa), Linux 4.9.54, gcc 6.3.1 Linaro, 2019-05-15.

**Trailer:** 4 bytes after the LZMA EOS marker:
`00 c2 0f 01` = little-endian 17,809,920 = exact decompressed size.
This is presumably what vendor U-Boot `bootm` uses to know the
output size. Packaging mainline kernel for vendor bootm therefore
likely = LZMA-Alone (props/dict TBD) + u32-LE uncompressed-size
trailer, placed in the Android kernel field. Verify by repacking
stock kernel identically and RAM-booting before trusting it.

Note load addr 0x1080000 == text_offset: kernel is loaded at
RAM base + 16.5 MiB. Ramdisk @0x1000000 sits *below* kernel,
DTB @0xf00000 below that — all inside the first 32 MiB, i.e.
inside hwrom-reserved 0-16M + just above. Mainline Image
text_offset is normally 0x80000; packaging must reconcile
load address vs text_offset vs 2 MiB alignment.

## Ramdisk

gzip (orig name `rootfs.cpio`, max compression) → 6,392,320 B
newc cpio, 355 entries, glibc 2.23 + busybox + systemd bits.
`/init` is a shell script: mounts sys/dev/proc, parses cmdline,
finds "system" MTD, `ubiattach` + `ubiblock --create` +
mount squashfs ro on /mnt, mounts `ubi0:data` on /mnt/data,
then `switch_root /mnt /sbin/init`. Recovery mode execs
`/linuxrc` (busybox). Firmware-update path in the script writes
boot.img/uImage to the boot MTD — never trigger it.
**Warning for M1:** this init attaches UBI read-write by default;
do not reuse as-is for mainline NAND inspection.

## Vendor DTB facts (stock/vendor.dts, 1781 lines)

Root: model `Rokid`, compatible `amlogic, axg`,
amlogic-dt-id `banban_m_a113`, 4× Cortex-A53, PSCI 0.2 smc,
GIC @0xffc01000, xtal 24 MHz. **No /chosen node** — bootargs
come from boot.img cmdline/U-Boot env.
Memory: `linux,usable-memory = <0 0 0 0x10000000>` (256 MiB).
Reserved: secmon shared-dma-pool size 4M, alloc-ranges
0x5000000+4M, reusable; secos 0x5300000+32M disabled/no-map.

**GPIO numbering = mainline meson-axg-gpio.h exactly**
(periphs bank phandle 0x24, AO bank 0x22). Proof: wifi power
54=GPIOX_7 and BT reset 68=GPIOX_21 match S400 reference.

| function | vendor value | mainline |
|---|---|---|
| console UART | serial@ff803000, AO_0/1 `uart_ao_a`, SPI 193 | &uart_AO, uart_ao_a_pins |
| BT UART | serial@ffd24000, X_8..11 `uart_a`, fifo 128, ttyS1 | &uart_A, uart_a+cts_rts pins |
| BT reset | periphs 68 | GPIOX_21 |
| wifi power | periphs 54 | GPIOX_7 (WL_REG_ON) |
| wifi irq | periphs 53, GPIO_IRQ_LOW | GPIOX_6 level-low |
| wifi 32k | X_20 `pwm_a`, pwm@ffd1b000 ch0 period 30040ns duty 15020ns; ch2 conf unused | &pwm_ab pwm_a_x20_pins, pwm-clock |
| SDIO | @ffe05000 SPI 217, X_0..5, 4-bit, max-freq 100M (caps f_max 200M, UHS SDR104, SDIO IRQ), non-removable | &sd_emmc_b sdio_pins |
| NAND | @ffe07800 SPI 34, BOOT_0..13, bch8_1k both plats, mode5, t_rea 20 t_rhoh 15, ce0/rb0, twoplane, fip 4×2M | &nfc, ecc 8/1024, rb 0 |
| i2c-AO | ff805000 AO_10/11, cap@0x28 | &i2c_AO |
| i2c-A | ffd1f000 Z_6/7, sn3236@0x3f, sn3193@0x68 dis | &i2c0 i2c0_pins |
| i2c-B | ffd1e000 Z_8/9, only disabled codecs | &i2c1 i2c1_z_pins |
| i2c-C | ffd1d000 A_17/18, ad82584f@0x31 | &i2c2 i2c2_a_pins |
| i2c-D | ffd1c000 A_6/7, disabled | &i2c3 (left off) |
| amp reset | periphs 27 | GPIOA_1 (= mclk_b pin, TDMB unwired) |
| LED ring SDB | AO 3 | GPIOAO_3 |
| gpio-leds | periphs 0..3, default on | GPIOZ_0..3 |
| adc keys | SAR ch0, raw 190/310/420/560 ±40, codes 116/114/115/113, names power/vol-/vol+/wifi | adc-keys, µV assuming 1.8V/1024 |
| saradc | ff809000 SPI 73 | &saradc |
| watchdog | ffd0f0d0, timeout 10s, xtal | dtsi node, on by default |
| thermal | aml-thermal, trips 70/80/85C (+260C placeholder), sensor idx 3 | SCPI sensors, idx TBD |
| IR | ff808040, AO_6 ir_in | &ir remote_input_ao_pins |
| hp-det | AO 13, flag 1 | (not in DTS yet) |
| touch en | periphs 44 flag 1 = GPIOA_18 = i2c2 SCK! | stale/unpopulated, cap disabled |

Audio: audiobus@ff642000; tdma (X_12 sclk, X_13 fs, X_14 din
lane0-in, X_15 dout lane1-out, dsp_a, dummy codec — purpose
unknown), tdmb (no pinctrl, unwired), tdmc (A_0 mclk, A_2 sclk,
A_3 fs, A_4 dout lane0, A_5 din lane1; i2s continuous-clock,
2×32-bit slots, mclk 12.288M = 256fs@48k → ad82584f),
pdm (A_14 dclk, A_15 din0, A_16 din1, filter_mode=1, 4 mics),
spdif disabled (A_20/A_19), loopback hw merge
(datain_src=4, chnum=8, mask=0x3f; datalb_src=5, chnum=2,
mask=0x3) — not expressible in mainline axg-card; separate
PDM + TDMIN_LB PCMs + userspace merge shim (KERNEL.md §3a).
Sound card name `AML-AXGSOUND`, links 0..3 = TDMA/TDMB/TDMC/PDM.

NAND DTB partitions (offsets mostly 0, filled by U-Boot/mtdparts):
tpl, misc 2M, recovery 16M, boot 10M, system rest. A second
generic `partitions` node (logo/recovery/rsv/tee/crypt/…/data)
is a leftover template, sizes don't match this device — ignore.
DTS uses mtdparts geometry: bootloader 0-2M, tpl 8-16M,
misc 16-18M, recovery 18-34M, boot 34-44M, system 44-256M,
all read-only, no on-flash BBT. 2M-8M gap unpartitioned.

## DTS draft

`meson-axg-s420.dts` — standalone against 7.3.8 meson-axg.dtsi
(kernel source appeared under ../src/ during this task;
rp105/extracted/ was empty, so S400+JetHub patterns were used).
Covers: console+earlycon, memory/CMA, regulators (assumed),
wifi32k PWM clock + sdio pwrseq, SDIO 4-bit/50MHz, NAND RO
partitions, all 4 I2C buses with amp/ring/cap(disabled) nodes,
36-channel LED ring with vendor led_map encoded in labels,
SDB gpio-hog, adc-keys, gpio-leds, BT on uart_A, IR, thermal
(SCPI), sound card (FRDDR/TODDR frontends, TDMC→ad82584f,
PDM→dmics, loopback aux) — card will defer until amp driver
exists. Watchdog needs no node (dtsi default-on).
Not compile-tested: no dtc/flex/bison on VM; label references
and includes were machine-checked against the 7.3.8 tree.

## Open unknowns only boot test settles

1. Vendor bootm: does it preserve our /chosen bootargs, memory
   node, and DTB (vs substituting vendor DTB / fixups)?
2. LZMA packaging: exact props/dict bootm accepts; is the
   u32-LE size trailer required/checked? Load addr vs mainline
   text_offset/alignment.
3. NAND: ECC step 1024 vs 512 in practice, scrambler on/off,
   OOB layout, boot-page ECC for bootloader partition,
   twoplane placement, UBI ro-attach cleanliness.
4. SDIO: vqmmc voltage (UHS legality), WL_REG_ON polarity,
   32k PWM actual frequency (vendor 30040ns vs 30518ns),
   in-band vs GPIOX_6 out-of-band irq, chip identity 6212/6255.
5. BT: chip variant compatible, baud/max-speed, shutdown polarity.
6. I2C: 300kHz vendor speed vs slaves; cap@0x28 populated?
   product ID (CAP1114 vs unsupported CAP1166); sn3236 clone
   register compatibility; SDB polarity; led_map direction.
7. Amp: reset polarity, supplies, register map (driver task).
8. Audio: TDMA purpose, PCM numbering vs vendor hw:0,2/hw:0,3,
   PDM channel order/gain/filter vs vendor, loopback delay,
   DAPM routing widget names, mclk rates.
9. adc-keys: vref/full-scale calibration; gpio-leds polarity;
   hp-det AO_13 use.
10. Thermal SCPI sensor index; cpufreq/PSCI via vendor BL31;
    watchdog petting behaviour in initramfs shell; CMA size
    adequacy on 256 MiB; secmon reserved size (3M dtsi vs
    vendor 4M pool).
