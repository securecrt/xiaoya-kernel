# 小雅全流程详细操作手册

本文是 BUILD.md 的逐步展开版：每一步写清前提、命令、预期输出、
失败现象与处理、为什么这么做。串口/U-Boot 单独详见 SERIAL-UBOOT.md，
故障恢复见 RECOVERY.md，配置字段见 CONFIG-REFERENCE.md。
硬件：晓雅 Mini，板 axg_s420_v1，Amlogic A113X 四核 A53，256MB RAM，
256MiB NAND。目标：主线内核 + 自制 rootfs + 开源唤醒 + Gemini + 音乐，
原厂只剩硬件。这是开发，不是破解。

## 0. 安全护栏（每一步之前先确认）
前提：理解试验槽模型。为什么：bootcmd 未改，正常启动永远走原厂，
主线只占 recovery 分区 mtd3（16MiB），起不来断电回原厂，
这是所有试验的保险。
- 只刷 recovery mtd3；boot/rootfs/data 不动；不改 bootcmd（等用户拍板）。
- 绝不碰 mtd0 bootloader、mtd1 tpl、boot_flushdata、data 格式化。
- 未确定能启动的内核不得刷 boot 分区（主力机实验机一样）。
- 逆向原厂只读，不写原厂分区。
- 夜间声音宁小勿大；出声前核对音量（修复后 0=静音、120 几乎听不到、
  170 正常、220 上限；旧 invert 写反镜像 0=满增益禁止出声）。
- Gemini key、Wi-Fi 密码不打印、不进文档/仓库/日志。
失败处理：任何一步与护栏冲突，停，先问用户。

## 1. 串口连接
前提：USB-TTL 线、台式机 /dev/ttyUSB0（CH340）、tmux session 0 minicom。
为什么：串口是唯一能在 U-Boot 阶段干预的通道，网络没起来时全靠它。
命令（台式机）：
```sh
tmux attach -t 0
```
预期：看到 minicom 界面，音箱上电后滚动 U-Boot/内核日志。
参数：115200、8N1、关流控。接线 TX↔RX 交叉、GND 共地、不接 VCC。
失败：无输出查接线交叉/波特率/流控/设备占用；乱码查波特率；
输入无反应多半流控没关。只看日志不进入：
```sh
tmux capture-pane -t 0 -p | tail -50
```
预期：最近 50 行串口日志。退出 tmux 用 Ctrl-B d，不杀 minicom。

## 2. 进 U-Boot 并手动启动主线
前提：串口通，recovery 已刷主线镜像。为什么：bootdelay=1 窗口极短，
必须连发 Ctrl-C；必须先装 DTB，否则原厂 DTB 导致 clkc defer、
ttyAML0 不注册、进不了 shell。
操作：重启/上电瞬间连发 Ctrl-C，看到提示符后逐条输：
```text
imgread dtb recovery 0x1000000
imgread kernel recovery 0x1080000
bootm 0x1080000
```
预期：提示符 `axg_s420_v1#`；两条 imgread 无报错；
bootm 后内核日志滚动，Machine model: Rokid Mini (axg_s420_v1)，
进 shell，LED 灯环亮，Wi-Fi 自连后 SSH 10.0.0.111 可达。
失败：没停住直接进原厂——重来，Ctrl-C 要更早连发；
bootm 后无输出/clkc defer——没先 imgread dtb，断电重来；
panic——记日志，断电回原厂，按 RECOVERY.md 排查，勿反复试同一坏镜像
（已知坏镜像 64284b1a init 语法 panic 不要再启动）。
原厂系统串口登录：启动完成后输 root 回车。

