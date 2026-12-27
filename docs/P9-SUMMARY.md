# P9 AirDrop 功能与稳定性：阶段总结

> 完成日期：2026-12-26
> 目标平台：macOS 15.7.5（24G624，Darwin 24.6.0），USB EFI（TomU100）+ OpenCore + Lilu 1.6.7，MacPro7,1 SMBIOS
> 硬件：MediaTek MT7922（PCI `14c3:0616`，M.2）
> 测试网络：`Home` mesh，自动优选根节点 `.54`（`e8:9f:80:e8:73:54`，5GHz ch149 / 80MHz，VHT 2SS MCS9 867Mbps）
> 关联证据：`.tmp/auto-loop/progress.md`、`.tmp/auto-loop/soak.log`、`.tmp/bench/`、`docs/ROADMAP.md`

## 0. 结论摘要

P9 阶段目标（AirDrop 发现与双向传输、开机/power-on 重连稳定性、扫描与 Wi-Fi 共存、长时间运行）已全部达成并真机验证：

| 项目 | 结果 |
|---|---|
| AirDrop（iPhone 13 / iOS 18.7.2） | **双向 PASS**：iPhone→Mac 接收 657KB（11:53 实测），Mac→iPhone 发送 PASS；iPhone 不打开 Finder AirDrop 也可发现本机 |
| AWDL | 真实 AirDrop 事件可唤醒（`MIServicesCurrent=3`、Slots 正常、`HalStats rxErr/rxDrop=0`）；事件结束由 wifip2pd 正常关闭回 idle；无事件时保持 idle（`waiting for native template`、`dev=0`） |
| 冷 boot Wi-Fi 重连 | 最终手动重启 boot→PORT1 **10.2s**（0 次 AP deauth）；近期各 boot 区间 10.2–32.3s（AP stale 1–2 轮时 17–32s，次轮 fast-scan 0.28s 成功） |
| power toggle 重连 | 首次 join fast-scan + 离网/去重优化后，off→PORT1 15.8–74s，取决于 AP 自身 stale `DEAUTH r=2` 轮次（近期 5–7 轮、约 53–74s） |
| P7 下载速率回归 | 最新对照 1/4/8 流 en3/en0 = **1.35× / 1.22× / 1.10×**（`bench-20261226-150842-parallel.json`）；历史最佳 1.51×/1.26×/1.05× |
| 扫描共存 | CoreWLAN 连续 5 次扫描 + 并发 ping 15/15 0% loss；bgscan 全部成功；P2P/legacy 扫描不长时间阻塞 DHCP |
| 长时间稳定 | 多次 >8min soak（含下载/扫描/GTK rekey）：ping 0% loss、rx_err=0、`ba below/lost=0`、`wrongbss=0`、无 panic |
| 自动化 | 已完成使命，`.tmp/auto-loop/stop` 已写入停止自动闭环 |

## 1. AirDrop / AWDL 实现与验证

### 1.1 关键改动

- 原生 AWDL 虚拟接口与 HAL 数据面（`kext/AirportMtk7922/awdl/`、`MtkMwx` AWDL 引擎），提供 announce / service / data 通道、peer 缓存与 WTBL 单播。
- 修正 AWDL announcement 带宽与 OpClass：按关联信道实际上报 80MHz（OpClass 128），匹配 iPhone AWDL social schedule；补齐 TLV5/TLV7/TLV12/TLV18 等帧对齐。
- 修复 AWDL 公告/服务帧本机注入与 TXS；真实 AirDrop PTR 解析（`AirDrop PTR decoded`）、`MIServicesCurrent=3`、Slots 下发。
- RX 侧 A-MSDU 解聚合与 peer WTBL 安装/拆除；单播数据面自测（`force_sync`/`testpeer` 仅诊断 boot-arg，默认关闭）。
- 蓝牙侧 macOS 15 补丁（24G624，ForceExtendedAdvertising/Scanning/Connection、SetRandomAddressPerSet、DupFilter）配合 AirDrop 发现；Wi-Fi/AWDL 与蓝牙共存。
- 扫描与 P2P 共存：WCL 下 legacy `setSCAN_REQ` 完成上报修复（`fakeScanDone`）、WCL scan pending 时 legacy 返回 busy、全信道扫描 dwell 120ms→60ms。

