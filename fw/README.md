# Connac2/Connac3 同族固件（MT7922 / MT7921 / MT7920 / MT7902 / MT7925）

固件来自 `linux-firmware` 的 `mediatek/` 目录（MediaTek 固件许可，见 `cache/LICENCE.mediatek`），
二进制不纳入 git，由 `fetch_firmware.sh` 下载到 `fw/cache/` 并按 `SHA256SUMS` 校验。
驱动按 `MtkHwType` 选择对应 patch/RAM blob（`MwxFwNames.h`），`MtkFwSel` 上报实际所选 patch。

| 文件 | 芯片/用途 | 大小 | 版本 | SHA256 |
|---|---|---|---|---|
| `WIFI_MT7922_patch_mcu_1_1_hdr.bin` | MT7922 ROM patch | 137632 | 构建日期 `20261202143209` | `88170a04…` |
| `WIFI_RAM_CODE_MT7922_1.bin` | MT7922 RAM code | 1234260 | build_date `20261202143312` | `c9ec89b9…` |
| `WIFI_MT7961_patch_mcu_1_2_hdr.bin` | MT7921 ROM patch | 92192 | 构建日期 `20260224110909` | `a276c06c…` |
| `WIFI_RAM_CODE_MT7961_1.bin` | MT7921 RAM code | 792036 | build_date `20260224110949`（fw_ver `____010000`） | `b94217a9…` |
| `WIFI_MT7961_patch_mcu_1a_2_hdr.bin` | MT7920 ROM patch | 100384 | 构建日期 `20260224110857` | `a766c4e3…` |
| `WIFI_RAM_CODE_MT7961_1a.bin` | MT7920 RAM code | 802808 | build_date `20260224110939` | `3edec74f…` |
| `WIFI_MT7902_patch_mcu_1_1_hdr.bin` | MT7902 ROM patch | 119328 | 构建日期 `20251212032046` | `d73ba9e9…` |
| `WIFI_RAM_CODE_MT7902_1.bin` | MT7902 RAM code | 716944 | build_date `20251212032127` | `b5958ac7…` |
| `WIFI_MT7925_PATCH_MCU_1_1_hdr.bin` | MT7925 ROM patch（`mediatek/mt7925/`） | 188192 | 构建日期 `20261126112940` | `c880a125…` |
| `WIFI_RAM_CODE_MT7925_1_1.bin` | MT7925 RAM code（`mediatek/mt7925/`） | 1391224 | build_date `20261126113102`（`fw_ver=____000000`） | `968a7607…` |

说明：

- 2026-12-24 从 linux-firmware（kernel.org）更新 MT7922 到 2026-12-02 构建版本；旧版 2026-07-24 固件
  （patch `20260724143257` / RAM `1231252` 字节 / SHA256 `7fc9075d…`、`d100e5e0…`）备份在
  `/tmp/mtk-fw-old-20260724/`（不入 git），如新版异常可用旧 `FwBinary.cpp` 回滚。
- MT7922 新版 RAM code 尾部 `fw_ver` 仍是占位符 `____000000`，真实版本以 `build_date` 区分；驱动
  `MtkMwx::mwxLoadFirmware()` 在 `fw_ver` 为占位符时会回退显示 `build_date`（`MtkFwBuild`），
  `system_profiler` 的 `Firmware Version` 因此显示 `20261202143312` 而不是 `____000000`。
