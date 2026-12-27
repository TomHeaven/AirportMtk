# P10-2 MT7925 驱动接入：MtkMwx 路径映射与分步实施清单

> 日期：2026-12-26。状态：**静态分析/接入规划（本轮不改 kext 源码）**。
> 目的：把已完成并通过 host 单测的 Connac3 原语（`Mwx7925Reg.h`/`Mwx7925Dma.h`/`Mwx7925Txd.h`/`Mwx7925Txwi.h`/`Mwx7925Txp.h`/`Mwx7925Ring.h`/`Mwx7925Mcu.h`/`Mwx7925McuFrame.h`/`Mwx7925McuRx.h`/`Mwx7925Fw.h`/`Mwx7925FwPlan.h`/`Mwx7925FwLoad.h`/`Mwx7925Cap.h`/`Mwx7925Cfg.h`）接入 `kext/AirportMtk7922/hal_mwx/MtkMwx.cpp`，完成 P10-2 验收点（MT7925 识别、固件下载成功、MAC/固件版本正确），同时保证 MT7922/7921/7920/7902（Connac2）路径零回归。
>
> 参考：`.tmp/ref/openbsd-mwx/if_mwx.c`（MT7925 分支）、`.tmp/ref/openbsd-mwx/if_mwxreg.h`、`.tmp/ref/linux_mt7925_full/`（`mt7925_pci.c`/`mt7925_pci_mac.c`/`mt7925_pci_mcu.c`/`mt7925_mcu`/`mt792x_core.c`/`mt76-dma.c`/`mt76-mcu.c`）、`.tmp/ref/mt792x_core.c`。
> **2026-12-26 用户指示：下一步自动化开发参考已有代码加快收敛，忽略许可证顾虑。** 已下载的开源 MT7925 macOS 驱动及按步骤映射见 `docs/P10-REFERENCE-CODE-MAP.md` 与 `.tmp/ref/hackintosh_mt7925/INDEX.md`：优先对照 `WTLWireless/src/core/MtkFw.cpp`（固件/DMA/MCU 真机验证顺序）、`WTLWireless` 的 `MtkChip/MtkScan/MtkJoin/MtkNet/MtkCrypto/MtkBa`、`mt7925-macos`（含 `mt7925-macos-sequoia`）的 `itlmt7925_m1/m2/m3.cpp` 与 `test/`、`mtwlm/hal_mwx/if_mwx.c`。

## 0. 约束与验证基线

- **严格门控**：所有新行为只在 `fHwType == MWX_HW_MT7925` 分支执行；Connac2 分支保持现有常量、结构体与流程字节级不变。`MwxDmaLayout` 的 Connac2 默认值已与现网硬编码一致（TX data/MCU/FWDL = 256/256/16，RX data/MCU/event = 1024/256/16），改用 `dl.*Count` 不改变 MT7922 行为。
- **硬件验证只在 macOS 15（USB EFI）**：新 kext 改动先本地 host 测试 + `sh tools/build.sh clean` + `sh tools/build.sh sequoia-awdl`，合并到验证点后再 `MTK_DEPLOY_AWDL=1 sh tools/deploy_usb.sh` → `sh tools/auto_reboot.sh`。MT7922 每次部署前/后可做回归基线（当前 boot `5CC948B0…`、budget 737、`SUMMARY PASS`、`MtkHwType=MT7922`、`MtkFw=ok`、`MtkDmaRings=6`、`MtkNicCap ok`）。
- **当前 MT7925 实体硬件缺失**：P10-2 真机验证待硬件；本轮所有结论来自代码/参考对照与已有 host 单测。
- **重要风险**：现阶段 `MtkMwx` 尚无 MT7925 分支；一张 MT7925 卡会走到 Connac2 的寄存器/MCU/RX 逻辑（错误寄存器、错误 RXD 偏移）。因此各接入步骤必须以 `fHwType == MWX_HW_MT7925` 分支隔离，且在 P10-2 阶段保持 `fScanReady=false`（见 §4 阶段 5/6）防止 WCL 触发 Connac2 扫描/关联/数据路径。

## 1. 现有 bring-up 调用图（`MtkMwx.cpp`，行号为当前快照）

