# 原厂 turen backport 到主线：HAL 垫片方案研究

日期：2026-12-11。状态：**只研究，未部署、未改任何环境**。
证据来源：台式机 `~/workspace/xiaoya-re/`（NOTES.md、rootfs 原厂文件系统、
turenproc/libturen 等二进制静态分析）、`~/workspace/xiaoya-kernel/`
（AUDIO-FRONTEND.md、AEC-TUREN-RE.md、rootfs/xiaoya-frontend 现行采集代码）、
`~/workspace/xiaoya-re/KERNEL.md` §3a 既有垫片设想。

两点前提更正：

1. AUDIO-FRONTEND.md 第 11 节是「增益标度全链」，不是 backport 结论；
   backport 的既有设想在 KERNEL.md §3a 与 WAKE-ENGINES.md（垫片作过渡）。
2. AUDIO-FRONTEND.md §1 已定版「算法自研、不依赖原厂 turen/libr2ssp
   闭源库运行」。backport 与该目标冲突，只能定位为
   **A/B 对照基准或过渡保底**，是否 resident 运行须用户重新拍板。

## 0. 结论先行

- 阻塞点比预想小。turenproc 全闭包里与 Android HAL 相关的直接符号
  **只有一个**：`hw_get_module`。libproperty/libtinyalsa 虽在
  turenproc 的 DT_NEEDED 里，但 turenproc 对它们零符号引用
  （链接残留）；libturen/libr2ssp/libspeech/libr2base 等闭包库
  对 property/tinyalsa/mixer 同样零引用（逐库 nm 核对）。
- 真正的硬件契约只有一处：`libmic_array.default.so` 的
  mic_array_device 接口。垫片 = 自写一个同名 .so 实现该接口，
  内部开主线两个 PCM（PDM 4ch + loopback 2ch，均 48k S32_LE），
  拼成原厂 8 通道交织帧。turenproc 二进制零改动。
- property 链不需要垫：原厂 libproperty+libandroid_cutils+
  libandroid_hardware 三个小库（合计约 40KB）原样拷贝即可；
  无 property 服务时它们优雅降级（见 §3），模块查找落到
  `default` 变体，正好加载我们的垫片。
- 唤醒 socket 协议已全解（2026-12-08 真机验证过）：30200 事件、
  30003 处理后音频 tap、30300 RPC。xiaoya-ai 侧客户端代码曾实现
  并上线（git 44be436/6a94b47），后随 turen 删除，可从历史恢复
  但需与现行 frontend IPC 架构重新接线。
- 风险不在 ABI，在声学：两 PCM 起始偏移/相位相干、period 尺寸
  对相干性的已知敏感（capture.c 实测注释）、参考抽头点相对
  Master 音量的位置、麦通道顺序与原厂坐标映射。这四项决定
  AEC/波束是否复现原厂效果，必须实测，不能静态定论。

## 1. 依赖闭包（静态核对，2026-12-11）

turenproc DT_NEEDED：libproperty、libandroid_hardware、
libandroid_cutils、libtinyalsa.so.1、libr2ssp、libspeech、
libfftw3f.so.3、libopus.so.0、libz.so.1、libturen、libr2base、
libstdc++.so.6、libm、libgcc_s、libpthread、libc。

递归闭包共 36 个文件、约 13.8MB（含原厂 glibc/libstdc++；
libfst.so.8 是绝对路径符号链接，拷贝时注意）。其中业务库：
libturen、libr2ssp、libr2base、libr2aec、libr2aliaec、libr2am、
libr2aud、libr2bbf、libr2sbbf、libr2fea、libspeech、libztvad、
librasr、librfe、libtfam、libtfrtl_lite、librlog、libuWS、
libfst.so.8、libssl/libcrypto.so.1.0.0、libfftw3f、libopus、libz。
另加配置与模型 `system/workdir_asr_cn/` 约 9.6MB
（device.xyxy.cfg / ctc.xyxy.cfg / word.*.cfg / model/emb）。

