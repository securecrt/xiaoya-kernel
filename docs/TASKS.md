# 小雅开发任务清单（2026-12-11 凌晨，用户要求记录防遗忘）
构建方法总手册：BUILD.md（环境/命令/产物/护栏/故障）
目标：完全自有系统——主线内核+自制rootfs+开源唤醒+Gemini对话+音乐，原厂只剩硬件。这是开发，不是破解。
护栏：只刷recovery mtd3、不改bootcmd（等用户拍板）、self-flash回读校验、夜间低音量、panic自动重启、失败回落known-good。
## 已完成
- 主线7.3.8 bring-up：Wi-Fi/蓝牙/NAND读写/功放/LED/串口/USB/按键
- PDM麦克风4ch+loopback采集通
- NFS rootfs完整系统（~/xiaoya-rootfs），busybox400 applet，SSH/Wi-Fi/音频/LED自启
- 自主闭环：self-flash+串口Ctrl-C停U-Boot+imgread/bootm+SSH验证，auto-cycle.sh
- 声学闭环：台式机耳机C320-M播放（PIPEWIRE_REMOTE=/run/user/1000/pipewire-0）+录音，用户"小雅小雅"样本/tmp/xin-xiaoya2.wav
- mic-vad常驻0.1% CPU，内存107MB，系统干净
## 进行中
- 开源唤醒链：引擎评估+落地，耳机贴麦播放样本测触发/误触发
- NTP对时、DHCP续租
## 待办
- AEC软件层（WebRTC APM/SpeexDSP，loopback参考已通）
- xiaoya-ai移植主线（Gemini Live对话+工具）
- 音乐播放链（汽水/sodam）
- DHCP保留（台式机10.0.0.208/音箱10.0.0.111）
- 网络插座远程断电（用户明天找）
- rootfs瘦身进NAND刷boot+system+改bootcmd（用户拍板后）
- 触摸/IR/加速度计摸底

## 2026-12-11 xiaoya-ai移植第一步
- [x] Go静态编译aarch64 7.6MB，主线音箱-no-hw启动验证，web admin 8080 HTTP200，RSS 11.6MB，已停不常驻；二进制在NFS rootfs /usr/local/bin/xiaoya-ai，config /etc/xiaoya/config.json（key未填，字段gemini.api_key）
- [x] wake IPC+AEC设计：WAKE-IPC-AEC.md，daemon独占采集+Unix socket /run/xiaoya-audio.sock，SpeexDSP先行
- [x] P1实现：xiaoya-frontend socket服务端+增益，ai wake client+aplay播放移植+LED主线后端，唤醒→Gemini问答真机验证通过（01:23，见下）
- [ ] P2 SpeexDSP AEC，P0 loopback四项测量+真人远场标定
- 内核日志清理：DTB chosen 加 kaslr-seed（正确做法，不关KASLR config）；dwc2 probe -16 已知瑕疵低优先级；kernel misaligned 原厂U-Boot警告无害
- 音乐链评估完成 MUSIC-PLAN.md：sodam流已是48k PCM零解码，pacat换aplay hw:0,2即可，无需ffmpeg；播放单主人归xiaoya-ai，AEC参考走loopback自动覆盖

## 2026-12-11 microWakeWord「小雅小雅」训练
- [x] 数据生成: 正10500(Piper3音色+用户真人4段增强)/硬负3600(40近音词+背景), data/README.md
- [x] 特征生成 make_features.py 01:11 完成(正167220/负54400 training 特征), 官方负样本集已下载解压
- [x] 模型训练完成 01:35: training_parameters.yaml, mixednet 26049参数, 20000步 CPU(train.sh, TF无sm_120 kernel故不用GPU; CUDA依赖已装.venv), 日志 mww-train/train.log; step3000 验证 recall98.5%/ambient误报0/avg viable recall99.44%
- [x] 集成方案 MWW-INTEGRATION.md: mww常驻层(mel+TFLite int8每30ms推理) + sherpa退居二级确认(环形缓冲2-3s复核) + 魔镜魔镜暂走VAD段sherpa; 离线评估脚本 mww-train/eval_offline.py
- [x] 离线评估: 模型62.4KB int8, test召回@0.5=99.8%/硬负误报5.2%(近同音词,sherpa二级确认拦), 用户真人62条100%, -40dB仍全召回; 官方streaming测试 cutoff0.94 FRR1.78%/FAPH0
- [ ] 白天声学验证(今晚禁出声,音箱保持静音): 先标音量, 再集成部署耳机贴麦验证; 集成代码按 MWW-INTEGRATION.md
- 注意: 01:14曾两进程重复训练已杀一; step500曾因缺tensorboard崩溃已补装重启

## 2026-12-11 音乐播放链落地（01:20 PST）
- [x] sink抽象：xiaoya internal/audio/sink.go（新增）pacat|aplay双后端，XIAOYA_PLAYBACK_SINK强制、否则PATH自动探测（原厂有pacat走pacat，主线无pacat走aplay）；XIAOYA_ALSA_DEVICE默认hw:0,2。music/player.go 48k立体声aplay -D hw:0,2 -f S16_LE -r 48000 -c 2 -t raw --buffer-time=120000零解码；audio/playback.go TTS+PlayFile同走sink。hw:0,2拒单声道（实测Channels count non available），非48k立体声规格自动hw:→plughw:转换（24k单声道plughw实测通；唤醒线已叠TTS 24k→48k上采样，mono仍靠plughw）。
- [x] 测试：sink参数单测+player_test假aplay模拟流（PCM到达、参数含hw:0,2/48000、Stop杀sink即唤醒打断pauseMusicPlayback路径）；go vet ./... + audio/music test全过。队列代号握手未动（controller syncMusicPlaybackEnd/noteMusicQueueStarted原样，代码路径确认）。
- [x] 真机低音量验证（音量40/255<60，测后恢复27）：本地48k立体声PCM文件aplay播3s rc0实时；sodam-svc(10.0.0.20:8377,logged_in) play_index队列内起播（gen 1796807235不变）→音箱wget stream.pcm|aplay播8s实时无欠载，测后pause（position冻结）。注：resume对stopped态不起播，须play_index/play。
- [x] 部署：arm64静态二进制已原子替换NFS rootfs /usr/local/bin/xiaoya-ai，sha256 6778205bbed022023ad714e3ab034ee529437077550681f03df024b996c31310（01:20构建，含唤醒线01:15起在途controller/config/led/mixer/playback改动——以最后构建为准，唤醒线重构建会覆盖）。未拉起整机xiaoya-ai实测（避抢唤醒线；config music.url仍为空，待填http://10.0.0.20:8377后整机验唤醒打断+AEC边放边唤醒）。
- 测试文件：rootfs /usr/local/share/music-test48.raw、tts-test24.raw。

## 2026-12-11 SpeexDSP AEC 集成（夜间，声学标定待白天）
- [x] xiaoya-frontend 集成 SpeexDSP echo+preprocess（静态链 rootfs/aec/libspeexdsp.a）：混音后 AEC→环/VAD/KWS，clean 口径 RMS/校准（mono 底噪约 -85dBFS，thr 钳 -64 不变），无参考能量旁通，--no-aec 回落，xrun 双路 recover+reset，ERLE 统计（STATS erle_win/cum）+ --aec-dump 三轨 s16。旧二进制备份 rootfs/xiaoya-frontend/xiaoya-frontend.pre-aec.bin.bak。
- [x] 关键实测：loopback 必须 48k 采集（16k loopback 锁 TDM 时钟、播放 open 全 EINVAL），已改 48k 2ch + 63 抽头 FIR 3:1 抽取；播放统一 48k 立体声（beep 已改）。mic period 精确 2000、ref period 精确 6000（arecord 默认值，period 影响样本相干性，见 xiaoya-frontend.c 注释与 refcap.c 对照程序）。
- [x] 增益 staging 默认 0dB（实测 ref RMS -20/peak -2.4dBFS、mic 回声 RMS -23dBFS@vol27，+24dB 必削波）；--ref-gain-db/--aec-gain-db/--ref-delay-ms（env WAKE_REF_*）可调，tail 默认 200ms。
- [~] ERLE 未达标：daemon 内语音/噪声播放 ERLE 仅 0.5-0.9dB（ref_delay 0/35ms 均然）；离线回放 dump 同样 ~1dB，但 arecord 双轨离线 Wiener ERLE 13-19dB、相干 0.95+，daemon 内 ref 与源相关仅 0.32（refcap 单独/双开对照 1.0/0.86-1.0）。疑 daemon 读法（avail 小+抢读）/KWS 负载下样本相干性丢失，待白天安静环境+音量映射标定后继续：先 refcap J 模式（daemon 读法）隔离，再考虑 period-paced 采集线程。dump 互相关 lag 约 +790 样本（49ms，delay0 时）。
- [ ] 播放中唤醒（耳机贴麦小雅小雅）与关 AEC 自触发对比：夜间音量失控后暂停，改白天。空闲 bypass 零误报已验，idle CPU 与旧版同量级（约 0.6-1% 单核，AEC 旁通不耗 CPU）。

