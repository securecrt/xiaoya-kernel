# 小雅功放增益链无声逆向（2026-12-11 凌晨）

结论先行：**方法偏差在主线 ad82584f 控件 invert 写反**，不是缺数字衰减、不是音量标尺要改。
原厂 ALSA Master 120–220 标尺是对的，最终恢复该标尺；0..40 仅临时防爆，不能当方案。
今晚未出声、未启动播放/ai/wake 服务、未改音量映射定版。

## 根因（已证实）

原厂 kernel（fw/boot.img 解 LZMA 得 Image 17,809,920B）控件表 @0xa1df28 起三条
snd_kcontrol_new，private_value 指向 soc_mixer_control（.data @0x10b7708/0x10b76a0/0x10b7638），
字段 min=0、max=255、platform_max=255、reg=3/4/5、rreg=3/4/5、shift=0、rshift=0、**invert=1**。
TLV @0xa1e028：DECLARE_TLV_DB_SCALE(-10300, 50, 1)，与主线相同。

主线 `src/linux-7.3.8/sound/soc/codecs/ad82584f.c` 三行：
`SOC_SINGLE_TLV("Master/Ch1/Ch2 Volume", reg, 0, 255, 0, tlv)` —— 第 5 参数 invert=0，写反。

AD82584F 寄存器增益（datasheet Rev2.6，经 TASKS.md 增益差条目核对）：
reg 0 = +12dB，reg 24 = 0dB，每 +1 步进 -0.5dB，reg 230 = -103dB，reg 231..255 = 静音。
总增益 = Master + Channel（钳 +24..-103dB）。寄存器值越大越小声，所以原厂必须 invert。

## 账目（已证实，纯算术）

原厂 invert=1，ALSA v -> reg = 255-v；Ch init reg 0x18=24 = 0dB：
- v120 -> reg135 -> -55.5dB（几乎听不到，与用户现场一致）
- v170 -> reg85 -> -30.5dB（常用区中点）
- v220 -> reg35 -> -5.5dB（上限）
- init reg 0x1b=27 -> ALSA 读数 228，-1.5dB；Ch init ALSA 读数 231

主线 invert=0，ALSA v -> reg = v（方向反了，数值越大越小声）：
- v5 -> reg5 -> +9.5dB；若 Ch 也被设 0（+12dB）总 +21.5dB
- v20 -> +2dB，v40 -> -8dB，v60 -> -18dB（仍远超原厂标尺）
- 对照原厂 v170 的 -30.5dB：主线 v5 高 40dB（Ch 未动）到 52dB（Ch=0）
- **当前 Master/Ch1/Ch2=0 是满增益 +24dB 钳位，不是静音**；只是无播放源才无声。
  当前驱动下真静音 = ALSA 255（reg255）；invert 修复后 ALSA 0 才是静音。

这完全解释全部现场现象：原厂 120 听不到、主线 5 过大、20/40/60 更震耳、
xiaoya-ai 按 120 设音量被 clamp 到 40 仍巨大。无需假设任何额外数字衰减。

## 逐级增益链证据

PCM -> HAL/软件衰减 -> FRDDR/TDM -> I2S 槽位 -> AD82584F -> 喇叭

1. PCM/HAL（已证实无固定衰减）：原厂 rootfs/etc/asound.conf 为 plug -> asym -> hw:0,2，
   无 softvol；etc/pulse/default.pa `module-alsa-sink device=hw:0,2 tsched=0`，
   音量走 ALSA Master 硬件控件，无固定软件衰减配置。xiaoya-ai pacat 默认满幅送入。
   推测成分：PulseAudio stream/device restore 可能存过非 100% 值，但量级远不足几十 dB，
   且 xiaoya-ai 一直按 Master 120–220 工作、听感正常，排除为主因。
2. FRDDR/TDM（已证实旁通）：主线 DTS 路由 FRDDR_C -> TDMOUT_C -> TDMC -> AD82584F；
   axg-tdmout.c Lane Volume / Gain Enable 控件存在，但真机 Gain Enable=off、Lane=0，
   增益级未启用。原厂 vendor DT 无增益配置证据。排除。
3. I2S 槽位缩放（已证实一致）：DTS dai-link-6 i2s、2 slots x 32-bit、mclk-fs=256、
   continuous-clock，与原厂 vendor link 一致；S16/plughw 单声道复制与重采样不产生增益；
   loopback ref RMS -20dBFS/peak -2.4dBFS 证明数字电平正常。排除。
4. AD82584F 寄存器（已证实照抄无误）：表 A 134 寄存器 + 两组 128 条 EQ 系数与原厂
   ad82584f-re.md 逐项一致，主线驱动 init_seq 原样写入；reg 03=0x1b、04=05=0x18。
   57 处 reg_defaults 差异是 POR 默认值，init 必写覆盖，非增益来源。唯一偏差是控件 invert。
5. 喇叭/PVDD/PD 引脚（未测，量级不符）：无证据表明与原厂不同；且 invert 一项已把
   几十 dB 账目完全对上，不需要引入。明天 A/B 若 120/170/220 听感与原厂一致即关闭此项。

## 修复（明天出声前做，今晚不做）

ad82584f.c 三控件 invert 0 -> 1，TLV 不动。不需要数字衰减、不需要改路由、
不需要改 xiaoya-ai 120–220 标尺。连带修正假设「0=静音/低=小声」的代码数值：
rootfs volume mute、amp-test 的 Master60、config volume=3、wake beep/音乐测试低音量值，
全部按修复后标尺重定（120 起步）。临时 clamp wakeVolumeSafeMax=40 在 invert 修复
上机且 120–220 听感验证通过后删除。

## 明天 A/B 测量计划（用户上班后、安静环境）

0. 安全前置：任何出声/重启 ai 之前，先确认当前驱动下 Master 写 255 静音（或先上 invert
   修复）；禁止以 0 作静音启动播放服务。单线操作，全局音量锁，一次只开一个播放源。
1. 无声核对：刷 invert 修复版 recovery 后，amixer 读数应 Master=228、Ch1/Ch2=231；
   i2cget reg03=0x1b、reg04=05=0x18。对不上先停，不出声。
2. 同 PCM 同 Master A/B：同一 48k 立体声 PCM（-20dBFS 正弦或人声），原厂与主线各在
   Master 120/170/220 播放；耳麦/麦克风固定位置录声压，loopback 同步录数字电平。
   预期：两边声压差 <2dB，120 几乎听不到、170 正常、220 大声但不震耳。
3. 寄存器 dump 对照：两边 amixer contents 全量 + AD82584F reg 0x00–0x1c i2c 读回，
   逐项 diff；除状态位（0x01）外应一致。
4. 通过后：删 wakeVolumeSafeMax 临时上限，config volume 回 120–220 标尺值（如 170），
   恢复 ai 自启；再做 AEC 声学标定（正常音量区）与播放中唤醒。
5. 若 A/B 仍差 >6dB：再查 PVDD 电压、PD 引脚状态、故障寄存器 0x84/85、EQ bank 是否
   真正 commit；不要先加数字衰减掩盖。
