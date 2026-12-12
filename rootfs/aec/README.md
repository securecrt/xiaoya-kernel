# AEC: trimmed SpeexDSP (echo + preprocess)

Static aarch64 `libspeexdsp.a` for the speaker, built from
official SpeexDSP 1.2.1 (Xiph, BSD-3-Clause, see
`COPYING.speexdsp`). Evaluation vs WebRTC APM: `../../AEC-EVAL.md`.
Nothing here is deployed to the speaker or the live NFS rootfs yet.

## Files

- `libspeexdsp.a` — aarch64 static, 66,484 bytes, text 35,470
  bytes. Only echo + preprocess objects: `mdf.o preprocess.o
  fftwrap.o filterbank.o smallft.o` (floating-point, smallft FFT).
  Excluded: jitter, resampler, buffer, decorrelator
  (`speex_decorrelate*` is NOT in the lib).
- `include/speex/` — `speex_echo.h`, `speex_preprocess.h`,
  `speexdsp_types.h`, `speexdsp_config_types.h`.
- `build-aec.sh` — reproducible build (downloads + sha256-checks
  the tarball if missing, cross-builds, host-builds, runs test).
- `aec-test.c` — host synthetic-echo test (see below).
- `speexdsp-1.2.1.tar.gz` — official source tarball
  (ftp.osuosl.org/pub/xiph/releases/speex/, sha256
  8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d).

## Build + test

```sh
./build-aec.sh        # on the desktop; cross + host + aec-test
./build-host/aec-test # rerun the synthetic test alone
```

Host test (x86_64, same sources): 16 kHz, 20 ms frames, 200 ms
tail, synthetic echo = far-end delayed 32 ms at gain 0.35 plus
0.12/0.05 room taps. Steady-state ERLE 56.2 dB echo-only,
65.5 dB with preprocess; double-talk near-end correlation 0.93
(at 20 ms preprocess latency), level ratio 0.90. Synthetic
linear echo is an upper bound — real speaker/mic ERLE will be
far lower; measure on hardware before tuning.

## Link + use

```sh
aarch64-buildroot-linux-gnu-gcc -O2 -static -Wl,--gc-sections \
    -Irootfs/aec/include app.c rootfs/aec/libspeexdsp.a -lm
```

```c
SpeexEchoState *echo = speex_echo_state_init(320, 3200); /* 20ms frame, 200ms tail @16k */
int rate = 16000;
speex_echo_ctl(echo, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
SpeexPreprocessState *pre = speex_preprocess_state_init(320, 16000);
speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_ECHO_STATE, echo);
/* per 20 ms frame: mic = PDM hw:0,3 -> int16 mono,
 * ref = loopback hw:0,4 -> int16 mono, time-aligned */
speex_echo_cancellation(echo, mic, ref, out);
speex_preprocess_run(pre, out);   /* denoise + residual echo; adds ~20 ms latency */
```

Integration notes:

- Bulk delay (loopback -> DAC/amp -> air -> PDM) must fall
  inside the tail. Measure it, then delay/advance the reference
  so the bulk delay sits near the start of the tail; that lets
  the tail shrink (less CPU, faster convergence).
- Reference and mic should share a clock or drift will walk the
  echo out of the tail over minutes; watch for it in long
  playback (resampler was trimmed out — re-add if needed).
- Keep levels below clipping on both paths; amp/speaker
  nonlinearity is what limits real ERLE, not the filter.
- Start with preprocess denoise on, AGC off, default
  echo_suppress (-40 dB / -15 dB active); tune on hardware.
  Preprocess can eat near-end/music — A/B it for wake-word use.