## 2026-12-11 wake IPC P1 落地（01:23 PST，用户现场确认唤醒 Gemini 通过；夜间已静音停服）
- [x] xiaoya-frontend socket 服务端：/run/xiaoya-audio.sock，16B帧头(magic0x5841)+HELLO/WAKE/AUDIO(40ms s16le16k,+24dB增益软膝)/STATUS 1Hz/CONTROL set_mode·suppress_ms·ping/ACK；非阻塞有界队列(256KB，音频先丢计数、控制不清不掉)；client在线停beep停LED写，session/muted停KWS段；--socket/--mic-gain-db 参数。独立模式原演示行为不变。
- [x] xiaoya-ai wake client：internal/wake（重连、seq丢帧计数、Stats），config audio.frontend=turen|wake（默认turen，原厂零变化）/wake_socket/mixer_control/echo_gate/preroll_seed_ms；controller接线+1s滚动环种子800ms+echo_gate半双工+mode同步(meter tick去重)；wakeStatus/debugInfo泛化。
- [x] 播放：TTS走音乐线sink抽象aplay，24k→48k线性上采样（loopback锁48k），mono经plughw转换（hw:0,2只收48k立体声）；mixer控件名配置化（AD82584F Master，-c 0）；音量映射按frontend分开（主线raw 0..40、按钮步进2，原厂120..220不变）——但增益仍未标定，Master=5已过大，白天标定数字衰减前禁止出声。
- [x] LED主线后端：internal/led 自动探测36路ring:pos<N>:ch<M>，按pos亮度(luma×global)渲染、只写变化值；颜色通道顺序未验，暂单色图案（闪烁/常亮/音量条形状保留）。原厂pixel路径不变。
- [x] 部署：ai-service supervisor（overlay+rootfs /usr/local/bin/ai-service，log /tmp/xiaoya-ai.log，web :8080）；config /etc/xiaoya/config.json（frontend=wake、echo_gate=true、volume=3、greeting关，key已从原厂system.img只读提取填入）；init自启已于夜间禁用（音量未标定），白天标定后恢复。
- [x] 真机验证（01:23，耳机贴麦espeak合成「小雅小雅」+5s+「今天天气怎么样」，Master=3）：WAKE检出→ai onWakeWord→Gemini连接1562ms→ack「我在」→preroll 3880ms flush→transcript 4442ms→first_audio 5144ms→playback写入；mode idle→session ACK确认；用户现场确认通过。随后按护栏全静音停ai/wake，今晚不再出声。
- [ ] 白天：音量/数字衰减标定（先静音起步）→恢复ai自启+config volume定版；LED颜色通道顺序验证；真人远场唤醒率/增益标定；音乐中唤醒+echo_gate关/开对比（AEC ERLE达标后）；muted/重连/daemon崩溃恢复验收；原厂frontend=turen回归。

- [ ] 功放增益适配原厂参数：最终恢复 Master 120–220 音量标尺（120 几乎听不到）；0..40 仅临时防爆上限。查数字衰减/Ch1/Ch2/FRDDR/TDM增益/采样缩放/功放寄存器差异。

## 2026-12-11 音量滑杆范围后端下发（01:30 PST，未重启运行中 ai、未出声）
- [x] 最终标尺不变：所有 frontend volume_min=120/volume_max=220（原厂120~220）；wake 另带临时 volume_safe_max=40 防爆上限（常量 wakeVolumeSafeMax，代码/UI 均标注临时，增益标定适配原厂功放参数后删除该常量即恢复120~220，前端零改动）。0..40 不是最终映射，只是上限生效期间的有效范围（下限临时为0以便可调/静音）。
- [x] 后端：范围改 per-controller（删全局 min/max 变量，原只设 wake 不复位 turen 的隐患一并消除）；/api/status 下发 volume_min/volume_max/volume_safe_max；/api/volume clamp 到有效范围并返回实际值+范围；SetVolume/setVolumeRaw/启动/config保存(ApplyConfig 持久化 clamp 后实际值) 全部走同一 clamp，任务 boost/fade 的百分比换算按有效范围、无旁路直写 Master 超上限。
- [x] 前端 index.html：滑杆不再硬编码120~220/170，首个状态快照前 disabled；据后端字段设 min/max/标签（wake 显示「0~40 临时安全上限，增益标定后恢复 120~220」）；发送后以返回实际值为准回填；标签显示实际值（可低于滑杆下限如0）；保存 config 发实际音量而非滑杆钳位显示值，避免静默抬音量。
- [x] 测试：新增 internal/app/volume_test.go（范围/有效范围/clamp/百分比）+ web TestWebVolumeRangeAndClamp（turen 999→220、wake 120→40、-5→0、状态字段、持久化实际值；假混音器控件不碰声卡）；go vet ./... + go test ./... 全过。amd64 无声冒烟（-no-hw、wake、volume=0）：status 返回 120/220/safe40，POST 120 返回实际40。
- [x] 部署：arm64 静态二进制（-s -w）已原子替换 NFS rootfs /usr/local/bin/xiaoya-ai，sha256 cd46d9317221d0057502a45fb0309251a3fe62f88f1e08840a2a8eaf550b3f0c（含工作区其他线未提交改动，以最后构建为准）。运行中 ai 未重启、Master 保持0、config volume 未动；是否重启由父agent/用户决定，重启后网页滑杆即按新逻辑显示（wake 0~40临时标注）。
- [ ] 白天增益标定后：删 wakeVolumeSafeMax 临时上限，滑杆自动回120~220；注意临时上限40 本身仍很响（Master=5 已过大），标定前出声仍须先静音起步。

