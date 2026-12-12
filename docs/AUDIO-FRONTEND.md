# 小雅收音前端：目标与架构对比

日期：2026-12-11
状态：目标已由用户拍板，本文是设计与验收依据，不代表各项已达标。

## 1. 目标

实现一套**与原厂一样甚至更好的收音 + 关键词触发系统**。

具体含义：

- 参考原厂 turen 的设置、参数和模块划分，理解它为什么这样做；
- 算法和代码全部自研，不依赖原厂 turen、libr2ssp 等闭源库运行；
- 最低层先搞好：麦克风增益、波束成形、AEC、降噪、AGC、VAD、关键词触发；
- 验收以真人/真实距离为准，耳麦贴麦录音、合成样本、离线概率只能作诊断，不能代替真机远场验收；
- 不用半双工静音、本地关键词匹配等兜底掩盖前端问题。

## 2. 原厂 turen 架构（逆向已知事实）

资料来源：`~/workspace/xiaoya-re/NOTES.md`、原厂 rootfs
`system/workdir_asr_cn/device.xyxy.cfg`、`ctc.xyxy.cfg`、
`word.xiaoyaxiaoya.cfg`。未逆出的参数明确标为未知，不猜。

### 2.1 输入与阵列

| 项目 | 原厂设置 |
|---|---|
| 采样率 / 格式 | 48 kHz，int32 |
| 通道总数 | `mic.num=8` |
| 真实麦克风 | ch0–3，`aec.mics=0,1,2,3` |
| 播放参考 | ch6–7，`ref.mics=6,7`（loopback 参考进 AEC） |
| 每麦前置放大 | ch0–3 各 `mic.big=4.5` 倍（约 +13.1 dB）；ch4–5 为 2.5 倍 |
| 麦克风坐标 | 3 cm 十字阵：(-0.03,0)、(0,-0.03)、(0.03,0)、(0,0.03) 米 |
| 麦克风延时 | `mic.delay` 全 0 |
| 去直流 | `rdc=false` |
| 波束 | `bf.num=8`、`asr.line.num=8`：8 个方向波束/多路 ASR 线；`bf12.1=true` 独立波束 |

注意：原厂坐标是半径 3 cm 的十字阵。我们的通道到物理位置的映射
尚未逐通道实测确认，设计波束时不能把坐标直接当成已验证的通道顺序。

### 2.2 前端模块

`libturen.so` / `libr2ssp.so` 已知模块：

| 模块 | 作用（按命名与配置推断） |
|---|---|
| R2Bf / R2Bf12 | 波束成形；R2Bf12 对应独立波束路径 |
| R2Aec / R2ad1AEC | 回声消除；多路/自适应变体 |
| R2ad2VBF / R2ad2VCS | 自适应波束/语音增强类变体（细节未逆出） |
| r2ns | 噪声抑制 NS |
| R2Vad | 语音活动检测 |
| R2Pickup | 拾音/选路（在多波束结果中选一路送识别） |
| R2WakeWord / R2CtcEngine / R2CrnnEngine | 关键词与 CTC/CRNN 识别 |

已知参数线索：

- `aec.8k.16bit.big=0.1`：AEC 输出一路的增益设置；
- `voip.use.bf=false`、`Voip.doAsrflag=true`：VoIP 路径与唤醒/ASR 路径分开配置；
- 库中存在 `voip.use.Agc`、`compensate.adc.gain` 字符串，说明原厂有
  AGC 与 ADC 增益补偿；但参数不在配置文件中，疑硬编码在库内，
  **尚未抠出**，不得把我们的 AGC 参数说成原厂参数；
- 唤醒完全本地：`triggerconfirm=false`，无云端确认；
- 关键词“晓雅晓雅”有 CRNN 模型、分数阈值、左右静音检查、
  单字时长约束、最大延迟 500 ms 等一整套判定参数；
- CTC 配置含近同音抗误触发表（keyprons margin），说明原厂把
  “小爱/小亚”等近同音误报作为正式设计问题处理。

### 2.3 原厂架构要点

1. **增益分级明确**：每麦先 4.5 倍，再进 AEC/波束/识别，
   不是靠末端一个大增益硬抬。
2. **多波束并行**：8 个方向同时算，拾音选路，而不是单波束追人；
   人在哪个方向都有现成的一路，延迟低、不易锁错。
3. **AEC 用真实播放参考**：ch6–7 loopback 与麦克风同采样域，
   参考对齐在硬件/驱动层就接近。
4. **前端整套串联**：增益 → AEC/波束 → NS → VAD/拾音 → 关键词，
   每一级都为下一级准备合适的电平和信噪比。
5. **判定有完整约束**：分数、时长、静音边界、近同音 margin 一起用，
   不是单阈值。

## 3. 我们现状（2026-12-11 晚）

代码：`rootfs/xiaoya-frontend/xiaoya-frontend.c`、`beam.h`、`agc.h`、
`mww_frontend.c`、`mww_model.c`。主线内核 + 自制 rootfs，
原厂 turen 已整体删除，收音只有 wake-daemon 一条路。

当前链路：

```
PDM 4麦 int32 + loopback参考
  → 每麦 4.5x 前置放大（照原厂 mic.big）
  → 每麦双陷波 2833.33/5666.67Hz Q30（PDM 电气单音，2026-12-11 实测）
  → beam.h 延时求和（默认单自适应；eight=8固定波束+超额能量选路 A/B，播放期冻结）
  → SpeexDSP AEC + preprocess（denoise 开、残余抑制、ref_delay 40ms、tail 100ms）
  → NS 常开：AEC bypass 时独立 Speex preprocess denoise 接管（恰一次，r2ns 等价）
  → 能量 VAD（自适应底噪 + margin，门槛钳制）
  → agc.h 动态增益（目标活跃语音 RMS -26 dBFS，6–42 dB，播放期冻结）
  → microWakeWord 常驻判定（cutoff 0.85，滑窗 5）
  → 可选 sherpa 二级确认（开关默认开，dlopen 懒加载）
  → IPC 音频送 xiaoya-ai / Gemini Live（与 mww 共用 AGC 后 mono）
```

已验证的事实：

- AEC 参考环掩码 bug 修复后，音乐播放 ERLE 稳态约 20 dB 量级，
  全双工成立，`echo_gate` 半双工机制已整体删除；
- 自打断根因之一已定位：Speex preprocess 的 denoise 默认关时
  残余抑制增益恒为 1，`echo_suppress` 参数无效；另有参考未对齐
  （声学延迟约 49 ms）。已改 denoise 开、ref_delay 40 ms、tail 100 ms，
  离线短句 ERLE 明显改善，仍待真人对话复验；
- 波束替代四麦简单均值：均值在远场时延下梳状滤波抵消高频，
  是远场 mww 概率约 0.008 的主因之一；离线合成 SNR 改善约 9 dB；
- AGC 上线后近场检出改善，但离线合成远场证明单纯电平不是远场
  概率低的主因，真远场还有混响/频谱与训练分布不匹配；
- 真人远场仍未达标：蓝牙音响 3 米播用户录音，mww 概率最高约
  0.012–0.043 不唤醒；近距离同一录音概率 0.984 唤醒。
  当前能唤醒部分靠 sherpa 分段独立判定这一临时路径，
  它偏离“mww 唯一判定”的定版架构，去留待用户拍板，
  不能当作已交付的正式架构；
- 手动开始对话后远距离说话曾出现无转写，说明远场对话收音
  （送 Gemini 的电平/信噪比/活动门限）同样未达标。

## 4. 逐模块差距与自研设计

| 模块 | 原厂 | 我们现状 | 差距 | 自研设计 |
|---|---|---|---|---|
| 采样与通道 | 48k int32，8 通道含双参考 | PDM 4 麦 + loopback 参考，内部 16k 处理 | 参考只有一路实际使用；48k→16k 抽取滤波自研 | 保持 16k 处理（mww/Gemini 需求）；参考抽取滤波群延迟计入 ref_delay 并实测对齐；通道映射逐个敲击/遮挡实测后写死进文档 |
| 麦克风增益 | 每麦 4.5x 前置 | 已照加 4.5x | 与 PDM 抽取增益的合成电平未与原厂逐级对照 | 逐级电平表：PDM 原始 → 4.5x → 波束 → AEC → AGC，近/远/播放三种场景实测 RMS/峰值，定版后不凭感觉改 |
| 波束成形 | 8 波束 + 独立波束 + 拾音选路 | 单自适应延时求和波束 | 方向覆盖、锁错、移动说话人、双讲时冻结策略都弱于多波束 | 先把单波束真人远场做稳；再按原厂坐标做 8 方向固定波束 + 能量/相关选路（R2Pickup 等价物），与单波束 A/B 用同一蓝牙 3 米方法验收，胜者定版 |
| AEC | R2Aec 多变体，双参考，输出增益配置 | SpeexDSP 单路，denoise+残余抑制，ref_delay 40ms/tail 100ms | 短句收敛、音量切换重收敛、波束延时变化对滤波器的影响 | AEC 放在波束后但播放期冻结波束转向；参考对齐自动测量（互相关 lag）而非写死；ERLE 按音量档位验收；仍残余再评估每通道 AEC 后波束 |
| 降噪 NS | r2ns 独立模块 | 只有 Speex preprocess denoise/残余抑制 | 稳态噪声、电视/音乐背景下远场信噪比 | 在 AEC 后加自研谱减/维纳类 NS，参数以远场唤醒率与转写率为准调，不以听感调；与 mww 前端噪声估计分工写清，避免双重压特征 |
| AGC | 有 AGC + ADC 增益补偿，参数未抠出 | agc.h 慢速动态增益，目标 -26 dBFS | 增益链顺序曾破坏 AEC（抑制塌到约 1 dB）；远场适应速度/上限待实测 | AGC 只在 AEC 后作用于 mono；播放期冻结增益值本身；近场防削波、远场抬电平分别验收；继续逆向原厂 AGC 常量作参考，抠不出就用实测数据定版并注明 |
| VAD | R2Vad + 唤醒静音边界检查 | 能量 VAD，自适应底噪 + margin | 远场弱语音进不了段；回声残余误起段 | VAD 只作分段/调试，不作唤醒硬门；门槛与底噪估计用远场样本标定；唤醒判定不依赖 VAD 分段切对 |
| 关键词触发 | CTC+CRNN、分数/时长/静音/近同音 margin、本地判定 | microWakeWord 单模型 cutoff 0.85；sherpa 可选确认/临时分段判定 | 远场召回、近同音误报、音乐自触发 | mww 用真实远场样本（蓝牙 3 米采集）+ RIR/衰减/房间噪声增强重训；近同音负样本专项评估；sherpa 只保留用户拍板的角色，不默认双路 |
| 拾音/选路 | R2Pickup 在多波束中选路 | 无（单路 mono） | 多波束落地后缺选路逻辑 | 选路准则：波束能量 + 与参考相关性（避开自家扬声器方向）+ 平滑切换，切换不打断唤醒词 |
| 对话收音 | VoIP 路径独立配置 | 与唤醒共用 AGC 后 mono 送 Gemini | 远场无转写；活动门限可能挡弱语音 | 对话路径电平单独验收：远场说话必须出转写；ActivityGate 门限与 AGC 后电平对齐标定 |

