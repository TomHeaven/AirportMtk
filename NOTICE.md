# 许可证与来源声明

本项目整体以 **GPL-2.0-or-later** 发布（见 `LICENSE`），因为 `kext/AirportMtk7922/` 桥接层与 `kext/itl80211/` 分叉自 GPL 许可的 itlwm 项目。各部分的来源与许可证如下。

## 分叉自 itlwm v2.3.0

- 来源：https://github.com/OpenIntelWireless/itlwm （tag `v2.3.0`，commit `4ac4c79b`）
- 许可证：GPL-2.0-or-later（文件头声明 "either version 2 of the License, or (at your option) any later version"）
- 使用的部分：
  - `AirportItlwm/` 中的 Sonoma 桥接层（`AirportItlwmV2.*`、`AirportItlwmSkywalkInterface.*`、`AirportItlwmEthernetInterface.*`、`AirportSTAIOCTL.cpp`、`AirportVirtualIOCTL.cpp`、`AirportAWDL.cpp`、`IOPCIEDeviceWrapper.*`）
  - `include/Airport/*`、`include/ClientKit/*`、`include/FwData.*`
  - `itl80211/`（OpenBSD net80211 与 crypto 的 macOS 移植，含 `compat.cpp` 等 kpi 垫片）
  - `scripts/fw_gen.sh`、`scripts/zlib_compress_fw.py` 的思路
- 原作者：钟先耀（zxystd）及 itlwm 贡献者。原文件头与署名全部保留。

## 新写部分

- `kext/AirportMtk7922/hal_mwx/`：基于 OpenBSD `mwx(4)` 移植的 MT7922 硬件后端，本项目新写。
- OpenBSD `mwx(4)` / net80211 / crypto：BSD/ISC 风格许可证，版权归 OpenBSD 项目及其作者。
- 硬件协议参考 Linux `mt76`（`mt7921`/`mt792x`，GPL-2.0，仅作参考不直接链接）。

## 固件

MediaTek MT7922 固件来自 `linux-firmware`（`mediatek/WIFI_MT7922_patch_mcu_1_1_hdr.bin`、`mediatek/WIFI_RAM_CODE_MT7922_1.bin`），受 MediaTek 固件许可约束，不纳入本仓库，由 `fw/fetch_firmware.sh` 下载并校验。

## 其他参考（只读，未复制代码）

- Arxusion/AirportMtkWlan — https://github.com/Arxusion/AirportMtkWlan
- laobamac/SimpleMtkWlan — https://github.com/laobamac/SimpleMtkWlan
- hbyonly1/itlmt7922-wifi — https://github.com/hbyonly1/itlmt7922-wifi
- qiqco/MT7922-macOS-Driver — https://github.com/qiqco/MT7922-macOS-Driver
