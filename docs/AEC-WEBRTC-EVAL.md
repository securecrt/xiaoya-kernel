# WebRTC AEC3 交叉构建体积评估（2026-12-11）

> 状态：**只保留构建体积/依赖/CPU 数据，替代结论暂停**——等
> SpeexDSP 单通道重测基线出来后再下结论。本文不做效果判断。

场景同 `AEC-EVAL.md`：A113X Cortex-A53 四核 / 256MB，NFS rootfs
（vendor glibc 2.23、无 libstdc++），xiaoya-frontend 自带 bundle
（工具链 glibc + libstdc++，rpath 指向 `/usr/local/lib/wake/`）。
本次实际交叉编译了 webrtc-audio-processing，未动 xiaoya-frontend。

## 构建事实

- 源码：webrtc-audio-processing **2.1** 官方 tarball
  （freedesktop.org/software/pulseaudio/webrtc-audio-processing/，
  sha256 `ae930282…f9f9fe`，脚本内校验）。GitLab 仓库页需登录，
  走发布 tarball 即可。
- 依赖：abseil-cpp **20240722.0**，由源码自带 meson wrap
  （wrapdb）自动拉取，无需系统 abseil；要求 `absl >= 20240722`。
  注意更新的 abseil（>=20250814）与 2.1 有已知不兼容，锁定 wrap 版。
- 工具链：现有 Buildroot GCC 14.3.0（`toolchain/current`），
  C++17，meson 1.12.1（桌面无系统 meson，用 venv 装，见脚本）。
- 参数：`--buildtype=minsize -Ddebug=false -Db_ndebug=true
  -mcpu=cortex-a53`，aarch64 下 NEON 路径自动开启
  （`WEBRTC_HAS_NEON`）。交叉编译一次通过，无补丁；
  每变体 426 个目标、32 线程约 7–9 秒。
- 坑：不加 `-Ddebug=false` 时默认带调试信息，主 `.a` 膨胀到
  76MB、`run-offline` 17MB；关掉后见下表。
- host 构建（x86_64 GCC 16.2）需 `-Dcpp_args="-include cstdint"`
  绕 `rtc_base/trace_event.h` 缺 `<cstdint>`；交叉 GCC 14 无此问题。

可复现：`rootfs/aec-webrtc/build-aec-webrtc.sh`
（下载校验 → 静态/静态+LTO/shared 三变体 → 链接测试程序量体积），
构建树在 `/tmp/aec-webrtc/`，交叉文件与测试源码同目录。

## 体积（aarch64，-Os，strip 后）

| 产物 | 大小 | text |
|---|---|---|
| `libwebrtc-audio-processing-2.a`（文件） | 5,234,190 B | 1,053,436 B |
| 全部静态库 text 合计（含 abseil 约 583KB、common_audio/rtc_base/api 等约 192KB） | — | 1,828,141 B |
| 测试程序静态链接，无 gc-sections | 584,024 B | 571,319 B |
| 测试程序静态链接，`--gc-sections` | 465,112 B | 456,615 B |
| 测试程序静态链接，LTO + `--gc-sections` | **366,808 B** | 359,063 B |
| shared `libwebrtc-audio-processing-2.so.1` | 931,880 B | 906,520 B |
| 空 C++ 程序基线（对照） | 6,048 B | 1,597 B |

注：abseil 的 `.a` 是 thin archive，文件大小无意义，上表用
`size` 的 text 合计。测试程序含合成信号 harness（数 KB），
故 **AEC3 静态链接进现有二进制的边际增量约 361KB（LTO+gc）
到 459KB（仅 gc）**。对照 SpeexDSP 裁剪版增量约 70KB，
即约 5–6.5 倍。shared 版把 abseil 静态吃进 `.so` 内，
无 absl 运行时依赖，但体积大于静态 gc 版（导出符号 +
全模块保留），单进程使用不划算。

## 运行时依赖

静态链接版 `NEEDED` 仅 `libstdc++.so.6 / libm.so.6 /
libgcc_s.so.1 / libc.so.6`（+ ld-linux），与 xiaoya-frontend 现有
bundle 完全重合——**链进 xiaoya-frontend 时新增运行时依赖为零**，
bundle 里已有 libstdc++.so.6（3,158,528 B，strip 后
2,386,912 B）与工具链 glibc。若做独立进程，复用同一 bundle
rpath 即可；若 `-static-libstdc++ -static-libgcc` 自带，
测试程序涨到 1,010,264 B（比 gc 版 +545KB），无必要。

## CPU（host 实测 + A53 估算方法）

host（i9-14900K，单线程，16kHz 单声道，280s 音频计时，
含每 14s 重建 APM 的开销）：

- AEC3 only：232x 实时，单核 **0.43%**
- AEC3 + NS + HPF：210x 实时，单核 **0.48%**

A53 估算方法（非实测）：频率比约 4–5 倍（host 最高 6.0GHz
vs A53 约 1.2–1.5GHz）× IPC 差约 2–3 倍 ⇒ 慢 8–15 倍，
折算单核约 **3.5–6.5%（AEC3 only）/ 4–7%（+NS+HPF）**。
不确定项：host 走 AVX2、A53 走 NEON，指令集收益不同；
内存带宽与缓存差距未计。真机验证法：在音箱上跑同一
`aec3-test.cpp` 交叉版（或等效循环），用 `/proc/<pid>/stat`
utime 除以音频时长，绑单核测。

内存：host 测试进程 maxrss 8.9MB（含信号缓冲，未隔离 APM
状态本身）；静态 text 约 0.36MB。APM 状态占用待真机用
`/proc/<pid>/status` 前后差隔离量测，本文不报假数字。

## 接口差异（集成时注意）

- APM 帧长固定 **10ms**（16kHz = 160 采样），Speex 现为 20ms；
  需在采集环上切帧，参考信号走 `ProcessReverseStream`、
  麦克风走 `ProcessStream`，顺序与时序由调用方保证。
- 配置走 `AudioProcessing::Config`（echo_canceller.enabled、
  mobile_mode=false 即 AEC3；NS/HPF/AGC 可独立开关）。

## 待定

- 效果结论（ERLE/双讲/是否替代 SpeexDSP）：等单通道重测
  基线，本文不下判断。
- 真机 CPU/内存实测、与 xiaoya-frontend 的集成方式（静态链入
  vs 独立进程）随结论一并定。