## 5. 验收标准

以下三项是硬门槛，全部真机实测通过才算收音前端达标。
测试方法固定，避免每次换口径：

### 5.1 蓝牙 3 米唤醒

- 方法：蓝牙音响放约 3 米，音量与正常人声相当，电脑播用户
  “小雅小雅”录音多轮；同时记录 mww 概率、触发来源、AGC 增益。
- 通过：mww 本身触发唤醒（不是只靠 sherpa 分段临时路径），
  多轮成功率稳定；近距离不削波、不误触发。
- 补充：1 米 / 5 米、音乐播放背景各测一轮，记录概率分布。

### 5.2 远场转写

- 方法：手动开始对话后，在约 3 米正常音量说话提问。
- 通过：Gemini 出转写并正常回答；不是只有语音段日志、
  没有转写结果。

### 5.3 不自打断

- 方法：唤醒后问天气等需要数秒回答的问题，观察整段回答。
- 通过：回答不被自己的回声打断，转写里不出现把小雅自己的话
  识别成用户说话；日志 ref 活跃期无残余语音段，
  ERLE 窗稳定在 15 dB 以上量级。

### 5.4 误报与负载（达标后补测）

- 近同音词（晓雅/小杨/小亚等）误唤醒率；
- 长时间音乐/电视背景自触发次数；
- idle CPU、内存、xruns 保持现有量级，不以堆算力换效果。

## 6. 推进顺序

1. 增益链定版：逐级电平表 + AGC 在 AEC 后 + 播放冻结，
   先恢复 AEC 抑制稳定（不自打断）。
2. 蓝牙 3 米采集远场样本，mww 重训/微调，3 米唤醒验收。
3. 远场对话转写验收（电平/门限标定）。
4. 8 波束 + 选路与单波束 A/B，胜者定版；NS 视远场数据决定加不加。
5. 近同音/背景误报长测，sherpa 角色由用户最终拍板。

每一步的结论必须带实测数据（概率、ERLE、电平、成功率），
耳麦录音和合成样本只作诊断证据，不作达标证据。

## 7. 原厂—自研模块对应表（2026-12-11 定版）

代码结构与命名按原厂模块对应，算法自研、参数参考原厂。
顺序对齐原厂：增益 → 波束 → AEC → NS → VAD → AGC/归一化 → 唤醒/拾音。

| 原厂模块 | 原厂参数 | 自研对应 | 自研参数 | 状态 |
|---|---|---|---|---|
| mic.big 前置增益 | 每麦 4.5x | xiaoya-frontend.c stage_s16 前置 | 4.5x | 已对齐 |
| R2Bf / R2Bf12 波束 | 8 波束，3cm 十字 | beam.h BEAM_EIGHT / BEAM_SINGLE | 8 固定波束+选路 A/B，默认 single | 已实现待 A/B 定版 |
| R2Pickup 拾音选路 | 多波束选路 | beam.h eight 模式超额能量选路 | 播放期冻结 | 已实现待验证 |
| R2Aec 回声消除 | 双参考 ch6/7 | SpeexDSP AEC+preprocess | denoise 开、ref_delay 40ms、tail 100ms | 已对齐，ERLE 窗 34-38dB |
| r2ns 降噪 | 独立 NS（rasr input_ns 默认关） | NS 常开 Speex denoise（AEC bypass 时接管） | WAKE_NS 开关 | 已补 |
| R2Vad | VAD+静音边界 | 能量 VAD 自适应底噪 | margin/门槛钳制 | 已对齐 |
| AGC | 主路径无连续 AGC：唤醒峰值归一化 0.4FS、钳 [1/300,300]、保持；ASR 前 x2.0；voip limiter 0.9FS | gain.c 一次性归一化（第3步已落地） | 唤醒瞬间 gain=clamp(13107.2/历史峰值,1/300,300) 冻结至下次唤醒，BfOut/IPC/VAD 恒乘；mww feed 固定 +24dB+软膝限幅（离线 far3m prob 1.0、9/9，滑窗峰值归一化 5/9 已否决）；ai 空闲门限固定 2000 RMS（归一化标尺） | 已对齐（ASR x2.0/voip limiter 不适用） |
| R2WakeWord CTC/CRNN | 分数/时长/静音/近同音 margin | microWakeWord + 可选 sherpa 确认 | cutoff 0.85、滑窗 5 | 3 米已验，5 米待攻 |
| VoIP 独立路径 | voip.use.bf=false、limiter | IPC mono 送 Gemini（与唤醒共用 AGC 后） | 活动门限 1400/持续10帧 | 3 米转写已验 |

AGC 逆向定版（2026-12-11）：原厂主路径唤醒时一次性峰值归一化
gain=13107.2/peak（0.4 FS，-7.96 dBFS），钳 [1/300,300]，保持至下次唤醒；
WebRTC AGC（-3 dBFS/压缩9dB/limiter）原厂未启用。

## 8. 原厂处理代码系统逆向（2026-12-11 晚，用户要求先逆向再改）

方法：libturen.so / libr2aec.so / libr2bbf.so / libr2sbbf.so /
libr2ssp.so 全量反汇编（dynsym 保留）+ 配置交叉验证。
地址为各 .so vaddr。标注：已证=反汇编/配置直接坐实；
推断=多证据一致；未知=没找到，不猜。本节纠正前文三处错误：
① 顺序是每麦 AEC 在波束**之前**，不是波束后单路 AEC；
② 降采样 48k→16k 在 AEC 之前，AEC 全程 16kHz；
③ 方向角从 +y 轴计量（**2026-12-11 深夜再纠正：实为 +x 起逆时针，见 §13.1**）。

### 8.1 主管线（已证）

```
HAL 48kHz int32 ×8ch 交织, 480样/声道/10ms
→ R2Turen::process 0x3eab8
→ R2ad1AEC::process 0x47a28
    R2In 0x39540      拆交织, 只取 4麦+2参考=6路, 转float,
                      int32路增益 = mic.big × 1/1024 (0x3983c)
    R2Rdc 0x3af4c     去直流, rdc=false 原厂关
    R2Rs  0x3b4a0     48k→16k, 输出160样/10ms
    R2Aec 0x32178     每麦AEC+每麦Speex预处理 (见8.3)
    R2Ns  0x52e58     第二级NS, ns.type默认-1 原厂关
→ R2AecOut (16kHz float, 160样, 4路 + 播放标志bool)
→ R2ad2VBF::process 0x48c0c
    ├─ 唤醒引擎 R2CtcEngine (engine.type默认0)
    │    └─ R2Bf12::process 0x34574 → r2_sbbf_dobf 8波束
    │       → 8路CTC lines; CRNN引擎同构作二次确认
    ├─ BfOut mono (bf12.1=true 时取引擎选路线,
    │    不建单波束 R2Bf; 乘唤醒增益×bf.out.scale)
    └─ Vad 0x5323c (libztvad, 吃BfOut同源流)
→ R2ad2VCS → R2Codec Opus 16k/27800bps → 云ASR
VoIP分路在 R2Bf12 内部 (见8.5)
```

要点：

- 唤醒是 AecOut 的**并行支路**，8 波束在唤醒引擎内部算，
  不经过单波束；单波束 R2Bf 本机不在主路径（bf12.1=true）。
- 线程：mutithread 默认 true，ad1→aecOutProcess、
  VBF→bfOutProcess 两线程队列接力。
- Pickup（0x3abe8）不是选路：只是 auto/user 两 bool 的
  上传/事件门控，不门控前端 DSP。真正的选线在 sbbf 内部
  MultiBfSelector（见 8.4）。

### 8.2 波束算法（已证为主）

原厂不是时延相加，也不是 WebRTC 非线性波束
（libr2ssp 的 NonlinearBeamformer 未被 libturen 导入，死代码）。
主路径：**频域超指向波束 + 后置滤波 mask**。

- 帧：256 点（16ms）、hop 128（8ms）、50% 重叠；
  每麦去直流、sqrt-Kaiser 窗 β=1.5π、R2C FFT 128 频点
  （62.5Hz–8kHz）。ZBatchBFC::Process libr2bbf 0xca50。
- 权重（InitDrScore 0x10850）：固定扩散噪声协方差的
  超指向/MVDR 形式。导向向量 d_m=(j/√M)·exp(−j2πf(u·p_m)/c)，
  c=343.3；相干矩阵 R=(Γ_sinc+0.01I)/1.01，
  Γ 非对角 sinc(κ·d_ij)；w=R⁻¹d/(dᴴR⁻¹d)，逐频点预计算。
  协方差不随信号估计——固定权重，0.01 对角加载封顶
  白噪声增益。3cm 小阵列低频指向性全靠这个逆矩阵，
  这正是我们时延相加在语音频段分不出方向的根本原因。
- 方向评分与输出权重是两套：评分用普通导向向量功率
  （归一化谱），另有 J0 扩散相干矩阵 ΓJ0 只用于
  定位归一化与后置滤波。sinc 与 J0 两处不一致是
  原厂实现事实，复刻不要"统一"。
