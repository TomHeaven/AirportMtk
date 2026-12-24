# hal_mwx 移植笔记（OpenBSD mwx(4) → AirportMtk7922）

参考源：`.tmp/ref/openbsd-mwx/if_mwx.c`（OpenBSD src, `sys/dev/pci/if_mwx.c`, 7754 行，99 个 `mwx_*` 函数）与
`if_mwxreg.h`（1814 行）。许可证：ISC 风格（© Claudio Jeker / MediaTek / Felix Fietkau），移植时保留文件头。

> 当前状态：P1 stub（`MtkMwx.cpp` 仅做 net80211 初始化）。本目录的 `mtk_mwx_reg.h` / `mtk_mwx_var.h` 为 P2 骨架，尚未加入 xcodeproj 编译。

## 1. OpenBSD mwx(4) 结构速览

- 支持芯片：MT7920 / MT7921 / MT7921K / **MT7922**（`PCI_PRODUCT_MEDIATEK_MT7922`，即 `14c3:0616`）/ MT7925。
- 固件（OpenBSD 命名 → 我们 `fw/cache/` 已打包的 linux-firmware 文件）：
  - `mwx-mt7922_patch_mcu_1_1_hdr` → `WIFI_MT7922_patch_mcu_1_1_hdr.bin`
  - `mwx-mt7922_ram_code_1` → `WIFI_RAM_CODE_MT7922_1.bin`
  - 通过 `include/FwData.h` 的 `getFWDescByName()` + `uncompressFirmware()`（zlib）读取（`gen_fw.py` 生成的 `fwList` 用的就是 linux-firmware 文件名）。
- 寄存器访问：BAR0 MMIO；`mwx_read/write/rmw` → `mwx_reg_addr()` → `mwx_hif_map_reg()`（MT7921/MT7922 走 `MT7921_HIF_REMAP_L1` 窗口映射到 `MT7921_HIF_REMAP_BASE_L1`，MT7925 走 L1 变体）。
- 队列：`struct mwx_queue`（`mq_regbase/mq_count/mq_prod/mq_cons/mq_desc/mq_data/mq_mbuf/mq_map/mq_seg`）；softc 含 6 个队列：`sc_txq, sc_txmcuq, sc_txfwdlq, sc_rxq, sc_rxmcuq, sc_rxfwdlq`，外加 `struct mwx_txwi_desc sc_txwi`。
- 软状态 `struct mwx_softc`（if_mwx.c:295）：`sc_ic`、`sc_hwtype`、队列、`sc_st/sc_memh/sc_mems`（bus_space）、`sc_dmat`、`sc_ih`、`sc_newstate`、taskq `sc_nswq` + tasks（newstate/bgscan_done/setkey/scan/reset）+ `sc_reset_to` timeout、`sc_flags`（SCANNING/BGSCAN）、`sc_mcu_seq` + `sc_mcu_wait[16]`、`sc_capa`（band/antenna/streams）、`sc_lladdr`、`sc_alpha2`。
- 关键函数（if_mwx.c 行号）：`mwx_attach` 1720、`mwx_match` 1712、`mwx_preinit` 1624、`mwx_init` 773、`mwx_stop` 889、`mwx_start` 956、`mwx_ioctl` 1017、`mwx_intr` 1574、`mwx_newstate` 1136 / `mwx_newstate_task` 1162、`mwx_scan` 1245、`mwx_set_key` 1403、`mwx_media_change` 1055、`mwx_node_alloc` 1085、`mwx_bgscan` 1294。
- MCU / 固件：`mwx_mcu_alloc_msg` 2875、`mwx_mcu_send_mbuf` 2912、`mwx_mcu_send_wait` 3039、`mwx_mcu_rx_event` 3061、`mwx_mcu_wait_resp_msg` 3235、`mwx_dma_enable` 3295、`mwx_mcu_fw_pmctrl` 3370、`mwx_mcu_drv_pmctrl` 3390、`mwx_init_hardware` 3473、`mwx_load_firmware` 3573、`mwx_mcu_patch_sem_ctrl` 3902、`mwx_mcu_init_download` 3952、`mwx_mcu_send_firmware` 3975、`mwx_mcu_start_patch` 4003、`mwx_mcu_start_firmware` 4017。
- DMA：`mwx_dma_alloc` 2443、`mwx_dma_reset` 2485、`mwx_dma_free` 2522、`mwx_dma_tx_enqueue` 2536、`mwx_dma_rx_process` 2725、`mwx_dma_rx_dequeue` 2784。

