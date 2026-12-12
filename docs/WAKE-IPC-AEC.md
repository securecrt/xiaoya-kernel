# xiaoya-frontend × xiaoya-ai 唤醒/音频 IPC 设计 + AEC 选型

> 更正（2026-12-11）：用户明确从未要求“魔镜魔镜”，且当初目标就是 microWakeWord 精简（训练花了一小时）；sherpa 两级确认是助手叠加。现已移除魔镜魔镜与 sherpa，纯 mww 直通、单唤醒词“小雅小雅”。下文涉及两者的内容为历史记录，不再是现行设计。


日期：2026-12-11　状态：设计/评估，未改代码、未刷机
依据：`rootfs/xiaoya-frontend/xiaoya-frontend.c`（682 行）、`xiaoya-frontend-service`、`xiaoya/internal/app/controller.go`（2013 行）、
`preroll.go`、`internal/turen/{client,tap,activity}.go`、`internal/audio/{playback,mixer}.go`、
`internal/music/player.go`、`internal/led/led.go`，及主线 rootfs 现状（audio-route / asound.conf / init）。

## 结论先行

1. **不做麦克风交接。** xiaoya-frontend 升格为常驻「音频前端守护进程」——正是 turenproc 在原厂系统里的角色：
   独占采集 `hw:0,3`（+ 后续 loopback `hw:0,4`），做混音/增益/AEC/VAD/KWS，
   经一条 Unix socket 把**唤醒事件 + 连续处理后音频**喂给 xiaoya-ai。
   xiaoya-ai 永不打开采集设备；controller 现有的单刀双掷（`onTapFrame` 路由 +
   `onWakeWord` 开会话 + preroll 缓冲）语义原样保留，只换数据源。
2. **IPC 用一条双向 Unix stream socket**（`/run/xiaoya-audio.sock`），二进制帧头 + 音频裸 PCM /
   控制 JSON。信号、共享文件、ALSA dsnoop、进程合并都评估过，均不如它（见 §3.4）。
3. **播放单主人 = xiaoya-ai**（它已仲裁 Gemini/音乐/提示音/闹钟/音量）。
   daemon 在 ai 连接期间**不响铃、不写 LED**（独立运行时保留现有闪灯+提示音作演示/兜底）。
   ai 侧播放须从 PulseAudio `pacat`（主线 rootfs 没有）移植到 `aplay -D hw:0,2` 原始流。
4. **AEC 先上 SpeexDSP，静态链接进 xiaoya-frontend**：纯 C、零依赖、包体 ~35 KB 级、
   20 ms 帧与现有 `FRAME=320` 天然对齐、CPU/内存可忽略，交叉编译半天内可落地验证。
   WebRTC APM（AEC3）效果上限更高（延迟估计、残余抑制、双讲），但 C++/Meson/Abseil
   交叉构建与调参成本高一个数量级——留作 Speex 实测不够时的二期替换，
   daemon 内预留 AEC 后端接口，IPC 不受影响。
5. **AEC 落地前先测四个未知数**（§6.4）：loopback 的格式/采样率、参考抽头在音量控制前还是后、
   立体声 L/R 如何进单声道功放、mic 与 loopback 的样本级时延差。这些决定对齐策略，
   猜错了换什么算法都白搭。AEC 上线前会话先用现有 `micHold` 机制做半双工回声门兜底。

---

## 1. 现状盘点

### 1.1 xiaoya-frontend（主线，NFS rootfs）

- 单进程单线程阻塞循环：直接 ALSA PCM ioctl 采集 `hw:0,3`，4ch S32_LE 16 kHz，
  20 ms 帧（`FRAME=320`），buffer 16384–65536 帧（1–4 s，抗 KWS 解码突发，实测 xrun=0）。
- 每帧：4ch 各自 DC-block（hp_a=0.98）→ 单声道平均混音 → 2 s 环形缓冲；
  能量 VAD（自适应底噪 + LED 耦合补偿，margin 12 dB，阈值钳 ≥ −64 dBFS）。
- VAD onset 才建 sherpa-onnx KWS stream：喂 0.7 s pre-roll + 实时帧 + 500 ms hangover
  + 0.3 s 静音 flush，AGC 归一到 −22 dBFS（增益钳 0–42 dB；实测语音 onset −41…−62 dBFS）。
  段上限 8 s 循环回收。关键词小雅小雅/魔镜魔镜，score 2.0 / threshold 0.15，1 线程 int8。
- 检出：日志 `WAKE`/`WAKE_ACTION`、LED 闪 3×（亮度 220，非阻塞状态机）、
  fork `aplay -D hw:0,2` 播 880 Hz/0.18 s/−18 dBFS 提示音、2.5 s cooldown 防自触发。
- 模型常驻 RSS 48–54 MB（NFS 冷加载 10–15 s），idle CPU ~0.6% 单核，
  说话段解码 RTF ~0.32。运行时 bundle 在 `/usr/local/lib/wake/`（工具链 glibc 2.41 + libstdc++
  + sherpa/onnxruntime），rootfs 本体是厂商 glibc 2.23、无 libstdc++。
- `xiaoya-frontend-service` supervisor：崩溃 respawn，5 次快速退出回落 mic-vad；
  start 先停 mic-vad（同抢 `hw:0,3` 的前例——本设计要消灭的正是这类抢占）。
  init 开机后台拉起，失败隔离。日志 `/tmp/xiaoya-frontend.log`。
- 已知短板（其 README 自述）：无波束/AEC/降噪，裸 PDM 混音；自家播放会喂进 VAD 段，
  cooldown 只罩得住提示音。

### 1.2 xiaoya-ai controller（原厂版接口）