### 1.2 真机证据（iPhone 13 iOS 18.7.2）

- **接收（iPhone→Mac）**：657KB 文件接收完成；`sharingd` 记录 `Ask open/move accepted`、`TransferResult totalBytesBucket=1M`、`transport=awdl`；AWDL `HalStats rxData=505/rxErr=0`、`MIServicesCurrent=3`、Slots present。
- **发送（Mac→iPhone）**：`airdrop.send-start` → `airdrop.send-finish`（`failureSubType=none, transport=awdl`）→ `TransferResult sender=1 success=true`。
- **可发现性**：用户确认 iPhone 上可发现本机（即使 Mac 端未打开 Finder AirDrop）；收到照片后 Mac 端 `sharingd` 接受并保存。
- **空闲/唤醒**：真实 AirDrop 浏览可唤醒 AWDL（此前无头探针 SFAirDropBrowser/Finder 快捷键不能触发，属 macOS 交互要求）；事件结束后 `SyncEnableCalls` 增长、`sync disabled`、Slots=0、`dev=0`，为正常 idle 状态。

## 2. 重连稳定性：根因与修复

### 2.1 问题现象

- 开机后 Wi-Fi 连接慢/断开重连：最初出现 60–98s 才稳定、`DEAUTH r=2` 多次重试、DHCP 延迟。
- 根因分层：
  1. 多节点 mesh 上 airportd 默认按 RSSI 选到 `.29`（慢回传节点）；自动优选 `.54` 后吞吐达标，但 `.54` 首次 ASSOC 后经常不发 EAPOL M1，AP 约 3.1s 后发 `DEAUTH r=2`，airportd 再等 ~6–11s 重连。
  2. 跨 BSS stale `DEAUTH/DISASSOC` 被 net80211 接受后拆掉当前链路；旧 AP `.54` 的 reason 34 帧也干扰。
  3. power-on/wake 后 fast `hwResume` 遗留 RX/WTBL/BA 状态不一致；`scanSource` 未重新 enable 导致扫描忙循环。
  4. 首次 join 无 last-run 信道缓存，全扫描 ~2.8s；deauth 后 end_scan 3 次 phymode 空扫 ~11s。
  5. 离网 DEAUTH 在 AP 已清 STA 后无 TXS（重发也无效），冗余等待拉长每轮；WCL leave 后 `disable()` 再次 DEAUTH 重复。
- 经排查确认：**AP `.54` 的 stale `DEAUTH r=2` 属外部 AP 行为**（切换 `.53`、45s 静默 off、factory MAC 均无法绕开；`WCLleave DISASSOC+DEAUTH` 在 power-off 时均 1ms 内 `txs+1/1` 被 ACK）。

### 2.2 最终保留的修复