- 后置滤波 mask（每方向 ZDr，CalcPostFilterMask 0xecc0）：
  用 ±45° 两邻居方向的理论模板比对实测 scorePow，
  邻居方向能量相对过高时衰减本方向 mask（下限 0.01），
  时间平滑 0.8/0.2、频率平滑 0.4/0.6。这是抗干扰/
  抗自家扬声器的关键一级，我们完全没有。
- 方向网格：72 方向、每 5°、俯仰 0。**§13.1 更正：
  θ 从 +x 轴逆时针计量（u=(cosθ,sinθ)），方向 0→+x
  (mic2)、18→+y(mic3)、36→−x、54→−y**；此前 +y 起的
  读法是 sincosf 参数顺序误读。8 路输出取方向
  {0,9,18,27,36,45,54,63}，每 45°。
- 定位分 SlScore[d]=Σ_k scorePow[d,k] 存 30s 历史环
  （3750 帧×8ms）；历史聚合细节未知。
- mask 频段（§13.1 更正）：InitDrScore 对 mic=4 的对角
  方向集 {5-13,23-31,41-49,59-67} 原地改窄频段字段
  不恢复；8 路输出中对角 beam1/3/5/7 窄（bins1..48）、
  正轴 beam0/2/4/6 宽（bins1..96）。此前"dir<=4 宽、
  其余窄"的实现是错的。

### 8.3 AEC / NS / AGC / VAD（已证）

**AEC：每麦、波束前、双参考联合。**

- r2_aec_create_ns(4, 2, aec.ns.type=0)（0x32104）；
  aec.align 默认 false，不用 libr2aliaec 对齐层。
- 核心 speex_r2_echo_state_init_mc(frame=256, tail=1024,
  nb_mic=4, nb_speakers=2)（libr2aec 0x11f80）：
  Speex MDF 分块频域自适应，帧 16ms、tail 64ms@16k，
  4 麦 × 2 参考联合建模。输入 160 样块内部攒 256。
- 每麦一份 Speex preprocess（256/16k）与 echo state 绑定：
  残余回声抑制 echo_suppress=−40dB、
  echo_suppress_active=−15dB；NS 地板 ns.type=0 → −5dB
  （最温和档；1→−15、2→−25）。
- NLP/去混响/CNG 默认全关，仅 VoIP 连接时开启
  （setNlpMode 由 Bf12 VoIP 边沿触发）。
- 参考静默有直通捷径（跳过 echo_cancellation，
  预处理 aecFlag=0）；置位判据未知。
- 播放检测：逐参考路 mean|ref| > ref.mic.avg.threshold
  （默认 3.0）→ AecOut 播放标志。参考电平门限，
  不是播放器状态回调。

**NS：两级，第二级默认关。**
第一级即上述每麦 Speex 谱抑制（AEC 后、波束前、常开）；
第二级 R2Ns=WebRTC NS（libr2ssp），ns.type 默认 −1 不运行。

**AGC：主路径无连续 AGC。**
- 唤醒成功那一帧，对唤醒历史段求峰值：
  gain=clamp(13107.2/peak, 1/300, 300)，13107.2=0.4FS
  （函数 0x47ea0），存 VBF+0xa0，之后 BfOut 与 VAD 输入
  恒乘此增益，两次唤醒之间冻结。wer.debug=true 时才
  逐帧重算（调试模式，stock 关）。
- WebRTC AGC 只在 librasr 本地 CTC 线内；
  voip.use.Agc 实为 VoIP 路 limiter。均不进唤醒/上行主路。
- 我们现在的连续 AGC（目标 −26dBFS、播放冻结）与原厂
  路线不同，且已实证会破坏 AEC/空闲判定；按原厂改
  一次性峰值归一化是重构的既定方向（待用户最终拍板）。

**VAD：波束后、归一化电平上。**
- libztvad CDNN2 神经 VAD（turen::Vad 0x5323c），
  输入 BfOut 单路 160 样/10ms，已乘唤醒增益——
  固定能量门限能成立的前提就是 0.4FS 归一化。
- 默认 vad.mode=1、min.energy=1000、max.frame=1000(10s)、
  end.frame=150（1.5s 静音 hangover）、pitch 检查关；
  wake.vad.percent=0 唤醒不做 VAD 检查。
- 事件每唤醒词仅一对 Begin/End；Vad.out 端口是死的。

### 8.4 选路（已证参数，状态机细节推断）

MultiBfSelector（libr2sbbf，sbbf 配置文件不存在全走默认）：

- 每路能量 E=sqrt(Σ_{k=3..48}|Y[k]|²/128)（约 250Hz–3kHz），
  平滑 0.5；基线为历史均值钳 [300,57599]；
- 权重 weight=(E−2.25·base)/(thr−2.25·base) 钳 [0.01,0.99]，
  thr 由动态范围 4.5–7.2 与 min.dyna.energy=1000 决定；
- 语音/静音双门限：min.voc 38 帧 ratio 0.5、
  min.sil 63 帧 ratio 0.9；语音段 0.9–10s；
  权重保持 1250 帧=10s。迟滞来自平滑+双门限+长保持，
  不是我们那种单阈值迟滞比（曾设 1dB > 能量差，
  数学上切不动）。
- 相邻通道抑制存在（断言字符串佐证）。

### 8.5 播放期冻结：原厂没有（已证否定）

- 编排层无冻结：播放标志全库仅一处读取（复制到 BfOut），
  不参与任何分支；VAD 不冻结（未链接 VD_Freeze）；
  波束选路/mask/steer 无播放相关分支。
- 抗自唤醒靠叠加：每麦 AEC + 超指向权重 +
  ±45° 后置滤波 + 选路 10s 权重保持 + CTC/CRNN 双确认。
- VoIP 模式只改 AEC 的 NLP/去混响/NS 频带，不改波束；
  voip.use.bf=false，VoIP 取 AecOut 第 0 路过 limiter。
- 结论：我们"播放期冻结波束/AGC"是自创机制，
  且与波束后单路 AEC 叠加正是自打断反复的来源。
  重构后播放期不冻结任何前端状态；AEC 在每麦、
  波束吃已消回声的 4 路，切换方向不改变 AEC 滤波器
  的输入信号定义，自打断的耦合从结构上消失。

### 8.6 我们现有代码的结构问题（对照原厂）

xiaoya-frontend.c 1878 行单文件：采集、陷波、波束、AEC、NS、
VAD、AGC、mww、sherpa、IPC、LED、校准全挤在 main 循环与
全局状态里，beam.h/agc.h 是头文件内实现。耦合方式决定了
"改这里坏那里"：

1. **顺序反了**：我们波束→单路 AEC，原厂每麦 AEC→波束。
   波束方向一变，AEC 输入传递函数就变，滤波器重收敛，
   自打断；原厂结构下不存在这个耦合。
2. **波束算法错代**：时延相加在 3cm 阵列语音频段
   能量差仅 0.03–0.35dB，方向不可分；原厂超指向
   逆矩阵 + 后置滤波才是为小阵列设计的。
3. **连续 AGC 位置与形态都错**：增益链曾作用于 AEC 前
   使抑制塌到 ~1dB；AGC 后电平又喂活动门限/空闲判定，
   环境声放大后会话退不出去。原厂一次性归一化后
   电平定义固定，VAD/门限才有稳定标尺。
4. **状态无所有权**：ref_hold、floor_db、agc、beam.selected、
   aec_engaged 等散落在 main 局部变量与全局，跨模块
   互相读改；env 开关十余个散布各处，组合爆炸无测试覆盖。
5. **帧时钟不统一**：采集 20ms、AEC 帧、mww 特征、
   sherpa 分段、IPC 各按各的节奏，backlog 靠事后补丁。
   原厂全链 10ms/160 样一帧、波束内部 8ms hop，
   节奏在结构里定死。
6. **验证靠真机试**：模块无离线金标测试，改参数只能
   上真机听/看概率，回归不可见。

### 8.7 重构方案（按原厂结构，自研实现）

目录 rootfs/xiaoya-frontend/ 内拆模块，每模块一个 .c/.h、
状态结构体自有、只经帧接口通信，main 只做编排：

```
capture.c   PDM 4麦 + loopback参考采集, 统一10ms帧时钟,
            通道拆分/增益4.5x/48k→16k抽取 (R2In+R2Rs等价)
aec_mc.c    Speex echo_state_init_mc(256帧, tail按实测对齐定,
            4麦×2参考) + 每麦preprocess(残余抑制-40/-15,
            NS地板-5dB); 播放标志=参考mean|ref|门限
beam_freq.c 256/128分帧, sqrt-Kaiser β=1.5π, FFT,
            超指向权重预计算(sinc扩散+0.01加载),
            72方向评分(J0归一化), 8路输出{0,9,...,63},
            ±45°后置滤波mask(0.2/0.6平滑)
selector.c  MultiBfSelector等价: 250Hz-3kHz能量, 0.5平滑,
            动态基线, 双门限, 10s权重保持, 选线输出
vad.c       能量/神经VAD, 输入为归一化后BfOut,
            1.5s hangover, 只作分段不作唤醒硬门
gain.c      唤醒时0.4FS峰值归一化 clamp[1/300,300],
            冻结至下次唤醒; 删除连续AGC
wake.c      mww常驻(吃选路线或8路并行评估后定),
            sherpa角色按用户拍板
ipc.c       与ai的帧/事件协议, 不碰DSP状态
frontend.c  编排: capture→aec_mc→beam_freq→selector
            →gain→vad/wake/ipc; 播放期不冻结任何状态
```

不变式（写进代码与测试，违反即回归）：

- AEC 输入永远是每麦原始（增益后）信号，波束/选路
  变化不改变 AEC 输入定义；
- 增益只在唤醒瞬间更新，VAD/门限标尺恒定；
- 全链单帧时钟 10ms，模块间只传定长帧与显式标志
  （播放标志、选路线号、VAD 位），无共享可变全局；
- 配置收敛为一个 struct + 默认值表（对照原厂 cfg 键），
  env 只作整表覆盖入口，不散布 getenv；
- 每模块离线金标测试：合成平面波 72 方向选路、
  AEC dump 重放 ERLE、mask 公式、归一化增益，
  改模块先跑金标再上真机。

迁移顺序（每步真机验收，不并行改两级）：

1. 拆文件不改行为：现有链路原样搬进模块边界，
   金标测试锁住当前 ERLE/概率基线；