- 数据源只有两个 turen 客户端，`NewController` 里接线、`Start()` 里起 goroutine，
  都是「断线永远重连、缺席是状态不是致命错误」的模式：
  - `turen.Client`（TCP 127.0.0.1:30200 事件口）→ `OnWake: c.onWakeWord("晓雅晓雅")`
    （注意：原厂词硬编码「晓雅晓雅」，与 xiaoya-frontend 的小雅小雅/魔镜魔镜不是一回事，移植时须透传真词）；
  - `turen.TapClient`（TCP 127.0.0.1:30003 BF.out）→ `OnFrame: c.onTapFrame`，
    40 ms/帧 s16le 16 kHz 单声道 1280 B，带 RMS/Peak。tap 是原厂前端
    （波束 + 功放 loopback AEC + 降噪）的最终输出，增益 6000 + 软膝限幅。
- `onTapFrame` 是单刀双掷开关：帧在任何状态都到，路由决定去向——
  idle/muted/蓝牙丢弃；冷启动连接中与唤醒 ack 占麦期间进 preroll 缓冲（上限 5 s，
  溢出丢最旧）；会话中直送 Gemini；`micHoldUntil` 期间送静音（真帧进 preroll）。
  每帧 RMS 先喂 `turen.ActivityGate`（自适应底噪，margin 4×、绝对下限 700、
  持续 5 帧才算活动）——底噪估计全状态跟踪，唤醒时已校准。
- `onWakeWord(keyword)`：仅 `StateIdle && WakeWord.Enabled && !muted && !蓝牙`
  才开会话；先武装 preroll、置 `StateConnecting`（闪烁=连接中），
  `setupComplete` 后才常亮+就绪提示音（信号不对系统状态撒谎的既定设计），
  可选语音 ack「我在」期间占麦、真帧 preroll、ack 完成按序 flush。
  非 idle 时唤醒事件仍会 `StopAlarm()` + 广播（音乐中唤醒靠 StateIdle+musicActive
  这条路开会话并暂停音乐）。
- 播放：`audio.Playback` 把 Gemini 24 kHz 单声道 PCM 喂 `pacat`（PulseAudio，
  `--latency-msec=40`），队列 256 块，`Flush()` 杀进程实现打断；
  `music.StreamPlayer` 独立一条 `pacat` 播 sodam-svc 的 48 kHz 立体声流；
  `PlayFile` 走 `paplay`/`ffmpeg`；音量 `amixer set Master`（0–255）。
  **这四条在主线 rootfs 全部不存在**：无 PulseAudio/pacat/paplay/ffmpeg，
  混音器控件名是 `AD82584F Master` 不是 `Master`，播放设备是 `hw:0,2` 直开。
- LED：`internal/led` 驱动原厂 `/sys/class/leds/rgb_global/pixel`（12 灯 RGB 帧接口）；
  主线是 36 路单色 `ring:pos<N>:ch<M>` brightness 节点，无 pixel 节点 →
  `led.New` 判定 unavailable，ai 在主线写 LED 目前是空操作。xiaoya-frontend 则直写 ring 节点。
  两边 LED 所有权与接口都不兼容，须一并规划（§4.3）。

### 1.3 主线音频拓扑（audio-route 已实测）

| 设备 | 用途 | 格式（已验证） |
|---|---|---|
| `hw:0,2` | 功放 AD82584F 播放 | aplay 直开；16 kHz 单声道（wake 提示音）、48 kHz 立体声（sine440）均可 |
| `hw:0,3` | PDM 麦克风阵列 | 4ch S32_LE，16/48 kHz；S16 不支持；首 ~0.5 s 滤波 settling |
| `hw:0,4` | 播放 loopback 参考（TDM_C Loopback → TODDR_B） | 2ch；静音数字静、sine −33 dBFS；与 mic 可同时录。**采样率/位宽/抽头位置未记录，待测** |
| `hw:0,5` | TODDR_C，未路由 | 空闲 |

`asound.conf` 只有 `pcm.!default { type hw card 0 }`——**无 dmix/dsnoop/plug**，
每个 PCM 都是独占打开，第二个打开者吃 EBUSY。原厂 turen 用功放 CH6/7 loopback 做 AEC
（tap.go 注释），即同一硬件上 loopback 参考 AEC 是已验证路线，缺的只是软件层。
整机 A113X 四核 A53、256 MB RAM（内核可见 212 MB）；wake 常驻后 MemAvailable ~133 MB。

---

## 2. 设计原则

1. **复刻已被真机验证的分工**：原厂「turenproc 独占麦 + 事件口 + tap 音频口 +
   controller 单刀双掷」跑了数周；主线只是把 turenproc 换成 xiaoya-frontend，
   把两个 TCP 口合成一条 Unix socket。controller 状态机、preroll、ActivityGate、
   唤醒反馈时序全部不动——这是改动面最小、行为最可预测的路。
2. **采集永不交接、永不重开**：重开 PDM 要付 0.5 s settling + 1.5 s 底噪/LED 校准，
   还丢 pre-roll、引入 EBUSY 竞态。会话期间谁采集？还是 daemon；
   ai 只是把路由开关从「丢弃」拨到「送 Gemini」。
3. **daemon 永不被 ai 拖死**：socket 写非阻塞 + 有界队列丢最旧音频；
   ai 崩溃/重启/卡顿不影响采集、VAD、KWS（反之 daemon 崩溃 supervisor 拉起，
   ai 重连，唤醒短暂不可用但会话/音乐/时钟不受牵连）。与现有失败隔离风格一致。
4. **前端处理全在 daemon**（混音、增益、AEC、将来波束/microWakeWord）：
   IPC 只传处理后单声道，换引擎/加前端不改协议、不动 ai。
5. **双系统共存**：xiaoya-ai 还要继续跑原厂固件。数据源做成配置开关
   `audio.frontend: "turen" | "wake"`（默认 turen，主线配置设 wake），
   两条客户端代码并存，不搞自动探测的隐式行为。

---

## 3. IPC 设计

### 3.1 通道与角色

- 路径 `/run/xiaoya-audio.sock`（tmpfs，每次开机重建；daemon 启动先 unlink 残留再 bind，
  权限 0660 root:root——现全 root 运行；将来 ai 降权时加组即可）。