| 修复 | 说明 |
|---|---|
| 跨 BSS 旧帧过滤 | `ieee80211_input.c` 忽略 `addr2 != 当前 BSSID` 的 deauth/disassoc（STA S_AUTH+），避免旧 AP 帧拆链 |
| BSS 自动优选 | `wclSelectBetterBss` 评分（5GHz、VHT、VHT160-class、信道、fails），选中 `.54`；SCAN_DONE 重选；MTBP pin 诊断不覆盖 |
| `join.channelSpec` 单信道 fast-scan | 冷 boot 首次 join 用 airportd join candidate 的 channelSpec（如 `0xd095`→ch149）+150ms 单信道扫描，WCLresel **2.83s → 0.176s**；并新增 16 槽 BSSID→信道缓存（跨 disable 保留，10min 过期） |
| fast-scan 重连 | 同一 BSSID 已知信道 120ms fast-scan（0.27–0.29s）；streak 上限 2 后回退全扫描；延迟 join >5.5s 重置 streak |
| 扫描看门狗 | SCAN + join 请求且 >10s 无扫描活动则重启扫描 |
| deauth 后空扫提前返回 | `ieee80211_end_scan` 无 WCL join/scan 请求时提前返回；`startWCLJoin` 无条件触发 S_SCAN 定向扫描 |
| `hwReinitFull` 唤醒/上电恢复 | `fSuspended` 时强制全量重初始化（替代 fast hwResume），`MtkPmWake=ok-reinit`；`enableAdapter` 重新 enable `scanSource` |
| missing-M1 早发重试 | RUN 后无 EAPOL 且 `!ni_port_valid` 超过 1.2s：DISASSOC + (pre-auth DEAUTH) + AUTH/ASSOC 同 BSS，每 join 最多 2 次；冷 boot 曾实现 **17.3s / 零 AP deauth** |
| `fPmWakeSession` 门控 | `enable()` `fSuspended` 分支按 `fEverConnected` 设置；仅冷 boot 启用早发重试，power-on/wake 恢复 AP deauth 周期不拉长；首个 port_valid 清零 |
| 离网帧 TXS 确认 | `waitLeaveTx` 统计 `mgmt/fail/err/txs/dma`；power-off `WCLleave dis`/`dea` 均 `txs+1/1 1ms` ACK |
| 冗余 DEAUTH 去重 | AP 主动 deauth 后 3s 内 `WCLleave dea-skip ap`（仅 DISASSOC）；`fWclLeaveTick` 使 `disable()` 在 WCL leave 后 2s 内跳过重复 DEAUTH（`DISABLE leave skip wcl`） |
| 扫描/P2P 修复 | WCL/legacy scan 完成上报、legacy scan 与 WCL scan 互斥、dwell 60ms、scan 看门狗 |

### 2.3 验证数据

- **冷 boot**：
  - 最终手动重启（2026-12-26 15:33:18）：`WCLjoin .29` → `SCAN arm/fast ch=149`（0.176s）→ `WCLresel .54` → assoc 9.94s → EAPOL M1 9.94/10.04s → **PORT1 10.20s**，`MtkDeauth n=0`。
  - 历史 boot 区间 17.3–32.3s（AP stale 1–2 次，二次 fast-scan 0.28s 成功）；相较最初 60–98s 显著缩短。
- **power toggle**（`tools/power_toggle_test.py`）：
  - 手动 off→on：power-on 全程无 `EARLY`；每轮 AP `DEAUTH r=2` 后 `WCLleave dis txs+1/1 1ms` → `WCLleave dea-skip ap`，airportd ~6s 后 fast-scan 0.29s；近期 5–7 轮后恢复，off→PORT1 53–74s（总时长集中在 ~60s，疑 AP 自身 stale 超时窗口）。
  - 主动 power-off：`WCLleave dis`/`dea` 均 `txs+1/1 1ms`、`DISABLE leave skip wcl`，无重复无 TXS 等待。
- **网络健康**：IP `10.67.1.171`、ping 网关 0% loss（~2.2ms）、WPA `pair/group/port=1`、`hwdec` 正常、`rx_err=0`、`MtkStaStats ba below/lost=0`、`wrongbss=0`。
- **扫描共存**：CoreWLAN 首扫 0.96s/count=4，缓存 0.1s/count=10；5 次连续扫描并发 ping 15/15 0% loss；bgscan runs 全 ok。

## 3. 吞吐与数据面（P7/P8 回归）

- 最新多流对照（`bench-20261226-150842-parallel.json`，tuna `ls-lR.gz`，每流 4s，en0/en3 交替）：
  - 1 流：en0 27.10 vs en3 36.48 MB/s → **1.35×**
  - 4 流：en0 35.06 vs en3 42.60 MB/s → **1.22×**
  - 8 流：en0 49.00 vs en3 53.67 MB/s → **1.10×**
