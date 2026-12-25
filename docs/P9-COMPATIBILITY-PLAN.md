# P9 兼容性调研与方案：同族芯片 · macOS 15/26 · 板载蓝牙

> 日期：2026-12-24。本文为调研/方案文档，所有结论基于本仓库代码、Linux/OpenBSD 参考源与公开社区实现（laobamac/itlwm、SimpleMtkBtFw、hbyonly1/itlmt7922-wifi 等）；**尚未在 macOS 15/26、其它 MT792x 芯片或蓝牙硬件上实测**。

当前基线（已验证）：MT7922（PCI `14c3:0616`，`MtkChipId=0x7922`），macOS 14.8.5 x86_64，VHT80 2SS MCS9，TX/RX A-MPDU BA，系统睡眠/唤醒通过（D3cold 走 `hwReinitFull`），P7 ratio 中位 0.890，P8 完成；P6a 160MHz 代码就绪待 160MHz AP。

---

## 一、同族其它芯片兼容可能性

### 1.1 代际分组（按 Linux/OpenBSD 驱动归属判断）

| 组别 | 代表芯片（PCI Device ID，厂商 `14c3`，除注明外） | 与 MT7922 的共同点 | 结论 |
|---|---|---|---|
| **A. Connac2 / mt7921 (mt792x)** | MT7922/RZ616（`0616`/`7922`，当前）、MT7921（`7961`）、MT7921 变体（`0608`）、MT7920（`7920`）、MT7902（`7902`） | 同一 Linux 驱动 `mt7921/mt792x`；OpenBSD `mwx(4)` 已支持 MT7920/MT7921/MT7921K/MT7922；同一 BAR/寄存器映射、WFDMA 环基址、MCU Connac2 命令/事件格式、TXWI/TXP/RXD/TXFREE 描述符、固件 patch 头格式 | **高可能性（MT7921/7921K/7920 低工作量；MT7902 中工作量）** |
| **B. Connac3 / mt7925** | MT7925/RZ717（`7925`）、`0717`、MT7927（`7927`/`6639`/`0738`）、MT7928（`7928`/`7935`） | 不同 DMA 环布局/MCU TX 环基址（`MT7925_TX_MCU_RING_BASE=0xd43f0`）、HIF remap 窗口（`0x155024` vs `0xfe24c`）、WFSYS reset 地址（`0x7c000140`）、TXD/TXFREE/RXD 格式、MCU 事件头、HE/EHT/6GHz/MLO | **低（不可直接复用本 HAL）**；需独立 Connac3 HAL（P9b/独立阶段） |
| **C. USB/SDIO 同芯片变体** | MT7921AU 等 USB、SDIO 型号 | 仅芯片核心相同，总线/传输层完全不同（`mt7921u`/`mt7921s`） | **不兼容**（需 USB/SDIO 传输层） |
| **D. 更早 MT76x2/MT7612/MT7610/MT7630** | `mt76x2e`/`mt76x02` | 不同 MAC/固件/描述符架构 | **不兼容** |

### 1.2 本驱动需要改动的点（按组 A 展开）

1. **PCI 匹配与芯片识别**
   - `Info.plist` `IOPCIMatch` 当前只有 `0x061614c3 0x792214c3`；`MtkMwx::mtk_match()` 也只判断 `0616/7922`。
   - 需新增 `0x796114c3`、`0x060814c3`、`0x792014c3`、`0x790214c3` 等；`hwProbe()` 读 `MT_HW_CHIPID`（当前 `0x7922`）与 `MT_HW_BOUND`：
     - OpenBSD `mwx` 对 MT7921 读 `MT_HW_BOUND & 0x80` 时判定为 **MT7920**（其 PCI ID 常为 7921）；
     - 引入 `enum MwxHwType { MT7920, MT7921, MT7922, MT7902 }`，`fHwType` 决定后续行为，属性输出 `MtkHwType`。
2. **固件按芯片选择（核心改动）**
   - 当前 `fw/SHA256SUMS`、`fetch_firmware.sh`、`fw_gen.py`/`FwData.h`、`MTK_FW_ROM_PATCH_NAME`/`MTK_FW_RAM_CODE_NAME` 与 `getFWDescByName()` 全部硬编码 `WIFI_MT7922_patch_mcu_1_1_hdr.bin` / `WIFI_RAM_CODE_MT7922_1.bin`。
   - 需扩展为多固件集嵌入（由 `MwxHwType` 选择，或用 PCI ID/芯片 ID 在运行时选 blob）：
     - MT7922：`WIFI_MT7922_patch_mcu_1_1_hdr.bin` + `WIFI_RAM_CODE_MT7922_1.bin`（现有）
     - MT7921：`WIFI_MT7961_patch_mcu_1_2_hdr.bin` + `WIFI_RAM_CODE_MT7961_1.bin`
     - MT7920：`WIFI_MT7961_patch_mcu_1a_2_hdr.bin` + `WIFI_RAM_CODE_MT7961_1a.bin`
     - MT7902：对应 MT7902 patch/RAM（Linux `MT7902_FIRMWARE_WM`/`MT7902_ROM_PATCH`）
   - 参考对照：OpenBSD `if_mwx.c` 的 `MWX_HW_MT7920/MT7921/MT7922` 固件名分支与 Linux `mt7921_pci_device_table` 的 firmware 映射。
   - 体积/打包：每套 patch+RAM 解压前约 1–2 MB，嵌入 `FwBinary.cpp` 会增加二进制与编译时间；可用 zlib 压缩嵌入（当前 `uncompressFirmware` 已支持）并在 `fw/fetch_firmware.sh` 校验多份 SHA256。