2. AEC 前移：每麦多通道 AEC 替换波束后单路，
   波束暂保留时延相加，验收不自打断+3米唤醒；
3. 连续 AGC 换一次性归一化，验收空闲退出/远场转写（2026-12-11 已实施，见 TASKS 第3步条目；真机验收受环境噪声限制部分未坐实）；
4. 频域超指向波束+后置滤波替换时延相加，
   方向编号按原厂 +y 起角，验收多方向选路+5米；
5. selector 状态机替换能量选路，验收移动说话人/
   音乐背景不自触发。

未知清单（不阻塞重构，边做边逆）：
ref 路增益默认值、aec.out.big 默认、ZAec 直通捷径判据、
SlScore 历史聚合、MultiBfSelector 逐转移条件、
ZDr 窄频段字面行为真机验证、CTC AEC count 窗口、
VAD mode=1 内部构成与能量标度。

## 9. 多线程架构规划（2026-12-11，用户要求先规划再改）

状态：**仅规划，未实施**。等用户拍板后再动代码。
现状（实测/代码核查）：

- 主收音链单线程：capture→aec_mc→beam_freq→selector
  →gain→vad/wake/ipc 全在主循环顺序执行；
- 唯一工作线程是 wake.c 的 sherpa_worker（确认解码）；
- single 模式约 29% 单核，eight 模式 >1 核（含 sherpa）；
- 四核未吃满，但帧长只有 10ms，盲目拆线程的同步
  开销可能大于收益，必须先测量再拆。

### 9.1 设计原则

1. **流水线并行优先于数据并行**：先把采集、DSP、
   唤醒推理拆到不同线程（阶段间天然解耦），
   再考虑波束内部拆分；
2. **有状态模块不拆**：Speex 多通道 AEC 是联合建模，
   4 麦不能拆到 4 线程；selector/VAD/gain 状态机
   顺序执行，本身开销可忽略；
3. **采集永不阻塞**：capture 线程只读 ALSA、配对参考、
   入环形缓冲，任何下游慢都不能反压到采集；
4. **热路径零分配、零锁**：定长帧、预分配环形缓冲、
   SPSC 无锁队列；锁只允许出现在控制面
   （配置变更、sherpa 任务、IPC 命令）；
5. **每阶段有截止时间预算**：10ms 帧周期内，
   DSP 阶段目标 <6ms、唤醒推理可跨帧但队列不积压；
   超时计数进 STATS，不静默丢帧。

### 9.2 线程划分（目标形态）

| 线程 | 职责（原厂对应） | 优先级/绑核（规划） |
|---|---|---|
| T-capture | PDM 4 麦+loopback 参考采集、通道拆分、4.5x 增益、48k→16k（R2In+R2Rs） | 最高，绑核 0 |
| T-dsp | aec_mc（R2Aec 每麦）→beam_freq（R2Bf12 超指向）→selector（MultiBfSelector）→gain（归一化）→vad（R2Vad） | 高，绑核 1 |
| T-wake | mww 前端特征+推理（R2WakeWord 等价） | 中，绑核 2 |
| T-sherpa | sherpa 确认/分段解码（现有 worker） | 低，不绑核 |
| T-ipc | 与 ai 的帧/事件 IPC、状态上报、日志（ipc.c） | 低，绑核 3 |
| worker 池（可选，阶段 2） | beam_freq 72 方向评分、8 路波束计算的数据并行 | 中，核 2/3 共享 |

说明：

- T-dsp 内部保持顺序，模块状态所有权不变，
  与第 8.7 节重构边界一致；
- worker 池只在测量证明 beam_freq 是瓶颈后才加，
  按方向分片（72 方向/8 路输出分给 2 个 worker），
  帧内 barrier 汇合，超时则退回单线程结果路径；
- XNNPACK（mww）与 sherpa 内部线程数须显式钳制为 1，
  防与我们的线程池叠加超订（oversubscription）；
- Go 侧 xiaoya-ai 与 T-ipc/T-sherpa 共享核 3，
  避免与收音热路径抢核。

### 9.3 帧传递与同步

- 帧格式：定长 10ms 帧 + 序号 + 时间戳 + 显式标志
  （播放标志、选路线号、VAD 位、增益值），
  与 8.7 不变式一致，无共享可变全局；
- 通道：capture→dsp、dsp→wake、dsp→ipc 各一条
  SPSC 无锁环形缓冲（预分配，容量如 32 帧=320ms）；
  原子 head/tail + acquire/release 内存序；
- 背压策略分级：capture 入口满则丢最旧帧并计数
  （宁可丢帧不可阻塞采集）；wake 队列满丢最旧
  （唤醒只需最新音频）；ipc 满丢状态类消息、
  事件类（WAKE）走独立小队列保送达；
- 参考帧与麦克风帧在 capture 内配对后同帧传递，
  下游不再做对齐猜测（AEC 漂移重置误触发的教训）；
- 控制面（模式切换、配置、sherpa 开关）走命令队列，
  只在帧边界生效，状态变更有明确所有者线程。

### 9.4 CPU 预算（目标值，实施前先测量校准）

| 阶段 | single 目标 | eight 目标 |
|---|---|---|
| capture+抽取 | <5% 单核 | <5% |
| aec_mc（4 麦×2 参考） | <25% | <25% |
| beam_freq+selector | <15% | <60%（可分片） |
| gain+vad | <2% | <2% |
| mww 推理 | <10% | <10% |
| sherpa | 平时 0，触发时 burst | 同左 |
| ipc+日志 | <5% | <5% |
| **合计** | **<0.7 核** | **<1.2 核** |

- 总负载目标：常态 load <1.5，给 ai/系统/Wi-Fi 留余量；
- 每模块加帧耗时统计（均值/p99/max 进 STATS），
  先测一周基线再定拆分粒度，不凭感觉；
- 功耗/发热：绑核后空闲核可进 idle，
  不为并行而并行。

### 9.5 绑核与调度

- 绑核用 pthread_setaffinity_np，核号写进配置 struct，
  不写死在代码里（对照原厂 cfg 风格）；
- 优先级：先沿用 nice -5（T-capture/T-dsp），
  SCHED_FIFO 只在测量证明调度延迟导致丢帧后才上，
  且必须带看门狗防饿死系统（用户拍板项）；
- Wi-Fi/SDIO 中断亲和性避开核 0/1（查 /proc/irq），
  与 NFS 根文件系统 IO 抖动隔离；
- CPU 调频（schedutil）生效前，预算按当前固定频率测，
  调频落地后复测。

### 9.6 与原厂模块对应（线程所有权）

R2In/R2Rs→T-capture；R2Aec/R2Ns/R2Bf12/
MultiBfSelector/R2Vad/归一化增益→T-dsp；
R2WakeWord→T-wake；确认解码→T-sherpa；
Opus 上行/IPC→T-ipc。模块顺序与第 8.1 节管线一致，
线程化不改变处理顺序与参数。

### 9.7 实施分期（每期验收，不并行改两级）

0. 测量：每模块帧耗时+队列深度统计，锁基线；
1. 流水线拆分：capture/dsp/wake/ipc 四线程，
   验收 xruns=0、唤醒概率与金标一致、负载下降；
2. （按需）beam_freq 数据并行 worker 池，
   验收 eight 模式帧耗时 p99<6ms；
3. 绑核/优先级调优，验收长时负载与温度；
4. 真机声学验收：3 米唤醒/转写/不自打断/多方向。

待用户拍板：默认 single 还是 eight、是否允许
SCHED_FIFO、延迟预算（唤醒总延迟目标）。

## 10. 高频丢失定位与 mask 原厂化（2026-12-11 深夜）

逐级离线频谱（far3m 四通道采集 + 近场平面波合成，>2kHz 能量占比）：
cond ch2 20.0% -> AEC 无预处理 24.8% -> 每麦 preprocess(NS) 16.8%
-> mean 5.6% -> eight+selector 旧 mask 3.3%。近场平面波：
30.5% -> NS 30.5% -> eight+selector 旧 mask 24.2%。

根因：旧 mask 是自创公式对 0-8kHz 逐 bin 计算，高频 template 小、
mask 塌 floor。原厂 mask（libr2bbf Calc_Intf 反汇编坐实）：
per-bin 归一化 score（轴上 4、T_d=1 标度）、template
0.9*Traw+0.1*norm、逐 interferer factor 连乘 + gate、
ZDr 窄频段字面行为（dir>4 只算 bin1..48，3kHz 以上用
2-3kHz 平均扩展）、时间平滑 0.8/0.2、频率前向+后向递归
IIR 0.4/0.6。已照此重写 beam_freq.c mask。

修正后：far3m eight+selector >2kHz 3.3%->4.7%，近场
24.2%->28.3%（单波束转向 30.2%）；mww 离线 far3m
selector 检出帧 247->246@0dB、近场 288->286@6dB。
同时 mww feed 增益 24->6dB（旧 mono 标度遗留，近场
削波；离线检出计数 0-6dB 最好、24dB 最差），BfOut
初始增益与 feed 解耦保持 24dB，默认波束 eight（原厂）。
真人验收后置（家里吵，禁止发声测试）。

## 11. 增益标度全链（2026-12-11 深夜离线逆向，11.6 已实施）

### 11.1 单位先说清（后面所有 dB 差的前提）

原厂内部 float 不是 FS 归一化，也不是 s16 标度，而是
s16 标度的 64 倍（见 11.2 R2In）：同一声学信号，
原厂数值 = 我们 FS float 数值 x 2,097,152（2^21，数值差
+126.43dB，纯单位差、不是声学增益）；原厂数值 /64 =
s16 标度；/2,097,152 = FS float。跨链比较一律先换算到
FS float 再算 dB，直接比原始数值会得出 126dB 的假增益。

### 11.2 原厂逐级（地址均为 libturen.so vaddr，除非注明）