## 2. bring-up 顺序（mwx_attach 1720 → 我们拆成可验收的小步）

| 步骤 | OpenBSD 做法 | 我们的 kext 对应 | 验收信号 |
|---|---|---|---|
| B1 | `pci_mapreg_map` 映射 BAR0 | `IOPCIDevice::mapDeviceMemoryWithIndex(0)`，`setMemoryEnable(true)` + bus master（bridge start 已做） | 读 `MT_HW_REV (0x70010204)` 等寄存器不 panic，打印 chip id/rev |
| B2 | `pci_intr_map_msix(0)` 否则 MSI；`mwx_intr` | bridge wrapper 已在 probe 打开 MSI；下一步用 `IOInterruptEventSource` 注册到 `gMtkWorkloop`（参考 `hal_iwx` 的 `iwx_intr`） | 中断源注册成功（P2 先不依赖中断） |
| B3 | `mwx_mcu_fw_pmctrl` + `mwx_mcu_drv_pmctrl`（PM 握手，轮询带超时） | 用 `mwx_read/write` 移植；所有轮询加 50–200 ms 超时与失败清理 | 两个 pmctrl 返回 0 |
| B4 | `mwx_set(sc, MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE)`；`mwx_wfsys_reset(sc)`（`MT_WFSYS_SW_RST_B 0x18000140`，等 `MT_TOP_MISC2_FW_N9_RDY`） | 同 | wfsys 复位完成，日志打印 |
| B5 | `MT_WFDMA0_HOST_INT_ENA (0xd4204) = 0`；`MT_PCIE_MAC_INT_ENABLE (0x10188) = 0xff` | 同 | — |
| B6 | `mwx_txwi_alloc(MWX_TXWI_MAX)` + `mwx_dma_alloc`（6 队列） | DMA 改用 IOKit：`IOMemoryDescriptor`/`IODMACommand` 或参考 `hal_iwx` 的 `iwx_dma_contig_alloc`/ring 分配（它已验证可在 kext 内工作） | 6 队列分配成功并打印物理/虚拟地址 |
| B7 | `mwx_load_firmware`：`patch_sem_ctrl(1)` → 下载 patch（`MCU_CMD_FW_SCATTER 0xee`）→ `start_patch` → 等 patch 完成（`patch_sem_ctrl(0)`）→ 下载 RAM code regions → `start_firmware` | 用 `getFWDescByName("WIFI_MT7922_patch_mcu_1_1_hdr.bin")` / `("WIFI_RAM_CODE_MT7922_1.bin")` + `uncompressFirmware()`；轮询 `MT_MCU2HOST_SW_INT_ENA` 等待固件就绪 | 日志打印固件版本/就绪 |
| B8 | 读 efuse 得 MAC（`sc_lladdr`）与频段能力（`sc_capa`） | 把 P1 占位 MAC 换成 efuse 真值 | `AirportMtk7922` 报告的 MAC == 卡上真实 MAC |
| B9 | `if_attach` → `ieee80211_ifattach` → `ieee80211_media_init` → 注册 tasks/timeouts | 已在上层 `MtkMwx.cpp`（P1）完成；P2 改由 mwx 逻辑填充 `ic_caps/ic_ht/vht/he`、信道表与 `ic_newstate` 覆写 | 回归 P1 的 `PASS` |

> P2 最小可验证节点：**B1–B4 + B7–B8**（不启用扫描/中断也能验收：chip id、固件加载成功、efuse MAC）。
> 完成 B1–B8 后再动 B6 的 DMA 细节与 P3 的扫描。

## 3. OpenBSD → itl80211 / IOKit 差异清单（移植时逐项处理）

