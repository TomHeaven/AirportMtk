# AirportMtk7922 性能优化记录与调优指南

> 适用版本：2026-12-25 最新（VHT80 2SS MCS9 / **默认硬件 CCMP offload**，`MTHW0` 可回退表驱动 AES 软件 CCMP / cacheable DMA / TX A-MPDU / Task 1 延迟修复；详见 §5.14）。
> 目标平台：macOS 14.8.5 Sonoma（Darwin 23.6.0），MT7922 `14c3:0616`（en3），与 Intel AX210 / `AirportItlwm`（en2）共存。
> 当前（含 TX A-MPDU BA 后 23–33 MB/s）的**有效修复下载速率技术路线总结**见 [P7-SPEED-OPTIMIZATION.md](P7-SPEED-OPTIMIZATION.md)；**~3ms/PPDU 延迟问题的根因与正确解决方案（mt7916 偏移 + ODTR + AGG PCR1 重写）权威说明见 [LATENCY-FIX.md](LATENCY-FIX.md)**；本文档保留详细优化记录、寄存器/固件排查过程与调优指南。

## 1. 结论摘要（真机实测）

| 项目 | 优化前 | 优化后（当前基线） |
|---|---|---|
| 802.11 协商 | HT20 1SS（MCS7） | **VHT80 2SS MCS9（866.7 Mbps）**；HT40 亦验证（`fm=1`，MCS15 2SS） |
| 下载吞吐（单流，短时） | ~1.4–2.5 MB/s（aliyun） | **43.99–50.80 MB/s**（阿里云干净窗口，默认硬件 CCMP；六次 bench 中位 43.99/48.07/47.77/48.36/48.03/46.25/47.43 MB/s，ratio 0.936–1.425 随 en2/上游波动多次领先；早期 Huawei 路径 25–30 MB/s 受镜像限速） |
| CCMP 加解密 | 80–100 µs/大帧（AES-CT bitslice）→ 表驱动 ~20–28 µs/帧（软件 CCMP 回退） | **默认硬件 CCMP offload**（`hwdec==prot_rx`、wepfail=0、`MtkTiming dec n=0` 软件 AES 零调用；`MTHW0` 可回退软件 CCMP） |
| RX 环 → mbuf 拷贝 | 53–86 µs/帧（uncached DMA 内存） | **0 µs**（cacheable coherent DMA） |
| RX 单帧总处理（`loop_avg`） | 143 µs（下载期） | **~19–23 µs** |
| 空闲网关 ping（en3） | 10–12 ms | **~1.7–3.0 ms**（0% 丢包；Task 1 修复后实测 1.2–3.9ms） |
| 每帧 timeout 跨 workloop 调用 | 1–3 次/MPDU（BA 路径） | **0（稳态）** |
| TXS 回写 | 每个小帧（含 78B TCP ACK） | 仅 mgmt 小帧 / ping 在途 |

## 2. 关键优化点

1. **Linux/OpenBSD 对照补齐固件配置**
   - `STA_REC_STATE=ASSOC(2)`（Linux `mt7921_mac_sta_event(ASSOC)` 二次 `STA_REC_UPDATE`）。
   - `STA_REC_PHY.ampdu` / `WTBL_HT.af/mm` 来自 AP 的 `ni_ampdu_param`。
   - `UNI_BSS_INFO_RLM`：control/center/bw/tx_streams/rx_streams/ht_op_info/sco/band。
   - `UNI_BSS_INFO_IFS_TIME`：short slot 9 µs。
   - 单播 DATA 默认走 WTBL 硬件 RA（不置 `FIX_RATE/HTC_VLD/BA_DISABLE`）。
   - **HT40/VHT80**：5G 通道 flags（HT40U/D、VHT20/40/80）→ `ic_htcaps|=CBW20_40`、`ic_vhtcaps`/`vht_mcs_map`/`F_HTON+F_VHTON`；`PHY_MODE_AC`、`STA_REC_VHT`/`WTBL_VHT`；`mcuSetChannel`/`mcuUpdateBss` 按 `ni_chw` 发 `CMD_CBW_40/80MHZ`、中心信道与 `sco`；`channel_init` 对 VHT 通道只置 `MODE_11AC`。
   - **S_RUN 重发 chanctx**：net80211 在 AssocResp 时才协商 `ni_chw/ic_center_freq1`，S_AUTH 关联前只发过 20MHz；S_RUN 需重新 `mcuSetChannel` + `mcuUpdateBss`（对应 Linux 关联后更新 channel ctx）。
2. **软件 CCMP 性能**
   - `crypto/aes.c` 为常量时间 bitslice 实现，单块 `AES_Encrypt` 约 457 ns（-O1），1440B CCMP 约 118 µs；`crypto/rijndael.c` 表驱动实现单块 75 ns，1440B 约 15 µs（~7–8x）。CCMP 上下文改用 `rijndael_ctx`（`rijndael_set_key_enc_only`/`rijndael_encrypt`）。
   - **原地解密快路径**：对单段连续 mbuf（驱动 `allocatePacket` 满足）直接在原 mbuf 上 CTR 解密 + CBC-MAC 校验，清除 Protected 位后 `memmove` 去掉 CCMP 头并调整长度，省去每帧新 mbuf/cluster 分配+拷贝+释放；非连续 mbuf 回退通用路径。计数：`MtkTiming dec[... fast= slow=]`。
3. **DMA 内存属性**
   - 原 `dmaAlloc()` 使用 `kIOMapInhibitCache`（uncached），RX ring 数据 CPU 读取极慢（`memcpy` 53–86 µs/帧）。改为 `kIODirectionInOut | kIOMemoryPhysicallyContiguous`（cacheable coherent）；x86 PCIe DMA 硬件一致，`regWrite()` 的 `__sync_synchronize()` 保证描述符写入先于 doorbell。
4. **net80211/driver 热路径**
   - RX BA 路径每帧 `timeout_add_usec(&ba->ba_to)`、`timeout_pending/del/add(&ba->ba_gap_to)` 在本驱动会经 `gMtkCommandGate` 跨到共享 IO80211WorkQueue 同步执行。新增 `ba_gap_armed/ba_to_armed` 影子状态 + `ieee80211_ba_to_rearm()` 节流（timeout/2，`airport_up_time` ms），稳态零 per-MPDU timeout 调用；`timeout_pending()` 直接读 `isPending`；观察：AP ADDBA timeout=0（`MtkBa tmo=0`）。
   - `MT_TXD5_TX_STATUS_HOST` 仅在 mgmt 小帧或 ICMP ping 在途时置位，避免每个 TCP ACK 触发固件 TXS 回写 MCU 环。
5. **诊断属性（`ioreg -r -n AirportMtk7922 -l -w 0`）**
   - `MtkTiming`：`dur[poll_us mcu_us rx_us ifin_us]`、`hal[alloc inp parse]`、`split[prep node rel copy set loop]`、`dec[avg_us max_us n fast slow]`、`ifin_int[avg_us max_us n]`（`_if_input` 实际执行耗时；与 `if_input` 外层差值 ≈ 等 command gate）。
   - `MtkRing`：`rxrate[mode idx nsts fm v0 ...]`（P-RXV：HT `mode=2`、VHT `mode=4`；`fm` 0=20/1=40/2=80MHz）、`bat[]`、`rxpendmax`、`ps[more stat]`。
   - `MtkBss`：`bssid/chw htop htcap cf1 cflag vhtc vhtw`；`MtkChanSet`：`ch cc bw band`；`MtkBa`：`starts stops tid ssn win bs tmo gapw garm tarm`；`MtkScanAll`：扫描树节点（SSID/BSSID/信道/RSSI/htop/VHT 宽度/能力）。
   - `MtkTcpDiag`：`gap/dup`、`gapx[1452/multi/other]`、`deliv[ok dup gap miss back]`、`copy`；`MtkTxs free[drop retry]`、`MtkTx`。

## 3. 测量方法与复现

