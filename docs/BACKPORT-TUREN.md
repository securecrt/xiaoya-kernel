# Backport 原厂 turen 方案（只研究，未部署）

日期 2026-12-11。结论：可行，只需重写 HAL 垫片层，算法库原样跑。

## 依赖清单
- turenproc (58KB launcher, aarch64, glibc) + libturen/libr2ssp/libr2base/libspeech
- libturen 传递依赖：librasr/librfe/libtfam/libztvad/libuWS/libssl1.0/libcrypto1.0/
  librlog/libfst.so.8/libr2sbbf/libr2fea/libr2am/libr2bbf/libr2aud/libr2aec/
  libr2aliaec/libtfrtl_lite/libopus/libfftw3f —— 全部从原厂 rootfs /usr/lib 拷贝，
  LD_LIBRARY_PATH 指向专用目录，不污染主线系统库。
- 配置：workdir_asr_cn 全套 cfg+模型，workdir 参数可重定向。

## HAL 垫片（唯一要写的代码）
turenproc 只 import hw_get_module（libandroid_hardware），经 mic_array HAL 取帧；
无 pcm_* 符号。垫片三件套：
1. libandroid_hardware.so 替代：实现 hw_get_module("mic_array") 返回自写
   hw_module_t，open 返回 mic_array_device_t，read_frame 填 480x8 int32 帧
   (15360B, 48kHz, 与原厂 libmic_array.default.so read_frame 0x12bc 语义一致)。
2. libproperty.so / libandroid_cutils.so 替代：property_get 返回默认值 stub，
   cutils 仅需被链接符号，逐个 nm -D 核对后 stub。
3. libtinyalsa.so.1：垫片内部不用 tinyalsa，直接 ALSA snd_pcm；但 turenproc
   NEEDED 它，提供空 stub 库满足链接即可（符号核对后）。

## 8 通道拼装
主线采集：PDM 四麦 (ch0-3) + loopback 参考 (ch6-7)，ch4-5 填零。
两路 ALSA 设备同为 48k，read_frame 内对齐：以麦克风帧时钟为准，
参考环形缓冲按样本计数配对（复用 xiaoya-frontend 已验证的配对逻辑）。
格式 int32 零缩放直通，增益由原厂 R2In mic.big 处理，不预放大。

## 唤醒/音频对接
- 唤醒事件：连 127.0.0.1:30200，发 1024 字节头 "turen.client"，读序列化事件
  (LocalAwake=20)。30201 Awake Event 备选。
- 处理后 mono：ctc cfg start.server 加 30003，BF.out tap 推 160 float32/10ms
  归一化块，无帧头定长读，x32768 转 s16 送 Gemini。零注入。
- RPC 30300 ("rpc.call")：setState/detectVoiceTrigger，命令 ID 未解，非必需。
- 独占麦克风：turenproc 占采集设备，xiaoya-frontend 须停用或改吃 BF.out。

## 风险/未知
- speech 未就绪时 LocalAwake 是否被 manager 丢弃未证，须真机连 30200 验证；
  必要时 stub libspeech 让其报 ready。
- libssl 1.0 与主线共存靠专用目录隔离。
- 闭源库长期依赖与用户"完全替换"目标冲突，定位为过渡/对照金标。
- CPU 占用原厂未测，部署后测 idle/唤醒负载。

## 实施顺序（待拍板）
1. 拷贝依赖+配置到 NFS rootfs 专用目录，ldd 全绿。
2. 写 HAL 垫片三件套，turenproc 起来不崩、30200 有监听。
3. 拼 8 通道，真人唤醒 + BF.out 转写验收。

## 部署记录 2026-12-11 晚（已部署音箱 10.0.0.111）
- 隔离目录 NFS rootfs /usr/local/lib/turen-backport（21MB：闭包库解引用+
  垫片四库+turenproc+workdir_asr_cn，ctc start.server=30003,30017）。
- 服务 turen-service（NFS+overlay 两处）与 xiaoya-frontend-service 互斥占麦；
  crash loop 5 次自动回滚 xiaoya-frontend（实测触发过）。
- 网页/config: wake_word.frontend_mode=xiaoya|turen，保存即切换服务；
  init 按 config 选前端。原厂模式 UI 显示原厂 CTC/波束链、隐藏 sherpa。
- 实测坑：argv 须独立元素（逗号整行丢弃）；lo 未起导致 127.0.0.1 bind 全失败
  （服务脚本拉 lo）；垫片 hw_params 须全 mask 初始化+exact period 6000；
  read_frame 成功返回 0 不是帧数。
- 验证：30200/30003/30017/30300 监听，BF.out 64KB/s float 出流，
  RSS ~53MB，稳态 CPU ~83% 单核，load ~0.8。真人唤醒待用户测。
  注意：turen 模式下 xiaoya-ai 尚不消费 30200/30003，唤醒不进 Gemini。
