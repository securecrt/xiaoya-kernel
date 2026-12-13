#!/usr/bin/env python3
"""Trim arm64 defconfig for axg_s420_v1 M1: disable by pattern, keep list wins.
Edits build/.config in place; run olddefconfig afterwards."""
import re, sys

path = sys.argv[1]
lines = open(path).read().splitlines()

KEEP = {
    # platform
    "ARCH_MESON","COMMON_CLK_AXG","COMMON_CLK_AXG_AUDIO","COMMON_CLK_MESON_AO_CLKC",
    "PINCTRL_MESON","PINCTRL_MESON_AXG","COMMON_CLK_PWM","RESET_MESON","RESET_MESON_AUDIO_ARB","MESON_EE_PM_DOMAINS","MESON_SECURE_PM_DOMAINS",
    "MESON_GXBB_WDT","MESON_SARADC","PWM_MESON","RTC_DRV_MESON_VRTC",
    "NVMEM_MESON_MX_EFUSE","NVMEM_MESON_EFUSE","AMLOGIC_THERMAL","MESON_GX_SOCINFO",
    "ARM_SCPI_PROTOCOL","COMMON_CLK_SCPI","CPUFREQ_DT","SERIAL_MESON","SERIAL_MESON_CONSOLE",
    "SERIAL_EARLYCON","SERIAL_DEV_BUS","SERIAL_DEV_CTRL_TTYPORT",
    # storage / fs
    "MTD","MTD_BLOCK","MTD_NAND_CORE","MTD_NAND_MESON","MTD_RAW_NAND","MTD_CMDLINE_PARTS",
    "MTD_UBI","MTD_OF_PARTS","UBIFS_FS","UBIFS_FS_XATTR",
    "MMC","MMC_MESON_GX","MMC_BLOCK","PWRSEQ_SIMPLE",
    # nfs client (dev rootfs over LAN; =y, see FORCE_Y/FORCE_N)
    "NFS_FS","NFS_V3","NFS_V4","NFS_V4_0","NFS_COMMON","NFS_USE_KERNEL_DNS",
    "NFS_DISABLE_UDP_SUPPORT","SUNRPC","SUNRPC_BACKCHANNEL","LOCKD","LOCKD_V4",
    "GRACE_PERIOD","PNFS_FILE_LAYOUT","PNFS_FLEXFILE_LAYOUT",
    # net / wifi / bt
    "NET","PACKET","UNIX","INET","IPV6","IPV6_ROUTER_PREF","IPV6_ROUTE_INFO","WIRELESS","CFG80211","BRCMUTIL","BRCMFMAC",
    "BRCMFMAC_SDIO","BRCMFMAC_PROTO_BCDC","RFKILL","RFKILL_GPIO","WLAN",
    # NOTE: brcmfmac fwvid plugins (cyw/wcc/bca) have no Kconfig
    # symbol; they follow BRCMFMAC=m and must survive the module
    # prune in package-m1.sh keep_names.
    "BT","BT_HCIUART","BT_HCIUART_BCM","BT_HCIUART_SERDEV",
    # buses / leds / input
    "I2C","I2C_CHARDEV","I2C_MESON","LEDS_CLASS","LEDS_GPIO","LEDS_IS31FL32XX",
    "LEDS_CLASS_MULTICOLOR","LEDS_GROUP_MULTICOLOR","LEDS_TRIGGERS",
    "LEDS_TRIGGER_TIMER","LEDS_TRIGGER_PATTERN","SENSORS_ARM_SCPI",
    "LEDS_TRIGGER_HEARTBEAT","INPUT","INPUT_EVDEV","KEYBOARD_ADC","KEYBOARD_CAP11XX",
    "IIO","MESON_SARADC",
    # audio
    "SOUND","SND","SND_SOC","SND_MESON_AXG_SOUND_CARD","SND_MESON_AXG_FIFO",
    "SND_MESON_AXG_TDM_FORMATTER","SND_MESON_AXG_TDM_INTERFACE","SND_MESON_AXG_TDMIN","SND_MESON_AXG_FRDDR","SND_MESON_AXG_TODDR",
    "SND_MESON_AXG_TDMOUT","SND_MESON_AXG_PDM","SND_MESON_AXG_SPDIFIN",
    "SND_MESON_AXG_SPDIFOUT","SND_SOC_DMIC","SND_SOC_SPDIF","SND_SOC_AD82584F",
    # core plumbing
    "BLK_DEV_INITRD","RD_GZIP","RD_XZ","DEVTMPFS","DEVTMPFS_MOUNT","TMPFS",
    "PROC_FS","SYSFS","DEBUG_FS","IKCONFIG","IKCONFIG_PROC","MAGIC_SYSRQ",
    "MAGIC_SYSRQ_SERIAL","CC_OPTIMIZE_FOR_PERFORMANCE","MODULES","SMP","PREEMPT",
    "REGULATOR","REGULATOR_FIXED_VOLTAGE","GPIOLIB","OF","DTB",
    "CPU_FREQ","CPU_IDLE","THERMAL","WATCHDOG","RTC_CLASS","PWM","NVMEM",
    "POWER_SUPPLY","HWMON","DMADEVICES","RESET_CONTROLLER","IRQCHIP",
    "COMMON_CLK","CLKDEV_LOOKUP","TMPFS_POSIX_ACL",
    "CRYPTO","CRYPTO_AES","CRYPTO_SHA256","CRYPTO_CRC32","CRYPTO_LIB_ARC4",
    "ZLIB_INFLATE","ZLIB_DEFLATE","XZ_DEC","LZMA_DECOMPRESS","DECOMPRESS_GZIP",
    "DECOMPRESS_XZ","DECOMPRESS_LZMA","FW_LOADER","EXTRA_FIRMWARE",
    "CPUFREQ_DT","ARM_MESON_CPUFREQ_DT",
}

