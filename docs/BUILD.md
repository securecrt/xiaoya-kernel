# 小雅构建手册（BUILD.md）

> **最新架构更正（2026-12-12 / 2026-12-13）**：
> 1. 音箱已切为**完全本地 UBI NAND 启动**（`xiaoya_root=ubi`，`/` = `ubi0:rootfs` **默认只读 `ro`** `ubifs`，热更时 `mount -o remount,rw /`；`/data` = `ubi0:data` 持久化配置与蓝牙配对，不再依赖 NFS）。新刷机规矩：`mtd3`（recovery）保留为纯 ramdisk 救砖保命符（非必要不再刷），新内核（≤10MiB）直接刷 **`mtd4`（boot）** 并 `nanddump` 回读校验，重启使用 `/usr/local/bin/reboot`。详见 `PROGRESS-2026-12-12.md`、`PROGRESS-2026-12-13.md`。
> 2. 唤醒为**纯 microWakeWord 8 波束直通、单唤醒词「小雅小雅」**（`build-xiaoya-frontend.sh` 不链接 sherpa，且 `libtensorflowlite_c.so` 已常驻 `rootfs/overlay/usr/local/lib/wake/`）；音乐播放已改为**音箱本地 MP4/AAC 解封装 + `faad` + 重采样**（非 `/stream.pcm`）。
> 3. 2026-12-13 完成全栈审计与 Batch 1 稳定性/CPU 加固，详见 `PROGRESS-2026-12-13.md`。

晓雅 Mini（axg_s420_v1 / Amlogic A113X / 256MB RAM / 256MiB NAND）完全自有系统：
主线 Linux 7.3.8 + 自制 rootfs + 开源唤醒 + Gemini Live + 音乐。原厂只剩硬件。
本文是总构建手册：环境、源码位置、一步步命令、产物、刷机护栏、常见故障。
不含任何密钥/Wi-Fi 密码。

相关文档索引：
- 任务清单：`TASKS.md`；进度：`PROGRESS-2026-12-10.md`、`PROGRESS-2026-12-11.md`、`PROGRESS-2026-12-12.md`、`PROGRESS-2026-12-13.md`
- 唤醒评估：`WAKE-EVAL.md`；唤醒 IPC/AEC 设计：`WAKE-IPC-AEC.md`
- AEC 评估：`AEC-EVAL.md`；功放增益逆向：`AMP-GAIN-RE.md`
- 音乐计划：`MUSIC-PLAN.md`；microWakeWord 集成：`MWW-INTEGRATION.md`
- 硬件摸底：`dts/HARDWARE.md`；rootfs：`rootfs/README.md`
- xiaoya-frontend：`rootfs/xiaoya-frontend/README.md`；AEC 库：`rootfs/aec/README.md`
- 训练数据：`mww-train/data/README.md`；xiaoya-ai：`~/workspace/xiaoya/README.md`

---

## 1. 环境与源码位置

构建机：台式机 CachyOS（i9，32 线程）。开发树：

| 路径 | 内容 |
|---|---|
| `~/workspace/xiaoya-kernel/` | 内核/DT/initramfs/rootfs/唤醒/训练（本文主树，下称 $XK） |
| `~/workspace/xiaoya/` | xiaoya-ai（Go，Gemini Live/工具/音乐/网页后台） |
| `~/workspace/xiaoya-re/rootfs/` | 原厂 rootfs 只读提取物（vendor 用户态、原厂声音来源） |
| `~/xiaoya-rootfs/` | NFS 导出的运行 rootfs（音箱的 `/`，由 build-rootfs.sh 生成） |
| `$XK/src/linux-7.3.8/` | 主线内核源码（含本地补丁：AD82584F、meson NAND、MMC 相位等） |
| `$XK/dts/meson-axg-s420.dts` | 板级 DTS（打包时拷入内核树编译 DTB） |
| `$XK/toolchain/current/` | aarch64 交叉工具链（buildroot glibc stable 2025.08） |
| `$XK/host-tools/` | 主机工具（bc/bison/m4 等，台式机缺的补齐） |
| `$XK/busybox-build/` | busybox 1.37.0 静态构建 + libtirpc（NFS mount 支持） |
| `$XK/dropbear-build/` | dropbear 2024.86 静态构建 |
| `~/workspace/tools/go/bin/` | Go 工具链（台式机无系统 go） |