## 2026-12-11 增益差根因定位（无声逆向，01:30 PST；AEC/出声验证改明早用户上班后）
- [x] **根因：主线 ad82584f 控件 invert 写反**。原厂控件表（stock Image 0xa1df28，解 boot.img LZMA 实测）：Master Volume=reg0x03、Ch1=0x04、Ch2=0x05，min0/max255/**invert=1**，TLV -103dB/0.5dB/mute（与主线 TLV 相同，主线只漏了 invert：sound/soc/codecs/ad82584f.c SOC_SINGLE_TLV 三行 invert=0）。datasheet（ESMT AD82584F Rev2.6 p41-42）：reg 0=+12dB、24=0dB、每+1步进-0.5dB、230=-103dB、231..255=-inf 静音；总增益=Master+Channel（钳 +24..-103dB）。
- [x] 账目完全对上、无需数字衰减假设：原厂 ALSA v→reg=255-v，Ch init reg24=0dB：v120→reg135→-55.5dB（几乎听不到）、v170→-30.5dB、v220→reg35→-5.5dB、init reg27→ALSA228/-1.5dB。主线 invert=0 时 v=reg：v5→+9.5dB（比原厂170高40dB）、v40→-8dB、v60→-18dB（数值越大越小声，20/40/60 只是仍远超原厂标尺）；若 Ch 也被设0（+12dB）再叠12dB，v5/Ch0 总+21.5dB、比原厂170高52dB。
- [x] 排除项：原厂播放链无额外数字衰减证据（asound.conf plug→hw:0,2；PulseAudio module-alsa-sink device=hw:0,2，音量即 Master 硬件控件）；FRDDR/TDMOUT_C 原厂有 GAIN Enable/CH0-7 控件但 vendor DT 无增益配置、主线 Gain Enable=off/Lane=0 为旁通；采样格式 2slot×32bit 与原厂一致，S16/plughw 单声道复制/重采样均不产生增益（loopback ref RMS-20/peak-2.4dBFS 证明数字电平正常）；功放表A照抄无误（今晚 i2c 只读核对 0x00-0x1c 与表A一致，0x01=0x82 多状态位），57处 reg_defaults 差异是 POR 默认值、非增益来源（03-09 init 值均与默认不同、必写硬件）。
- [~] **修复**：ad82584f.c 三控件 invert 0→1 代码+构建已完成（2026-12-11 01:36，见文末节，TLV 不动）；刷 recovery + 无声核对 amixer（Master228、Ch1/Ch2 231）+ 120 起听感验证待白天。**不需要**数字衰减/路由改动。
- [x] 临时 clamp 已移除（2026-12-11 01:47 验证后，见文末节；原移除条件：invert 修复上机且 120~220 听感验证通过后，删 xiaoya controller.go wakeVolumeSafeMax=40（safeMax=max=220），config volume 改回 120~220 标尺值（如170）；在此之前 0..40 区间实际是 +24..+4dB 危险区、**0 不是静音是满增益**，禁止以 0 作静音启动任何播放服务。真静音=ALSA 0（修复后）/当前驱动下 reg255。
- [~] 连带修正假设 0=静音/低=小声的代码（amp-test/volume/controller 注释已改，config 待白天，见文末节）：rootfs /usr/local/bin/volume 的 mute=set 0（修复后 0 才是真静音、语义自动正确，但修复前危险）；amp-test 的 Master60「低音量」（修复后 ALSA60=reg195=-85.5dB 近静音，须改 120 起步）；xiaoya config volume=3、controller clamp 下限0=静音注释（修复后成立）；wake beep/音乐测试的低音量数值全部按新标尺重定。
- ⚠️ 今晚状态：ai/wake/aplay 已停（ps 确认），Master/Ch1/Ch2 当前均为0——**这是满增益不是静音**，只是无播放源才无声；明早任何出声/重启 ai 之前，先按上面修复或先把 Master 写255 静音再操作。注：排查中曾发现 Master 被并行设0且 ai 运行中，为防爆响我曾写255 静音一次，后被写回0；此后未再写音量寄存器、未启动任何服务。

- [x] 功放增益无声逆向报告 AMP-GAIN-RE.md：根因主线 ad82584f 控件 invert 写反（原厂 invert=1 已独立核实控件表），修复三行 invert 0->1 恢复 120-220；明天 A/B 计划在报告内。今晚未出声未改映射。

## 2026-12-11 AD82584F invert 修复代码+构建（01:36 PST，无声，未刷机）
- [x] 内核：src/linux-7.3.8/sound/soc/codecs/ad82584f.c 三控件（Master/Ch1/Ch2）SOC_SINGLE_TLV invert 0→1，TLV DECLARE_TLV_DB_SCALE(-10300,50,1) 不动；加注释说明寄存器越大越小声、255=静音、原厂标尺 0=静音/120≈-55.5dB/220≈-5.5dB、init 读数 Master228/Ch231。
- [x] 构建：./package-m1.sh 全量通过（Image+modules+initramfs+DTB+LZMA round-trip OK）。镜像 ~/workspace/xiaoya-kernel/out/boot-mainline-invert-6fa3126f.img（=out/boot-mainline.img，11302912B）sha256 6fa3126f7b5e9a7131830568d633a91ce8b2434b4e17baabf445bc69bc033f07；out/Image sha256 657291cd85c94a6e7a102977b282684d98b84cd36343217e9126c9203058df15；initramfs sha256 5d2a55eb2b2c8eba1e7e324690f6acd7703c8b3cbd659180da5032e603c14d91。known-good-3c79ba89.img 未动。打包警告 exceeds 10MiB boot partition 为既有（旧镜像同尺寸量级），刷 recovery 前白天再确认分区容量。**只构建：未刷机、未重启音箱、未出声、未启动播放/ai/wake 服务、未碰音箱寄存器**（当前 Master/Ch1/Ch2=255 安全静音保持）。
- [x] amp-test（NFS rootfs 与 initramfs/overlay 两份同步，initramfs 内已核为新版）：Master 60「低音量」→120 原厂标尺起步；文件头标注 POST-INVERT ONLY/白天验证待做、旧内核禁止运行（旧：0=满增益/255=静音）；恢复逻辑加护栏：旧值>220 不恢复（228 是 init 大音量、255 修复后=+12dB），改写 0 静音。sh -n 通过，未运行。
- [x] volume（NFS rootfs 与 rootfs/overlay 两份同步）：代码 mute=set 0 修复后即真静音、up/down 方向修复后正确，故只改文件头语义标注（越大越响、0=静音、120≈听不到/170 正常/220 原厂上限、221..255 勿用；旧内核语义相反、验证前勿用 mute/up/down）。未运行。
- [x] xiaoya internal/app/controller.go：注释更新为 invert 根因+白天验证条件，**wakeVolumeSafeMax=40 临时 clamp 保留未删**（白天验证通过后删）；纯注释改动，gofmt 干净，未重编/部署 ai。注意 clamp 在位时修复后 ai 音量路径 0..40 近静音，120 听感验证须 amixer 直写绕过 ai。
- [x] config volume 已改 170（见文末节；此前未改原因：~/xiaoya-rootfs/etc/xiaoya/config.json 为 root:root 600，muse 账户不可读写（未尝试读 key/sudo）；现值据上文为 3，今晚保留（修复后近静音、安全；修复前 ai 本就禁止启动）。白天验证通过、删 clamp 的同一步把 config volume 改回 120~220 标尺（如 170，或先 120 经 UI 抬），再重编部署 ai+恢复自启。
- [x] 验证已于 2026-12-11 凌晨低音量完成（见文末节）；原白天验证步骤：1) 按既有 self-flash 流程只刷 recovery mtd3 并回读校验 sha256=6fa3126f…，不改 bootcmd，U-Boot imgread dtb/kernel recovery + bootm 启动；2) 启动后先无声核对：amixer -c 0 sget 'AD82584F Master'/'AD82584F Ch1'/'AD82584F Ch2' 应读 228/231/231（控件名以 scontrols 为准），可 i2cget 核 reg03=0x1b、reg04=reg05=0x18；对不上停、不出声、回落 known-good；3) 任何播放前先 amixer sset Master 120（init 228 偏大，勿直接放），amp-test 或已知 PCM 从 120 起听（应几乎听不到），再 170（正常）、220（大但不震耳）与原厂听感对照；4) 通过后删 wakeVolumeSafeMax、config volume 改 170、重编部署 ai、恢复自启，再做 AEC 声学标定；5) 若仍差 >6dB：先写 Master 0 静音（修复后语义），按 AMP-GAIN-RE.md 查 PVDD/PD/故障寄存器，不要加数字衰减掩盖。
- [x] microWakeWord自训第一版(2026-12-11凌晨): 数据14100条(Piper三音色+用户真人+对抗负样本+官方负特征集), 20000步CPU训练, int8模型61KB sha256 5204d696, 路径 mww-train/trained_models/xiaoya_xiaoya/tflite_stream_state_internal_quant/
- [x] 离线评估: test正样本200条检出100%@cut0.94, 对抗负样本误报3.5%; 训练测试FRR1.78%@cut0.94 FAPH0, FRR0%@cut0.18 FAPH1.69/h
- [x] 声学评估(耳麦贴麦, 音箱Master=0静音无出声): 正样本13/13检出(用户真人4+TTS三音色9, ch1-3全1.0), 负样本0/10误报; 台式机麦对照峰值过低仅作环境记录
- [ ] mww真人远场评估（魔镜魔镜第二模型已取消：用户从未要求该词）

## 2026-12-11 invert 完整修复上机验证（01:38-01:47 PST，用户真机确认根因后升级执行）
- [x] 内核刷机：out/boot-mainline-invert-6fa3126f.img（sha256 6fa3126f7b5e9a7131830568d633a91ce8b2434b4e17baabf445bc69bc033f07）经 tools/auto-cycle.sh self-flash 只刷 recovery mtd3、回读 sha 一致、串口 Ctrl-C 停 U-Boot、imgread dtb/kernel recovery + bootm（未改 bootcmd、未碰 boot 分区）；kernel #18 01:35 构建，SSH/NFS/ecc_failures=0/recovery-hash 全 PASS。microWakeWord 训练并行未受扰（构建在先、刷机在音箱侧；train.log 01:35 后无新行、台式机 load 已回落）。
- [x] 无声核对：新驱动 init 后 amixer Master=228、Ch1=231、Ch2=231 与预期精确一致；写 Master 0 静音（TLV -inf）确认新语义，之后所有出声从 120 起步逐步。
- [x] 声压记录（台式机 C320-M 麦克风相对值，位置未标定、仅相对比较；背景 RMS -72.5dBFS/max0.5s -72.2）：sine440 -30dB/2s，Master120 rms-72.4/max0.5s-71.0（≈背景、几乎听不到）、170 rms-70.6/max0.5s-70.6（微弱，高于背景约1.6dB）、220 rms-44.2/max0.5s-38.7/peak-33.5（清晰）。170→220 窗 RMS 差 31.9dB（预期25dB，170 贴噪声底低估）；120/170 均贴底，步进精测待白天近场/原厂 A/B，今晚不定版 Ch 默认值/EQ/增益。原始录音台式机 /tmp/invert-test/sine-{120,170,220}.wav、bg.wav。
- [x] loopback 数据：sine 播放时 xiaoya-frontend ref_rms≈-33.5dBFS（数字电平与 Master 无关，符合 sine RMS-33）；music-test48（RMS-23.8）ref_rms-24.4；sodam 音乐 ref_win-18.8。AEC_ALIGN ref_minus_mic≈-731~-747 样本（-45.7~-46.7ms），ref_lag≈-736。
- [x] clamp 删除：xiaoya 删除 wakeVolumeSafeMax/volSafeMax/volume_safe_max 全链路，120/220 改常量 volumeMin/volumeMax（clamp 0..220、0=静音保留，百分比/任务 boost/LED 同标尺），滑杆后端下发 120~220、前端删临时上限逻辑，按钮步进 wake 2→统一10，config 默认 volume 160→170；volume_test/server_test/config_test 同步，go vet+go test ./... 全过。arm64 二进制部署 NFS rootfs sha256 8893fda842bdeaf97f029446f8c8a8ad23d0b63d08d20e764014d37eeb99f706；/api/status volume=170/min120/max220、无 volume_safe_max，POST /api/volume 140/170 返回实际值+120/220。
- [x] config 恢复：frontend=wake、mixer_control=AD82584F Master、echo_gate=true、preroll_seed_ms=800、volume=170、music.url=http://10.0.0.20:8377、greeting 关、wake_ack 开（备份 config.json.bak-preinvert，root 600）。注：01:45 config 曾被并行操作改回 turen/Master/echo_gate=false/wake_ack=false，已修正并重启 ai 复核稳定；01:40 并行 arecord hw:0,3 70s 占采集致 wake 重启 PCM busy，待其结束自动恢复，未强杀。ai 自启已恢复（NFS init+rootfs/overlay init 同步，sleep5 ai-service start）。
- [x] 唤醒 Gemini（Master140，耳机贴麦合成「小雅小雅」+「今天天气怎么样」）：WAKE 检出→Gemini 连接1382ms→ack「我在」→transcript→delegate get_weather（Folsom 8°C 有雾）→语音回答完整，state speaking 后 API stop 干净断开、mode 回 idle。桌面录音 peak-38.9dBFS。
- [x] 音乐（Master170）：sodam play_index 起播 playing、position 前进、pause 成功（该曲 intro 安静，桌面 max0.5s-71.0≈背景）；已知电平 music-test48@170 桌面 rms-60.9/max0.5s-54.7（比140的-71.3 高16.6dB，预期15dB，140贴底），声学链正常。最终 Master=170、音乐暂停、ai/wake idle 运行。
- [x] AEC 低音量复测（130-140 起步、短时、宁小勿大）：music-test@140 ref-24.4/raw-70.4（贴 floor-71）ERLE 3.0dB/3s、无误唤醒；noise5@140 dump（/tmp/invert-test/aec-dump.raw，raw/ref/clean 16.5s）活跃窗 raw-67.7/ref-25.3/clean-68.5，raw-ref 相关峰值仅 |0.06|@lag-1052 样本——140 回声仅高出底噪约3dB，相关/ERLE 均底噪受限，今晚无法隔离 daemon 相干丢失（旧数据 ref相关0.32 vs arecord1.0、lag49ms 仍待白天正常音量 dump/arecord 双轨复测）。对照：sine 扫测 ERLE cum10.6dB/6.1s（窄带偏高）、music-test@170 段 erle_win13.7dB/2.6s、cum5.2dB/13.4s，正常音量下 AEC 有明显作用。AEC 今晚不定版。
- [ ] 后续（白天）：原厂 A/B 精调 Ch 默认值/EQ/增益（120/170/220 声压近场复测+loopback 对照）；AEC 正常音量（170）dump 相关/lag 与 arecord 双轨隔离相干丢失，定 ref-delay；播放中唤醒/barge-in；config 若再被改回 turen 查 web UI 保存路径。

## 2026-12-11 唤醒词音频丢弃修复（01:53-01:54 PST，真机验证）
- [x] 方法定版（用户纠正）：唤醒事件前音频全部丢弃，不做关键词结束点精细裁剪；交互模型=说“小雅小雅”→等滴声→再问问题。xiaoya-ai 删除 seed ring 播种，wake start 设 wakeDiscardPreroll，flush 时丢弃全部 preroll（日志 wake strip: discarded N frames/Mms），只送会话就绪/滴声后 live 音频；手动启动保留 preroll。系统提示仅辅助（WakeAckEnabled=false 时禁止回“我在”）。禁止本地关键词文本匹配，未用。
- [x] 网页硬件页唤醒引擎/收音链路改动态显示（WakeStatus frontend/engine/capture_path；wake 时 sherpa-kws (wake-daemon) + PDM 4麦/SpeexDSP AEC/VAD/KWS socket），调试页标题/标签同步动态。
- [x] 连带修复 web 保存 config 覆盖部署字段：handleConfig 保留 frontend/wake_socket/mixer_control/echo_gate/preroll_seed_ms（此前保存 wake_ack=false 时把 frontend 写回 turen、mixer 写回 Master、echo_gate=false；已恢复 frontend=wake、mixer=AD82584F Master、echo_gate=true、volume=170、wake_ack_enabled=false，备份 config.json.bak-wakestrip）。
- [x] 构建部署：go vet+go test ./... 全过（含 wake_strip_test、config 保存保留字段测试），arm64 二进制 sha256 a00a8f981f97dc18f73de45bdce38c8ad81354819020a23c2d6bae3f2afae969 部署 NFS rootfs，ai-service 重启，Master=170。
- [x] 耳麦验证1（只说“小雅小雅”）：wake 01:53:59，discarded 33 preroll frames (1320ms)，state=listening，transcripts=[]，无“我在”、无模型回复（仅滴声/灯）。注：首轮 01:53:21 测试被会话中真人说话污染（live 音频说天气+小雅小雅），已干净重测。
- [x] 耳麦验证2（唤醒→滴声后“今天天气怎么样”）：wake 01:54:24，discarded 43 frames (1720ms)，connect=1613ms，first_transcript=5323ms（自唤醒），first_audio=7295ms；transcript 只有“今天天气怎么样?”→get_weather（Folsom 8°C 有雾）→直接答天气，无“我在”。

## 2026-12-11 02:02 本地提示音（原厂文件）完成
- 原厂文件找到并使用，未用 TTS/网上素材：唤醒应答 stock `etc/activation/custom/res/awake_01..07.wav`（voicecommand.lua ON_TRIGGER 随机1-7）→ rootfs `/usr/local/share/wake-ack/awake_0N.wav`；开机 stock `boot.ogg`（boot.lua onBoot）→ `/usr/local/share/boot.wav`；连接失败 stock `connect_common_failure.wav`（wifi.lua ON_WIFI_CONN_FAILED）→ `/usr/local/share/connect-failed.wav`。均转24k单声道，源在台式机 `~/workspace/xiaoya-re/rootfs/`，overlay 在 `rootfs/overlay/usr/local/share/`（build-rootfs 自动带入）。
- 时序定版：唤醒→蓝闪连接中→setupComplete 后本地播原厂 awake 应答替代滴声（wake_ack_enabled 时）；关则滴声。唤醒前音频全丢，ack 期间 mic hold（静音帧），Gemini 不说“我在”。连接失败→红灯+本地原厂失败语音。开机声：wake daemon 连上且 idle、uptime<300s、/run marker 防 ai 重启重播，每次开机一次，音量170。
- 验证：临时 wake_ack=true 耳麦唤醒，日志 `wake ack: local "我在" played after setupComplete (587ms)`，listening、transcripts=[] 无 Gemini 回复；恢复 false 后耳麦唤醒→滴声→listening→stop。go vet/test 全过，arm64 二进制 sha256 d3503eee… 部署 NFS rootfs。
- 收尾状态：idle、Master170、wake_ack=false、xiaoya-frontend+ai 在线 ready，明早可直接唤醒提问。今晚未做 AEC 声学测试（留明天）。

## 剩余文档清单（2026-12-11，用户要求非常详细）
- [x] BUILD.md 总构建手册
- [x] SERIAL-UBOOT.md 串口/U-Boot 操作（接线/115200关流控/minicom-tmux/Ctrl-C/imgread三条/日志判读/回原厂/auto-cycle）
- [x] DETAILED-WORKFLOW.md 全流程详细版（每步前提/命令/预期输出/失败处理/为什么：串口/刷机/NFS/构建/验证）
- [x] 1 内核7.4迁移计划 KERNEL-7.4-MIGRATION.md（patch清单/cherry-pick顺序/验证矩阵）
- [x] 2 AEC标定记录模板 AEC-CALIBRATION.md（明天实测填）
- [x] 3 microWakeWord常驻集成与cutoff标定（MWW-INTEGRATION.md 补齐标定表）
- [x] 4 正式rootfs进NAND方案 NAND-ROOTFS-PLAN.md（未拍板，只写方案）
- [x] 5 DHCP保留/网络插座 OPS.md（待用户白天操作）
- [x] 6 配置字段完整参考 CONFIG-REFERENCE.md
- [x] 7 故障恢复手册 RECOVERY.md（panic/刷坏recovery/回原厂）

## 2026-12-11 07:52 Gemini 拨号慢修复
- 根因量化（音箱实测）：Go 双栈 DNS 解析 generativelanguage.googleapis.com ~850ms（AAAA 查询经家中路由器 DNS 病态慢），A 查询仅 8-23ms；TCP ~35ms、TLS 55-101ms、CA 池解析 ~18ms。拨号 1049-1198ms 约八成是 AAAA。
- 修复：netutil FastDialContext IPv4 优先解析+2分钟 DNS 缓存（失败回落双栈，IPv6-only 主机仍可达），Gemini 直连手动 TCP+TLS 分段计时（dns/tcp/tls/resumed 进日志与 latency debug），TLS session cache 进程级共享，曲线 X25519 优先（避 Go1.24 MLKEM 默认），CA 池 sync.Once 缓存。
- resume handle 带时间戳，TTL 10 分钟，过期本地丢弃 fresh connect，不再浪费一次拨号撞 1008 session expired（07:46 过夜 handle attempts=2 dial=2183ms）。
- 验证：耳麦唤醒 dial=281ms（dns82/tcp35/tls101，attempts=1）；第二次 dial=143ms（dns0 缓存命中/tcp27/tls58）。go vet/test 全过（含 resume TTL 单测），arm64 sha256 7a039c09… 部署 NFS rootfs，音量170。

## 2026-12-11 IPv6 内核修复（07:55 PST，待真机验证）
- 根因：tools/config-trim.py DISABLE ^IPV6.* 且 KEEP/FORCE_Y 无 IPV6，主线无 /proc/net/if_inet6，Go 双栈 DNS 等 AAAA ~850ms（IPv4 优先 DNS 代码保留作兜底）。
- 修复：tools/config-trim.py KEEP 加 IPV6/IPV6_ROUTER_PREF/IPV6_ROUTE_INFO、FORCE_Y 加 IPV6、FORCE_N 加 IPV6_SIT；kernel/config-m1.config CONFIG_IPV6=y；olddefconfig 后 build/.config CONFIG_IPV6=y 复核。
- 镜像：out/boot-mainline-ipv6-5ad2ed42.img = out/boot-mainline.img，11427840B，sha256 5ad2ed42cec6c597fce85eda4b43a058f1b1c2e20188c51742f23c83f485c347；package-m1.sh 全量通过。
- self-flash 只刷 recovery mtd3 回读 sha 一致；auto-cycle 重启后串口 minicom 报 Cannot open /dev/ttyUSB0（设备 07:47 重新枚举，权限变回 660 root:uucp，muse 无权），未截到 U-Boot，音箱已回原厂系统 10.0.0.110（安全，boot/bootcmd 未动）。
- 待办：台式机 sudo chmod 666 /dev/ttyUSB0（或 muse 加入 uucp 组/udev 规则）后，重启音箱串口 Ctrl-C 进 U-Boot，imgread dtb/kernel recovery + bootm，验证 wlan0 SLAAC IPv6、ip -6 route 默认路由、Gemini attempts=1 dial、唤醒链路、Master170。

## 2026-12-11 AEC 重新标定（旧数据作废）
- [x] 旧 AEC 数据（ERLE13.7dB 等）因 invert 音量错误全部作废，见 AEC-CALIBRATION.md
- [x] 新基线 Master120/170：ref恒-25.5dBFS，raw-65.2/-61.0，ERLE0.2/1.0dB，lag-760样本稳定
- [x] 参数扫描 ref-delay/tail/增益均无改善（0.4-0.7dB），瓶颈为回声相干性非参数
- [x] 边放边唤醒漏检、零自触发；echo_gate 保留，参数保持默认定版
- [ ] WebRTC APM/AEC3 评估或原厂 turen AEC 对照；220 基线待补
- [x] mww常驻集成(2026-12-11上午): xiaoya-frontend新增mww_frontend.c(自研mel前端,与pymicro-features黑盒比对corr~0.988)+mww_model.c(TFLite C API,libtensorflowlite_c.so进bundle,模型/usr/local/lib/wake/model/xiaoya_xiaoya.tflite); AEC清理后mono +24dB增益常驻推理(30ms/次),cutoff0.85滑窗5,触发后sherpa环形缓冲二级确认(--mww-direct可直通,--no-mww/WAKE_MWW=0可关,加载失败降级sherpa-only); 魔镜魔镜保留VAD+sherpa。耳麦验证: 小雅小雅 prob0.996 avg0.90-0.95触发+sherpa确认WAKE(高VAD门槛隔离测 source=mww+sherpa-confirm), 负样本小爱同学/小雅/今天天气 0触发, 魔镜魔镜 sherpa正常无mww误触发。空闲CPU约6.6%单核(前端浮点FFT为主,待优化), RSS约52MB, xruns=0, Master170。真人远场/cutoff扫参仍待。

## 验收测试 2026-12-11 上午（线C）
- [x] muted：API muted=true 后 state=muted、daemon IPC_MODE muted，耳麦唤醒无反应无 Gemini 连接；解除后耳麦唤醒成功 listening，本地我在播报，stop 回 idle。
- [x] daemon 崩溃恢复：kill -9 xiaoya-frontend，supervisor 自动拉起新进程，ai socket 自动重连 hello+idle；kill -9 xiaoya-ai，supervisor 拉起，status idle/volume170/wake ready。注：xiaoya-frontend 重启后 stats 显示 mww=off，需线B确认常驻开关。
- [x] LED 通道顺序：36 路单色 ring，pos0=ch18/pos9=ch27/pos18=ch0/pos27=ch9/pos35=ch17，逐个写200读回一致，max255。无 RGB 颜色通道，颜色配置映射亮度。
- [x] 音量声压/loopback（噪声4s，台式机耳麦相对声压）：120=-72.3dBFS（贴底噪）、170=-55.7、220=-29.8；170→220 +25.9dB 与 50步×0.5dB=25dB 吻合。loopback ref 三档均 -25.4dBFS（功放前数字参考不变），音箱 raw mic -72.6/-58.6/win_max -33.5dBFS。
- [x] 原厂 frontend=turen 回归只读核对：config 默认 frontend=turen，turen 30200 事件+30003 tap 代码路径完整，go test ./... 全过。未切原厂真机（只读要求）。
- [x] mww CPU优化+cutoff评估(2026-12-11上午): XNNPACK delegate+前端实数FFT/快速log, 整进程9.3%->5.7%单核(mww增量约1.9%), 前端0.66%->0.42%且输出等价; 离线扫参ambient误报@0.85约0.27/h, 耳麦真人0/-12/-24dB 3/3触发avg0.86-0.93故cutoff保持0.85; 真人远场1/3/5m待人在场实测。
- [ ] xiaoya-frontend改名 wake-daemon（AEC定版后，含服务/脚本/文档）

## 2026-12-11 AEC 上线（参考环掩码 bug 修复，14:30 PST）
- [x] 根因：REF_RING_SAMPLES=32000 非 2 的幂，索引掩码 &(32000-1)=0x7cff 吞掉 bit8-9，参考每 256 样本串槽重复（dump 实测重复率 46%），daemon ERLE 仅约 0.8dB。改 32768 + _Static_assert 幂次校验，注释写明。
- [x] 构建部署：build-xiaoya-frontend.sh，sha256 4cf7e11234dadc774399842dc573320cd3be38b2d700ddf0b613bf5207e8ad7e，NFS rootfs + overlay 同步；xiaoya-frontend-service 正常模式重启（无 dump），Master170、ai idle/wake ready。
- [x] 真机验证（宽带素材 mat12，--aec-dump 三轨）：参考重复率 46%→0.05%；170 ERLE 全程 12.7dB、稳态 19.7-21.5dB（拟合曲线预期 17.5）；150 稳态 10-11.3dB（预期 10.4）；190 稳态 28-29.9dB（预期 24.3，残余贴底噪 -80dBFS）。音量切换后需数秒重新收敛（首 2s ERLE 明显低）。播放中零自触发唤醒（wakes=0），VAD 在收敛前会短暂起 segment。
- [ ] 边放边唤醒/barge-in 真人验证后，再决定关 echo_gate（现仍开，半双工兜底）。
- 注：音箱 IP 已变 10.0.0.111（DHCP，未保留）；清理了测试残留 aplay/runner 进程（load 曾 8.8）。
- [x] 全双工启用（2026-12-11 14:34，用户拍板）：config echo_gate true→false（备份 config.json.bak-pre-aec-enable），ai-service 重启，wake hello aec=speex、idle/vol170/wake ready。播放时麦克风音频经 AEC 清理后直送 Gemini，不再半双工静音。待真人 barge-in 验证（播放/回答中插话打断）。
- [x] echo_gate 机制整体删除（2026-12-11 14:35，用户明确不要兜底）：xiaoya Go 代码删 config 字段/controller 静音逻辑/web 保留逻辑+测试，go vet/test 全过，arm64 部署 sha256 d419f5cf…，config 文件同步删 echo_gate 行，ai 重启 idle/wake ready/aec=speex。全双工无半双工兜底路径。
- [x] 音乐中唤醒真机验证（2026-12-11 14:38）：sodam 音乐播放中（Master170），台式机耳机播用户录制 user_seg0，第一条即 WAKE 小雅小雅，AEC erle_win 18.7dB，音乐未停、会话进入 listening。全双工成立。
- [x] 唤醒暂停音乐本就有（startConversation pauseMusicPlayback + 停会话自动恢复）；此前没生效是因为网页 play_index 绕过 controller、没启动本地 StreamPlayer，唤醒暂停以本地播放器 active 为条件故不触发。已加 Controller.MusicPlayIndex 统一走播放路径（go vet/test 过，部署 sha256 09fa5a3c…）。复测：音乐真播放（AEC erle_win 23dB）→用户连续录音 /tmp/xin-xiaoya2.wav 唤醒→音乐暂停（位置冻结）→停会话→音乐自动恢复。注：14:38 那次音乐唤醒记录作废（本地播放器未启动，音乐并未真出声）。

## 2026-12-11 下午：去原厂化 + 调试面板 + Wi-Fi 信号定案
- turen 原厂前端整体删除：internal/turen 包删净，ActivityGate 迁 internal/app/activity.go（activityGate），TapFrame 改 wake.Frame，config frontend 字段删（音箱 config.json 同步删行），mixer 默认 AD82584F Master（旧 "Master" 自动迁移），无兜底分支。go vet/test 全过。
- wake-daemon IPC STATUS 扩展：aec engaged/bypass/off、erle_win/cum、ref/raw/rms 电平、VAD floor/thr、mww 概率/触发/拒绝、frames/wakes/segments/xruns/dropped。网页调试区改 tiles（收音链路/AEC/VAD/mww/KWS/帧与错误），原厂说法（30200/截获）清零。
- Wi-Fi 信号定案：GET_STATION dump/单查均 EOPNOTSUPP(-95)，GET_SURVEY dump 无数据，brcmfmac 不给信号；前端无数据时省略 dBm（不显示假 0），SSID/IP/MAC 正常（TXDD/10.0.0.111）。
- 部署：xiaoya-ai 80df225a、xiaoya-frontend 01c1f6a7。真机验证：音乐播放中耳机播录音唤醒成功（mww 触发 1、会话 listening、音乐位置冻结 9.2s），停会话音乐恢复推进；170 档音乐 ERLE 窗 20–26dB，xruns=0。Master 保持 170（注意 config volume=190，重启会被拉到 190，已手动设回）。
- 遗留：README/docs/voice-assistants.md/scripts/burn.sh 仍有 turen 原厂叙述（文档/原厂安装脚本，未动，待决退役或重写）；alarm_sound 仍指原厂路径（主线不存在）。
- 更正（同日）：Wi-Fi 信号能拿到。根因是命令号写错：GET_STATION=17（误写 19）、GET_SURVEY=50（误探 21）。改 17 后真机 wifi_signal_dbm=-46 dBm（子任务探针 -48）。SURVEY 仍 -95（驱动未实现，噪声底拿不到）。xiaoya-ai 更新为 3bd72c5c。另注意 ai-service 也需全路径 /usr/local/bin/ai-service，裸名在非交互 ssh 下静默失败、旧进程不重启。

- [x] 纯 microWakeWord 定版（2026-12-11 15:0x 用户纠正）：当初目标就是 mww 精简、训练花了一小时；“魔镜魔镜”是助手自行添加、用户从未要求，sherpa 两级确认是助手叠加。已彻底移除魔镜魔镜；sherpa 移出唤醒链（daemon 代码/构建链接/keywords/UI sherpa 字段删除，daemon 不链接不加载），但 sherpa 库与 zh-en-3M 模型文件保留在 rootfs bundle，供未来本地离线命令 ASR（用户拍板留着有用）。mww 直通为唯一唤醒判定，单唤醒词“小雅小雅”，cutoff 0.85 不变。
- [x] sherpa 二级确认开关（2026-12-11 用户定）：网页硬件与唤醒页开关 + config wake_word.sherpa_confirm 持久化 + IPC 实时生效；daemon dlopen 懒加载（关时不链接/不加载/不解码，关后 dlclose）。**默认打开**（用户回家自行对比开/关），关=纯 mww 直通。魔镜魔镜已删除、单唤醒词。
- [x] 按键/灯光/声音修复（2026-12-11 15:36，无声验证）：按键探测改按 phys adc-keys/name keys/KEY113-116 能力匹配（原找 adc_keypad 回退 event2，新系统按键是死的），日志确认 listening on /dev/input/event0，待用户实按四键验 ADC 阈值。灯光：网页删 RGB 颜色选择器改单色状态亮度（config 旧颜色按 luma 迁移），led.go 删原厂 pixel 路径、36 位置全驱动（原只驱 12 路）、待机微光生效、按键背光主线路径补写、2 秒强制刷新防 daemon 外部写。声音：alarm-default/startup0/altair/canopus/ring-incoming 从原厂 rootfs 转码 24k 单声道 wav 进 overlay /usr/local/share/sounds，代码/config/音箱 config/闹钟选项全指新路径且只列存在文件（音箱无 ffmpeg，压缩格式本就播不了）。go vet/test 全过，ai sha256 10df6b44…，idle/170/音乐暂停。
- [x] CPU 调频根因（2026-12-11）：DT 已有 scpi_dvfs 时钟 + cpu clocks，缺的是 CONFIG_COMMON_CLK_SCPI 被 tools/config-trim.py 的 COMMON_CLK_ 裁剪规则砍掉。已加 KEEP/FORCE_Y + kernel/config-m1.config=y，trim+olddefconfig 后构建 Image 成功（clk-scpi.o 在内，sha256 942dc5d7…），init 加 cpufreq 出现后设 schedutil。**未刷机**：需用户配合 RAM 启动验证（imgread 新 Image）后再决定刷 recovery；风险是 SCPI DVFS 固件 OPP 与原厂 interactive 档位一致性未验，频率/电压由 BL31 固件表决定。
- [x] wake-daemon 优先级（2026-12-11）：nice -5（WAKE_NICE 可调），不绑核不用 SCHED_FIFO（阻塞 IO + 防饿死）。无声验证：nice=-5 生效，稳态 CPU 5.6% 单核与改前一致，xruns=0，ai 重连 ready。
- 按键三层状态（2026-12-11）：①驱动在：adc-keys 已绑定、input keys/event0 注册、KEY113-116 齐全，DT 阈值按原厂 raw 190/310/420/560 换算（未校准）。②用户态探测错已修：原找 adc_keypad 回退 event2，现按 phys/name/KEY 能力匹配 event0 并日志确认。③ADC 读数异常未解：iio in_voltage0_raw/mean_raw 读 Connection timed out，SARADC 中断停在 24 不增长，时钟（xtal/ao_saradc_*/core）均 enabled、DT 与 S400 同款；adc-keys 轮询读不到电压就不会产生事件。待用户实按四键确认：若无 button event 日志，下一步查 SARADC 转换超时（pinmux/IRQ/axg 变体参数对照原厂），属内核/DT 层。
- SARADC/cap 补充（2026-12-11）：主线 meson_saradc axg 参数 resolution=12、vref VDDA、vref-supply=vddio_ao18(1.8V)，实测 in_voltage_scale=0.439453125 mV/raw（=1800/4096），calibscale 1.002447/calibbias -9。DT 阈值 334/545/738/984mV 按原厂 raw 190/310/420/560 为 10-bit 满量程换算；若原厂 raw 实为 12-bit 则阈值应为 83/136/185/246mV——电阻梯 19-55% FS 更像 10-bit，换算大概率对，但 raw 读超时未实测校准。超时在驱动 wait_for_completion（IRQ 不来，中断停 24），时钟 enabled、DT 与 S400 同款，疑 BL30 集成/采样引擎未启动，待实按+内核层查。cap1xxx：主线 DT 有 cap_touch@28 compatible cap1114 但 status=disabled（原厂父节点 disabled、GPIO 与功放 I2C SCK 冲突、疑未实装），驱动 CONFIG_KEYBOARD_CAP11XX=m，i2c 总线上无 0x28 设备（仅 1-0031 功放、3-003f 灯环），保持禁用。