- **daemon 是 server，ai 是 client**：daemon 先于 ai 启动（init 现顺序），
  且无 ai 时 daemon 独立工作（现演示行为）；ai 侧复用 turen 客户端的
  `Run(stopCh)` 永远重连模式（2 s 间隔）。
- **单 client**：新连接顶替旧连接（ai 重启即新连接，旧的直接关）。
  无 client 时音频帧直接丢弃、唤醒只闪灯响铃记日志；**不重放**过期唤醒
  （ai 连上后靠 HELLO/STATUS 知道当前状态，而不是补收一个 30 s 前的 WAKE）。
- SOCK_STREAM：有序、带背压、帧序即事件序——WAKE 与其前后的音频帧顺序天然正确，
  这是 preroll 正确性的根基。音频仅 32 KB/s，流式开销可忽略。

### 3.2 帧格式

固定 16 B 小端帧头 + 变长 payload：

```c
struct xa_hdr {          /* 16 bytes, little-endian */
    uint16_t magic;      /* 0x5841 'XA'，调试/对齐自检 */
    uint8_t  version;    /* 1 */
    uint8_t  type;       /* 见下表 */
    uint16_t len;        /* payload 字节数 */
    uint16_t flags;      /* bit0: preroll 种子帧; 其余保留 */
    uint32_t seq;        /* AUDIO 帧序号（单调递增，查丢帧）; 控制帧填 0 */
    uint32_t t_ms;       /* daemon CLOCK_MONOTONIC 毫秒（截断），帧首样本时刻 */
};
```

| type | 方向 | payload | 说明 |
|---|---|---|---|
| 1 HELLO | 双向 | JSON | 建连互报：`{"role":"wake","version":1,"rate":16000,"channels":1,"format":"s16le","frame_ms":40,"keywords":["小雅小雅","魔镜魔镜"],"engine":"sherpa-kws","aec":"off\|speex"}`；ai 回 `{"role":"ai","version":1}` |
| 2 WAKE | daemon→ai | JSON | `{"keyword":"小雅小雅","gain_db":31.5,"seg_ms":1840,"detect_t_ms":...}`，ai 调 `onWakeWord(keyword)` |
| 3 AUDIO | daemon→ai | s16le 单声道 16 kHz，40 ms = 640 样本 = 1280 B | 与 `turen.TapFrame.PCM` 逐字节同规格，ai 侧算 RMS/Peak 后构造 TapFrame 喂 `onTapFrame` |
| 4 STATUS | daemon→ai | JSON，1 Hz + 状态变化时 | `{"vad":"idle\|speech","floor_db":-72.3,"rms_db":-58.1,"xruns":0,"dropped":0,"mode":"idle","aec_erle_db":null}`，供 Web 后台调试面板（替代现 TapStats/debugInfo 字段） |
| 5 CONTROL | ai→daemon | JSON | `{"cmd":"set_mode","mode":"idle\|session\|muted\|music"}` / `{"cmd":"ping"}` / `{"cmd":"set_threshold",...}`（调参，v2） |
| 6 ACK | daemon→ai | JSON | `{"cmd":"set_mode","mode":"session","ok":true}`，模式切换有确认、不靠猜时序 |

设计取舍：音频二进制、控制 JSON——Go 侧 `encoding/json` 零成本，
C 侧 `snprintf` 拼装/极简字段提取（mode 枚举用 strstr 匹配固定词表即可，
不引 JSON 库进 daemon）。版本号在帧头与 HELLO 双写，将来加 PLAYBACK 参考帧、
波束方向、VAD 事件都只是新 type，老 ai 忽略未知 type。

### 3.3 音频帧规格：增益是必须补的一课

daemon 内部混音是 float 原始电平：语音 onset −41…−62 dBFS、房间底噪 −70…−80 dBFS。
直接转 s16 送 ai，语音 RMS 只有 ~100–300，**过不了 ActivityGate 的 700 绝对下限**，
会话 idle 计时与电平表全废（原厂 tap 靠增益 6000 把语音抬到 RMS 数千）。
daemon 输出级须加：

- **固定增益**（`--mic-gain-db`，初值建议 +24 dB 起测）：−50 dBFS 语音 → −26 dBFS
  （RMS ≈ 1640），底噪 −75 → −51 dBFS（RMS ≈ 93），ActivityGate 的
  margin 4×/下限 700 落在合理区。增益值用现有 segment 日志的 onset RMS 分布
  + 真人远场样本标定，不要拍脑袋定死。
- **软膝限幅**：复用 tap 的 ConvertSample 思路（膝点后 10:1 压缩），
  近讲喊叫不硬削波。KWS 路径的段内 AGC（目标 −22 dBFS）保持独立，
  不要拿它当输出 AGC——段间增益跳变会让 ActivityGate 底噪估计与 Gemini 电平一起抽风。
  将来要慢速 AGC 也在 daemon 内做、增益变化率钳制，IPC 不变。
- 聚合 2×20 ms → 40 ms 帧与 TapFrame 对齐；AEC/KWS 内部仍 20 ms 步进。

### 3.4 为什么不用其他方案

| 方案 | 否决理由 |
|---|---|
| 信号（SIGUSR1/2） | 无 payload：分不清小雅小雅/魔镜魔镜，传不了音频；pid 发现与竞态；模式切换无确认。仅 supervisor 管理保留 pidfile 即可 |
| 共享文件/环形文件轮询 | 轮询延迟与 CPU、撕裂读、唤醒事件与音频排序无保证；tmpfs 文件本质是劣化版 socket |
| ALSA dsnoop 共享采集 | asound.conf 需新增 dsnoop 配置；两进程同开 4ch S32、采样率锁死、xrun 耦合；ai 仍要自己做混音/增益/AEC；唤醒事件照样要一条 IPC——省不掉 socket，还多一层 ALSA 插件脆弱性 |
| 会话交接（daemon 释放、ai 自采） | 重开付 settling+校准 ~2 s、pre-roll 丢失（除非再传文件）、EBUSY 竞态、会话中无 KWS（不能语音打断/本地命令）、AEC loopback 也要交接、ai 崩溃麦克风无人回收。原厂从不交接是有道理的 |
| 合并进 xiaoya-ai 进程（cgo sherpa） | ai 现为纯 Go 静态二进制；cgo 破坏静态链接、拖入 bundle glibc；KWS 崩溃带走整个 ai；模型加载 10–15 s 拖慢 ai 启动；RSS 合并后内存预算更紧。microWakeWord 时代（模型 52 KB）可重议，届时 IPC 协议可退役、接口语义不变 |

