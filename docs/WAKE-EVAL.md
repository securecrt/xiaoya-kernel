# 开源唤醒词方案评估（晓雅主线系统）

> 更正（2026-12-11）：用户明确从未要求“魔镜魔镜”，且当初目标就是 microWakeWord 精简（训练花了一小时）；sherpa 两级确认是助手叠加。现已移除魔镜魔镜与 sherpa，纯 mww 直通、单唤醒词“小雅小雅”。下文涉及两者的内容为历史记录，不再是现行设计。


日期：2026-12-11 凌晨（实测）　硬件：Amlogic A113X 四核 Cortex-A53、256MB RAM（内核可见 212MB，空闲可用约 168MB）
约束：不刷机、未改 rootfs 持久配置；实测文件临时放在 NFS rootfs 的 /wake-eval，测后已删除。夜间未播放任何声音（合成语音只做文件检测）。
当前 rootfs 现状（重要）：glibc 2.23、无 libstdc++、无 Python。任何预编译 C++ 运行时都不能直接跑——本次靠把工具链的新 glibc+libstdc++ 放临时目录、用其 ld-linux 显式启动才跑通。正式 rootfs 必须带现代 glibc/libstdc++（或全静态 musl），这是所有方案的共同前置条件。

## 结论先行

推荐排序：
1. **microWakeWord（自训「小雅小雅」等三词，TFLite int8）**——唯一真正适合 24 小时常驻的方案：模型约 52KB、推理约占单核 0.2–0.4%（另加 mel 前端约 1.6%）、RSS 约 7MB（TFLite 运行时进程实测）。代价是要在台式机 RTX 5070 Ti 上自训，中文正样本多样性是主要难点（见下）。
2. **sherpa-onnx KWS zh-en 3M（开放词表，免训练）作过渡/兜底/二级确认**——今天就能用、拼音写词即生效，实测合成语音「小雅小雅/魔镜魔镜/小爱同学」全部检出且无误报；但常驻占单核约 36%、RSS 约 66MB，和当年删掉它的原因（约 34%）完全一致，不适合无条件常开。适合：(a) 训练 mww 期间的过渡唤醒；(b) 能量/VAD 门控后只在有声时跑；(c) mww 触发后的二级确认（跑 2 秒缓冲，平均成本可忽略）。
3. **openWakeWord（自训）**——效果口碑好于 mww，但在这颗 A53 上 embedding 段太重：TFLite+XNNPACK 约占单核 22%+，ONNX 版约 47%。除非接受这个常驻成本，否则不如 mww；训练中文同样要自备正样本。
4. **DTW/MFCC 模板匹配**——极轻（实测全管线约单核 2.8%、RSS <8MB），但说话人/距离/噪声鲁棒性差，只适合做预筛或个人近讲兜底，不作主唤醒。
5. **Vosk 小模型中文**——出局：模型 42MB、官方称运行时约 300MB 内存，超过整机可用内存；且是通用 ASR 不是唤醒引擎。
附带：Porcupine（Picovoice）技术上最省（官方称树莓派 5 约 0.6% CPU、支持中文自定义词、模型 <25KB），但闭源、需 AccessKey、免费层已收缩为企业试用、无个人免费计划，与「全自有固件」目标冲突，仅列作对照，不推荐。
LiveKit WakeWord / NanoWakeWord：较新，标准模型约 7MB ONNX（embedding 前端同 openWakeWord 路线，A53 成本预计同量级）、micro 模型 451KB TFLite-Micro；训练依赖其 TTS（LiveKit Inference 或 VoxCPM，支持中文）。可作 mww 训练不顺时的备选，未实测。

## 实测数据（音箱真机，单线程，120 秒中文语音文件）

### sherpa-onnx v2.0.4 aarch64 预编译 + KWS 模型（int8 encoder/joiner）
| 模型 | RTF（=单核占用） | 峰值 RSS | 模型文件（int8 套装） |
|---|---|---|---|
| zipformer-zh-en-3M-2025-12-20 chunk16 | 0.362 | 65.7 MB | 约 5.2 MB |
| 同上 chunk16，2 线程 | 0.289（墙钟；核等效约 58%） | 66.0 MB | 同上 |
| 同上 chunk8（低延迟） | 0.463 | 63.2 MB | 同上 |
| zipformer-wenetspeech-3.3M chunk16（纯中文） | 0.335 | 60.9 MB | 约 4.6 MB |