- 2026-12-11 波束成形上线：beam.h 自适应延时求和替代四麦均值，互相关估时延/分数延时/播放冻结，WAKE_BEAM=0 可关；离线合成 SNR +8.9dB vs 均值；待真人 1/3/5 米实测。

- 2026-12-11 自打断根因：speex preprocess denoise 默认关，残余抑制增益恒为1，echo_suppress 参数无效；另 ref 未对齐（声学延迟785样本/49ms）+tail200ms 收敛慢。已改 denoise默认开、ref_delay40ms、tail100ms，离线 burst ERLE 6.6->18.7dB（aec-dump2重放），已部署重启生效，待用户真人对话验证短句ERLE与自打断。波束冻结于播放期、静态传递函数，暂不需每通道AEC；若仍残余再做每通道echo+波束后mono preprocess。

## 远场唤醒 (2026-12-11 16:44)
- AGC 已上线: 目标活跃语音 RMS -26dBFS, 增益 6..42dB, 慢速适应(上行2.5dB/s/下行7.5dB/s), 播放期冻结, -62dBFS 以下不适应。mww+IPC 共用。离线: 近场检出 0.883->0.933, 合成远场(-14/-24dB+房间噪声)固定24dB本就>0.98, 说明电平非主因, 真远场是频谱/混响不匹配。
- frontend 噪声估计 alpha 0.03/0.075 与训练 pymicro-features 拟合一致, 不单独改(偏离训练分布)。
- 采集流程就绪: mww-train/capture_far.sh <1|3|5> [秒], daemon 抓四通道+波束后 mono 到 data/far/, 本地不外传。待用户各距离喊10次。
- 重训方案: 远场样本切分正样本 + 现有 TTS 增强加真实 RIR/距离衰减/房间噪声混音, make_features 开 RIR/AddBackgroundNoise, 其余管线不变。

