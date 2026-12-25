# MT7922 ~3ms/PPDU 延迟问题：根因与正确解决方案（权威版）

> 状态：**已解决并真机验证**（2026-12-24 23:29；修复后持续稳定，`MtkRtsThresh fixes=0`）。
> 相关记录：[PERFORMANCE.md §5.7/§5.8](PERFORMANCE.md)、[P7-SPEED-OPTIMIZATION.md](P7-SPEED-OPTIMIZATION.md)、[TODO.md](TODO.md) Task 1。
> 修复前：TXS `tx_delay=105–107`（1 unit ≈ 32µs，约 3.4ms/PPDU）、ping en3 ~6.0ms（en2 ~1.9ms）。
> 修复后：TXS `tx_delay=3–4`（≈0.1ms）、ping en3 2.6–2.9ms、0% loss；`MtkRtsThresh fixes=0`。

## 1. 现象与错误旧结论

- 所有上行帧（TCP ACK/ICMP）每个 PPDU 前固定等待约 3.4ms；TX A-MPDU BA 只能按 PPDU 摊薄，无法消除单 PPDU 等待，导致 en3 ping 明显高于 Intel en2、下载 ACK 排队。
- 早期排查（用 mt7915/mt792x 偏移读写 TMAC/AGG/ARB）得到“寄存器读回全 0、写入无效 → 固件/MAC 固有行为”的结论是**错误的**：MT7922/MT7961 实际使用 **mt7916 偏移布局**。所有基于旧偏移的“已排除 TMAC/AGG/ARB”记录仅保留为历史排查过程，不再代表结论。

## 2. 三层根因（全部可修复）

### ① MT7922 TMAC/AGG/ARB 使用 mt7916 偏移，而非 mt7915/mt792x 偏移

旧偏移（0x4090/0x4094/0x40a4/0x40f4/0x409c/0x41e0、0x3080/0x2084/0x2098 等）在 MT7922 上读写全 0/无效。经 BN0 LMAC 0x820e 寄存器扫描与 MTRD/MTRB/MTRW 实证，正确布局：

| 模块 | 寄存器 | 偏移 | 备注 |
|---|---|---|---|
| TMAC | CDTR | `0x40c8` | 默认 `0x006001ce` |
| TMAC | ODTR | `0x40cc` | 默认 `0x00380078`，控制 TX 前等待 |
| TMAC | ATCR | `0x400c` | 默认 `0x00f00001` |
| TMAC | TRCR0 | `0x4010` | 默认 `0x82783c82` |
| TMAC | ICR0 | `0x4014` | EIFS/RIFS/SIFS/slot |
| TMAC | ICR1 | `0x4018` | 2.4GHz EIFS_CCK（`0x13a=314`） |
| TMAC | TFCR0 | `0x40e4` | 默认 `0x9240fff8` |
| TMAC | CTCR0 | `0x4114` | 默认 `0x00060000` |
| AGG | PCR0/PCR1 | `0x2040` / `0x2044` | 每 band 两组；PCR1 为 RTS/protection 阈值 |
| AGG | AWSCR0 | `0x2030..` | |
| AGG | ACR0 / ACR4 | `0x2054` / `0x205c` | ACR0 含 CFEND rate |
| AGG | MRCR | `0x2068` | 默认 `0x04001f40`（清 0 会 TX 停滞） |
| AGG | ATCR1 / ATCR3 | `0x21a4` / `0x21a8` | |
| ARB | ARB_SCR | `0x3000` | 默认 `0xf0007000`（置 TX/RX_DISABLE 会停滞） |
| ARB | ARB_DRNGR0 | `0x31e0..` | |
| ARB | ARB_AC_MODE | `0x315c` | 必须保持 0（写 `0xffff` 会 TX 停滞） |

- 本驱动 `MT_BAND_ADDR(_band, ofs) = 0x820f0000 - _band*(0x820f0000-0x820e0000) + ofs`，因此 `band=1` 映射到活动窗口 `0x820e....`（`MtkMacTmg1` 可见真实值），`band=0` 别名 `0x820f....` 读回 0；驱动初始化/重写同时遍历两 band 以覆盖。
- 代码：`kext/AirportMtk7922/hal_mwx/mtk_mwx_reg.h` 的 TMAC/AGG/ARB 宏、`macSetTiming()`/`macSetSlot()`、`MtkRegDump` 已全部改用上述偏移。

### ② ODTR 默认值导致约 1ms 等待

- `ODTR(0x40cc)` 默认 `0x00380078`（high16=0x38）→ `tx_delay≈107`。
- Linux 规范值（`mt792x_mac_set_timeing`）：`ofdm = (60 << 16) | 28 = 0x001c003c`（PLCP=60, CCA=28）；写入后 `tx_delay` **107→74**、ping 6.0→5.0ms。
- 注意：high16 每 -1 ≈ tx_delay -1 unit；high16 ≤0x0c 或 low16=0 会使 TX 停滞（MTRW 8s 自动回退可恢复）；CDTR 规范值 `(231 << 16)|48 = 0x003000e7`（默认 0x006001ce 对 OFDM 无影响）。
- 同时写入规范 TMAC 时序：5GHz `ICR0 = 0x090a0854`（EIFS=84、RIFS=2、SIFS=10、slot=9）、`ICR1=0`；2.4GHz `ICR1=0x0000013a`（EIFS_CCK=314）、`ICR0=0x140a084e`（EIFS=78、RIFS=2、SIFS=10、slot=20）；`ACR0` 的 CFEND rate 保持 `MT_CFEND_RATE_DEFAULT`（`0x49`，acr=`0x004b0049`）。

