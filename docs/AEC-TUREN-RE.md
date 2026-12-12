# 原厂 turen AEC 只读对照（2026-12-11）

范围：台式机 `~/workspace/xiaoya-re/` 的 NOTES.md、libturen.so、libr2ssp.so、
rootfs（device.xyxy.cfg / ctc.xyxy.cfg / usr/lib/libr2aec.so /
libr2aliaec.so / usr/lib/hw/libmic_array.default.so / libr2base.so）。
只读静态分析，未写原厂分区、未改 xiaoya-frontend。本文只陈述原厂结构与
与现主线实现的事实差异，不下替代方案结论。

证据等级：[实证]=反汇编/配置直接读到；[推断]=由调用关系推得；
[未知]=现有资料不能判定。

## 0. 三个重点问题的答案

### 0.1 单麦/多麦分别消，还是混音后消？——多麦多参考联合消，不混音 [实证]

- AEC 输入是 4 路麦克（aec.mics=0,1,2,3）+ 2 路参考（ref.mics=6,7），
  全部保留独立通道进入 AEC，没有任何混音/选路在 AEC 之前。
- 核心是一个多通道 Speex MDF 状态：
  `speex_r2_echo_state_init_mc(frame=256, filter=1024, nb_mic=4, nb_speakers=2)`
  （libr2aec.so ZAec_Malloc @0x11f50，参数在 0x11f80–0x11f9c）。
  即 4 麦 × 2 参考的联合自适应滤波（每麦对每参考各一条路径，
  在同一个 MDF 状态内），不是 4 个独立单麦 AEC，也不是混音后单声道。
- 每帧 `speex_r2_echo_cancellation(state, micInterleaved, refInterleaved,
  outInterleaved)`（ZAec_Process_Single @0x12340）一次处理
  256 样本 × 4 麦，输出仍是 4 路独立通道。
- AEC 之后每麦各有一个独立的 Speex preprocess 状态（共 4 个，
  ZAec_Malloc 循环创建，`speex_r2_preprocess_state_init(256,16000,nsType)`，
  并以 ctl 24 = SET_ECHO_STATE 绑定同一个 echo 状态），逐麦跑残余抑制/NS。
- 波束在 AEC 之后：R2ad1AEC 输出 4 路 AEC/NS 后通道 →
  R2ad2VBF 做波束（bf.num=8、asr.line.num=8）选束 → 单声道 BF.out。
  顺序是「先逐麦消回声，再波束」，不是「先波束/混音，再消」。

### 0.2 参考点位置——与麦克同属一个 8 通道采集流的槽位 6/7 [实证]，上游抽头点 [未知]

- HAL：libmic_array.default.so 直接 `pcm_open(card=0, device=3, PCM_IN)`
  （@0x10a8），配置写死 8 通道、48000 Hz、帧 15360 B
  （=480 样本 × 8 ch × int32 = 10 ms）。即原厂采集就是 hw:0,3
  这一个 PCM 设备，8 路交织在一个流里。
- device.xyxy.cfg：mic.num=8，aec.mics=0,1,2,3（4 个真实 PDM 麦，
  3 cm 十字阵列），ref.mics=6,7（播放参考），槽位 4/5 不被选用
  （inMics 只取 0,1,2,3,6,7，压紧成内部 6 路，参考内部下标 4/5；
  R2Config 构造 @0x2fa58 起的 v2.0 分支）。
- 因此参考与麦克：同一 PCM 设备、同一采样时钟、同一 period、
  同一帧交织到达；随后走同一个 R2In 解交织、同一个 R2Rs
  48k→16k 重采样（6 路一起），再进 AEC。参考不是独立设备、
  不是独立时钟域、没有单独的对齐/漂移处理在这一层。
- [未知] 槽位 6/7 在 SoC/codec 内部的抽头位置（数字播放通路的
  哪一级、是否在 Master/功放增益之前或之后、6/7 是否为 L/R）
  在 rootfs/二进制里没有证据；只能确定它以采集流槽位形式出现。
  配置里 mic.pos.6/7=(0,0,0)、mic.delay 全 0，没有给参考加
  人工延迟补偿。