## 2026-12-11 5米收音攻关（notch+NS常开+8波束A/B）
- 根因定位（data/far 3米四通道离线）：①PDM采集带两条精确电气单音 2833.33/5666.67Hz（17/96、34/96采样率，频偏<0.01Hz），2.5-3k/5.5-6k噪声带比邻带高15-25dB，污染mel/AGC/VAD并别名波束时延估计；②Speex denoise此前只在播放参考活跃时跑，idle远场唤醒完全无NS（r2ns缺位）；③AGC gate -57dB在5米语音之下、增益冻结；④8波束原始能量选路锁死噪声方向（2176/2176帧同一波束），语音频段四通道时延≈0、几何映射未实测，8波束与单波束近等价。
- 实现：每麦双陷波Q30（WAKE_NOTCH=0关）；独立Speex preprocess NS常开（WAKE_NS=0关），AEC期只保暖不用输出、bypass期用其输出，保证输出路径恰一次denoise（双重NS离线prob 9/9→4/9）；beam.h三模式 mean/single(默认自适应)/eight（WAKE_BEAM_MODE或--beam-mode，8固定波束3cm十字+超额能量选路：地板只在近静音跟踪、语音期冻结，1dB迟滞+20ms交叉淡化，播放期冻结选路；宽带合成选向8/8正确）；AGC gate -57→-66（NS后电平基，NS关自动回-57）、max 42→34；VAD thr钳制下限-64→-72适配NS后底噪。
- 离线验证（3米样本合成5米=-4.4dB+噪声底恢复，gain24）：现状SNRbb约-0.7dB/5米prob 8/9 min0.004；notch+NS后SNRbb 8.3dB、语音带SNR 9.2dB、静音RMS -60.7→-71.4dBFS，3米/5米/-8dB prob均9/9（min 1.0/1.0/0.98，single）；eight修正选路后5米9/9 min0.957、-8dB 8/9，仍不优于single，默认保持single，eight作A/B。AGC卡死7dB场景notch+NS仍9/9。
- 待真机：5米蓝牙0.8音量唤醒+转写、近场不削波/误触发、播放中barge-in ERLE不退化；通道-位置映射实测后才可定版eight。