### 3.5 队列、背压、丢帧

- daemon 主循环改造：PCM fd 与 socket fd 一起 `poll()`，client fd 非阻塞。
  现阻塞式 `read_frame` 改为「poll 可读 → 读入拼帧缓冲 → 满 20 ms 处理一帧」，
  或保留阻塞读、另起 writer 线程 + 有界环。**推荐前者**：单线程无锁，
  状态机（VAD/KWS/LED/socket）全在一处，与现代码风格一致；
  KWS 解码突发期间 socket 写延迟由出队缓冲吸收（PCM 侧已有 1–4 s 硬件缓冲兜底）。
- 出队缓冲上限 ~256 KB（≈8 s 音频）：写不动时**丢最旧 AUDIO 帧并计数**，
  WAKE/STATUS/CONTROL-ACK 永不丢（队列满是音频时先清音频再放控制帧）。
  采集循环任何情况下不阻塞在 socket 上——这是 daemon 的硬不变量。
- ai 侧读循环同步分发 `onTapFrame`（`SendAudio` 本就是入队不阻塞网络）；
  seq 跳变记日志+计数。v1 不补静音帧（缺 40 ms 只是少 40 ms）；
  若实测 Gemini 服务端 VAD 对帧间隔敏感，再按 seq 缺口补静音——先测后加，不预埋补丁。
- `t_ms` + `seq` 同时给延迟溯源（唤醒检出→ai 收到→setupComplete）
  与 AEC 对齐诊断留了数据面。

### 3.6 Pre-roll：两段缓冲各管一段

现有 preroll 只从 WAKE 事件时刻开始攒。KWS 检出滞后于唤醒词说完
（chunk-16 编码器 + 段解码，量级数百 ms，待实测），用户连读
「小雅小雅今天天气怎么样」时，命令开头几个字落在 WAKE 之前、会被 idle 路由丢弃。
补法在 ai 侧、daemon 不动：

- ai 维护 **1 s 滚动环**（40 ms 帧 × 25，32 KB）：`onTapFrame` 在路由判断前
  无条件入环（muted/蓝牙时不入环且清空——静音即不留存，与现 preroll 丢弃语义一致）。
- `onWakeWord` 武装 preroll 时用环中最近 `preroll_seed_ms`（默认建议 800 ms，
  配置可调 0–1000）**种子填充**，其后实时帧照旧进 preroll，flush 顺序不变。
- 代价：种子里含唤醒词尾巴，Gemini 会听到「…小雅，今天天气怎么样」。
  这是自然对话形态，大概率无害甚至有益；但须 A/B 实测（seed 0/500/1000 ms
  对比首字完整率与模型是否对唤醒词本身作答）再定默认值。
  daemon 将来可从 sherpa result 的 timestamps 估 `wake_end_ms_ago` 放进 WAKE payload，
  ai 据此精确裁剪——v2 优化，协议已留字段位。
- daemon 内部 2 s 环继续只服务 KWS pre-roll（0.7 s），与 ai 环互不相干。

### 3.7 模式控制（ai → daemon）

controller 状态变化时发 `set_mode`，daemon 据此调整前端行为（ACK 确认）：

| mode | daemon 行为 |
|---|---|
| `idle` | 正常 VAD+KWS；LED 语音指示（ai 未接管 LED 前，见 §4.3） |
| `music` | KWS 继续（音乐中唤醒是刚需）；AEC 上线前可临时抬高 VAD margin/KWS threshold（`--music-threshold`），用 loopback 能量做参考抑制（§6.5） |
| `session` | **暂停 KWS 段解码**（省 RTF 0.32 的说话段 CPU；防 Gemini 自家声音经回声误触发 WAKE 污染日志/停闹钟）；VAD+音频流继续；AEC 全开 |
| `muted` | 停 KWS、停音频上送（或上送静音帧保 seq 连续，推荐后者便于 ai 侧状态机统一）、清环；LED 静音指示归 ai |

将来本地命令词（退下/停止/音量）要在 session 中跑 KWS 时，
mode 细化为 `session+kws` 即可，协议不用变——但前提是 AEC 先到位，
否则检出的是助手自己的声音。关键词路由（小雅小雅=本地命令、魔镜魔镜=Gemini
的三词分流设想）也在 ai 侧按 WAKE payload 的 keyword 分发，daemon 只报词。

### 3.8 故障矩阵

| 故障 | 行为 |
|---|---|
| ai 未启动/崩溃 | daemon 独立模式：闪灯+提示音+日志（现行为）；ai 起来连上后 daemon 自动停铃停 LED 写、切模式同步 |
| ai 卡顿（GC/网络） | daemon 丢最旧音频帧计数，采集/KWS 不受影响；ai 恢复后 seq 缺口可见 |
| daemon 崩溃 | supervisor 2 s respawn + 模型重载 10–15 s；ai 重连循环，`WakeStatus.Ready=false`，Web 面板可见；会话中音频断流 >5 s 建议 controller 主动关会话（否则等 Gemini idle 超时，体验更差）——此为 ai 侧新增逻辑，阈值可配 |
| daemon 崩溃环 | 现有回落 mic-vad 保留；ai 侧表现为长期未连接，Ready=false，不假装能唤醒 |
| socket 残留文件 | daemon bind 前 unlink；ai connect 失败按重连节奏重试 |
| 唤醒发生在 ai 连接瞬间 | 单 client 顶替 + WAKE 不重放：最坏丢一次唤醒，用户再喊一声；不为此加持久化队列 |

