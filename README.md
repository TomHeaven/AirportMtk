# AirportMtk7922

MediaTek MT7922 / 同族 Connac2 网卡的原生 macOS Wi‑Fi 驱动（kext），面向 macOS 14.4+ Sonoma 黑苹果（OpenCore 注入），可与 Intel 网卡的 `AirportItlwm` 共存。

基于 [OpenIntelWireless/itlwm](https://github.com/OpenIntelWireless/itlwm) v2.3.0 的 Sonoma 桥接层与 OpenBSD `net80211` 移植层，硬件后端 `hal_mwx` 移植自 OpenBSD `mwx(4)` 并做了大量真机调试/性能优化。

## 支持的网卡

| 芯片 | PCI ID（IOPCIMatch） | 状态 |
|---|---|---|
| **MediaTek MT7922** | `14c3:0616`、`14c3:7922` | ✅ 真机验证（Sonoma 14.8.5 + macOS 15.7.5，x86_64；AWDL/AirDrop 在 macOS 15 验证），2x2 802.11ac VHT80（160MHz 已实现，待 160MHz AP 验收） |
| MediaTek MT7961 / MT7921 | `14c3:7961`、`14c3:0608` | ⚙️ 代码/固件就绪（MT7921+MT7920 固件已内嵌、芯片门控已实现），待真机验证 |
| MediaTek MT7920 | `14c3:7920` | ⚙️ 代码/固件就绪（MT7920 固件已内嵌），待真机验证 |
| MediaTek MT7902 | `14c3:7902` | ⚙️ 代码/固件就绪（MT7902 固件 + 专用 DMA 布局 `MwxDmaLayout.h`），待真机验证 |

- 驱动内嵌 8 个 Connac2 固件 blob（MT7922 / MT7921 / MT7920 / MT7902 各 patch+RAM，构建时生成并做 SHA256 校验，二进制不入库）。
- 与 Intel `AirportItlwm`（`8086:*`）互不冲突，可同时加载。
- 其余说明：MT7921/MT7920/MT7902 目前仅完成静态实现与 MT7922 回归，真机验收需对应实体网卡。

## 主要功能

- 扫描 / 关联 / WPA2‑PSK 四次握手 / DHCP / 802.11d Country IE / 关联态后台扫描与 locationd 定位
- 2.4GHz HT20 与 5GHz HT20/HT40/**VHT80 2SS MCS9**（866.7 Mbps）；WMM/QoS、TX/RX A‑MPDU Block Ack
- **硬件 CCMP offload 默认启用**（`hwdec == prot_rx`，软件 AES 旁路；运行时向驱动发送 `MTHW0` 标记可回退软件 CCMP；`MTHW2`/`MTHW3` 为调试变体）
- 电源 off/on 重连、系统睡眠/唤醒恢复（人工验证）、漫游/固定 BSSID（`MTBP` 标记）、CoreWLAN 扫描
- 吞吐与同网 Intel 网卡持平（2026‑12‑25 多次交替基准：en3 中位 46–49 MB/s，ratio 0.93–1.03；单次峰值 ~51 MB/s）
- macOS 15.2+/26（WCL / AirPort 私有接口）桥接与头文件已具备，三目标（sonoma/sequoia/tahoe）均可构建
- **AirDrop / AWDL**（macOS 15.7.5 真机验证）：iPhone 13（iOS 18.7.2）双向传输、未打开 Finder AirDrop 也可发现本机；真实事件唤醒 AWDL、空闲自动回归 idle
- **快速重连**：冷 boot 首连 `join.channelSpec` 单信道 fast-scan（0.176s）、rejoin fast-scan 0.27s、missing-M1 早发重试、power wake 全量 `hwReinitFull`；真机 boot→PORT1 低至 ~10s（视 AP stale 1–2 轮 10–32s）

## 仓库结构

```
kext/       kext 源码：AirportMtk7922 桥接层 + itl80211/openbsd net80211 + hal_mwx（HAL）
fw/         固件下载脚本（kernel.org 主源 + 镜像回退）与 SHA256SUMS（二进制不入库）
tools/      构建/检查/部署/测试/基准/诊断脚本（build.sh、check_kext.py、perf_probe.sh、wifi_bench.py…）
docs/       路线图、验收、性能与诊断文档、兼容性计划、TODO、延迟修复说明
bluetooth/  独立的 MediaTek USB 蓝牙固件加载驱动（SimpleMtkBtFw，与 Wi‑Fi 驱动分开构建）
dashboard.html  自动开发任务面板（可选）
```

## 构建

依赖：Xcode 15（macOS 14 SDK）、`python3`、`kext/MacKernelSDK`（已随仓库提供，Apple Public Source License）。

```sh
sh tools/build.sh            # 下载/校验固件 → 生成内嵌固件 → xcodebuild → 静态检查（Sonoma，默认）
sh tools/build.sh clean      # 干净重建
sh tools/build.sh sequoia    # Sequoia 目标（AIRPORT_WCL）；tahoe 同理
sh tools/run_host_tests.sh   # host 单测（ASan+UBSan）
python3 -I tools/verify_fw_embed.py  # 校验内嵌固件解压后 SHA256 与 fw/SHA256SUMS 一致
```

产物：`kext/build/Release/AirportMtk7922.kext`。

## 安装与验证（OpenCore）

> 修改 EFI 前请先备份可启动的 EFI（例如拷贝到 U 盘）。

1. 将 `kext/build/Release/AirportMtk7922.kext` 复制到 `EFI/OC/Kexts/`。
2. 在 `EFI/OC/config.plist` 的 `Kernel → Add` 中加入：

```xml
<dict>
    <key>Arch</key><string>x86_64</string>
    <key>BundlePath</key><string>AirportMtk7922.kext</string>
    <key>Comment</key><string>MediaTek MT7922 Wi-Fi</string>
    <key>Enabled</key><true/>
    <key>ExecutablePath</key><string>Contents/MacOS/AirportMtk7922</string>
    <key>MaxKernel</key><string></string>
    <key>MinKernel</key><string>23.0.0</string>
    <key>PlistPath</key><string>Contents/Info.plist</string>
</dict>
```

3. 重启后运行 `sh tools/p1_autocheck.sh`，期望 `SUMMARY: PASS`：
   - `com.tomheaven.AirportMtk7922` 已加载，出现 MediaTek Wi‑Fi 接口（常见 `en3`）
   - `ioreg -r -c AirportMtk7922` 可见 `MtkHwProbe=ok`、`MtkHwType=MT7922`、`MtkFw=ok`、`MtkBss`、`MtkWpa pair=1 group=1 port=1`、`MtkHwCrypto=default state=on` 等
   - Wi‑Fi 面板/系统设置中连接 WPA2 网络并获得 IP

## 常用工具

```sh
sh tools/p1_autocheck.sh              # 启动后自动检查（汇总到 .tmp/p1-auto/latest.txt）
sh tools/perf_probe.sh --ping         # 只读诊断快照（Mtk* 属性 + 网关 ping），--curl 附带下载测试
python3 -I tools/wifi_bench.py --url <URL> --label <说明>  # en2(Intel) vs en3(MTK) 单流短时基准
sh tools/deploy_usb.sh                # 把当前构建部署到 U 盘（EFI/OC/Kexts）
sh tools/auto_reboot.sh               # 受控重启（配额保护）
sh tools/auto_loop.sh                 # 可选：自动闭环开发循环（需要 .tmp/auto-loop/enabled；touch stop 停止）
```

诊断属性：`ioreg -r -c AirportMtk7922`（如 `MtkWpa`、`MtkKeyPair/MtkKeyGroup`、`MtkBssWtbl`、`MtkStaUpd`、`MtkTiming`、`MtkRxTid`、`MtkTcpDiag`、`MtkTx/MtkTxs`、`MtkRoam`、`MtkBgScan`、`MtkHwCrypto` 等）。

## 文档与许可

- [docs/ROADMAP.md](docs/ROADMAP.md) — 目标与阶段路线图
- [docs/ACCEPTANCE.md](docs/ACCEPTANCE.md) — 验收总结与实测结果
- [docs/PERFORMANCE.md](docs/PERFORMANCE.md) — 性能优化记录、§5.14 硬件 CCMP 打通、诊断方法
- [docs/LATENCY-FIX.md](docs/LATENCY-FIX.md) — 3ms 延迟根因与修复
- [docs/P9-SUMMARY.md](docs/P9-SUMMARY.md) — P9（AirDrop / AWDL / 重连稳定性）阶段总结
- [docs/P9-COMPATIBILITY-PLAN.md](docs/P9-COMPATIBILITY-PLAN.md) — 同族芯片 / macOS 15·26 / 蓝牙兼容方案
- [docs/TODO.md](docs/TODO.md) — 待办与阻塞项
- [docs/P6-ASSESSMENT.md](docs/P6-ASSESSMENT.md)、[docs/P7-SPEED-OPTIMIZATION.md](docs/P7-SPEED-OPTIMIZATION.md)

许可：主工程 GPL‑2.0‑or‑later；`bluetooth/SimpleMtkBtFw` 为 GPL‑3.0。详见 [NOTICE.md](NOTICE.md)。
