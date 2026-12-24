# P1 冒烟测试记录（U 盘 EFI 隔离启动）

日期：2026-12-22
目标：通过 U 盘（TomU100，`disk3`）的 EFI 引导，验证 `AirportMtk7922.kext`（P1 stub HAL）能加载并让系统出现第二个 Wi-Fi 接口（en2），同时 Intel 网卡 `AirportItlwm`（en1）不受影响。**不修改内置盘 EFI**。

## 对 U 盘 EFI 所做的改动

- 分区：`/dev/disk3s1`，卷名 `EFI`，挂载点 `/Volumes/EFI 1`（FAT32，197 MiB）
- 原 `config.plist`（51980 字节）备份为：
  - U 盘上：`EFI/OC/config.plist.bak-before-mtk7922`（SHA256 `32d8e0d7…a1ee`）
  - 项目内：`.tmp/efi-usb-backup/config.plist.before-mtk7922`（同一 SHA256）
- 新增 `EFI/OC/Kexts/AirportMtk7922.kext/`（来自 `kext/build/Release/AirportMtk7922.kext`，可执行文件 SHA256 `cb98009b…0747`，与工程产物一致）
- `EFI/OC/config.plist` 的 `Kernel → Add` 末尾（下标 23）新增：

  | 字段 | 值 |
  |---|---|
  | BundlePath | `AirportMtk7922.kext` |
  | ExecutablePath | `Contents/MacOS/AirportMtk7922` |
  | PlistPath | `Contents/Info.plist` |
  | Arch | `Any` |
  | Enabled | `true` |
  | MinKernel | `23.4.0`（对应 macOS 14.4+，与 `AirportItlwm14.4.kext` 一致） |
  | MaxKernel | 空 |
  | Comment | `P1 stub \| AirportMtk7922.kext` |

- 修改后 `config.plist` SHA256 `9a3326aa…6813`，`plutil -lint` 通过；语义 diff 只多出上述 1 个条目（24 条 `Kernel → Add`）。
- `AirportItlwm.kext`（MaxKernel 23.3.0）、`AirportItlwm14.4.kext`（MinKernel 23.4.0）及 `Kernel → Block/Force/Patch/Quirks` 均未改动。
- 本机 Darwin 23.6.0：生效的 Intel Wi-Fi 为 `AirportItlwm14.4.kext`（19 项中下标 18）。

## 重启步骤

1. 插着 TomU100，开机按 F8（ASUS 主板启动菜单）选择 UEFI 的 TomU100 / USB 启动项，而不是内置盘。
2. OpenCore 选单里选择 macOS 启动。
3. 进入系统后运行：

   ```sh
   sh tools/verify_p1.sh
   ```

## 期望结果

- `kextstat | grep AirportMtk7922` 出现 `com.tomheaven.AirportMtk7922`。
- `ioreg` 出现 `MtkPCIEDeviceWrapper` 与 `AirportMtk7922`（`IOClass` 分别为这两个）。
- `networksetup -listallhardwareports` 多出一个 Wi-Fi 接口（通常 `en2`，MAC `02:4d:54:4b:00:01`），Intel 的 `en1` 仍在列表且照常联网。
- 内核日志含 `MT7922 P1 stub attach: pci 14c3:0616 rev ...`、`net80211 attached (state INIT, modecaps 0x... , mac 02:4d:54:4b:00:01)`、`ieee80211_ifattach`。

## 回滚 / 故障处理

- 启动卡住或 panic：关机，在 OpenCore 选单按空格显示辅助项选原来的系统启动，或直接拔掉 U 盘从内置盘启动（内置盘 EFI 未被改动）。
- 禁用本 kext：用另一台机器或内置盘启动后，把 U 盘 `EFI/OC/config.plist` 还原为备份：

  ```sh
  cp "/Volumes/EFI/EFI/OC/config.plist.bak-before-mtk7922" "/Volumes/EFI/EFI/OC/config.plist"
  rm -rf "/Volumes/EFI/EFI/OC/Kexts/AirportMtk7922.kext"
  ```

  或仅把 `Kernel → Add` 中下标 23 的 `Enabled` 改为 `false`。
- 把 `tools/verify_p1.sh` 的输出或卡住前的 verbose 日志（OpenCore `Misc → Debug` 或 `-v`）保存下来用于 P2 前的问题定位。