- 测试服务器：优先 `https://mirrors.huaweicloud.com/ubuntu/ls-lR.gz`（干净路径，峰值 6.6–9.9 MB/s）；Tsinghua/Tencent 用于对比上游差异。
- 单流、短时（≤3–4 s）：`curl --interface en3 --max-time 3 -o /dev/null -s -w '%{size_download} %{speed_download}\n' <url>`；避免并发/长时间满速压测（路由器曾因压测异常）。
- **双 Wi-Fi 下载基准（en2 Intel vs en3 MTK）**：`python3 -I tools/wifi_bench.py --runs 3 --secs 3`（可选 `--label`/`--interfaces`/`--max-wait`/`--no-diag`/`--url`（2026-12-25 华为镜像间歇性超时，bench 改用 `--url https://mirrors.aliyun.com/ubuntu/ls-lR.gz`）；`--secs` 硬上限 4s，单流、两接口交替顺序、每次前后绑定接口 ping 网关探活，失败最多等 `--max-wait`（默认 12s，兼容 AP 漫游/重绑定与 bufferbloat）后中止；后台流量采样会打 `WARN`；en3 侧记录 `MtkTcpDiag` 增量与 `MtkBss` BSSID/cf1）。输出终端表格 + 摘要（mean/median/min/max 与 `target/ref` 比值），日志与 JSON 写入 `.tmp/bench/bench-<ts>.{txt,json}`。
  - 注意：若屏幕共享（TCP 5900）或其他后台流量正走 en3，会明显压低 en3 测速并使 ping 丢包/延迟升高（观测到 20% 丢包、RTT 170–380ms、en3 吞吐跌至 0–5MB/s）；此时结果只作噪声参考，应在空闲时复测并以 JSON 中 `noise`/`mtk_delta` 判断。
- 诊断快照：`sh tools/perf_probe.sh`（只读打印 MtkStaState/MtkChanCap/MtkChanSet/MtkScanAll/MtkBss/MtkBa/MtkWpa/MtkRing/MtkTiming/MtkTcpDiag/MtkRxTid/MtkTx/MtkTxs/MtkTxCtrl 及 MtkFw/MtkFwSel/MtkDma/MtkDmaRings/MtkRxFill/MtkRxFrames/MtkRtsThresh/MtkBgScan/MtkRoam/MtkRssi/MtkHwTiming；加 `--ping` 附带网关 5 包 ping，`--curl` 附带一次 3s 单流下载测试（默认阿里云镜像，可用 `--url` 覆盖），`--iface` 可指定接口，默认 en3）。
- 用户态 AES 基准思路：`.tmp/aesbench/`（注意 `AES_Setkey` key 长度参数是**字节** 16；传 128 会失败导致误判）。

## 4. 已知限制与环境因素

- 吞吐强依赖服务器/上游路径与关联 AP 节点：Tsinghua 1.16 / Tencent 0.56 / HuaweiCloud 6.6–9.9 MB/s（同 boot 同一链路）；BSSID 不同（`.53/.54/7d:5a:29` 等，环境中存在 e8:9f:80 与 c4:41:1e 两组 Home BSSID）吞吐不同。2026-12-23 夜基线（`wifi_bench.py`，同 boot q_idx WMM 版）：空闲/轻载时 en3 11.7–13.2 MB/s vs en2 20.8–26.8 MB/s（比值 0.41–0.52）；无后台流量时 idle ping en3 ~7–9ms vs en2 1.5–2ms，且 ARP 网关 MAC 为 `e8:9f:80:e8:73:51` 而 en3 关联 `.53`（ch44，cf1=5210）/`.54`（ch149）→ 疑似多节点 mesh 中 en2 直连网关节点、en3 落在卫星节点（额外跳），叠加用户屏幕共享走 en3（`10.67.1.81:5900`）造成干扰。
- 802.11 交付层完美（`deliv ok/dup=0/gap=0`、SN 基本连续），TCP 层仍有成对 gap/dup（~0.03–9%，MSS 整数倍，`gapb≈dupb`），属 AP/上游对 IP 包重排触发的 TCP 重传/拥塞控制；非本驱动 802.11 丢帧。
- 批量下载结束前后 ping 延迟可达数百 ms（交叉负载实验：en3 下载时 en2 ping avg 600ms；en2 下载时 en3 ping avg 397ms）→ AP/共享射频排队（bufferbloat），非驱动 RX 延迟（驱动单帧 ~20µs）。
- 实际系统级睡眠/唤醒仍需人工验证一次；160 MHz / WPA3-SAE / 6 GHz / AWDL 属 P6。

## 5. 2026-12-24 更新：TX A-MPDU originator BA（P7 关键突破）与 RX A-MPDU 纠正

### 5.1 TX 方向 Block Ack（originator，默认启用）
- 现象（旧）：所有上行数据帧（TCP ACK/ICMP）均带 `MT_TXD3_BA_DISABLE`，硬件按单帧发送，实测每 PPDU 固定 ~3.4ms TX 前等待（TXS `tx_delay = 99 + 8×AIFS`，单位 32µs；单 PPDU 内的帧共享同一等待时间），下载时 TCP ACK 在硬件中严重排队（txlat avg 12ms，异常时 60–75ms）。
- 实现（对齐 Linux mac80211 + `mt7921_mcu_uni_tx_ba`）：
  - `ic_caps |= IEEE80211_C_TX_AMPDU` 默认开启；port_valid 后由 pollRx 立即触发 ADDBA Request（`ni_addba_req_intval=0`，不等首个 QoS 数据帧的 1s 定时器）。
  - `handleAmpduTxStart/Stop`（net80211 `ic_ampdu_tx_start/stop`，per-TID 待处理队列）→ pollRx 调用 `mcuTxBaUpdate`：STA_REC_UPDATE 嵌套 `WTBL_BA`（ba_type=ORIGINATOR, sn=ssn, ba_winsize, ba_en=1）+ `STA_REC_BA`（ba_type=ORIGINATOR, ba_en=1<<tid）。
  - `mwxTxFrame`：识别 ADDBA Request Action 帧并置 `MT_TXD5_ADD_BA` + TID；`fTxBaActive[tid]` 建立后，hw-RA 数据帧不再置 `MT_TXD3_BA_DISABLE`。
  - **ADDBA Response 窗口 clamp**：AP 回复 `MtkBaResp="status=0 tid=3 bufsz=64 policy=1 amsdu=1"`；net80211 `ieee80211_recv_addba_resp()` 采用 `min(请求256, 响应bufsz)` → 硬件窗口=64。此前配置 256 超出 AP 重排窗口，`MtkTxs free retry≈0.78/msdu`；clamp 后 retry≈0（0–8/12719）。
  - 重连/断开：`assocSetup` 清 `fTxBaActive/fTxBaPending/fTxBaPortSeen`，MTTB0 重置 net80211 `ni_tx_ba` 状态；实测重连后自动重新 ADDBA 成功（`op=start ... win=64 active=1`、`st0=2`）。
- 效果（同 boot A/B，`tools/wifi_bench.py` 3s 单流交替）：
  - TX BA off：en3 19.5–20.6 MB/s（ratio 0.625）
  - TX BA on：en3 24.9–29.8 MB/s（中位 25–26MB/s）；ratio 0.80–1.31（en2 随环境/上游 18–32 MB/s 波动）；`MtkTxs free` msdu/pkts ≈ 7–10（硬件 A-MPDU 聚合），txlat avg 6.2ms（off 时 12.3ms），`MtkTiming` 无 panic。
- 剩余瓶颈：每 PPDU ~3.4ms TX 前等待仍存在（单帧 ping RTT en3 ~5.5–6ms vs en2 ~1.7ms）；硬件将等待期间到达的帧聚合进同一 A-MPDU，故聚合率取决于 ACK 到达速率。已排除/无影响：BSS IFS_TIME slot=20/9（txdel 仍 106–108，AIFS=5 斜率不变）、RX poll 单次上限 16/32/64/128/256（16 明显变差 18.1MB/s，32–256 无显著差异，保持 256）、RX 批 if_input budget 256（变差 18.6 vs 64 的 25.7，保持 64）。

