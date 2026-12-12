# 音乐播放链评估（2026-12-11，与AEC并行，未占用音箱）
## 现状
- 汽水源：PVE sodam-svc /stream.pcm 已是 48kHz 立体声 S16_LE PCM，xiaoya-ai internal/music/player.go 拉流 pipe 给 pacat（PulseAudio）。解码在服务端，音箱端零解码。
- Gemini TTS：internal/audio/playback.go 24kHz 单声道 PCM 同样走 pacat；本地文件 PlayFile 走 paplay/ffmpeg。
- 主线 rootfs 已有 aplay/amixer（alsa-utils），无 PulseAudio、无 ffmpeg。
## 结论：不需要解码器
音乐流是 PCM，移植只需把 pacat 换成 aplay：
  aplay -D hw:0,2 -f S16_LE -r 48000 -c 2 -t raw --buffer-time=120000
TTS 同理 -r 24000 -c 1（或重采样48k统一）。ffmpeg/mpg123/opus 均不需要，除非将来本地文件/直链mp3播放，再交叉编译静态 ffmpeg 最小版（预计8-15MB）或 mpg123（~200KB，仅mp3）。
## 共存设计（播放单主人）
- xiaoya-ai 独占 hw:0,2 播放：音乐流与TTS共用一个输出仲裁（现有解耦结构保留，只换 sink 实现，config audio.frontend 区分 turen|wake 同理加 playback sink）。
- xiaoya-frontend 只采集不播放（提示音例外，ai连接期间不响铃，WAKE-IPC-AEC.md 已定）。
- AEC参考走硬件loopback hw:0,4，不依赖播放进程，音乐/TTS都自动进参考。
- 音量：amixer AD82584F Master 0-255，原厂常用120-220，volume助手已通；音乐/TTS音量比在ai内做数字增益，硬件音量只设一次。
- 打断：唤醒检出→ai暂停音乐流（cancel HTTP）→TTS播放→恢复，现有队列代号握手机制保留。
## 落地清单
1. player.go/playback.go sink抽象：pacat|aplay 两后端，aplay参数如上，buffer 120ms对齐原latency-msec。
2. 无新二进制交叉编译（aplay已在rootfs）；可选 mpg123 静态备用。
3. 验证：低音量播汽水流、唤醒打断、AEC下边放边唤醒（等AEC线）。