主机依赖（已装）：`espeak-ng ffmpeg sox python-pip`、tmux、minicom、nfs-server、
rpcbind、uv（训练 venv）。内核构建不需要 sudo；NFS 导出/ufw 需要用户 sudo 一次性配置（§7）。

音箱访问：
- 主线系统：`ssh root@10.0.0.111`（dropbear，仅公钥；IP 为 DHCP，建议路由器做保留，
  音箱 MAC `8c:f7:10:1c:35:92`，台式机 MAC `74:13:ea:c0:cb:aa` 保留到 10.0.0.208）。
- 原厂系统：`ssh root@10.0.0.110`（无 SFTP，传文件用 ssh 重定向）。
- 串口：USB-TTL 115200 关流控，台式机 `/dev/ttyUSB0`，tmux session 0 里跑 minicom。
- 网页后台：`http://10.0.0.111:8080`。
- 主线 shell PATH 有时不全，手动命令先
  `export PATH=/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin`。

Wi-Fi 凭据：`$XK/wifi-creds.conf`（600，gitignore）。构建时注入 initramfs/rootfs 的
`/etc/wpa_supplicant.conf`（600）。不要打印、不要提交、不要写进文档。
Gemini key 只在音箱 `/etc/xiaoya/config.json` 的 `gemini.api_key`，同理。

## 2. 内核构建

```sh
cd ~/workspace/xiaoya-kernel
. ./build-env.sh        # 设置 XK/PATH/ARCH/CROSS_COMPILE/MAKE
$MAKE -j32 Image modules
```

`build-env.sh` 定义 `MAKE="make -C $XK/src/linux-7.3.8 O=$XK/build ARCH=arm64 CROSS_COMPILE=aarch64-linux-"`。
产物：`build/arch/arm64/boot/Image`，模块在 `build/` 下由打包脚本 modules_install。

内核配置：`kernel/config-m1.config` 为基线，`tools/config-trim.py` 裁剪 defconfig：

```sh
python3 tools/config-trim.py build/.config   # 就地编辑，KEEP 名单优先
$MAKE olddefconfig
```

**铁律**：新增驱动/config 符号必须同步加入 `tools/config-trim.py` 的 KEEP/FORCE 名单，
否则下次裁剪会被砍掉（历史事故：COMMON_CLK_PWM、RESET_MESON、FRDDR/TODDR、
cyw 模块、MTD_OF_PARTS、功放、NFS 都被裁剪坑过）。

**IPv6 必须保留**：CONFIG_IPV6=y 已加入 tools/config-trim.py KEEP/FORCE_Y（IPV6_SIT 在 FORCE_N）。2026-12-11 发现 IPv6 被裁剪规则砍掉，音箱无 SLAAC 地址，Go 双栈 DNS 等 AAAA 约 850ms；xiaoya-ai 的 IPv4 优先 DNS 只作兜底，不能替代内核 IPv6。验证：/proc/net/if_inet6 存在、wlan0 有全局 IPv6、ip -6 route 有默认路由。

关键本地补丁（都在 `src/linux-7.3.8/` 树内）：
- `sound/soc/codecs/ad82584f.c`：AD82584F 功放驱动，compatible `esmt,ad82584f`，
  I2C 0x31。**音量控件 invert=1**（寄存器越大越小声，见 §9）。
- meson NAND：BCH8/step512/strength8/bytes14，无 scrambler（bootloader 区除外），
  坏块 marker = 物理 OOB[0] != 0xff。
- meson-gx-mmc：DT 属性 `amlogic,core-clock-phase = <270>`（SDIO DAT 采样相位，
  原厂 core_phase=3；写 180 会导致 brcmfmac 全 F / -52）。
- Wi-Fi：开源 brcmfmac + 原厂固件 `fw_bcm43438a1.bin` + 原厂 nvram。
  原厂闭源 dhd.ko 是 4.9 模块，不能移植，不要再提议。