### 5.2 RX 下行聚合纠正
- MT7922 RX 描述符的 MACTIME 时间戳是 **per-MPDU**（同一 A-MPDU 内子帧时间戳不同，间距 ~25–60µs ≈ MCS9 2SS 80MHz 下 2.9KB MPDU 空口 ~26µs）。此前 `MtkRxAgg ampdu[ppdu=.. mpdu=.. max=1 same=0]` 以「同 PPDU 时间戳相同」为假设而失真（显示平均 1 MPDU/PPDU）。
- 以 `rxagg-check` 前后差值按 ≥150µs 间隔作为 PPDU 边界计算：14215 MPDU / 265 PPDU ≈ **平均 ~54 MPDU/PPDU**（AP 下发为大 A-MPDU，接近 RX BA 窗口 64 上限），每个 MPDU 含 2 段 A-MSDU（~2.8–2.9KB）；`ppdugap` 分布中 <60µs 占 97%（子帧间空口时间）、≥150µs ~2.4%（PPDU 间隙）。

### 5.3 2026-12-24 追加：特殊 LMAC 队列与寄存器排查（3.4ms TX 前等待）
- `MTBX` 探针强制 q_idx（`TXD0_Q_IDX`）：普通 AC 队列 q0..q3 txdel 105–108 units（AIFS=1）；特殊队列 `ALTX0(0x10)` 帧可正常发出（TXS/done、ping 正常）但 txdel **137–143 units（更慢）**；`BMC0(0x11)` 帧无 TXS/未释放（`MtkTxs free msdu` 不增长，期间 ping 短暂 39.7ms avg/106ms max，随后恢复，确认为被硬件/固件丢弃的队列）；`MTBXc`/`MTBXd` 单帧测试 BCN0(0x12)/PSMP0(0x13)：均无 TXS/free（`txdel=0 done=0`，被固件丢弃，ping 无扰动，2026-12-24 补测）→ 特殊队列均不可用。结论：3.4ms 等待非普通 AC 队列仲裁特有，ALTX0 亦不绕过。
- 寄存器区 0x4090–0x40a4（CDTR/ODTR/ATCR/TRCR0/ICR0）在 MT7922 上读回恒 0，写入 TRCR0（testmode 公式）/TFCR0/TCR0 bit25/PCR0/MRCR 均不改变 txdel；BSS IFS_TIME slot_time=20/9 不影响 txdel 与 AIFS 斜率（+8 units/AIFS）；EDCA TXOP 无影响；CW 影响小（cw4/4 +8 units）；RX poll 上限 16 明显变差、32–256 无差；RX 批预算 16/32/64 无差；idle poll 125µs 降 ping 0.56ms 但下载吞吐无提升；keepalive pacer（2.5/3.5ms）因 TX PPDU 串行容量（~3.4ms/PPDU）饱和而显著变差。
- 结论：3.4ms/PPDU 前等待为 MT7922 MAC/固件层固有行为（`TXS2.TX_DELAY ≈ 99 + 8×AIFS`，32µs 单位）；TX A-MPDU BA 通过按 PPDU 聚合 ACK 摊薄该延迟（+25–30% 吞吐），但单 PPDU 延迟仍使 en3 ping RTT≈5.5–6ms（en2≈1.7–2ms）。

### 5.4 2026-12-24 追加：AGG_AWSCR0 寄存器探测（3.4ms 等待）
- 默认值：仅 active band（0x820e 窗口）`AWSCR0(n=1)=0x04102400`、`AWSCR0(n=3)=0x04001f40`，其余 AC/band 为 0。下标对应 LMAC 队列号（n=1 即我们 BE 数据用的 `q_idx=1`）。
- 清零全部 AWSCR → TX 调度严重停滞（帧滞留、ping RTT 3–5s；恢复后滞留帧 TXS 报告 `tx_delay=10056`≈322ms），`MTWRr` 立即可恢复 → 证明 AWSCR 是 TX 调度必需配置。
- `AWSCR0(1,1)` 位域实测（其余保持原值，每次恢复）：
  - 低 16 位：bit10(0x400) 为使能必需（缺它即停滞）；bit14(0x4000) 使 tx_delay 增加 ~+22 units（0x2400→0x4400：107→128–132，约 +0.7ms）；bit11–13/15 无影响；低 10 位多数写入被硬件忽略（0x2401/2410/2500/2600 读回不变）或导致异常/停滞（0x2480、0x23ff）。
  - 高 16 位（默认 0x0410）：清 bit26、清 bit20、两者都清（0x00002400）均不改变 tx_delay 且 TX 正常；bit16–24、bit27 等变动无 txdelay 影响（部分位只读）。
- 结论：AWSCR 无法降低 3.4ms 基等待（只能以 bit14 增加）；基等待（`tx_delay≈99+8×AIFS`）来源仍为未公开的硬件/固件 TX 调度定时，已排除 TMAC/AGG/ARB/IFS/EDCA/AWSCR/队列映射等驱动可见寄存器。

- **tx_delay 单位实测确认（2026-12-24）**：`MTWRh`（AWSCR1 低16 0x2400→0x4400）使 TXS tx_delay +21–25 units，同期 `ping -b en3 -c 10` RTT 从 6.072ms 升至 6.937ms（+0.865ms）→ 1 unit ≈ 32–40µs，确认 tx_delay 107 ≈ **3.4ms 真实 TX 前等待**（非 9/8µs 缩放误解）。`MTWRr` 恢复后 ping 5.64ms。

### 5.5 2026-12-24 追加：WFDMA DMASHDL 初始化顺序排查（结果：非 3.4ms 来源）
- 静态对比 Linux `mt792x_dma_enable/disable`：GLO_CFG 位（0x5030b875）、prefetch EXT_CTRL 值/顺序、RST_DTX_PTR=~0、PRI_DLY_INT_CFG0=0 完全一致；差异在顺序：Linux 先在 probe 做 `wfsys_reset`，再在 `dma_disable()` 清 `EXT0 bit6 (TX_DMASHDL_ENABLE)` + 置 `DMASHDL_SW_CONTROL BYPASS`，之后不再 WFSYS reset；本驱动在 `mwxDmaInit()` 里先清/bypass（790–795 行）后又执行 `hwWfsysReset()`（799 行），复位把 EXT0 恢复为 bit6=1、SW_CONTROL 清 0。`MtkDmasdInit` 实测确认 `ext0=28c004df sw=00000000`。
- 运行时 A/B（`MTDM` 标记，15s 自动回滚保护，均正常恢复）：
  - `MTDM0`：清 EXT0 bit6 + 置 BYPASS → 读回生效 `ext0=0x28c0049f sw=0x10000000`；MTBX4 burst txdel 105/106/106/107（与基线 105/106/106/107 相同）；`ping -c 10 -i 0.5` A/B：基线 avg 6.102ms（min 5.430）vs BYPASS 6.018ms（min 5.420）→ 无差异。
  - 3-run 基准：`p7-dmasd-base` en2 30.42/en3 24.47 ratio 0.805；`p7-dmasd-on` en2 29.90/en3 27.88 ratio 0.933；`p7-dmasd-base2` en2 31.72/en3 23.84 ratio 0.752；`p7-dmasd-on2` en2 36.84/en3 26.75 ratio 0.726；但单 run 交替 4 对（OFF/ON 各 4 次 en3）：OFF 30.49/22.16/27.96/25.90（中位 26.93）vs ON 26.72/25.52/25.92/22.76（中位 25.72）→ 组内交错无增益，多-run 差异来自 en2/上游时间波动。结论：DMASHDL bypass **不影响 tx_delay/ping/吞吐**，3.4ms 非 DMASHDL 来源。
  - `MTDM1` 恢复与 15s 自动回滚均验证正常（`ext0=28c004df sw=00000000`）。
- EDCA AIFS 定量复核（同 boot，`MTED3` aifs=5 vs `MTED0` aifs=1，各 `ping -c 8 -i 0.5` + MTBX4）：aifs=1：ping avg 6.283ms、txdel 105–107；aifs=5：ping avg 7.131ms（+0.848ms）、txdel 137/138/138（+31 units）；恢复后 ping 6.022ms、txdel 105–107。与 AWSCR bit14 实验（+21 units → +0.865ms）一致，确认 1 unit ≈ 27–41µs（约 32µs），tx_delay 107 ≈ 3.4ms 真实 MAC/固件 TX 前等待。
- 代码：`mwxDmaInit()` 在 `hwWfsysReset()` 之后重新执行清 EXT0 bit6 + 置 BYPASS（对齐 Linux 终态）；**已真机验证**：`MtkDmasdInit="ext0=28c0049f sw=10000000"`、`MtkDmaSwCtrl=0x10000000`，p7-check-8 无回归（ratio 1.236）、ping 6.275ms、MTBX4 txdel 107；`MTDM` 诊断标记保留。