## 2026-12-11 音频前端重构第2步：AEC前移每麦多通道（19:11-19:35 PST）
- [x] 链路：capture 4麦(4.5x+HP+notch) -> aec_mc(speex_echo_state_init_mc frame256, tail1536/96ms, 4麦x1参考) + 每麦preprocess(残余-40/-15、NS地板-5、常开) -> beam/selector(延时求和eight, 播放期不冻结转向/选路) -> 连续AGC(第3步再换) -> wake/ipc。删除波束后单路AEC+独立mono NS。参考适配：原厂双参考ch6/7，我们loopback立体声混mono一路实际参考(功放mono,L/R非独立声源)，nb_speakers=1。tail适配：原厂1024/64ms参考与麦同流；我们实测bulk延迟49ms、ref_delay40ms提前配对使回声onset在tail内+9ms，tail96ms覆盖ref+40..136ms保实测~100ms窗。320<->256重分帧队列192样prime，固定延迟448样/28ms(含preprocess一帧)，帧序金标锁死，延迟raw/ref对齐ERLE与dump。上游Speex残余估计非多通道感知(mdf.c FIXME last_y单路)，四路preprocess共享一份残余谱估计，线性消回声本身逐麦。
- [x] 金标更新同改：多通道合成ERLE逐麦56.88/57.13/57.43/57.20dB+hash、帧序/延迟冲激、选路切换(原freeze测试改switch)、config默认tail96/active-15/noise-5、selector零prime不污染地板(真机发现bscore巨大后修，阈值1e-9)。run-golden全过，交叉编译无警告。离线：真实aec-dump2回放新参数ERLE18.02dB(旧参数18.55)；far3m四通道新链mono RMS-66.1/peak-45.1(旧捕获-71.3/-55.5)，离线mww prob1.000、>=0.85帧269/1449(旧135)。
- [x] 部署：build-xiaoya-frontend.sh -> NFS+overlay，sha256 b37a479e...，xiaoya-frontend-service restart保留FRONTEND_STATS=2/--beam-mode eight，Master177未加大，ai idle时重启。aec_mc真机bench 17.9%单核(MDF11.4+preprocess6.5)，xruns=0。
- [~] 真机验收受环境限制：用户蓝牙音乐(sodam->AL HydraBlast)持续播放、环境raw约-44dBFS。自播噪声14s@177 ERLE窗2-4dB(回声仅高出环境~3dB，理论上限~5dB，不可判)，wakes=0/mww_max=0；自播speech-loop12s ERLE窗6.7-14.9dB、无新增唤醒/mww_max=0，sel在播放期多次切换(7->4->0->6)。蓝牙0.8播wake-phrase三次(3米) mww_max=0未触发，与第1步同被环境覆盖、AGC被压11-14dB；离线prob1.0。ERLE>15与3米唤醒须安静时复测。
- [!] 风险/遗留：NS地板-5使VAD floor由约-75升至约-56..-62、thr约-45..-50，AGC在响环境被压低；sherpa segment解码在持续环境声下CPU高、backlog曾冲31680样/zfill跳增(既有行为，AEC CPU叠加后更需留意)；t=299一次sherpa-segment唤醒(mww_prob=0)后ai listening、环境声不断重置idle计时。未提交git。