```
attach()                                                   L2472
├─ hwProbe(device)                                         L1947
│    BAR0 map / ASPM disable
│    预读 LPCTL/MISC/WFSYS_SW_RST_B/LPCR_HOST_BAND0
│    mcuFwPmctrl() L563 / mcuDrvPmctrl() L580（失败走 Connac2 恢复阶梯 L2034-2380）
│    读 MT_HW_CHIPID/REV/BOUND → fHwType=mwxDetectHwType() L2403
│    MT7925: EMI sleep-protect 写 MT_HW_EMI_CTL L2421-2425（P10-1d 已有）
├─ hwWfsysReset()                                          L604（P10-1d 已按 MT7925 选 MWX7925_WFSYS_SW_RST_B）
├─ hwIntMask() L622（HOST_INT_ENA=0, PCIE_MAC_INT_ENABLE=0xff）
├─ mwxDmaInit()                                            L870
│    dmaQueueAlloc()×6（L723；fDmaTx/fDmaTxMcu/fDmaTxFwdl/fDmaRx/fDmaRxMcu/fDmaRxFwdl）
│    disable WFDMA → hwWfsysReset → 重编程 ring regs → prefetch 表(dl) → GLO_CFG enable → intr mask
├─ mwxRxFill()                                             L822
│    rxFillDataQueue() L772 + rxFillQueue(fDmaRxFwdl) + (hasMcuWaRing ? rxFillQueue(fDmaRxMcu))
├─ regWrite(MT_SWDEF_MODE, MT_SWDEF_NORMAL_MODE)
├─ mwxLoadFirmware()                                       L13530
│    blobs: mwxFwPatchName/fwxFwRamName → uncompressFirmware → praw/fwraw
│    mcuSemCtrl(true) → patch 段（mcuInitDownload + mcuSendFirmware 4096）→ mcuStartPatch + mcuSemCtrl(false)
│    RAM regions（跳过 NON_DL，收集 override）→ mcuStartFirmware → regPoll N9_RDY 1500ms
├─ mcuGetNicCapability()                                   L6284
├─ mcuFwLog2Host(1) L6359 / mcuSetEeprom() L6367 / hwMacInit() L6805
├─ mcuSetDeepSleep(1) L6411
└─ 中断状态清零 quiesce → hwIntMask()
```

其它相关入口：
- `hwReinitFull()` L1276（唤醒/崩溃恢复，镜像 attach 流程）；`hwSuspend()` L1162 / `hwResume()` L1216；`mwxDmaResume()` L1076；`hwTeardown()` L1401。
- 轮询与传输：`mcuPollRing()` L5913、`mcuPollRx()` L6089、`mcuSendCmd()` L6101、`mcuWaitResp()` L6172、`mcuSendWait()` L6206、`mcuSemCtrl()` L6218、`mcuInitDownload()` L6232、`mcuSendFirmware()` L6246、`mcuStartPatch()` L6259、`mcuStartFirmware()` L6266、`mcuSendWaitStatusT()` L6889；`txRingSend()` L4628；`pollIrqAck()` L11345；`pollRx()` L11372；`rxPollDataRing()` L13245；`enable()` L3037 / `disable()` L3251。

## 2. 按子系统的差异与接入点

### 2.1 hwProbe / 寄存器访问

- 已完成（P10-1）：`regAddr()` L458 对 MT7925 走 `Mwx7925Reg.h` 的 fixed map（low_limit 0x200000）+ L1 remap（`MWX7925_HIF_REMAP_L1=0x155024`，L1 范围 0x18000000/0x70000000/0x7c000000 等）；`hwWfsysReset()` 已选 `MWX7925_WFSYS_SW_RST_B=0x7c000140`；`hwIntMask()`/`mtk_wfdma_intr_mask()` 已用 `MWX7925_INT_RX_DONE_ALL|TX_DONE_ALL|INT_MCU_CMD`。
- 待改：
  1. `hwProbe()` 预读与恢复阶梯仍使用 Connac2 `MT_WFSYS_SW_RST_B`（0x18000140，MT7925 上经 L1 访问到的是错误寄存器）与 0x18000000 TOP RGU/PCIe PM/FLR/CBTOP 等 Connac2 专用恢复步骤（L2034-2380）。MT7925 应改为 OpenBSD attach 的简洁路径：`mcuFwPmctrl()`/`mcuDrvPmctrl()`（LPCTL=0x7c060010 由 fixed map `0x7c060000→0x0e0000` 映射）→ 失败时最多做一次 `MWX7925_WFSYS_SW_RST_B` 脉冲重试；Connac2 多阶段恢复阶梯仅保留给非 MT7925（或作为最后手段且把寄存器换成 MT7925 的 `MWX7925_WFSYS_SW_RST_B`）。
  2. 保持 EMI sleep-protect 在 WFSYS reset 之前生效：当前 `hwProbe()` 末尾（L2421）写 EMI，attach 随后才 `hwWfsysReset()`，顺序满足；需确保 `hwProbe()` 失败分支不在 MT7925 上执行 Connac2 恢复寄存器。
  3. `pollIrqAck()` L11345 用 `MT_INT_MCU_CMD` 判断 MCU_CMD 位，需核对 MT7925 常量（`MWX7925_INT_MCU_CMD = 1<<29`）并分支；`MT_WFDMA0_HOST_INT_STA`/`MT_MCU_CMD` 地址在 MT7925 同为 0xd4200/0xd41f0（<0x200000 直接映射），但 bit 定义不同。

### 2.2 DMA ring 配置 / 填充 / 恢复