版本需求（全闭包取最大）：GLIBC_2.17、GLIBCXX_3.4.22。
主线 rootfs 用户态本就是原厂 glibc 2.23 基底（BUILD.md §3），
其 libstdc++.so.6.0.22 恰好提供 GLIBCXX_3.4.22 ——
**不需要 wake bundle 的新 glibc，turenproc 在主线 rootfs 上
按原厂 ABI 直接可加载**，内核换主线不影响用户态 ABI。
注意 turenproc 解释器为 `/lib/ld-linux-aarch64.so.1`，
rootfs 须保留该路径（原厂 rootfs 有）。

闭包内写死的外部路径（strings 全扫）：

| 路径 | 出处 | 主线影响 |
|---|---|---|
| `/system/workdir_asr_cn` | libturen 默认 workdir | 可用 `workdir=` 参数改道，不必建 /system |
| `/data/R2VbvCtc_dump.txt`、`/data/logs` | libturen/libr2base 调试 dump | /data 不存在时 fopen 失败，推定无害，未验证 |
| `/sys/class/leds/rgb_global/pixel` | libr2sbbf（波束方向写 LED） | 主线 LED sysfs 布局不同；路径不存在推定无害，存在则可能与自研 LED 控制打架，部署前须确认 |
| `/dev/__properties__`、`/dev/socket/property_service` | libproperty | 见 §3，缺失优雅降级 |
| `/dev/ashmem`、`/dev/socket/` | libandroid_cutils | 仅 ashmem/socket_local 函数内引用，turen 路径不调用 |
| `/proc/asound/cards` | 原厂 HAL find_snd | 垫片替换后消失 |

libspeech 无硬编码云端主机名（`wss://%s:%u%s`，地址来自
activation 注入的 options）；无凭证时 speech 对象 inert
（NOTES pass 6），但 VCS 每帧仍 Opus 编码并 putVoice。
旧 OpenSSL 1.0.0 在闭包内，出网面须隔离（见 §9）。

## 2. HAL 接口清单（垫片要实现的全部 ABI）

### 2.1 模块发现：hw_get_module

turenproc DataProviderMic::openDevice（0x408740）：
`hw_get_module("mic_array", &module)` → `module->methods->open
(module, "mic_array", &device)`（methods 在 module+32，
open = methods[0]）。

libandroid_hardware 的查找逻辑（反汇编 0xdb0 起）：

- 变体候选顺序：property ro.hardware.mic_array
  （hw_get_module 传 inst=NULL，键即 ro.hardware 加 class 名）
  -> ro.hardware -> ro.product.board -> ro.board.platform
  -> ro.arch -> default。
- 加载路径依次试 `/usr/lib64/hw`、`/vendor/lib64/hw`、
  `/system/lib64/hw`，文件名 `lib<name>.<variant>.so`，
  access(R_OK) 后 dlopen(RTLD_NOW)，dlsym("HMI")，
  校验 `HMI->id == "mic_array"`，把 dlopen 句柄写回 HMI+40。
- 原厂 rootfs 靠 `usr/lib64 -> lib` 符号链接命中
  `/usr/lib/hw/libmic_array.default.so`。主线 rootfs 须同样
  提供 `/usr/lib64/hw/`（链接或实目录），垫片放
  `libmic_array.default.so`。

HMI（hw_module_t）布局，垫片须逐字段复刻：

| 偏移 | 字段 | 原厂值 |
|---|---|---|
| +0 | tag (u32) | 0x48574454（"TMWH" 小端） |
| +4 | version (u32) | 1 |
| +8 | id (char*) | "mic_array" |
| +16 | name (char*) | "mic_array" |
| +24 | author (char*) | "jiaqi@rokid.com"（垫片可写自己的） |
| +32 | methods (hw_module_methods_t*) | { open } |
| +40 | dso (void*) | 加载器回填，垫片留 NULL |

### 2.2 设备接口：mic_array_device_t（224 字节）

原厂 open（HAL 0x118c）只 malloc+填表，**不开 PCM**；
start_stream 才 pcm_open。turenproc 实际调用的只有
+144/+152/+160/+184 四个槽位和 +120..+132 四个字段
（逐调用点核对），其余槽位填安全 stub 即可。