3. **能力/带宽差异**
   - Linux `mt7921_init.c` 仅 `is_mt7922()` 时把 VHT Capabilities 增加 `SUPP_CHAN_WIDTH_160MHZ | SHORT_GI_160`；MT7921/MT7920/MT7902 为 Wi-Fi 6 2x2 80 MHz（不含 160MHz）。
   - 因此需把 P6a 的 160MHz 使能（`ic_vhtcaps` 位、`IEEE80211_CHAN_VHT160` 通道 flags、`MtkChanCap vht160`）**按 `fHwType == MT7922` 门控**；其它芯片保持 80MHz 上限。其余 2SS MCS0–9、VHT80、BA/AMPDU、WMM、默认硬件 CCMP（`MTHW0` 可回退软件 CCMP）路径一致。
4. **MT7902 特殊点（唯一需要改 DMA 布局的组 A 芯片）**
   - Linux `mt7921_dma_init()`：MT7902 的 `mcu_wm_txq = MT7902_TXQ_MCU_WM (15)`（非 16/17）、`mcu_rxdone_ring_size = 512`、**没有 MCU_WA ring**，RX ring0 更大且 event/TX-done 共用；
   - 本驱动（OpenBSD `mwx` 风格）使用 6 个固定环（TX data/FWDL/MCU、RX FWDL/DATA/MCU，基址 `0xd4300/0xd4400/0xd4410/0xd4500/0xd4520/0xd4540`）；OpenBSD `mwx` 不支持 MT7902，故需按 Linux 调整环用途/大小/索引，工作量和风险高于 MT7921/7920。
5. **MT7922 既有特性不受影响**：改完后用现有 MT7922 做全量回归（P5 睡眠唤醒、P7 基准、P8 国家/定位、160MHz 能力保持）。

### 1.3 组 B（MT7925/7927/7928/RZ717）说明

- OpenBSD `if_mwx.c` 有 `MWX_HW_MT7925` 分支（`mt7925` 固件名、`MT7925_*` 寄存器/中断/DMA/RXD 尺寸、HIF remap 窗口、WFSYS reset、TXD/TXFREE 布局等，几十处 `sc_hwtype == MWX_HW_MT7925` 判断），可作为第二 HAL 的参考蓝图。
- 另有两条现成路线：`hbyonly1/itlmt7922-wifi`（把 macOS 15 上的 MT7925 驱动适配到 MT7922，反向即 MT7922→MT7925 参考）与 `thanhnndev/ga403wm-hackintosh`（MT7925 macOS 驱动）。注意它们采用 Ethernet 后端 + 菜单 App，不是原生 IO80211 Wi-Fi。
- 若做 MT7925 家族，建议作为**独立阶段**（Connac3 HAL + HE/6GHz/EHT/MLO 特性子集），工作量约为 MT7921 适配的 5–10 倍，且受 macOS IO80211 WCL/6GHz 能力限制，不建议在本次改动中混入。

### 1.4 实施计划（芯片扩展）

