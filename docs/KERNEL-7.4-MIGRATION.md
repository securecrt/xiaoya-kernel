# 内核 7.4 迁移计划

状态：计划，未实施。基线主线 7.3.8；7.4 发布后按本文迁移。
原则：未确定能启动的内核不得刷 boot 分区；全程只刷 recovery mtd3 试验槽，
不改 bootcmd，断电回原厂。构建命令见 BUILD.md §2–§4。

## Patch 清单（patches/，基线 linux-7.3.8）

| 顺序 | Patch | 内容 | 迁移风险 |
|---|---|---|---|
| 0001 | board-dts | axg_s420_v1 DTS（A113X）、amlogic-dt-id=banban_m_a113、分区表（仅 recovery 可写）、wifi32k 30518ns、音频路由 | 上游 DTS 目录/绑定变化；逐节点核对 compatible |
| 0002 | ad82584f-amp | AD82584F codec 驱动、原厂三张寄存器表、Master/Ch1/Ch2 invert=1、TLV -103dB/0.5dB | ASoC API 变化；invert 语义不可丢（0=静音、120≈-55.5dB、220≈-5.5dB） |
| 0003 | meson-nand-stock-format | BCH8/step512/strength8/bytes14、scrambler 关、坏块 marker=OOB[0]、info entry 4 个 | MTD/NAND core API 变化；格式必须与原厂逐项一致，错一项读全 FF |
| 0004 | meson-gx-mmc-core-phase | DT 属性 amlogic,core-clock-phase=<270> + binding | MMC host API 变化；180° 会 brcmfmac 全 F/-52 |

另有非 patch 资产，迁移时同步带走：
- `kernel/config-m1.config` + `tools/config-trim.py`（KEEP/FORCE 名单铁律，见 BUILD.md §2）
- `dts/meson-axg-s420.dts`（与 0001 同源，改一处同步另一处）
- initramfs/rootfs overlay、package-m1.sh、tools/auto-cycle.sh（与内核版本无关）

## Cherry-pick / 应用顺序

1. 解压 pristine linux-7.4.x 到 `src/linux-7.4.x/`，不要在 7.3.8 树上原地升级。
2. 按 0001→0002→0003→0004 顺序 `patch -p1`（或 git am），一个 patch 一次构建验证，
   不要四个一起上再排错。顺序理由：DTS 先行（其余驱动靠 DT 节点 probe），
   功放/NAND/MMC 互相独立可任意序，但固定顺序便于 bisect。
3. 每个 patch 应用后：`$MAKE -j32 Image modules` 过编译；
   config 先用旧 kernel/config-m1.config `olddefconfig`，再跑 tools/config-trim.py 核对
   KEEP 符号一个不少（COMMON_CLK_PWM、RESET_MESON、FRDDR/TODDR、cyw、
   MTD_OF_PARTS、功放、NFS 等历史被裁名单）。
4. 四个 patch 全过后 package-m1.sh 打包，镜像 ≤16MiB，
   self-flash 只刷 recovery，auto-cycle.sh 闭环验证。
5. 验证矩阵全过后，才把 build-env.sh/package-m1.sh 的源码路径切到 7.4，
   并重新生成 patches/（对 7.4 pristine 树 diff），旧 patches 归档标注基线。

## 验证矩阵（每项记录结果到 PROGRESS）

| 类别 | 检查 | 通过标准 |
|---|---|---|
| 启动 | 串口日志、Machine model、ttyAML0 | 进 shell，无 panic，ecc_failures=0 |
| DTB | imgread dtb 后启动 | 无 clkc defer，LED 灯环亮 |
| Wi-Fi | wlan0、MAC 8c:f7:10:1c:35:92、开机自连 10.0.0.111 | SSH 可达，扫到家中 AP |
| 蓝牙 | hci0 BCM43438A1 | patch 加载成功 |
| NAND | nanddump recovery 哈希、坏块表 | 与镜像 sha256 一致；坏块 17 保留区+1207 |
| 功放 | amixer Master/Ch1/Ch2 init 值 | 228/231/231；120 几乎听不到、170 正常 |
| 麦克风 | hw:0,3 四麦、hw:0,4 loopback | RMS 非零，AEC ref 有信号 |
| 唤醒 | 耳机贴麦「小雅小雅」 | WAKE 检出，滴声后提问 Gemini 答 |
| 音乐 | sodam 播放/暂停/唤醒打断 | 正常，队列代号握手不变 |
| NFS | switch_root、DHCP 续租 | rootfs 挂载，续租不断 |
| 内存/CPU | free、top idle | used 约 66MB 量级，idle 近 100% |
| 回落 | 断电重启 | 回原厂系统（试验槽保险仍在） |

## 风险与回退
- 任一步失败：停在当前状态，recovery 刷回 known-good 镜像
  （out/known-good-*.img），7.3.8 树保留不动。
- 上游若已合并等价功能（如 MMC 相位、AD82584F），优先用上游实现，
  本地 patch 删除并在本文记录。
- KASLR seed、dwc2 probe -16 等已知瑕疵见 TASKS.md，迁移时顺手复查是否已修。