DTB 单独构建（打包脚本会自动做）：

```sh
cp dts/meson-axg-s420.dts src/linux-7.3.8/arch/arm64/boot/dts/amlogic/
$MAKE -j4 amlogic/meson-axg-s420.dtb
# 产物 build/arch/arm64/boot/dts/amlogic/meson-axg-s420.dtb
```

DTS 要点：根节点 `amlogic-dt-id = "banban_m_a113"`（对齐原厂，否则 U-Boot 不装
我们的 DTB）；仅 recovery 分区可写，其余分区 read-only；wifi32k period=30518ns。

## 3. 打包 boot 镜像（package-m1.sh）

```sh
cd ~/workspace/xiaoya-kernel
./package-m1.sh
```

脚本实际做的事（不要绕过它手动拼）：
1. `$MAKE -j32 Image modules`——**必须重编 Image**，只打包会静默打出旧内核
   （2026-12-10 事故）。
2. modules_install 到 `modules-stage/`，按 keep 名单剪枝 + depmod。
   keep 名单含 `brcmfmac-cyw/wcc/bca.ko`（fwvid 插件，无 Kconfig 符号、
   不在 modules.dep，靠 request_module 加载，删了 Wi-Fi attach 失败）。
3. 构建 initramfs：`MODULES_DIR=... OUT=out/initramfs-m1.cpio.gz initramfs/build-initramfs.sh`。
4. 编译 DTB 到 `out/meson-axg-s420.dtb`。
5. Image 做 LZMA-Alone（`xz --format=lzma --lzma1=preset=9,dict=32MiB`）+ u32-LE
   原始大小尾巴（原厂格式），并做解压往返校验。
6. `package/mkbootimg.py pack` 打 Android boot v0：
   kernel=kernel.lzma、ramdisk=initramfs-m1.cpio.gz、second=DTB，
   cmdline `earlycon=meson,mmio32,0xff803000,115200n8 console=ttyAML0,115200 loglevel=7`。

产物：`out/boot-mainline.img`（约 11.3MB），脚本末尾打印 sha256 与大小。
镜像必须 ≤16MiB（recovery 槽）；注意已超过 boot 分区 10MiB 上限，正式刷 boot 前需瘦身。
给用户自己账户读的副本放 `/tmp/boot-mainline.img` 并 chmod 644。
已知好镜像备份：`out/known-good-3c79ba89.img` 等，失败回落用。

initramfs 单独构建：

```sh
cd initramfs
./build-initramfs.sh                                   # -> initramfs.cpio.gz
MODULES_DIR=/path/to/lib/modules OUT=/path/out.gz ./build-initramfs.sh
VENDOR_ROOTFS=/path/to/vendor-rootfs ./build-initramfs.sh
```

用户态 = 静态 busybox 1.37.0（131 applet）+ 原厂 glibc 2.23 工具
（wpa_supplicant、alsa-utils、mtd-utils、kmod）。NAND 写工具只有
`flash_erase` + `nandwrite`（给 self-flash 用），无 ubiformat 等。
initramfs 必须带 `/etc/netconfig` + `/etc/protocols`，否则 busybox NFS mount
报 `RPC: Unknown protocol`。init 容错：`set +e`，助手失败隔离，PID 1 不退出。

busybox 重构（一般不用重做）：源码 `busybox-build/busybox-1.37.0/`，
配置 `busybox-build/busybox.config`（defconfig + STATIC + awk libm + ps wide +
vi regex；关 wget https、关 SHA HWACCEL）。NFS mount 需 libtirpc 静态库
（`busybox-build/tirpc-prefix/`），开 `CONFIG_FEATURE_MOUNT_NFS=y`。
dropbear：`dropbear-build/dropbear-2024.86/`，静态、密码认证编译期关闭、仅公钥。

## 4. 刷 recovery 试验槽与启动（护栏）

**护栏（不可违反）**：
- 只刷 recovery 分区 `mtd3`（16MiB）。boot/rootfs/data 不动；不改 bootcmd
  （等用户拍板）。未确定能启动的内核不得刷 boot 分区。
