# Bluetooth A2DP speaker (2026-12-12, disabled)

> Status 2026-12-12: Bluetooth temporarily disabled.
> Enabling it degraded Wi-Fi (packet loss, stalls), so
> the DTS max-speed change is reverted and the feature
> stays off. BlueZ configs and this document are kept
> for a later retry; do not re-enable until Wi-Fi/BT
> coexistence is understood.

The speaker works as a Bluetooth A2DP sink named `xiaoya`:
pair from a phone/PC, select it as output, music plays.
Verified by the user on 2026-12-12 ~03:32 PST ("now playing
normally") after the volume and stutter fixes below.

## Hardware

- BCM43438A1 (AP6212A1 module), Bluetooth 4.0, BR/EDR + LE.
  Address `8c:f7:10:1c:35:93`. Hardware version is fixed;
  no firmware upgrade to BT 5.x is possible.
- Kernel: `hci_uart` + `btbcm`, patch firmware loaded,
  `hci0`. DTS node `&uart_A/bluetooth`
  (`compatible = "brcm,bcm43438-bt"`, reset GPIOX_21,
  wifi32k LPO clock).
- **UART baud is the stutter root cause**: without
  `max-speed` in DTS, `hci_bcm` stays at 115200 and A2DP
  starves. DTS now sets `max-speed = <921600>`
  (`dts/meson-axg-s420.dts`). Running DT verified to carry
  it after the 2026-12-12 reboot; a DTS change only takes
  effect with a reflashed DTB/boot image, not at runtime.

## Software stack (latest source builds)

Rootfs originally had no bluetoothd at all. Built with
Buildroot 2026.11 (aarch64, glibc):

- BlueZ **5.88** (`BR2_PACKAGE_BLUEZ5_UTILS`, client+tools)
- bluez-alsa **5.0.0** (`BR2_PACKAGE_BLUEZ_ALSA`), A2DP sink
- deps pulled in: dbus, glib2, alsa-lib (all PCM/CTL
  plugins), sbc, fdk-aac, opus, readline, expat, etc.
- Reproducible config: `rootfs/bluez/xiaoya-bluez_defconfig`
  (verified: `make BR2_DEFCONFIG=... defconfig` reproduces
  aarch64 + bluez/bluez-alsa selection). Build tree lives
  in `bluez-build/` on the desktop (11 GB, gitignored).

Deploy layout on the speaker (NFS rootfs; system glibc is
too old, so the stack ships its own loader/libs, 24 MB):

```
/usr/local/bin/bluez-service          start|stop|status
/usr/local/lib/bluez/main.conf        bluetoothd config
/usr/local/lib/bluez/system.conf      private dbus config
/usr/local/lib/bluez/asound.conf      A2DP ALSA output
/usr/local/lib/bluez/root/            buildroot target tree
                                      (binaries, NOT in git)
```

Chain: `dbus-daemon` (private system bus) -> `bluetoothd`
-> `bluealsad -p a2dp-sink` -> `bluealsa-aplay` -> ALSA
`pcm.xiaoya` (softvol -> plug -> `hw:0,2`, 48 kHz stereo).

## Configuration files (in git)

- `rootfs/overlay/usr/local/bin/bluez-service` — the whole
  service: start/stop/status, pairing agent, watcher.
- `rootfs/overlay/usr/local/lib/bluez/main.conf` —
  `Name = xiaoya`, `Class = 0x240414` (audio/loudspeaker),
  discoverable/pairable timeouts 0, `AutoEnable = true`.
- `rootfs/overlay/usr/local/lib/bluez/system.conf` —
  private dbus-daemon config (socket
  `/run/dbus/system_bus_socket`, includes the stack's own
  `system.d` dirs). No system dbus exists in the rootfs.
- `rootfs/overlay/usr/local/lib/bluez/asound.conf` —
  see volume below. **First line must include the system
  `/usr/share/alsa/alsa.conf`**; without it `hw` PCM type
  is undefined and bluealsa-aplay fails with
  `Unknown PCM hw:0,2` (connected but silent).
- `rootfs/bluez/xiaoya-bluez_defconfig` — build config.
- `.gitignore` un-ignores only `lib/bluez/*.conf`;
  `lib/bluez/root/` binaries stay out of git.

Key `bluez-service` parameters:

- `bluealsad -p a2dp-sink -c -aac -c -opus
  --initial-volume=50 --io-rt-priority=5` (SBC only, below)
- `bluealsa-aplay -D xiaoya -M xiaoya
  --mixer-control="Bluetooth" --volume=mixer
  --pcm-buffer-time=500000 --pcm-period-time=100000`
- Pairing agent `NoInputNoOutput` (Just Works, auto-accept).
- Watcher loop (2 s): restarts bluealsad/bluealsa-aplay if
  either dies; auto-answers `Authorize service` /
  `Confirm passkey` prompts with `yes`; auto-trusts paired
  devices so reconnects do not hang on authorization.
- Start sets hardware Master to 170 (factory-normal);
  BT volume then rides the softvol control (below).

## Fixes, in the order they bit

1. **Stock `bt_demo` is a dead end.** Web UI button called
   `/usr/bin/bt_demo` (missing; `/data/bluetooth` also
   missing). The stock binary needs `librokid-bt.so` ->
   `libbsa.so` + PulseAudio + ffmpeg, and the Broadcom BSA
   stack seizes the UART directly, conflicting with kernel
   `hci_uart`. Not used; do not revive. (A copy sits in the
   NFS rootfs `/usr/bin/bt_demo` only, not in git/images.)
2. **No A2DP without bluetoothd.** A temporary mgmt-socket
   helper (`/tmp/btopen`) made the speaker discoverable and
   pairable, but with no Audio Sink profile PCs could pair
   yet never connect as audio. Replaced by BlueZ above.
3. **Authorization hang.** ACL connected but A2DP profile
   stuck: bluetoothctl agent prompted `Authorize service`
   with nobody to answer; PC reported `br-connection-busy`.
   Fix: watcher auto-answers + auto-trust (above). Stale
   bond keys (one side forgets, other keeps) cause
   `AuthenticationFailed / br-connection-key-missing`:
   delete the bond on both sides and re-pair (phone:
   "forget this device" first).
4. **Silent despite connected.** `asound.conf` missing the
   system alsa.conf include (above); mixer name is
   `AD82584F Master`, not `Master`.
5. **bluealsad heap crash.** On stream start with Opus/AAC
   negotiated (desktop PipeWire): `malloc(): unaligned
   tcache chunk detected`, process dies, endpoints
   unregister, ACL stays up — "connected, selectable, no
   sound", player reports output timeout. Fix: SBC-only
   (`-c -aac -c -opus`). SBC works with every source
   including iPhone; cost is no AAC (slightly lower
   quality) until the crash is root-caused. Watchdog in
   the watcher restarts the daemons as a safety net.
6. **Volume uncontrolled / blasting.** Mapping AVRCP
   absolute volume onto hardware Master (-103..+24.5 dB)
   made 2/127 loud and 30/127 a blast. Fix: ALSA softvol
   control `Bluetooth`, `min_dB -60`, `max_dB +6`, over
   Master fixed at 170; BT 100% = +6 dB over normal,
   `--initial-volume=50` (~-4 dB). AVRCP volume now tracks.
7. **Stutter.** UART at 115200 (DTS `max-speed` fix above)
   plus small PCM buffering. Fix: 921600 baud,
   `--pcm-buffer-time=500000 --pcm-period-time=100000`,
   `--io-rt-priority=5`. User confirmed normal playback.

## Operation

```sh
/usr/local/bin/bluez-service start|stop|status
# logs: /tmp/bluetoothd.log /tmp/bluealsad.log
#       /tmp/bluealsa-aplay.log /tmp/bluetoothctl.log
```

Pairing state lives in `/var/lib/bluetooth` (NFS rootfs).
Name shown to peers: `xiaoya`.

## Not done yet

- **No autostart**: `bluez-service` is started manually;
  reboot does not bring Bluetooth up. Wire into init and
  point the web UI Bluetooth button at `bluez-service`
  (it still calls the stock `bt_demo` path in xiaoya-ai).
- No Bluetooth LED state indication.
- Binaries (`lib/bluez/root/`, 24 MB) are only in the NFS
  rootfs, not in the packaged system image; formal image
  must include them (and the defconfig rebuild path).
- AAC/Opus disabled due to the bluealsad crash (item 5);
  re-enable only after root-causing with a fixed build.
- iPhone playback not yet user-verified (desktop verified;
  SBC is supported by iPhone, forget/re-pair first if the
  stale bond from the btopen era remains).

## Chip power-off when Bluetooth is off (2026-12-12)

Killing bluetoothd leaves hci0 DOWN but BT_REG_ON
(GPIOX_21, gpio-68) high: mainline `hci_uart_close`
only flushes, `bcm_close` (set_power false) runs only
on serdev remove. rfkill block also does not drop the
GPIO (measured out hi). So the BT core stayed powered
while the web switch was off.

Fix in `bluez-service`:

- stop: kill daemons, unbind `hci_uart_bcm` serdev
  (`/sys/bus/serial/drivers/hci_uart_bcm/unbind`), then
  hold gpio68 low with `bt-power-off hold` (source
  `rootfs/bluez/btreg.c`, static binary in NFS rootfs
  `/usr/local/bin/bt-power-off`). Holding is required:
  after unbind the pin is released and floats high
  (measured gpio68=1 as input).
- start: kill the holder, rebind serdev, wait for
  hci0, rfkill-unblock, then start daemons as before.
  Patchram reloads on each start (a few seconds).

Verified on device: start brings controller `xiaoya`
back (patchram + A2DP endpoints), stop leaves no
hci0/rfkill and gpio-68 `out lo` held by bt-power-off.

Note: WiFi ping loss (7-20% to gateway/NUC/desktop)
persisted with BT fully powered off, and with WiFi
power save set off via nl80211. Music stutter is
therefore not (only) BT coexistence; WiFi path itself
(signal/AP/brcmfmac) still needs investigation.