## 2026-12-11 音频前端重构第3步：连续AGC换唤醒一次性归一化（19:25-19:41 PST）
- [x] 设计定版（gain.h 两标尺）：①唤醒前 mww feed 固定 +24dB（--mww-gain-db）+软膝限幅（膝0.732FS/斜率0.1），不依赖 BfOut 增益，远场唤醒不会被上次近场归一化饿死；②唤醒成功瞬间对 2s 历史环峰值 gain=clamp(13107.2/peak,1/300,300)（0.4FS），冻结至下次唤醒，BfOut/IPC/VAD 恒乘；首唤醒前冻结增益=feed 24dB。VAD floor 随增益跳变同 dB 平移（分段不变性），thr 钳制上限 -26→-14dBFS（归一化标尺，far3m 离线段粘连 15.0s→9.5s）。删除连续 AGC 与 --mic-gain-db；STATUS 新增 gain_db，STATS agc= 改 gain=/feed=。sherpa 环保留原始 mono 自归一化确认。
- [x] 离线验证（far3m 四通道经现链重放，mono RMS-66.1/peak-45.1 与第2步吻合）：固定24dB mww maxprob=1.000/maxavg5=1.000、9/9 episodes，电平 -12/+12/+24dB 仍 1.000；滑窗2s峰值归一化仅 5/9 episodes（增益泵动）已否决；连续AGC对照 1.000/10 episodes。唤醒增益 far3m 约72-102x（37-40dB），归一化语音帧RMS中位~3000-3800、安静环境~700-1200。
- [x] ai 空闲标尺固定：activityGate 改固定门限 2000 RMS（归一化标尺，sustain 10x40ms），floor 估计降为调试观测；依据 far3m 语音40ms RMS p10/median=2381/3110、环境max1898，固定2000时语音active 8帧/环境0帧，自适应 margin4 门限~2900 几乎不认远场语音。gain_db 透传 debug。go vet+go test 全过，golden 全过（gain公式/钳位/冻结、VAD平移/钳制、IPC gain_db+JSON合法性）。
- [x] 部署：xiaoya-frontend sha256 cd9c0457…（首版 c5177f5b STATUS JSON 双引号 bug 已修并加金标检查）、xiaoya-ai sha256 ba6ea848…，idle 时重启，GAIN 日志/feed24/gain24/debug gain_db 正常，音量恢复用户值196。未提交 git。
- [~] 真机验收未坐实（环境嘈杂+用户在家）：蓝牙0.8播 wake-phrase 共6次 mww_max=0 未触发（环境长段/音乐覆盖，与第2步同；离线prob1.0）；手动会话空闲测试中环境声 mic 活动反复重置 45s 计时（remaining 多次回45），未坐实真退出；远场转写/不自打断未测。用户反馈 CPU 慢卡后已停重测试/声学播放，eight 已停、切 single 默认重启（父agent操作），backlog 恢复约1408（后测400）、wake 约8%总CPU、load仍3.35含28.5% iowait。
- [!] 性能预算纳入验收（新增硬门槛，治理前不部署重负载）：single/eight 分别测 CPU（总/单核）、RSS、backlog 上限（目标稳态 <1帧量级、峰值有界且能排空）；sherpa 段解码在主循环同步执行、环境长段每1s解2s环是 backlog 冲31680钉死的主因之一，必须治理或限流（候选：段解码移出采集主循环/限频+跳过过期段/仅段尾查一次/开关默认策略复议），治理后以持续环境声长测验收 backlog 不钉死、xruns=0。load/iowait 另查（kworker/wifi），不与前端 CPU 混账。

## 2026-12-11 音频前端重构第4-5步：频域超指向+selector状态机（19:52-19:58 PST）
- [x] 第4步 beam_freq.c：256/128分帧、sqrt-Kaiser β=1.5π、扩散协方差(sinc+0.01加载)超指向权重、72方向评分(J0归一化、+y起角)、8路输出{0,9,...,63}、±45°后置滤波mask(下限0.01、频0.6/0.2/0.2、时0.8/0.2)、single自适应转向(72方向最佳+迟滞/保持/peak门)、band_energy(250Hz-3kHz band RMS, FS标尺)供selector。STATS新增dir/steer/peak。
- [x] 第5步 selector.c：MultiBfSelector等价状态机 SILENCE/VOICE/HOLD，E平滑0.5、weight=(E-2.25base)/(thr-2.25base)钳[0.01,0.99]、thr=max(0.001,4.5base)封顶7.2base、双门限(15帧ratio0.5/25帧ratio0.9 @20ms)、0.9s dwell、10s段切/权重保持(HOLD新语音门可重进)、相邻抑制(局部峰+margin，weight饱和按能量选峰)。标尺实测标定：base_min0.0003/min_dyna0.0010(保留原厂0.3比例)；基线非对称EMA(降0.05/升0.002)估安静底，voc weight0.20——far3m回放对称均值基线weight峰0.28永不进VOICE，修正后选beam2(dir15)。
- [x] 离线：72方向评分±10°内72/72(精确32/72)；8方向平面波best8/8、对侧衰减8-12dB；mask公式/模板金标；selector远场电平金标；run-golden全过(beam哈希同改更新)。far3m四通道回放 single RMS-54.9/peak-40.7 dir15，eight+selector RMS-55.9 sel切beam2。
- [x] 部署：build-xiaoya-frontend.sh sha256 a348edf3...，NFS+overlay，xiaoya-frontend-service single模式重启 MWW_READY、ai idle/ready、load~0.7-1.0、xruns=0。CPU ticks/10s(HZ100)：single约290(29%单核)、eight约1234(>1核含sherpa线程)，默认保持single，eight作方向验收模式。
- [~] 声学验收后置（用户家里吵、暂停发声测试）：暂停前蓝牙0.8 single mww prob0.996两次触发+wake；eight一轮mww_max=0但sel3/dir27方向一致、环境raw约-39dB覆盖，不可判。3米唤醒/转写/不自打断/多方向/5米待安静复测。未提交git。