# disable patterns (symbol name regex)
DISABLE = [
    r"^ARCH_(?!MESON$).*", r"^PCI.*", r"^PCIE.*", r"^DRM.*", r"^FB_.*",
    r"^BACKLIGHT_.*", r"^SATA_.*", r"^ATA.*", r"^NVME.*", r"^SCSI.*",
    r"^ETHERNET$", r"^NET_VENDOR_.*", r"^PHYLIB.*", r"^MDIO_.*",
    r"^WLAN_VENDOR_(?!BROADCOM$).*", r"^USB_NET_.*", r"^USB_SERIAL.*", r"^USB_STORAGE.*",
    r"^USB_UAS.*", r"^USB_ACM.*", r"^USB_PRINTER.*", r"^USB_WDM.*",
    r"^MEDIA_(?!RC_SUPPORT$|SUPPORT$).*", r"^VIDEO_.*", r"^DVB_.*",
    r"^SND_USB.*", r"^SND_SOC_(?!MESON_AXG|DMIC$).*", r"^SND_PCI.*",
    r"^SND_HDA.*", r"^SND_SOC_INTEL.*",
    r"^BTRFS.*", r"^XFS.*", r"^F2FS.*", r"^NFS.*", r"^NFSD.*", r"^CIFS.*",
    r"^SMB.*", r"^JFS.*", r"^REISERFS.*", r"^OCFS2.*", r"^GFS2.*", r"^EROFS.*",
    r"^ISO9660.*", r"^UDF.*", r"^HFS.*", r"^NTFS.*", r"^EXFAT.*",
    r"^MMC_(?!MESON_GX$|BLOCK$|PWRSEQ).*", r"^MTD_(?!NAND_MESON$|NAND_CORE$|NAND$|UBI$|BLOCK$|CMDLINE_PARTS$|OF_PARTS$).*",
    r"^I2C_(?!MESON$|CHARDEV$).*", r"^SPI.*", r"^PINCTRL_(?!MESON.*).*",
    r"^GPIO_(?!MESON).*", r"^PWM_(?!MESON$).*", r"^RTC_DRV_(?!MESON_VRTC$).*",
    r"^WATCHDOG_(?!.*MESON).*", r"^.*_WDT$", r"^LEDS_(?!CLASS|GPIO$|IS31FL32XX$|GROUP_MULTICOLOR$|TRIGGERS$|TRIGGER_HEARTBEAT$).*",
    r"^KEYBOARD_(?!ADC$|CAP11XX$).*", r"^TOUCHSCREEN_.*", r"^MOUSE_.*",
    r"^JOYSTICK_.*", r"^INPUT_(?!EVDEV$|MISC$|KEYBOARD$).*", r"^IIO_(?!.*).*",
    r"^COMMON_CLK_(?!AXG|MESON).*", r"^CLK_(?!.*MESON).*",
    r"^REGULATOR_(?!FIXED_VOLTAGE$).*", r"^THERMAL_(?!.*).*",
    r"^CPU_FREQ_GOV_(?!PERFORMANCE$|POWERSAVE$|USERSPACE$|ONDEMAND$|SCHEDUTIL$).*",
    r"^BT_(?!HCIUART.*$).*", r"^CFG80211_(?!.*).*",
    r"^CRYPTO_(?!AES$|SHA256$|CRC32.*|LIB_ARC4$|ECB$|CBC$|CTR$|GCM$|CCM$|CMAC$|HMAC$|SHA1$|MD5$|DES$|ARC4$|RNG$|DRBG.*|JITTERENTROPY.*|USER_API.*|ENGINE$|RSA$|DH$|ECDH$|ECC$|ANSI_CPRNG$|GHASH.*|POLY1305.*|CHACHA.*|BLAKE2.*|LIB.*|SIMD$|AEGIS.*|SM3$|SM4$).*",
    r"^HW_RANDOM.*", r"^TEE.*", r"^OPTEE.*", r"^TRUSTED_KEYS.*",
    r"^SECURITY_(?!.*).*", r"^INTEGRITY.*", r"^IMA.*", r"^EVM.*",
    r"^KVM.*", r"^VIRTUALIZATION.*", r"^XEN.*", r"^HYPERV.*",
    r"^DEBUG_(?!FS$|KERNEL$).*", r"^FTRACE.*", r"^KPROBES.*", r"^PERF_EVENTS.*",
    r"^BPF.*", r"^CGROUP_(?!.*).*", r"^NAMESPACES.*", r"^AUDIT.*",
    r"^IPV6.*", r"^NETFILTER.*", r"^NF_.*", r"^IP_NF_.*", r"^BRIDGE.*",
    r"^VLAN.*", r"^MACVLAN.*", r"^TUN.*", r"^PPP.*", r"^SLIP.*",
    r"^CAN.*", r"^NFC.*", r"^WIMAX.*", r"^RFKILL_(?!GPIO$).*",
    r"^POWER_RESET.*", r"^REBOOT_MODE.*", r"^NVMEM_(?!MESON).*",
    r"^MFD_.*", r"^CHARGER_.*", r"^BATTERY_.*", r"^HWMON_.*",
    r"^SENSORS_.*", r"^DMA_(?!.*MESON).*", r"^DMADEVICES$",
    r"^RESET_(?!CONTROLLER$).*", r"^IRQCHIP_(?!.*).*",
    r"^ARM64_(?!.*).*", r"^EFI.*", r"^ACPI.*", r"^DMI.*",
    r"^SND_(?!MESON_AXG|SOC$|SOC_DMIC$).*",
]
# symbols we must force regardless of defconfig
FORCE_Y = ["ARCH_MESON","COMMON_CLK_AXG","COMMON_CLK_AXG_AUDIO","PINCTRL_MESON_AXG",
           "SERIAL_MESON","SERIAL_MESON_CONSOLE","SERIAL_EARLYCON",
           "MTD_NAND_MESON","MTD_RAW_NAND","MTD_UBI","MTD_OF_PARTS","UBIFS_FS",
           "MMC_MESON_GX","PWRSEQ_SIMPLE","I2C_MESON","PWM_MESON",
           "MESON_GXBB_WDT","MESON_SARADC","KEYBOARD_ADC","LEDS_GPIO",
           "SND_MESON_AXG_SOUND_CARD","SND_MESON_AXG_PDM","SND_SOC_DMIC",
           "IKCONFIG","IKCONFIG_PROC","MAGIC_SYSRQ","CC_OPTIMIZE_FOR_PERFORMANCE",
           "RD_GZIP","RD_XZ","DEVTMPFS_MOUNT","RFKILL_GPIO","AMLOGIC_THERMAL",
           "MESON_EE_PM_DOMAINS","SOUND","SND","SND_SOC","MTD_NAND",
           "INPUT_KEYBOARD","WLAN_VENDOR_BROADCOM","COMMON_CLK","MTD_NAND_MESON","MTD_RAW_NAND",
           "MTD_BLOCK","MTD_CMDLINE_PARTS","MTD_OF_PARTS","MMC_BLOCK","I2C_CHARDEV",
           "LEDS_CLASS","LEDS_TRIGGERS","LEDS_TRIGGER_HEARTBEAT","INPUT_EVDEV",
           "LEDS_TRIGGER_TIMER","LEDS_TRIGGER_PATTERN","LEDS_IS31FL32XX","SENSORS_ARM_SCPI",
           "ARM_SCPI_PROTOCOL","COMMON_CLK_SCPI","CPUFREQ_DT","RTC_DRV_MESON_VRTC",
           "NVMEM_MESON_MX_EFUSE","MESON_SECURE_PM_DOMAINS",
           "UBIFS_FS_XATTR","BRCMFMAC_SDIO","BT_HCIUART_SERDEV","BT_HCIUART_BCM",
           "SND_MESON_AXG_FIFO","SND_MESON_AXG_FRDDR","SND_MESON_AXG_TODDR","COMMON_CLK_PWM","RESET_MESON","RESET_MESON_AUDIO_ARB","SND_MESON_AXG_TDM_FORMATTER",
           "SND_MESON_AXG_TDM_INTERFACE","SND_MESON_AXG_TDMIN",
           "SND_MESON_AXG_TDMOUT","SND_MESON_AXG_SPDIFIN","SND_MESON_AXG_SPDIFOUT","SND_SOC_SPDIF","SND_SOC_AD82584F",
           # NFS client built-in: dev fallback & rescue NFS flashing.
           "NFS_FS","NFS_V3","NFS_V4",
           # IPv6 built-in: SLAAC/RA default route; without it Go
           # dual-stack DNS stalls waiting on AAAA (2026-12-11).
           "IPV6"]