| 偏移 | 类型 | 含义 | 原厂实现 |
|---|---|---|---|
| +0 | u32 | tag | 0x48574454 |
| +4 | u32 | version | 0 |
| +8 | ptr | module 回指 | open 的第一参 |
| +112 | fn | close(dev) | free 残帧缓冲+结构体（turenproc 从不调用） |
| +120 | i32 | channels | 8 |
| +124 | i32 | sample_rate | 48000 |
| +128 | i32 | bit | pcm_format_to_bits(fmt)=32 |
| +132 | i32 | frame_cnt（实为字节数） | 15360 |
| +136 | ptr | 私有 | 原厂存 pcm*，垫片存自有状态 |
| +144 | fn | get_stream_buff_size(dev)->int | 返回 [dev+132]=15360，仅日志用 |
| +152 | fn | start_stream(dev)->int | pcm_open，0 成功/-1 失败；turenproc 失败重试 10 次、间隔 1s |
| +160 | fn | stop_stream(dev)->int | pcm_close；DataProviderMic 析构调用 |
| +168 | fn | finish_stream | 恒 -1（"finish stream is no use"） |
| +176 | fn | 未命名 | 恒 -1（"not implmentation"） |
| +184 | fn | read_frame(dev, buf, len)->int | 见 §2.3 |
| +192 | fn | 未命名 stub | 恒 -1 |
| +200 | fn | 未命名 stub | dev==NULL ? -1 : 0 |
| +208 | i32 | 残帧字节数 | 原厂私有，垫片可自用 |
| +216 | ptr | 残帧缓冲 | 同上 |

turenproc 侧日志格式佐证字段语义：
`[Mic.info] channels=%d, sample_rate=%d, bit=%d, frame_cnt=%d,
stream_buff_size:%d, frameSize:%d`（frameSize =
R2Turen::DataBlockSize() = 15360）。

### 2.3 read_frame 语义

原厂实现（HAL 0x12bc）：阻塞读满 len 字节才返回 0，
内部以 15360 字节为块 pcm_read、残帧 memcpy 拼接，
支持任意 len；pcm_read 返回 <=0 时打印 errno 并返回 -1。
数据零缩放直通（pcm_read+memcpy，无移位无增益，
AUDIO-FRONTEND §11.2）。

turenproc 每帧以 len=15360 调用。垫片应实现等价语义：
阻塞凑满 len、返回 0；内部 xrun 自行恢复并以静音帧
保持 10ms 节拍，**除致命错误外不返回 -1**（上层
TurenProc 喂帧循环对 readBlock 错误的处理未逆清，
不能假设它会重试）。

### 2.4 原厂 HAL 的 tinyalsa 调用（垫片替换后全部消失）

原厂 HAL 未定义符号仅 6 个 tinyalsa 函数：
`pcm_open / pcm_read / pcm_close / pcm_is_ready /
pcm_get_error / pcm_format_to_bits`。无 mixer 调用，
无 property 调用。start_stream 写死
`pcm_open(card=0, device=3, PCM_IN=0x10000000, &config)`，
config 静态表（HAL .data 0x11b08）：channels=8、rate=48000、
period_size=1024、period_count=8、format=7（该 tinyalsa
分支枚举中 7=32bit 容器，pcm_format_to_bits 0x45e0 核对）、
start/stop/silence threshold 均为 0。
find_snd（扫 /proc/asound/cards 按名找卡号）是导出符号
但 HAL 内部无人调用，死代码。

即：主线没有 hw:0,3 的 8ch 单设备（KERNEL.md §3a：
TODDR 单源 mux，PDM 与 loopback 是两个 mux 输入），
原厂 HAL 在主线上 pcm_open 必然失败或开错设备——
这正是垫片存在的全部理由。libtinyalsa.so.1 本身
（29KB）仍须在 rootfs 里满足 DT_NEEDED，可原样拷贝
原厂的，垫片不链接它。

## 3. property 链：不用垫，拷贝三库即可

调用链：turenproc → hw_get_module（libandroid_hardware）
→ property_get（libandroid_cutils）→ __system_property_get
（libproperty）。property 键只有 §2.1 的五个变体键。

