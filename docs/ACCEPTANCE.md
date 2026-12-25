# AirportMtk7922 验收总结（P0–P5 + 性能里程碑 + P7/P8）

> 环境：macOS 14.8.5 Sonoma（Darwin 23.6.0），OpenCore 引导黑苹果（MacPro7,1，SIP 开启），
> MT7922 `14c3:0616`（接口 en3，真实 MAC `58:cd:c9:21:e2:4b`）+ Intel AX210 / `com.zxystd.AirportItlwm 2.3.0`（en2）。
> 验收标准按用户 2026-12-22/23 放宽口径：冷/热启 1 次无 panic；P5 短时无 panic、power toggle 自动重连、吞吐为参考项。

## 1. 阶段验收矩阵

| 阶段 | 验收项 | 结果 | 关键证据 |
|---|---|---|---|
| P0 | 工程可构建、bundle/符号/匹配项无冲突 | ✅ | `sh tools/build.sh clean` 通过（导出符号 999）；`tools/check_kext.py` 校验 bundle `com.tomheaven.AirportMtk7922`、`IOPCIMatch` 仅 MediaTek Connac2 IDs（`0616/7922/7961/0608/7920/7902`；当前仅 MT7922 内嵌固件并门控绑定）、无 itlwm 遗留符号 |
| P1 | 与 Intel 共存、发布原生 Wi-Fi 接口 | ✅ | `p1_autocheck.sh` `SUMMARY: PASS`：`com.tomheaven.AirportMtk7922` 与 `com.zxystd.AirportItlwm` 同时加载；两个 Wi-Fi 端口（en3 MTK / en2 Intel），`MtkPCIEDeviceWrapper` 存在 |
| P2 | HAL bring-up：chip ID/MAC/固件、无 panic | ✅ | `MtkHwProbe=ok`、`MtkChipId=0x7922`、`MtkMac=58:cd:c9:21:e2:4b`、`MtkFw=ok`、`MtkRxFill=ok`、`MtkDma=ok`；多次冷/热启无 panic（`raw-*.txt` 无 Kernel panic） |
| P3 | 扫描与原生菜单一致 | ✅ | `MtkScanNodes`/`MtkScanAll` 输出周边 SSID/信道/RSSI（Home/Modern/iTV-42NV 等）；CoreWLAN `scanForNetworks` 与 Intel en2 一致 |
| P4 | 5 GHz WPA2-PSK 关联、DHCP、ping | ✅ | `MtkWpa pair=1 group=1 port=1`（EAPOL msg1-4 / tx2 tx4 rx1 rx3）；`MtkAssocSetup=ok`；`MtkStaState=RUN`；en3 获得 `10.67.1.81/24`，`ping -b en3` 网关/公网 0% 丢包 |
| P5 | 数据面：BA/AMPDU 重排、WMM/QoS、重连、无 panic | ✅（放宽标准） | `MtkBa starts=2 bs=2 rv=0 tmo=0`；`deliv[ok dup=0 gap=0]`（CCMP 解密+重排后交付完美）；QoS TID0 A-MPDU；`networksetup -setairportpower en3 off/on` 回归通过（`init=1→scan→auth→assoc→RUN`，WPA2/BA/DHCP 恢复，重连后 9.90MB/s）；无 panic |
| 性能里程碑 | VHT80 2SS MCS9 + 驱动热路径优化 | ✅ | `MtkBss chw=3 vhtw=1 cf1=... cflag`、`MtkChanSet cc=... bw=2`、`rxrate mode=4 idx=9 nsts=2 fm=2`、TXS `rate=0x508`（VHT MCS8 2SS）；干净路径单流 **6.6–9.9 MB/s**；`split[copy=0 prep≤1 loop≈20µs]`、`dec avg≈9–21µs fast=all slow=0`、`ifin_int≈3–7µs` |
| P7 | 下载速率逼近 Intel（工具 `tools/wifi_bench.py`，3s 单流交替） | **达标（2026-12-25 硬件 CCMP 默认启用；持续监控）** | **TX A-MPDU originator BA 默认启用**：port_valid 后立即 ADDBA、`WTBL_BA`/`STA_REC_BA` originator、窗口 clamp 64、去掉 BA_DISABLE，硬件聚合 TX（~2–10 MSDU/PPDU）；en3 单流下载 25–30 MB/s（3-run 常见 21–34 MB/s；`pcr1_recovered` 中位 26.04MB/s ratio 1.205）；多-run ratio 中位约 0.89，随 en2/AP/上游环境波动。**2026-12-24 23:29 原 ~3.4ms/PPDU TX 前等待根因已修复**：MT7922 TMAC/AGG/ARB 实为 mt7916 偏移；ODTR 规范值 `0x001c003c`（107→74）；AGG PCR1 默认 `0x1` → 直接写 `0x0100092b`（`macSetTiming`/`assocSetup`/`S_RUN`/resume + `pollRx` 2s watchdog）；实测 `tx_delay 107→3–4`、`MtkRtsThresh fixes=0`、ping en3 2.6–2.9ms（en2 ~1.9ms）、0% loss。详见 [LATENCY-FIX.md](LATENCY-FIX.md) 与 [PERFORMANCE.md §5.7](PERFORMANCE.md)。 |
| P6 | 进阶功能 | P6a 已实现并回归通过；其余评估后暂缓（2026-12-25 已复核 HE/6GHz/AWDL/WPA3/802.11w 静态评估，见 P6-ASSESSMENT.md 与 TODO） | **P6a 160MHz**：`CMD_CBW_160MHZ=3`、16 个 VHT160 通道（`MtkChanCap vht160=16`）、`ic_vhtcaps` 160 位、`mcuSetChannel`/RLM `WIDTH_160`；80MHz AP 回归通过（VHT80 MCS9 7.52MB/s、无 panic），真实 160MHz 验收待 160MHz AP。WPA3-SAE/6GHz/AWDL 见 [docs/P6-ASSESSMENT.md](P6-ASSESSMENT.md) 暂缓 |
| P8 | 国家/地区识别与定位支持 | ✅（2026-12-24 真机验证） | **① 国家/地区**：HAL 解析 AP 802.11d Country IE（`MtkCountry="cc=US src=1 n=1 hits=..."`），`getFirmwareCountryCode()` 返回学习值 + `IEEE80211_EVT_COUNTRY_CODE_UPDATE`→`APPLE80211_M_COUNTRY_CODE_CHANGED`；bridge `getCOUNTRY_CODE` 对 `"00"/"ZZ"` 回退 `geo_location_cc`；`getLOCALE()` 新增 `mtk7922LocaleForCountry` 映射（JP/KR/ID、EU+CN/HK/MO→ETSI、其余 FCC）。真机：`system_profiler SPAirPortDataType` en3 由 `Country Code: 0` → **Locale FCC / Country Code US**，与 AP Country IE 及 en2 一致；无重连/重扫异常。**② 定位**：实现 `ic_bgscan_start`（关联态固件后台扫描，`MtkBgScan end done=1 ok=1 state=RUN`）+ `setBgscanChannels()` 按请求信道子集扫描（`apple80211_scan_data.channels`）+ `setSCAN_REQ` FAST/PASSIVE 触发 bgscan；关联态 `MtkScanAll` 保持 11–16 节点，CoreWLAN 对 en3 扫描结果 1→15/16。**locationd 实际使用 en3 扫描结果完成 Wi-Fi 定位**：`Apple80211Scan ifname['en3']`（cw_scan_en3，returned 4）→ locationd `WifiService event com.apple.coreWLAN.notification.scanCache resultCount 4` → `WifiLoc usableAps 2 conf 67` → `@ClxWifi Fix 1 / outcome fix`（05:03:46）。限制：双 Wi-Fi 共存时 airportd 的 locationd 定期 live scan 仍按网络服务顺序默认选 en2（en3 为主 Wi-Fi 时直接扫 en3）；CLI CoreLocation 授权为 notDetermined（未授予）。**扫描收敛（2026-12-24 追加验证）**：`APPLE80211_M_SCAN_DONE` 延迟至固件 bgscan 完成后再发（`MtkScanDoneDefer`），并加 4s bgscan 冷却窗口（`bgscanRecent()`/`skip=`）把 airportd 的 channel-subset burst 合并为 1 次固件扫描：开机 AutoJoin en3 全信道 burst 由 13 次扫描/8–9s 降为 **1 次 bgscan 0.406s（dwell 60ms）+ 12×~0.105s（总 1.7s）**，每子集均 `returned 15 results`，locationd `resultCount 9 → usableAps 6 → confidence 75 → @ClxWifi Fix 1 acc 44`（05:20:29/05:20:35）；`cw_scan_en3` 2s（原 8–9s；dwell 60ms 后首子集 0.916s、总 ~1.7s），扫描期间 en3 绑定 ping 20/20、avg 8.3ms / max 48ms（dwell120 版；dwell60 复测 avg 11.45ms / max 115.6ms，原多子集版 avg 90ms / max 286ms）；`MtkBgScan end done=1 runs=2 ok=2 skip=12 state=RUN` |