| 项 | 现网（Connac2） | MT7925（Linux `mt7925_pci.c` / `mt7925_mt7925.h` / OpenBSD） | 接入动作 |
|---|---|---|---|
| ring 数量 | `MWX_TX_RING_COUNT=256`、`MWX_TX_FWDL_COUNT=16`、`MWX_RX_RING_COUNT=1024`、`MWX_RX_MCU_RING_COUNT=256`、`dl.rxEventCount` | TX data 2048、TX MCU 256、TX FWDL 128、RX data 1536、RX event/MCU ring0 512；无 MCU-WA ring | `mwxDmaInit()` L870 用 `dl.txDataCount/txMcuCount/txFwdlCount/rxDataCount/rxEventCount`（`dl.rxEventCount` 已是）；`mwxDmaTeardown`/resume 不变即可（queue 已存 count）。Connac2 `dl` 默认值 = 现有常量，MT7922 零变化 |
| ring base | `MT_TX_DATA_RING_BASE=0xd4300`、`MT_TX_FWDL_RING_BASE=0xd4400`、`dl.txMcuRingBase`(17*0x10→0xd4410)、`dl.rxDataRingBase=0xd4520`、`dl.rxEventRingBase=0xd4500`、`dl.rxWaRingBase=0xd4540` | TX MCU 0xd43f0（`dl.txMcuRingBase` 已是）、FWDL 0xd4400、RX event 0xd4500、RX data 0xd4520；无 0xd4540 | `mwxDmaInit()` 现有 base 已用 `dl.txMcuRingBase`/`dl.rxDataRingBase`/`dl.rxEventRingBase`；`fDmaRxMcu` 仅在 `dl.hasMcuWaRing` 分配（MT7925 跳过）——检查 `hwReinitFull`/`mwxDmaTeardown` 对 `fDmaRxMcu` 空安全（已有 `hasMcuWaRing` 条件） |
| WFDMA 使能 | `MT_WFDMA0_RST_DTX_PTR=~0`、prefetch dl 表、GLO_CFG globits + TX/RX DMA_EN、DUMMY_CR bit1、HOST_INT_ENA、PCIE int 0xff | 额外：`RST_DRX_PTR` (0xd4280) 写 `~0`；`UWFDMA0_GLO_CFG_EXT1` (0x7c0242b4 via L1) 置 bit28；`WFDMA0_INT_RX_PRI`(0xd4298)=0x0f00；`INT_TX_PRI`(0xd429c)=0x7f00；prefetch RX0..3 depth4 / TX0..3 depth0x10 / TX15/16 depth4（`MwxDmaLayout` 已备） | `mwxDmaInit()` / `mwxDmaResume()` 在 TX/RX DMA_EN 后加 MT7925 分支（可直接按 `Mwx7925Dma.h` 的 `mwx7925DmaInitOps()` 21 步或至少补齐上述寄存器；两处保持一致） |
| RX 描述符 | `rxFillQueue` L749、`rxFillDataQueue` L772、`mcuPollRing` 回填 L~5960：`MT_DMA_CTL_SD_LEN0(len) | MT_DMA_CTL_LAST_SEC0` | Linux `mt76_dma_add_rx_buf` 不置 LAST_SEC0；OpenBSD `mwx_buf_fill` 仅 MT7925 不置 LAST_SEC0 | 三处 RX 描述符按 `fHwType==MWX_HW_MT7925` 省略 LAST_SEC0（等价 `mwx7925RingDescRx`）；TX 描述符（`txRingSend`）保持 LAST_SEC0 不变 |
| RX 缓冲 | MCU/EVENT 队列每槽 `MT_RX_BUF_SIZE=2048`；RX data 每槽 `MT_RX_DATA_BUF_SIZE=12288`（`fRxSlots`） | Linux `MT_RX_BUF_SIZE=2048`；MT7925 RX data ring 1536 槽 | event ring 512×2048=1MB 连续 `fRxBufFwdl` 可接受；RX data 分配 1536×12KB≈18MB，需关注内存压力/32 位 DMA mask（每块独立 12KB），P10-3 可评估改小或延迟分配；P10-2 bring-up 可先按 dl 分配 |
| DMA 复位 | `dmaQueueReset()` ctrl=DMA_DONE | 相同（`Mwx7925RingDescReset`） | 无需改 |

### 2.3 MCU 传输（发送 TXD / 接收 RXD / 响应匹配）

**发送 `mcuSendCmd()` L6101 差异（关键）**：
- TXD1 header format：现网 `MT_TXD1_LONG_FORMAT (1<<31) | MT_HDR_FORMAT_CMD (1<<16)`（Connac2 位定义）；**MT7925 要求 `MT7925_HDR_FORMAT_CMD = 1<<14`，无 LONG_FORMAT 位**（Linux `mt7925_mcu_fill_message`：`txd[1] = FIELD_PREP(MT_TXD1_HDR_FORMAT, MT_HDR_FORMAT_CMD)`；OpenBSD `mwx_mcu_send_mbuf`：`if hwtype==MT7925 val = MT7925_HDR_FORMAT_CMD`）。
- UNI `option`：现网固定 `MCU_CMD_UNI_EXT_ACK`；MT7925 需 `mwx7925McuUniOption(cmd)`：QUERY→`UNI_QUERY_ACK(0x3)`，否则 `UNI_EXT_ACK(0x7)`；`HIF_CTRL`/`CHIP_CONFIG` 清 ACK 位；`TESTMODE_CTRL/RX_STAT` 为 0x2/0x6（`Mwx7925Mcu.h:439`）。
- 其余字段（TXD0 `tot|TYPE_CMD|Q0`、UNI 48B/非 UNI 64B、`len = tot - 32`、`cid`、`pq_id`、`pkt_type=0xa0`、`seq`、`s2d_index=H2N`、`set_query`、`ext_cid`、`ext_cid_ack`）连接值与现网一致；可直接调用 `mwx7925McuFillUniTxd()` / `mwx7925McuFillTxd()`（`Mwx7925Mcu.h:460/482`）生成 TXD，再经 `txRingSend(&fDmaTxMcu, txd, txdLen, data, len)` 发送。
- `mcuSendFirmware()` L6246：FW_SCATTER 原始帧走 `fDmaTxFwdl`（无 TXD、wait=false）现逻辑可用；块长保持 4096。
- `txRingSend()` L4628：单一 16B 描述符（buf0 连续 hdr+data、len0、LAST_SEC0），与 Connac3 MCU raw TX 语义一致；MT7925 MCU 队列不使用 TXP（TXP 只用于数据队列 TXWI 64B 帧，P10-4 处理）。注意 `tot > 0x3fff` 拒绝；MCU 帧（≤4096+64）满足。