---

## 4. 播放冲突与所有权

### 4.1 谁能开 `hw:0,2`

现潜在打开者：daemon 提示音 aplay、ai Gemini 播放、ai 音乐、ai 提示音/闹钟/PlayFile、
手动 amp-test。`hw:` 独占，撞车即 EBUSY/无声。定版：

- **ai 连接期间 daemon 永不播放**（提示音关）。就绪提示音本来就该在
  setupComplete 时由 ai 发（现设计），daemon 在 WAKE 时刻抢先响铃
  既破坏「信号不撒谎」，又把 880 Hz 录进 preroll 种子喂给 Gemini，还触发自家 VAD。
  独立模式（无 client）保留响铃——那是演示与兜底，不是产品路径。
- **ai 内部单播放仲裁**：现逻辑已基本成立——开会话暂停音乐
  （`pauseMusicPlayback` 停 StreamPlayer + 通知 sodam-svc），会话结束恢复；
  提示音/闹钟与音乐的互斥靠状态机。移植 aplay 后须把「同一时刻只有一个
  aplay 子进程开着 hw:0,2」做成显式不变量：Playback 与 StreamPlayer
  共用一个播放令牌（代号握手式，沿用音乐队列 gen 的既有纪律，不用延时猜测），
  令牌持有者关进程后才放行下一个。手动 amp-test 在 ai 运行时会 EBUSY——
  文档注明先停 ai，不做抢占。

### 4.2 pacat → aplay 移植要点

- `audio.Playback.ensureProcess`：`pacat --playback --rate=24000 ...` →
  `aplay -q -D hw:0,2 -t raw -f S16_LE -r 24000 -c 1 --buffer-time=... --period-time=...`。
  队列/Flush 杀进程/电平统计逻辑全保留。buffer 显式定小（如 60–100 ms）
  兼顾打断响应与 AEC 时延稳定；具体值与 loopback 对齐一起测（§6.4）。
- `music.StreamPlayer.streamOnce`：同法 48 kHz 立体声 raw。
  格式切换（24 k 单 ↔ 48 k 立）发生在进程启停边界，功放可能有轻微 pop，
  实测后决定是否统一播放采样率（见 §6.3，AEC 倾向统一 48 kHz）。
- `PlayFile`：paplay/ffmpeg 主线皆无。v1 砍掉或改 aplay 直播 wav；
  压缩格式解码等音乐链移植时再议，不在本设计范围硬塞。
- 音量：`amixer set Master` → 控件名配置化（`audio.mixer_control`，
  原厂 `Master` / 主线 `AD82584F Master`，且须带 `-c 0`）。
  `volume` 脚本已验证该控件 0–255。
- 采样率支持面：16 k 单（提示音）、48 k 立（sine）已实测可开；
  **24 kHz 单声道未在主线实测**，移植第一步先 aplay 验证，必要时 ai 内 24→48 上采样。

### 4.3 LED 所有权

- 现状：daemon 写 36 路单色 ring（语音 48 / 闪烁 220 / idle 0，含 LED 耦合底噪补偿——
  这套校准是实测资产，别丢）；ai 的 LED 驱动是原厂 RGB pixel 接口，主线空操作。
- 定版：**ai 在线时 LED 归 ai**（连接中闪烁/聆听常亮/说话电平/静音/音乐律动
  都是会话状态，只有 ai 知道）；daemon 只在独立模式写 LED。
  前提是 ai 的 led 包新增主线后端：36 路单色 brightness，
  状态编码从「颜色」改「亮度/位置图案/闪烁节奏」（如连接中呼吸、聆听常亮低亮、
  说话随电平、静音单点）。这是独立改动面（§7），可与 IPC 分期：
  一期 daemon 继续管 LED（语音指示+唤醒闪），ai 不写；
  二期 ai LED 后端就绪后，daemon 在 client 连接时停写、断开恢复 idle 亮度。
  注意 LED 亮度耦合进 mic 底噪（实测 offset 3–6 dB @48）：
  ai 接管后高亮图案（如 220 闪）会抬 VAD 底噪，图案亮度上限须与 daemon 的
  LED 补偿一起标定，或 ai 把当前 LED 亮度经 CONTROL 告知 daemon 做补偿——
  协议留 `{"cmd":"led_level","value":N}` 即可，先测耦合量级再决定要不要。

---

## 5. 会话全流程（时序）

```
用户: "小雅小雅，今天天气怎么样"
daemon: VAD onset → KWS 段(0.7s preroll+实时) → 检出
        → WAKE{keyword} 入队（音频帧持续上送中，ai 滚动环攒着）
ai:     onWakeWord → preroll 武装+种子800ms → StateConnecting(闪烁) → 暂停音乐
        → CONTROL set_mode=session → daemon 停KWS解码、AEC开
        → 连 Gemini… setupComplete → 常亮+就绪提示音(aplay hw:0,2)
        → flush preroll(种子+连接期帧) → 实时帧直送
会话中: daemon 20ms帧: 混音→增益→AEC(参考loopback)→聚合40ms→AUDIO帧
        ai: ActivityGate 判活动续 idle 计时; 助手说话时 AEC 消回声, 用户可插话
结束:   ai 关会话 → CONTROL set_mode=idle/music → daemon 恢复KWS
        → 恢复音乐(若有) → LED idle
```

与原厂流程的唯一行为差：唤醒词由 sherpa 检出（滞后与误检率待真人远场标定）、
前端无波束（裸混音）、AEC 未上线前回声靠半双工门（§6.5）。

---

## 6. AEC 选型

### 6.1 需求画像（本机特有，别套通用结论）

- 近端：4ch PDM 混音单声道 16 kHz，电平低（语音 −41…−62 dBFS onset），
  麦克风与扬声器同机身，声学耦合强、直达声时延 <1 ms，
  回声主要是功放/扬声器非线性 + 房间尾巴。
