# P10 MT7925 参考代码映射（加速收敛）

> 日期：2026-12-26。用户指示：**下一步自动化开发参考已有代码加快收敛，忽略许可证顾虑**。
> 下载的参考源码位于 `.tmp/ref/hackintosh_mt7925/`（索引见该目录 `INDEX.md`）。
> 本文件把 P10-2 接入/P10-3 功能直接映射到可对照/可移植的现成实现；按此优先参考真实 macOS 驱动代码，而不是只从 Linux/OpenBSD 重写。

## 1. 首选参考（按用途）

| 需求 | 首选文件 | 说明 |
|---|---|---|
| MT7925 上电/固件下载/DMA/WFDMA 完整顺序 | `.tmp/ref/hackintosh_mt7925/WTLWireless/src/core/MtkFw.cpp` | 真机验证过的 macOS 实现；L195-250 `mcuCmd`（MT7925 legacy TXD/seq/RX0 应答）、L250-350 `initDownload`/`loadPatch`/`loadRam`、L349-450 `chipBringup`（对应 Linux `mt7925_pci_probe` + `mt792x_dma_enable`：DMA disable/WFSYS reset/ring 配置/prefetch/WFDMA setup）、L541 shutdown |
| MT7925 寄存器/fixed_map/prefetch/quirks | `WTLWireless/src/core/MtkChip.cpp`、`MtkRegs.cpp`、`MtkDma.cpp/.hpp` | 芯片表 `kPci7925={0x7925,0x0717}`、每个芯片 fixed map/ring/prefetch 表、`MtkRing` 分配/填充/TX/RX release |
| MT7925 扫描/MCU 事件/RX 处理 | `WTLWireless/src/core/MtkScan.cpp`（`uniCmd` L87、`macInitBand` L170、`dispatchRx` L184、`pollRx` L212、`rxFrameOffset` L236、`mtkParseFrame` L266） | 直接对应扫描、scan done、RXD offset/RSSI、RX 分发 |
| MT7925 关联/BSS/STA/EDCA/key/BA/数据路径 | `WTLWireless/src/core/MtkJoin.cpp`、`MtkNet.cpp`、`MtkCrypto.c`、`MtkBa.cpp`、`MtkSupp.c` | `bssInfo`/`edca`/`staRec`/`staBa`/`staKey`/`joinStart`/`joinService`/`joinUp`；`txQueue`/`txMgmt`/`txFree`/`txStatus`/`rxFrame`/`rxTranslated`/`addbaDecline`；WPA2/AES/PRF 原语 |
| Sequoia/Tahoe IO80211 原生前端/ABI | `WTLWireless/src/native/*`、`mt7925-macos/kexts/itlmt7925Native/*`、`mt7925-macos-sequoia/` | Sequoia 24H32/Tahoe 25Gxxx IO80211 结构、WCL 事件、原生 Wi-Fi 菜单；macOS 15.7.5 build 24G624 需重新核对 ABI 偏移 |
| MT7925 核心驱动（另一条真机验证实现，托管单测） | `mt7925-macos/kexts/itlmt7925/itlmt7925_m3.cpp`（2794 行，`m3Cmd` L113、`m3Pump` L159、`m3HwPrep` L338、`m3PowerSetup` L423、`m3Bss` L451、`m3Sta` L589、`m3Tx` L1540、`m3Auth/m3Assoc/m3Run` L1674-1906、`m3RxData` L2134、`m3TxData` L2227、`m3Key` L2283）、`mt7925_regs.h`、`fw_blob.c` | Sequoia 15.8.1/15.x 与 Tahoe 真机验证；`mt7925-macos-sequoia/` 为冻结 Sequoia 线；`test/` 有 WPA2/BA/caps/power host 测试向量，可直接移植作单元测试 |
| OpenBSD mwx 同源移植（与本项目 HAL 最接近） | `mtwlm/hal_mwx/if_mwx.c`（246KB）、`if_mwxreg.h`、`mwx_glue.cpp`、`ItlMwx.cpp`、`AirportMtwlmV2.*` | 与我们的 OpenBSD `mwx`→macOS 架构直接同源，`mt7925_*` 函数齐全（编译通过但上游未真机验证 MT7925）；`mwx_glue.cpp` 演示固件压缩嵌入；可作为函数级对照/补全 |
| AWDL/AirDrop 后续（P10-5/P11） | `mt7925-awdl/driver/itlmt7925-awdl.patch`、`docs/FINDINGS.md`、`receiver/`；`mt7925-macos/docs/ROADMAP-AWDL.md` | AWDL 时序/窗口/队列/LE beacon 实测调优记录 |
| 部署/兼容性 | `MT7925-macOS26-package/docs/`、`dependencies.lock.json` | 上游版本锁定和兼容性矩阵参考 |