### 0.3 帧长——采集 10 ms / AEC 帧 256 样本（16 ms）/ 尾长 1024（64 ms）[实证]

| 环节 | 帧长 | 说明 |
|---|---|---|
| HAL 采集块 | 480 样本 @48k = 10 ms，15360 B | 8ch int32 交织 |
| R2In/R2Rs 后 | 160 样本 @16k = 10 ms，6 路 float | 48k→16k，全部通道一起 |
| ZAec 内部累积 | 输入 160/次，累积满 256 才跑一帧 AEC | 缓冲容量 512 样本；输出以 256 的倍数突发（0 或 256…），余量移回缓冲头 |
| Speex MDF 帧 | 256 样本 @16k = 16 ms | 窗 512，M=1024/256=4 个分区 |
| 自适应滤波器尾长 | 1024 样本 @16k = 64 ms | 硬编码在 ZAec_Malloc，无配置项 |
| preprocess 帧 | 256 样本 @16k | 与 AEC 同帧，逐麦 |
| BF.out | 160 样本 @16k = 10 ms 单声道 | VBF 用 history 环缓冲吸收 256 突发 |

注意尾长只有 64 ms，明显短于现主线 xiaoya-frontend 的 200 ms；
原厂没有靠长尾覆盖大延迟（参考与麦克同流到达，相对延迟
由硬件通路决定，配置 mic.delay=0）。

## 1. 完整链路与调用链 [实证]

```
hw:0,3  8ch/48k/int32/10ms块
  └ DataProviderMic (turenproc, mic_array HAL)
      └ R2Turen::process (libturen 0x3eab8)
          └ R2ad1AEC::process (0x47a28)        [成员: In+0 / Rs+8 / Rdc+0x10 / Aec+0x18]
              ├ R2In::process (0x39540)        解交织 inMics 6 路, 逐路增益
              ├ R2Rdc::process                 去直流, 本机 rdc=false 关闭
              ├ R2Rs::process (0x3b4a0)        48k→16k, r2_rs_create(6路,3,1,160)
              ├ R2Aec::process (0x32178)       选出 mic 4 路 / ref 2 路指针
              │    └ r2_aec_process → ZAec_Process (libr2aec 0x12690)
              │         ├ 交织累积 160→256, 参考全零帧检测
              │         └ ZAec_Process_Single (0x12340)
              │              ├ speex_r2_echo_cancellation (4麦×2参考联合)
              │              ├ aec_npp_compute (仅 nlp 开时, 见 §4)
              │              └ speex_r2_preprocess_run ×4 (逐麦)
              │    └ 输出 × aec.out.big (默认 1.0)
              ├ [ns.type 0..2 时才有的额外 WebRTC NS, 本机默认 -1 不跑, 见 §4]
              └ R2AecOut::setAecOut → Aec.out tap (30010)
          └ (队列模式) R2Turen::aecOutProcess (0x3fd7c) → R2ad2VBF::process (0x48c0c)
               波束 8 束选 1 → Vad → 唤醒引擎; BF.out tap 30003 单声道 160/块
```

更正 NOTES.md Pass 6 的一处顺序记录：实际是
In → Rdc → Rs(48→16k) → Aec，即 AEC 工作在 16 kHz，
不是先 AEC 后重采样；且 Rdc 在 Rs 之前。Pass 6 写的
「Aec → Rs → Ns → Rdc」与反汇编不符，以本文为准。

R2Aec 构造（0x3209c）按配置 `aec.align`（默认 false，本机
配置未设）二选一：
- false（本机实际）：`r2_aec_create_ns(micNum=4, refNum=2,
  aec.ns.type=0)` → ZAec_Malloc。
- true（休眠路径）：`r2_aliaec_create(4, 2, aec.align.max.delay
  =4800, 1)`，libr2aliaec 内含音频指纹对齐检测
  （ZAliDet_Sha::CheckAlignMent）再调 r2_aec。本机未启用。

