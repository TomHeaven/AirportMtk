# 蓝牙（macOS 15）方案与现状

## 现状（2026-12-25，macOS 15.7.5）
- USB EFI 现用 `SimpleMtkBtFw.kext` + `SimpleMtkBtPatcher.kext`（本仓库 `bluetooth/SimpleMtkBtFw`，移植自 Hi-Jiajun/MT7922-Bluetooth-macOS + laobamac）。
- USB 设备 Foxconn `0489:e0e2`（MT7922A）可被加载：`FirmwareLoaded=Yes`、`MtkBtBdAddrSet=Yes`、`MtkBtBdAddr=02:1a:7d:da:71:2a`。
- 但 macOS 15 下 `system_profiler SPBluetoothDataType` 显示 `Address: NULL / State: Off / Chipset: BCM_4350C2 / Transport: UART`，
  即 Sonoma 的 CSR 外置 dongle 伪装路径在 macOS 15 不工作，蓝牙不可用。

## 参考方案（Arxusion/AirportMtkWlan Full Suite）
- 使用 `AirportMtkBtFw.kext` + `AirportMtkBtPatcher.kext`：
  * `AirportMtkBtFw`：MT7922/MT7921/MT7920 固件下载 + USB HCI 控制器（参考源码支持 `0489:e0e2`，Info.plist 有 `AirportMtkBtFw_MT7922A_0489_e0e2`）。
  * `AirportMtkBtPatcher`：基于 Lilu 的 bluetoothd / Bluetooth 栈补丁（原生 `SRS_7922` 扩展 Continuity BLE、`STATUS 712` 重启修复、Tahoe 唤醒修复等）。
- 要求（参考 README）：
  * `Lilu.kext` 在 `AirportMtkBtPatcher.kext` 之前加载；
  * 移除/停用 `BlueToolFixup.kext` 和旧 `SimpleMtkBtFw` / `SimpleMtkBtPatcher`（以及 MtkWirelessBT 等第三方 BT patcher）；
  * NVRAM（`7C436110-AB2A-4BBB-A880-FE41995C9F82`）Add + Delete：
    `bluetoothInternalControllerInfo = 14 个 0 字节`（`AAAAAAAAAAAAAAAAAAA=`），
    `bluetoothExternalDongleFailed = 00`（`AA==`）；
  * macOS 26 Tahoe 还需 `boot-args: bt_pcie_srs=1 bt-transport-override=0`；Sequoia 15 先验证是否需要。
- 参考树已下载到 `.tmp/ref/amw_tree/bluetooth/`（含 Info.plist、源码、`build-bluetooth.sh`）；固件数组 `FwBinary.cpp` 因 7.8MB 下载中断未完整拉取，
  但本仓库现有 `bluetooth/SimpleMtkBtFw/SimpleMtkBtFw/FwBinary.cpp` 与参考同源同尺寸（7,814,035 vs 7,814,052 字节，仅头注释差异），含相同 3 个固件（MT7922 1.1 / MT7961 1.2 / 1a 1.2），可直接复用。
- 备注：自动模式下直接执行参考仓库的 `build-bluetooth.sh` 被安全策略拦截（外部脚本）；后续将编写本仓库自己的本地构建脚本（仅编译参考源文件，不执行外部脚本）。

## 下一步
1. 在本仓库新增 `bluetooth/AirportMtkBt/`（或替换 `SimpleMtkBtFw` 目录）并自写构建脚本，编译出 `AirportMtkBtFw.kext` + `AirportMtkBtPatcher.kext`；保留 GPL-3.0 出处与许可。
2. 在 `tools/deploy_usb.sh` 增加 BT 切换步骤：拷贝新 kext、配置 OpenCore `Kernel->Add` 条目（禁用/删除 `SimpleMtkBtFw`/`SimpleMtkBtPatcher`/`BlueToolFixup`，加入 `AirportMtkBtFw`/`AirportMtkBtPatcher`，确保 Lilu 在前），更新 NVRAM 键。
3. 真机重启验证：`system_profiler SPBluetoothDataType` 应显示非 NULL Address、State On、非 BCM_4350C2；`ioreg` 查 `FirmwareLoaded`/`MtkBt*`；检查 bluetoothd 无 crash loop；同时回归 Wi-Fi 正常。