- 绝不碰 mtd0 bootloader、mtd1 tpl、boot_flushdata、data 卷格式化。
- 起不来断电重启即回原厂系统（试验槽保险）。

分区表（/proc/mtd 实测）：mtd0 bootloader 2MiB、mtd1 tpl 8MiB、mtd2 misc 2MiB、
mtd3 recovery 16MiB、mtd4 boot 10MiB、mtd5 system 212MiB，擦除块 128KiB。

self-flash（音箱主线系统内执行，initramfs 与 rootfs 都有）：

```sh
self-flash <image> [expected-sha256] [--reboot]
```

硬编码 mtd3，校验 /proc/mtd 为 recovery 16MiB、镜像大小与 Android magic、sha256；
`flash_erase -> nandwrite -p -> nanddump` 回读比对；失败非零退出且绝不重启；
`--reboot` 仅回读验证通过后生效。

U-Boot 手动启动（串口，提示符 `axg_s420_v1#`，bootdelay=1，重启时连发 Ctrl-C 停住）。
**必须先装 DTB**，否则 U-Boot 用原厂 DTB 会 clkc defer、ttyAML0 不注册：

```text
imgread dtb recovery 0x1000000
imgread kernel recovery 0x1080000
bootm 0x1080000
```

自主闭环（推荐，台式机执行）：

```sh
cd ~/workspace/xiaoya-kernel
tools/auto-cycle.sh [image]            # 默认 /tmp/boot-mainline.img
AMP_TEST=1 tools/auto-cycle.sh         # 附带低音量 amp-test
TMUX_SESSION=0 SPEAKER_IP=10.0.0.111 tools/auto-cycle.sh
```

闭环：预检（镜像≤16MiB、tmux/minicom 在、SSH 通）→ 传镜像（NFS 优先，ssh 兜底，
音箱侧校验 sha256）→ self-flash 回读 → SSH reboot → tmux 连发 Ctrl-C 等 U-Boot →
imgread/bootm → 等 SSH 上线 → 验证清单。每步超时，失败停在当前状态并打印
tmux pane 尾部。成功输出 `AUTO-CYCLE OK`。前提：音箱当前跑主线且 SSH 可达、
tmux session 0 里 minicom 接串口。

## 5. NFS rootfs

构建（台式机）：

```sh
cd ~/workspace/xiaoya-kernel/rootfs
./build-rootfs.sh        # -> ~/xiaoya-rootfs（可用 ROOTFS= 覆盖目标，
                         #    VENDOR_ROOTFS= 覆盖原厂提取物路径）
```

内容：静态 busybox（400 applet）、dropbear 仅公钥、alsa-utils、Wi-Fi 工具、
netconfig/protocols、AP6212 固件、内核模块、`overlay/`（/sbin/init + 助手
status/volume/led/mic-test/amp-test/self-flash/reboot/xiaoya-frontend-service/ai-service 等）
+ 原厂声音（§10）。重构只清托管目录，保留导出目录里无关文件
（hello.txt、boot-mainline.img）。Wi-Fi 凭据与 SSH 公钥构建时注入，不打印。

NFS 服务端一次性配置（用户 sudo 已完成，记录备查）：
- `/etc/exports`：`/home/muse/xiaoya-rootfs 10.0.0.0/24(rw,sync,no_subtree_check,no_root_squash)`
- 启用 `nfs-server`、`rpcbind`；mountd 固定端口 20048
  （`RPCMOUNTDOPTS="-p 20048"`，busybox mount 只走 NFSv3）。
- ufw 放行局域网 2049/tcp、111/tcp、111/udp、20048/tcp、20048/udp。
- `/home/muse` others 可执行、导出目录 777（用户账户要能访问）。

音箱侧：initramfs `etc/nfs.conf` 预置
`NFS_SERVER=10.0.0.208`、`NFS_EXPORT=/home/muse/xiaoya-rootfs`、
`NFS_MOUNT=/mnt/nfs`、`NFS_ROOTFS=1`。init 前台有界跑 nfs-auto，
校验挂载点与 `$NFS_MOUNT/sbin/init` 可执行后 `exec switch_root`；
失败回落串口 shell。数据模式挂载参数 `soft,timeo=50,retrans=2,nolock`，
rootfs 模式 `hard,nolock`。台式机 IP 变则 NFS root 断——做 DHCP 保留。
U-Boot bootargs `nfsrootfs=0` 可单次禁用 switch_root。