### 5.6 2026-12-24 最终采样与 P7 结论（持续监控）
- 基准口径：`tools/wifi_bench.py --runs 3 --secs 3`（HuaweiCloud `ls-lR.gz`，3s 单流交替，en2 参考 / en3 目标）。
- 截至 06:27 累计（02:15:35 TX BA on 起 runs≥3）：仅排除 TX BA off — **41 次多-run ratio 中位 0.899 / 均值 0.959**；排除实验恢复行 39 次中位 0.891 / 均值 0.942；再排除 MTPI 38 次中位 0.895；**en2 干净窗口（中位≥28MB/s）27 次中位 0.840（0.726–1.032，含 en3 29.4 vs en2 28.5 反超样本）**；en3 单次 14.9–33.3MB/s（峰值 33.30MB/s=266Mbps，p7-check-34），典型 24–29MB/s（~190–235Mbps）。
- 截至 12:36 复算（追加 p7-check-38..48，共 66 次多-run，口径同上：各样本 ratio 中位的统计）：ratio **中位 0.890 / 均值 0.953**；排除实验恢复行 64 次中位 0.889；**en2 干净窗口（中位≥28MB/s）38 次中位 0.820（0.676–1.032）**；p7-check-38..48 样本 ratio 中位 0.889 / 0.891 / 0.782 / 0.860 / 0.925 / 1.146 / 0.889 / 1.013 / 1.214 / 0.979 / 1.374（43/45/46/48 en3 反超；45/48 en3 中位 27.88/27.61，48 单次最高 31.30 MB/s，46/47/48 run3 均 `rx_gap=0 rx_dup=0`），无回归。
- 低速归因（146 条 en3 单次记录）：低速（<22MB/s，25 条）中 56% 为 `rx_dup=0/rx_gap=0`，高速（≥25MB/s，77 条）中 51% 为 `rx_dup=0` → 低速与驱动侧 TCP dup/gap 无关，主要为上游/服务器/AP 调度波动叠加固件 3.4ms/PPDU TX 前等待。
- 稳定性：重连后累计 `MtkTcpDiag rx bytes≈1.44GB, gap=2, dup=3`；`MtkRing bus=0 mism=0`、`MtkWpa rx_err=0`、`dec fast all`、TX BA `act0=1`；en3 空闲 ping avg 6.0–6.2ms（en2 ~2.0ms）；P8 扫描收敛后 en3 全信道 burst ~1.7s（1×bgscan 0.406s dwell 60ms + 12×0.105s），扫描期间 en3 ping avg 11.45ms/max 115.6ms（单 bgscan 窗口），手动 `cw_scan_en3` 总 ~1.5s。
- 结论：**P7 条件性达标（≈0.90 阈值边界，持续监控）**；TX A-MPDU BA 已把吞吐提升 +25–30%。注：2026-12-24 23:30 的 §5.7 发现原“~3.4ms/PPDU 固件固有等待”实为 mt7916 偏移误用 + ODTR + AGG PCR1 未初始化，修复后 tx_delay=3–4、en3 ping ~2.7ms（见 §5.7）。

### 5.7 2026-12-24 23:30 根因定位与修复（Task 1 解决：mt7916 偏移 + ODTR + AGG PCR1）

**结论：原“~3.4ms/PPDU 固件/MAC 固有 TX 前等待”并非硬件限制，而是三层可修复的寄存器/初始化问题。修复后 tx_delay 105–107 → 3–4 units（≈0.1ms），ping en3 ~6.0ms → 2.6–2.8ms（接近 en2 ~1.9ms）。**

- **① TMAC/AGG/ARB 实际寄存器布局是 mt7916 而不是 mt7915/mt792x**（BN0 LMAC 0x820e 扫描 + MTRD/MTRW 实证；旧偏移读回全 0、写入无效）：
  - `TMAC`: CDTR=0x40c8（默认 0x006001ce）、ODTR=0x40cc（默认 0x00380078）、ATCR=0x400c（0x00f00001）、TRCR0=0x4010（0x82783c82）、ICR0=0x4014（0x090a0854）、ICR1=0x4018（0x00000140）、TFCR0=0x40e4（0x9240fff8）、CTCR0=0x4114（0x00060000）。
  - `AGG`: PCR0=0x2040（PCR1=0x2044）、AWSCR0=0x2030..、ACR0=0x2054（0x004b0049）、ACR4=0x205c、MRCR=0x2068（0x04001f40，清零会 TX 停滞）、ATCR1=0x21a4、ATCR3=0x21a8（0x7e000000）。
  - `ARB`: ARB_SCR=0x3000（0xf0007000；置 TX/RX_DISABLE bits8/9 会 TX 停滞）、ARB_DRNGR0=0x31e0、ARB_AC_MODE=0x315c。
  - 驱动 `mtk_mwx_reg.h` 宏、`macSetTiming`/`macSetSlot`、`MtkRegDump` 均已改为上述偏移；`macSetTiming` 按 mt7916 分支写 5G EIFS84/SIFS10/slot9，2.4G ICR1=314/EIFS78/SIFS10/slot20。
- **② ODTR 真实值控制 ~1ms 等待**：默认 0x00380078（high16=0x38）→ txdel 107；Linux 规范 `ofdm=0x001c003c`（high16=0x1c, low16=0x3c）→ txdel **74**、ping 6.0→5.0ms；high16 每 -1 ≈ txdel -1 unit；high16≤0x0c 或 low16=0 会 TX 停滞（MTRW 8s auto-revert 可恢复）。默认 CDTR 0x40c8 对 OFDM 无影响（high16 0..0x60 测试不变）。
- **③ AGG PCR1 复位值 0x1 造成剩余 ~2.3ms 等待**：`PCR1 (0x820e2044) = (RTS0_NUM_THRES<<23?) | RTS0_LEN_THRES`，boot 时固件默认 **0x00000001**；Linux `mt7921_mac_init()` 通过 `MCU_EXT_CMD(PROTECT_CTRL)=0x3eed` 发送 `{prot_idx=1, band=0, len_thresh=0x92b, pkt_thresh=2}` → 正确编码 **0x0100092b**。实测直接写 PCR1：
  - 0x00000001（默认）/0x0000092b/0x01000000/0x000fffff/0x7f800000 → txdel 73–75、ping 4.9–5.3ms；
  - **0x0100092b** → txdel **3–4**、ping **2.7–2.9ms**（0x7f80092b/0x7fffffff/0x0100ffff 等哨兵值也可，但 Linux 规范值 0x0100092b 最合适）。
  - 注意：`hwMacInit()`/`assocSetup()` 发送的 MCU PROTECT_CTRL 命令在固件返回 rv=0 后并不保证 PCR1 留存（boot 后读回仍为 1，被 `mcuSetMacEnable`/CHANNEL_SWITCH 等后续流程复位）。最终修复是在驱动关键节点**直接写硬件寄存器**：`macApplyRtsThresh()` 写入两 band `MT_AGG_PCR0(b,1)=0x0100092b`，调用点为 `macSetTiming()`（每次成功 CHANNEL_SWITCH）、`assocSetup()`（STA_REC 更新成功后）、`S_RUN`（宽度/EDCA/STA_REC 更新后）；并加 `pollRx` **2s 自愈 watchdog**（`fMacInited && fFwLoaded && !fMcuCoredump`，若读回 !=0x0100092b 则重写并上报 `MtkRtsThresh="watchdog old=.. now=.. fixes=N"`；MTRW 正实验该地址时跳过）。