- **P9a-2 同族固件（2026-12-25）**：用户明确授权使用第三方镜像并要求完整性校验后补入 6 个
  MT7921/MT7920/MT7902 文件。校验方式：
  1. 三方逐字节一致：`pop-os/linux-firmware` 与 `endlessm/linux-firmware` GitHub 镜像
     （2026-07-24 快照）和 Debian 官方 `firmware-mediatek_20261124-1_all.deb`（2026-11-24 快照）
     所带 6 个文件 SHA256 全部相同，且与 Debian 包内 `md5sums` 一致；
  2. SHA256 固定在 `SHA256SUMS`，`fetch_firmware.sh` 对每个来源下载结果逐一校验，哈希不符即拒绝
     （旧快照镜像对 MT7922 返回旧版会被拒绝，MT7922 仍以 kernel.org 新版哈希为准）；
  3. RAM code 尾部 `mtk_fw_trailer` 结构解析正常：`format_ver=2/format_flag=1`，`chip_id`
     MT7961=0x0d、MT7902=0x13，`n_region` 5/5/4，`build_date` 与 patch 头部日期一致。
  4. 注：这些同族 blob 尚未在对应真机网卡上运行（P9a-4/P9a-5 待硬件）；MT7922 现有 2 个 blob
     哈希与版本未变。
  5. 嵌入校验：`python3 -I tools/verify_fw_embed.py` 解析 `kext/include/FwBinary.cpp` 的 8 个
     压缩数组，解压后逐项对比 `SHA256SUMS`（输出 `FW_EMBED_OK`），确认构建内嵌固件与
     `fw/cache/` 已校验文件一致。
- `fetch_firmware.sh` 使用 kernel.org cgit plain URL 作为主源，失败时回退 pop-os/endlessm GitHub
  镜像（逐文件按 `SHA256SUMS` 校验）。若均不可用，可手动下载同路径文件到 `fw/cache/` 后执行
  `(cd fw/cache && shasum -a 256 -c ../SHA256SUMS)`。
- **P10-2 MT7925 固件（2026-12-26，用户明确授权直接使用）**：从 linux-firmware
  `mediatek/mt7925/` 取得最新一对固件并嵌入（`FwBinary.cpp` 共 10 个 blob；MT7922 原 2 个 blob
  未变）：
  * 校验：patch `WIFI_MT7925_PATCH_MCU_1_1_hdr.bin`（188192B，SHA256 `c880a125…`）来自
    kernel.org cgit plain，并与 3 个活跃 GitHub 镜像（`kernelorg-mirror/...`、`external-mirrors/...`、
    `mj22226/...`）逐字节一致；RAM `WIFI_RAM_CODE_MT7925_1_1.bin`（1391224B，SHA256 `968a7607…`）
    在上述 3 个 GitHub 镜像逐字节一致（kernel.org 直连过慢超时，`fetch_firmware.sh` 以 kernel.org
    为主源、3 镜像为回退，任一哈希不符即拒绝）。
  * 旧快照差异：`pop-os`/`endlessm` 镜像仍带 2026-06-05 旧版 MT7925 固件对（patch 198112B
    `089dd025…` / RAM 1254904B `7e4ed27d…`），与新版哈希不同，不会被接受；旧版未嵌入。
  * 结构校验：用 `Mwx7925Fw.h` 同规则/脚本解析通过——patch 头 `n_region=2`，sec0 类型 `0x30002`
    addr `0x900000` len 39552，sec1 addr `0xe0002800` len 148416，偏移/长度均在文件内；RAM trailer
    `format_ver=2 format_flag=1 chip_id=0x18 n_region=5 build_date=20261126113102`，5 个 region
    （含 `feature=0x40` 非下载区）长度累计 1390816B ≤ 数据区 1390988B；patch/RAM 构建日期同为
    2026-11-26。
  * `fetch_firmware.sh` 已加入 MT7925 两个文件（路径 `mediatek/mt7925/`）并在缓存命中时离线校验；
    `fw/cache/` 二进制仍不入 git。`mtk_match()` 在 10 个 blob 嵌入后会自动允许 7925/0717 绑定
    （驱动 MT7925 完整初始化/数据路径仍在 P10-2/P10-3 实施中，实体 7925 硬件待验证）。
- 驱动的 CLC 解析带有边界检查，兼容 linux-firmware 新 RAM code 的 `idx=3` 记录。