无 property 服务时的行为（反汇编核对）：

- libandroid_cutils 的 .init_array 含 property_init，
  加载时即调 __system_properties_init：open
  `/dev/__properties__`，ENOENT 时读环境变量
  ANDROID_PROPERTY_WORKSPACE 取 fd，再失败返回 -1，
  property area 保持 NULL，不崩溃。
- __system_property_find 在 area 为 NULL 时返回 NULL，
  __system_property_get 返回 0 并写空串；
  cutils property_get 无默认值时返回 0。
- 于是 hw_get_module 五个变体键全落空，最终用
  `default` 变体加载 `/usr/lib64/hw/libmic_array.default.so`。

结论：libproperty.so + libandroid_cutils.so +
libandroid_hardware.so 原样拷贝，零配置。
（备选：自写三个 stub 库只提供 hw_get_module/by_class +
property_get 空实现，省 40KB 且去掉 ashmem 等死代码，
但要维护 SONAME 与符号面，收益小，不推荐首版。）

## 4. 8 通道格式与主线映射

### 4.1 turen 期望的帧

15360 字节/块 = 480 样本 × 8ch × int32，48kHz，10ms/块，
通道交织。device.xyxy.cfg：mic.num=8、audio.type=int32、
aec.mics=0,1,2,3（真麦，3cm 十字阵坐标
(-0.03,0)/(0,-0.03)/(0.03,0)/(0,0.03)）、ref.mics=6,7
（播放参考）、ch4/5 不被选用（inMics 只取 0,1,2,3,6,7
压紧成内部 6 路）。mic.big.0-3=4.5；参考增益按
AUDIO-FRONTEND §11.2 为 1.0（cfg 无 mic.big.6/7，
R2KeyValue::Mic 缺省 1.0；AEC-TUREN-RE §3 曾推断
mic.big.4/5=2.5 即参考增益，两文冲突，以 §11.2 的
libr2base 证据为准，但此点不影响垫片——增益在 turen
内部，垫片只喂原始 int32）。mic.delay 全 0，rdc=false。
R2In 换算 float = int32 × mic.big/1024（原厂内部标度
= s16 标度 ×64，§11.1）。

### 4.2 主线侧数据源（现行 xiaoya-frontend 实证）

| 路 | 设备 | 现行参数 | 垫片需要 |
|---|---|---|---|
| 麦 | /dev/snd/pcmC0D3c（hw:0,3，TODDR_A←PDM） | 4ch S32_LE 16k，period 2000 | 4ch S32_LE **48k** |
| 参考 | /dev/snd/pcmC0D4c（hw:0,4，TODDR_B←TDMIN_LB） | 2ch S32_LE 48k，period 6000 | 2ch S32_LE 48k（不变） |

- 麦 48k 可行性：refcap.c 模式 I 已按 4ch/48000 打开过
  pcmC0D3c（period 768）；PDM 驱动上限 48k
  （KERNEL.md §3a）。但现行前端跑 16k 是有原因的
  （mww/Gemini 16k 链），turen 模式下前端让出采集，
  麦切 48k 无冲突。
- 拼帧：out[i*8+0..3]=mic[i*4+0..3]，out[i*8+4]=out[i*8+5]=0，
  out[i*8+6..7]=ref[i*2+0..1]。ch4/5 填零（原厂是
  硬件合并的浮空槽，turen 不选用，零最干净）。
- 增益标度：§11.3 已对照——主线 int32/2^31 与原厂
  int32 容器同标度（麦 4.5x 后 0dB 差），垫片零缩放
  直通即可。PDM 有效位宽/对齐原厂侧本就未坐实
  （§11.2 未坐实项），主线 S32_LE 左对齐假设与
  现行前端一致。
- audio-route 路由（TODDR_A SRC=IN4、TDMIN_LB SRC=IN2、
  TODDR_B SRC=IN6）须在 turenproc 启动前设好，
  复用现有 audio-route 脚本；播放侧 48k 亦为参考
  有效性前提（loopback 16k 会锁 TDM 时钟，BUILD.md）。