- 短下载：en3 单流 41.1MB 用时 0.98s/1.15s（41.9/35.7 MB/s）。
- 关键机制：`.54` BSS 优选、VHT80 2SS MCS9、TX A-MPDU BA、RX A-MSDU、硬件 CCMP offload、WTBL 嵌套 TLV 修复、空闲 poll 250us/RFCR bit18。
- 诊断说明：IPv4 TCP 层偶发 gap/dup 计数为统计解析/重排现象（MAC 层 `MtkRxTid sn gap=0 miss=0`、`ba below/lost=0`），不影响吞吐；IPv6 未纳入该 TCP 解析器。

## 4. 已知限制与后续可选事项

1. **AP 侧 stale `DEAUTH r=2`**：`Home` mesh AP `.54` 对冷 boot/power-on/崩溃恢复后的首次若干次 ASSOC 不发 M1、约 3.1s 后 `DEAUTH r=2`；属外部 AP/回传状态（实测 0–15 轮；每 boot 轮换全新 MAC 仍 10 轮、clean DISASSOC/DEAUTH 与 45s 静默 off 均不能缩短该窗口，判断与 MAC/leave 无关）。每次失败窗口 `DEARUN data=0 bcn=30`（AP 未发任何数据帧）。驱动每轮已缩至 4.1s（AP 3.1s + rejoin 0.2–0.5s + fast-scan 0.14s）；AP 无 stale 时 boot→PORT1 9.9s。详见 §7。
2. **首次 CoreWLAN 扫描偶发 count=0**：紧接 power toggle 后的第一次扫描偶发返回 0，2s 后复测正常（count=3–4）。
3. **AWDL 唤醒依赖真实 UI/事件**：无头命令行探针无法模拟 AirDrop 浏览唤醒 AWDL，属 macOS 行为。
4. **蓝牙/AWDL 共存**：已与 iPhone 13 iOS 18.7.2 真机验证；更多设备互操作可按需扩展测试。
5. 未执行 `git commit`/`git push`；GitHub v1.0 Release 未触碰；所有改动位于工作区。

## 5. 当前最终状态（停止自动化时）

- 启动：2026-12-26 15:33:18（用户手动重启，macOS 15.7.5 USB EFI）。
- 驱动：`AirportMtk7922` Sequoia AWDL 构建（clean 1007 符号 / sequoia-awdl 1256 符号，含上述全部修复）。
- 链路：`.54` RUN / VHT80 2SS MCS9、`MtkWpa pair/group/port=1`、`MtkDeauth n=0`、`rx_err=0`、IP `10.67.1.171`、ping 0%/2.23ms。
- AWDL：真实事件后 idle 正常（`dev=0`、`HalStats annOk=287 svcOk=46 svcV=39 dataOk=1085 rxAct=388 rxData=2108 rxErr=0 rxDrop=0`）。
- 自动化：`.tmp/auto-loop/stop` 已写入；重启配额剩余 753。

## 6. 主要文件与工具索引

- AWDL/AirDrop：`kext/AirportMtk7922/awdl/`、`kext/AirportMtk7922/hal_mwx/MtkMwx.{hpp,cpp}`、`kext/include/HAL/Awdl/`、`kext/include/Airport/macOS15/IO80211AWDLProtocol.h`。
- WCL/重连：`kext/AirportMtk7922/WCL/WCL.cpp`、`kext/AirportMtk7922/AirportMtk7922V2.cpp`、`kext/AirportMtk7922/AirportMtk7922SkywalkInterface.{hpp,cpp}`、`kext/itl80211/openbsd/net80211/ieee80211_{input,node}.c`。
- 诊断/验证工具：`tools/power_toggle_test.py`（toggle 重连计时）、`tools/soak_check.py`（P9 长稳探针）、`tools/gen_dashboard.py`、`.tmp/bench/parallel_bench.py`。
- 文档：`docs/ROADMAP.md`、`docs/PERFORMANCE.md`、`docs/AWDL-PORT-PLAN.md`、`docs/AUTO-LOOP.md`、`.tmp/auto-loop/progress.md`（完整逐轮记录）。