| 阶段 | 内容 | 预计工作量 | 验收 |
|---|---|---|---|
| P9a-1 ✅ | `MwxHwType` 抽象 + PCI ID 扩展 + 芯片检测（含 `MT_HW_BOUND` bit7→7920）+ 属性 `MtkHwType`（2026-12-25 已实现：enum/`fHwType`/`hwType()`、`hwProbe` 检测、`mtk_match`+Info.plist+`check_kext.py` 增 7961/0608/7920/7902，三目标构建通过） | 0.5–1 天 | MT7922 回归无变化；新 ID 能被 match/读 chipid（MtkHwType 真机显示待部署验证） |
| P9a-2 ✅ | 多固件打包：`fw/` 增补 MT7921/MT7920（及 MT7902）固件 SHA256、`fetch_firmware.sh`、`gen_fw.py`/`FwData.h` 多 blob、`mwxLoadFirmware()` 按 `fHwType` 选名/选数据（2026-12-25 完成：用户明确授权第三方镜像并做完整性校验；6 个同族 blob 来自 pop-os/endlessm GitHub 镜像并与 Debian `firmware-mediatek_20261124-1_all.deb` 三方 SHA256 一致、trailer/区域结构校验通过；`fw/SHA256SUMS` 8 行、`fetch_firmware.sh` 逐文件校验+kernel.org 主源/镜像回退、`FwBinary.cpp` 8 blobs；bundle `47ec0cba…` 真机启动 `SUMMARY: PASS`、`MtkFwSel="WIFI_MT7922_patch_mcu_1_1_hdr.bin"`、`MtkFwVer/Build=20261202143312`、`MtkHwType=MT7922` 无回归；8-blob 下 Sonoma 999 / Sequoia 1050 / Tahoe 1050 三目标构建通过） | 1–2 天 | MT7922 正常加载；日志/属性显示所选固件名与版本 |
| P9a-3 ✅ | 能力门控：160MHz flags/VHT caps 仅 MT7922；其他 80MHz（2026-12-25 已实现并真机验证：`MtkHwType=MT7922`、`MtkChanCap vht160=16` 保持、`MtkHwTiming txdel=3`、ping 2.54ms 0% loss） | 0.5 天 | MT7922 `MtkChanCap vht160=16` 不变；7921/7920 为 0（需对应网卡验证） |
| P9a-4 | 真机验证（需对应网卡）：MT7921/MT7921K/MT7920 按 P0–P8 清单回归（扫描/关联/WPA2/DHCP/ping、VHT80 MCS9、BA、睡眠唤醒、P8、P7 基准） | 每卡 1–2 天 | 全部通过后纳入支持列表 |
| P9a-5（可选） | MT7902：按 Linux 调整 DMA 布局/环配置 + 固件；真机验证（2026-12-25 已实现：`MwxDmaLayout.h` 布局表 + host 单测，并接入 `MtkMwx.cpp` 的 DMA 初始化/恢复/RX 填充/MCU 轮询/中断掩码（TX MCU 环 15、RX ring0 512 共享、无 WA 环、MT7902 prefetch 表、清 WM2 IRQ 位）；三目标构建通过；bundle `feebe14b…` 真机重启回归通过（`SUMMARY: PASS`、`MtkDma=ok`、`MtkDmaRings=6`、`MtkRxFill=ok`、`MtkFwSel=MT7922`、`.54` VHT80 MCS9、`fixes=0`、CoreWLAN 扫描 `runs=2 ok=2`、ping 0% loss，默认 MT7922 路径无回归）；固件已随 P9a-2 嵌入；MT7902 真机验证仍待对应网卡） | 1–2 周 | 同上 |
| P9b（独立） | MT7925 家族 Connac3 HAL | 4–8 周 | 另立项目 |

---

## 二、macOS 15 (Sequoia) 与 macOS 26 (Tahoe) 支持可能性

### 2.1 关键事实（公开参考）

- **macOS 15 Sequoia（Darwin 24）**：Apple 改动了 `IO80211Family` 私有 ABI；OpenIntelWireless 上游 issue #1029/#1034 显示旧 `AirportItlwm` 在 Sequoia 加载失败：`IO80211Controller::postMessage(...)` 等符号不再导出，用户态通信接口被移除/仅对 Broadcom 硬编码。社区 fork `laobamac/itlwm` 通过 **macOS 15 专用头文件 + `AIRPORT_WCL` 新 WCL 接口层**实现原生 Wi-Fi（Sequoia 15.2+，已在 15.8 测试）。
- **macOS 26 Tahoe（版本号跳过 15→26；Darwin 25）**：`laobamac/itlwm` 提供 `AirportItlwm-Tahoe` 独立构建，支持 26.x x86_64 原生扫描/连接/切换/私有 Wi-Fi 地址；**Sequoia 与 Tahoe 使用各自独立的 ABI 头文件与构建产物**（`include/Airport/macOS15/`、`include/Airport/macOS26/`，编译目标 `__IO80211_TARGET=__MAC_15_2` 等）。Tahoe 上新接口/虚表更多（`_abi_*` 占位、`mloAddrArray`、新的 `setWCL_*` 方法、LQM 负载长度变化等）。
- **硬件/HAL 层兼容**：`hbyonly1/itlmt7922-wifi`（MT7922 适配，Ethernet 后端）在 **macOS 15.8.1 x86_64** 实测扫描/连接/DHCP/上下行可用，并允许在 macOS 26 尝试加载（未测）；说明 MT7922 Connac2 的 PCIe/DMA/固件/描述符在 macOS 15/26 内核下仍可工作。其 Info.plist 的 `OSBundleLibraries` 版本（IO80211Family 1.5.0 / IOSkywalkFamily 1.0 / kpi 16.7）与我们的基本一致。
- **构建工具链**：Sequoia 目标可用 Xcode 16（macOS 15 SDK）；Tahoe 目标需要 macOS 26 SDK（Xcode 26，通常要求更新的 macOS 构建机），并更新 `MacKernelSDK`（fork 固定 `3f750085...` 一类较新提交）。当前本机为 macOS 14.8.5 + Xcode 15.0.1/macOS 14 SDK，**无法直接构建 Tahoe target**。

### 2.2 对本驱动的影响面拆分