- 运行时：libonnxruntime.so 34MB + libsherpa-onnx-c-api.so 7.1MB（磁盘）；预编译包 glibc 要求仅 2.17，但需 libstdc++（GLIBCXX_3.4.19），当前 rootfs 没有。
- 词表开放：tokens 是带调拼音音素（zh-en 263 个、wenetspeech 227 个），keywords.txt 写「x iǎo y ǎ x iǎo y ǎ @小雅小雅」即可，改词不用训练。zh-en 还能写英文音素（如 JARVIS），适合三词分流。
- 合成语音检测（Piper zh_CN-huayan，文件检测、非真人远场）：zh-en 检出小雅小雅/魔镜魔镜/小爱同学，wenetspeech 检出小雅小雅/小爱同学；两者对「今天天气怎么样/播放音乐/单个小雅」均未误报。**「贾维斯」三音节两模型都漏检**（降阈值到 0.1、score 2.0 仍漏）——短词弱，建议改「贾维斯贾维斯」或英文 Jarvis（zh-en 音素）。
- 注意：合成近讲检出 ≠ 远场真人效果；当年「唤醒难」的体感大概率来自无波束/AEC/降噪前端的裸 4ch 信号 + 阈值调校，主线系统同样没有原厂 turen 前端，这点对所有方案都成立（见前端一节）。

### openWakeWord v0.5.1 三段模型（mel → Google speech_embedding → 分类头，每 80ms 各跑一次）
| 段 | 文件大小 | ONNX 单次 | TFLite 单次 | TFLite+XNNPACK 单次 | 折单核占用（XNNPACK） |
|---|---|---|---|---|---|
| melspectrogram | 1.1 MB | 3.35 ms | （动态输入需 resize，未测） | — | 约 2–4%（按 ONNX 上界） |
| embedding_model | 1.3 MB | 33.8 ms | 32.8 ms | 17.4 ms | **21.8%** |
| hey_jarvis 分类头 | 1.3 MB | 0.75 ms | 1.27 ms | 0.42 ms | 0.5% |
合计 TFLite+XNNPACK 约单核 24–26%，ONNX 约 47%；进程 RSS 约 9–11MB（TFLite）/23MB（ONNX 单段）。多唤醒词只多分类头（每词 +0.5%），embedding 共享——但底座已经太重。
许可证：代码 Apache-2.0，官方预训练模型 CC BY-NC-SA 4.0（非商用）；自训模型归自己，但 embedding 段源自 Google speech_embedding。

### microWakeWord（ESPHome v2 hey_jarvis.tflite 实测）
- 模型 52KB int8，输入 [1,3,40] int8 mel 特征，feature_step 10ms、每 30ms 推理一次；tensor arena 22.9KB（manifest 标注）。
- 单次推理：TFLite 0.107ms、+XNNPACK 0.049ms → 折单核约 0.36%/0.16%。进程 RSS 约 6.5–7.3MB（主要是 TFLite 运行时本身；正式集成进主进程后增量远小于此）。
- 前端 mel 特征（40 bin、10ms 步进）成本用自研 MFCC 管线实测代理：约单核 1.6%。
- **常驻总成本估算：单核约 2% 上下、内存增量 <15MB**，三词三模型也只是推理段 ×3（仍 <1%）。
- 运行时：libtensorflowlite_c.so 4.1MB + XNNPACK 1.2MB + delegate 2.1MB（社区 aarch64 预编译 buildkit，TF 2.17 系）；也可交叉编译 TFLite/TFLite-Micro 静态进主程序。注意 ESPHome 的 micro_wake_word 组件代码是 GPL-3.0，不要抄；microWakeWord 本体与 ESPHome 模型仓是 Apache-2.0，自己写胶水代码没问题。
- 训练：官方 notebook 被标注「advanced users / 很可能训出不可用模型」，社区有 Docker trainer（TaterTotterson/microWakeWord-Trainer-Nvidia-Docker 等）。正样本靠 Piper 合成 + 房间冲激/噪声增强，负样本有预计算特征集可下载。**中文难点**：piper-sample-generator 的多说话人模型是英文 LibriTTS-R，Piper 中文只有 3 个音色（huayan/chaowen/xiao_ya，单说话人），多样性不足；需组合：3 个 Piper 音色 × 变调/变速/EQ/混响/噪声增强 + 其他中文 TTS（MeloTTS/CosyVoice/VoxCPM 本地跑，或 edge-tts 多音色）+ 家人真人录音（每人几十条、不同距离）混入正样本，并加对抗负样本（小爱同学/小艺小艺/小米小米/小雅单个/魔镜单个等近音词）。台式机 RTX 5070 Ti 训练算力足够，社区经验单模型数小时级（含调参迭代）。

