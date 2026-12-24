# AirportMtk7922 性能优化记录与调优指南

> 适用版本：2026-12-23 优化基线（VHT80 2SS MCS9 / 表驱动 AES + 原地 CCMP / cacheable DMA / RX 热路径去跨 workloop 调用）。
> 目标平台：macOS 14.8.5 Sonoma（Darwin 23.6.0），MT7922 `14c3:0616`（en3），与 Intel AX210 / `AirportItlwm`（en2）共存。
> 当前（含 TX A-MPDU BA 后 23–33 MB/s）的**有效修复下载速率技术路线总结**见 [P7-SPEED-OPTIMIZATION.md](P7-SPEED-OPTIMIZATION.md)；本文档保留详细优化记录、寄存器/固件排查过程与调优指南。

## 1. 结论摘要（真机实测）

| 项目 | 优化前 | 优化后（当前基线） |
|---|---|---|
| 802.11 协商 | HT20 1SS（MCS7） | **VHT80 2SS MCS9（866.7 Mbps）**；HT40 亦验证（`fm=1`，MCS15 2SS） |
| 下载吞吐（单流，短时） | ~1.4–2.5 MB/s（aliyun） | **6.6–9.9 MB/s**（HuaweiCloud 干净路径；Tsinghua/Tencent 0.5–2.3 MB/s 随上游波动） |
| 软件 CCMP 解密 | 80–100 µs/大帧（AES-CT bitslice） | **~20 µs/帧**（表驱动 rijndael，原地解密，`fast=all slow=0`） |
| RX 环 → mbuf 拷贝 | 53–86 µs/帧（uncached DMA 内存） | **0 µs**（cacheable coherent DMA） |
| RX 单帧总处理（`loop_avg`） | 143 µs（下载期） | **~19–23 µs** |
| 空闲网关 ping（en3） | 10–12 ms | **5–13 ms**（0% 丢包） |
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
- **双 Wi-Fi 下载基准（en2 Intel vs en3 MTK）**：`python3 -I tools/wifi_bench.py --runs 3 --secs 3`（可选 `--label`/`--interfaces`/`--max-wait`/`--no-diag`；`--secs` 硬上限 4s，单流、两接口交替顺序、每次前后绑定接口 ping 网关探活，失败最多等 `--max-wait`（默认 12s，兼容 AP 漫游/重绑定与 bufferbloat）后中止；后台流量采样会打 `WARN`；en3 侧记录 `MtkTcpDiag` 增量与 `MtkBss` BSSID/cf1）。输出终端表格 + 摘要（mean/median/min/max 与 `target/ref` 比值），日志与 JSON 写入 `.tmp/bench/bench-<ts>.{txt,json}`。
  - 注意：若屏幕共享（TCP 5900）或其他后台流量正走 en3，会明显压低 en3 测速并使 ping 丢包/延迟升高（观测到 20% 丢包、RTT 170–380ms、en3 吞吐跌至 0–5MB/s）；此时结果只作噪声参考，应在空闲时复测并以 JSON 中 `noise`/`mtk_delta` 判断。
- 诊断快照：`sh tools/perf_probe.sh`（只读打印 MtkStaState/MtkChanCap/MtkChanSet/MtkScanAll/MtkBss/MtkBa/MtkWpa/MtkRing/MtkTiming/MtkTcpDiag/MtkRxTid/MtkTx/MtkTxs/MtkTxCtrl；加 `--curl` 可附带一次 3s 单流下载测试，`--iface` 可指定接口，默认 en3）。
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
- 结论：**P7 条件性达标（≈0.90 阈值边界，持续监控）**；驱动可见寄存器/队列/EDCA/AWSCR/DMASHDL 均已排除，剩余 ~3.4ms/PPDU 为 MT7922 固件/MAC 固有 TX 前等待，已通过 TX A-MPDU BA 聚合摊薄（+25–30%）。