| 层 | 代码 | macOS 15/26 影响 | 判断 |
|---|---|---|---|
| HAL（PCIe/DMA/固件/MCU/扫描/关联/密钥/BA/电源） | `hal_mwx/MtkMwx.*` | 不直接调用 IO80211；仅依赖内核 KPI/PCI/DMA | **基本不变**（低风险，需在 15/26 上回归；注意 `_mbuf.cpp`/`sleep/wake` 与 KPI 编译兼容） |
| IO80211 桥接/控制/扫描/IOCTL | `AirportMtk7922V2.*`、`AirportMtk7922SkywalkInterface.*`、`AirportSTAIOCTL.cpp`、`AirportVirtualIOCTL.cpp` | **主要改动**：Sequoia 起旧 `apple80211` IOCTL/handler 路径不再被系统使用，需要新的 WCL（Wireless Communication Layer）接口与新的消息/负载结构；需要 `macOS15/` 或 `macOS26/` 头文件与不同 vtable 布局 | **中等工作量，必须重写/适配桥接层** |
| net80211 / OpenBSD 移植层 | `kext/itl80211/**` | 内核 ifnet/mbuf KPI 基本稳定；需用较新 SDK 编译修正 | 低–中风险 |
| 电源管理/睡眠唤醒 | `AirportMtk7922V2.cpp` PM、`MtkMwx::hwSuspend/hwResume/hwReinitFull` | HAL 层逻辑不变；IO80211 电源回调/ack 行为需在 15/26 复测 | 中风险（需实测） |
| 打包/加载 | `Info.plist`、OpenCore | Sequoia 与 Tahoe 需要**独立 kext 构建产物**，按内核版本隔离（OpenCore `MinKernel`/`MaxKernel`：Sequoia 24.2.0–24.99.99；Tahoe 25.x），避免 ABI 不匹配 | 低风险但需流程改造 |

参考 laobamac fork 的 `AIRPORT_WCL` 关键改动（我们可复用其思路/头文件）：
- 新 WCL 消息/结构：`Message` 枚举（ScanResult=201、AssocComplete=211、LinkStatus=216、ScanDone=237、DriverAvailable=55 等）、`SequoiaLqmUpdate`（0x150）、`LqmBeaconUpdate`（0x1dc）、`HardwareAddress`（12 字节 wire 格式）、`decodeScan(0x1550)` 等；需要把现有 `mwxScanTest`/`mwxAuthTest`/net80211 状态事件映射到 WCL。
- 新虚函数：`setWCL_SCAN_REQ/SCAN_ABORT/ASSOCIATE/JOIN_ABORT/LEAVE_NETWORK/...` 以及大量 `getWCL_*`/`setWCL_*`（多数可返回 `kIOReturnUnsupported` 桩，但**必须按对应 OS 头文件完整覆盖 vtable**，否则会破坏布局）。
- `postMessage` 调用方式变化（如 `IO80211Controller::postMessage(interface, msg, data, len, bool)` 新签名；旧接口符号在 Sequoia 不再导出）。
- Sequoia 15.0–15.1 与 15.2+ ABI 不同；fork 只支持 **15.2+**（Darwin 24.2+），我们同样建议只承诺 15.2+。

### 2.3 可能性评估

- **macOS 15.2–15.8（Sequoia）**：**可行，中等工作量**。参考实现（laobamac/itlwm）已把同源 itlwm Bridge 迁到原生 Wi-Fi，并覆盖扫描/连接/切换/私有 MAC/电源/区域等；我们的桥接层源自 itlwm Sonoma 版，结构与之一致，可复用其 `macOS15` 头文件与 WCL 适配模式；HAL 基本不动。
- **macOS 26.x（Tahoe）**：**可行但风险中高、工作量更大**。需要第二套 `macOS26` 头文件/WCL 差异（更多虚函数、ABI 占位）、Xcode 26/macOS 26 SDK 构建环境，且社区对 26 的真机验证有限（fork 有 Tahoe 版本但对个别机型存在 USB/端口问题；Apple 仍在更新 `bluetoothd`/WCL）。我们主要能力（VHT、WPA2、扫描/连接、locationd）在 Tahoe 的 fork 中均有对应支持；HE 在 fork 默认关闭、WPA3-only/MLO/AWDL 不支持（与我们的 P6 现状一致）。
- **macOS 15.0–15.1**：不建议支持（API 中间态，社区亦未支持）。

### 2.4 实施计划（macOS 15/26）

| 阶段 | 内容 | 关键产物 | 预计工作量 |
|---|---|---|---|
| P9c-0 | 依赖与构建骨架：引入 `laobamac/itlwm` 的 `macOS15/`、`macOS26/` 私有头（或按 Apple 头重建）、较新 `MacKernelSDK`；xcodeproj 增 `AirportMtk7922-Sequoia`、`AirportMtk7922-Tahoe` 两个 target；`tools/build.sh` 支持 `sonoma|sequoia|tahoe`；保持 Sonoma target 不变 | 三个可构建产物 | 1–2 天（+ 构建环境） |
| P9c-1 | 桥接层 WCL 适配：实现各 OS target 所需 `setWCL_*`/`getWCL_*`（未支持项返回 Unsupported 桩）；映射扫描/关联/中止/离开/链路质量/密钥/RSN/硬件地址/统计；事件→WCL 消息（ScanResult/ScanDone/AssocComplete/LinkStatus/Deauth/LQM/DriverAvailable/ResetInterface）；替换旧 IOCTL/handler/postMessage 路径；修正 vtable/结构体布局 | WCL 适配代码 + 编译通过 | 3–5 天 |
| P9c-2 | Sequoia 15.2+ 真机验证：kext load、en3 发布、Wi-Fi 菜单扫描/加入、WPA2/DHCP/ping、locationd、P8 国家/扫描收敛、P7 基准、睡眠唤醒（`hwReinitFull` 兜底）、160MHz（如 AP 支持） | 验收记录 + 修复 | 3–5 天（含测试环境准备） |
| P9c-3 | Tahoe 26.x 编译（Xcode/macOS 26 SDK）+ 真机矩阵（同上）；记录限制（HE/WPA3-only/MLO/AWDL 不支持） | Tahoe kext + 记录 | 3–5 天 |
| P9c-4 | 多版本发布/隔离：OpenCore 配置按 `MinKernel`/`MaxKernel` 分别注入 Sonoma/Sequoia/Tahoe 三个 kext（或统一后用内核版本门控），回归 Sonoma 14.8.5 不退化 | 发布说明 | 1 天 |