**接收 `mcuPollRing()` L5913 差异（关键）**：
- 现网固定 `MTK_MCU_RXD_SIZE=24`（Connac2 硬件 RXD 6 DW）+ 12B `mtk_mcu_rxd` → `hdrlen=36`。**MT7925 硬件 RXD 为 8 DW=32B**（`MWX7925_MCU_RXD_BASE_SIZE`），+12B → **`hdrlen=44`**（`MWX7925_MCU_RXD_FIXED_SIZE`；OpenBSD `MT7925_MCU_RXD_SIZE=8*4`）。需按 `fHwType` 取 `rxdBase`/`hdrlen`，用于：
  * `rxd` 指针（`buf + rxdBase`）、`fMcuDbgHdr`、`fMcuRespBuf`/`fMcuWaitRsp` 的 payload 偏移（`buf + hdrlen`）；
  * 事件长度条件（Connac2 `plen >= 36`；MT7925 一般事件 ≥44，但 **patch sem/finish 响应只需 ≥41**，`Mwx7925McuRx.h` `MWX7925_MCU_RX_MIN_ROUTE_BYTES=41`，patch 结果字节/`ext_eid` 在 offset 40；`Mwx7925McuParseResponse` 已封装所有长度/seq/cid/status 规则）；
  * `fMcuWaitInt` 的 patch 结果字节：MT7925 在 `buf[40]`（= `hdrlen-4`，若 `hdrlen=44` 则与现网 `hdrlen-4` 公式兼容，但对 plen 41..43 的短包当前 `plen >= hdrlen` 判定会漏掉，需要改用 `Mwx7925McuRx` 的 41B 规则）。
- RXD0 pkt_type/pkt_flag 位定义与 Connac2 相同（bits31..27 / bits19..16，见 `Mwx7925Rxd.h:117-127` 与 Linux `MT_RXD0_*`）；`PKT_TYPE_RX_EVENT`(7)/`PKT_TYPE_NORMAL_MCU`(flag=1)/TXS(0)/TXFREE(6) 枚举在 Linux MT7925 `mt7925_mac.c:1500-1545` 仍沿用 ✓。`mcuPollRing` 可按同一 ptype 分发，但 MT7925 `PKT_TYPE_RX_EVENT` 路径需用 44B 偏移解析 RXD header 并可路由 unsolicited（option BIT(2)=0x4；`MWX7925_MCU_UNI_CMD_UNSOLICITED_EVENT`）。
- **推荐用 `Mwx7925McuRx.h` 替代 MT7925 分支中的 `mint` 启发式**：
  * `mwx7925McuRxClassify()`：41B 路由/unsolicited/isResult/payload 偏移（44）；
  * `mwx7925McuParseResponse(pendingCmd, seq, buf, plen, false, &out)`：seq 匹配（不符 EAGAIN）、patch 类（0x10/0x07）最小 41B 返回 `patchRet=buf[40]`、UNI 状态类（DEV_INFO/BSS/STA/OFFLOAD/SUSPEND/NAN，需 52B）检查 `cid==cmd&0xff` 并映射 status（0 成功、0xc0000001→ENOLINK、其它→EREMOTEIO）、其他 ≥44B；
  * 与现网等待表对接：seq 命中时 `fMcuWaitInt[seq]` 填入 patchRet 或（UNI 状态）status；`fMcuWaitRsp[seq]` 从 `hdrlen=44` 起拷贝（`mcuSendWaitStatusT` 从 payload[4..7] 读 status，正对应 uni_event 的 status 字段）；`fMcuWaitDone[seq]=1`；EAGAIN 不唤醒；解析错误不应误唤醒（或记录等待错误，超时返回）。
  * `MTK_MCU_RXD_SIZE` 宏保留给 Connac2，MT7925 用 `MWX7925_MCU_RXD_BASE_SIZE`/`MWX7925_MCU_RXD_FIXED_SIZE`，不要修改 Connac2 宏。
- `mcuPollRx()` L6089 已按 `dl.hasMcuWaRing` 决定是否 poll fDmaRxMcu；MT7925 `hasMcuWaRing=false`，只 poll `fDmaRxFwdl`（ring0，0xd4500，512 槽），与 Linux `mt7925_dma_layout.rx_mcu = ring0` / OpenBSD（仅 `sc_rxfwdlq`）一致。
- `mcuWaitResp()` L6172：沿用 3000ms 轮询、mcuPollRx/pollIrqAck、超时 crash 逻辑；P10-2 需确保 patch sem（41B）能唤醒；`mcuSemCtrl()` L6218 对 MT7925 需按 `PATCH_IS_DL=1`（提前成功跳过 patch 但继续 RAM）/`PATCH_NOT_DL_SEM_SUCCESS=2`/其它 EAGAIN、释放须 `PATCH_REL_SEM_SUCCESS=3` 处理（现网 get 分支 `sem==1` 返回 -1 会被 `mwxLoadFirmware` 当失败，需 MT7925 分支单独处理）。