rootfs init 接管 Wi-Fi（开机自连）、dropbear、音频路由、LED、xiaoya-frontend-service、
ai-service，助手失败隔离。DHCP 续租守护永不 flush 地址（保 NFS）；
ntpd 常驻，时区 America/Los_Angeles。

## 6. xiaoya-frontend（唤醒 daemon）与 AEC

```sh
cd ~/workspace/xiaoya-kernel/rootfs/aec
./build-aec.sh           # SpeexDSP 1.2.1 精简静态库 libspeexdsp.a + host 测试
cd ../xiaoya-frontend
./build-xiaoya-frontend.sh     # 编译 xiaoya-frontend + 组装 bundle 到 overlay 与 live rootfs
```

- AEC：SpeexDSP echo+preprocess，`libspeexdsp.a` 约 66KB 静态链入 xiaoya-frontend。
  loopback 参考必须 48k 采集（16k 会锁 TDM 时钟导致播放 EINVAL），FIR 抽取到 16k；
  增益 staging 0dB。`--no-aec` 可回落旁通。选型与数据见 `AEC-EVAL.md`。
- xiaoya-frontend：常驻独占采集 `hw:0,3`（PDM 4 麦 S32_LE 16k），能量 VAD 门控
  sherpa-onnx KWS（zh-en-3M，过渡方案），关键词“小雅小雅”“魔镜魔镜”
  （`keywords.txt` 拼音），score 2.0 / threshold 0.15。空闲 CPU 约 0.6% 单核，
  RSS 约 48–54MB。bundle 在 `/usr/local/lib/wake/`（自带 glibc/libstdc++，
  因 rootfs glibc 2.23 无 libstdc++）。构建需要 `/tmp/wake-eval` 下的
  sherpa-onnx v2.0.4 与 KWS 模型包，缺失时按脚本头注释从
  https://github.com/k2-fsa/sherpa-onnx/releases 重新下载。
- 服务：`xiaoya-frontend-service start|stop|status|log`；supervisor respawn，快速崩溃
  回落 mic-vad；init 开机自启。调参免重编：
  `FRONTEND_ARGS="--threshold 0.2 --score 1.5" xiaoya-frontend-service restart`。
- IPC：xiaoya-frontend 是采集唯一主人，Unix socket `/run/xiaoya-audio.sock`
  向 xiaoya-ai 送 WAKE 事件 + 40ms s16le 16k 帧 + 模式控制
  （idle/music/session/muted）。xiaoya-ai 永不打开采集设备。
- 音频路由（audio-route 开机自动设）：播放 `FRDDR_C SINK SEL=OUT 2`、
  `TDMOUT_C SRC SEL=IN 2`；采集 `TODDR_A SRC SEL=IN 4`（PDM->hw:0,3）、
  `TDMIN_LB SRC SEL=IN 2`、`TODDR_B SRC SEL=IN 6`（loopback->hw:0,4）。
  arecord 须 S32_LE，首 0.5 秒 settling 丢弃。LED 亮会抬 mic 底噪，
  VAD 已做 offset 补偿。

mic-vad（纯 VAD 回落）：`rootfs/mic-vad/build-mic-vad.sh`，见其 README。

## 7. microWakeWord 训练

```sh
cd ~/workspace/xiaoya-kernel/mww-train
.venv/bin/python generate.py     # 生成数据（seed 固定，可复现；已存在跳过）
.venv/bin/python make_features.py
./train.sh                       # CPU 训练（CUDA_VISIBLE_DEVICES=-1）
.venv/bin/python eval_offline.py # 离线评估
```

- 环境：uv + Python 3.11 venv（`.venv/`）+ TF 2.22 CPU；piper-tts[zh]
  三音色 huayan/chaowen/xiao_ya。GPU 需 JIT 编译太慢，小模型 CPU 够。