**测试前提**：本机仅 macOS 14.8.5 分区；需要独立 Sequoia 15.2+ 与 Tahoe 26.x 安装卷和可切换的 OpenCore（只能动 U 盘 EFI，不能动内置盘 EFI）以及 Xcode 16/26 构建环境。若暂不具备环境，可先完成 P9c-0/P9c-1 的编译验证，真机验证留待环境就绪。

---

## 三、本卡蓝牙（MT7922 BT）驱动开发可行性

### 3.1 现状（本机实测）

- 当前 macOS 蓝牙由 **Intel AX210 的 USB 蓝牙**（USB `8087:0032`，`Bluetooth USB Host Controller`）提供（`system_profiler SPBluetoothDataType`：`Chipset: THIRD_PARTY_DONGLE`，由 IntelBluetoothFirmware 一类方案加载）。
- **USB 设备树中没有 MediaTek 蓝牙设备**：`system_profiler SPUSBDataType`/`ioreg` 全部 USB 设备中无 `0e8d:xxxx`（MediaTek）或 MT7922 蓝牙；仅 `8087:0032`。
- 结论：**在这台机器上 MT7922 的蓝牙 USB 功能当前未枚举**——可能 M.2 插槽未接 USB 2.0 线/转接卡未连 BT USB、BIOS 关闭对应 USB 端口，或 macOS USB 端口映射未包含该端口。开发前必须先解决枚举（在 Windows/Linux 下看是否出现 `0e8d:0616` 等、检查转接卡 USB 线/BIOS XHCI/USB 端口映射/USBPorts.kext）。无枚举则无法在本机做蓝牙真机调试。

### 3.2 可行性与现成方案

**可行性：高**。MT7922 的蓝牙是独立 USB HCI 接口（USB ID 常见 `0e8d:0616` 等），不需要重写蓝牙协议栈：macOS 15+/26 的 `bluetoothd` 内置 MediaTek 支持与固件加载（"USB SRS" 路径，`Chipset: SRS_7922`），社区已有成熟开源实现：

1. **`laobamac/SimpleMtkBtFw`**（GPL-3.0）：MediaTek USB 蓝牙**固件加载器**（匹配 `IOUSBHostDevice`，embedded `BT_RAM_CODE_MT7922_1_1_hdr.bin` 等，加载完成后交给 macOS 蓝牙栈）；配套 `SimpleMtkBtPatcher`（Lilu 插件，通用 dongle 路径修复 `bluetoothd` 兼容问题）。支持 USB 列表覆盖 MT7921/MT7922/MT7922A 等（`0e8d:0616` 泛匹配 + 厂商 PID 列表，如 `13d3:3585/3610`、`0489:e0d8...`、`04ca:3804...` 等）。
2. **`flxxxxddd/SimpleMtkBtFw` 分支**（iolllllll 等）：在 Sequoia 15.8 / Tahoe 26.7 实测 MT7921K/MT7921/MT7925；两种路径：
   - **原生 `USB SRS` 路径（推荐 macOS 15/26）**：`Lilu` + `SimpleMtkBtFw` + `BlueToolFixup-MediaTek`（动态放行 `bluetoothd` 的 MediaTek 厂商/PID 白名单），把 `BT_RAM_CODE_MT7922_1_1_hdr.bin` 放入 `/etc/bluetool`，NVRAM 写入 `bluetoothInternalControllerInfo`（14 字节零/芯片 BD 地址）+ `bluetoothExternalDongleFailed=00`；冷启动生效（不注入 `SimpleMtkBtPatcher`）。
   - **通用 third-party dongle 路径**（旧系统/无法走 SRS 时）：`Lilu` + `SimpleMtkBtFw` + `SimpleMtkBtPatcher`。
3. **`Hi-Jiajun/MT7922-Bluetooth-macOS`**：MT7922（`0e8d:0616`）在 macOS 15.8.1 从识别到连接 AirPods 实测可用；关键经验：NVRAM `bluetoothInternalControllerInfo` 必须写该芯片 BD 地址（否则系统按 BCM_4350C2/CSR 流程 abort）；macOS 26 上该机 XHCI 端口 16（HS11）被系统主动隔离（需端口/ACPI 处理）。