## 2. 性能里程碑摘要

- 协商路径：HT20 1SS → HT40（MCS15 2SS, `fm=1`）→ **VHT80 2SS MCS9（866.7 Mbps, `mode=4 fm=2`）**；`STA_REC_STATE=ASSOC`、AP AMPDU params、`UNI_BSS_INFO_RLM`+`IFS_TIME`、硬件 RA、`STA_REC_VHT`/`WTBL_VHT`、`PHY_MODE_AC`、S_RUN 重发 chanctx。
- 软件 CCMP：`crypto/rijndael.c` 表驱动 AES（单块 75ns vs AES-CT 457ns）+ 单段 mbuf 原地解密（省去每帧 mbuf/cluster 分配/拷贝/释放，`fast=all slow=0`）。
- **2026-12-25 硬件 CCMP offload 默认启用**：修复 `STA_REC_WTBL` 嵌套 TLV 布局后硬件解密/加密生效（`hwdec==prot_rx`、`wepfail=0`、`decerr=0`、`MtkTiming dec n=0` 软件 AES 旁路）；默认 `DCR0=0x34200`（DAMSDU/HDR_TRANS 位会致 A-MPDU 重复）；组播 TX wcid=19。`hwccmp_default_r1` bench：en3 中位 **43.99MB/s（351.9Mbps）** vs en2 47.02 → ratio **0.936**（软件 CCMP 38.4/0.808）；`.54` VHT80 MCS9、DHCP/IP、bound ping 0% loss、CoreWLAN 扫描、MTBP `.53b`→`.54` 重认证均通过；`MTHW0` 可回退软件 CCMP。
- DMA/热路径：`dmaAlloc` 改 cacheable coherent（`copy_avg 53–86µs→0`）；RX BA 路径去掉每帧跨 IO80211 workloop 的 `timeout_*` command gate 调用（`ba_gap_armed/ba_to_armed` + 节流，`timeout_pending` 直接读）；`MT_TXD5_TX_STATUS_HOST` 仅限 mgmt/ping。
- 实测：同 boot 多镜像 en3（VHT80）：HuaweiCloud **6.6–9.9 MB/s**，Tsinghua 1.16–3.5 MB/s，Tencent 0.56 MB/s（上游/路径差异）；空闲网关 ping 5–13 ms；下载后延迟升高为 AP/上游 bufferbloat（交叉负载实验证实，与驱动无关）。