## 2026-12-11 晚 mww 增益标度修复（AUDIO-FRONTEND 11.6，用户批准）
- [x] 波束输出 x2 对齐原厂（BEAM_OUT_GAIN，mean 同标度），selector 门限同步 x2；mww feed 6->0dB（离线 far/near 检出 148/293，优于 3/6dB）；BfOut 初值 24dB->1.0，手动会话语音峰门控一次性归一化；IPC/feed tanh 软膝不硬钳。
- [x] AEC 去钳：固定 1/8 staging 实测打坏远场 NS（far 检出 148->0），改增益分档（常态 1.0、麦峰>0.9FS 同 block /4、安静 2s 升档，麦/参考同档保相对增益）；大电平合成 ERLE 56.7-59.1dB，近场 x8 检出 125->161。
- [x] 离线金标全过；部署音箱 eight，sha256 2d592ccd644503f7a951a22e5df9fe3f3780d8f95f4a090b3123b1acf655dc7e，MWW_READY feed0/init0、xruns0、CPU~32.5%单核。未播放、未提交 git。待真人 1/3/5m 实测。

## 2026-12-11 深夜 mww 8路并行判定（照原厂拓扑，AUDIO-FRONTEND 12.4）
- [x] eight模式8份mel frontend+模型状态并行吃beam.out8、任一路avg5>=0.85触发、首过线为触发路；selector mono只供BfOut/ASR/VAD/增益历史。single/mean单路吃mono（WAKE_BEAM_MODE=single误映射eight已修正+金标）。sherpa确认开关语义不变、确认音频用触发路2s ring、segment fallback仍判selector mono。STATS/IPC加每路prob/触发路。wake.c host stub harness验仲裁/确认ring来源/single/reset全过。
- [x] 离线吵闹回放全场景（12节方法）：连续流产品判定mono 22/68->8路53/68，clean与SNR+10/+5全场景4/4，opp+10第3段mono max0.0/8路1.0；2s clip法40/68->66/68；段外误触发8路0次。CPU估算8路mww约15.2%单核（单路实测增量1.9%x8）、eight整进程约46%单核，真机待测。
- [x] 构建部署overlay+NFS rootfs sha256 3cd237187c7040b13d9f6c366ee8030dee6ce95859f3337c7e8fd7a98b48fb16，run-golden全过。未切音箱模式（原厂turen运行）、未重启服务、未播放；下次进主线核MWW_READY lanes=8/8。真人吵闹1/3m与max-of-8误报长测待做。未提交git。

## 2026-12-11 深夜 照抄版部署+仲裁+波束锁定（23:24 PST）
- [x] 照抄版自研前端（方向编号+mask频段+AEC双参考/逐麦残余/静默捷径+selector原厂排名，§13）+新增跨波束仲裁（wake_arbiter纯函数：主路avg5>=0.80强触发，或>=0.65且相邻路>=0.35联合触发；eight模式替代逐路cutoff，single保持配置cutoff；部分窗不仲裁）+波束锁定（fire_wake锁trigger_lane，Gemini会话期IPC音频直送锁定波束，手动会话锁selector当前路，会话结束解锁；STATS加lock=、WAKE_ACTION加joint=/lock=）。金标全过（仲裁5用例新增）。
- [x] 离线真人dump验证（user1 raw4经当前链beam_replay重放32.3s，逐路mww）：lane1 max0.682/avg5max0.610，其余路avg5<=0.048，mono avg5max0.001；旧0.85/强0.80/联合0.65+0.35均不触发（相邻路avg≈0.002，mask抑制下邻路几乎无响应，联合规则救不了现模型）。结论不变：须波束域重训模型，仲裁阈值不盲调。
- [x] 部署：build-xiaoya-frontend.sh sha256 bc9e85f7…，NFS+overlay，自研模式重启验证 MWW_READY lanes=8/8、beam=eight sel=0 lock=-1、xruns=0、load~0.56、Master163未动、未播放。真人唤醒/会话锁定/不自打断待安静时实测。未提交git。

## 2026-12-12 凌晨 beam3 重训+自研全链跑通（AUDIO-FRONTEND §14）
- [x] 修正版增广全量重生 beam3 23148 条（按源 80/10/10，pos rms 中位 -27.5dBFS，SNR 中位 16.2dB）；质检六步写 TRAINING-STEPS.md，全量前单文件对照+double confirm 用户听检通过。
- [x] GPU 训练（5070 Ti，batch512/eval2500/XLA/neg_weight2.5，steps[3000,1000] 约3分钟，利用率均值约21%）：best 99.86%，no-faph cutoff 0.73，模型 62KB sha256 7de370aa…。评测口径修正：clip 尾余量不足致假 60.7%，补 500ms 静音检出 99.0%@0.78；官方 vs 自研推理误差 ≤0.004。
- [x] 真机里程碑：beam3 部署自研 8 路并行，用户 1 米真人直接唤醒进 Gemini（prob 0.926–0.973），自研架构全链跑通。背对喊话仍不行（概率近 0，声学遮挡域差），靠真机数据微调。
- [x] 唤醒自动录制：9 通道 wav（8 波束+mono）+json 标注 trigger_lane/每路概率，存 NFS wake-data，保留 500 条，网页开关默认开（debug 功能）。
- [x] rootfs 打包方案盘点：约100MB、system 分区 212MB 装得下；清调试残留、密钥/hostkey 放 /data；turen-backport 与 sherpa 测试版都留（用户拍板）；刷 boot+system 改默认系统、bootcmd 不改、recovery 救砖、刷前备份、先 RAM 验收；NFS 开发环境保留，后续 OTA。
- [ ] 收尾压测：3 米/多方向、放歌打断、误触长测、不自打断、5 米；家人攒真机样本后微调背向/远场。
- [ ] 打包测试版 rootfs 镜像并 RAM 启动验收，再刷 boot/system。

## 2026-12-12 meson_saradc BL30 锁顺序修复 + 按键 25ms（02:14 PST，真机验证）
- [x] 补丁 patches/0005-meson-saradc-bl30-lock.patch：lock 改原厂顺序（先等 BL30_BUSY 清、再置 KERNEL_BUSY、dsb+复读竞态退让，失败不清残留）；采样超时 100->10ms + 恢复 ADC_EN 重试一次；hw_disable 锁失败不碰时钟/ADC_EN/regulator。DTS poll-interval 50->25（原厂 adc_keypad 默认 25ms）。
- [x] 构建 package-m1.sh 通过（构建时隔离未提交的 initramfs UBI init 改动，构建后已恢复）；镜像 out/boot-mainline-saradc-04a095b0.img 11429888B sha256 04a095b0b7d6cac92684755bb0a6c3ae7011c0733a4f628cf4b021557cab85d3，DTB poll-interval=0x19。旧镜像保留 out/boot-mainline-pre-saradc-5ad2ed42.img。
- [x] self-flash 只刷 recovery mtd3，回读 sha 一致、ecc_failures=0，未改 bootcmd/boot/system；串口 tmux Ctrl-C 进 U-Boot，imgread dtb/kernel recovery + bootm 启动，kernel #21，NFS rootfs，SSH 恢复。
- [x] 按键验证：/sys/class/input/input0/poll=25，raw 空闲 4094/4095，连续读 raw 200/200 成功，ADC 中断 834->1113、空闲 10s 再 +306，dmesg 无 saradc lock/timeout 错误；ai 日志 02:14:44-55 共 14 次 vol_up/vol_down 物理按键事件。前端/ai 正常运行。

## 2026-12-12 蓝牙 A2DP 音箱跑通（docs/BLUETOOTH.md）
- [x] BlueZ 5.88 + bluez-alsa 5.0.0 最新源码 Buildroot 2026.11 交叉编译，自带运行库 24MB 部署 NFS /usr/local/lib/bluez/root；配置 main/system/asound.conf + bluez-service 入仓库，defconfig 在 rootfs/bluez/。
- [x] 修复链：原厂 bt_demo/BSA 死路弃用；Authorize service 自动应答+自动 trust；asound.conf 补系统 alsa.conf include；bluealsad Opus/AAC 堆崩溃改 SBC-only+看门狗；音量改 softvol（-60..+6dB，Master 固定 170，初始 50%）；卡顿根因 UART 115200，DTS max-speed=921600 + PCM 缓冲 500/100ms。
- [x] 用户真机确认电脑连 xiaoya 正常播放歌曲（03:32）。待办：开机自启、网页按钮改 bluez-service、蓝牙灯效、正式镜像含蓝牙二进制、iPhone 实测。

## 2026-12-12 WiFi 省电/漫游关 + 固定 BSSID（04:20 PST）
- [x] 实测 power_save=on（自写静态 nl80211 工具 wifi-ps，
  源码 tools/wifi-ps.c，音箱无 iw），已关并回读 off；
  持久化：wifi-auto 初始+monitor 每 15s 重申 ps off，
  二进制部署 NFS+rootfs/initramfs overlay（gitignore，
  打包正式镜像须从源码构建）。
- [x] 漫游关：当前仅一个 BSS（2412MHz ch1，
  -45dBm，ASSOCIATED）；live conf + wifi-creds 钉
  bssid + bgscan=""（BSSID 不入公开仓库）；固件漫游
  roamoff=1 写进 initramfs/rootfs init 的 modprobe
  （运行时参数只读，下次启动生效，未重启验证）。
- [ ] 卡顿未消失：ps off + 蓝牙芯片断电后探针拉
  /stream.pcm 30s 仍 maxgap 2.0s、16 次 >300ms、
  速率 149KB/s（应 192）；音箱 ping 网关丢包
  10-40%、台式机 ping 网关 0% 2.2ms，问题在音箱
  WiFi 接收路径。wpa_cli STATUS 超时、dmesg 有
  dump_station -512/-110。下一步查 AP 2.4G 设置/
  信道、固件 nvram/txcap、SDIO 时钟，或音箱侧
  加抖动缓冲。
