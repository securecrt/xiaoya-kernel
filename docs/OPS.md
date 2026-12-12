# 运维操作：DHCP 保留与网络插座远程断电

状态：待用户白天操作（路由器设置、寻找网络插座）。本文只记录参数与步骤。

## DHCP 保留
目的：NFS rootfs 依赖台式机 IP，SSH/网页依赖音箱 IP，DHCP 变化会断链。

| 设备 | MAC | 保留 IP | 依赖 |
|---|---|---|---|
| 台式机 cachyos | 74:13:ea:c0:cb:aa | 10.0.0.208 | NFS 导出、initramfs etc/nfs.conf |
| 小雅音箱 | 8c:f7:10:1c:35:92 | 10.0.0.111 | SSH、网页后台 8080、auto-cycle |

步骤：路由器管理页 DHCP 静态租约逐条添加 MAC→IP，保存后设备重连确认；
音箱侧确认 `ip addr` 为 10.0.0.111、台式机 10.0.0.208，
再跑一次 auto-cycle 或至少 SSH+NFS 挂载验证。
注意原厂系统 IP 曾为 10.0.0.110，与主线同一 MAC，保留后两系统同 IP，
SSH host key 冲突时 ssh-keygen -R 后重连。

## 网络插座远程断电
目的：panic/卡死时远程断电上电，配合串口 Ctrl-C 停 U-Boot 实现无人值守恢复。
选型要点：支持局域网/API 控制（不依赖云优先）、断电记忆/上电自启、
功率余量、与 Home Assistant 或脚本可集成。
接入步骤（买到后）：
1. 插座接音箱电源，记录其 IP/API 与控制命令，写进本文。
2. 脚本封装 power-cycle：断电→等 5s→上电→串口连发 Ctrl-C→
   imgread dtb/kernel recovery + bootm→等 SSH（复用 auto-cycle 逻辑）。
3. 验证：主线运行中远程断电，上电后能自动恢复主线或回原厂二选一明确。
4. 护栏：刷机/self-flash 期间禁止断电；power-cycle 脚本加互斥锁。