- **2026-12-25 硬件 CCMP offload 默认启用（P7 最后一块拼图）**：修复 `STA_REC_WTBL` 嵌套 TLV 布局后硬件加解密生效（`hwdec==prot_rx`、`wepfail=0`、`MtkTiming dec n=0` 软件 AES 旁路）；默认 `DCR0=0x34200`（置 DAMSDU/HDR_TRANS 位会致 A-MPDU 重复）；`hwccmp_default_r1..r11` bench（阿里云干净窗口）：en3 中位 43.99/48.07/47.77/48.36/48.03/46.25/47.43/47.97/46.78 MB/s，ratio 0.936/1.034/1.029/1.115/1.086/1.403/1.195/0.972/0.957（稳态 47–48MB/s，与 en2 46–49MB/s 持平/多次略优），curl 单次最高 50.80MB/s（406.4Mbps）；CoreWLAN 扫描、MTBP `.53b`/`.52` 切换、power off/on、2.4GHz HT20 10.66MB/s、`MTHW0` 回退软件 CCMP 均通过。
- **2026-12-25 长时稳定性补充（bundle `3a420fb2…`，boot 13:52）**：自动闭环 r18–r53 bench 常态 en3 42–49MB/s（r42 43.22 vs en2 44.32 ratio 0.975；r43 en3 41.68/48.47 中位 45.08、ratio 1.277 受 en2 慢样本 24.44 放大；r44 en3 49.34/46.49 中位 47.91 vs en2 40.47 ratio 1.184；r45 en3 48.82/38.50 中位 43.66 vs en2 43.71 ratio 0.999；r46 en3 43.89/45.53 中位 44.71 vs en2 48.03 ratio 0.931；r47 en3 48.58/45.53 中位 47.05 vs en2 43.03 ratio 1.094；r48 en3 46.86/46.61 中位 46.73 vs en2 48.36 ratio 0.966；r49 en3 49.81/47.12 中位 48.46 vs en2 48.76 ratio 0.994；r50 en3 38.84/51.13 中位 44.98 vs en2 48.31 ratio 0.931；r51 en3 48.25/49.36 中位 48.80 vs en2 48.58 ratio 1.005；r52 en3 48.41/49.94 中位 49.17 vs en2 52.47 ratio 0.937（en2 run2 快样本 58.49）；r53 en3 41.46/51.12 中位 46.29 vs en2 44.83 ratio 1.033（en2 run1 慢样本 38.05））；5 次 GTK rekey（kid 2→1→2→1→2，2026-12-25 16:50 `op=add kid=2 seq=10`、17:50 `op=add kid=1 seq=3`（`eapol key=5→6`）两次零丢弃，`wepfail=2`/`hwdec==prot_rx-2` 不增、rekey 后 20.6MB / 21.0MB 下载 `hwdec` 与 `data` 分别同步 +7361 / +7582；18:50 `op=add kid=2 seq=11` 期间 `wepfail` 2→4、`hwdec==prot_rx-4`（2 帧在密钥切换窗口未命中硬件解密），`eapol badmic=0`/`decerr=0`/无断链，rekey 后 20.2MB 下载 `data`/`hwdec` 同步 +8716）；3.4GB 持续上行负载（TX 2.55M 帧 `fail=0`、`tx[nombuf/nonode/noauth=0]`）；41MB 限速下载（20MB/s）`rx_gap=0 rx_dup=0`；CoreWLAN 扫描 `scan count=3→5`（17:18 复测 3）、`MtkRoam runs=9 ok=9`；bench r45 期间 `ba[below]` 104→254（迟帧，非错误；r46–r49 及空闲期保持 254 不增；r50 254→287、r51 287→344、18:51 rekey 后验证下载 344→478（r52、r53 期间保持 478 不增），均迟帧非错误，bench 期间 `wepfail` 不增（r45–r51=2、r52–r53=4 均保持）/`decerr=0`）；全程无断链、无新 kernel panic。
- **2026-12-24 TX A-MPDU originator BA（P7 关键突破）**：Linux 对齐的 TX BA 会话（`IEEE80211_C_TX_AMPDU` + port_valid 后立即 ADDBA + `mcuTxBaUpdate` WTBL/STA originator + 采用 AP 响应窗口 64 + 已建立 BA 的 TID 去 `BA_DISABLE`）。硬件将 ACK 帧聚合为 A-MPDU（实测平均 ~3.9–10 MPDU/PPDU，`MtkTxs free retry` 由 ~0.78/msdu 降至 ~0）；en3 单流下载提升到 **25–30 MB/s**（`txba-*`/`p7-*` bench 记录于 `.tmp/bench/`）；重连后自动重新握手已验证。纠正：AP→en3 下行本来就是大 A-MPDU（平均 ~54 MPDU/PPDU，RX 描述符 MACTIME 为 per-MPDU 时间戳）。原 ~3.4ms/PPDU TX 等待（`TXS tx_delay≈99+8×AIFS`）已于 2026-12-24 23:29 定位并修复（mt7916 TMAC/AGG/ARB 偏移 + ODTR 0x001c003c + AGG PCR1=0x0100092b 重写 + 2s watchdog）：tx_delay 107→3–4、en3 ping RTT 2.6–2.8ms（en2 ~1.9ms）、0 丢包；详见 `docs/PERFORMANCE.md` §5.7。
- 详情与诊断属性说明见 [docs/PERFORMANCE.md](docs/PERFORMANCE.md)。