### ③ AGG PCR1 复位值 0x1 导致剩余 ~2.3ms 等待（最终关键）

- `AGG PCR1 (0x820e2044)` 编码为 `(RTS0_NUM_THRES << 23) | RTS0_LEN_THRES`；boot 后固件默认 **`0x00000001`**（pkt_thresh=0、len_thresh=1，RTS 阈值未初始化），造成剩余 ~2.3ms/PPDU 前等待。
- Linux `mt7921_mac_init()` 通过 `MCU_EXT_CMD(PROTECT_CTRL)=0x00003eed` 发送：
  ```
  prot_idx=1, band=0, len_thresh=0x92b, pkt_thresh=2
  ```
  正确寄存器编码为 **`0x0100092b`**（`pkt_thresh=2 << 23` | `0x92b`）。
- 实测验证：`0x00000001`/`0x0000092b`/`0x01000000` 等仍 txdel 73–75、ping 4.9–5.3ms；**`0x0100092b`** → txdel **3–4**、ping **2.7–2.9ms**。
- **关键坑：必须直接写寄存器并多次重写**。`hwMacInit()`/`assocSetup()` 的 MCU `PROTECT_CTRL` 命令即使返回 rv=0，boot 后 PCR1 仍常被 `mcuSetMacEnable`/`CHANNEL_SWITCH`/STA_REC 等流程复位回 1。最终修复为 `macApplyRtsThresh()` 直接写两 band 的 `MT_AGG_PCR0(b,1)=0x0100092b`，调用点：
  1. `macSetTiming()`（每次成功 `CHANNEL_SWITCH` 后）
  2. `assocSetup()`（`mcuStaUpdate` 成功后）
  3. `handleNewState()` S_RUN（chanctx/EDCA/STA_REC 更新后）
  4. `enable()` 成功 `hwResume()` 后
  5. `pollRx()` **2s 自愈 watchdog**：`fMacInited && fFwLoaded && !fMcuCoredump` 时检查 PCR1，若 != `0x0100092b` 立即重写并上报 `MtkRtsThresh="watchdog old=.. now=.. fixes=N"`；当 MTRW 实验正针对 PCR1 时跳过。
- 另有 `hwMacInit()` 里 `mcuSetRtsThreshold(0x92b, 2)` + 直接写回退；上报 `MtkProtectCtrl="ok rv=0 pcr1=0100092b"`。

## 3. 真机验收（2026-12-24 23:29 起）

- `MtkProtectCtrl="ok rv=0 pcr1=0100092b"`
- `MtkRtsThresh="run b0=00000000 b1=0100092b fixes=0"`（长期稳定；b0 是未活动别名窗口）
- `MtkHwTiming="txs[... txdel=3 raw=42008509]"` / burst `MTBX4` txdel 3–4（修复前 105–107）
- `MtkRegDump pcr0b=0100092b acr=004b0049 arb=f0007000`
- ping en3 20 包：min/avg/max **1.910/2.789/3.489ms**，后续三轮 avg 2.767/2.813/2.645ms；同 boot en2 avg 1.881ms；0% loss
- 重连（power toggle）与 power-resume 后 PCR1/时序/延迟保持（`MtkPmResume drv=0 dma=0 hif=60 reinit=0`、`MtkRatePwr=ok`、`MtkRtsThresh fixes=0`）
- 当前 boot 复核（2026-12-25 07:24）：`MtkHwTiming txdel=4`、`MtkRtsThresh="run b0=00000000 b1=0100092b fixes=0"`；ping en3 10 包 0% loss min/avg/max **2.380/2.862/4.751ms**（en2 1.369/1.720/2.458ms）
- 吞吐：3-run bench en3 21–34MB/s（`pcr1_recovered` 中位 26.04MB/s，ratio 1.205；`post_ccmp_verify` 24.06 vs en2 31.47；随 AP/上游波动）

## 4. 已排除的旧误区（防止回归）

- 不要用 mt7915 偏移判断 TMAC/AGG/ARB（会读 0 并误判“硬件固有”）；不要写 `ARB_AC_MODE=0xffff`、`MRCR=0`、`ARB_SCR` TX/RX_DISABLE（会 TX 停滞，MTRW 可恢复）。
- 不要只发 MCU `PROTECT_CTRL` 而不直接写 PCR1（会被后续初始化复位）；不要用非规范哨兵值（保持 `0x0100092b`）。
- ICR0 slot0（ping 更低但非标准且吞吐无明确收益）→ 保持规范 slot9；EDCA/PS/AWSCR/DMASHDL/特殊队列/固定 CCMP offload 等均不是本延迟来源。
- 2.4GHz 路径的初始 fixed CCK TXS `txdel=602` 属握手期现象，关联后稳态恢复到 3–4/41，不是本 3ms 问题的回归。