- 数据：14100 条 16kHz mono（正 10500 含用户真人样本增强 500，
  负 3600 含 40 个对抗词），train/val/test 8/1/1 防泄漏。细节 `data/README.md`。
- 配置 `training_parameters.yaml`：mixednet，training_steps [15000, 5000]，
  batch 128；train.sh 传 pointwise_filters 等结构参数。
- 产物：`trained_models/xiaoya_xiaoya/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite`
  （int8 约 61KB）。声学验证 13/13 检出、0/10 误报（耳麦贴麦）。
- 集成进 xiaoya-frontend 常驻的方案见 `MWW-INTEGRATION.md`（未部署，sherpa 退居二级确认）。
- 用户真人样本原在台式机 `/tmp/xin-xiaoya2.wav`（非持久，尽快复制进开发树）。

## 8. xiaoya-ai（Go）构建部署

源码 `~/workspace/xiaoya/`，入口 `cmd/xiaoya-ai`。两种构建：

```sh
# A. 脚本（Docker golang:1.24-alpine，含 CA 刷新 + go test + 交叉编译）
cd ~/workspace/xiaoya && ./scripts/build.sh     # -> dist/xiaoya-ai

# B. 本地 Go 直接交叉编译（台式机 Go 在 ~/workspace/tools/go/bin）
export PATH=$HOME/workspace/tools/go/bin:$PATH
cd ~/workspace/xiaoya
go vet ./... && go test ./...
CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -trimpath -ldflags="-s -w" \
  -o dist/xiaoya-ai-arm64 ./cmd/xiaoya-ai
```

静态二进制约 7.6MB，不依赖 rootfs glibc。部署到主线音箱：把二进制放到
NFS rootfs `~/xiaoya-rootfs/usr/local/bin/xiaoya-ai`（overlay 源在
`xiaoya-kernel/rootfs/overlay/usr/local/bin/`，build-rootfs 会带入），
`ai-service` supervisor 拉起：`xiaoya-ai -config /etc/xiaoya/config.json -addr :8080`。
（`scripts/deploy.sh` 是原厂系统 /data 部署路线，主线不用。）

配置 `/etc/xiaoya/config.json` 关键字段（audio 段）：
- `frontend`: `wake`（主线 wake-daemon）| `turen`（原厂，零行为变化）
- `wake_socket`: `/run/xiaoya-audio.sock`
- `mixer_control`: `AD82584F Master`（主线）；原厂为 `Master`
- `echo_gate`: true（半双工回声门）
- `volume`: 默认 170，范围 120–220（原厂标尺，§9）
- `wake_ack_enabled` / `wake_ack_text`: 本地唤醒应答开关（§10），默认关
- `greeting_enabled` / `greeting_text`: 开机问候
- `gemini.api_key`: 唯一 key 来源，不写文档不进仓库
- 网页保存 config 必须保留部署字段（frontend/wake_socket/mixer_control/
  echo_gate/preroll_seed_ms），handleConfig 已做保留，改网页表单时勿破坏。

唤醒音频边界（定版逻辑）：**唤醒事件前音频全部丢弃，只送唤醒后/滴声后的
实际语音给 Gemini**。交互模型是先说“小雅小雅”、等滴声、再问问题；
把唤醒词送上云会让模型回“我在”且增加首答延迟。禁止本地关键词匹配兜底语义命令。

播放：aplay sink，音乐 sodam-svc `/stream.pcm` 为 48kHz 立体声 S16_LE PCM
零解码直放（`aplay -D hw:0,2 -f S16_LE -r 48000 -c 2 -t raw`，单声道走 plughw，
TTS 24k 上采样 48k）。播放单主人归 xiaoya-ai，唤醒打断走队列代号握手。

## 9. 功放与音量（AD82584F）

- 驱动照抄原厂三张寄存器表（1415 次 I2C 写），表 A 连 datasheet 标注
  Prohibited 的寄存器也照写，不要删减；reg_defaults 与表 A 有 57 处不同，不要混用。