## 3. 内核构建
前提：台式机开发树 ~/workspace/xiaoya-kernel，交叉工具链在 toolchain/current，
源码 src/linux-7.3.8 含本地 patch（patches/0001-0004）。
为什么：老设备上新内核发挥性能，原厂 4.9 网络栈/TLS 卡顿。
命令：
```sh
cd ~/workspace/xiaoya-kernel
. ./build-env.sh
$MAKE -j32 Image modules
```
预期：编译完成，产物 build/arch/arm64/boot/Image 与模块；
台式机 32 线程全量约分钟级。
失败：缺 bc 等主机工具查 host-tools；config 符号消失查 config-trim 名单；
驱动没 probe 先查 DT 节点与 config 是否被裁。
配置裁剪：
```sh
python3 tools/config-trim.py build/.config
$MAKE olddefconfig
```
为什么/铁律：新增驱动/config 符号必须同步加 tools/config-trim.py KEEP/FORCE，
历史多次被裁（COMMON_CLK_PWM、RESET_MESON、FRDDR/TODDR、cyw、
MTD_OF_PARTS、功放、NFS）。预期：KEEP 符号一个不少。
DTB 单独构建（打包脚本自动做，手动验证时）：
```sh
cp dts/meson-axg-s420.dts src/linux-7.3.8/arch/arm64/boot/dts/amlogic/
$MAKE -j4 amlogic/meson-axg-s420.dtb
```
预期：build/arch/arm64/boot/dts/amlogic/meson-axg-s420.dtb 生成。
要点：amlogic-dt-id="banban_m_a113"、仅 recovery 可写、wifi32k 30518ns、
MMC core-clock-phase=270（180 会 brcmfmac 全 F/-52）。

## 4. 打包镜像
前提：内核可编译，initramfs overlay 改完先 sh -n 全检。
为什么：package-m1.sh 保证 Image 重编、模块剪枝、LZMA 格式、往返校验，
手动拼曾打出旧内核。
命令：
```sh
cd ~/workspace/xiaoya-kernel
./package-m1.sh
```
预期：out/boot-mainline.img 约 11.3MB，末尾打印 sha256 与大小；
镜像 ≤16MiB（recovery 槽），超过 boot 10MiB 是已知（正式化前瘦身）。
失败：超 16MiB 不能刷 recovery，先瘦身；initramfs 缺 netconfig/protocols
会导致 NFS mount Unknown protocol，脚本应已带入，核对 overlay。
给用户读的副本放 /tmp/boot-mainline.img 并 chmod 644。

## 5. 刷 recovery（self-flash）
前提：音箱跑主线且 SSH 可达，或用 auto-cycle 全自动（§6）。
为什么：self-flash 硬编码 mtd3 并回读校验，防刷错分区/坏镜像重启。
命令（音箱主线内）：
```sh
self-flash <image> [expected-sha256] [--reboot]
```
预期：校验 /proc/mtd recovery 16MiB、大小、Android magic、sha256；
flash_erase→nandwrite -p→nanddump 回读一致后才允许 --reboot。
失败：任一校验不过非零退出且绝不重启，停在当前系统排查，
不要绕过手动 flash_erase/nandwrite。刷坏 recovery 原厂不受影响，
断电回原厂后重刷 known-good（out/known-good-*.img）。

## 6. auto-cycle 自主闭环
前提：音箱跑主线 SSH 可达、tmux session 0 minicom 接串口、镜像 ≤16MiB。
为什么：把传镜像/刷机/串口启动/验证串成一步，每步超时失败停点明确。
命令（台式机）：
```sh
cd ~/workspace/xiaoya-kernel
tools/auto-cycle.sh [image]
```
预期：预检→传镜像（NFS 优先 ssh 兜底，音箱侧校验 sha）→self-flash 回读→
SSH reboot→tmux 连发 Ctrl-C 等 U-Boot→imgread/bootm→等 SSH→验证清单，
成功输出 AUTO-CYCLE OK。Ctrl-C 刷屏到 shell 无害。
失败停点：预检查镜像/tmux/SSH；self-flash 失败不重启；
等 U-Boot 超时查串口；等 SSH 超时看串口日志（SERIAL-UBOOT.md §5）。