## 3. 复现/验证命令

```sh
sh tools/build.sh clean                 # 构建 + 静态检查（999 导出符号；Sequoia/Tahoe 1050）
sh tools/run_host_tests.sh              # host 单测：WCL 解析/转换 + P9a 芯片检测/固件名/PCI 门控
sh tools/p1_autocheck.sh                # 本次 boot 自动检查 → .tmp/p1-auto/latest.txt（期望 SUMMARY: PASS）
ioreg -r -n AirportMtk7922 -l -w 0 | grep -E 'Mtk(HwProbe|ChipId|Mac|Bss|Ba|Wpa|Timing|Ring|TcpDiag|ScanAll)'
# 短时单流吞吐（安全起见 <=3–4s，先确认网关可达）：
curl --interface en3 --max-time 3 -o /dev/null -s -w '%{size_download} %{speed_download}\n' \
  https://mirrors.huaweicloud.com/ubuntu/ls-lR.gz
# 双 Wi-Fi 交替单流基准（en2 Intel vs en3 MTK；自动刷新 dashboard.html 与 .tmp/bench/）：
python3 -I tools/wifi_bench.py --runs 3 --secs 3 --label "p7-check"
# TX BA 诊断：ioreg -c AirportMtk7922 -l -w 0 | grep -E 'Mtk(TxBaState|TxBa|BaResp|Txs|IfsSlot|IdlePoll)'
# power toggle 回归（可选）：
networksetup -setairportpower en3 off && sleep 2 && networksetup -setairportpower en3 on
# P8 国家码/扫描/定位诊断：
ioreg -r -n AirportMtk7922 -l -w 0 | grep -E 'Mtk(Country|BgScan|ScanAll|ScanDoneDefer)'
system_profiler SPAirPortDataType | sed -n '/en3:/,/en[0-9]/p'     # Locale / Country Code / 当前网络
.tmp/cw_scan_en3                                                     # CoreWLAN 对 en3 扫描（首子集触发 bgscan，总 ~1.5s）
log show --last 2m --predicate 'process == "locationd"' | grep -E 'scanCache|usableAps|ClxWifi'
# 仅 en3 定位人工复测：系统设置关闭 “Wi-Fi 2”(en2) 或在网络服务顺序把 “Wi-Fi 3”(en3) 提前，
# 打开地图/天气等有定位权限的 App（系统 locationd 会扫描 en3），观察 @ClxWifi Fix 1；无需改 TCC/驱动配置。
```