- **invert 根因**：寄存器值越大越小声（reg0=+12dB、24=0dB、每步 -0.5dB、
  231+ 静音）。原厂控件 invert=1，主线曾写反为 0，导致 Master=5 已过大、
  0 实为满增益。修复三行 invert 0->1，恢复原厂标尺：
  120≈几乎听不到（-55.5dB）、170 正常（-30.5dB）、220 大声（-5.5dB），默认 170。
- 不要用 clamp/数字衰减绕过增益链；先以原厂为标准答案逐级对齐。
  新功放参数与原厂可能仍略有差异，后续 A/B 精调 Ch/EQ。
- 音箱上 `volume [get|<0-255>|up|down|mute]`；夜间测试宁小勿大，
  出声前先核对音量方向与实际值。chip id 读回 0x53（预期 0x52）只警告不失败。

## 10. 原厂声音

来源：原厂 rootfs 提取物 `~/workspace/xiaoya-re/rootfs/etc/activation/custom/res/`：
- 唤醒应答 `awake_01..07.wav`（原厂 voicecommand.lua ON_TRIGGER 随机 1–7）
- 开机声 `boot.ogg`（boot.lua onBoot）
- 连接失败 `connect_common_failure.wav`（wifi.lua ON_WIFI_CONN_FAILED）

转 24kHz 单声道 WAV 进 overlay `rootfs/overlay/usr/local/share/`
（`wake-ack/awake_0N.wav`、`boot.wav`、`connect-failed.wav`、`wake-beep.wav`），
build-rootfs 自动带入。时序：唤醒→蓝闪连接中→**setupComplete 后**本地播
awake 应答（wake_ack_enabled 时，替代滴声；关则滴声）；连接失败/超时→
红灯+本地失败语音。信号不撒谎：连上才播“我在”。开机声在 wake daemon
连上且 idle 时播一次（uptime<300s + /run marker 防 ai 重启重播）。

## 11. 常见故障

| 现象 | 根因/处理 |
|---|---|
| U-Boot 启动后无 shell、clkc defer | 没先 `imgread dtb`，用了原厂 DTB。按 §4 三条命令 |
| brcmfmac 全 F / -52 | MMC core-clock-phase 不是 270；或 cyw 插件被剪枝删掉 |
| Wi-Fi 不自连 | initramfs 缺 `/var/run/wpa_supplicant` 目录（脚本已 mkdir）；查 `/tmp/wifi-auto.log` |
| busybox mount NFS 报 Unknown protocol | initramfs 缺 `/etc/netconfig`（+protocols） |
| NFS root 断 | 台式机 IP 变了；更新 nfs.conf NFS_SERVER 并重打包，或做 DHCP 保留 |
| 打包后改动没生效 | 绕过 package-m1.sh 手动拼导致旧 Image；永远用脚本 |
| config 符号消失 | 没加进 tools/config-trim.py KEEP 名单 |
| 音量 0 却满增益/爆响 | invert 写反的旧镜像；刷 invert 修复版，标尺 120–220 |
| 网页音量滑杆与后端不一致 | 滑杆 min/max 应由后端下发 120/220，勿硬编码 |
| arecord Invalid argument | 采集 mux 没接通（audio-route 没跑）或用了 S16（须 S32_LE） |
| 播放 EINVAL | loopback 用 16k 采集锁 TDM 时钟；参考必须 48k |
| Gemini 回“我在” | 唤醒词音频被送上云；检查 preroll 丢弃逻辑（§8） |
| SSH host key 冲突 | dropbear host key 变化；`ssh-keygen -R 10.0.0.111` 后重连 |
| init panic exitcode 0x200 | init 脚本语法错误；overlay 脚本改完先 `sh -n` 全检 |
| dwc2 probe -16 / KASLR seed / misaligned 警告 | 已知无害瑕疵，dwc3 正常；KASLR 后续 DTB 加 kaslr-seed |

## 12. 后期正式化（未拍板，勿擅自）

rootfs 瘦身进 NAND、刷 boot+system、改 bootcmd 正式启动、整机脱离原厂：
必须等用户明确拍板。当前全部试验只占 recovery 槽，断电回原厂。
