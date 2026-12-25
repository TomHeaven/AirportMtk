# P7 下载速率优化：当前有效技术路线总结

> 更新时间：2026-12-24
> 目标平台：macOS 14.8.5 Sonoma（MacPro7,1，OpenCore 引导），MediaTek MT7922 `14c3:0616`（en3，VHT80 2SS MCS9）与 Intel AX210 / `AirportItlwm` 2.3.0（en2）共存，同一 AP（Home，`e8:9f:80:e8:73:54`，ch149，cf1=5775）。
> 测量工具：`tools/wifi_bench.py --runs 3 --secs 3`（HuaweiCloud `ls-lR.gz`，3 s 单流、en2/en3 交替、前后绑定接口 ping 网关探活）。
> 详细寄存器/固件排查过程见 [PERFORMANCE.md](PERFORMANCE.md)；验收矩阵见 [ACCEPTANCE.md](ACCEPTANCE.md)。
>
> **2026-12-24 23:30 重要更新（本文历史结论更正）**：§0/§2.1/§4 中“~3.4 ms/PPDU 为 MT7922 固件/MAC 固有、无法消除”的结论已被推翻并修复：① MT7922 TMAC/AGG/ARB 实际使用 **mt7916 偏移**（旧 mt7915 偏移读写无效）；② 真实 `ODTR(0x40cc)` 规范值 `0x001c003c` 使 tx_delay 107→74；③ 真实 `AGG PCR1(0x2044)` 默认 `0x1`（RTS/protection 阈值未初始化）造成剩余 ~2.3ms，Linux `PROTECT_CTRL` 规范编码 `0x0100092b` 并需在 macSetTiming/assocSetup/S_RUN 直接重写（+2s watchdog）。真机验证：**tx_delay 3–4、ping en3 2.6–2.8ms（en2 ~1.9ms）**，详见 [PERFORMANCE.md §5.7](PERFORMANCE.md)。因此 §4 仅作历史排查记录，不再代表当前瓶颈。

## 0. 结论摘要

| 阶段 | en3 单流下载（3 s 样本） | 关键变化 |
|---|---|---|
| 早期基线（2026-12-23 白天） | 1.4–2.5 MB/s（aliyun） | 初始驱动，瓶颈在协商/软件解密/DMA/热路径 |
| 性能里程碑（2026-12-23 夜） | 6.6–9.9 MB/s（干净窗口） | VHT80 2SS MCS9、表驱动 AES+原地 CCMP、cacheable DMA、RX 热路径优化 |
| TX A-MPDU BA 前 | 11.7–13.2 MB/s（vs en2 20.8–26.8，ratio 0.41–0.52） | RX/链路已就绪，上行仍单帧发送、3.4 ms/PPDU 前等待无法摊薄 |
| **TX A-MPDU BA 默认启用后** | **23–30 MB/s（约 185–240 Mbps），峰值 33.30 MB/s（266 Mbps）** | TX originator BA 聚合，单帧延迟被按 PPDU 摊薄；`MtkTxs free` msdu/pkts ≈ 4–10、retry ≈ 0 |
| **2026-12-24 23:45（3.4ms 根因修复后）** | **23.5–27.5 MB/s 常见；`pcr1_recovered` 中位 26.04 MB/s，ratio 1.205（en3 反超 en2）** | mt7916 偏移 + ODTR 0x001c003c + AGG PCR1 0x0100092b 重写；tx_delay 3–4、ping en3 2.6–2.8ms；AP `.54` 偶发 RA 降速到 MCS4–8 属环境波动 |