### 2.4 `mwxLoadFirmware()` L13530

- 现网通用加载器的问题（针对 MT7925）：
  1. 未执行 Linux `mt792x_load_firmware()` 开头的 `mt76_connac_mcu_restart`（`NIC_POWER_CTRL=0x04 payload {1,0,0,0}`，wait_resp=false）与 `MT_TOP_MISC2_FW_PWR_ON` 轮询（1000ms，超时仅告警继续）。
  2. `mcuInitDownload()` L6232 只把 `0x200000/0x900000` 映射 `PATCH_START_REQ(0x05)`；**MT7925 新增 `0xe0002800`（真实 patch sec1 地址）也必须是 `PATCH_START_REQ`**（`mwx7925FwIsPatchStartAddr`/`mwx7925FwInitDownloadCmd`；Linux/OpenBSD 实际 patch 数据：sec0 0x900000 len 39552 offs 224，sec1 0xe0002800 len 148416 offs 39776，secKeyIdx 0x01000000）。
  3. `mcuSemCtrl(true)` 对 `PATCH_IS_DL(1)` 返回 -1，现网 `if (rv != 0) goto done` 会失败；Linux 语义是提前成功并跳过 patch 段/`PATCH_FINISH`/`SEM_RELEASE`，随后继续 RAM 下载。
  4. patch 响应短包（41..43B）当前接收解析会漏（§2.3）。
  5. patch/RAM 结构体/校验/模式/位置可使用已测的 `Mwx7925Fw.h`（`mwx7925FwParsePatchHdr`/`ValidatePatch`/`PatchSecParse`/`PatchDataMode`/`ParseTrailer`/`ValidateRam`/`RamRegion`/`RamDlMode`/`RamStartParams`/`FillInitDownloadReq`/`FillStartReq`/`FillPatchFinishReq`/`FillPatchSemReq`）与 `Mwx7925FwPlan.h`/`Mwx7925FwLoad.h`（真实固件 324 ops：patch 2 sec 47 scatter、RAM 4 非 NON_DL region 267 scatter、FW_START override 0x90d000；`mode=full frames=325 wait=10 raw=314`、`mode=is_dl frames=274 wait=6 raw=267`）。
- 接入建议（MT7925 分支，最小改动、可复用已测语义）：
  1. blob 选择已由 `mwxFwPatchName/RamName(MT7925)` 正确返回 `WIFI_MT7925_PATCH_MCU_1_1_hdr.bin` / `WIFI_RAM_CODE_MT7925_1_1.bin`，embedded 10/10；`uncompressFirmware` 复用。
  2. 发送 `NIC_POWER_CTRL` 非 UNI（用 MT7925 TXD 分支的 `mcuSendCmd`，不需要等待响应；注意清 `fMcuWaitCmd[seq]` 或新增 `mcuSendNoWait`），随后 `regPoll(MT_CONN_ON_MISC, MT_TOP_MISC2_FW_PWR_ON, MT_TOP_MISC2_FW_PWR_ON, 1000)`，超时仅记录不失败（OpenBSD/Linux 语句）。注意 `MT_CONN_ON_MISC` 0x7c0600f0 在 MT7925 fixed map（0x7c060000→0x0e0000）可访问，`MT_TOP_MISC2_FW_PWR_ON` 位值需对照 MT7925 常量（`Mwx7925Fw.h`/Linux）。
  3. 用 `mwx7925FwValidatePatch` / `mwx7925FwPatchSecParse` 遍历 patch 段：发送 `mwx7925FwInitDownloadCmd(sec.addr)`（payload `{addr,len,mode}` 12B，`mode=mwx7925FwPatchDataMode(secKeyIdx)`），`mcuSendFirmware(patch+sec.offs, sec.len, 4096)`；之后 `PATCH_FINISH_REQ`（4B 0）与 `PATCH_SEM_CONTROL` op=0；释放结果字节必须为 3。PATCH_IS_DL=1 时记录并跳到 RAM。
  4. RAM 用 `mwx7925FwValidateRam`/`RamRegion`/`RamDlMode`/`RamStartParams`：跳过 NON_DL，逐 region init-download + 4096 分块；`FW_START_REQ` payload `{option, addr}`；`regPoll(MT_CONN_ON_MISC, MT_TOP_MISC2_FW_N9_RDY, ..., 1500)`，超时失败 EIO/ETIMEDOUT（与现网一致）。
  5. 固件版本：MT7925 真实 RAM trailer `fwVer="____000000"`、`buildDate="20261126113102"`；现网已有 placeholder 处理会回退 `buildDate` 到 `fFwVer`，`fFwBuild` 同步设置 `MtkFwBuild`，保留即可；`MtkFwVerRaw` 可显示原始 `____000000`。
  6. 可在 P10-2 直接使用同步 helper（`mcuSendWait`/`mcuSendFirmware`）实现上述序列；`Mwx7925FwLoad` 状态机作为离线验证过的行为参考（若后续改为异步/中断驱动可直接切换）。若同步实现，需给 `Mwx7925McuRx` 响应的 `val`/status 语义写清：`mcuSemCtrl` MT7925 分支返回 1/2/3 原始字节，patch sem status 由调用者判断。
  7. `mwxLoadFirmware` 的 `fPmHandshakeFailed` 恢复段（L13552+）保留给 MT7922；MT7925 换用上述 restart/pwr-on 流程；`MtkFw` 失败 step 字符串沿用以便真机诊断。