| 级 | 公式/增益 | dB | 证据 |
|---|---|---|---|
| HAL | 48kHz/8ch/int32 容器，read 路径零缩放（pcm_read+memcpy，无移位/增益） | 0 | libmic_array.default.so read_frame 0x12bc；tinyalsa format enum7=32bit（pcm_format_to_bits 0x45e0）；帧 15360B=480x8x4 |
| R2In 麦 | int32 x mic.big/1024，mic.big.0..3=4.5 | 相对 FS float +13.06（4.5x），单位 x64 于 s16 | R2In::process 0x39540，int32 路径 0x39748，常数 0x3a800000=1/1024，fmul 0x39774/0x39794；device.xyxy.cfg |
| R2In 参考 | int32 x 1.0/1024（cfg 无 mic.big.6/7，R2KeyValue::Mic 缺省 1.0，libr2base 0x107e8 fmov s0,#1.0） | 麦/参考相对 +13.06 | 同上 |
| R2Rs 48k->16k | 增益参数 1.0，无包装缩放 | 0（设计值） | libr2aud ZRsMem fa_resample_filter_init gain=1.0（0x109d8）；R2Rs::process 0x3b4a0 无乘法 |
| R2Aec 入/出 | float 直通 Speex fork，无 s16 staging、无钳位；出 x aec.out.big（缺省 1.0，cfg 未覆盖，=1 时跳过乘法） | 0 | R2Aec::process 0x32178，0x32314 读 +1376；libr2aec ZAec_Process 无标量乘除 |
| 二级 NS | ns.type=-1 缺省、cfg 未覆盖，整段跳过（若开：入 x0.05、出 x20，净 0dB） | 0（关） | R2ad1AEC::process 0x47a28，0x47adc 读 +1880 |
| 波束（mask 前） | 导向向量模 1/sqrt(M)=0.5，w=R^-1 d/(d^H R^-1 d)，轴上平面波输出 = 2x 单麦 | +6.02（推导，见下） | 第 8.2 节 d 定义；我们 beam_freq.c 用单位模 a，轴上 =1x |
| mask/selector | mask<=~1 衰减，selector 只选路不缩放 | <=0 | 第 8.2/8.4 节 |
| CTC 唤醒线 | 8 路波束 x 冻结唤醒增益 x ctc.line.in.scale（缺省 2.0，cfg 未覆盖） | 唤醒增益 +6.02 | R2Line::inputFloats 0x3a238：0x3a2b0 读 +1908 与 *scale 相乘；sendFrame2lines 0x4241c：auto.ctc.margin 缺省 -1（+1844，cfg 未覆盖）时 scale 指针 = setAudioScale 存入的唤醒增益（R2VbvCtc+160，0x42600） |
| BfOut | 选中波束 x 唤醒增益 x bf.out.scale（缺省 1.0，cfg 未覆盖） | 唤醒增益 +0 | VBF 0x49600..0x49640 读 +1912；bf.out.scale 缺省证明 0x2ecd4 fmov s0,#1.0、0x2ece8 存 +1912 |
| 唤醒归一化 | gain=clamp(13107.2/历史峰值,1/300,300)，13107.2=0.4x32768，冻结到下次唤醒 | 唤醒词峰值落 0.4 s16FS | 辅助函数 0x47ea0，常数 0x40c999999999999a=13107.2，钳位 1/300..300；唤醒成功存 VBF+160（0x494e8/0x494f8） |
| 云 ASR | BfOut float x 1/32768 -> Opus float，峰值 0.4FS，无 x2 | 0 | R2Codec::process 0x35080，常数 3.0517578125e-05=1/32768（0x35118/0x35138） |
| VoIP 支路 | aec.8k.16bit.big=0.1（cfg 覆盖，缺省 1.0）只在 voipSendData：AGC 开 x0.1 后 limiter 再转 s16；AGC 关 x0.01 后 fcvtzs/strh（回绕钳位）；voip.out.scale 缺省 1.0 | -20 或 -40 | R2Bf12::voipSendData 0x342e0，0x3438c/0x3445c/0x34550 读 +1968；不在主链 |
| 播放检测 | 参考帧 mean|ref| > ref.mic.avg.threshold=3.0（原厂单位） | 相当 FS mean 1.43e-6，约 -116.9dBFS，极灵敏 | R2Aec::process 0x32230..0x3228c 读 +1836 |

未坐实项（不许当结论用）：
- HAL int32 有效位宽/对齐：容器 32bit 已证，PDM/TDM 硬件
  有效位、左/右对齐离线无证据。旁证支持满幅左对齐：
  BF.out tap（30003，预唤醒增益波束 mono/32768，VBF
  0x495ac）探针语音峰值 wire 约 25 -> 原厂单位 819,200
  -> FS 0.391（-8.16dBFS），语音 RMS 30k-122k -> FS
  -36.9..-24.7dBFS，均合理；selector 基线钳 [300,57599]、
  min.dyna.energy=1000 在此标度下也合理（far3m 波束 RMS
  换算约 1051）。若有效位少 k 位，全部绝对门限解释平移
  -6.02k dB，相对增益表不变。
- 波束 +6.02 是由 d 模 0.5 与 MVDR 公式推导，未在
  libr2sbbf 合成段逐指令核对有无额外 0.5；IFFT/OLA
  归一化若另有系数，此项需修正。
- R2Rs 通带增益只证设计参数 1.0，未重构系数实测。
- Speex fork 内部有 s16 标度量级常数（65535、655360、
  2048000 等），MDF 自适应大体功率归一化，但正则/泄漏/
  残差抑制的绝对标度敏感性未逐项追完。包装层 0dB、
  无钳位已证。
- compensate.adc.gain 缺省 1.0（+184）使用点未追；
  唤醒增益初值（首次唤醒前 VBF+160）未证。

### 11.3 我们逐级与 dB 差（换算到 FS float 后比）

| 级 | 我们 | 相对原厂 |
|---|---|---|
| capture 麦 | int32/2^31 x4.5，HP 0.98+双 notch | 0dB（mic.big 相同；HP/notch 为我们额外，通带约 0dB、陷波点深衰） |
| capture 参考 | int32/2^31 x1.0，两路平均，63tap FIR 3:1 抽取（通带约 0dB） | 麦/参考相对同原厂 +13.06；两路平均使相关参考 -0dB、非相关 -3dB，原厂双参考进 AEC 不平均 |
| AEC staging | float x32768 钳 s16（aec_gain/ref_gain 缺省 0dB），出 /32768 反缩放，净 0dB | 名义 0dB，但硬钳位：麦 conditioned 峰值 >1.0（即原始 int32 >-13.06dBFS）即在 AEC 前削波；原厂 float 无此钳。参考钳于 FS |
| 波束轴上 | 单位模导向，轴上 1x | -6.02dB（原厂 2x，推导项） |
| mww feed | mono x6dB + 软膝限幅（膝 0.732FS，斜率 0.1）后钳 s16 | 原厂无此级；原厂 CTC 线 = 波束 x 唤醒增益 x2，唤醒词峰值 0.8 s16FS。mww 是不同模型，不能照搬 CTC 电平（离线检出 0-6dB 最好） |
| BfOut 初值 | 固定 24dB（15.85x），与 feed 解耦 | 原厂 = 唤醒增益 x1.0，初值未证；24dB 是旧 mono 标度遗留 |
| 唤醒归一化 | 0.4/峰值，钳 [1/300,300] | 与原厂等价（13107.2/32768=0.4），0dB 差 |
| IPC 上行 | mono x 冻结增益 x32768 钳 s16 | 与原厂 codec 0.4FS 峰值等价；但初值 24dB 期无软膝、硬钳 |

电平实例（离线 stage3 重放，FS float）：
- far3m selector mono RMS -63.7dBFS、峰值 -45.2dBFS。
  换原厂单位峰值约 11,660（我们 1x 波束）；原厂 2x 波束
  峰值约 23,300，唤醒增益 13107/23300=0.56，CTC 线峰值
  0.8 s16FS。我们 mww feed 后峰值 -39.2dBFS。差约 37dB
  是模型标度差，不是故障本身。
- 近场平面波 selector mono RMS -31.1、峰值 -11.5dBFS；
  feed 6dB 后峰值 -5.5dBFS，未触软膝（0.732=-2.7dB）；
  BfOut 初值 24dB 后峰值 +12.5dBFS，IPC 硬钳削波。
  far3m 初值期峰值 -45.2+24=-21.2dBFS 不削。

### 11.4 频谱逐级（stage3 离线重放复算，512 Hann/hop256，活动帧 ms>1e-8）

far3m（43.52s）：

| 级 | RMS/峰值 dBFS | >2kHz | 质心 |
|---|---|---|---|
| conditioned ch2（AEC 前） | -60.9/-42.9 | 20.9% | 1340Hz |
| AEC 无 preprocess ch2 | -61.7/-43.0 | 24.8% | 1575Hz |
| AEC+preprocess ch2（超指向前） | -65.5/-44.9 | 16.8% | 1250Hz |
| mean | -66.5/-45.6 | 5.6% | 662Hz |
| eight 固定路（mask 后） | -64.1/-47.5 | 12.0% | 892Hz |
| eight+selector | -63.7/-45.2 | 4.7% | 511Hz |
| single 转向 | -63.5/-44.0 | 6.4% | 601Hz |

近场平面波（10s）：

| 级 | RMS/峰值 dBFS | >2kHz | 质心 |
|---|---|---|---|
| conditioned ch2 | -30.5/-10.9 | 30.4% | 1749Hz |
| AEC+preprocess ch2（超指向前） | -30.6/-11.2 | 30.4% | 1749Hz |
| mean | -32.5/-14.0 | 12.6% | 1185Hz |
| eight 固定路（mask 后） | -31.1/-11.5 | 28.2% | 1651Hz |
| eight+selector | -31.1/-11.5 | 28.2% | 1651Hz |
| single 转向 | -30.6/-10.9 | 30.1% | 1733Hz |

读法：远场高频三段流失——preprocess NS 24.8->16.8%、
波束+mask 到固定路 12.0%、selector 选路再到 4.7%
（selector 按 250Hz-3kHz 能量选路，选中的是低频占优路，
不是高频最完整路）；single 6.4% 略好于 selector。
近场全程保留约 28-30%，频谱不是近场问题。

### 11.5 真人近场削波 / mww prob0 双因定位