- **累计口径**（02:15:35 TX BA on 起 runs≥3，仅排除 TX BA off，截至 12:36 追加 p7-check-38..48 共 66 次）：66 次多-run ratio **中位 0.890 / 均值 0.953**（均值按各样本 ratio 中位取平均，与历史口径一致）；排除实验恢复行 64 次中位 0.889；en2 干净窗口（en2 中位 ≥28 MB/s）38 次 ratio **中位 0.820（0.676–1.032）**；en2 偏慢/上游波动时 en3 24–33 MB/s 可反超（>1×；p7-check-43/45/46/48 en3 反超，48 单次最高 31.30 MB/s）。
- **延迟瓶颈已解决（2026-12-24 23:30）**：原 ~3.4ms/PPDU TX 前等待实为 mt7916 寄存器偏移误用 + ODTR 默认值 + AGG PCR1 未初始化（详见 PERFORMANCE §5.7），修复后 tx_delay 3–4 / ping en3 2.6–2.8ms；TX A-MPDU BA 继续提供聚合收益（+25–30%）。吞吐仍随 AP/上游环境（如 `.54` RA 临时降到 MCS4–8）波动。
- **低速样本归因**（146 条 en3 单次记录）：低速（<22 MB/s）中 56% 为 `rx_dup=0/rx_gap=0`，高速（≥25 MB/s）中 51% 为 `rx_dup=0` → 低速主要来自上游/服务器/AP 调度与环境波动（修复前还叠加 3.4 ms TX 等待；修复后仍观察到 AP `.54` 临时降到 MCS4–8 数分钟后恢复），并非驱动侧丢帧或重复。

---

## 1. 有效技术路线总览

按「物理层/协商 → 聚合与 BA → 驱动热路径 → 信道/功率/稳定性」四层推进，每一层都需先有正确性再谈性能：

| 层次 | 有效改动 | 解决的问题 | 实测收益 |
|---|---|---|---|
| **L1 协商与信道** | VHT80 2SS MCS9 全套（HT40/VHT80 信道 flags、`ic_vhtcaps`/`vht_mcs_map`、`F_HTON+F_VHTON`、`PHY_MODE_AC`、`STA_REC_VHT`/`WTBL_VHT`、`RLM` 中心信道/`sco`、S_RUN 重发 chanctx） | 从 HT20 1SS 提升到 866.7 Mbps 空口；修正 AssocResp 后才协商 80 MHz 的时序 | RX P-RXV `mode=4 idx=9 nsts=2 fm=2`（VHT80 2SS MCS9），TXS `rate=0x509` |
| **L1 协商与信道** | WMM/QoS + EDCA AIFS=1（BE/BK/VI/VO 最小 AIFS，EDCA 参数与 AP 对齐）；UNII-3（≥ch149）BSS 3 dB 内优先 | 降低最小 IFS 等待斜率（tx_delay 每 +1 AIFS ≈ +8 units ≈ +0.25 ms）；避免落到较慢的 ch44 卫星节点 | AIFS=1 时 tx_delay 105–107；AIFS=5 时 137–138（+31 units ≈ +0.85 ms RTT） |
| **L2 RX 聚合** | RX BA/AMPDU 接受（WTBL_BA RECIPIENT + STA_REC_BA，ADDBA Response SUCCESS）+ net80211 重排；ACTION 帧注入（修复 ADDBA Request 被丢导致的 ~100 ms 延迟）；`ic_ampdu_rx_start` 失败时回 REFUSED | 使 AP 的大 A-MPDU 下行真正进入硬件聚合重排（实测 ~38–54 MPDU/PPDU） | 下行速率与延迟基础；`deliv ok` 无 gap/dup、`MtkBa starts=2 bs=2 rv=0` |
| **L2 TX 聚合（P7 关键）** | **TX A-MPDU originator BA 默认启用**（详见 §2.1） | 上行 TCP ACK/数据从每帧独立 PPDU（每帧 ~3.4 ms 前等待）变为多帧聚合 PPDU，3.4 ms 等待被摊薄 | 同 boot A/B：en3 19.5–20.6 → **24.9–29.8 MB/s（+25–30%）**；txlat avg 12.3 → 6.2 ms；retry ≈ 0 |
| **L3 软件 CCMP** | 表驱动 `rijndael.c`（替代常量时间 bitslice `aes.c`）+ 单段 mbuf 原地解密快路径（无新 mbuf/cluster 分配与拷贝） | 1440 B CCMP 解密从 ~118 µs 降到 ~15–20 µs；释放 CPU 并减少内存抖动 | `dec avg≈20 µs, fast=all slow=0`（单块 AES 457 → 75 ns） |
| **L3 DMA 内存属性** | RX/TX DMA 由 `kIOMapInhibitCache`（uncached）改为 cacheable coherent（`kIODirectionInOut | kIOMemoryPhysicallyContiguous`），配合 `regWrite()` 内存屏障 | 消除每帧 uncached memcpy 53–86 µs | `copy_avg 53–86 µs → 0`，`loop_avg 143 → ~20–30 µs` |
| **L3 net80211 热路径** | BA 超时/间隙定时器影子状态 + 节流（`ba_gap_armed/ba_to_armed`、`ieee80211_ba_to_rearm()`）；`timeout_pending()` 直接读 `isPending`；`MT_TXD5_TX_STATUS_HOST` 仅 mgmt/ICMP 置位 | 消除每 MPDU 1–3 次跨 workloop（`gMtkCommandGate` 同步）调用；避免每个 TCP ACK 触发 TXS 回写 MCU 环 | 稳态每 MPDU timeout 调用为 0；TXS 回写仅 mgmt/ping |
| **L3 轮询与批处理** | 自适应 poll：有工作 100 µs / 空闲 2 ms；RX 每次 poll 上限 256（NAPI 风格 budget 64 每批 flush），`if_input` 后立即 `ml_init(&batch)` 防悬空/双重 input；RX 环 1024 槽 | 平衡下载期吞吐与空闲延迟；修复批 flush 引发的内核 panic；避免环填充造成的丢帧 | 批处理配合热路径使驱动单帧 ~20–30 µs；长稳 `bus=0 mism=0` |
| **L4 稳定性与链路恢复** | 软件 CCMP（`fHwCrypto=false`）、关闭 HW RX offload、关闭 A-MSDU HW offload（MIC 失败）；reason-34 deauth 透明快速重认证；`MTTB0` 重连/重关联复位 BA 状态；TX 平滑 RSSI 速率阶梯 + TXFREE 自适应降速；硬件 RA 仅用于单播 DATA | 避免错误 offload 导致的丢帧/断流；避免低速上行 drop 导致的“假断网”；重连后自动重建 BA | 持续下载/重连/睡眠前运行 1–2 h 无 panic；重连后累计 `MtkTcpDiag gap=2/dup=3`（1.44 GB） |