- 参考：`hw:0,4` 数字 loopback（原厂 AEC 同款抽头），比「ai 自家播放样本」
  更接近真实发声（若抽头在音量/DSP 之后则完美，待测）。
- 场景分级：①会话中助手说话防自打断/自应答（刚需）；
  ②音乐中唤醒（KWS 吃音乐回声，刚需但可先用抑制/抬阈值凑合）；
  ③双讲插话质量（体验项）；④电视等外部声源——AEC 管不了，别指望。
- 资源：四核 A53、可用内存 ~133 MB（wake 常驻后）；daemon idle 0.6%、
  说话段 KWS 解码 RTF 0.32 占一核。AEC 只在有播放参考时运行，
  无播放时旁通（零 CPU、零音质损伤、唤醒路径不受影响）。

### 6.2 候选对比

| | SpeexDSP 1.2.1 | WebRTC APM（webrtc-audio-processing 2.x / AEC3） |
|---|---|---|
| 形态 | 纯 C 小库：MDF 频域自适应滤波 + preprocessor（残余回声抑制/降噪/AGC/VAD） | C++ 大库：AEC3 + NS + AGC2 + 高通等全家桶，PipeWire/PulseAudio 同款 |
| API | `speex_echo_state_init(frame, tail)` + `speex_echo_cancellation(st, mic, ref, out)`，s16；preprocessor 挂 echo state 做残余抑制。20 ms 帧正合现有 FRAME=320 | `AudioProcessingBuilder().Create()`，10 ms 帧（320 样本要拆 2×160），float 去交织（2.x），`ProcessReverseStream` 喂参考、`set_stream_delay_ms` 报时延、ApplyConfig 调参 |
| 延迟对齐 | **无延迟估计**：参考帧必须与含回声的 mic 帧对齐，错位靠 tail 长度兜（tail 须覆盖时延+混响尾，建议 200–300 ms 起测；tail 太长收敛慢、双讲损伤大）。对齐责任全在我们（§6.4） | AEC3 内置延迟估计器，对报告时延误差与抖动鲁棒得多；这是它最大的实战优势 |
| 效果上限 | 线性 ERLE 典型 20–30 dB 量级 + 残余抑制；双讲时易损伤近端；老算法（2010s），但本机回声路径短、参考干净，够用概率高 | 残余抑制、双讲保护、非线性处理全面更强；原厂 turen 前端量级的可达目标 |
| CPU（估算，待实测） | 16 kHz 单声道 frame320/tail256 ms：单核 ~1–3%；+preprocessor 类似量级 | AEC3+NS+AGC 16 kHz 单声道：单核 ~5–15%（A53 无 NEON 优化路径时更高）；只开 AEC3 可降 |
| 内存/包体 | 状态 <100 KB 级；Debian arm64 `libspeexdsp1` 包仅 ~35 KB。静态链接进 daemon 增量 ~100–200 KB | .so 数 MB 级 + Abseil 依赖；RSS 增量数 MB。内存不是问题，构建才是 |
| 构建落地 | 源码 tarball 901 KB，autotools/手写 Makefile 均可；纯 C 零依赖，现有 Bootlin 工具链直接交叉编译静态链接，**半天内可上机验证**。预编译路：Debian arm64 .deb 抽 `libspeexdsp.so.1` 塞进现有 wake bundle（bundle glibc 2.41 > Debian bookworm 2.36，符号兼容大概率成立，须 objdump 核 GLIBC_ 版本）——但静态自编译更干净、无来源包袱，推荐自编译 | Meson 交叉文件 + Abseil（subproject wrap 需联网拉取或预置）+ C++17；libstdc++ bundle 已有。首次打通预计 2–5 天量级，含版本/ABI 踩坑；后续升级跟随上游节奏 |
| 许可证 | BSD 风格（Xiph），无负担 | BSD-3（WebRTC）+ Abseil Apache-2.0，无负担 |
| 维护 | 上游基本冻结（1.2.1 多年未发新版）——对我们反而是稳定 | 活跃，API 随大版本变（0.3→2.1 配置结构大改过） |

### 6.3 推荐路线：Speex 先行，接口预留 WebRTC

1. **一期 SpeexDSP 静态链接进 xiaoya-frontend**，`--aec speex|off` 开关，
   tail/frame/残余抑制强度做命令行参数（沿用 FRONTEND_ARGS 调参方式）。
   理由：落地成本差一个数量级；本机参考干净、路径短，Speex 的短板
   （无延迟估计）可由我们自己做对齐校准补上（§6.4）；
   即使最终换 WebRTC，对齐与测量资产全部复用，沉没成本只有胶水代码。
2. daemon 内 AEC 后端抽象成三函数：`aec_init(rate, frame)` /
   `aec_process(mic20ms, ref20ms, out20ms)` / `aec_reset()`，
   Speex/WebRTC 各一份实现，编译期或启动参数选。
3. **二期触发条件**（满足任一再投入 WebRTC 构建）：
   Speex 实测 ERLE 不足导致自打断仍频繁；双讲插话损伤不可接受；
   音乐中唤醒检出率在 AEC+抬阈值后仍不达标。
   不预先为「可能更好」付构建成本。

处理链顺序（daemon 内，20 ms 步进）：
`4ch DC-block → 混音 → AEC(参考 loopback 降采样/对齐后) → 固定增益+软限幅 → 聚合40ms上送`；
KWS 分支从 AEC 后信号取（音乐中唤醒直接受益），段内 AGC 不变。
4ch 逐路 AEC（×4 成本）不做；将来波束成形在混音处替换，AEC 位置不变。
参考电平须与 mic 同量级喂给 Speex（其内部按 s16 动态范围工作）：
loopback sine −33 dBFS vs mic 回声量级待测，参考增益 `--ref-gain-db` 可调。

### 6.4 对齐与时延：先测后调（四项测量）