- **真机验证（2026-12-24 23:29，boot 23:22:10，kext `b79e840c…` 999 符号）**：
  - `MtkProtectCtrl="ok rv=0 pcr1=0100092b"`；`MtkRtsThresh="run b0=00000000 b1=0100092b fixes=0"`；`MtkRegDump pcr0b=0100092b`、`acr=004b0049`、`arb=f0007000`。
  - `MtkHwTiming txdel=3 raw=42008509`；`MTBX4` burst txdel 3–4（4/4 done）。
  - ping en3 20 包：min/avg/max **1.910/2.789/3.489ms**（0% loss），后续三轮 avg 2.767/2.813/2.645ms；同 boot en2 avg 1.881ms。
  - 3-run bench：en2 中位 30.72MB/s、en3 中位 23.45MB/s（ratio 0.763；en3 单次 21.01/23.45/27.52MB/s，无 timeout；吞吐仍随 AP/上游环境波动，与延迟修复无冲突）；WPA2/TX BA/TX/RX 正常，无 panic。
- **其它已排除项（本轮补充）**：ICR0 slot0 可再降 ping ~0.6ms（4.42 vs5.02）但非标准且吞吐无明确收益→保持规范 slot9；EDCA aifs0 无益、aifs2 变慢；TFCR0=0/ATCR/CDTR/TRCR0/CTCR0 无更低等待；ARB 0x3150=0 会停滞（恢复）；ARB/AGG 其它未公开寄存器（0x3154/0x3158/0x3160/0x3010/0x31f8/0x4364/0x4388/0x4398/0x43a0）A/B 无变化；ARB PCR0(0) 清零/PTA 无影响；AWSCR mt7916 0x2030..0x203c 逐清零无影响。

**最终结论（2026-12-24 23:30）**：P7 的延迟瓶颈已解决；TX A-MPDU BA 与正确时序/PCR1 共同作用，en3 空闲 RTT 已接近 Intel（2.6–2.8ms vs 1.9ms）；吞吐基准仍受 AP/上游环境与 en2 波动影响（23–30MB/s 区间），后续以固定 BSSID/本地基准与 RX/聚合优化继续监控。

### 5.8 Task 1 最终验收摘要（2026-12-25）

- **根因修复（kext `b79e840c…`→后续 `77c048d0…`/`9a79690f…`）**：MT7922 TMAC/AGG/ARB 实为 mt7916 偏移；Linux 规范 ODTR `0x001c003c`；AGG PCR1 `0x0100092b` 在 `macSetTiming`/`assocSetup`/`S_RUN` 直写并加 `pollRx` 2s watchdog（`MtkRtsThresh fixes=0` 长期稳定）。
- **延迟**：`MtkHwTiming txdel 3–4`（原 105–107）；ping en3 20 包 **min/avg/max 1.910/2.789/3.489ms**，后续三轮 avg 2.767/2.813/2.645ms（同 boot en2 1.881ms），0% loss；重连（`networksetup off/on`，恢复 5–10s）与 power-resume 后 PCR1/时序/延迟保持（`MtkPmResume drv=0 dma=0 ds=0 hif=60 reinit=0`、`MtkRatePwr=ok`）。
- **吞吐（环境相关）**：`pcr1_recovered` 3-run en3 中位 26.04MB/s vs en2 21.61（ratio 1.205）；`post_ccmp_verify` en3 中位 24.06 vs en2 31.47（ratio 0.765，en2 偏快）；en3 单次 19–34MB/s；AP `.54` 偶发降速到 2SS VHT80 MCS4–8（数分钟恢复 MCS9）属 AP RA/环境，不是驱动回归。
- **功耗/硬件 offload**：~~硬件 CCMP 暂不可用~~ → **2026-12-25 已打通并设为默认**（见 §5.14：WTBL 嵌套 TLV 修复后硬件解密/加密正常，`hwdec==prot_rx`、`wepfail=0`、软件 AES 旁路；默认 `DCR0=0x34200`，`MTHW0` 可回退软件 CCMP）；TX 聚合实测 ~2.14 MSDU/PPDU、TX 空口 <0.5%，不做 A-MSDU TX；dynamic PS/deep-sleep 在 15s 空闲后首包延迟 2–3ms 无异常，但功耗未量化且 poll 可能阻止深睡，暂保持 PS awake。

### 5.9 2026-12-25 漫游/BSS 选择与弱信号重扫（Task 4）

- **BSS 评分**：`ieee80211_node.c` 新增 `ieee80211_bss_bw_bonus()`（VHT160 +12 / VHT80|80+80 +6 / VHT20|40 或 HT40 +3/2 / HT20 +1）；`ieee80211_ess_calculate_score()` 加带宽分（VHT160+6、VHT80+4、HT40+2/HT20+1）与 5GHz ch≥149 +1；`ieee80211_node_choose_bss()` 的 5GHz 候选比较和 5G/2G 回退比较纳入 `hi?8 + bw`，保持 ch149 `.54` 默认选择（与修复前一致，无回归）。
- **弱信号重扫**：net80211 beacon RSSI 阈值（`ic_max_rssi=67`，5GHz 40% ≈ -74dBm、2.4GHz 50% ≈ -67dBm）→ `ic_bgscan_timeout` → `ieee80211_begin_bgscan()` → `mtk_bgscan_start`。当前 AP RSSI -40~-50dBm，弱信号阈值需弱场环境实测。
- **roam bgscan 全信道修复**：`pollRx` 中 roam bgscan（`F_BGSCAN` 且无 `F_DISABLE_BG_AUTO_CONNECT`）强制 `mcuHwScanChans(NULL,NULL,0,60)` 全信道；locationd/cache bgscan 保留 `fBgScanNchan` 子集。此前子集残留导致 roam 扫描漏掉 ch44 `.53`。
- **诊断与强制标记**：`MTRM` 触发 `ieee80211_begin_bgscan()`；`MTBP<12hex>b` 走 roam bgscan 以验证 `ieee80211_end_scan` → `ieee80211_node_switch_bss` 切换；`MtkBgScan` start/end 带 `roam=%d chan=%d`，`MtkRoam` 每秒上报 `rssi_ok bgfails bg dis reqs runs ok`。
- **真机验证（2026-12-25 00:40，kext `f069241b…` 999 符号）**：
  - `MTRM`：`MtkBgScan start runs=2 roam=1 chan=0` → `end done=1 runs=2 ok=2 roam=1 state=RUN`；`MtkRoam bgfails=1 bg=0 dis=0 reqs=1 runs=2 ok=2`；同 AP 未切换、未掉线，NewState 不变。
  - `MTBPe89f80e87353b`：约 8–12s 完成切换；`MtkStaUpd bss=e89f80e87353`、`MtkBss bssid=...53 cf1=5210 aid=2 txmcs=9`、`MtkNewState n=10 scan=1 auth=3 assoc=3 run=3`、`MtkAssocSetup flags=0x326a0801`、`MtkWpa eapol_tx/rx=5 port=1`、`MtkRoam rssi_ok=1 bg=0 dis=0 bgfails=0`；ifconfig active、IP 10.67.1.81 恢复、ping 6 包 0% loss min/avg/max 3.65/4.31/4.83ms、system_profiler ch44 VHT80 MCS9 867Mbps。
  - 清除 pin：`MtkBssPin="cleared fixes=0"`、`MtkAssocSetup flags=0x726e0001`（无 DESBSSID）、默认回 `.54`、ping 4 包 0% loss 2.31/2.61/3.11ms。

### 5.10 2026-12-25 2.4GHz + MTK 蓝牙共存基线 / 评分回归 bench