**未启用/已回退的功能**（对吞吐无益或有害）：硬件 CCMP offload（MIC 校验失败后改软件 CCMP）、A-MSDU 硬件 offload（失败后关闭）、WFDMA DMASHDL BYPASS（虽已对齐 Linux 初始化顺序保留为默认终态，但对 tx_delay/吞吐无影响）、`PKT_FMT=1`（WFDMA TX+MCU 卡死）、非必要关闭 PS/deep-sleep（`mcuSetDeepSleep(0)`/`mcuSetPsProfile(0)` 已在 S_AUTH/S_RUN 保持常醒）。

---

## 2. 关键有效改动详解

### 2.1 TX A-MPDU originator BA（当前最大单项收益）
- **旧现象**：所有上行数据帧都带 `MT_TXD3_BA_DISABLE`，硬件逐帧发送；每 PPDU 固定 ~3.4 ms TX 前等待（TXS `tx_delay = 99 + 8×AIFS`），下载时大量 TCP ACK 在硬件排队（`txlat avg 12 ms`），单帧 RTT 高（ping en3 ~5.5–6 ms）。
- **实现要点**（对齐 Linux mac80211 + `mt7921_mcu_uni_tx_ba`）：
  1. `ic_caps |= IEEE80211_C_TX_AMPDU` 默认开启；port_valid 后由 `pollRx()` **立即触发 ADDBA Request**（不再等首个 QoS 数据帧的 1 s 定时器）。
  2. `handleAmpduTxStart/Stop`（net80211 `ic_ampdu_tx_start/stop`，per-TID 待处理队列）→ `pollRx()` 调用 `mcuTxBaUpdate()`：`STA_REC_UPDATE` 嵌套 `WTBL_BA`（`ba_type=ORIGINATOR`, `sn=ssn`, `ba_winsize`, `ba_en=1`）+ `STA_REC_BA`（`ba_type=ORIGINATOR`, `ba_en=1<<tid`）。
  3. `mwxTxFrame()` 识别 ADDBA Request Action 帧 → `MT_TXD5_ADD_BA` + TID；`fTxBaActive[tid]` 建立后，hw-RA 数据帧不再置 `MT_TXD3_BA_DISABLE`。
  4. **ADDBA Response 窗口 clamp**：AP 回复 `bufsz=64`（`MtkBaResp="status=0 tid=3 bufsz=64 policy=1 amsdu=1"`）；net80211 `ieee80211_recv_addba_resp()` 采用 `min(请求 256, 响应 bufsz)` → 硬件窗口=64。此前固定 256 超出 AP 重排窗口，导致 ~0.78 retry/msdu；clamp 后 retry ≈ 0。
  5. 重连/重关联：`assocSetup()` 清 `fTxBaActive/fTxBaPending/fTxBaPortSeen`，`MTTB0` 重置 net80211 `ni_tx_ba`；重连后自动重新 ADDBA（`MtkTxBa op=start ... win=64 active=1`、`MtkTxBaState act0=1 st0=2`）。