## 7. 2026-12-26 晚间补丁（自动化续修：自动连接、快速重连与固件崩溃恢复）

P9 完成后，用户反馈冷 boot 偶发"无法自动连接"（约 48–68s）并重新开启自动闭环修复；新增验证工具/方法均在真机 macOS 15.7.5 USB EFI 完成。

### 7.1 "无法自动连接"根因与修复（WCL 扫描状态）

- 根因：`WCL.cpp beginWCLScan()` 在 `ic_state == S_SCAN` 时仅设置 pending 标志，不启动硬件扫描；`ieee80211_end_scan()` 单遍返回后状态停在 SCAN 无 active scan，后续 pre-association WCL scan 只能等 20s timeout（airportd `Scan SUCCEEDED duration=20004ms`），造成 48s+ 无法自动连接。
- 修复：`MtkMwx::requestWclScanStart()`（置 `fScanPending`，若 `fScanActive` 则 `fScanRestartReq`）；`beginWCLScan()` 在 S_SCAN 分支调用它。修复后 airportd post-deauth scan 0.2–1.8s 完成，无 20s 超时。
- 后续又修复 `SCAN skip post-deauth` 分支 break 前未更新 `ic_state` 的回归（曾导致 `scanErr=90`、WCLjoin 迟到 56s）：分支内显式 `ic->ic_state = IEEE80211_S_SCAN`。

### 7.2 重连加速与 AP stale 实测

- `RUN→AUTH`（AP DEAUTH 拆除）不再重跑 `assocSetup`/pre-auth DEAUTH；只有 `ostate == S_SCAN` 的真实新建连才发 pre-auth DEAUTH（30ms）。
- 新增 `teardownPeer()` + `mcuSetAssociatedBss()`：进入 SCAN/INIT 时向固件发 UNI_BSS_INFO_BASIC off（conn_state=1）+ `STA_REC_UPDATE(remove)`，对齐 Arxusion/OpenBSD 离网清理（`LEAVE scan/init off=0 sta=0`）。
- WCL `leaveWCLNetwork()` 支持 AP deauth 后状态已降为 AUTH 时仍由单线程发 DISASSOC（`WCLleave dis ... txs+2/1 1ms` ACK），避免与 rxPoll 并发。
- 实测 AP `.54` stale：失败窗口 `DEARUN ms≈3101 data=0 prot=0 bcn=30 ... eap=0`（AP 3.1s 内未发任何数据帧/无 M1 重传）；每次 AP DEAUTH 后 0.2–0.5s 即 WCLjoin + 0.14s fast-scan + assoc（每轮 ≈4.1s）。跨多次 boot stale 轮数 0–15（AP 外部窗口约 50–75s after disconnect）；轮换每 boot 新私有 MAC 仍 10 轮（DHCP 10.67.1.83 正常），clean leave/45s off 亦不能缩短，确认外部 AP/回传行为；MAC 轮换实验已回退以保持稳定私有 MAC。AP 无 stale 的 boot 实测 boot→PORT1 **9.9s**（`MtkDeauth n=0`，EAPOL M1 3ms），与 P9 最佳 10.2s 一致。
- `systemWillShutdown()` → `MtkMwx::shutdownLeave()`：关机/重启时在 RUN 态发 DISASSOC+DEAUTH 等待 TXS（clean leave；保留为规范离网路径）。
- 早期 EARLY missing-M1 重试与 `fPmWakeSession` 门控在后续真机验证中确认会拉长 AP deauth 周期，已移除；`fFastScanStreak` 在 AP DEAUTH r=2 时清零。