### 4.3 四个声学未知（决定成败，须实测）

1. **两 PCM 相位相干**。原厂麦+参考同流同 period 到达，
   mic.delay=0，AEC 尾长仅 64ms（1024@16k），无对齐
   算法（aec.align=false）。主线两设备独立 open/start，
   起始偏移随机、可能差整数个 period。capture.c 注释
   实测：mic period 2000@16k + ref period 6000@48k 时
   参考-源相关 1.0，换 period 4096/768 相关跌到
   0.86/0.36 且 ERLE 约 1dB、无 xrun 报告——period
   尺寸对相干性是承重的。48k 麦的等价组合未知
   （候选：mic 6000 + ref 6000，或 mic 2000@48k +
   ref 6000，须逐组合测相关/lag）。
2. **静态偏移补偿**。若偏移稳定，垫片内对参考（或麦）
   做固定样本延迟环，参数可调；或改 device cfg 的
   mic.delay；或开 aec.align=true 走 libr2aliaec
   指纹对齐（max delay 4800@16k=300ms，休眠路径，
   未在原厂启用，效果未知）。优先垫片内可调延迟，
   不动原厂 cfg 语义。
3. **参考抽头点**。原厂槽 6/7 相对 Master/功放增益的
   位置未知（AEC-TUREN-RE §6）；主线 loopback
   （TDMIN_LB←IN2）的抽头位置若与原厂不同，
   参考电平随音量变化的规律就不同，AEC 每次调音量
   要重收敛，ref.mic.avg.threshold=3.0（原厂单位，
   极灵敏）的播放判定也可能失准。须测：固定播放、
   扫 Master 120-220，看参考 RMS 是否跟随。
4. **麦通道顺序**。主线 PDM ch0-3 到物理位置的映射
   未逐通道实测（AUDIO-FRONTEND §2.1 明示），原厂
   坐标按 (-x,-y,+x,+y) 排。顺序错位不影响唤醒
   （8 波束全覆盖）但波束方向/选路系统性旋转，
   远场增益可能打折。敲击/遮挡逐通道定序后，
   在垫片内做通道重排表。

## 5. 唤醒 socket 协议（已全解，真机验证）

全部 TCP 127.0.0.1，端口 = port0(默认 30000) + 偏移。
统一握手：连上后先发恰好 1024 字节（NUL 结尾名字+
零填充，内容除 "close" 外不校验），否则连接不注册、
无数据。原厂客户端名字：事件口 "turen.client"、
RPC 口 "rpc.call"。

| 端口 | 方向 | 内容 |
|---|---|---|
| 30200 | turen→client | 序列化 R2Event：int32 LE bodyLen + body（magic 0x76543210 起，type 在 body+12，须掩高字节；字符串 int16 长度含 NUL）。type 20=LocalAwake（带词字符串"晓雅晓雅"）、10=Comming、30=LocalStart、70=Sleep、80/81=Vad.Begin/End（每唤醒一对）、100=连接就绪 |
| 30201 | turen→client | 12 字节包，仅 type 10/60/70，**不含唤醒事件**，可不用 |
| 30003 | turen→client | BF.out tap：16k mono float32，160 样本/10ms=640B/块，无帧头按定长切。须在 ctc cfg `start.server=30003,30017` 开启。电平非归一化（语音峰值可达 float 25，Pass 8 实测），转 s16 须增益+限幅，不能直乘 32768 |
| 30010 | turen→client | Aec.out tap（AEC/NS 后多通道 float），同 start.server 机制，调试用 |
| 30002 | turen→client | 原始输入块回显（In.in），调试垫片拼帧的利器 |
| 30300 | 双向 RPC | 帧：int32 headLen + int32 magic 0x12345678 + int32 cmdId + 参数（int32/float32/字符串 int16 含 NUL）；响应 bodyLen+magic+返回值。cmd 10=pickup(bool)（AWAKE/SLEEP 软件门，不释放采集）、18=detectVoiceTrigger、21=disableEngine、4/5/6/7/8/9=词管理、12=openMic、16=voiceEnergy 等（NOTES pass 4 全表） |
| 30100 | turen→client | R2Log 日志口 |
| 30005 | client→turen | Cmd 输入口，常开不推数据 |
| 30017 | — | start.server 原厂值，Bf12 voip tap |
| 30008 | client→turen | Mics(In)：连上则输入块被 socket 数据替代（另一条喂帧路径，见 §7E 变体） |
| 30000 | turen→外部 | DataProviderSocket 主动连接的喂帧口（§7E） |