## 7. NFS rootfs
前提：台式机 nfs-server/rpcbind 已启用（用户 sudo 一次性配置）。
为什么：开发期 rootfs 放台式机，改文件即生效不用刷 NAND；
正式进 NAND 是未拍板方案（NAND-ROOTFS-PLAN.md）。
服务端配置（记录备查）：
```text
/etc/exports: /home/muse/xiaoya-rootfs 10.0.0.0/24(rw,sync,no_subtree_check,no_root_squash)
mountd 固定端口 20048（RPCMOUNTDOPTS="-p 20048"，busybox 只走 NFSv3）
ufw 放行局域网 2049/tcp、111/tcp、111/udp、20048/tcp、20048/udp
```
构建 rootfs（台式机）：
```sh
cd ~/workspace/xiaoya-kernel/rootfs
./build-rootfs.sh
```
预期：~/xiaoya-rootfs 生成，busybox 400 applet、dropbear 仅公钥、
Wi-Fi/音频/LED 助手、原厂声音；凭据构建注入不打印。
音箱侧：initramfs etc/nfs.conf 预置 NFS_SERVER=10.0.0.208、
NFS_EXPORT=/home/muse/xiaoya-rootfs、NFS_ROOTFS=1；init 有界挂载、
校验 sbin/init 后 switch_root，失败回落串口 shell不 panic。
失败：台式机 IP 变则 NFS root 断——做 DHCP 保留（OPS.md）；
Unknown protocol 查 netconfig；DHCP 续租守护永不 flush 地址保 NFS。

## 8. xiaoya-frontend 与 AEC 构建
前提：SpeexDSP 静态库、sherpa bundle 在 /tmp/wake-eval（缺失按脚本注释重下）。
为什么：daemon 独占采集 hw:0,3，ai 永不抢 ALSA；AEC 参考 loopback 48k。
命令：
```sh
cd ~/workspace/xiaoya-kernel/rootfs/aec && ./build-aec.sh
cd ../xiaoya-frontend && ./build-xiaoya-frontend.sh
```
预期：libspeexdsp.a 约 66KB 静态链入；bundle 到 overlay 与 live rootfs
/usr/local/lib/wake/。服务 xiaoya-frontend-service start|stop|status|log，
空闲 CPU 约 0.6% 单核，xruns=0。
失败：播放 EINVAL 查 loopback 是否 48k；arecord Invalid argument 查
audio-route mux 与 S32_LE；AEC ERLE 标定按 AEC-CALIBRATION.md 白天做，
夜间不做声学测试。microWakeWord 训练/集成见 MWW-INTEGRATION.md。

## 9. xiaoya-ai 构建部署
前提：Go 在 ~/workspace/tools/go/bin，源码 ~/workspace/xiaoya。
为什么：静态 arm64 二进制不依赖 rootfs glibc 2.23。
命令：
```sh
export PATH=$HOME/workspace/tools/go/bin:$PATH
cd ~/workspace/xiaoya
go vet ./... && go test ./...
CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -trimpath -ldflags="-s -w" -o dist/xiaoya-ai-arm64 ./cmd/xiaoya-ai
```
预期：vet/test 全过，二进制约 7.6MB。部署放 NFS rootfs
~/xiaoya-rootfs/usr/local/bin/xiaoya-ai，ai-service 拉起，
网页 http://10.0.0.111:8080 HTTP 200。
配置见 CONFIG-REFERENCE.md；唤醒前音频全丢、滴声后才送 Gemini；
连上本地播原厂 awake 应答（开关关则滴声），失败播原厂失败语音。
失败：网页保存后 frontend 变 turen 查 handleConfig 保留字段；
Gemini 回「我在」查 preroll 丢弃；音量异常先核 Master 实际值。

## 10. 全链路验证清单
前提：音量 170、耳机贴麦、台式机麦克风对照。逐项记录到 PROGRESS。
1. 唤醒：说「小雅小雅」→蓝闪→滴声/本地应答→问天气→直接答，无「我在」。
2. 只唤醒不提问：无模型回复，日志 discarded preroll frames。
3. 音乐：起播/暂停/位置/唤醒打断，队列代号握手。
4. 音量：120 几乎听不到、170 正常、220 大声，滑杆后端下发 120–220。
5. 服务：kill wake/ai 后 supervisor respawn；SSH/Wi-Fi/NFS 续租不断。
6. 回落：断电重启回原厂；再串口三条命令回主线。
失败任一项：停，记日志与现象，按 RECOVERY.md 排查，不带病推进。

## 11. 文档索引
BUILD.md 总手册；SERIAL-UBOOT.md 串口；RECOVERY.md 恢复；
CONFIG-REFERENCE.md 配置；KERNEL-7.4-MIGRATION.md 迁移；
AEC-CALIBRATION.md 标定模板；MWW-INTEGRATION.md 唤醒集成；
NAND-ROOTFS-PLAN.md 正式化方案（未拍板）；OPS.md DHCP/插座；
TASKS.md 清单与进度。