| OpenBSD mwx(4) 用法 | itl80211 / kext 现状 | 处理 |
|---|---|---|
| `struct ifnet` / `if_attach` / `ether_ifattach` | itl80211 用 `struct _ifnet`（`openbsd/sys/_if_ether.h`），shim：`IC2IFP(ic)` ⇒ `&ic->ic_if` | 机械替换类型与宏 |
| `ieee80211_media_init(ifp, mwx_media_change, ieee80211_media_status)`（3 参，OpenBSD 新版） | itl80211 为 `ieee80211_media_init(ifp)`（1 参，旧快照） | `ieee80211_media_init(ifp)` 后把 `ic->ic_media.ifm_change` 设为 `mwx_media_change`（或回填该签名差异） |
| `enum ieee80211_state`、`ieee80211_new_state(ic, ...)`、`ic->ic_newstate` 覆写 + `sc_newstate` 保存默认 | 一致（itl80211 同源；参考 `hal_iwx` 的 `iwx_newstate/newstate_task`） | 直接移植 |
| `mbuf_get/m_get2/m_dup/m_freem`、`mbuf_list`、`mq_*` | itl80211 `_mbuf.h` 提供 `mbuf_t`、`mq_dequeue/mq_enqueue/mq_purge`、`ml_*`；注意 `m_dup` 等需确认是否有 shim | 缺的补 shim（放 `hal_mwx/` 局部，不改 itl80211 上游语义） |
| `bus_space_read_4/write_4`、`bus_dma_*` | IOKit MMIO & DMA | `mwx_read/write` 改为读 `volatile uint32_t *` 映射窗口（或保留 `mwx_reg_addr` 逻辑）；DMA 参考 `hal_iwx` 的 `iwx_dma_contig_alloc` 与 ring 分配 |
| `taskq_create/task_set/task_add`、`timeout_set/timeout_add_msec` | itl80211 `_task.h/_task.cpp`、`timeout.c`（挂在 `gMtkCommandGate`/`gMtkWorkloop`） | 直接用；注意在 workloop 上下文执行 |
| `config_mountroot` → `mwx_attach_hook` 延迟加载 | kext 无 mountroot，固件在二进制内 | attach 中直接同步走 B1–B8（或放一个 `task` 在 `gMtkWorkloop` 上异步执行） |
| `sc_ih`（`pci_intr_establish`） | `IOInterruptEventSource`（`IOFilterInterruptEventSource`） | 参考 `hal_iwx`：`intrFilter` 判中断源，工作环里 `mwx_intr()` |
| `ic->ic_caps` 含 `IEEE80211_C_SCANALL`、`ic_htcaps/vhtcaps/hecaps`、信道表 `mwx_channels_*` | `MtkMwx.cpp` P1 目前只有 legacy 能力 + 固定信道表 | P2 把 mwx 的 `mwx_attach` 尾部（ic 能力/信道/rates）搬过来，并确认 itl80211 的 `ieee80211_channel` 字段（`ic_freq/ic_flags/ic_chan_flags`/`ic_chw` 等）与新 net80211 的差异后回填 |

## 4. 下一轮（P2 第二步）建议

1. 在 `MtkMwx.cpp` 增加 `mtk_mwx_reg.h` 的包含与 `mwx_read/write/rmw`（只做 B1+B4 所需的少量寄存器）；
2. `attach()` 在 P1 net80211 初始化之后追加：BAR0 映射 → 读 `MT_HW_REV` 打印 → （若失败则保持 P1 行为并返回 false，确保可回滚）；
3. `sh tools/build.sh clean` → `deploy_usb.sh` → `auto_reboot.sh`，在 `p1_autocheck.sh` 增加一条“chip rev 日志”信号；
4. 通过后再逐段移植 B3/B7/B8。

## 5. 参考文件位置

- OpenBSD mwx：`.tmp/ref/openbsd-mwx/if_mwx.c`、`.tmp/ref/openbsd-mwx/if_mwxreg.h`
- 可对照的 kext HAL 范例：`.tmp/ref/itlwm-src/itlwm/hal_iwx/ItlIwx.cpp`（DMA/interrupt/task 的 kext 写法）
- P1 stub：`kext/AirportMtk7922/hal_mwx/MtkMwx.cpp`