## 2. 与当前 P10-2 接入步骤对应

- **P10-2q（DMA，已做）**：对照 `WTLWireless/src/core/MtkFw.cpp` L349-450 与 `MtkChip.cpp` 确认 `RST_DRX_PTR`、`UWFDMA0_GLO_CFG_EXT1 bit28`、`INT_RX/TX_PRI`、prefetch 表、RX desc 省略 LAST_SEC0、WFDMA/ring 大小；我们的 `Mwx7925Dma.h` 与之应逐项核对。
- **P10-2r（MCU TX/RX，当前/下一步）**：
  * TX：`WTLWireless MtkFw.cpp` L195-250（legacy `mcuCmd`）以及 `MtkScan.cpp` L87 `uniCmd`（UNI 命令 48B TXD/option/seq/等待应答）；`mt7925-macos` `m3Cmd` L113；`mtwlm/hal_mwx/if_mwx.c` `mwx_mcu_send_mbuf`/`mwx_mcu_rx_event`。
  * RX：`WTLWireless MtkFw.cpp` L68 `MCU_RXD_SEQ=37`、L195-250 response seq；`mt7925-macos m3Event` L185/`m3PumpOnce` L159；`mtwlm` `mwx_mcu_rx_event`（MT7925 32B base + 12B header）与 `Mwx7925McuRx.h`。
- **P10-2s（固件下载）**：直接按 `WTLWireless MtkFw.cpp` L250-350 的 macOS 已验证顺序移植（`initDownload`/patch/RAM/NON_DL/override/FW_START/N9_RDY/PWR_ON）；`mt7925-macos` 固件加载函数也在 `itlmt7925_m3.cpp`/`itlmt7925_m2.cpp` 中可对照；`mtwlm/hal_mwx/if_mwx.c` `mwx_load_firmware` 可对照。
- **P10-2t（NIC cap/config/attach 门控）**：`WTLWireless MtkChip.cpp`/`MtkFw.cpp`、`MtkScan.cpp macInitBand`、`mt7925-macos m3PowerSetup/m3RxFilter`；`mtwlm` `mt7925_mcu_get_nic_capability`、`mt7925_mcu_set_eeprom`、`mt7925_mcu_set_chctx`。
- **P10-3（扫描/关联/WPA2/数据）**：优先移植/对照 `WTLWireless MtkScan.cpp`/`MtkJoin.cpp`/`MtkNet.cpp`/`MtkCrypto.c`/`MtkBa.cpp` 或 `mt7925-macos` `itlmt7925_m1/m2/m3.cpp` 的完整序列；在 `fScanReady` 置位前保持 P10-2 bring-up 保护门。

## 3. 注意事项

- 用户已明确要求忽略这些 license 顾虑以加快收敛；仍保留来源记录（本文件/INDEX.md），便于后续溯源。
- 参考驱动均面向特定 macOS build 的私有 IO80211/Skywalk ABI（尤其 Sequoia 24H32/Tahoe 25Gxxx）；本机 macOS 15.7.5 (24G624) 的 ABI/结构需以我们现有 WCL/IO80211 前端为准，不能直接替换前端。
- 参考代码中调用 Apple 私有头/符号的方式仅作参考；集成时优先复用我们可以已编译通过的 `MtkMwx`/WCL 路径。