## 4. 待办与已知限制

- **系统级睡眠/唤醒（2026-12-24 人工验证通过）**：5 次人工睡眠（07:46 wake panic 修复 → 08:03 无 panic 但 MCU 超时不重连 → 13:19/14:36/14:40 修复后通过）：**无 panic、不重启**；`MtkPmSuspend="hif=0 ds=0 dma=0 fw=0"`；唤醒后 `MtkPciCmd` 恢复、`MtkPmWake=ok`、`MtkDmaResume` 成功；本平台睡眠后固件丢失（D3cold），`hif_suspend(0)` 无响应（`hif=60`）自动走 `hwReinitFull()` 完整重载固件（`MtkPmReinit="ok scanReady=1"`），随后 `MtkStaState=RUN`、重连 5 GHz VHT80 `e8:9f:80:e8:73:54` ch149（`MtkBss chw=3 vhtw=1 cf1=5775`）、`MtkWpa pair=1 group=1 port=1`、DHCP `10.67.1.81` 保留、en3 ping 0% 丢（网关 avg 5.5ms）；唤醒耗时曾因 3×3s `hif_suspend(0)` 等待为 ~13s，已做快速失败优化（单次 400ms 探活→直接重载）并复测：WakeTime 13.09s→**8.42s**（en3 `DidChangeState to 1` 13.06s→**7.97s**，剩余约 5s 为唤醒后全信道扫描 5.0s + 重载/认证）；5 GHz VHT80 `...:54` ch149、WPA2 pair/group/port=1、DHCP 保留、网关 ping avg 7.9ms（min 5.8ms）保持。可选手动项：关闭 en2/将 en3 设为首选 Wi-Fi 后做“仅 en3”CoreLocation 定位实测（当前已有多条 locationd 消费 en3 scanCache 出 fix 的证据）。
- 吞吐依赖服务器/上游路径与关联 AP 节点（多 Home BSSID/mesh 环境）：2026-12-24 TX BA 后 en3 单流 25–30MB/s、en2 18–32MB/s（比早期 6.6–9.9MB/s 显著提升）；个别 run 出现 15–22MB/s 或 curl 超时的环境性塌陷（AP/上游 bufferbloat 或 TCP 状态，非驱动 panic）；en3 ping RTT 2.6–2.8ms vs en2≈1.9ms（原 3.4ms TX 等待已于 2026-12-24 23:29 修复，见 PERFORMANCE §5.7）。
- P6（160MHz/WPA3-SAE/6GHz/AWDL）：P6a 已实现（待 160MHz AP 真机验收），其余静态评估后暂缓，见 [docs/P6-ASSESSMENT.md](P6-ASSESSMENT.md)。