### DTW/MFCC（自研 C 基准，交叉编译上机）
- MFCC13+logmel40（25ms 窗/10ms 步进，FFT512）：RTF 0.0159（单核 1.6%）。
- 滑动 DTW（模板 90 帧、窗 120 帧、每 50ms 一次）：RTF 0.0123（单核 1.2%）。
- 合计约单核 2.8%，RSS 8MB（含 120 秒音频缓冲；流式实现 <2MB）。无模型文件，模板即几 KB 特征。
- 缺点：说话人相关、远场/电视噪声下误报漏报都难压；多模板（家人×距离）可缓解但天花板明显低于神经网络方案。

### Vosk（未上机，理由充分）
vosk-model-small-cn-0.22：42MB，官方模型页称小模型运行时约 300MB 内存——超过本机 212MB 可见内存，直接出局。语法约束（SetGrammar 只留唤醒词）能降解码成本但降不了声学模型+图的常驻内存。许可证 Apache-2.0，aarch64 有预编译 libvosk，但内存一票否决。

## 前端问题（比选模型更影响「唤醒难」）

原厂 turen 链含波束成形/AEC/降噪，主线目前是裸 PDM 4ch。任何唤醒引擎吃裸单通道远场信号都会打折。落地时至少做：4ch 选最佳通道或简单延时求和波束（麦克风阵列几何已知后）、高通+自动增益、播放时 AEC 或至少播放期间降灵敏度/用参考信号做简单回声抑制。先录一段真人远场「小雅小雅」在不同距离/电视背景下的样本做评估集，所有方案用同一评估集比，再定阈值。

## 落地步骤建议

1. **过渡（立即可做）**：正式 rootfs 带现代 glibc/libstdc++ 后，集成 sherpa-onnx zh-en KWS（chunk16、1 线程、int8）+ 能量 VAD 门控（静音时不跑 encoder，平均 CPU 随环境声占空比下降；电视常开的房间收益有限，需实测占空比）。关键词先用小雅小雅/魔镜魔镜，贾维斯改双读或英文。先用真人远场样本调 threshold/score。
2. **正选（并行推进）**：台式机上训 microWakeWord 三个模型（或先训小雅小雅一个验证全流程）。正样本按上文组合生成，负样本用官方预计算集 + 中文近音对抗词 + 家中电视/音乐录音。导出 int8 tflite + manifest（cutoff/sliding window 用评估集标定）。
3. **音箱集成**：主程序内嵌 TFLite C API（或 TFLite-Micro 静态库）+ 自写 mel 前端（40 bin、30ms 窗/10ms 步进、与训练特征严格对齐——这是最容易翻车的一致性问题，须用同一段 wav 在台式机和音箱上逐帧比对特征）。常驻成本预期单核约 2%。
4. **二级确认（可选）**：mww 触发后取环形缓冲 2–3 秒跑一次 sherpa KWS 复核，压误报；平均成本可忽略，代价是常驻 66MB RSS——内存紧张时可改为触发后才加载模型（冷启动约秒级，需实测）或不用。
5. **评估集先行**：家人真人、1/3/5 米、安静/电视/音乐背景各录一批「小雅小雅」+ 长时间背景录音测误报/小时；没有评估集不要调阈值。

## 风险与未测项
- 未测：真人远场检出率/误报率（需用户配合录音，夜间未做）；mww 中文自训实际效果（训练未跑）；openWakeWord mel 段 TFLite 版耗时（动态输入，估计不影响结论）；sherpa 冷启动加载时间；CPU 实际频率（无 cpufreq sysfs，RTF 为当前频率实测）。
- sherpa RSS 66MB 占可用内存约四成，与 Gemini 会话/音乐播放叠加时需做内存预算。
- TFLite aarch64 预编译来自社区 buildkit（mattn/go-tflite），正式集成建议自己交叉编译或锁定版本并校验来源。

## 实测工件位置
台式机 /tmp/wake-eval/（模型、bench 源码 ort_bench.c/tflite_bench.c/dtw_bench.c、Piper 合成样本；/tmp 重启即失，重要结论已写入本文件）。音箱 /wake-eval 临时目录测后删除。