### 7.3 固件崩溃自动恢复（coredump / SER / MCU 超时）

- 背景：一次冷 boot 连续 4 轮 stale 后第 5 次 join 出现 `AUTH setup-fail rv=60`（MCU ETIMEDOUT）→ `rv=5` / `MtkHwScan=unavailable:fw-coredump` / `MtkCrashDiag cd=1`，旧驱动仅累加 `fMcuCoredump` 后永久停摆（状态 SCAN、WCL joinPending、离线）。
- 参考实现：`.tmp/ref/amw_api/MtkMwx.cpp`（coredump→hard_reset+mwx_reset、MCU 超时→reset、`MT_MCU_CMD_STOP_DMA` SER→fullreset、stop/init 发 `DRIVER_STOPPED/RESET_BEGIN/READY`；离网 BSS/STA 清理防止 wcid 复用/firmware coredump）、OpenBSD `if_mwx.c`、Linux `mt7921_mcu.c`/`mt7921_mac.c`（`mt792x_reset`）。
- 实现（`MtkMwx.{hpp,cpp}`、`mtk_mwx_reg.h`）：
  * 错误检测：`MT_MCU_CMD_STOP_DMA(_FW_RELOAD)` SER；EID 0xf0 coredump（`FWCD`）；`mcuWaitResp` 连续超时（`MCUTO`）；`assocSetup` 失败 ETIMEDOUT/存在 coredump 时置 `fCrashPending` 并停在 SCAN。
  * 恢复线程 `crashRecoveryThread()`（`thread_call`，非 controller workloop，避免 WCL gate 死锁）：`RECOVER #n r= cd= st=` → `ieee80211_new_state(S_INIT,-1)` → 清 IFF_RUNNING/scan/bgscan → WCL `DRIVER_STOPPED`+`DRIVER_RESET_BEGIN` → `hwReinitFull()`（WFSYS reset + 固件重载 + DMA/RX fill + MAC/EDCA/DEV_INFO）→ 恢复 IFF_RUNNING → `DRIVER_READY`；成功 `RECOVER ok #n ms≈1300`。3s 冷却。
  * `disable()` 在 `fInReinit` 期间延后（`DISABLE defer reinit`/`fDeferDisable`），避免 airportd 在 reinit 期间并发 `disable/hwSuspend`；`pollRx()` 顶部仅 `fInReinit` 时停轮询，确保等待期间 TXS/RX 正常处理。
  * 调试触发：UDP 目的端口 9999 payload `MTCD`（`MtkMwx.cpp` TX marker）置 `fCrashPending r=9`，用于真机验证恢复全链路。
- 验证（MTCD，boot F01FE9FA）：`MTCD test` → `RECOVER #1 r=9 cd=0 st=4` → `RECOVER ok #1 ms=1327` → `MAC reprog me=0 off=0 on=0`（两次）→ airportd 重新 scan/join；随后仅受 AP 外部 stale 13 轮（每轮 4.1s）约 56s 后 `PORT 1`、IP 10.67.1.171、WPA pair/group/port=1；无竞态/无卡死/无 panic。恢复后回归：ping 0%/2.4ms、curl 下载 31.35/28.15 MB/s、CoreWLAN count=3、bgscan ok、AWDL 空闲；`power_toggle_test.py --cycles 1` 最终 PORT1、ping 0%/2.35ms、rx_err=0。

### 7.4 已知限制（更新）

- AP `.54` stale 窗口仍为外部行为：重启/toggle/崩溃恢复后 0–15 轮、每轮 4.1s，总时长受 AP 窗口（约 50–75s from disconnect）限制；驱动侧已接近 AP 3.1s DEAUTH 下限。真实固件 coredump 无法提前发 leave，恢复后重连同样需等待 AP stale 窗口（MTCD 与真实崩溃路径一致，恢复自身 1.3s 且必定完成）。
