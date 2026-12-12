# mic-vad demo (2026-12-11)

Resident PDM capture + energy VAD + LED ring, mainline NFS rootfs.

- `mic-vad.c` -> static aarch64 `overlay/usr/local/bin/mic-vad`
  (direct ALSA PCM ioctl on /dev/snd/pcmC0D3c = hw:0,3, 4ch
  S32_LE 16 kHz; no libasound/vendor-glibc dependency).
  `--stdin` reads raw S32_LE 4ch 16k instead (arecord pipe/tests).
- Rebuild+deploy: `./build-mic-vad.sh` (overlay + live rootfs).
- Service: `mic-vad-service start|stop|restart|status|log`,
  auto-started by rootfs /sbin/init (background, supervisor
  respawn every 2 s, log /tmp/mic-vad.log). Owns hw:0,3 while
  running: stop it before mic-test. Env: MIC_VAD_STATS (default
  10 s), MIC_VAD_ARGS (extra daemon args).
- VAD: 20 ms frames, ~50 Hz DC-block, RMS dBFS over 4 mics.
  0.5 s settling discard + 1 s min-tracking floor calibration +
  0.5 s LED-on calibration. Threshold clamp(floor+12, -64, -26)
  dBFS, onset 3 frames, hangover 500 ms below end threshold.
  LED speech=160 idle=0 restore=12 (all 36 channels).
- Measured 2026-12-11 night: quiet floor about -78 dBFS
  (LED off), frame max <= -68.5 dBFS, 50 s zero false events at
  thr -64. Headset (Plantronics C320-M beside speaker, pw-play
  volume 0.5) AM-tone bursts peak -24/-16/-10 dBFS: only the
  loudest crossed the old thr -52 (mic RMS about -51); at
  thr about -59 the -16/-10 bursts gave clean separate events
  (2.3 s each), -24 did not trigger. Ambient later rose
  (parallel acoustic work in the room) and floor adapted up.
- LED coupling (important): ring at 160 raises mic floor
  -79 -> -67.5 dBFS (+11.5 dB, steady); even idle 12 raises it
  about 5 dB. Without compensation the LED keeps its own VAD
  triggered forever. Daemon therefore measures LED-on floor at
  startup and raises the speech-end threshold by that offset.
- Cost: VmRSS 620 kB, VmSize 888 kB, about 0.7% of one core
  over 30 s (utime+stime; capture kernel time dominates),
  xruns 0 throughout.