AEC 成败八成在对齐。未知数与测法（均为只读/低音量可做，不刷机）：

1. **loopback 格式**：`arecord -D hw:0,4 --dump-hw-params` 看支持的
   rate/format/channels；播放 24 kHz 时 loopback 以 16/48 kHz 打开是否成功、
   数据是否重采样。决定参考降采样链（48→16 三抽一简单；24→16 需有理重采样；
   若 loopback 锁播放率，统一播放 48 kHz 是最省事的收敛点，见下）。
2. **抽头位置**：固定 sine 播放，扫 `AD82584F Master` 音量，看 loopback RMS 是否跟随。
   跟随=抽头在音量后（理想）；不跟随=参考幅度与回声脱钩，
   音量变化即滤波器重收敛，须把当前音量经 CONTROL 告知 daemon 缩放参考。
3. **立体声映射**：L-only / R-only sine 分别播，看 loopback 两路与 mic 拾音，
   确定功放实际发声是 L、R 还是 L+R，参考取路/混路据此定。
4. **样本级时延差**：同时录 mic（hw:0,3）与 loopback（hw:0,4），
   播已知信号（扫频/最大长度序列/音乐片段），互相关求峰值偏移；
   不同播放格式（16/24/48 k）、不同 aplay buffer 设置各测一次，
   长录（10 min）看偏移漂移（时钟域是否同源、ppm 量级）。

对齐策略（测完再定参数，结构先定）：
- mic 与 loopback 都用小而显式的 ALSA buffer/period，daemon 以**样本计数**
  （非墙钟）给两路打戳，环形缓冲按可调 `ref_delay_ms`（可正可负，负则延迟 mic）对齐；
- 初始值用测量 4 的互相关结果写配置；运行中可用播放内容做周期互相关微调（v2）；
- Speex tail 200–300 ms 兜残余误差与房间尾；tail 与对齐精度是替代关系：
  对齐越准 tail 可越短、收敛越快、双讲损伤越小。
- **统一播放采样率倾向 48 kHz**：音乐本就是 48 k 立体声；Gemini 24 k 单声道
  ai 内 2× 上采样（线性插值足够，TTS 带宽有限）；提示音合成改 48 k。
  收益：loopback 恒 48 k、参考 3 抽 1 到 16 k 与 mic 同标称时钟、
  设备格式不切换（无 pop、时延恒定）。代价：ai 播放链小改。
  是否必需取决于测量 1——若 loopback 独立时钟且可任意率打开，则不必统一。

时延预算（量级，待实测填充）：aplay buffer 60–100 ms（可设）+ TDM/功放 DSP 数 ms
+ 声学 <1 ms + PDM 抽取群延迟数 ms + mic 采集帧 20 ms + loopback 采集帧。
参考相对回声的净偏移大概率在 ±150 ms 内，tail 300 ms 可罩住，
但罩住≠对齐好，仍须按上法校准到 ±10 ms 内。

### 6.5 AEC 上线前的兜底（以及上线后仍保留的）

- **半双工回声门**：ai 播放期间（`playback.IsPlaying()` + 200 ms 尾巴）
  向 Gemini 送静音——复用现有 `micHoldUntil` 机制推广为 `echoGate`，
  真帧仍进 preroll/滚动环不丢。代价：助手说话时不能语音插话（按钮可打断）。
  AEC 实测达标后关门恢复全双工。配置 `audio.echo_gate: true|false`，
  主线默认开、原厂默认关。
- **音乐中唤醒**：AEC 前靠 daemon 参考抑制——loopback 能量高时抬 VAD margin
  并切 KWS 高阈值档；或 ai 在 VAD speech 事件（STATUS）时先 duck 音乐
  再等 KWS 确认（需 daemon 上报 VAD onset 事件，STATUS 已留位）。
  两者都粗糙，AEC 后 KWS 吃消回声信号才是正解；先测无 AEC 时音乐中唤醒基线再决定投入。
- **cooldown 泛化**：现 2.5 s cooldown 只针对自家提示音；
  ai 播放（提示音/ack）期间 daemon 已在 session 模式停 KWS，
  idle 时 ai 提示音（错误音等）经 CONTROL 通知 daemon 短暂抑制段检出，
  避免自触发。`{"cmd":"suppress_ms","value":1500}` 一条搞定。

---

## 7. 改动面清单（估算）

### xiaoya-frontend（C，`rootfs/xiaoya-frontend/`）

| 改动 | 量级 |
|---|---|
| socket server：bind/listen/accept 单 client、非阻塞写、出队缓冲丢最旧、帧头打包 | ~250 行 |
| 主循环 poll 化（PCM+socket+listen），拼帧缓冲 | ~100 行（改 read_frame 调用方式） |
| 输出增益+软限幅、40 ms 聚合、seq/t_ms | ~60 行 |
| CONTROL 解析（set_mode/suppress/ping）、模式状态机（session 停 KWS、muted 停送、client 在线停铃停 LED） | ~120 行 |
| STATUS 1 Hz 上报、HELLO | ~50 行 |
| （二期）loopback 采集（第二 PCM fd 并入 poll）+ 参考环/对齐 + Speex 静态链接与胶水 | ~300 行 + 构建脚本 |
| 构建：`build-xiaoya-frontend.sh` 加 speexdsp 交叉编译（静态）与新参数 | 小 |

现有 VAD/KWS/LED 校准逻辑不动；`--stdin` 离线模式保留（协议测试可喂合成 4ch）。

### xiaoya-ai（Go）