FORCE_M = ["CFG80211","BRCMUTIL","BRCMFMAC","BT","BT_HCIUART",
           "LEDS_GROUP_MULTICOLOR"]
FORCE_N = ["ARM_MESON_CPUFREQ_DT","CFG80211_WEXT","BT_HCIBTUSB","IP_PNP",
           "MTD_UBI_FASTMAP","BRCMFMAC_PCIE","BRCMFMAC_USB",
           # NFS trim: no Kerberos (RPCSEC_GSS_KRB5 defaults y with
           # SUNRPC+CRYPTO), no v2/ACL/v4.2/fscache/debug, no server.
           "RPCSEC_GSS_KRB5","NFS_V2","NFS_V3_ACL","NFS_V4_2",
           "NFS_FSCACHE","SUNRPC_DEBUG","NFSD","IPV6_SIT",
           # Targeted A113X smart-speaker trim (2026-12-13): drop unused
           # server/desktop subsystems, USB, IR/media, and non-UBI filesystems.
           "CC_OPTIMIZE_FOR_SIZE","KALLSYMS_ALL","VFIO","EDAC","FPGA",
           "HUGETLBFS","PPS","PTP_1588_CLOCK","QUOTA","SWAP",
           "USB_SUPPORT","USB","USB_GADGET","USB_DWC2","USB_DWC3","USB_DWC3_MESON_G12A",
           "IR_MESON","RC_CORE","MEDIA_SUPPORT","MEDIA_RC_SUPPORT",
           "EXT4_FS","VFAT_FS","FAT_FS","SQUASHFS","KEYBOARD_CAP11XX"]

out = []
seen = set()
for ln in lines:
    m = re.match(r"CONFIG_([A-Z0-9_]+)=([ym])", ln)
    if m:
        sym = m.group(1)
        seen.add(sym)
        if sym not in KEEP and any(re.match(p, sym) for p in DISABLE):
            out.append(f"# CONFIG_{sym} is not set")
            continue
    out.append(ln)

def set_sym(sym, val):
    global out
    pat = re.compile(rf"^(# )?CONFIG_{sym}(=.*| is not set)$")
    for i, ln in enumerate(out):
        if pat.match(ln):
            out[i] = f"CONFIG_{sym}={val}" if val else f"# CONFIG_{sym} is not set"
            return
    out.append(f"CONFIG_{sym}={val}" if val else f"# CONFIG_{sym} is not set")

for s in FORCE_Y: set_sym(s, "y")
for s in FORCE_M: set_sym(s, "m")
for s in FORCE_N: set_sym(s, None)
open(path, "w").write("\n".join(out) + "\n")
print("trimmed", path)