## 2. 配置与默认值 [实证]

device.xyxy.cfg（本机实际值）：
audio.rate=48000, audio.type=int32, mic.num=8,
aec.mics=0,1,2,3, ref.mics=6,7, rdc=false,
mic.big.0–3=4.5, mic.big.4–5=2.5, mic.pos 十字 3 cm,
mic.delay 全 0。

ctc.xyxy.cfg 相关项：bf.num=8, asr.line.num=8,
aec.8k.16bit.big=0.1（8k/16bit 另一路输出的增益，非主 AEC
输出）, max.ctc.mode.aec.count=20, voip.use.bf=false。

R2Config 构造里读到、但本机配置未设的默认值：
- aec.align=false, aec.align.max.delay=4800（样本，@16k 为 300 ms）
- aec.ns.type=0（传给 preprocess_state_init 的第三参，fork 扩展）
- aec.ns.freq.start=0, aec.ns.freq.end=0 → 不调用
  r2_aec_setns_in_noaec_condition（R2Aec 构造里条件
  0<=start<end 不成立）
- ns.type=-1 → R2ad1AEC 里额外的 WebRTC NS 分支
  （r2ssp_ns_*, libr2ssp）不执行；该分支若启用是
  AEC 输出 ×0.05 → 逐麦 WebRTC NS(16k,160帧,mode=ns.type) → ×20
- aec.out.big=1.0
- ref.mic.avg.threshold=3.0（loadCtcConfig 里读，默认 3.0）
- compensate.adc.gain=1.0, mic.in.dsp=false, real.mic.num 默认 6
- voip.use.Agc 默认 true，但只在 VoIP 路径被读
  （libturen 0x340ac/0x34304），唤醒 AEC 链里没有 AGC 环节
- frame.size 默认 = rate/100 × typesize × mic.num × 2

AEC 核心参数（帧 256、尾 1024、采样率 16000）全部硬编码在
libr2aec.so ZAec_Malloc，没有配置表入口；turen 层能调的只有
通道选择、逐路增益、aec.out.big、ns.type/aec.ns.*、aec.align。

## 3. 增益 staging [实证 + 一处推断]

- R2In int32 路径：float = int32 × mic.big[i] / 1024
  （常数 0.0009765625 @0x3983c）。麦克 4.5/1024，
  参考槽位 2.5/1024 [推断：mic.big.4/5 对应压紧后内部
  下标 4/5 即两路参考——配置只给 0–5 共六个增益、
  inMics 正好六路、参考内部下标正是 4/5，三者吻合]。
  即参考相对麦克低 2.5/4.5 ≈ -5.1 dB 的数字增益。
- 之后无归一化：AEC/preprocess 在这个 float 尺度上工作，
  aec.out.big=1.0。BF.out 实测浮点峰值可达 ~25（NOTES Pass 8），
  与「不做 s16 归一化」一致。
- 参考活跃判定有两层：
  1. R2Aec::process 逐参考路算 mean(|x|)，与
     ref.mic.avg.threshold=3.0 比较，结果作为 bool 随
     R2AecOut 传给下游（均值 <=3.0 时为 true）。
  2. ZAec_Process 对每个 256 帧扫描参考交织缓冲
     （256×2 个 float）：全为精确 0 时该帧跳过
     echo_cancellation，只跑 preprocess（NS-only 模式，
     preprocess_run 的 aecFlag=0）；非全零才做 AEC
     （aecFlag=1）。即无播放时自适应滤波不更新。

## 4. NS / NLP / AGC 的位置与开关 [实证]

- 主 NS 在 AEC 内部：逐麦 Speex preprocess（fork 版
  speex_r2_*，含 set_ns/set_nlp/set_dereverb/set_cng/set_lres
  等上游没有的扩展），紧跟 echo_cancellation 之后、波束之前。
  aec.ns.type=0 作为 preprocess 初始化参数传入，其内部
  默认开关组合未逐项解码 [未知]。