### 3.3 方案（若决定做蓝牙支持）

| 阶段 | 内容 | 说明/工作量 |
|---|---|---|
| P9d-0 硬件排查（必须先做） | 确认 MT7922 BT USB 是否出现在 USB 树：BIOS XHCI/USB2.0、M.2 转接卡 USB 线、macOS USB 端口映射（Internal 255）；在 Windows/Linux 下验证 `lsusb`/设备管理器是否见 `0e8d:xxxx`。当前本机 USB 树无该设备 | 0.5–1 天，**阻塞项** |
| P9d-1 走现成方案验证（优先） | 若枚举成功：使用 `SimpleMtkBtFw.kext` + 对应 `BlueToolFixup-MediaTek`/`SimpleMtkBtPatcher` + `Lilu`；补 `/etc/bluetool/BT_RAM_CODE_MT7922_1_1_hdr.bin`；NVRAM `bluetoothInternalControllerInfo`/`bluetoothExternalDongleFailed`；USB 端口映射为 Internal | 1 天；在 15.2+/26 上成功率高；Sonoma 14 上走 generic/Patcher 路径需确认兼容性 |
| P9d-2 自行集成/维护（可选） | 若需纳入本项目：复用 `SimpleMtkBtFw`（GPL-3.0 注意许可兼容，本项目 GPL-2.0-or-later）的 HCI 下载/固件加载逻辑，封装为独立 kext 或文档化的 OpenCore 配置（注意与 Intel 蓝牙：本机 AX210 BT 已占 USB 蓝牙栈，需二选一或禁用 Intel BT 才可让 MT7922 BT 接手）；`SimpleMtkBtPatcher` 依赖 Lilu（本项目的 Wi-Fi kext 不依赖 Lilu，需作为额外可选依赖） | 2–5 天集成/测试 |
| P9d-3 真机验证 | HCI 枚举、开关蓝牙、扫描、配对、A2DP 音频、BLE、冷启动、睡眠唤醒（社区标注 sleep/wake 未充分验证） | 1–2 天 |
| 风险/限制 | 与 Intel AX210 蓝牙冲突（同一时间只有一个控制器可用）；需修改 NVRAM/额外 kext（非本项目 Wi-Fi kext 范围）；macOS 26 端口隔离/白名单变化；社区方案多为单机验证 | — |

> 说明：蓝牙功能不需要修改 Wi-Fi 驱动 `AirportMtk7922.kext` 本身；它属于独立的 USB 蓝牙固件加载/兼容层。当前自动闭环的硬性规则（不得改系统文件/配置）下，`/etc/bluetool`、NVRAM、额外 kext 注入需要用户手动操作或作为独立项目处理。

---

## 四、优先级建议

1. **立即可做（不依赖新硬件/新系统）**：
   - `P9a-1..P9a-3`（同族 MT7921/MT7920 代码就绪 + MT7922 全量回归）；160MHz 真机测试等路由器开启 160MHz。
   - 蓝牙：先做 P9d-0 硬件枚举排查（本机 USB 树目前没有 MT7922 BT）。
2. **需要新系统测试环境**：`P9c`（macOS 15.2+ 先做 Sequoia，再做 Tahoe）——复用 `laobamac/itlwm` 的 macOS15/26 头与 WCL 思路；工作量主要在桥接层。
3. **最低优先级/独立立项**：`P9a-5`（MT7902）、`P9b`（MT7925 家族 Connac3 HAL）。

---

## 五、参考资料

- Linux mt7921/mt792x 驱动与设备表：`mt7921_pci_device_table`、`mt7921_init.c`（160MHz 仅 7922）、`mt7921_dma_init`（MT7902 特殊布局）、`mt76_connac_mcu.c`
- OpenBSD `mwx(4)`：`if_mwx.c`（MT7920/MT7921/MT7921K/MT7922 检测与固件名分支；MT7925 分支）
- 社区 fork `laobamac/itlwm`：`AirportItlwm/WCL/*`、`include/Airport/macOS15/*`、`include/Airport/macOS26/*`（Sequoia 15.2+/Tahoe 26 WCL 与 ABI 头）
- OpenIntelWireless/itlwm issues #1029/#1034（Sequoia `IO80211Controller::postMessage` 符号移除）
- `hbyonly1/itlmt7922-wifi`（MT7922 Connac2 在 macOS 15.8.1 实测，macOS 26 允许加载未测）
- `laobamac/SimpleMtkBtFw`、`flxxxxddd/SimpleMtkBtFw` 分支、`Hi-Jiajun/MT7922-Bluetooth-macOS`（MediaTek USB 蓝牙固件加载与 SRS/Patcher 方案）

---

## 六、实施进度（2026-12-24）

