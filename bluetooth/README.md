# bluetooth/ — MT7922 MediaTek USB 蓝牙固件加载驱动

本目录独立于 Wi‑Fi 驱动（`kext/AirportMtk7922`），用于编译/调试 MediaTek USB 蓝牙方案（本机 MT7922 蓝牙以 Foxconn `0489:e0e2` 枚举，位于 XHCI `HS08@14800000`，USB 端口类型 Internal=255）。

## 当前状态（2026-12-24 19:48）

- 已用本机 Xcode 15 / macOS 14 SDK + 复用主工程 `kext/MacKernelSDK` 编译通过 `SimpleMtkBtFw.kext` 与 `SimpleMtkBtPatcher.kext`：
  - 产物：`bluetooth/SimpleMtkBtFw/build/Release/SimpleMtkBtFw.kext`、`SimpleMtkBtPatcher.kext`
  - 构建脚本：`sh bluetooth/build_bt.sh [clean]`
- 本机枚举与固件加载已成功：`FirmwareLoaded=Yes`、`fw_name=BT_RAM_CODE_MT7922_1_1_hdr.bin`。
- **2026-12-24 21:10 重启验收成功**：`Address: 02:1A:7D:DA:71:2A / State: On / Chipset: THIRD_PARTY_DONGLE / Firmware Version: v9489 c6166 / Transport: USB`；`MtkBtBdAddrSet=Yes`、`MtkBtBdAddrBefore/After=02:1a:7d:da:71:2a`（0x1009 回读一致）、`MtkBtShape=csr-external`；`bluetoothd` 首次因新 BD 地址清 keychain 自动重启一次后稳定运行，无新 panic/崩溃报告。旧 Intel 蓝牙的配对需重新配对。
- **2026-12-24 21:00 修复启动 panic**：首次部署的 `setBdAddr` 里 `cmdBuf[8]` 比 `HciCommandHdr(3B)+6B` 少 1 字节，写 `data[5]` 覆盖了 stack canary（`Kernel stack memory corruption detected @stack_protector.c:37`，backtrace `SimpleMtkBtFw`）。已改为 `cmdBuf[16]`（`setBdAddr`/`readBdAddr`），重编译并重新部署（kext UUID `15E1DC91-03F8-30BA-AA9B-F69C41996647`，sha256 `92b8728ce4c00f9c…`），反汇编确认写入范围不再触及 canary。
- **已定位并修复的冲突（待重启验证）**：
  1. `bluetoothd` 的 `bm3_usb` 同时看到 MTK（`0489:e0e2`）与 Intel AX210（`8087:0032`），实际选中了 Intel（`IOUSBHostDevice [0x14500000]`）；Intel 的加载器已被禁用 → HCI reset 失败 → 写入 `bluetoothExternalDongleFailed=01` → 之后每次 `bluetoothd` 启动都跳过外置 dongle、退回 `BCM_4350C2` Broadcom 路径并每 ~10s 崩溃（`ExcUserFault_bluetoothd-*.ips`）。
  2. 修复：
     - `tools/oc_usb_disable_intel_bt.py`：从 `UTBMap.kext` 删除 `HS05`（port `<06000000>`，Intel 蓝牙端口），`HS08`（MTK，Internal）保留。
     - `tools/oc_bt_patch.py`：在 OpenCore `NVRAM/Add`（并加入 `Delete`）写入
       - `bluetoothExternalDongleFailed = 00`
       - `bluetoothHostControllerSwitchBehavior = always`
       - `bluetoothInternalControllerInfo = 8 个零字节 + 02:1a:7d:da:71:14`
     - `SimpleMtkBtFw.cpp` / `BtMtk.cpp`（移植自 Hi-Jiajun/MT7922-Bluetooth-macOS）：
       - 固件加载完成后通过厂商 HCI `0xfc1a` 写入 BD 地址 `02:1a:7d:da:71:2a`，并读取 `0x1009` 回读前后值；发布 `MtkBtBdAddrSet`/`MtkBtBdAddrBefore`/`MtkBtBdAddrAfter`/`MtkBtBdAddrStatus`/`MtkBtChipId` 属性。
       - 成功后以 IORegistry 属性伪装成通用外置 CSR dongle（`idVendor=0x0A12`、`idProduct=0x0001`、`USB Product Name="CSR Bluetooth Dongle"`、`MtkBtShape=csr-external`），使 macOS 走 `THIRD_PARTY_DONGLE` 外置 dongle 路径而不是 `BCM_4350C2` 内置默认路径；不动 USB 描述符与 kext 匹配。
     - 当前 `bluetoothExternalDongleFailed=01` 通过 OpenCore NVRAM Delete+Add 在下次启动清除。

## 上游改动说明

- 移除 `Generate Firmware` shell build phase（上游 tar 包缺少 `scripts/zlib_compress_fw.py`；`FwBinary.cpp` 已在仓库内预生成，直接编译）。
- `MacKernelSDK` 以 symlink 指向 `../../kext/MacKernelSDK`。
- BD 地址写入/CSR 外置 dongle 形态参考 `Hi-Jiajun/MT7922-Bluetooth-macOS`（GPL-3.0），移植到本目录 `BtMtk.*`、`SimpleMtkBtFw.cpp`。
- macOS 15.2+ / 26 的推荐路径（原生 `USB SRS`）使用 `BlueToolFixup-MediaTek` + `/etc/bluetool` 固件，与本目录的 Sonoma 通用路径不同。

## 重启后验证清单

```sh
system_profiler SPBluetoothDataType | egrep 'Address|State|Chipset|Firmware'
ioreg -l -w0 | egrep 'MtkBtBdAddr|MtkBtShape|FirmwareLoaded|MtkBtChipId'
nvram -p | grep -i bluetooth
launchctl print system/com.apple.bluetoothd | egrep 'runs|last exit'
```

期望：`Address` 非 `NULL`（约 `02:1A:7D:DA:71:2A`）、`State: On`、`Chipset: THIRD_PARTY_DONGLE`；`MtkBtBdAddrSet = Yes`；`bluetoothd` runs 不再增长。若仍失败，检查 `log show --predicate 'process == "bluetoothd"'` 中 `bm3_usb`/`Stack.HCI` 行。

## 许可

`SimpleMtkBtFw` 为 GPL-3.0（见 `SimpleMtkBtFw/LICENSE`），与主工程 GPL-2.0-or-later 分目录独立维护；发布时请保留其 NOTICE/版权与固件条款。
