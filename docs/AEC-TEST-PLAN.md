# AEC 闭环测试计划

定版日期：2026-12-11（用户定顺序：先干净环境定参数，再 wake-daemon 验效果）

## 1. 目标
- 量出 AEC 效果随播放音量（Master 120–220）的曲线，不是单点结论。
- 定版参数：tail、ref-delay、preprocess 抑制量、参考缩放跟随音量的方法。
- 验收：边放边唤醒检出、零自触发；达标后评估关 echo_gate。

## 2. 两阶段（不跳步）
- 阶段一（干净隔离）：停 xiaoya-frontend/xiaoya-ai/mic-vad，arecord 双轨采集，
  离线 SpeexDSP（host 同源码构建）扫参数。daemon 不参与，避免其
  参考轨重复块损坏污染结论。
- 阶段二（实际效果）：参数定版后部署 xiaoya-frontend，耳麦贴麦放唤醒词
  测边放边唤醒与自触发，关/开 AEC 对照。

## 3. 干净环境与设备释放
- 停 ai-service、xiaoya-frontend-service、mic-vad-service；pidof 校验无残留，
  有残留即作废（interference guard）。
- audio-route 重设 mux；播放 hw:0,2、PDM 麦 hw:0,3（4ch 16k S32）、
  loopback 参考 hw:0,4（2ch 48k S32）。
- 台式机麦克风：Plantronics C320-M，位置/增益固定不动；
  muse 账户经 PIPEWIRE_REMOTE=/run/user/1000/pipewire-0 用 pw-record
  指定 source 录音（pactl 只见 auto_null 是 muse 自有 pulse 的假象，
  ALSA 直录被 PipeWire 占用，pw-record 是已验证路径，静默约 -72.7dBFS）。

## 4. 素材
- 固定素材 /tmp/music-loop48.raw（48k 立体声 s16，24s），sha256 记录
  进输出目录 material.sha256；传音箱后字节数校验一致才开测。
- 每档录 16s，起播在录音开始后 2s（前段静默作基线/对齐参考）。

## 5. 音量档与重复
- 先 120/170/220 三点验证脚本全链路与校验，通过后扩细化档
  120/140/160/180/200/210/220。
- 每档重复 2 次；两次 mic/desktop 电平差 >3dB 作废重测。
- 每档 volume 设置后读回校验（volume get 必须等于目标档）。

## 6. 同步方法
- 音箱双轨同一脚本内并行 arecord，样本计数对齐；lag 用互相关实测，
  不假设。台式机麦克风与音箱录音同档并行启动，只比电平不比样本。
- 离线前端复刻 xiaoya-frontend：每通道 HP(a=0.98)、四麦均值；参考立体声
  均值、HP@48k、63 抽头 FIR 抽取 16k。

## 7. 前置校验（不合格自动作废重测并记录）
- 静默基线：无播放录 8s，ref 必须全静（<-70dBFS），记录 mic/desktop 底噪。
- 文件大小精确等于时长×采样率×通道×字节。
- ref 播放段 RMS >-60dBFS（证明真在播）、重复块率 <5%
  （只查播放段，前段静默零块不算损坏）。
- mic/desktop 无削波样本（|x|>0.999 计数为 0）。
- 素材哈希、音量读回、设备占用如上。

## 8. 指标
- 每档每变体：mic/ref/desktop 电平、lag、宽带相关、clean 电平、ERLE
  （稳态窗：录音 6s 至结束前 1s，避开收敛头）。
- 变体：tail 64/100/200ms × preprocess 开/关；另加参考按音量缩放
  （+0.5dB/步、以 170 为基准）对照，验证参数跟随音量。
- 输出 curve.csv + validation.json，原始 wav 留档可复算。

## 9. 参数定版标准
- 大音量档（200–220）ERLE 为主要判据，小音量回声贴底噪只作参考。
- 选 ERLE 高且双讲风险低者：preprocess 抑制 -40/-15 分工保守，
  tail 不盲目加长（收敛慢）。参考缩放若明显改善则定版跟随公式。
- lag 定版值进 xiaoya-frontend ref-delay，部署后 dump 三轨复核相干 ≥0.8、
  重复块率 <5%（修 daemon 参考完整性是阶段二前置）。

## 10. wake-daemon 阶段验收
- 部署定版参数，Master 170/200/220 播放音乐中耳麦贴麦放真人
  「小雅小雅」各 3 次，检出率记录；播放中零自触发。
- 关 AEC 对照组应更差/自触发，证明测试有效。
- echo_gate 关闭与否以检出+零自触发为准，不达标保留 echo_gate。

## 11. 恢复状态
- 无论成败：Master 恢复 170，xiaoya-frontend-service、ai-service 拉起，
  pidof 与 volume get 校验后才算结束。
- 结果写入 AEC-CALIBRATION.md 与 TASKS.md，旧数据作废原因保留。