- **macOS 15.2+ / 26（WCL 移植）**：
  - 已完成：`kext/include/Airport/macOS15|macOS26` 私有头 + wrapper（`AIRPORT_WCL` 条件）；`kext/AirportMtk7922/WCL/WCL.hpp|WCL.cpp`；SkywalkInterface/V2/net80211/HAL 的 WCL 编译期适配；`ieee80211_he_mcs_intersection` 等缺失 helper；`tools/build.sh` 支持 `[clean] [sonoma|sequoia|tahoe]`。
  - 构建结果：`sh tools/build.sh sequoia` ✓（`kext/build/sequoia-Release/AirportMtk7922.kext`，1048 符号）；`sh tools/build.sh tahoe` ✓（`__IO80211_TARGET=__MAC_26_0`）；`sh tools/build.sh`（Sonoma 14.4+）✓（997 符号）。当前用 Xcode 15 / macOS 14 SDK 编译通过；正式 Tahoe 构建建议在 Xcode 16/26 + 对应 SDK 环境复核。
  - **未完成（运行时）**：HAL 尚未发出 `IEEE80211_EVT_DRIVER_READY/STOPPED/RESET_BEGIN`；`MtkMwx` 扫描/关联仍由旧桥接路径 `mwxScanTest/mwxAuthTest` 驱动，WCL 模式需改为响应 `setWCL_SCAN_REQ/setWCL_ASSOCIATE`（`ic_wcl_scan_requested/ic_wcl_join_requested`）并在扫描事件中发布 `IEEE80211_EVT_BEACON`（WCL ScanResult）与 `IC_WCL` 计数；尚未在 Sequoia 15.2+/Tahoe 26 真机/VM 上运行。
- **同族芯片（2026-12-25 更新）**：P9a-1 `MwxHwType`/`MtkHwType` + PCI ID `7961/0608/7920/7902`、P9a-2 多固件 8-blob（`MwxFwNames.h`/`MtkFwSel`/`mtk_match` 存在门控）、P9a-3 160MHz/VHT caps 仅 MT7922 门控均已实现；P9a-4/P9a-5 真机验证仍待对应网卡（MT7902 另需 DMA 布局改动）；MT7925 家族另立 HAL。
- **蓝牙**：`bluetooth/` 子目录的 `SimpleMtkBtFw` + `SimpleMtkBtPatcher` 均已编译并注入 U 盘 EFI；用户修复枚举后 MTK 蓝牙以 `0489:e0e2` 出现在 `HS08@14800000`（Internal），`FirmwareLoaded=Yes`。2026-12-24 19:49 定位 `bluetoothd` 被 Intel AX210（`8087:0032`，`HS05@14500000`）抢占并导致 `BCM_4350C2`/`bluetoothExternalDongleFailed=01` 崩溃循环；已部署修复：UTBMap 移除 `HS05`、OpenCore NVRAM 写入 `bluetoothExternalDongleFailed=00`/`bluetoothHostControllerSwitchBehavior=always`/`bluetoothInternalControllerInfo=8 零字节+02:1a:7d:da:71:14`、`SimpleMtkBtFw` 增加 HCI `0xfc1a` 写 BD 地址（`02:1a:7d:da:71:2a`）/`0x1009` 回读与外置 CSR dongle 形态；待重启验证（详见 `bluetooth/README.md`）。**21:10 重启验收成功**：修复 `setBdAddr` 的 `cmdBuf[8]` 栈溢出（`cmdBuf[16]`）后，`system_profiler` 显示 `Address: 02:1A:7D:DA:71:2A / State: On / Chipset: THIRD_PARTY_DONGLE / Firmware v9489 c6166`，`MtkBtBdAddrSet=Yes`、`MtkBtShape=csr-external`，无新 panic；蓝牙开关/配对/睡眠唤醒待验证。

## 四、2026-12-25 代码审计与 WCL 补全状态

- **WCL 桥接层**：`kext/AirportMtk7922/WCL/WCL.cpp`（约 1000 行）已实现 macOS 15.2+/26 的 `setWCL_SCAN_REQ/SCAN_ABORT/ASSOCIATE/JOIN_ABORT/LEAVE_NETWORK`、`wclCommand` 通道/流量计数/密钥/PMKSA/RSN、ScanResult/LinkStatus/AssocComplete/Deauth/DriverAvailable/ResetInterface/LQM/country 事件、getBSS/扩展 BSS/LQM/低延迟/Fast Lane 等；`AirportMtk7922V2.cpp` / `AirportMtk7922SkywalkInterface.cpp` 的 `#ifdef AIRPORT_WCL` 分支、net80211 `ic_wcl_*` 字段、`ic_wcl_rx_packets` 与 `ieee80211_match_bss` 的 join 门控均已接入。
- **本轮 HAL 补全**（仅 WCL 构建）：`MtkMwx::enable()` 发 `IEEE80211_EVT_DRIVER_RESET_BEGIN` 并在就绪后发 `DRIVER_READY`（失败清 IFF_UP 发 `DRIVER_STOPPED`）；`disable()` 清理 `ic_wcl_scan_*`/`ic_wcl_join_requested` 并发 `DRIVER_STOPPED`；`mwxTxFrame` 对 DATA（非 NODATA）帧累加 `ic_wcl_tx_packets[ieee80211_wcl_ac(tid)]`；WCL 构建跳过 attach/enable/pollRx 中旧 `mwxScanTest`/`mwxAuthTest` 自动扫描与关联，避免与 WCL 的扫描/关联请求双路径冲突。
- **构建**：Sonoma clean 999 符号、Sequoia 1050 符号、Tahoe 1050 符号全部通过；未在 macOS 15/26 真机或 VM 上加载（本机仅 Sonoma 14.8.5）。
- **仍缺（2026-12-25 下午更新）**：WCL 扫描参数（active/passive、定向 SSID、受限通道 bitmap）与 away dwell 已补齐（见下方两条追加）；剩余均为运行时验证项：① WCL 纯扫描（无 join）时 `ieee80211_end_scan` 持续 `next_scan` 循环行为需 15/26 真机/VM 确认；② 802.1X/enterprise PMK、私有 MAC 重配、country 异步通知、睡眠唤醒需在 15.2+/26 实测。同族芯片 P9a-1/2/3/5 已实现并完成 MT7922 回归（详见上表），P9a-4/P9a-5 真机待对应网卡；MT7925 Connac3 HAL 另列。

