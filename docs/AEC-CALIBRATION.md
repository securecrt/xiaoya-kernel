# AEC 标定记录

状态：模板，待 2026-12-11 白天用户上班后实测填写。
背景：SpeexDSP 已集成 xiaoya-frontend；music@170 ERLE 约 13.7dB（2.6s 窗），
140 回声贴底噪无法隔离 daemon 相干丢失（ref 相关 0.32 vs arecord 1.0、
lag 约 49ms）。方法见 WAKE-IPC-AEC.md、AEC-EVAL.md，构建见 BUILD.md §6。
护栏：音量从 130 起步、短时、宁小勿大；Master 标尺 120–220，0=静音。

## 环境（每次标定先填）
- 日期/时间：
- 内核镜像 sha256：
- xiaoya-frontend 版本/参数（tail、ref-gain、aec-gain、ref-delay）：
- Master 音量：
- 耳机位置/台式机麦克风位置（相对声压对照）：
- 背景噪声 RMS：

## 测量表

| # | 场景 | Master | ref RMS | raw RMS | clean RMS | ERLE win/cum | lag(样本) | 相关 | 误唤醒 | 备注 |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 音乐播放（sodam） | 170 | | | | | | | | |
| 2 | 音乐播放 | 140 | | | | | | | | |
| 3 | TTS 语音播放 | 170 | | | | | | | | |
| 4 | 播放中耳机贴麦「小雅小雅」 | 170 | | | | | | 检出/漏检 | | barge-in |
| 5 | 关 AEC（--no-aec）播放 | 170 | | | | — | | | 自触发次数 | 对照组 |
| 6 | 静默/环境声 3 分钟 | — | | | | | | | | 零误报为过 |

## 相干性隔离（daemon vs arecord）
- [ ] arecord 双轨（hw:0,3 + hw:0,4 loopback）离线 Wiener ERLE：____ dB，相关 ____
- [ ] xiaoya-frontend --aec-dump 三轨（raw/ref/clean）离线 ERLE：____ dB，相关 ____，lag ____
- [ ] refcap J 模式（daemon 读法）对照：相关 ____
- 结论（相干丢失在读法/period/负载哪一层）：

## 参数定版
- ref-delay-ms 定版值及依据：
- tail 定版值：
- ref-gain/aec-gain 定版值：
- echo_gate 开/关结论（AEC 达标后关 echo_gate 实现全双工）：
- 是否需要 period-paced 采集线程 / WebRTC APM 后备：

## 验收标准
- 正常音量 170 播放音乐时耳机贴麦唤醒检出；
- 播放中零自触发误唤醒（关 AEC 对照组应能自触发，证明测试有效）；
- ERLE 可重复（同条件三次偏差 <3dB），不看单次日志。

## 2026-12-11 上午重新标定（旧数据作废）
**作废声明**：2026-12-11 凌晨以前的 AEC 数据（ERLE 13.7dB、0.5–0.9dB、相干 0.32 等）
全部作废。原因：AD82584F 控件 invert 写反，播放音量标尺错误（Master 数值与实际
增益反向），声压条件不可比。以下为 invert 修复后（120–220 原厂标尺）从零基线。

### 基线（noise5-48.wav 循环，xiaoya-frontend dump 三轨）
| Master | ref RMS | raw RMS | clean RMS | ERLE | lag | 宽带相关 |
|---|---|---|---|---|---|---|
| 120 | -25.5 dBFS | -65.2 | -65.4 | 0.2 dB | — | -0.01（回声贴底噪） |
| 170 | -25.5 dBFS | -61.0 | -62.0 | 1.0 dB | -760 样本（-47.5ms，逐秒稳定） | -0.11 |
- ref（loopback）电平与 Master 无关，恒 -25.5 dBFS，符合数字参考预期。
- 220 未测：用户当日在旁、音量上限 170。
- 台式机麦克风相对声压录音 /tmp/aec-desktop-{120,170}.wav，环境声污染
  （120 均值反高于 170），不作定版数据，仅留档。

### 相干性隔离
- arecord 双轨（hw:0,3 四麦 16k + hw:0,4 loopback 48k，Master170 噪声）：
  单麦宽带相关 0.25–0.31，lag 约 -845 样本；频带相关 500–1000Hz 0.87、
  100–500Hz -0.57、1–2kHz 0.49、2–4kHz 0.35、4–8kHz -0.52（相位随频率翻转）。
- daemon dump 宽带相关 -0.11、Welch 相干近零；离线 Speex 回放 dump
  shift -1600..1600、增益组合扫描 ERLE 最高仅 0.65 dB。
- loopback ref 与源文件 FFT 互相关强匹配（ref 本身没错位/没串槽）。

### 参数扫描（Master170 噪声 10s，ERLE win）
- 默认（tail200/ref-delay0/增益0）：0.9 dB
- ref-delay +44/-44/+90/-90/-120ms：0.4–0.6 dB
- tail 100/400ms：0.7/0.5 dB
- aec-gain +24/+36dB、ref-gain -12/-6dB 组合：0.5–0.6 dB
结论：SpeexDSP 参数层无可调空间，瓶颈在回声路径相干性
（扬声器/腔体非线性 + 相位随频率翻转），不是对齐/增益/tail。