- **评分/bgscan 回归 bench**（`post_roam_r42`，5GHz `.54`，3-run）：en2 10.71/21.95/15.07（中位 15.07，mean 15.91）vs en3 19.62/29.16/22.29 MB/s（中位 **22.29**，mean 23.69），ratio 中位 **1.479**；en3 无 timeout/错误，评分/bgscan 改动未引入吞吐回归（en2 该窗口偏慢）。
- **2.4GHz 关联**：`MTBPe89f80e87352` 固定到 ch3 `.52` 成功（`phyd=0xe chw=1 htcap=0x082d cf1=2422 aid=9`，`MtkChanSet band=0`，`MtkAssocSetup flags=0x726c0801 nrates=12`）；`MtkRing rxrate` 显示 `mode=0 idx=0 nsts=1`；IP 保持 10.67.1.81。
- **延迟/吞吐（蓝牙 On）**：ping 8 包 0% loss min/avg/max **3.07/7.98/35.81ms**（后续 10 包 avg 6.73ms/max 14.23ms）；`pin2g_bt_on` bench en3 4.39/3.75 MB/s（中位 4.07）vs en2 19.35/18.77（中位 19.06，ratio 0.213）；curl 单次 6.75MB/s。RSSI -33dBm 很强，低吞吐主要为 2.4GHz HT20 AP 空口/BT 独立射频/环境干扰；`MtkRxAgg` 该窗口 `ht=0`、vhtother/legacy 增长、ampdu 平均 ~1.0 MPDU/PPDU。`MtkHwTiming txdel` 关联后为 3–4/41（握手期 fixed CCK 帧曾报 602）。
- **蓝牙**：独立 USB MT7922 dongle（`SimpleMtkBtFw`，CSR-external 形态）；`system_profiler` Address `02:1A:7D:DA:71:2A` / State On / Chipset THIRD_PARTY_DONGLE / Firmware v9489 c6166；`MtkBtLastError=none`。与 PCIe Wi-Fi 无共享 PTA；未连接耳机（REDMI 未连接），A2DP/BLE 流量并发与睡眠唤醒 Wi-Fi+BT 同时恢复待后续验证。
- **恢复**：全 0 清除 pin → 5GHz `.54`，ping 5 包 0% loss 2.40/3.35/4.73ms。

### 5.11 2026-12-25 P9a/WCL/MTBP 扩展与最新真机回归

- **bundle `3349df2f…`（999 符号）真机验证**：`SUMMARY: PASS`、`MtkFw=ok`、`MtkFwVer/MtkFwBuild=20261202143312`、`MtkFwSel="WIFI_MT7922_patch_mcu_1_1_hdr.bin"`、`MtkHwType=MT7922`、`MtkChanCap vht160=16 vht80=24 ht40=24 c5g=25`；`.54` VHT80 MCS9（`cf1=5775`）、`MtkRtsThresh b1=0100092b fixes=0`、`MtkProtectCtrl=ok pcr1=0100092b`、`txdel=3–4`、ping 8–10 包 0% loss（avg 2.7–3.1ms）。
- **吞吐回归**（`post_bundle_r69` 3-run）：en2 中位 30.45MB/s vs en3 中位 **29.52MB/s**（29.92/24.46/29.52，ratio 中位 **0.969** / mean 1.014）；`monitor_r73` 2-run en3 中位 27.62（ratio 0.860）；`monitor_r77` 2-run en3 中位 28.13（ratio 1.065）。
- **MTBP / 漫游 / 2.4GHz+BT**：pin `.53`→ch44（`cf1=5210`、`fixes=1`、ping 0% loss）与清除回 `.54`（`cf1=5775`）正常；`MTRM` roam bgscan `roam=1 chan=0` 同 AP `bgfails=1`、未掉线；pin `.52` 2.4GHz ch3 约 14s 完成关联（10s 采样落 ASSOC 过渡态）、ping 0% loss avg 8.44ms（BT On），清除恢复 `.54` 后 bench en3 28.13MB/s。
- **power toggle / P8 扫描**：`networksetup off/on` 约 3–5s 重连（短暂 SCAN/重认证过渡），最终 `MtkWpa pair/group/port=1`、ping 0% loss 2.8–3.2ms；`.tmp/cw_scan_en3` `count=4`、`MtkBgScan runs=3 ok=3 skip=24 roam=0 state=RUN`。
- **event**：00:45 warm reboot 后曾一次不亮屏（硬重启恢复）；日志显示未进入 macOS 电源管理、无 panic，判定 OpenCore/固件/AMD GPU 显示初始化阶段偶发；后续两次 `auto_reboot`（07:23、07:46）均正常亮屏。

### 5.12 2026-12-25 08:06 bgscan 标志泄漏修复（`DISABLE_BG_AUTO_CONNECT` 粘滞）与真机验证

- **问题**：稳态 `MtkRoam dis=1`（无 bgscan 运行）——`ieee80211_begin_cache_bgscan()` 是唯一置位点；当驱动拒绝/冷却（skip）、HAL `pollRx` 发送失败或无法启动、或 `handleBgscanStart()` 在 `fBgScanActive` 时返回 0 却不置 `fBgScanReq` 时，`F_BGSCAN` 被清但 `F_DISABLE_BG_AUTO_CONNECT` 残留，导致 auto-connect 禁用标志粘滞并可让后续缓存扫描/漫游分类异常。
- **修复**（bundle `91212e79…`，999 符号）：`ieee80211_begin_bgscan`/`begin_cache_bgscan` 启动失败时清 `DISABLE_BG_AUTO_CONNECT`；`ieee80211_node.c` join_bss 离开 RUN 时同清 `F_BGSCAN|DISABLE`；`MtkMwx::handleBgscanStart` 在 `fBgScanActive` 时返回 `EOPNOTSUPP`；`pollRx` bgscan 失败/无法启动分支同清两标志。
- **真机验证**（新 boot 08:02，`SUMMARY: PASS`，无新 panic）：基线 `.54` VHT80 MCS9（`cf1=5775`）、`MtkRtsThresh b1=0100092b fixes=0`、`txdel=3`、WPA pair/group/port=1、`MtkRoam dis=0`、ping 0% loss（avg 1.96ms）。`MTRM`：`runs=2 ok=2 roam=1`、同 AP `bgfails=1`、`dis=0`、无断链。`MTBP …53b`：`.54→.53`（`cf1=5210`、WPA 重认证、ping 0% loss 2.17ms）、`dis=0`；全 0 清除 9s 回 `.54`（`fixes=0`、`dis=0`）。CoreWLAN 扫描：`runs=4 ok=4 roam=0`、`dis=0`；连续 3 次扫描触发冷却跳过（`skip 12→18`、`runs 5 ok=5`）后仍 `dis=0`（修复前此处残留 `dis=1`，确认修复生效）。
- **测试**：`tools/tests/wcl_host_test.cpp` 扩展 ScanRequest/通道位图边界断言（restricted 位图、196 上边界、channel 0 与 2G/5G/6G flag 过滤、count>400/SSID>32/type 0/5/截断拒绝、count=0），`sh tools/run_host_tests.sh` ASan+UBSan 通过（`HOST_TESTS_OK`）。
- **跨系统构建**：修改后 Sonoma clean 999 符号、`sh tools/build.sh sequoia`（1050 符号，`AIRPORT_WCL`）、`sh tools/build.sh tahoe`（1050 符号，`AIRPORT_WCL`）均构建且 `check_kext.py` 通过（2026-12-25 08:07）。

### 5.13 2026-12-25 P9a-2 同族固件 + P9a-5 MT7902 DMA 布局接入与真机回归