- **效果**：同 boot A/B `txba-off-ab` vs `txba-on-3`/`txba-auto`：en3 19.5–20.6 → 24.9–29.8 MB/s（+25–30%）；`MtkTxs free` msdu/pkts ≈ 7–10（硬件聚合生效）；txlat avg 6.2 ms（off 12.3 ms）；ping 保持 ~5.5–6.5 ms。
- **为什么是“逼近 Intel”的关键**：BA 让每 PPDU 等待按 PPDU 计费而非按帧计费，ACK 密集的上行不再被单帧等待淹没（注：该 3.4 ms 等待后来已定位为 mt7916 偏移 + ODTR + PCR1 问题并修复为 3–4 units，见 PERFORMANCE §5.7）。

### 2.2 VHT80 2SS MCS9 与信道/RLM 时序
- 5 GHz 信道 flags 支持 HT40U/D、VHT20/40/80；`ic_htcaps |= CBW20_40`；`ic_vhtcaps` 含 80 MHz/SGI/2SS MCS0–9；`PHY_MODE_AC`；`STA_REC_VHT`/`WTBL_VHT` TLV。
- `mcuSetChannel()`/`mcuUpdateBss()` 按 `ni_chw` 发 `CMD_CBW_40/80MHZ`、中心信道/`sco`、`ht_op_info`；`channel_init()` 对 VHT 通道只置 `MODE_11AC`。
- **S_RUN 重发 chanctx**：net80211 在 AssocResp 才确定 `ni_chw/ic_center_freq1`，S_AUTH 时只发过 20 MHz；因此在 S_RUN 重新 `mcuSetChannel` + `mcuUpdateBss` + `mcuSetEdca` + `STA_REC_UPDATE`（对应 Linux 关联后更新 channel ctx），否则实际停留在 20/40 MHz。
- RX/TX 对称验证：`MtkRing rxrate mode=4 idx=9 nsts=2 fm=2`（RX VHT80 2SS MCS9）、TXS `rate=0x509 bw=2`（TX VHT80 2SS MCS9）。

### 2.3 WMM/EDCA AIFS=1
- EDCA 参数与 AP 对齐并采用最小 AIFS（`aifs=1`）以压低 `tx_delay` 的 `8×AIFS` 项：实测 aifs=1 → tx_delay 105–107、ping 6.28 ms；aifs=5 → 137–138、ping 7.13 ms（+0.85 ms）。EDCA TXOP 无影响；CW 影响小（cw4/4 +8 units）。