speech 未就绪不挡 type 20 推送（2026-12-08 turen-probe
真机证实：10→20→30 正常到达）。LocalStart 会因
speech 未准备好刷屏重试（约 16ms 一轮），日志量与
CPU 影响须在主线实测；原厂 idle CPU 至今未测。

启动参数：`turenproc 30000 xyxy`（位置式）或
`turenproc "port=30000" "device-name=xyxy"
"workdir=/path/to/workdir_asr_cn"`（KV 式，每对一个
argv；逗号不是分隔符，NOTES pass 7）。workdir 内
ctc.xyxy.cfg 改 start.server 开 30003。

## 6. 推荐方案 A：替换 libmic_array.default.so

### 6.1 垫片内部设计

单文件 C（约 400-600 行），只依赖 libc + ALSA 内核 ioctl
（复用 capture.c 的 pcm_open 写法：snd_pcm_hw_params
直 ioctl，无 libasound/tinyalsa 依赖），工具链现成交叉
编译，产物 SONAME=libmic_array.default.so。

- open：分配 224B 设备结构按 §2.2 填表，私有状态挂 +136
  （或结构尾部扩展，turenproc 只按偏移访问，尾部加
  字段安全；但 +208/+216 原厂残帧字段位置保留语义
  以防万一）。
- start_stream：开 pcmC0D3c 4ch/48k/S32_LE 与
  pcmC0D4c 2ch/48k/S32_LE（period 组合做成环境变量
  可调，默认候选 mic 6000/ref 6000，实测后定版）；
  两 fd 都 PREPARE 后尽量同步 START；丢弃首 0.5s
  settling（mic-test 既有经验）；任一失败返回 -1
  （turenproc 自带 10 次重试）。参考开失败时降级为
  参考填零继续（无 AEC 但能唤醒），不要整机聋。
- read_frame：以麦 fd 为节拍阻塞读 480 帧，参考按
  样本计数对齐读同等帧数（参考环缓冲吸收抖动，
  计数差超阈值时丢/补零并记日志）；拼 8ch 交织；
  参考固定延迟参数（环境变量，样本数，正负可调）
  在此施加；通道重排表在此施加。xrun 时
  PREPARE/START 恢复、该块填零、计数上报，不返回 -1。
- stop_stream/close：关两 fd、释放。stop 后可再 start
  （turenproc 析构才调 stop，但实现幂等）。
- 可观测性：垫片日志走 stderr（turenproc 日志同流），
  周期打印两路样本计数差、xrun 次数、参考 RMS——
  对齐调试全靠它。参数一律环境变量
  （TUREN_SHIM_MIC_PERIOD / REF_PERIOD / REF_DELAY /
  CH_MAP），调参免重编。

### 6.2 打包与服务

- rootfs 增：turenproc + §1 闭包业务库（约 9.5MB）+
  workdir（9.6MB，start.server 改 30003,30017）+
  垫片到 /usr/lib64/hw/ + usr/lib64->lib 链接（若无）。
  镜像体积：recovery 槽 16MiB 已紧（BUILD.md），
  turen 闭包+模型约 19MB 放不进 initramfs 镜像，
  只能进 NFS rootfs / 正式 rootfs 分区——这决定了
  它现阶段是 NFS 开发形态的功能，不是 recovery
  试验槽功能。
- 服务：仿 xiaoya-frontend-service 写 turen-service
  （supervisor respawn、日志、audio-route 前置）。
  与 xiaoya-frontend 互斥占采集：模式切换 =
  停一个起一个（原厂 systemctl stop turenproc
  实测 0.04s，切换延迟可忽略）。