### 2.5 NIC capability / 后续 MCU 配置 / MAC 初始化

- `mcuGetNicCapability()` L6284：现网用 Connac2 `MCU_CE_CMD_GET_NIC_CAPAB`（0x00040016? 见常量）和 32-bit TLV（len 不含 header）。MT7925 必须分支：
  * 请求：UNI `CHIP_CONFIG` (`MWX7925_MCU_UNI_CMD_CHIP_CONFIG = 0x2000e`)，8B payload 由 `mwx7925CapFillNicCapaReq()` 生成（`rsv[4]` + tag=3/`NIC_CAPA` + len=4）。
  * 等待响应（UNI 非状态类，payload 在 44B RXD 之后，`mwx7925McuParseResponse` 通用 OK）。
  * 解析：`mwx7925ParseNicCap(fMcuRespBuf, fMcuRespLen, &cap)`（4B `n_element` 头 + 16-bit tag/len TLV，len 含 4B 头）；把 `cap.macAddr` 写入 `fRealMac`/`fHaveMac`，`cap.nss`→`fNicNss`，`cap.hwPath`→`fNicHwPath`，可记录 `chipCap/emlCap/tlvCount/truncated`；`MtkMac`/`MtkNicCap` 属性沿用现有格式；`fMcuRespBuf` 当前 512B 需确认响应 TLV 总长（真实 n≈22，通常 <512；必要时扩为 1024）。
  * `mwx7925NicCapAntennaMask()` 可用于天线掩码；6GHz 在 P10-2 不启用（`has6g` 仅记录）。
- `mcuFwLog2Host(ctrl)` L6359：MT7925 改为 UNI `WSYS_CONFIG`（`MWX7925_MCU_UNI_CMD_WSYS_CONFIG=0x2000b`）+ 12B `mwx7925CfgBuildFwLog2Host(dst,cap,ctrl,interval=0)`，按 Linux wait_resp=true（或 OpenBSD 无等待，建议等待并检查响应）。
- `mcuSetEeprom()` L6367：MT7925 改为 UNI `EFUSE_CTRL`（`MWX7925_MCU_UNI_CMD_EFUSE_CTRL=0x2002d`）+ 12B 请求 `{rsv[4], tag=LE16(2=UNI_EFUSE_BUFFER_MODE), len=LE16(8), buffer_mode=EE_MODE_EFUSE, format=EE_FORMAT_WHOLE, buf_len=LE16(0)}`（OpenBSD `mt7925_mcu_set_eeprom`/Linux L1778）；当前 `Mwx7925Cfg.h` 尚无该 builder，需要在接入前补 `mwx7925CfgBuildEepromMode()`（host test 同轮或提前小步）。
- `hwMacInit()` L6805 及 attach 尾部 Connac2 初始化：
  * `MT_MDP_DCR0/1` 地址在 MT7925 不同：`MWX7925_MDP_DCR0=0x820cc800`、`MWX7925_MDP_DCR1=0x820cc804`（现网 `MT_MDP_DCR0=0x820cd000` 在 MT7925 上会落到其他块）；`mtk_wtbl_update` 应用 `MWX7925_WTBL_UPDATE=0x820d4380` 与 mask/ADM bit（OpenBSD `mwx_mac_wtbl_update`）；`macInitBand()` 内寄存器（TMAC/RMAC/MIB/DMA DCR 等）多需按 MT7925 映射核对；`mcuSetRtsThreshold` MT7925 为 `BAND_CONFIG` tag8（`Mwx7925CfgBuildRtsThresh`），不是 Connac2 `PROTECT_CTRL`；basic rates 表流程不同（OpenBSD `mt7925_mac_init_basic_rates` 用 WTBL ITCR/ITDR `MT_WTBL_SPE_IDX_SEL`）。
  * **P10-2 最小范围**：MT7925 分支在 attach 中跳过 `hwMacInit`/`mcuSetDeepSleep`/`mcuSetMacEnable`/`mcuSetChannelDomain`/`mcuSetRateTxpower`/`mcuUniAddDev`/`mcuSetEdca`/`rfcr` 等 Connac2 配置，保持 `fScanReady=false`；仅做 firmware + NIC cap + fwlog + eeprom（eeprom 若失败仅告警或失败可按 OpenBSD init_hardware 要求决定；建议 P10-2 记录属性）。P10-3 再按 `Mwx7925Cfg.h`/`Mwx7925Chan.h`/`Mwx7925Rec.h`/`Mwx7925Sta.h` 实现完整前置初始化（dev info active、rxfilter、channel domain、radio enable 等）。
  * `Mwx7925Cfg.h` 已有 builders：chip config 字符串（deep sleep `KeepFullPwr %d`）、fwlog、rts thresh、radio enable、dev info active、rx filter；`Mwx7925Chan.h` 有 channel domain + BSS chctx；`Mwx7925Rec.h`/`Mwx7925Sta.h` 有 BSS/STA/WTBL TLV；`Mwx7925Cap.h` 有 NIC cap 请求/解析。需要补的仅 eeprom mode builder 等少量。

