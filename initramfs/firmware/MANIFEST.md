# Wi-Fi/BT firmware staging — MANIFEST

Date staged: 2026-12-10. Both chips staged; brcmfmac picks by SDIO id
(0xa9a6 = AP6212/BCM43438, 0xa9bf = AP6255/BCM43455). Nothing in the
stock rootfs/dumps identifies THIS unit's chip: rootfs carries both
firmware sets, `bsa_server_service_ctl.sh` + `multi_wifi_load_driver`
select at runtime from `/sys/bus/mmc/devices/sdio:0001/sdio:0001:1/device`,
no config/property/log in the dump records the result. First RAM-boot
`chip-id` settles it.

## Files in brcm/ (copied to /lib/firmware/brcm/ in initramfs)

| file | size | sha256 | source |
|---|---|---|---|
| brcmfmac43430-sdio.bin | 419798 | 93f3c40c94340c29a40714cb04e3e89974870fcae42a844b8a4544750159f40d | linux-firmware `cypress/cyfmac43430-sdio.bin` (brcm/ name is a symlink to it), git.kernel.org plain, branch main, 2026-12-10 |
| brcmfmac43430-sdio.clm_blob | 4733 | 3376b9c9b32d16bf762e21c7fafb665365070ae240d092498d0d1987c22022aa | linux-firmware `cypress/cyfmac43430-sdio.clm_blob`, same fetch |
| brcmfmac43430-sdio.txt | 1230 | 8ddfc45542eabd926336c77ea09262cc91eb53c34a386e057d3dfbc4e9015436 | vendor `etc/wifi/6212/nvram.txt` verbatim + 3-line header (AP6212A_NVRAM_V1.0.1_20160606, xtalfreq=26000, devid=0x43e2, boardflags=0x00404201, ccode=ALL) |
| brcmfmac43430-sdio.vendor.bin | 407537 | ec72513507bc560ad35dc70a92d786d625c45721416142755165da8b21134380 | vendor `etc/wifi/6212/fw_bcm43438a1.bin` (identical to _apsta/_p2p copies). A/B fallback only: not auto-requested; on device `mv` over the .bin to test. dhd firmware usually loads under brcmfmac, unproven here. |
| brcmfmac43455-sdio.bin | 616233 | eaff8d2b6d2501bb5c477ba343900c7487af915898eac13bc91b33b1285dadce | linux-firmware `cypress/cyfmac43455-sdio.bin`, same fetch |
| brcmfmac43455-sdio.clm_blob | 4733 | 8fbe9fc2952e2fbab062a142c1ea3e261cd74604761e12f304781b911df4a328 | linux-firmware `cypress/cyfmac43455-sdio.clm_blob`, same fetch |
| brcmfmac43455-sdio.txt | 2511 | c9a07a086c314fd64febf90f1d5b45b8b76ebf1f54dcf4a0dc6761e51620979b | vendor `etc/wifi/6255/nvram.txt` verbatim + header + appended `ccode=ALL` (AP6255_NVRAM_V1.1.6_05172017, xtalfreq=37400, devid=0x43ab, boardflags=0x00480201/2/3) |
| brcmfmac43455-sdio.vendor.bin | 542306 | df6f3550903dbc0de35072060cee43ef3a9cda4f891fc63a6916729b9bb472a4 | vendor `etc/wifi/6255/fw_bcm43455c0_ag.bin` (identical to _apsta/_p2p). A/B fallback, as above. |
| BCM43430A1.hcd | 36755 | a2a70c44882356a459aae0f8fee4896de801050030316cb6dbc6e9df4fc045ed | vendor `etc/wifi/6212/BCM43430A1.hcd` (= bcm43438a1.hcd, same hash). BT patchram for hci_bcm. |
| BCM4345C0.hcd | 65639 | d657de90cbc6e39589688881bbbc39599c4c1d0dac064cbfb1390fa0da6f3fb7 | vendor `etc/wifi/6255/BCM4345C0.hcd`. BT patchram for hci_bcm. |

Reference only (not in image): `upstream-AP6212-nvram.txt` =
linux-firmware `brcm/brcmfmac43430-sdio.AP6212.txt`. Its PA params
differ from vendor (pa2ga0=-168,7161,-820, maxp2ga0=90, ofdmdigfilttype=7
vs vendor -215,5267,-656 / 80 / 18) — vendor values are board-tuned,
keep vendor; upstream file is the fallback if vendor nvram misbehaves
under brcmfmac. No upstream AP6255-specific nvram exists (only other
boards' 43455 txt files).

## ccode/regrev note

Stock dhd got overrides from `etc/wifi/<chip>/config.txt`
(6212: ccode=CN regrev=0; 6255: ccode=CN regrev=38; both
bcn_timeout=20 kso_enable=0 — dhd params, no brcmfmac equivalent
needed). Staged .txt files instead use ccode=ALL (6212 vendor nvram
already had it; appended for 6255) so the CLM blob + cfg80211
regdomain decide. If association to a US AP misbehaves on 5GHz,
try `iw reg set US` equivalent via wpa_cli / or edit ccode in the
.txt on-device (initramfs root is writable tmpfs) and reload module.

## MAC address — placeholder warning

Both vendor nvram files carry `macaddr=00:90:4c:c5:12:38` (Broadcom
placeholder; 6212 also il0macaddr same). brcmfmac WILL use it as-is.
Consequences: every unit running this image presents the same MAC —
fine for a single M1 test unit, breaks DHCP reservations/MAC
filtering, collides if two such units share a LAN.

How does stock get its real MAC? No provisioning found in rootfs
userspace (no macaddr handling in init scripts/configs; grep clean).
Candidates, in order: (1) module OTP — AP6212/AP6255 modules often
ship with OTP-programmed MAC, and dhd's `pfn_macaddr` platform
callback (string present in dhd.ko) may prefer OTP/efuse over nvram;
(2) Amlogic efuse via the vendor wifi platform driver.
M1 test: compare stock wlan0 MAC (router client list / stock shell)
against 00:90:4c:c5:12:38. If stock differs, delete the macaddr
(and il0macaddr) lines from the .txt on-device, reload brcmfmac,
and see if OTP MAC appears. Long-term fix: DT `local-mac-address`
or nvmem efuse cell once the source is identified.

## regulatory.db (added 2026-12-12)

`regulatory.db` (6348 B, sha256
7e236caecd939c8ec98be4870bf30422f28ffef2565a38aaaa2d9ddabd0c2641)
+ `regulatory.db.p7s` (1085 B, sha256
50332f0db09b8bcc719235ec4985c27377f2cc2f42abb7b5dcf951866c5a888a),
copied from the build host's /usr/lib/firmware (wireless-regdb,
signed for the kernel's built-in regdb keys). Staged at
initramfs/firmware/, copied to /lib/firmware/ in the image.
Without it cfg80211 falls back to the world domain.
