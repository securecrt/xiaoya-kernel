# 故障恢复手册

护栏总纲：只刷 recovery mtd3、不改 bootcmd（等用户拍板）、
绝不碰 mtd0 bootloader / mtd1 tpl / boot_flushdata / data 格式化。
分区：mtd0 bootloader 2MiB、mtd1 tpl 8MiB、mtd2 misc 2MiB、
mtd3 recovery 16MiB、mtd4 boot 10MiB、mtd5 system 212MiB。
构建/刷机命令见 BUILD.md §3–§4。

## 回原厂（最常用）
主线起不来或想回原厂：断电重启即可。bootcmd 未改，正常启动走原厂 boot；
recovery 试验槽只在串口手动 imgread/bootm 时才用。
原厂 SSH：`ssh root@10.0.0.110`（无 SFTP，传文件 ssh 重定向）。

## U-Boot 手动启动主线
串口 USB-TTL 115200 关流控，台式机 /dev/ttyUSB0，tmux session 0 minicom。
重启时连发 Ctrl-C 停在提示符 `axg_s420_v1#`（bootdelay=1），然后：

```text
imgread dtb recovery 0x1000000
imgread kernel recovery 0x1080000
bootm 0x1080000
```

必须先装 DTB，否则原厂 DTB 导致 clkc defer、ttyAML0 不注册。
原厂系统启动后串口输 root 回车登录。

## 刷坏 recovery
症状：imgread/bootm 失败或主线 panic。原厂系统不受影响，断电回原厂。
恢复：在原厂或主线系统内重刷 known-good 镜像到 mtd3 并回读校验：
- 已知好镜像：台式机 out/known-good-3c79ba89.img 等（以 out/ 实际为准）
- 原厂 recovery 备份：音箱 /data/recovery-stock-trim.img
  （截尾版 8,165,376B；整分区转储 sha256 见 PROGRESS-2026-12-10.md）
- self-flash 硬编码 mtd3、校验分区/大小/magic/sha256、回读比对，
  失败非零退出且绝不重启；不要绕过它手动 flash_erase/nandwrite。

## Kernel panic
- 目标护栏 panic=10 自动重启（待真机验证，见 TASKS.md），重启后回原厂。
- 未生效时：串口看 panic 日志，断电重启回原厂，保留日志定位；
  init 已 set +e 助手失败隔离，PID 1 退出多为 init 脚本语法错误
  （历史事故：for 列表逐行换行），改 overlay 脚本先 sh -n。
- 已知坏镜像 64284b1a…（init 语法 panic）不要再启动。

## 主线起不来排查顺序
1. 串口有无 U-Boot 提示符：无则查串口线/115200/关流控/tmux minicom。
2. bootm 后无 ttyAML0：多半没先 imgread dtb。
3. 进 shell 无 Wi-Fi：查 wifi-auto 日志 /tmp/wifi-auto.log、
   /var/run/wpa_supplicant 目录、brcmfmac 固件与 core-clock-phase=270。
4. Wi-Fi 通无 SSH：dropbear host key 冲突则台式机 ssh-keygen -R 10.0.0.111；
   PATH 不全先 export PATH=/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin。
5. NFS root 挂不上：台式机 IP 是否仍 10.0.0.208、nfs-server/rpcbind、
   mountd 20048、ufw 2049/111/20048、initramfs netconfig/protocols；
   失败应回落串口 shell，不应 panic。
6. 无声/爆响：先核音量语义——修复后 Master 0=静音、120 几乎听不到、
   170 正常、220 上限；旧内核语义相反（0=满增益）禁止出声。
   amixer init 值应 228/231/231，对不上停、不出声、回 known-good。
7. 唤醒不灵：xiaoya-frontend-service log 看 WAKE/SEGMENT/STATS、xruns、
   采集设备是否被 arecord 等占用（daemon 独占 hw:0,3）。

## 服务恢复
- xiaoya-frontend/ai-service 有 supervisor respawn；快速崩溃回落 mic-vad。
- 音箱 IP 10.0.0.111、网页后台 http://10.0.0.111:8080；
  config 被网页保存改回 turen 时按 CONFIG-REFERENCE.md 恢复部署字段。
- 台式机/音箱 DHCP 保留未做前，IP 变先查路由器租约表（MAC 见 OPS.md）。

## 数据安全
- Gemini key 只在 /etc/xiaoya/config.json，Wi-Fi 凭据 wifi-creds.conf（600）；
  恢复操作不打印、不提交。原厂 data 分区只读 attach，不写。
