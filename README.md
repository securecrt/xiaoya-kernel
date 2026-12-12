# xiaoya-kernel

Mainline Linux kernel and self-developed audio frontend for the
Ximalaya Xiaoya Mini smart speaker (Amlogic AXG / S420 board).
Stock software is fully replaced: mainline kernel, custom
rootfs, 8-beam superdirective beamforming, per-mic AEC, and
8-lane microWakeWord wake detection.

## Layout

- `build-env.sh`, `package-m1.sh` — build entry points
- `docs/` — design, build, ops, and evaluation notes
- `kernel/` — kernel config baseline
- `patches/` — kernel patches against mainline
- `dts/` — board device tree
- `initramfs/` — initramfs overlay and build script
- `rootfs/` — rootfs overlay, audio frontend, AEC
- `backport-hal/` — HAL shim for the stock audio library
- `mww-train/` — wake-word training pipeline
- `tools/` — test and measurement tools

## Build

See `docs/BUILD.md`. Quick start:

```sh
. ./build-env.sh
./package-m1.sh
```

This builds the kernel Image, modules, initramfs, and DTB,
and packages a boot image under `out/`.
