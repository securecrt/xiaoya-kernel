# 晓雅 Mini mainline NFS rootfs

Build: `./build-rootfs.sh` -> `~/xiaoya-rootfs` (NFS export).
Sources: `overlay/` (/sbin/init + helpers) + static busybox/dropbear
+ vendor glibc userland + firmware + modules. Rebuild preserves
unrelated export files (hello.txt, boot-mainline.img).

## switch_root (ENABLED 2026-12-11, verified on HW)

Initramfs side already supports it; flip one knob and repack:

1. `initramfs/overlay/etc/nfs.conf`: `NFS_ROOTFS=1` (done;
   `nfsrootfs=0` in U-Boot bootargs disables it for one boot).
2. Repack initramfs + boot image, RAM-boot as usual.
3. /init runs nfs-auto foreground (bounded), then
   `exec switch_root /mnt/nfs /sbin/init`. Any failure falls back
   to the initramfs serial shell.
4. Rootfs /sbin/init: mounts proc/sys/dev/tmp/run, modprobes,
   adopts initramfs Wi-Fi association (carrier+IP check; monitor
   re-associates only if carrier drops), starts dropbear
   (pubkey-only, persistent host key /etc/dropbear/), audio
   routing FRDDR_C OUT 2 / TDMOUT_C IN 2, LED dim-white, shell.

Recommended before enabling: DHCP reservations for desktop
(NFS server, currently 10.0.0.208 lease) and speaker, so the
NFS root IP path is stable across reboots.

## Helpers (usr/local/bin)

- `led [list|off|all <v>|pos <0-35> <v>|get]` - SN3236 ring,
  36 MONO channels ring:pos0..35 (verified 2026-12-11).
- `volume [get|<0-255>|up|down|mute]` - AD82584F Master.
- `status` - kernel/IP/Wi-Fi/NFS/audio/LED/thermal/MTD summary.
- `mic-test [rate] [secs] [file]` - PDM capture hw:0,3 4ch
  S32_LE (default 16kHz 3s /tmp/mic.wav), verified on HW.
- `mic-vad` + `mic-vad-service start|stop|restart|status|log` -
  resident PDM capture (direct ALSA PCM ioctl, static binary, no
  libasound) + energy VAD (adaptive floor, 0.5 s settling discard
  + 1 s calibration) + LED ring on/off. Auto-started by init
  (background, supervisor respawn, log /tmp/mic-vad.log); owns
  hw:0,3 while running, stop it before mic-test. Source
  `mic-vad/mic-vad.c`, rebuild `mic-vad/build-mic-vad.sh`
  (writes overlay + live rootfs). Demo added 2026-12-11.
- `time-sync` - NTP step at boot + busybox ntpd discipline
  (board boots at 1970, no RTC; peers: DHCP option 42 if
  offered, else pool.ntp.org/time.cloudflare.com/
  time.google.com). Timezone America/Los_Angeles
  (/etc/localtime + /etc/TZ). Auto-started by init,
  log /tmp/time-sync.log. Verified 2026-12-11.
- wifi-auto also runs a persistent udhcpc that renews the
  adopted lease (12 h lease from 10.0.0.1, T1 renew at 6 h);
  `usr/share/udhcpc/default.script` NEVER flushes the
  address (NFS root lifeline), lease state in
  /run/dhcp-lease, log /tmp/udhcpc.log.
- plus wifi-auto/ssh-auto/audio-route/amp-test/wifi-scan/chip-id/
  mtd-info/self-flash/reboot/poweroff. self-flash (hard-coded
  recovery mtd3 + readback verify) is included so auto-cycle and
  fallback work from the NFS rootfs; no ubi write tools.
- No `iw` (vendor rootfs has none); wpa_cli covers scan/status.