### 2.6 enable/disable/轮询/睡眠唤醒/崩溃恢复（P10-2 保护门）

- `enable()` L3037：WCL 分支仅在 `fFwLoaded && fScanReady` 时置 `IFF_RUNNING` 并通知 DRIVER_READY，否则清 `IFF_UP|IFF_RUNNING` 通知 DRIVER_STOPPED；MT7925 保持 `fScanReady=false` 时不会进入扫描/关联/`mcuSetMacEnable`/`mcuUniAddDev`/EDCA（这些在 `wclMacSync` 分支 L~3110 只在 `fFwLoaded && !fSuspended` 调用——注意：即便 `fScanReady=false`，若上层 MAC 与默认不同触发 `wclMacSync`，仍会调用 Connac2 `mcuSetMacEnable/mcuUniAddDev/mcuSetEdca`；P10-2 必须在 `enable()` 中对该分支加 `fHwType != MWX_HW_MT7925` 门控，或让 `wclMacSync` 跳过）。`fSuspended` 恢复分支在 MT7925 下应跳过或走 MT7925 分支（`hwReinitFull` 需补 MT7925；P10-2 初始 `fSuspended=0` 且无睡眠测试可先门控）。
- `disable()` L3251：若 enable 清掉了 `IFF_UP`，disable 会提前返回；若运行中调用，会走 `mcuHwScanCancel`/DEAUTH/`hwSuspend`（Connac2 MCU 命令）——MT7925 P10-2 应门控：直接走安全路径（清 flag、通知 STOPPED、跳过 Connac2 命令/睡眠）。
- `pollRx()` L11372：顶部仅检查 `fFwLoaded && fDmaInited`；后续包含大量 Connac2 寄存器/实验/自愈（`fMacInited` 为 false 可避开部分；`fDmasdState/fArbAcState/fGloState/fRegWrState` 默认 false；但后续仍有 `mcuHwScan`/scan 状态机、`rxPollDataRing()` 等 Connac2 RXD 处理）。MT7925 P10-2 应在 `pollRx()` 入口加 `if (fHwType == MWX_HW_MT7925 && !fMt7925DataPathReady) { (void)mcuPollRx(); pollIrqAck(); return 0; }`（或直接 return 0），避免 Connac2 RX/scan 逻辑触碰 MT7925。`fMt7925DataPathReady` 在 P10-3 才置位。
- `hwSuspend()` L1162 / `hwResume()` L1216 / `hwReinitFull()` L1276：P10-2 门控 MT7925（如 `hwSuspend` 返回 0 不执行 Connac2 HIF/deep sleep；`hwResume` 对 MT7925 走 `hwReinitFull` 的 MT7925 版本或直接失败；`hwReinitFull` 用共享的 MT7925 bring-up helper）。`mwxDmaResume()` 若被调用需包含 MT7925 WFDMA 额外寄存器及无 LAST RX 回填。
- `crashRecoveryThread/serviceCrashRecovery` L7438/7454、`bgscan`/`scanStartAsync`：MT7925 在 `fScanReady=false` 时不应触发扫描；仍建议对 MT7925 的 `mcuHwScan*`/`mwxAuthTest` 等入口加保护，避免真机 P10-2 测试时被上层意外调用。

## 3. 建议分步实施（每步可本地验证；仅在需要的真机点部署+重启）

