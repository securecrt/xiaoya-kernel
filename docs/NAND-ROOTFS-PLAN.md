# 正式 rootfs 进 NAND 方案（未拍板，只写方案不实施）

状态：方案，未实施。用户明确拍板前：只刷 recovery、不改 bootcmd、
boot/system/data 不动、主线下除 recovery 外分区只读。
前置：AEC 标定、microWakeWord 常驻、真人远场唤醒率、DHCP 保留先完成。

## 现状
- 镜像约 11.3MB > boot 分区 10MiB，recovery 16MiB 可容。
- rootfs 在台式机 NFS（~/xiaoya-rootfs），音箱 / 即 NFS；
  台式机 IP 变或关机则音箱起不来完整系统。
- system mtd5 212MiB UBI：rootfs squashfs ro + data ubifs rw，
  全片 1 个真坏块 1207，UBI 自动跳过。

## 目标形态（待拍板选项）
A. boot 分区放瘦身内核+initramfs，system UBI 新卷放 rootfs（squashfs ro）
   + data 卷 rw（config/缓存），bootcmd 改为自动启动主线。
B. recovery 槽常驻主线 + bootcmd 指向 recovery，boot 分区保留原厂回退。
C. 维持 NFS rootfs 长期开发，NAND 只做最终交付。
推荐评估顺序 A>B>C，但等用户拍板，不预设。

## 瘦身清单（镜像 11.3MB → boot 10MiB 内）
- 内核 config-trim 复查：关未用驱动/文件系统，模块进 rootfs 不进 initramfs。
- initramfs 只留启动必需（Wi-Fi/SSH/NFS 或 UBI 挂载、self-flash），
  xiaoya-frontend/sherpa 模型/xiaoya-ai 放 rootfs 卷。
- busybox applet 按实际使用裁剪；固件只留 AP6212 一份。
- 每步记录体积，package-m1.sh 输出 sha256 与大小，超限报警不刷。

## 实施步骤（拍板后）
1. RAM/recovery 槽验证新镜像完整启动（验证矩阵见 KERNEL-7.4-MIGRATION.md）。
2. 备份原厂 boot/system/recovery 哈希与镜像，确认恢复路径（RECOVERY.md）。
3. 写 boot 分区（瘦身镜像）+ system UBI 新卷，全部回读校验；
   data 卷保留原厂数据或迁移 config（key 不打印）。
4. 改 bootcmd 前串口手动验证等价启动命令多次成功；
   bootcmd 保留原厂启动入口可切回（misc 标志/按键/串口中断）。
5. 断电冷启动、panic 自动重启、Wi-Fi 自连、唤醒→Gemini、音乐全验。
6. 观察期保留 recovery known-good 与原厂备份，不删。

## 风险
- boot 刷坏且 bootcmd 指向坏镜像：靠 U-Boot 串口中断手动启动 recovery/原厂；
  bootloader/tpl 永不碰是最后保险。
- UBI 卷布局与原厂不同：先只读 attach 核对 PEB/LEB/OOB 参数再写。
- NAND 寿命：rootfs ro + data 少写，日志进 tmpfs。