1. 近场削波（对话/手动会话）：主因 BfOut 初值 24dB。
   近场 mono 峰值 -11.5dBFS 已 +24 -> +12.5dBFS 硬钳；
   真人更近/更大声只会更糟。唤醒后归一化到 0.4FS 不削，
   所以削波集中在首次唤醒前/手动会话。次因 AEC staging
   钳位：真人近场原始峰值若超 -13.06dBFS，麦在 AEC 前
   先削（conditioned 含 4.5x 后 >1.0），波束/mww 拿到
   的已是削波信号，feed 降增益救不回。
2. mww 单直通 prob0：增益+频谱双因，分距离看。
   - 近场：频谱完整（single 30.1%>2kHz、质心 1733Hz），
     prob0 不是频谱因；是电平因——AEC staging 钳位和/或
     feed 软膝压缩（mono 峰值超 -8.7dBFS 时 feed 6dB 后
     触膝 0.732；旧 24dB feed 时近场峰值 +12.5dBFS 深压
     限幅，mel 特征饱和）。平面波重放峰值 -10.9dBFS
     未触膝且离线检出正常，与真人 prob0 的差就是真人
     电平更高这一段。
   - 远场：电平可归一化、频谱补不回。selector 后
     >2kHz 只剩 4.7%、质心 511Hz，抬 feed 增益只抬
     低频噪声与削波风险，离线检出计数 0-6dB 最好、
     24dB 最差与此一致。远场 prob 低是 NS+mask+selector
     三段高频流失因。
   - single 与 eight+selector 频谱差（远 6.4 vs 4.7%、
     近 30.1 vs 28.2%）不足以单独解释 single prob0；
     single 直通若同时吃旧 feed/BfOut 电平，仍归电平因。

### 11.6 照原厂修正方案（2026-12-11 晚用户批准，已实施部署）

1. 单位统一：内部保持 FS float 即可，但每处与原厂常数
   对照必须写明换算（原厂单位 = FS x2,097,152；s16 =
   原厂/64）。selector/VAD 门限已按 FS 重标的，逐项复核
   换算无误（基线 300->FS 1.43e-4 量级对照现 base_min）。
2. AEC staging 去钳：照原厂 float 直通——SpeexDSP s16
   接口下用带余量 staging（如麦/参考同乘 1/8 进 s16、
   出 x8 反缩放，钳位点从 conditioned 1.0 抬到 8.0，
   即原始 -13.06 -> +4.94dBFS，物理上不再削），代价
   量化噪声 +18dB，须离线验证 ERLE/NS 不退化；或换
   float AEC 接口。麦/参考必须同缩放保相对 +13.06。
3. 波束轴上增益对齐：beam 输出 x2（+6.02dB）对齐原厂
   推导值前，先离线核 libr2sbbf 合成段有无额外 0.5，
   并用平面波重放测我们轴上增益实测值；对齐后 selector
   能量门限、唤醒历史峰值、VAD 地板同步平移 6.02dB，
   mww feed 相应 -6dB 保持 mel 电平不变（净 feed 0dB，
   与原厂无 feed 增益一致）。
4. BfOut 初值：24dB 改为与唤醒归一化同语义——初值
   1.0（0dB，原厂 bf.out.scale=1.0 且无初值放大证据），
   手动会话近场峰值 -11.5dBFS 不削、远场偏小但由首次
   唤醒归一化接管；若手动会话远场太小，用历史峰值
   一次性归一化（同唤醒公式）而非常数 24dB。IPC 上行
   加与 wake feed 同形软膝作最后防线（原厂 codec 是
   float 无硬钳，我们 s16 必须有）。
5. mww feed：保持 0-6dB 区间按离线检出+真人距离实测定，
   不照搬原厂 CTC x2/唤醒增益电平（不同模型）；软膝保留。
6. 远场频谱：增益手段无效，单独攻 NS 高频保留
   （preprocess -5dB 地板与原厂一致，查我们 NS 频段/
   增益平滑与原厂差）、mask 高频扩展、selector 选路
   准则是否应兼顾高频完整度。此项与增益修正分开验收。
7. 验证顺序：离线重放（far3m+近场平面波+真人近场录音
   若有）先过电平/频谱/检出计数，再真人 1m/3m/5m 实测；
   不发声测试、不部署，等用户当前测试结束。

#### 11.6 实施结果（2026-12-11 晚，未提交 git）

- AEC 去钳：固定 1/8 staging 离线实测否决——Speex
  preprocess 绝对标度敏感，far3m 重放 mww 检出帧
  （avg5>=0.85）staging 1.0/0.5/0.25/0.125 分别
  148/55/33/0。改增益分档：常态 scale=1.0（远场工作点
  不变，AEC 金标 ERLE/hash 与改前逐位一致），麦峰值将超
  0.9FS 的同一 block 内 scale /4（麦/参考同档、相对
  +13.06dB 不变、输出反缩放），安静 2s 后升档，25dB
  迟滞。合成大电平（麦峰 2.5FS）ERLE 56.7-59.1dB；
  近场平面波 x8（旧链 staging 削波）mww 检出 125->161。
- 波束 x2：BEAM_OUT_GAIN=2（eight/single 谱域、mean 同
  标度），selector 绝对门限同步 x2（base
  [0.0006,0.1152]、min.dyna 0.0020、prime 2e-6），
  VAD 地板开机在新标度校准、唤醒 delta 平移不变。
  far3m 重放 mono RMS -63.7->-57.6、峰值 -45.2->-39.2
  （+6.02dB），选路 sel=6/switches=8 不变。
- BfOut 初值 24dB->1.0（0dB）；手动会话入口（首次唤醒
  前）历史峰值过 VAD floor+margin 才一次性归一化，
  环境峰不泵增益。IPC/feed 软膝改 tanh 渐近（24000/
  32767、0.732/1.0），任意电平不硬钳。
- feed：默认 6->0dB（波束 x2 后等效旧 +6）。离线扫参
  far/near 检出帧：0dB 148/293、3dB 128/294、
  6dB 128/259，定 0dB。
- 验证：run-golden.sh 全过（新 beam hash、selector/gain/
  config 新标度、staging 分档、手动归一化门、软膝断言）；
  部署音箱 10.0.0.111 eight 模式 sha256 2d592ccd…，
  MWW_READY feed=0.0dB、GAIN init=0.0dB、IPC 连上、
  xruns=0、CPU 约 32.5% 单核（旧 32.6%）、load ~0.7。
  未播放。真人 1/3/5m 唤醒与近场 prob 待用户实测。

### 11.7 mww 复查（2026-12-11 晚，真人1米 prob0）
- STATS rms=-53 是瞬时静音帧；语音 win_max=-19.8dBFS，与训练真人样本 RMS -19.2/peak -1.4 对齐，feed=0 电平正确。
- 离线真人样本平面波过 AEC/NS→eight/single/mean→selector：speech RMS -61..-12dB 全 prob=1.0（PCAN 电平不变），NS 开关无差。增益链不是根因，勿再盲调 feed。
- 真机差异：吵闹环境、dir 在 14/55 间跳、sel 2/6 切换，疑 selector/mask 把语音当干扰抑制 + mww frontend 噪声估计被环境声污染。
- 下一步：用户测试时开 capture 录 4ch+mono，离线逐级回放定位；安静环境复测先行。

## 12. 吵闹环境选路跳变离线定位（2026-12-11 深夜，未改产品代码）

方法：真人 user_seg0-3 平面波（beam2 中心 dir18，麦面 RMS
-40dBFS）+ 持续干扰（钢琴式和弦琶音+宽带，2s 先行 prime，
4 段唤醒词间隔 0.6s），干扰方向对侧 dir54 / 侧向 dir36 /
相邻 dir27 / 弥散不相关，SNR +10..-5dB。全链离线回放
capture_condition→aec_mc（静音参考、NS 开）→beam eight→
selector，mono 与 8 路 beam 输出逐段送 mww 模型评分
（2s clip、step 10ms）。harness 在台式机 /tmp/noisy_gen.py、
/tmp/noisy_replay.c（临时文件，未入仓）。

### 12.1 结论：选路乒乓是主因，mask 不是

- clean：switches=1，mono 4 段 prob 0.906/1/1/1，
  固定 beam2 全 1.0（首段差是初始 sel0 切入）。
- 对侧干扰 SNR+10：switches=6、语音段内切换 4 次，
  sel 在 beam2/beam6 间每 0.9s dwell 乒乓（sel_hist
  188/198 帧近对半），mono 相对固定 beam2 -2.4dB，
  mono prob 第 3 段 0.012（beam2=1.0）。SNR+5 同样
  第 3 段 0.000；SNR0 mono 0.957/0.682/0/1。
- 侧向 SNR+5：mono 第 3 段 0.322，beam2 全 1.0。
- 弥散 SNR+10：switches=9，mono prob 1/0.322/0.184/
  0.322；SNR+5 mono 4 段全灭（0.012/0.004/0.184/
  0.184），beam2 全 1.0；SNR0 mono 全灭，beam2
  0.322-0.820，8 路并行取最大 0.682-0.992。
- 8 路并行取最大（原厂 8 CTC lines 的等价判定）在
  上述全部场景 4 段全 1.0（弥散 SNR0 除外，见上）。
  固定正确波束同样全过——语音本身没被前端毁掉，
  是 selector mono 把唤醒词切碎/切到干扰方向。
- mask 消融（harness 强制 mask=1）：对侧/侧向 SNR+5
  switches、mono 损失、prob 格局不变，mask2 均值
  0.92-0.95 本就不是主抑制；弥散 SNR+5 关 mask 后
  mono 损失 -3.8→-1.4dB、sel 稳定到 beam0/2，
  说明 post-mask band_energy 喂 selector 会放大弥散
  噪声下的选路抖动（次因）。mask 本体保留原厂公式，
  不动；要动的是 selector 能量取样点（pre/post-mask
  待与原厂 CalcFrameEnergy 输入对照坐实）。

### 12.2 selector 三个自创点与原厂的差（代码对照）

1. **判定拓扑不同（根本差）**：原厂唤醒是 8 路 CTC
   并行判定（8.1），MultiBfSelector 只选 BfOut mono
   供 ASR/VAD，选错/跳变不影响唤醒判定；我们单
   mww 吃 selector mono（frontend.c wake_feed_mono），
   selector 跳变直接断唤醒词。修 selector 只能缓解，
   拓扑不改，吵闹环境必然复发。
