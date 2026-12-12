# Kernel patches (base: linux-7.3.8)
Apply in order on a pristine tree: `for p in patches/0*.patch; do patch -p1 -d src/linux-7.3.8 < $p; done`
- 0001 board DTS axg_s420_v1 (Rokid Mini / A113X), amlogic-dt-id aligned with stock
- 0002 AD82584F amp codec (stock register tables, invert=1 volume)
- 0003 Meson NAND stock format (BCH8 step512, scrambler off, marker OOB[0])
- 0004 meson-gx-mmc core-clock-phase DT property (stock 270deg, fixes SDIO DAT sampling)
- 0005 meson_saradc BL30 lock order (vendor handshake), sample timeout/retry