### 2.4 RX 路径与软件 CCMP
- **CCMP**：改用表驱动 `rijndael.c`（单块 75 ns vs bitslice 457 ns）；单段连续 mbuf 走原地解密快路径：CTR 解密 + CBC-MAC 校验后清 Protected 位并 `memmove` 去头，经通用路径仅用于非连续 mbuf。诊断 `MtkTiming dec[avg~20µs fast slow]`。
- **DMA**：cacheable coherent DMA；`copy_avg=0`。RX 描述符/环 1024 槽，`rxpendmax` 低，`bus=0 mism=0`。
- **批处理**：每 poll 处理 ≤256 帧、每 64 帧一次 `if_input` flush（`MTBZ` 可调预算实验），每次 flush 后 `ml_init(&batch)` 清空列表（修复双重 input panic）；跨 poll 累积 `gRxHold`（`MTAC`）实验确认收益与风险后保持 per-poll flush 设计。
- **net80211 热路径**：见 §1 表（BA 定时器影子状态/节流、`timeout_pending` 直读、TXS 选择性回写）。`ifin_int` 外部与 `if_input` 差值主要来自等 command gate；稳态无 per-MPDU 跨 workloop 调用。

### 2.5 诊断与测量闭环（使上述优化可量化）
- `MtkTiming`：`hal[alloc inp parse]`、`split[...]`、`dec[...]`、`loop_avg`、`ifin_int`；`MtkRing`：`rxrate[]`、`bat[]`、`rxpendmax`、`ps[]`；`MtkBss/MtkChanSet`；`MtkBa/MtkBaResp/MtkTxBa/MtkTxBaState`；`MtkTxs free[drop retry]`；`MtkTcpDiag gap/dup/gapx/deliv`；`MtkWifiBench` 输出的 `Mtk delta`（rx_tcp/rx_gap/rx_dup/tx_acks）。
- 这些属性用于区分“驱动丢帧/重传”与“上游 TCP 重传/AP bufferbloat”，避免在错误方向持续优化（例如 `MtkTcpDiag` 的累计 `rx_dup` 被证实是服务端/上游重传而非驱动重复投递）。

---

## 3. 无效或负收益的尝试（避免重复）

| 尝试 | 结果 / 结论 |
|---|---|
| 硬件 CCMP offload（`fHwCrypto=true`） | 4-way 后 `hwdec=0`、~4 s 掉线；MIC 校验失败 → 保持软件 CCMP |
| A-MSDU 硬件 offload | MIC 失败 → 关闭（`rxParseFrame` 软件拆 A-MSDU） |
| 空闲 poll 500 µs / 125 µs / 1 ms 实验 | 500 µs 下载吞吐退化；125 µs 仅 ping 改善 0.56 ms、吞吐无提升；1 ms 基线 ratio 0.699（受其它因素叠加）；保持忙 100 µs / 空闲 2 ms |
| `rxPollDataRing` 单次上限 `MTRP` 16 | 明显变差（18.1 MB/s）；32–256 无显著差异，保持 256 |
| RX flush 预算 `MTBZ` 32/64/128/256 | 32 变差（51 seg/ack、15 MB/s）；≥64 在噪声内；batch 32/64/128/256 无稳定收益；保持 64 |
| 跨 poll 累积 `MTAC` | 可增大 if_input 批，但延迟/脆弱性增加，未作为默认 |
| BSS IFS_TIME slot 20/9、旧偏移 TMAC/AGG/ARB 寄存器、TCR0/TFCR0/旧偏移 PCR0/MRCR/TRCR0/ATCR/ICR0、EDCA TXOP、keepalive pacer | 旧偏移测试不改变 tx_delay 或吞吐变差；真实 mt7916 偏移 + ODTR + PCR1 已在 2026-12-24 23:30 修复（PERFORMANCE §5.7） |
| AGG_AWSCR0 位域 | bit10 必需（清则调度停滞）；bit14 只会 *增加* tx_delay（+22 units ≈ +0.7 ms）；其余无效/只读；无法降低基等待 |
| 特殊 LMAC 队列 ALT0/BMC0/BCN0/PSMP0 | ALT0 可发但 txdel 137–143 更慢；BMC0/BCN0/PSMP0 被固件丢弃 → 无可用旁路 |
| WFDMA DMASHDL BYPASS / 初始化顺序 | 运行时 A/B 无差异（txdel 105–107、ping 6.10 vs 6.02 ms、交错单-run 中位 OFF 26.93 vs ON 25.72）；仅将 init 顺序对齐 Linux（`MtkDmasdInit=ext0=28c0049f sw=10000000`） |
| `PKT_FMT=1`（SF） | WFDMA TX+MCU 卡死（仅 CT 实验）；已禁用 |
| 固定速率 / 强制 DATA 固定速率 | 曾用于 bring-up；随后改 WTBL 硬件 RA + RSSI 平滑/TXFREE 自适应降速 |
| `MTED` aifs=0 / NO_ACK / 省略 BA_DISABLE（单帧） | 均不改变 3.4 ms 等待（与 ACK 无关） |