2. **baseline prime/更新是自创的**：我们首个非静音帧
   把 baseline 直接置为该帧能量（selector.c
   sel_primed），且只在 SILENCE 非语音帧更新、非对称
   EMA。后果双向脆弱：安静启动后噪声进来 base 钉在
   地板 0.0006、weight 全饱和 99-100%、candidate 退化
   为能量最大路（干扰方向）；噪声中启动 base 被 prime
   到 0.012-0.072、thr 抬到语音之上，弥散 SNR0 整段
   停在 SILENCE、sel 钉死 beam0 从不选路。原厂是
   历史均值基线钳 [300,57599]（8.4），逐转移条件
   仍未知（未知清单），prime/更新语义须逆
   ProcessFrameEnergy（libr2sbbf 0x5400）坐实，
   不能再自创标定。另 GetVoiceChannels 输出的是
   通道排名数组而非单选，原厂下游按排名取路，
   与我们单 selected 语义不同，逆时一并确认。
3. **VOICE 段内可切路**：我们 VOICE 中 try_switch
   每 0.9s dwell 可切，持续噪声下 silence gate 永不
   触发、状态钉在 VOICE（回放 S/V/H=8/412/0），
   于是严格按 dwell 乒乓。原厂 weight.keep 1250 帧
   =10s 保持的语义（权重冻结还是选路冻结）未坐实；
   若为选路保持，我们的段内切路与原厂相反。

### 12.3 修复架构（主修已实施，见 12.4；辅修 selector 原厂化待逆）

- 主修（照原厂拓扑，已实施）：mww 改 8 路并行判定——8 份
  mel frontend + 8 份模型状态，吃 beam.out8 各路，
  任一路过 cutoff 即触发（可加 sherpa 确认门控误报，
  原厂对应 CTC+CRNN 双确认）。CPU 预算：单路 mww
  增量约 1.9% 单核，8 路约 15% 单核量级，绑核/
  线程划分按第 9 节规划。误报须用负样本+环境声
  评估 max-of-8 的 FA 增量，cutoff 不盲调。
- 辅修（BfOut 质量）：逆 MultiBfSelector 逐转移
  （baseline 历史均值更新条件、weight.keep 语义、
  CalcFrameEnergy 输入是 pre/post-mask、GetVoice
  Channels 排名下游用法），照原厂重写 selector，
  删 prime/非对称 EMA/段内切路等自创标定。
- 验收：本节回放场景 mono/8 路 prob 对照先行，
  再真人吵闹环境（练琴/电视）1/3m 唤醒实测；
  录音回放通过不等于真人通过。


### 12.4 8 路并行判定实施结果（2026-12-11 深夜）

- 实现：eight 模式 8 份 mel frontend + 8 份模型状态并行
  吃 beam.out8，任一路 avg5>=cutoff(0.85) 触发，首过线
  路为触发路（pending/2.5s ignore 共享仲裁）；selector
  mono 只供 BfOut/ASR/VAD/唤醒增益历史。single/mean 保持
  单路吃 mono（WAKE_BEAM_MODE=single 此前误映射 eight，
  已修正并入金标）。sherpa 确认开关语义不变，确认音频
  改用触发路 2s ring（selector mono 正是被选路切碎的
  流，确认它会把故障带回来）；segment fallback 仍判
  selector mono。STATS 加 mww_lanes/mww_trig_lane/
  mww_probs[8]/mww_lane_max[8]/mww_lane_trig[8]，IPC
  STATUS 加 mww_lanes/mww_trigger_lane/mww_probs[8]。
- 离线回放（本节场景全量重跑，产品链 capture->aec_mc->
  beam eight->selector 出 mono/8 路 s16，产品 C mel 前端
  + 模型评分）：连续流产品判定（avg5>=0.85 落段内）
  mono 22/68 -> 8 路 53/68；clean 与 SNR+10/+5 全部
  场景 8 路 4/4（mono 多场景 0-3/4，opp+10 第3段 mono
  max prob 0.0、8 路 1.0）；SNR0 对侧/侧向 4/4、相邻
  3/4、弥散 1/4；SNR-5 仅侧向 3/4、对侧 2/4。2s fresh
  clip 法（12.1 口径）mono 40/68 -> 8 路 66/68（弥散
  SNR0 clip 4/4 而连续流 1/4，差在 frontend 噪声估计
  连续适应，属既有前端行为非选路问题）。段外误触发
  8 路 0 次（mono 3 次）。回放通过不等于真人通过，
  吵闹真人 1/3m 待测；max-of-8 误报增量待环境声长测。
- CPU：host 计时 mel 前端 1680s 音频 0.475s（单路
  0.028% host 核）、模型 0.007ms/infer（x86）；A53 按
  已测单路 mww 增量 1.9% 单核（前端 0.42+模型约1.48）
  推算 8 路约 15.2% 单核、较单路 +13.3 个百分点，
  eight 整进程约 32.5% -> 约 46% 单核（估算，真机
  待测；线程划分按第 9 节规划未实施）。
- 部署：build-xiaoya-frontend.sh -> overlay + NFS rootfs，
  sha256 3cd237187c7040b13d9f6c366ee8030dee6ce95859f3337c7e8fd7a98b48fb16。
  未切音箱模式（原厂 turen 运行中）、未重启服务、未播放；
  下次进主线系统时生效，届时核 MWW_READY lanes=8/8 与
  STATS 每路 prob。run-golden 全过。


## 13. 原厂照抄修正（2026-12-11 深夜，离线逆向+实施）

用户要求直接逆向原厂算法照抄、debug dump 验证、离线为主。
本节记录三处实证修正与真人 dump 回放结果。未部署、未重启
音箱服务、未播放；交叉编译通过，金标全过。

### 13.1 波束方向编号与 mask 频段（已实施）

- libr2bbf InitDrPos（0xd090）72 方向分支：az=d×2π/72、
  方向位置向量 (cos az, sin az, 0)×radius；GetDis_MD
  （0x10270）sincosf 后 u_x=cos(az)·cos(el)、
  u_y=sin(az)·cos(el)。**方位角从 +x 逆时针，u=(cos,sin)**，
  §8 的 +y 读法是 sincosf 参数顺序误读。dir0→+x(mic2)、
  18→+y(mic3)、36→−x、54→−y。自研旧编号与原厂映射
  d_ours=18−d_stock (mod 72)，即整套方向标签镜像。
- mask 频段：InitDrScore（0x10850）逐方向建 ZDr，mic=4
  时 rodata 方向集 {5-13,23-31,41-49,59-67}（四个对角）
  被原地改窄频段字段且不恢复。8 路输出对角 beam1/3/5/7
  窄 bins1..48、正轴 beam0/2/4/6 宽 bins1..96。旧实现
  "dir<=4 宽其余窄"使 7/8 路窄，错误。
- 实施：beam_freq.c build_tables u=(cos,sin)、phasor
  ps 用 cos/pc 用 sin、mask hi 按对角集；golden 平面波
  同步，beam 哈希重测，选路 8/8+切换仍过。
- 真人 dump（/tmp/user1 aec4）回放：8 路 RMS 与旧版精确
  镜像置换（新 beam4 dir36 −34.0dB = 旧 beam6），用户
  声源方位约 177° 落在 beam4，selector 选路方向正确。
  **但 mww prob 不恢复**：离线连续流三声喊话 beam4
  max≈0.012，对角 beam1 0.322（真机流式曾 0.902），
  其余路 ≤0.047，单麦 ≤0.047，增益 ×2/×4/×8 不救
  beam4。结论：方向/mask 照抄解决编号语义，不是真人
  唤醒失败的根因；轴上干净波束谱形与 mww 训练分布
  不匹配、离轴 mask 抑制版反而接近。下一步须拿原厂
  BF.out 同场景音频比谱，或用波束处理后音频增广重训，
  不能盲调增益/cutoff。

### 13.2 AEC 结构照抄（已实施）

标量参数此前已抄对（256 帧、−40/−15/−5、denoise 开、
AGC/VAD 关、麦 4.5x/参考 1.0x；prob start/continue
0.35/0.20、agc_level 8000 本次显式锁定，libr2aec
字面量池 0xcc90/0xcc98 实读）。结构差异本次照抄：

1. **双参考**：原厂 init_mc(256,1024,4,2) 双参考独立
   进联合滤波（ZAec_Malloc 0x11f50、device.cfg
   ref.mics=6,7）；自研旧版 loopback L/R 先平均混单声道。
   现 capture 双路各自 HP+FIR 抽取、交织喂 AEC_REFS=2。
2. **逐麦残余谱**：原厂 preprocess_run(state,buf,mic_idx,
   aecFlag) 按麦取残余；上游 Speex get_residual 非多通道
   感知、四麦共享一份。现 SpeexDSP 构建带
   rootfs/aec/patches/per-mic-residual.patch（last_y 逐麦
   + SET_ECHO_CHANNEL），每麦 preprocess 绑自己下标。
   run-golden 改链 fork 后的 host 库。
3. **静默捷径**：原厂参考帧全零（精确零，忽略符号位）
   跳过 echo_cancellation 且 aecFlag=0 只跑 NS
   （ZAec_Process 0x12690）。自研旧版每块都跑 AEC+残余
   抑制，TTS 停顿期用陈旧残余谱压近端。现照抄：staged
   参考全零跳过 canceller 并解绑 echo_state，非零恢复。
4. **staging 升档护栏**：原厂 float 直通标度恒定；自研
   s16 staging 分档不可避免，但升档只在参考全零块计数，
   不再落进播放中途。降档 0.9FS、/4 步进不变。
- 不照抄项：tail 保持 1536/96ms、ref_delay 40ms（自研
  loopback bulk 49ms，原厂同流零延迟，64ms 尾窗不可直抄）。
- 未定案：参考增益 mic.big 2.5 vs 1.0 两说差 7.96dB
  （AEC-TUREN-RE §3 vs §11.2），线性滤波自适应吸收，
  定案前不改 ref_gain；fork MDF 内部常数未逐项对照；
  R2Rs 频响未解码。