- **P9a-2 固件**（用户授权第三方镜像+完整性校验）：MT7961/MT7961_1a/MT7902 共 6 blob 来自 pop-os/endlessm 镜像，并与 Debian `firmware-mediatek_20261124-1_all.deb` 三方 SHA256 一致、trailer/区域结构校验通过；`fw/SHA256SUMS` 8 行、`fetch_firmware.sh` 逐文件校验+kernel.org 主源/镜像回退、`FwBinary.cpp` 8 blobs；bundle `47ec0cba…`（999 符号）真机启动 `SUMMARY: PASS`、`MtkFw=ok`、`MtkFwSel="WIFI_MT7922_patch_mcu_1_1_hdr.bin"`、`MtkFwVer/Build=20261202143312`、`MtkHwType=MT7922`、`.54` VHT80 MCS9、`fixes=0`、`txdel=3`、ping 0% loss；8-blob 下 Sonoma 999/Sequoia 1050/Tahoe 1050 构建通过。
- **P9a-5 DMA 布局**：`MwxDmaLayout.h`（MT7902 TX MCU 环 15/`0xd43f0`、RX ring0 512 共享 Rx Event+Tx Done、无 MCU-WA 环、prefetch 表、清 WM2 IRQ 位；默认 3 型号与旧硬编码等价）接入 `mwxDmaInit`/`mwxRxFill`/`mwxDmaResume`/`mcuPollRx`；`mwx_dmalayout_test.cpp` 加入 host 测试；bundle `feebe14b…`（999 符号）真机重启 `SUMMARY: PASS`、`MtkDma=ok`、`MtkDmaRings=6`、`MtkRxFill=ok`、`MtkFwSel=MT7922`、`.54` VHT80 MCS9、`fixes=0`、`txdel=4`、WPA pair/group/port=1、ping 0% loss；CoreWLAN 扫描 `runs=2 ok=2`、`MTRM` roam `runs=3 ok=3 roam=1 bgfails=1 dis=0`、无断链。
- **吞吐/健康采样**：`monitor_r107` 2-run（空闲预检干净）en2 中位 28.20MB/s vs en3 中位 **25.63MB/s**（28.04/23.22，ratio 0.909，无 timeout，`.54` cf1=5775）；`monitor_r114` en3 中位 26.07（ratio 0.786）；系统索引活动平息后空闲窗口 `monitor_r127`：en2 中位 29.10 vs en3 中位 **29.04MB/s**（30.36/27.73，ratio **0.998**，无 timeout，`txdel=3`）；`monitor_r137`：en2 中位 27.46 vs en3 中位 **26.23MB/s**（31.48/20.98，run1 251.9Mbps 为本 boot 最高单次，ratio **0.955**，run2 两接口同步回落属上游波动）；`monitor_r144`（空闲窗口）：en2 中位 28.06（30.63/25.50）vs en3 中位 **30.42MB/s**（30.37/30.48 两次极稳，ratio **1.084**，en3 反超）；`monitor_r154`：en2 中位 33.46 vs en3 中位 **28.55MB/s**（27.77/29.33，两次 `rx_gap=0/rx_dup=0`，ratio **0.853**）；`monitor_r163`：en2 中位 30.54 vs en3 中位 **26.30MB/s**（26.31/26.29 极稳、两次 `rx_gap=0/rx_dup=0`，ratio 0.861）；`monitor_r167`：en2 中位 28.04 vs en3 中位 **28.34MB/s**（27.39/29.30，两次 `rx_gap=0/rx_dup=0`，ratio **1.011**）；`monitor_r178` 瞬态低值（en3 中位 21.17，17.94/24.39，ratio 0.688）随后 `monitor_r179` 复测恢复（en3 中位 **27.65MB/s**，28.56/26.74，ratio 0.933，gap/dup=0）；Huawei 镜像间歇性停滞期间（en2/en3 多次 rc=28、ping 正常，`curl` 同接口一次 000/一次 200 确认上游问题）切换阿里云镜像 `monitor_r193`：en2 中位 45.17 vs en3 中位 **38.48MB/s**（39.97/36.99，307.8Mbps，两次 `rx_gap=0/rx_dup=0`，ratio **0.852**）；`monitor_r195`（阿里云镜像复测）：en2 中位 50.48 vs en3 中位 **38.55MB/s**（37.73/39.37，308.4Mbps，`rx_gap=0/rx_dup=0`，ratio 0.764，复现一致）；`monitor_r200`：en2 中位 44.95 vs en3 中位 **39.09MB/s**（37.98/40.19，312.7Mbps，`rx_gap=0/rx_dup=0`，ratio 0.870，三次阿里云采样 38.48/38.55/39.09 稳定）；`monitor_r210`：en2 中位 50.65 vs en3 中位 **41.89MB/s**（43.99/39.79，335.1Mbps，单次最高 43.99MB/s，`rx_gap=0/rx_dup=0`，ratio 0.827）；同 boot `MtkTcpDiag` gap/dup 成对重排正常；无新 kernel panic（仅 apfsd CPU 资源诊断）。
- **嵌入固件校验工具**：`tools/verify_fw_embed.py` 解析 `FwBinary.cpp` 8 个压缩数组解压后 SHA256 对比 `fw/SHA256SUMS`（8/8 `FW_EMBED_OK`）；另完成 `feebe14b…` power toggle（`MtkDmaResume cfg=5030b875 base=23f80000` 10s 恢复）与 `MTBP …53b` 切 `.53`/清除 6s 回 `.54` 回归、缓存 bgscan `runs=6 ok=6 dis=0`。
- **持续监控（uptime 1h+，同一 `feebe14b…` boot）**：阿里云镜像 `monitor_r217` en3 中位 39.61MB/s（ratio 0.888）；`monitor_r220` 首次 37.23/29.40（瞬态抖动）复测 37.96/38.67（中位 38.31，ratio 0.802）；`monitor_r222` 33.83/39.90（中位 36.86，ratio 0.740，en2 同期 49.81 偏快）；`monitor_r226` 40.34/39.01（中位 39.67，317.4Mbps，ratio 0.816）；`monitor_r229` 首 run 15.98 抖动复测 38.05/39.56（中位 38.81，ratio 0.779）；`monitor_r233` 37.99/34.82（中位 36.41，ratio 0.869）；`monitor_r237` 38.61/32.10（中位 35.36，ratio 0.730）；所有采样 `rx_gap=0 rx_dup=0`、无 timeout、`.54` cf1=5775、驱动侧 `MtkTx fail=0`/`MtkWpa rx_err=0`（后两轮偏低为环境/空口竞争，en2 仍高）。回归：CoreWLAN 扫描 `runs 8→9 ok=9 skip 48→60 dis=0`；`MTRM` `runs 9→10 ok=10 skip 66 roam=1 bgfails=1 dis=0`；uptime 1:18 无断链/无新内核 panic，`netstat -I en3 -b` `Ipkts=1567719 Ierrs=0 Oerrs=0 Coll=0`；蓝牙 `State: On`；跨目标构建 Sequoia/Tahoe 1050 符号通过（Sonoma Release 仍 `feebe14b…`）。后续 `monitor_r240` en3 34.77/39.45（中位 37.11，ratio 0.868）；uptime 1h20m 再次 power toggle（`networksetup -setairportpower en3 off/on`）：约 8s 恢复 `RUN`/IP，`MtkDmaResume="cfg=5030b875 base=23f7c000"`（`mwxDmaResume` 记录本次重分配 DMA 基址）、`MtkDma=ok`、`MtkRxFill=ok`、WPA 重认证 `19/19 pair/group/port=1 rx_err=0`、`MtkRoam dis=0`、ping 0% loss；toggle 后 CoreWLAN 扫描 `count=4`、`runs 12 ok=12 skip 78 dis=0`；toggle 后 bench 恢复并走高：`monitor_r243` en3 中位 **40.50MB/s**（39.24/41.76，324.0Mbps，ratio **1.012** 反超 en2 40.02），`monitor_r247` en3 中位 **41.75MB/s**（41.12/42.39，334.0Mbps，单次最高 42.39，ratio 0.831），均 `rx_gap=0 rx_dup=0`、无 timeout。（注：power toggle 硬件重初始化后 `MtkRxFrames` 计数从 0 重新开始，`MtkTx` 保持累计，属预期。）toggle 后继续采样：`monitor_r253` en3 中位 33.62MB/s（35.04/32.21，ratio 0.805）；`monitor_r256` 中位 **38.68MB/s**（38.23/39.13，309.5Mbps，ratio 0.866）；`monitor_r261` 中位 **39.66MB/s**（39.48/39.85，317.3Mbps，ratio **1.065** 反超 en2）；`monitor_r264` 中位 37.10MB/s（41.54/32.65，ratio 0.731）；`monitor_r267` 中位 **40.67MB/s**（42.50/38.85，325.4Mbps，ratio 0.967）；`monitor_r269` 中位 36.90MB/s（32.98/40.82，ratio 0.784）；均 `rx_gap=0 rx_dup=0`、无 timeout。toggle 后回归：`MTRM` `runs 13 ok=13 skip 84 roam=1 bgfails=1 dis=0`；CoreWLAN 扫描 `count=5 runs 14 ok=14 skip 84 dis=0`；`MTBP e89f80e87352` 2.4GHz 切换约 4s 关联（`cf1=2422 chw=1 htcap=0x082d aid=8`，`MtkWpa 21/21`，ping 0% loss），清除 6s 回 `.54`（`cf1=5775`，`MtkWpa 23/23`，ping 0% loss，`MtkBssPin cleared`）；重关联后 `MtkRxFrames` 计数重启、无丢帧。后续采样：`monitor_r274` en3 中位 36.60MB/s（38.25/34.96，ratio 0.838）；`monitor_r278` 中位 **39.95MB/s**（40.24/39.67，319.6Mbps，两次差 0.57，ratio 0.794）；`monitor_r282` 中位 38.42MB/s（38.25/38.59，307.3Mbps，ratio 0.790）；均 `rx_gap=0 rx_dup=0`、无 timeout。同日复验：蓝牙 dongle 属性 `MtkBtLastError=none`、`MtkBtBdAddr=02:1a:7d:da:71:2a`、`MtkBtShape=csr-external`；workspace Sonoma 增量重建成功且二进制哈希仍 `feebe14b…`（无 `__DATE__/__TIME__` 依赖，可复现）；uptime 1:40 无断链、无新 kernel panic。


