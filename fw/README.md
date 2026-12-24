# MT7922 固件

固件来自 `linux-firmware` 的 `mediatek/` 目录（MediaTek 固件许可，见 `cache/LICENCE.mediatek`），
二进制不纳入 git，由 `fetch_firmware.sh` 下载到 `fw/cache/` 并按 `SHA256SUMS` 校验。

| 文件 | 用途 | 大小 |
|---|---|---|
| `WIFI_MT7922_patch_mcu_1_1_hdr.bin` | ROM patch（先下载） | 137632 |
| `WIFI_RAM_CODE_MT7922_1.bin` | RAM code（固件主体） | 1231252 |

说明：linux-firmware 在 2026-08 更新过 `WIFI_RAM_CODE_MT7922_1.bin`（新文件 CLC 记录含 `idx=3`，
Linux 端为此补了越界检查）。本项目固定使用与上述 SHA256 对应的版本；驱动的 CLC 解析仍会做边界检查，
以便将来切换到新固件。

`fetch_firmware.sh` 的通过 GitHub blob API 拉取（curl + base64）；若你本地已有 linux-firmware 源码树，
直接把两个文件拷入 `fw/cache/` 并校验即可。