- 验证：golden AEC 合成 ERLE 54.2–56.5dB（双参考 L==R
  +逐麦残余后重测）、loud ERLE 54.0–56.8dB、静默捷径
  回归（零参考不步进、非零恢复）新增并通过；全金标过。
  真人自打断是否消除须部署后真人对话验证，离线不算数。

### 13.3 selector 照抄重写（已实施）

libr2sbbf 全量反汇编结论：原厂不是单选状态机，而是
**每路独立语音段判定 + 每 10 hop（80ms）通道排名**。
无 dwell/margin/HOLD；weight.keep=1250 是 score EMA 的
方向偏好记忆（段后不清零、静默 1250 hop 后清），不冻结
选路。文档 8.4 基线钳上限 57599 是误读（漏 movk 高
16 位），实为 99,999,999。CalcFrameEnergy 输入已证为
post-mask 谱，E=sqrt(Σ_{k=3..48}|Y[k]|²/128) 原厂单位。

照抄要点（selector.c/h 重写，删除 prime/非对称 EMA/
中位数 common base/0.20-0.10 门/dwell/margin/HOLD/
20ms 帧数缩放/Parseval 重标常数）：
- 8ms hop 粒度（beam 暴露 per-hop 能量），帧数全用
  原厂字面值：ctx 375、voc 38×0.5、sil 63×0.9、
  段长 113–1250、block 10、keep 1250、sumE 64 帧
  （原厂 off-by-one 保留）。
- 每路 baseline 环 375：非段内入环、段开始截尾 38、
  段结束回填 63（强制结束 375）；base=clamp(环均值,
  300, 99999999)；thr=max(clamp(mean375,4.5base,
  7.2base), 2.25base+1000)；weight 公式同原厂。
  持续噪声抬 mean375→thr 跟随，weight 不再饱和钉死。
- 排名 score：峰/vad 四档 0/0.5/1.0/1.5，EMA 0.5，
  相邻抑制贪心。mono 映射（工程决定，原厂 bf=sel=8
  不消费排名）：rank-1 路为 mono。两处映射细节经
  dump/金标实测修正并注释：score 并列（轴上与对侧
  都是峰+vad=1.5）以 sumE 决胜、epsilon 0.02 内算
  并列（EMA 渐近不相等会让旧路永久锁定）；无 vad
  时只更新 score 不动 mono。prev_score 存 EMA 原值，
  0.01 覆盖只在贪心迭代内（存 0.01 会下一 block
  被挑战者反超乒乓，金标实测）。
- 验证：golden 全过（beam 选路 8/8+对侧切换、selector
  静默无段/远场段+选路/噪声启动 weight 不饱和）。
  真人 dump 回放：三声喊话 mono 选路逐步收敛到
  beam4（dir36，用户方向），段尾静音排名会把 mono
  停到噪声峰 beam7、下一声约 0.5–1s 内收回——原厂
  排名同样行为，唤醒 8 路并行不受影响，mono 只供
  BfOut/ASR。未部署、未重启服务、未播放。
- 未知：turen 传给 sbbf 的 cfg 路径未 pin（rootfs 无
  配置文件，按默认）；getSl/BfOut 取线语义未追完；
  voc.ctx.frame.num=125 疑似死参数。

## 14. beam3 波束域重训与自研全链跑通（2026-12-12 凌晨）

### 14.1 训练数据（修正版增广，全量重生）
- 源：edge-tts 正 1165 / 负 810、Kokoro 正 1040 / 负 480、raw_positive 2100、AISHELL 负 1298、真机 user_seg（用户一条录音切分）。
- 增广 `mww-train/make_beam_data3.py`：3cm 半径十字阵、鞋盒镜像 RIR、距离 0.5–3.5m、主波束±1（0.60/0.20/0.20，无背向废片）、空间相干扩散噪声（sinc 相干矩阵+Cholesky）、SNR 中位 16.2dB（p10/p90=8.2/23.7）、PDM 单频 -78~-66dB、自噪声 -80~-72dB、二次高通 120–220Hz、hard 低通下限 3200Hz、fade 上限 0.20s。
- 全量 beam3 共 23148 条，按源文件 80/10/10 切分（train 正 10370/负 8144，val/test 各正 1300/负 1017）；pos rms 中位 -27.5dBFS（p10/p90=-35.8/-19.1）；speech_s 0.65–1.35s 占 97.6%，尾音完整（尾 100ms 相对峰值中位 -33.7dB）。
- 质检纪律：`mww-train/TRAINING-STEPS.md` 六步（源完整性→波束模拟频谱对比→计数/SNR/manifest→GPU/loss→真人全链+负样本离线→真机 1/3/5m），每步不过不进下一步；全量前单文件输入输出对照+换原文件 double confirm，用户听检通过才全量。
- 特征：二次 RIR=0、AddBackgroundNoise=0、AddColorNoise=0（波束域已增广，不再二次污染）。

### 14.2 GPU 训练与评测口径修正
- RTX 5070 Ti，batch_size 512、eval_step_interval 2500、TF_XLA_FLAGS=--tf_xla_auto_jit=2、negative_class_weight 2.5、未开 mixed_float16（QAT 冲突风险）；steps [3000,1000] 约 3 分钟；GPU 利用率平均约 21%（小模型+CPU 喂数据瓶颈，显存约 14GB 多为 TF 预占）。
- 结果：best maximization 99.86%，no-faph cutoff 0.73；cutoff 0.95 时官方流式召回 95.5%、faph 0.000。
- 模型：`mww-train/trained_models/xiaoya_beam3/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite`（62KB，sha256 7de370aa…），输入 (1,3,40) int8、30ms/Invoke、输出 uint8/255。
- 评测教训：自研 clip 评测曾报检出 60.7%，根因是 clip 词尾后余量约 120ms、模型峰值在词尾后约 200ms 才冲出，截断假象；尾部补 500ms 静音后 test 正检出 @0.78 为 99.0%。后续离线评测必须补尾静音或按连续流评测。官方 pymicro-wakeword 与自研推理同 WAV 峰值误差 ≤0.004，特征/量化/步长对齐无误。
- 真人旧 dump（user1）回放峰值仍仅 0.61（轴上路 0.09/0.11、离轴 lane7 0.605），谱质心 516–543Hz 低于训练中位 728Hz，属残余声学域差；但真机连续流状态收敛后实测可唤醒，旧 dump 不代表真机。

### 14.3 真机唤醒成功（里程碑）
- beam3 模型部署自研模式（8 路并行，仲裁强触发 avg5≥0.80 / 联合 ≥0.65+相邻≥0.35，未改 0.93），2026-12-12 00:33 用户 1 米真人喊“小雅小雅”直接唤醒进 Gemini，自研架构全链跑通（四麦→每麦 AEC→频域超指向 8 波束→8 路 mww 并行→仲裁→波束锁定→Gemini Live）。
- 日志实证：多次 MWW_TRIGGER prob 0.926–0.973，lane_max 多路 0.87–0.93；触发路为正对用户方向波束，概率涨最快先过线，其余路随后亦冲高（离线全程峰值 7/8 路 >0.7）。
- 背对音箱喊话仍唤醒不了：人头遮挡高频衰减 6–12dB+混响主导，背对时各路概率接近 0，属声学域差，靠真机数据迭代（见 14.4），不盲调阈值。
- 待收尾压测：3 米/多方向、放歌中唤醒打断、误触长测、会话不自打断、5 米。

### 14.4 唤醒自动录制（训练数据收集，debug 开关）
- 每次唤醒成功后 0.5 秒快照 2 秒环形缓冲，fork 子进程写 NFS，不阻塞收音；9 通道 wav 16k s16（ch0–7=beam0–7，ch8=selector mono）+ 同名 json（ts/trigger_lane/joint/sel/prob/avg/source/每路 lane_prob/lane_avg），文件名 `wake-<时间戳>-lane<N>.wav` 标注触发路。
- 路径：音箱 `/usr/local/share/wake-data/`，台式机 NFS `~/xiaoya-rootfs/usr/local/share/wake-data/`；轮转保留最新 500 条（约 64MB）。
- 开关：网页「离线语音唤醒」卡「唤醒自动录制」开关默认开，IPC `set_wake_record` 实时生效，config `wake_word.wake_record=true`；环境变量兜底 `WAKE_RECORD=0`/`WAKE_RECORD_DIR`。
- 用途：家人日常唤醒即自动攒真机波束正样本（8 路均可作正样本），攒够背向/远场样本后低学习率（0.0002）微调 1000 步左右，不从头训；仿真侧可补 10–15% 低通 1800–2500Hz+高混响闷声样本。

### 14.5 rootfs 打包方案（测试版，用户拍板 turen/sherpa 都留）
- 现状：NFS rootfs 约 100MB，overlay 源头 `rootfs/overlay`（49 文件 41MB）+ `build-rootfs.sh` 为打包正源，NFS 目录只是部署副本；启动链 init→挂载→modprobe→schedutil→wifi/ssh/audio/led/time-sync→按 frontend_mode 起 turen 或自研前端，结构不乱，乱在散文件与调试残留。
- 进镜像：busybox+overlay init+服务脚本、xiaoya-frontend+beam3 模型、xiaoya-ai、sounds/wake-ack、etc 基础配置；config 只放模板，API key 等密钥与 dropbear hostkey 放 /data 持久分区、首次启动生成，不进镜像。
- 删除调试残留：hello.txt、boot-mainline.img、tmp 测试音、share 测试音（music-test48/noise48/sine440 等）、config.json.bak-*、turen-ref-delay、调试二进制（amp-test/mic-test/chip-id/mtd-info/self-flash/mic-vad 等）。
- 体积：system 分区（mtd5）212MB，rootfs 约 100MB 装得下；turen-backport 21MB 与 sherpa wake 库 39MB 测试版都保留。
- 启动整理：服务统一编号顺序（网络→音频→前端→AI）、日志统一 tmpfs 并限大小、前端/AI 看门狗 respawn 上限防死循环。
- 刷机路径：开机默认走 boot 分区，内核刷 boot、rootfs 刷 system 即改默认系统，bootcmd 不用改，recovery 留救砖；刷前备份 boot/system/recovery 分区；先 RAM 启动正式镜像全链验收（唤醒/对话/音乐/SSH）再刷。NFS 开发环境保留不拆，后续做 OTA 更新（网页上传刷 boot/system）。