- xiaoya-ai 侧：恢复 internal/turen 客户端（30200
  事件 + 30003 tap + 30300 pickup），与现行
  wake IPC 并列为 frontend=turen|wake 两模式
  （该形态 2026-12-08 已上线过，TASKS.md 有记录；
  后被整体删除，恢复需重新接线 controller/LED/
  模式同步，不是纯 revert）。

### 6.3 不做的事

不改 turenproc/libturen 二进制；不写内核 ALSA 合并
驱动（KERNEL.md §3a 的备选，垫片失败再议）；
不动 device.xyxy.cfg 语义参数（对齐补偿放垫片）；
不接 libspeech 云端（无凭证 inert + 出网隔离）。

## 7. 备选方案对比

| 方案 | 做法 | 优点 | 缺点 | 判断 |
|---|---|---|---|---|
| A 换 HAL .so | §6 | 单进程、契约面最小（4 槽位+4 字段）、turenproc 零改动、start 重试现成 | 须复刻 224B 结构布局；dlopen 失败 turenproc 直接起不来 | **推荐** |
| B 换 libtinyalsa.so.1 | 保留原厂 HAL，自写 tinyalsa 垫片把 card0/dev3 8ch 虚拟成两 PCM 合并 | HAL 残帧逻辑复用 | 要复刻 pcm_config/pcm 结构 ABI 与错误语义，面比 A 大；原厂 HAL 的 period 1024 写死与相干性要求冲突且不可调 | 不推荐 |
| C LD_PRELOAD 劫持 hw_get_module | preload .so 返回自有 module | 不依赖 /usr/lib64/hw 路径 | 环境变量注入脆弱，DT_NEEDED 三库仍须在，收益为零 | 不推荐 |
| D 内核 ALSA 合并 | 主线 axg-card 建模 loopback 硬件合并出 8ch PCM，原厂 HAL 直用 | 最"正统"，相位硬件保证 | 内核驱动工作量周级，违背先验证后投入 | 垫片验证失败再议 |
| E socket 喂帧 | 自研合并 daemon 监听 30000，turenproc 的 DataProviderSocket 主动连入（KV `port` 缺省 30000，先于 file/mic 被尝试，isOk 即采用）；daemon 先发一块 15360B 头（readHeader480x4x8 读掉丢弃）再流式发 15360B 块 | 零 ABI 复刻，合并代码与 A 共用，PoC 最快；daemon 可顺带做别的 | 多一进程且启动顺序敏感（daemon 没先起 turenproc 就落到 mic HAL 且不重试）；daemon 崩溃 turenproc 读帧永久失败无重连；每帧多一次 socket 拷贝（1.5MB/s，可忽略） | **PoC/验证首选**，长期用 A |
| F 文件喂帧 | DataProviderFile（file_start/file_end KV）喂录制 8ch 文件 | 离线验证 turen 闭包在主线 rootfs 能跑、模型能唤醒，零声学变量 | 只能离线 | 验证第一步 |

E 的细节已逆清：provider 选择顺序 socket→file→mic
（main 0x405714 起），socket ctor 读 KV `port`
（缺省 30000）openSocket 连 127.0.0.1，readBlock
定长读 DataBlockSize。30008 Mics(In) 是同类变体
（连上替代输入），但须 start.server 开启且语义
是"替代"而非 provider，优先级低于 E。

## 8. 工作量估计

以已有资产为前提（capture.c 的 ALSA ioctl 代码、
turen-probe、git 历史里的 turen 客户端、audio-route）。

| 阶段 | 内容 | 估计 |
|---|---|---|
| 0 离线冒烟 | 闭包+workdir 进 NFS rootfs，F 文件喂帧或 E 空流，turenproc 起、30200/30003 通、日志无缺库 | 0.5 天 |
| 1 合并核心+E PoC | 双 PCM 48k 采集+拼帧 daemon，30002 回显验帧格式，30200 真人唤醒，30003 听感/RMS | 0.5-1 天 |
| 2 对齐标定 | period 组合扫相关/lag、参考延迟定版、抽头点扫音量、通道定序 | 1-3 天（声学实测，家里安静时段制约） |
| 3 A 垫片化 | HAL .so + turen-service + 互斥切换 | 0.5-1 天 |
| 4 ai 接线 | 恢复 turen 客户端、frontend 模式开关、tap 电平转换、pickup 静音、LED/模式同步 | 1-2 天 |
| 5 验收 | 3m/5m 唤醒、播放中唤醒/不自打断、误报、CPU/RSS、长稳 | 1-2 天 |