- NLP（非线性残差处理 aec_npp_compute）默认关：
  preprocess 状态 +0x158 初始 0；只有 VoIP 切换时
  R2ad1AEC::onVoipChange → R2Aec::setNlpMode →
  r2_aec_setnlp_mode + setdereverb + setns_in_noaec_condition
  才打开。唤醒常驻路径不跑 NLP。
- 额外 WebRTC NS（libr2ssp 的 r2ssp_ns_*）默认关（ns.type=-1）。
  libr2ssp 里整套旧 WebRTC AEC/AECM/AGC 符号存在，但
  libturen 只 import r2ssp_ns_* 与 r2ssp_ssp_init/exit，
  WebRtcAec/Agc 不在唤醒链上。
- AGC：唤醒链无 AGC（见 §2 voip.use.Agc）。
- backprocess（ZAec_set_backprocess，缓冲 4000 样本的
  延迟回溯处理）默认关（状态 +0x88=0，缓冲按 512 分配），
  libturen 未 import 该 setter。

## 5. 与现主线 xiaoya-frontend 的事实差异（只列差异，不作结论）

| 项 | 原厂 turen | 现主线 xiaoya-frontend |
|---|---|---|
| 采集 | hw:0,3 单设备 8ch/48k/int32，麦+参考同流 | hw:0,3 4ch/16k 麦 + hw:0,4 2ch/48k loopback，两个设备 |
| 参考 | 采集流槽位 6/7，2 路独立进 AEC | loopback 2 路先高通+混成单声道，再 FIR 抽取 48→16k |
| 麦克处理 | 4 路独立进 AEC，AEC 后再波束 | 4 路先混音成单声道，再 AEC |
| AEC 形态 | Speex fork 多通道 MDF，4麦×2参考联合 | 上游 SpeexDSP 单声道 echo_state_init |
| AEC 帧/尾 | 256 样本(16ms) / 1024(64ms)，硬编码 | 320 样本(20ms) / 3200(200ms)，可调 |
| 重采样 | 麦+参考 6 路同一 R2Rs 48→16k 后进 AEC | 麦原生 16k；参考单独 FIR 抽取 |
| 参考对齐 | 同流到达，mic.delay=0，无对齐算法启用（aec.align=false） | ref ring + ref_delay 参数人工对齐，两设备独立调度 |
| 无播放时 | 参考帧全零检测 → 跳过 AEC 更新，只跑 NS | 参考能量门控冻结（REF_HOLD 500ms） |
| NS | 逐麦 preprocess 在 AEC 内，波束前 | 单声道 preprocess，混音后 |
| AGC | 唤醒链无 | preprocess 内 AGC 配置见 xiaoya-frontend.c |
| 增益 | 麦 4.5/1024、参考 2.5/1024，之后不归一化 | S32 混音后 staging，ref/aec gain 参数 |

背景数据（供对照，非本文新测）：主线 Master170 时
ref -25.5 dBFS / raw -61 / clean -62，ERLE 约 1 dB，
lag -760 样本，宽带相关 -0.11（AEC-CALIBRATION.md）。
原厂侧唯一实测是 NOTES Pass 8 的 BF.out tap：
大音量合成音播放时残余收敛到约 200–400（s16 尺度），
接近房间底噪；没有原厂 ERLE 的定量测量，
两组数据条件不同（信号、音量标尺、测量点都在 BF 后），
不能直接换算比较。

## 6. 未知/未解码项

- 参考槽位 6/7 的上游抽头点（相对 Master/功放增益的位置、
  L/R 对应关系）——rootfs 内无证据。
- speex_r2_preprocess fork 在 aec.ns.type=0 时的内部默认
  （denoise 强度、残余抑制参数等）未逐项解码。
- R2Rs 重采样器（r2_rs_create(路数,3,1,160)）的滤波器
  细节未解码，只确认 6 路同走一路。
- mic.big.4/5 = 参考增益为强推断，未在 libr2base
  R2KeyValue::Mic 内逐行验证增益数组的填充顺序。
- 原厂 AEC 的定量 ERLE 未测（见 §5）。