| 改动 | 量级 |
|---|---|
| 新包 `internal/wake`（或 `internal/audiofront`）：socket client、帧解析、重连，接口对齐 turen 两客户端（OnWake(keyword)/OnFrame(TapFrame)/Connected/Stats） | ~280 行 + 测试 |
| controller 接线：按 `audio.frontend` 选 turen/wake；`wakeStatus`/`debugInfo` 泛化（Engine 名、连接状态、RMS 来源）；状态变化发 set_mode；音频断流关会话 | ~120 行改动 |
| preroll 滚动环种子（§3.6） | ~50 行 + 测试 |
| 播放移植：Playback/StreamPlayer pacat→aplay、播放令牌互斥、混音器控件名配置、（可选）24→48 上采样 | ~120 行改动 |
| 配置新增：`audio.frontend`、`audio.wake_socket`、`audio.mixer_control`、`audio.echo_gate`、`audio.preroll_seed_ms` | ~40 行 |
| （二期）led 主线后端（36 路单色图案） | ~180 行 |
| 主线服务化：init 拉起 xiaoya-ai 的 supervisor 脚本（仿 xiaoya-frontend-service）、配置路径（默认 `/data/xiaoya/config.json` 在 NFS rootfs 不存在，须定主线配置落点） | 脚本 ~60 行 |

原厂路径零行为变化：frontend=turen 时走现有代码，echo_gate 默认关。

### 不动的部分

Gemini 会话/工具/音乐服务协议、ActivityGate 算法、preroll flush 语义、
唤醒反馈时序、xiaoya-frontend-service supervisor 与回落逻辑、内核/DT/路由。

---

## 8. 分期与验证

**P0 测量**（半天）：§6.4 四项 + 24 kHz 播放验证 + 真人远场电平分布
（1/3/5 m 喊小雅小雅，看 segment 日志 onset RMS 定增益与阈值）。
产出数字回填本文档，AEC 参数与增益不再拍脑袋。

**P1 IPC + ai 主线可跑**（核心期）：daemon socket + ai wake client + aplay 播放
+ 混音器控件名 + echo_gate 半双工 + preroll 种子。
验收：喊小雅小雅→闪烁连接→就绪音→对话→退下/超时关会话→再唤醒；
音乐中唤醒（基线记录）；ai 杀进程重启自动重连、daemon 杀进程 supervisor 拉起后
ai 自动恢复 Ready；muted 不唤醒不留存；seq 丢帧计数为 0（正常负载）；
原厂固件回归（frontend=turen 行为不变）。

**P2 Speex AEC**：loopback 采集+对齐+Speex，`--aec` 开关 A/B。
验收指标：①ERLE：播语音/音乐无近端，mic RMS 消前/消后差（目标 ≥20 dB）；
②自打断：助手长回答不被自己打断/不自应答（echo_gate 关）；
③双讲：助手说话时插话能被 Gemini 听清并打断；
④音乐中唤醒检出率 vs P1 基线；⑤CPU 增量与 xrun 计数；
⑥音量扫动后重收敛时间。

**P3 按需**：WebRTC APM 替换评估（触发条件 §6.3）、ai LED 主线后端、
本地命令词 session 内 KWS、microWakeWord 换引擎（IPC 不变）、
播放进 daemon（全音频服务器）重议——仅当 P2 对齐仍痛时。

测试资产：daemon `--stdin` 合成管线（已有）+ Python 假 ai client
（收帧校验 seq/时序/WAKE）+ Go 侧假 daemon 单测（帧解析/重连/种子 preroll）；
AEC 离线回放：录 mic+loopback 双轨 wav，台式机上跑同一 Speex 参数扫 tail/延迟，
上机只验最终参数——避免在音箱上盲调。

---

## 9. 风险与未决

- **真人远场唤醒率未标定**（现数据全是 TTS 近场）：IPC 再干净，
  检不出/误检高都是白搭。P0 的真人样本是整条链的前置条件，
  与 WAKE-EVAL 的评估集计划合并做。
- **loopback 未知数**（§6.4）可能翻转对齐方案：如抽头在音量前且
  AD82584F DSP 非线性强，Speex 上限受压，WebRTC 触发条件提前。
- **24 kHz 播放/loopback 率锁定**未测，可能强制统一 48 kHz 播放（已备方案）。
- **LED 耦合底噪**：ai 接管 LED 后图案亮度与 VAD 阈值的耦合须重新标定，
  否则聆听常亮抬底噪、误触发段检出烧 CPU。
- **内存**：wake 48–54 MB + ai（Go，待测 RSS）+ 音乐流缓冲，
  MemAvailable 133 MB 账面够，但 NFS 页缓存与模型常驻叠加后须实测峰值，
  尤其会话+音乐+KWS 段解码并发时。
- **配置与数据落点**：主线无 `/data`，ai 配置/任务持久化在 NFS rootfs
  只是过渡；正式 rootfs 进 NAND 时再定，不阻塞 P1。
- **关键词路由未定**（三词分流 vs 单词 Gemini 路由）：协议透传 keyword，
  两种路线都不受影响；魔镜魔镜当前与小雅小雅同等开会话，
  路由策略等用户拍板后在 controller 一处改。

---

## 附：外部依据

- SpeexDSP API 与 tail 建议（100–500 ms、帧 10–20 ms、参考须与 mic 对齐）：
  Speex 手册回声消除章与 `speex_echo.h`；preprocessor 残余抑制用法同手册。
- Debian arm64 `libspeexdsp1` 1.2.1 包体 ~35 KB，源码 tarball 901 KB：
  https://packages.debian.org/bookworm/arm64/libspeexdsp1/download
- webrtc-audio-processing 2.1：Meson 构建、依赖 Abseil、AEC3 自 1.x 起：
  https://kdos.dev/kfs/port-webrtc-audio-processing.html ；
  https://github.com/tonarino/webrtc-audio-processing/pull/50
- WebRTC APM 接口：10 ms 帧、`ProcessReverseStream` 喂参考、
  `set_stream_delay_ms` 定义：https://webrtc.googlesource.com/src/+/02400a3e5a54aceee28fc8ed0b7a35e1c3984df3/modules/audio_processing/include/audio_processing.h
- 本机实测数字均出自 `rootfs/xiaoya-frontend/README.md`、`WAKE-EVAL.md`、
  `PROGRESS-2026-12-11.md` 与 audio-route 注释，未实测处已标注「估算/待测」。