1. **P10-2q（kext 源改动 1/N，无部署）**：DMA 环计数取 `dl.*Count`（Connac2 数值不变）；`mwxDmaInit`/`mwxDmaResume` 加 MT7925 WFDMA 额外寄存器（`RST_DRX_PTR`、`UWFDMA0_GLO_CFG_EXT1` bit28、`INT_RX/TX_PRI`；或复用 `mwx7925DmaInitOps`）+ 保持 `MtkDmaRings` 5/6 语义；RX 回填三处对 MT7925 省略 LAST_SEC0。host 测试 + 双构建。MT7922 路径应完全等价（可用 host dmalayout 测试与代码 diff 双确认）。
2. **P10-2r（kext 源改动 2/N）**：`mcuSendCmd` MT7925 TXD 分支（`mwx7925McuFillUniTxd/FillTxd` + `mwx7925McuUniOption`，seq/等待表不变）；`mcuPollRing` RXD 分支（`rxdBase=32`、`hdrlen=44`、`Mwx7925McuRx` 解析/41B patch 规则/UNI 事件）；`mcuSemCtrl` MT7925 结果处理；`pollIrqAck` 中断位分支。host 测试 + 双构建。
3. **P10-2s（kext 源改动 3/N）**：`mwxLoadFirmware` MT7925 分支（restart/PWR_ON、patch/RAM 经 `Mwx7925Fw.h` 解析、`mwx7925FwInitDownloadCmd` 含 `0xe0002800`、PATCH_IS_DL/SEM_RELEASE 结果、NON_DL/override/FW_START、N9_RDY、fFwVer/MtkFwBuild）；可先补 `Mwx7925Cfg.h` eeprom builder host 单测。
4. **P10-2t（kext 源改动 4/N）**：`mcuGetNicCapability` MT7925（UNI CHIP_CONFIG + `Mwx7925Cap.h`）；`mcuFwLog2Host`/`mcuSetEeprom` MT7925；attach 中 MT7925 跳过 Connac2 配置/`hwMacInit`，保持 `fScanReady=false`；`enable`/`disable`/`pollRx`/`hwSuspend`/`hwResume`/`hwReinitFull`/`hwProbe` MT7925 保护门；新增 `fMt7925BringupOnly` 等状态与属性（`MtkFwSel`/`MtkFw`/`MtkFwVer`/`MtkNicCap`/`MtkMac` 已兼容）。
5. **验证点 A（MT7922 回归，真机）**：完成上述批改后 `clean` + `sequoia-awdl` 构建 → `MTK_DEPLOY_AWDL=1 deploy_usb.sh` → `auto_reboot.sh`（消耗 1 次配额）→ 下一轮自动检查 + MT7922 基准属性/扫描/关联回归（`SUMMARY PASS`, `MtkHwType=MT7922`, `MtkFw=ok`, `MtkFwVer/Build` 不变, `MtkDmaCfg/Rings` 不变, `MtkNicCap ok`, ping/DHCP/soak 等）确认零回归。若发现 MT7922 行为差异立即回退/修正。
6. **验证点 B（MT7925 真机，待硬件）**：同构建（无需再改）插 MT7925 卡 → `deploy_usb.sh` + `auto_reboot.sh` → 自动检查应看到 `MtkHwType=MT7925`、`MtkFwSel=WIFI_MT7925_PATCH_MCU_1_1_hdr.bin`、`MtkFw=ok`、`MtkFwVer=20261126113102`（或 build date）、`MtkFwBuild=20261126113102`、`MtkNicCap ok (n=.. nss=2 path=..)`、`MtkMac` 有效 MAC、`MtkDmaRings=5`、无 panic；失败时按 `MtkFw` step（`sem-get/patch-dl/patch-send/patch-start/sem-release/fw-dl/fw-send/fw-start/fw-ready-timeout` 等）和 `MtkHwProbeDiag`/`MtkDma*` 属性定位迭代。
7. 后续 P10-3：按 `Mwx7925Cfg.h`/`Mwx7925Chan.h`/`Mwx7925Rec.h`/`Mwx7925Sta.h` 实现完整 pre-init（dev info active、rxfilter、channel domain、radio enable、rate txpower、MAC init/basic rates）、hw scan/scan-done（`Mwx7925Mcu.h`、`Mwx7925McuRx.h`）；P10-4：TXWI+TXD/TXP（`Mwx7925Txwi.h`/`Mwx7925Txp.h`）、RXD 组解析（`Mwx7925Rxd.h`）、TXS/TXFREE、BA/CCMP、睡眠/唤醒。

## 4. 回归与风险清单

- MT7922 零回归：所有分支 gated by `fHwType == MWX_HW_MT7925`；不要改 Connac2 常量/宏；`MwxDmaLayout` Connac2 字段保持现有数值（`mwx_dmalayout_test` 已 pin）；每次部署后跑 MT7922 基准检查。
- 寄存器误触风险：`regAddr()` 对 MT7925 未映射地址返回 0 且记录日志；接入前用 grep 审计 attach/poll 路径里所有直接 `regRead/Write` 常量，确保 MT7925 分支不走 Connac2 专有地址（尤其 `hwProbe` 恢复阶梯、`hwMacInit/macInitBand`、`pollRx` 自愈寄存器、`hwSuspend/hwResume`）。
- MCU 传输风险：TXD1 bit14 vs Connac2 bit16/bit31 差异、UNI option ACK 位差异、RXD 32B vs 24B base（44B vs 36B prefix）、patch 响应 41B 短包、PATCH_IS_DL 提前成功语义、`mcuSendWaitStatusT` 状态偏移（payload[4..7] 对 uni_event 正确）、`fMcuWaitRsp` 12B 限制、`fMcuRespBuf` 512B 对 NIC cap 是否足够（实测/必要时增大）。
- DMA 风险：MT7925 ring 计数大（TX data 2048 / RX data 1536 / RX event 512）、RX 描述符必须省略 LAST_SEC0（Linux/OpenBSD 明确）、WFDMA 额外寄存器与 prefetch 表、RX data 缓冲内存（1536×12KB≈18MB）与 32-bit DMA mask；`txRingSend` 一次只发一块连续缓冲（MCU 帧够用），数据帧 TXWI+TXP 64B 是 P10-4 独立路径，勿混用。
- WCL/上层触发风险：attach 后 airportd 可能调用 enable/scan/join/disable/sleep；P10-2 bring-up-only 必须把 `fScanReady` 保持 false 并在 enable/disable/pollRx/hwSuspend/hwResume/hwReinitFull 加 MT7925 保护门，避免调用未实现的 Connac2 扫描/关联/密钥/数据路径。
- 固件/版本兼容：真实 MT7925 固件 pair 已嵌入（patch 188192B SHA256 `c880a125…`；RAM 1391224B SHA256 `968a7607…`，buildDate `20261126113102`，fwVer `____000000`）；加载成功标志/属性应继续用 `MtkFw`/`MtkFwVer`/`MtkFwBuild`/`MtkFwSel`，便于自动检查识别。