### 5.14 2026-12-25 13:45 硬件 CCMP offload 打通并设为默认（WTBL 嵌套 TLV 布局修复 + 默认 DCR0）

- **根因 1（关键 BUG）**：`mcuStaUpdate`/`mcuStaBssUpdate` 构造 `STA_REC_WTBL` 外层 TLV 时预分配了嵌套空间（`sizeof(*wtbl)+48+12+12` / `+gen+rx+htr`，84B/52B 全零），随后又用 `mtk_append_tlv` 把 nested WTBL TLVs（GENERIC/RX/HDR_TRANS/SMPS/HT/VHT）追加到外层之后 → 固件在外层 TLV 内看到的是 72B/40B 零洞，真正的嵌套 TLV 落到外层之外成为非法顶层 TLV；数值证据 `MtkStaUpd len=248`（应为 176）、`MtkBssWtbl len=100`（应为 60）。修复：外层只分配 `sizeof(*wtbl)`，追加嵌套后 `wtbl->h.len = off - wstart`、`tlv_num=wnum`（与 Linux `mt76_connac_mcu_add_nested_tlv` / OpenBSD `wtbl->len += wlen` 一致）；`mcuStaBssUpdate` 同步修复。
- **修复效果（软件 CCMP 基线）**：`MtkStaUpd len=176`、`MtkBssWtbl len=60`；RX 描述符 `rxd1=0x80803801`（WLAN_IDX=1 命中 WTBL 地址查找；此前恒 0x3ff）、`rxd2=0x0000cd40`（bit25 HDR_TRANS_ERROR 清零）；组播 `rxd1=0x...3813`（WLAN_IDX=19）。
- **硬件解密打通（MTHW1/MTHW2）**：`MtkKeyPair ok op=add kid=0 wcid=1`、`MtkKeyGroup ok op=add kid=2 wcid=19` 后 `MtkWpa hwdec` 增长且 `wepfail=0`、`cr[nokey=0]`、`decerr=0`；硬件解密后 `rxd1` SEC_MODE=4、KEY_ID 命中、CM/CLM=0，帧内 CCMP 头/MIC 被剥离直接交付明文 LLC/SNAP；`MtkTiming dec` 计数归零（`dec[avg_us=0 n=0]`，软件 AES 完全旁路）。
- **吞吐问题与定位**：`MTHW1`（DCR0 置 DAMSDU_EN+`RX_HDR_TRANS_EN`=0xbc200）虽能解密但每个 SN 相邻重复两份（`MtkSnTrace: 2152,2152,2153,2153,...`），`sn dup == RxAgg same-ts == BA below (+1571)`，curl 仅 1.67MB/s；`MTHW2`（保持默认 DCR0=0x34200）SN 严格递增、`dup +0`、无重复，2s curl 完整下载 41.1MB（41.0MB/s）。结论：硬件 CCMP 需保持 `DAMSDU_EN`/`RX_HDR_TRANS_EN` 清零（WTBL `no_rx_trans=1`）。
- **默认启用改动**：`fHwCrypto=true` 默认（`MTHW0` 运行时回退软件 CCMP）；诊断抓取隔离到 `fHwDbg`（`MTHW1/2/3` 自动开启、正常路径零开销）；组播/广播 TX 使用 `tx_wcid=MWX_WTBL_RESERVED(19)`（匹配 BSS WTBL 的组密钥，等价 Linux `bmc_tx_wlan_idx=19`）；`hwMacInit`/初始化写入 `MtkHwCrypto` 状态属性。
- **真机验证（bundle `2e61a0b2…`，1000 符号，默认硬件 CCMP 首启）**：`SUMMARY: PASS`；`MtkKeyPair/KeyGroup op=add status=0x0`、`MtkBssWtbl ok len=60`、`MtkStaUpd len=176`、`.54` VHT80 MCS9、`MtkRtsThresh fixes=0`、en3 DHCP 10.67.1.81、bound ping 4/4 0% loss；`hwdec==prot_rx`（776→30116）、`wepfail=0 decerr=0`、`MtkTiming dec n=0`。
- **基准**：`hwccmp_default_r1`（阿里云，2-run，en2 vs en3）：en2 45.73/48.30（中位 47.02，376.2Mbps）vs en3 **43.60/44.39（中位 43.99MB/s，351.9Mbps）**，ratio 中位 **0.936**，`rx_gap=0 rx_dup=0`；对比软件 CCMP 中位 38.4MB/s（ratio 0.808）提升约 +15%，与 Intel 差距缩小至 ~6%。`hwccmp2_r1`（MTHW2 运行时）41.51MB/s ratio 0.824。
- **回归**：CoreWLAN 扫描 `count=6`、`MtkBgScan runs 1→2 ok=2 skip=0→12 state=RUN`、`MtkRoam dis=0`、BSS `.54` 不变、bound ping 0% loss；`MTBPe89f80e87353b` 漫游切换 `.53`（10.9s，ch44 cf1=5210）新 pair/group key `op=add status=0x0`、hwdec 持续、`wepfail=0`、bound ping 4/4 0% loss，清除 pin 6.7s 回 `.54`（cf1=5775 VHT80）重认证成功、bound ping 4/4 0% loss；`MTHW0` 回退软件 CCMP 正常（前 boot 验证）。
- **复测与延伸回归（同一 boot 13:44–13:46）**：`hwccmp_default_r2`（2-run）：en2 43.61/49.40（中位 46.50，372.0Mbps）vs en3 **47.31/48.83（中位 48.07MB/s，384.6Mbps）**，ratio **1.034**（`rx_gap=0 rx_dup=0`；五次 bench 中位 43.99/48.07/47.77/48.36/48.03MB/s（ratio 0.936/1.034/1.029/1.115/1.086；`hwccmp_default_r3`：en2 中位 46.45 vs en3 中位 47.77，382.2Mbps；`hwccmp_default_r4`：en2 中位 43.37 vs en3 中位 48.36，386.8Mbps，单次最高 50.91MB/s；`hwccmp_default_r5`（bundle `3a420fb2…` 新 boot）：en2 中位 44.24 vs en3 中位 48.03，384.3Mbps，`hwdec=29213==prot_rx`，gap/dup=0；r7 en3 中位 46.25 ratio 1.403；同 boot curl 单次 41.1MB/0.809s = **50.80MB/s（406.4Mbps）**；r16 en3 中位 **50.22MB/s（401.8Mbps，单次 51.98/415.8Mbps）** ratio 1.119），与 Intel 持平/略优）；`MTBPe89f80e87352` 2.4GHz 切换 7.1s 到 `.52`（ch3 cf1=2422 HT20、aid=8、pair/group key op=add status=0x0、hwdec 持续、wep=0、ping 4/4 0% loss 3.9–13ms），清除 pin 8.0s 回 `.54`（cf1=5775 VHT80、key seq 5/6、ping 0% loss）；`networksetup -setairportpower en3 off/on`：`MtkDmaResume cfg=5030b875 base=2517d000`、约 20s 重连 `.54`、keys 重装 seq 11/12、`hwdec=30819`、ping 4/4 0% loss；`MtkStaStats` wep/decerr/replays 全 0，无新 panic。