### 边放边唤醒 / 自触发
- Master170 噪声播放中耳麦贴麦放真人「小雅小雅」：漏检（wakes=0），
  噪声掩蔽 + AEC 仅约 1dB，不达标。
- 播放中零自触发误唤醒（噪声/语音样本均 wakes=0）；关 AEC 对照
  同样零自触发——echo_gate 半双工必须保留，不能靠 AEC 全双工。

### 定版与下一步
- 参数保持默认：tail=200ms、ref-delay=0、ref/aec gain=0dB、preprocess 开。
- AEC 现状定位：约 1dB 抑制，聊胜于无；唤醒打断靠 echo_gate + 队列代号。
- 下一步候选：WebRTC APM/AEC3 评估（非线性残差抑制更强）；
  或原厂 turen 只读对照其 AEC 参数/前端处理。220 声压基线待用户不在旁补。

## 2026-12-11 干净隔离三点验证（130/170/210，宽带素材）
- 计划见 AEC-TEST-PLAN.md；脚本 tools/aec-sweep/sweep.py，输出
  tools/aec-sweep/out-20261211-092111/curve.csv。
- 作废记录：首轮素材 /tmp/music-loop48.raw 实为 440Hz 正弦，
  ERLE 40dB+ 为窄带假象，整轮作废；脚本已加素材频谱校验
  （主频能量占比 <5%）防复发。宽带素材 material-broadband48.raw
  sha256 69838fd4…，粉红噪声 AM 门控，RMS -21.6dBFS。
- 静默基线：desktop -72.8dBFS，ref 全静；每档两次、音量读回、
  无削波、ref 重复块率 0、desktop 两次差 ≤0.1dB。
- 结果（tail200+pre，两次）：130 mic-76.3/desktop-72.8 ERLE~4.3
  （回声低于底噪，数字仅参考）；170 mic-60.4/desktop-64.9
  ERLE 14.6/6.1（r2 mic 电平高 2.7dB 疑环境声，待细化档复核）；
  210 mic-42.1/desktop-36.8 ERLE 32.8/33.3。
- tail 200 > 100 > 64（210 档 32.8/27.7/25.4）；preprocess 开关
  无差异（抑制未生效或残余已低于其门限，待查）；参考按音量缩放
  反而变差（210: 22.5 vs 32.8），不采用 ref 缩放跟随，
  自适应滤波自身适应增益。
- lag 逐轮实测双值 62/761 样本：两 arecord 启动偏移每轮不同，
  必须逐轮互相关对齐；headroom 80–320 样本 ERLE 稳定。

## 2026-12-11 三组 214 点音量-ERLE 曲线（0-255）
- 组1 0步4(64点) out-20261211-093749；组2 2步4到254(64点)
  out-20261211-095539；组3 0步3到255(86点) out-20261211-101356。
  原始录音全保留（449M+449M+601M），final-curve.csv/svg/html 合成图
  三组蓝/橙/绿离散点+台式机声压虚线，live-curve.svg/html 动态版。
- 素材宽带粉红噪声 sha256 69838fd4…；每点8s单次（关键档此前两次
  一致性已验），静默基线 desktop -72.8dBFS，校验全过无作废。
- 曲线（tail200+pre）：0-119 ERLE均值3.0（回声低于底噪，桌面声压
  贴-72.8）；120-169 均值9.1；170-220 均值24.8；221-255 均值27.4，
  峰值228档30.2dB，255档回落18.9（扬声器非线性/削波区）。
  代表点：120→3.4、150→10.3、170→17.8、190→24.0、210→29.0、
  220→29.8、240→28.1。桌面声压 170:-65.8 210:-37.0 255:-15.3 dBFS。
- 波动（滚动中位数残差std）：120-169段0.42dB、170-220段0.83dB、
  221-255段0.92dB；低音量段1.29dB含个别环境声异常点。
- 参数定版：tail200ms、preprocess开（开/关无差异待查抑制生效）、
  ref不做音量缩放（缩放反变差）、lag逐轮互相关对齐 headroom160。
- 阶段二未达标：xiaoya-frontend 内 ERLE 仅0.8dB（210档），ref-delay
  -44/+44/-4/+4ms 均约1dB，daemon参考配对/重复块问题未修，
  echo_gate 保留。下一步修 daemon 参考完整性后复验边放边唤醒。

## 2026-12-11 AEC 上线验证（环掩码 bug 修复后）
- 根因与修复见 TASKS.md 同日节。参数定版不变：tail200ms、preprocess 开、ref-delay 0、增益 0dB、ref 不做音量缩放。
- daemon 实测 vs 214 点拟合曲线：150 稳态 10-11.3（拟合 10.4）、170 稳态 19.7-21.5（拟合 17.5）、190 稳态 28-29.9（拟合 24.3）dB；全程含收敛 170 为 12.7dB。
- echo_gate 暂保留，待 barge-in 真人验证后决定关闭。
