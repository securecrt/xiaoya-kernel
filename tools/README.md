# tools

- auto-cycle.sh — 自主闭环：传镜像 -> self-flash recovery(mtd3) 回读 ->
  重启连发 Ctrl-C 进 U-Boot -> imgread dtb/kernel + bootm -> SSH 验证。
  用法：tools/auto-cycle.sh [image]（默认 /tmp/boot-mainline.img）；
  AMP_TEST=1 附带低音量 amp-test；TMUX_SESSION/SPEAKER_IP 可覆盖。
  前提：tmux session 0 里 minicom 接串口、音箱主线 SSH 可达。
  护栏与细节见 ../BUILD.md §4。