- **2026-12-25 追加（扫描参数）**：`MtkMwx::mcuHwScanChans` 已消费 `ic_wcl_scan_requested/active/restricted/channels/ssid_length/ssid`：passive 扫描关闭 probe（`scan_type=0,probe_req_num=0`），指定 SSID active 扫描按 Linux 编码 `ssid_type=0x4, ssid_type_ext=0x1, ssids_num=1`，受限通道 bitmap 过滤并重算通道数；`scanStartAsync` WCL passive 时清 `F_ASCAN`。仍未接入 `ic_wcl_scan_away_time_ms`（bgscan dwell/away），且 WCL 纯扫描后 end_scan 的持续扫描循环、802.1X/私有 MAC/国家事件需真机/VM 验证。

- **2026-12-25 追加（away 预算）**：`pollRx` bgscan 已读取 WCL `ic_wcl_scan_away_time_ms` 并按 `max(44, away_ms)` 限制 per-channel dwell（`MtkBgScan start ... dwell=`）；MT7922 `hw_scan_req` 无 iwlwifi 式 home-TU/分片字段，无法做 44TU out / 95TU home 分片，仅做 dwell 近似。纯扫描 `end_scan` 无 join 路径仍会持续 `next_scan`（与 laobamac 参考一致），需 macOS 15/26 真机验证后再决定是否引入 idle 状态迁移。

- **2026-12-25 P9a-5 静态设计（MT7902 DMA 布局）**：对照 Linux `mt7921_pci_latest.c:mt7921_dma_init()`、`mt792x_dma.c:mt792x_dma_prefetch()`、`mt7921.h` 与 `mt7921-pci.c` 的 MT7902 特例，映射到本 HAL：
  1. **MCU-WM TX 环**：MT7921/7920/7922 用 TXQ 17（基址 `0xd4410`）；MT7902 用 TXQ 15（`0xd43f0`）→ `mwxDmaInit()` 的 `fDmaTxMcu` 基址按 `fHwType` 选择，`mcuSendCmd` 走该环不需改。
  2. **RX ring0**：默认 HAL 用 16 项（`MT_RX_FWDL_RING_BASE=0xd4500`）接收固件下载前事件；MT7902 无独立 MCU-WA 环（`0xd4540`），ring0（`MT_RX_EVENT_RING_BASE`）512 项共享 Rx Event 与 Tx Done→MT7902 时 `fDmaRxFwdl` 深度改 512、不分配/不填写/不轮询 `fDmaRxMcu`（`mcuPollRx` 仅轮询 ring0），`mwxRxFill`/resume/诊断读取 ring4 的路径加 `hwType()!=MT7902` 门控。
  3. **Prefetch 表**：MT7902 为 RX rings 0..3（基数 0x0000/0x0040/0x0080/0x00c0）+ TX rings 0..6/15/16（0x0100..0x0280/0x02c0/0x0300）；默认分支保持现表（RX 0/2/3/4/5 + TX 0..6/16/17）。需新增 `MT_WFDMA0_TX_RING15_EXT_CTRL (0xd463c)` 常量。
  4. **中断掩码**：Linux MT7902 `wm2_complete_mask=0` 且 `all_complete_mask &= ~MT_INT_RX_DONE_WM2`；本 HAL 为轮询驱动，仍将 `MT_WFDMA0_HOST_INT_ENA` 写入的 `MT_WFDMA_INTR_MASK` 对 MT7902 去掉 `MT_INT_RX_DONE_WM2` 位以与参考一致。
  5. **其他**：`mt7921_init.c` 对 MT7902 禁用 PM/deep-sleep 默认开启（本 HAL 已在 `S_AUTH/S_RUN` 保持 awake，后续真机时再评估）；固件选择已由 P9a-2 完成（`WIFI_MT7902_patch_mcu_1_1_hdr.bin` / `WIFI_RAM_CODE_MT7902_1.bin`）；`MwxDmaLayout.h` 已固化上述基址/深度/标志/prefetch 表并通过 `tools/tests/mwx_dmalayout_test.cpp`（`MWX_DMALAYOUT_TEST_OK`），MT7922/7921/7920 均断言为现行默认布局（接入后 MT7922 真机回归必须无变化）；真机调试验证（P9a-5）仍待 MT7902 网卡。
