# 串口与 U-Boot 操作手册

小雅开发入口：串口是试验槽保险的根。bootcmd 未改（等用户拍板），
主线系统靠串口手动启动；起不来断电重启即回原厂。
构建/刷机见 BUILD.md §3–§4，故障恢复见 RECOVERY.md。

## 1. USB-TTL 接线
- 线材：USB-TTL 串口线，台式机侧设备 `/dev/ttyUSB0`（CH340，权限 666）。
- 参数：115200 波特率，8N1，**关流控**（硬件/软件流控都关，否则输入无反应）。
- 接线：TX↔RX 交叉、GND 共地；电平与板上 UART 一致，不要接 VCC 给板子供电。
- 判读：上电后串口应滚动 U-Boot/内核日志；完全无输出先查接线交叉、
  波特率、流控，再查线是否被其他程序占用。


### 串口权限永久规则（udev，一次安装）
CH340 重新枚举后权限会变回 660 root:uucp，muse 账户打不开。
装 udev 规则后插上自动 666 并生成稳定链接 /dev/xiaoya-serial，
不用再手动 chmod。规则文件：tools/99-xiaoya-serial.rules
（匹配 1a86:7523）。安装（台式机，需 sudo 一次）：



## 2. minicom / tmux 操作
台式机 tmux session 0（用户 muse 账户）里常驻 minicom 接串口，
助手可 capture 看日志、send-keys 输入；用户也可 attach 亲自操作。

```sh
tmux attach -t 0        # 进入串口会话（Ctrl-B d 退出不杀 minicom）
tmux capture-pane -t 0 -p | tail -50   # 只看最近日志不进入
```

minicom 内：串口参数 115200 8N1 关流控；日志滚动时不要乱敲键盘，
内核启动后输入会进 shell。原厂系统启动完成后串口输 `root` 回车登录。

## 3. 进 U-Boot（bootdelay=1）
U-Boot 提示符 `axg_s420_v1#`，bootdelay=1 秒，窗口很短：
重启/上电瞬间**连发 Ctrl-C** 才能停住，停住后提示符出现再输命令。
auto-cycle 自动化就是每 0.3 秒发 Ctrl-C 等提示符（会刷屏到 shell，无害）。

## 4. 手动启动主线（三条命令，顺序不可换）
必须先装 DTB，否则 U-Boot 用原厂 DTB 会 clkc defer、ttyAML0 不注册：

```text
imgread dtb recovery 0x1000000
imgread kernel recovery 0x1080000
bootm 0x1080000
```

- `imgread dtb recovery 0x1000000`：从 recovery 分区（mtd3 试验槽）
  读镜像 second 段 DTB 到内存 0x1000000。
- `imgread kernel recovery 0x1080000`：读 kernel 段到 0x1080000。
- `bootm 0x1080000`：启动。DTS 根节点 amlogic-dt-id="banban_m_a113"
  对齐原厂，U-Boot 才会装我们的 DTB。

## 5. 串口日志判读
正常顺序：U-Boot → bootm → 内核 earlycon（ttyAML0）→
Machine model: Rokid Mini (axg_s420_v1) → init → Wi-Fi 自连 →
SSH 上线（10.0.0.111）→ NFS switch_root → wake/ai 服务。
常见异常：
| 现象 | 判读 |
|---|---|
| bootm 后无输出 | 没先 imgread dtb，或镜像坏；断电回原厂重刷 known-good |
| clkc defer / ttyAML0 不注册 | 用了原厂 DTB，同上 |
| panic: init 退出 | init 脚本语法错误，改 overlay 先 sh -n；断电回原厂 |
| 进 shell 无 Wi-Fi | 查 /tmp/wifi-auto.log、wpa 目录、MMC 相位 270 |
| NFS 挂不上回落 shell | 台式机 IP/NFS 服务/mountd 20048，见 BUILD.md §5 |
| dwc2 probe -16、kernel misaligned、KASLR seed | 已知瑕疵，无害，见 TASKS.md |
| 坏块打印 17 保留区+1207 | 预期，保留区 short 格式，1207 由 UBI 跳过 |

## 6. 起不来断电回原厂
试验槽保险：bootcmd 未改，正常启动永远走原厂 boot。
主线任何阶段卡死/panic，断电重启即回原厂系统，
原厂 SSH `ssh root@10.0.0.110`。recovery 刷坏也不影响原厂，
在原厂/主线内 self-flash 重刷 known-good 并回读校验（RECOVERY.md）。

## 7. auto-cycle 自动化原理与失败停点
台式机执行，闭环：预检 → 传镜像 → self-flash 回读 → SSH reboot →
tmux 连发 Ctrl-C 等 U-Boot → imgread/bootm → 等 SSH → 验证清单。

```sh
cd ~/workspace/xiaoya-kernel
tools/auto-cycle.sh [image]     # 默认 /tmp/boot-mainline.img
```

前提：音箱当前跑主线且 SSH 可达、tmux session 0 minicom 接串口、
镜像 ≤16MiB。每步有超时，**失败停在当前状态**并打印 tmux pane 尾部，
不自动重试刷机；成功输出 `AUTO-CYCLE OK`。
失败停点判读：预检失败查镜像/tmux/SSH；self-flash 失败不重启
（回读校验不过绝不 reboot）；等 U-Boot 超时查串口接线与 Ctrl-C 时机；
等 SSH 超时看串口日志按 §5 判读。网络插座远程断电接入后
可无人值守 power-cycle，见 OPS.md。

## 串口权限永久规则（udev，一次安装）
CH340 重新枚举后权限会变回 660 root:uucp，muse 账户打不开。
装 udev 规则后插上自动 666 并生成稳定链接 /dev/xiaoya-serial，
不用再手动 chmod。规则文件：tools/99-xiaoya-serial.rules（匹配 1a86:7523）。
安装（台式机，需 sudo 一次）：

```sh
sudo cp ~/workspace/xiaoya-kernel/tools/99-xiaoya-serial.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=tty
ls -l /dev/ttyUSB0 /dev/xiaoya-serial
```