合计约 4.5-9.5 天，与 KERNEL.md §3a 原估 3-7 天
（含对齐）量级一致；长尾在阶段 2/5 的声学验证，
不在代码。只做 A/B 对照（不 resident）可砍阶段 4，
约 3.5-7.5 天。

## 9. 风险清单

1. **目标冲突**：与 AUDIO-FRONTEND §1 自研定版冲突；
   resident 化等于唤醒链重新依赖闭源。须用户拍板
   定位（对照/过渡/常驻），否则做完也是悬置。
2. **相位相干不成立**：period 组合全测仍相关低 →
   AEC 效果打折、播放中唤醒失败。退路：aec.align=true
   指纹对齐、或 D 内核合并、或接受无 AEC 唤醒
   （安静环境仍可用）。这是唯一可能让方案整体
   降级的风险，且只能实测排除。
3. **参考抽头点不同**：音量相关重收敛、播放判定
   失准。退路：垫片内按 Master 音量对参考做
   增益补偿（读 mixer 值缩放参考样本）——可做，
   但先测清规律。
4. **LocalStart 刷屏/CPU**：speech 未就绪重试环
   在原厂 standalone 就存在；主线 CPU/RSS 未测，
   256MB RAM 下与 ai 共存须实测。退路：RPC
   pickup/disableEngine 时序、日志限流（30100
   不连即可，stderr 重定向丢弃）。
5. **出网面**：libspeech+libuWS+OpenSSL 1.0.0
   resident。无凭证推定不连，但未证。退路：
   turenproc 专用 uid + 防火墙出网封锁/网络命名空间，
   部署前抓包验证零外连。
6. **LED sysfs 副作用**：libr2sbbf 写
   /sys/class/leds/rgb_global/pixel。主线若存在
   同名路径会与自研 LED 打架；不存在则无害。
   部署前确认，必要时 bind mount /dev/null 遮蔽。
7. **镜像体积**：闭包+模型约 19MB，进不了
   recovery 16MiB 试验槽；正式 rootfs 分区规划
   须为它留位，或接受 NFS 形态专属。
8. **模型/词表冻结**：唤醒词只有晓雅晓雅/没事了
   （word cfg），改词靠 addWord RPC/改 cfg，
   效果上限即原厂；贾维斯等新词不在此链。
9. **崩溃恢复**：turenproc 崩溃 = 聋。supervisor
   respawn + ai 侧 30200 断线重连（历史代码有）
   + 健康检查（30003 帧流看门狗）须齐。
10. **授权/合规**：原厂闭源库再分发仅限自有设备
    自用，勿进公开仓库/镜像分发。

## 10. 验证顺序（建议，全部待用户批准后执行）

1. F 离线：NFS rootfs 放闭包+workdir，文件喂帧，
   turenproc 起、30200 收事件、30003 出帧。
   ——证 ABI/闭包/模型在主线用户态成立。
2. E PoC：合并 daemon 喂真麦，安静环境真人
   1m/3m 唤醒，30002 回显核对拼帧与通道。
   ——证采集映射与唤醒链。
3. 对齐标定：播放已知信号，扫 period 组合测
   参考-麦相关与 lag，定 REF_DELAY；扫 Master
   测参考抽头规律；敲击定通道序。
   ——证 AEC 前提。
4. A 垫片化 + 服务化，与 frontend 互斥切换。
5. ai 接线（若拍板 resident/过渡）+ 全验收：
   3m/5m、播放中唤醒、不自打断、误报率、
   CPU/RSS、24h 长稳、零外连抓包。

每步失败都有明确退路（§9），且前两步不碰现行
frontend 链路、可随时停。