- 2026-12-11 21:06 接线完成：xiaoya-ai internal/turen 客户端连 30200
  事件（type@12，20=LocalAwake→onWakeWord）+ 30003 BF.out
  （160 float/10ms 聚合 40ms s16 帧→onMicFrame），仅
  frontend_mode=turen 启用。speech 门控实证：未就绪只跳过
  LocalStart(30)，30200 推送层无门控（type100/30 实测流动），
  无需 libspeech ready 垫片。部署 sha256 7b900157…，双连接
  ESTABLISHED、type100 已收。真人唤醒 type20 待用户测；
  若 type30 流动而 type20 永不来，再做 speech 垫片。
- 2026-12-11 21:14 事件帧解析修正：type 字段低字节才是类型，高字节带打包值（真机 Comming=0xaf00000a，旧抓包 0xac800000|type）；client.go parseEvent 改取低字节，Comming(10) 不再被 30s 节流吞掉。部署 sha256 a8be0975…，只重启 ai-service，待真人唤醒验证 LocalAwake(20) 进 Gemini。

## AEC 参考对齐实测（2026-12-11 晚）

- 垫片补齐设计项：两 PCM 先 PREPARE 后背靠背 START（原厂单流
  同步帧的等价做法）、`XIAOYA_REF_DELAY_SAMPLES` 参考延迟参数
  （turen-service 读 `/etc/xiaoya/turen-ref-delay`）、5 秒周期
  计数/电平日志（mic/ref RMS dBFS）、`XIAOYA_HAL_DUMP` 帧 dump。
- 帧 dump 互相关（Master 170 噪声播放）：回声 lag 约 80–100
  样本 @48k（1.7–2.1 ms），四麦一致；两路时钟相干无漂移，
  ref-mic 计数差 200–1100 是 period 交付相位不是起始偏移。
  参考电平播放时 -26dBFS，健康，非门限问题。
- ERLE 扫延迟（Master 170 噪声 14 s，BF.out RMS，ai 停用独占
  tap）：delay 0 late(10–14s)=0.0081（base 0.085）最优；
  -2400 late=0.059、+1200 late=0.072、+2400 late=0.038、
  +3600 late=0.015。定版 delay=0，与原厂 mic.delay=0 一致。
- BF.out 电平：空闲/吵闹 base RMS float 0.06–0.17（唤醒归一化
  增益冻结放大环境声），播放残余收敛后 0.008。client 直乘
  32767 时噪声 RMS 2000–5600，超 activity 门限 2000 致会话
  不退；改标度须先测真人语音 BF.out 电平，勿盲目缩放。
- 构建坑：新工具链头文件把 strtol/atol 重定向到
  __isoc23_strtol（GLIBC_2.38），音箱 glibc 旧，垫片改自写
  parse_long；build.sh 已加 GLIBC 版本检查。
- BF.out 标度定版（离线证据，AUDIO-FRONTEND.md 11.1/11.2）：
  wire float = 预唤醒增益波束原厂单位/32768，原厂单位 = 64x
  s16 标度，故 s16 = wire x512（语音峰值 wire~25 -> 12800）。
  client.go 原直乘 32767 是 64 倍过热、全削波，已改 x512
  并部署（sha256 f350b9c2…，vet/test 过，ai 重启双连接正常）。
  这解释对话断续/自打断/会话不退：噪声 RMS 被放大到
  2000–5600 超 activity 门限，语音峰值硬钳。
- 原厂参数证据汇总：mic.delay 全 0、aec.align=false（不用
  libr2aliaec）、AEC tail 1024@16k=64ms、frame 256、
  ref.mic.avg.threshold=3.0、bf.out.scale 缺省 1.0、
  HAL period_size=1024/period_count=8/format 32bit、
  read_frame 15360B=480x8 int32 10ms 同步帧零缩放。
- BF.out 标度定版（离线证据，AUDIO-FRONTEND.md 11.1/11.2）：
  wire float = 预唤醒增益波束原厂单位/32768，原厂单位 = 64x
  s16 标度，故 s16 = wire x512（语音峰值 wire~25 -> 12800）。
  client.go 原直乘 32767 是 64 倍过热、全削波，已改 x512
  并部署（sha256 f350b9c2，vet/test 过，ai 重启双连接正常）。
  这解释对话断续/自打断/会话不退：噪声 RMS 被放大到
  2000-5600 超 activity 门限，语音峰值硬钳。
- 原厂参数证据汇总：mic.delay 全 0、aec.align=false、AEC
  tail 1024@16k=64ms、frame 256、ref.mic.avg.threshold=3.0、
  bf.out.scale 缺省 1.0、HAL period_size=1024/period_count=8/
  format 32bit、read_frame 15360B=480x8 int32 10ms 同步帧零缩放。
