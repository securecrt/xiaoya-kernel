# AEC 评估：SpeexDSP vs WebRTC APM（2026-12-11）

场景：A113X / 256MB，主线 NFS rootfs，PDM `hw:0,3` 4ch S32_LE
16kHz，loopback 参考 `hw:0,4`，功放 `hw:0,2`。需求是播放时
唤醒/打断（barge-in）与对话去回声，单声道 AEC（4ch 先选路/
波束再消回声）足够起步。

## 结论

**先上 SpeexDSP。** 已交叉编译裁剪版静态库并通过 host 合成
回声测试（`rootfs/aec/`，见其 README）。WebRTC APM（AEC3）
效果上限更高，但体积、依赖、交叉编译成本都高一个量级；
等真机实测 Speex ERLE/双讲不够用再换，接口层（mic+ref→out）
保持一致即可平滑替换。

## 对比

| | SpeexDSP 1.2.1（echo+preprocess） | WebRTC APM（webrtc-audio-processing 2.1 / AEC3） |
|---|---|---|
| 体积 | 裁剪 `.a` 66,484 B，text 35,470 B；静态链接增量约 70KB（strip 后实测）。全量 `.a` 117,422 B（text 54,927 B） | aarch64 发行包安装体积约 1.5MiB（1.x，含 coding 库），x86_64 2.1 约 1.2MB；另加 abseil-cpp + libstdc++，静态链接更大 |
| CPU | host 实测：28s 音频（两种配置）0.09s 处理完，>300x 实时（x86_64，含信号合成）。A53 @16k/20ms 帧/200ms 尾预计个位数 % 单核，待真机实测 | AEC3+NS+AGC 全链更重，为 48k 多频带设计，16k 下预计数倍于 Speex；无实测，不报假数字 |
| 内存 | 状态几十 KB 量级（随尾长涨） | MB 量级（C++ 对象 + abseil） |
| 交叉编译 | 纯 C、零依赖（仅 libm），autotools 生成 config 后手选 5 个 .c 即可，本次一次通过 | C++17 + Meson/Ninja 交叉文件，需先交叉编译 abseil-cpp；走上游 WebRTC 则是 GN/depot_tools 全家桶 |
| 许可证 | BSD-3-Clause（`rootfs/aec/COPYING.speexdsp`） | BSD-3-Clause + 专利授权；abseil-cpp 为 Apache-2.0。两者都可闭源分发 |
| 效果 | MDF 自适应滤波 + preprocess 残余回声抑制；对延迟对齐、时钟漂移、功放非线性较敏感，双讲/音乐易伤近端 | AEC3 自带延迟估计、非线性残余抑制、双讲保护明显更好，音乐回声也更稳 |
| 维护 | 1.2.1（2022）后更新慢，但算法冻结、行为可预测 | 活跃维护，API/依赖版本变动需跟 |

## 本次落地（rootfs/aec/）

- 源码：官方 tarball `speexdsp-1.2.1.tar.gz`
  （ftp.osuosl.org/pub/xiph/releases/speex/，sha256
  `8c777343…54d3d`，构建脚本内校验）。
- 裁剪：上游无模块级 configure 开关，故
  `--disable-examples --disable-shared --enable-static
  --with-fft=smallft`（浮点）生成配置后只编译
  `mdf.c preprocess.c fftwrap.c filterbank.c smallft.c`；
  排除 jitter/resample/buffer/scal（decorrelator 不在库内）。
- 产物：`libspeexdsp.a`（aarch64，66,484 B）+
  `include/speex/{speex_echo,speex_preprocess,speexdsp_types,speexdsp_config_types}.h`；
  交叉静态链接冒烟通过（strip 后 aarch64 ELF）。
- 可复现：`rootfs/aec/build-aec.sh`（下载校验→交叉→host→跑测试）。

## Host 合成测试（aec-test.c，x86_64 同源码）

16kHz、20ms 帧、200ms 尾；远端为调制低通噪声，回声 = 延迟
32ms × 0.35 + 0.12/0.05 两抽头房间尾 + 低通染色。

- ERLE echo-only：**56.2 dB**（10s 远端单讲最后 3s 稳态）
- ERLE echo+preprocess：**65.5 dB**（残余压到 int16 量化底附近）
- 双讲：近端相关 **0.93**（preprocess 引入 20ms 延迟后对齐），
  电平比 0.90，近端基本保留。

注意：合成回声是线性时不变的，56dB 是上限不是预期。真机受
功放/喇叭非线性、PDM 噪声、时钟漂移限制，ERLE 大概率落在
十几到二十几 dB，需上机实测后定尾长与 preprocess 参数。

## 上机前待办（未动音箱）

1. 测 loopback→mic 实际延迟，参考信号对齐到尾部前端，
   尾长先 1600–3200（100–200ms）试。
2. 长时间播放看时钟漂移是否把回声走出尾部；需要时把
   resample.c 加回库做漂移补偿。
3. A/B preprocess 开/关对唤醒词的影响（残余抑制可能吃近端）。
4. 若真机 ERLE <15dB 或双讲不可用，再评估 WebRTC APM 交叉编译。