---

## 4. 历史记录：原 ~3.4 ms/PPDU TX 前等待的排查与最终根因（已解决）

> **2026-12-24 23:30 更新**：本节保留历史排查过程供审计，但“固件/MAC 固有、无法消除”的旧结论已被推翻。最终根因与修复见 [PERFORMANCE.md §5.7](PERFORMANCE.md)：MT7922 TMAC/AGG/ARB 实为 mt7916 偏移；ODTR 规范 0x001c003c 将 107→74；AGG PCR1 默认 0x1 经 macSetTiming/assocSetup/S_RUN 重写 0x0100092b（+2s watchdog）后 tx_delay 3–4、ping 2.6–2.8ms。下方记录中的“已排除 TMAC/AGG/ARB”等均因当时使用了错误的 mt7915 偏移而无效。

- **原量化**：TXS `tx_delay ≈ 99 + 8×AIFS`（AIFS=1 时 105–107 units），107 units ≈ 3.4 ms；旧排查中 TMAC/AGG/ARB 旧偏移读回 0，实际未命中真实寄存器。
- **原排除项（历史记录）**：EDCA/AIFS/CW/TXOP、旧偏移 TMAC/AGG/ARB、TCR0/TFCR0/旧偏移 PCR0/MRCR/TRCR0/ATCR/ICR0、AWSCR0/1、WFDMA DMASHDL 与 GLO_CFG、特殊 LMAC 队列、BSS IFS_TIME、RX poll/flush 预算、PS/deep-sleep。
- **修复后**：单 PPDU 等待不再限制 ping/吞吐；en3 ping ≈ 2.6–2.8ms，吞吐基准回到 23–34 MB/s 区间（随 AP/上游波动）。
- **后续方向**：固定 BSSID/本地基准隔离 AP mesh 节点与上游；A-MSDU/A-MPDU 聚合优化；AP `.54` 偶发 RA 降速观察。

---

## 5. 复现与判定

```sh
# 3-run 交替短时单流基准（写入 .tmp/bench/ 并刷新 dashboard）
python3 tools/wifi_bench.py --runs 3 --secs 3 --label p7-check

# 关键属性快照
ioreg -r -c AirportMtk7922 -l -w 0 | grep -E '"Mtk(Bss|ChanSet|TxBa|TxBaState|Txs|TcpDiag|Timing|Ring|Ba|Wpa|StaState)"'
```

- 判定看：en2/en3 中位 MB/s 与 ratio（`median`/`mean`）、`Mtk delta` 的 `rx_gap/rx_dup`（确认非驱动丢帧/重复）、`MtkTxs free`（聚合与 retry）、`MtkTxBaState act0=1`、`MtkBa bs=2 rv=0`。
- 环境噪声：屏幕共享/后台流量走 en3 时明显压低测速；AP/上游波动大时以 en2 同轮样本为参照，并以干净窗口（en2 中位 ≥28 MB/s）判断驱动真实差距（当前中位 0.812，范围 0.676–1.032）。