## 5. 2026-12-25 后续验证与扩展

- **Task 1 最终验收**：`MtkHwTiming txdel=3–4`、`MtkRtsThresh b1=0100092b fixes=0`、ping en3 2.6–2.9ms；`MTBP` 固定 BSSID 引脚（`MTBP<12hex>` / 全 0 清除 / 可选 `b` 走 roam bgscan）真机验证：pin `.53`→ch44（`cf1=5210`、`fixes=1`）、pin/clear 恢复 `.54`（`cf1=5775`），ping/bench 正常；`MtkBssPin`/`MtkRoam` 诊断属性可用。
- **Task 4 漫游/BSS 评分**：`ieee80211_bss_bw_bonus` 带宽/信道评分（VHT160/80/HT/UNII-3）；roam bgscan 修正为全信道（cache bgscan 保留子集）；`MTRM` 强制 roam 扫描（同 AP `bgfails=1`）；`MTBP…b` 经 `ieee80211_node_switch_bss` 实际从 `.54` 切到 `.53`（约 8–12s，WPA2 reauth port=1、ping 0% loss），清除后恢复 `.54`。
- **Task 4 2.4GHz+蓝牙基线**：`MTBP e89f80e87352` 关联 ch3 HT20；独立 USB MT7922 BT（SimpleMtkBtFw/CSR-external，`MtkBtLastError=none`）保持 On；`pin2g_bt_on` bench en3 ~4.1MB/s vs en2 ~19MB/s（2.4GHz HT20/环境/独立 BT 射频干扰，非驱动回归）；A2DP/BLE 流量并发与睡眠唤醒双恢复待设备/人工。
- **Task 5 WCL（macOS 15.2+/26）**：WCL 桥接+HAL 生命周期事件（`DRIVER_RESET_BEGIN/READY/STOPPED`）、`ic_wcl_tx_packets` 计数、扫描参数（受限通道/指定 SSID probe/passive/away dwell）、旧扫描/关联路径在 WCL 构建下停用；`WCL.hpp` 解析/转换与 `MwxHwType`/`MwxFwNames` 门控经 `tools/run_host_tests.sh`（ASan/UBSan）通过；Sonoma 999 / Sequoia 1050 / Tahoe 1050 符号三目标构建通过；**尚未在 macOS 15/26 真机/VM 加载验证**。
- **P9a 同族芯片**：P9a-1 `MwxHwType`/`MtkHwType` + PCI ID 扩展，P9a-3 160MHz/VHT caps 仅 MT7922 门控；P9a-2 多固件已完成（用户 2026-12-25 明确授权第三方镜像+完整性校验）：MT7961/MT7961_1a/MT7902 共 6 blob 来自 pop-os/endlessm 镜像并与 Debian `firmware-mediatek_20261124-1_all.deb` 三方 SHA256 一致，`fw/SHA256SUMS` 8 行、`FwBinary.cpp` 8 blobs；真机验证 bundle `47ec0cba…`（999 符号）：`SUMMARY: PASS`、`MtkFw=ok`、`MtkFwSel="WIFI_MT7922_patch_mcu_1_1_hdr.bin"`、`MtkFwVer/Build=20261202143312`、`MtkHwType=MT7922`、`MtkChanCap vht160=16`、`txdel=3`、ping 0% loss。P9a-5 MT7902 DMA 布局已实现：`MwxDmaLayout.h`（MT7902 TX MCU 环 15/`0xd43f0`、RX ring0 512 项共享 Rx Event+Tx Done、无 MCU-WA 环、prefetch 表、清 WM2 IRQ 掩码；默认 3 型号与旧硬编码等价）接入 `mwxDmaInit`/`mwxRxFill`/`mwxDmaResume`/`mcuPollRx`，host 单测 `mwx_dmalayout_test.cpp` 通过；bundle `feebe14b…`（999 符号）真机重启回归 MT7922：`SUMMARY: PASS`、`MtkDma=ok`、`MtkDmaRings=6`、`MtkRxFill=ok`、`MtkFwSel=MT7922`、`.54` VHT80 MCS9、`fixes=0`、CoreWLAN 扫描 `runs=2 ok=2`、ping 0% loss、`monitor_r107` en3 中位 25.63MB/s（ratio 0.909），无回归。P9a-4/P9a-5 真机验证仍需 MT7921/MT7920/MT7902 网卡；MT7925 Connac3 HAL 另列。
- **已知事件**：2026-12-25 00:45 warm reboot 后曾出现一次不亮屏（硬重启 07:23 恢复）；日志显示失败期间未进入 macOS 电源管理（无 powerd/WindowServer/loginwindow 日志、无 panic/崩溃），判定为 OpenCore/固件/AMD GPU 显示初始化阶段偶发问题，与 AirportMtk7922 kext 无因果证据；随后两次 `auto_reboot` 正常亮屏，持续观察。
- 详细逐轮开发记录见 `.tmp/auto-loop/progress.md` 与 `docs/ROADMAP.md` §7 变更记录。
- **bgscan 标志修复（2026-12-25 08:06）**：bundle `91212e79…`（999 符号）部署重启验证通过：`SUMMARY: PASS`、`MtkRoam dis=0` 全程保持（基线/MTRM/MTBP 切 `.53` 与清除回 `.54`/CoreWLAN 扫描与冷却跳过 `skip 12→18`/power toggle）；`.54` VHT80 MCS9、`MtkRtsThresh fixes=0`、`txdel=3–4`、`MtkWpa pair/group/port=1`、ping 0% loss；Sequoia/Tahoe 构建 1050 符号通过；host 单测边界扩展通过（`HOST_TESTS_OK`）。详见 PERFORMANCE §5.12。
