# AirportMtk7922 开发路线图（Sonoma 14.x · MediaTek MT7922）

> 状态：P0–P5 已完成（P4 验收 2026-12-23：5 GHz WPA2-PSK 关联 Home、四次握手/软件 CCMP 密钥完成、DHCP 获得 10.67.1.81、ping 网关与公网成功，无 panic；P5 按用户放宽标准 2026-12-23 验收：RX BA/AMPDU+WMM、~100ms 延迟修复、关/开 Wi-Fi 自动重连、TX 自适应速率、外置天线高 SNR 稳定、短时使用无 panic；实际系统睡眠唤醒留待人工一次验证）；**性能优化里程碑（2026-12-23）：HT40/VHT80 2SS MCS9 866.7Mbps 空口生效，CCMP 原地解密+表驱动 AES、cacheable DMA、RX 热路径去跨 workloop timeout，干净路径单流 6.6–9.9 MB/s，power toggle 回归通过**；P6 按需（评估完成，P6a 160MHz 已实现并回归通过，其余暂缓）；**当前主要目标 P7：下载速率逼近 Intel WiFi**（基准 `tools/wifi_bench.py`，面板首页监控进度：TX A-MPDU originator BA（WTBL/STA_REC originator + ADDBA + ADDBA Response 窗口 clamp 64）已于 2026-12-24 默认启用并验证——TX 重传归零、en3 单流下载 25–30 MB/s（较 TX BA 前 +25–30%），累计多-run 55 次基准 ratio 中位 0.876×（排除实验恢复行 53 次中位 0.860×，再排除 MTPI 实验 52 次中位 0.868×；验收口径 ≥0.90 条件性达标，约阈值边界；en2 干净窗口 36 次中位 0.812×，0.676–1.032；en2 偏慢时 en3 24–33MB/s 可 >1×）；原每 PPDU ~3.4ms TX 等待已于 2026-12-24 23:29 定位并修复（MT7922 TMAC/AGG/ARB 实为 mt7916 偏移；ODTR 规范 0x001c003c；AGG PCR1=0x0100092b 在 macSetTiming/assocSetup/S_RUN 重写 + 2s watchdog），tx_delay 107→3–4、ping en3 2.6–2.8ms（见 PERFORMANCE §5.7），`mwxDmaInit` 初始化顺序已对齐 Linux 并真机验证）；**P8 已完成（2026-12-24 真机验证）：国家/地区识别（AP 802.11d Country IE → en3 Locale FCC / Country Code US）+ 定位支持（关联态 bgscan + 信道子集 + 4s 冷却合并；locationd 消费 en3 扫描结果出 fix usableAps 6 / confidence 75 / acc 44）** · 最后更新 2026-12-24
>
> 本文档是本项目的总纲：目标、验收标准、架构、阶段划分与风险。每个阶段完成时更新「状态」并在文末记录变更。

## 1. 背景与目标硬件

本机是一台 OpenCore 引导的黑苹果（SMBIOS MacPro7,1，macOS 14.8.5 Sonoma，Darwin 23.6.0，SIP 开启，boot-args：`-no_compat_check agdpmod=pikera alcid=69`），主板上有两颗 Wi-Fi 芯片：

| 角色 | 芯片 | PCI ID | 位置 | 当前状态 |
|---|---|---|---|---|
| 已有（不动） | Intel Wi-Fi 6E AX210 | `8086:2725` | `RP05` / `pcidebug 9:0:0` | 由 `com.zxystd.AirportItlwm 2.3.0` 驱动，工作正常；蓝牙 `8087:0032` 由 `IntelBluetoothFirmware` 驱动 |
| **本项目目标** | **MediaTek MT7922 (RZ616 同系)** | `14c3:0616`，子系统 `105b:e0cd`（Foxconn） | `PC00/RP04@1c0003/PXSX@0` / `pcidebug 8:0:0` | 无驱动；BAR0 为 16 KB MMIO，class `0x028000` |

补充事实：

- 系统 Wi-Fi 栈为 `IO80211Family 12.0 (1200.13.0)` + `IOSkywalkFamily` + `AppleBCMWLANCore`。AppleItlwm 2.3.0（Sonoma 14.4+ 版本）已证明 OpenCore 注入第三方 Wi-Fi kext 在本机可用。
- MT7922 的蓝牙部分（USB）当前**未在 USB 树上枚举**（只有 Intel `8087:0032`）。蓝牙不在本项目范围，除非后续在 BIOS/Windows 侧确认其存在。
- 开发机：i7-14700K / 64 GB / 630 GB 可用空间，Xcode 15.0.1 + macOS 14 SDK。

### 1.1 目标

在 macOS 14.8.5 上为 `14c3:0616` 提供原生 AirPort 接口的 kext（`AirportMtk7922.kext`）：

1. 与现有 `com.zxystd.AirportItlwm` **同时加载、互不干扰**（Intel 网卡功能不受影响）。
2. 使用原生 `IO80211Family` / `IOSkywalkFamily` 接口（系统 Wi-Fi 菜单、钥匙串、自动加入），**不需要 OCLP**。
3. 从扫描、WPA2-PSK 关联、DHCP 到稳定数据面完整可用，并具备睡眠唤醒能力（关/开 Wi-Fi 自动重连回归通过；系统级睡眠/唤醒已人工验证通过：2026-12-24 三次人工睡眠无 panic/不重启，唤醒自动重连 5 GHz VHT80/WPA2/DHCP）。
4. 代码可重复构建、可回滚，不依赖预编译二进制。
5. 性能目标：5 GHz 802.11ac 2SS（VHT80 MCS9 866.7 Mbps）空口协商、驱动每帧处理 ≤25 µs、干净路径单流吞吐 ≥5 MB/s、空闲网关 ping <15 ms。**当前已达成**：VHT80 2SS MCS9 生效、干净路径单流 6.6–9.9 MB/s、每帧 ~20 µs、空闲 ping 5–13 ms（详见 `docs/PERFORMANCE.md`）。

### 1.2 非目标

- 不修改 Intel 网卡驱动、不替换 `AirportItlwm`。
- 不支持 Apple Silicon、不支持 macOS 14.3 及更早版本（14.0–14.3 的 `IO80211` API 与 14.4+ 不同）。
- 第一阶段不做 6 GHz / WPA3 / 802.11be / AWDL（作为 P6 延伸）。
- 不做蓝牙。

## 2. 参考实现与许可证

**主参考：itlwm v2.3.0（OpenIntelWireless/itlwm，GPL-2.0-or-later）**。其 Sonoma 14.4+ 版本（`AirportItlwmV2.cpp` + `AirportItlwmSkywalkInterface` + `IOPCIEDeviceWrapper`，版本与 `master` 一致）已经把 `IO80211`/Skywalk 私有接口适配好，且硬件驱动层（`ItlHalService` + `hal_iwx`）与 macOS 桥接层、OpenBSD net80211 移植层（`itl80211/`）清晰分离。本项目采用「分叉桥接层 + 重写 HAL」的策略。

**硬件协议参考**：

- OpenBSD `mwx(4)`（MT7921/MT7922 PCIe 驱动，基于 net80211）——首选移植对象，与 `itl80211/` 同源。
- Linux `drivers/net/wireless/mediatek/mt76/mt7921/` 与 `mt792x/`（`mt7921e` 设备表包含 `14c3:0616`）——交叉验证 MCU 命令与描述符布局。
- 固件：`linux-firmware` 的 `mediatek/WIFI_MT7922_patch_mcu_1_1_hdr.bin` 与 `mediatek/WIFI_RAM_CODE_MT7922_1.bin`（本地 `fw/` 保存并做 SHA256 校验，不直接入 git）。

**其他可参考的 MT7922 macOS 实现**（只读，不复制代码）：`Arxusion/AirportMtkWlan`、`laobamac/SimpleMtkWlan`、`hbyonly1/itlmt7922-wifi`、`qiqco/MT7922-macOS-Driver`。

**许可证**：复用 itlwm 代码意味着本项目整体以 **GPL-2.0-or-later** 发布，保留原版权头与署名，详见 `NOTICE.md`。

## 3. 架构

```
                    ┌─────────────────────────────────────────────┐
 IOPCIDevice ──────▶│ MtkPCIEDeviceWrapper (IOService)            │  匹配 0x061614c3，开 MSI，
 14c3:0616           │   选 HAL → hal_mwx                          │  把 HAL 交给桥接层
                    └───────────────┬─────────────────────────────┘
                                    │ IOPCIDevice + HAL
                    ┌───────────────▼─────────────────────────────┐
 NetworkController ▶│ AirportMtk7922 (IO80211Controller)          │  ← 取自 itlwm (GPL)
 (IOMatchCategory    │  AirportMtk7922V2.cpp / SkywalkInterface   │
  WiFiDriver)        │  Apple80211 ioctl ↔ net80211               │
                    └───────────────┬─────────────────────────────┘
                                    │ struct ieee80211com / ic_ops
                    ┌───────────────▼───────────────┐   ┌──────────────────────────┐
                    │ itl80211/（OpenBSD net80211   │   │ hal_mwx/（本项目新写）    │
                    │ + crypto + kpi 垫片，取自 itlwm）│◀─▶│ probe / 固件 / MCU / DMA │
                    └───────────────────────────────┘   │ ring / 中断 / TX-RX / 密钥│
                                                        └──────────────────────────┘
```

| 层 | 来源 | 说明 |
|---|---|---|
| `kext/AirportMtk7922/` 桥接层 | 分叉自 itlwm v2.3.0（GPL） | `AirportMtk7922V2.*`、`AirportMtk7922SkywalkInterface.*`、`MtkPCIEDeviceWrapper.*`、`include/Airport/*` 等；类名、bundle ID、全局符号全部改名，避免与已加载的 `AirportItlwm` 冲突 |
| `kext/itl80211/` | 原样取自 itlwm | OpenBSD net80211 + crypto + `compat.cpp` / `_mbuf` / `_ifq` / `_task` |
| `kext/hal_mwx/` | **本项目编写** | 实现 `MtkHalService` 抽象接口；由 OpenBSD `mwx(4)` 移植，对照 Linux `mt7921e` |
| `kext/fw/` | 由脚本生成 | 固件二进制经 `zlib_compress_fw.py` 生成 `FwData.cpp` 编入 kext（沿用 itlwm 的 `fw_gen.sh` 思路） |
| 安装 | OpenCore 注入 | `EFI/OC/Kexts/AirportMtk7922.kext` + `config.plist` `Kernel → Add` |

### 3.1 命名规范（避免冲突）

| 原名（itlwm） | 新名 |
|---|---|
| `com.zxystd.AirportItlwm` | `com.tomheaven.AirportMtk7922` |
| `AirportItlwm`（类） | `AirportMtk7922` |
| `IOPCIEDeviceWrapper` | `MtkPCIEDeviceWrapper` |
| `ItlHalService` / `ItlDriverInfo` / `ItlDriverController` | `MtkHalService` / `MtkDriverInfo` / `MtkDriverController` |
| `ItlIwx` / `ItlIwm` / `ItlIwn`（HAL） | `MtkMwx`（新建） |
| `_fWorkloop` / `_fCommandGate`（全局符号） | `gMtkWorkloop` / `gMtkCommandGate` |
| `IOPCIMatch`（Intel 列表） | 仅 `0x061614c3`（必要时加 `0x792214c3`） |

## 4. 阶段路线图

工期按单人兼职（15–20 h/周）估算。每个阶段都必须满足「不破坏 Intel 网卡 + 可回滚」。

| 阶段 | 内容 | 工期 | 验收标准 | 状态 |
|---|---|---|---|---|
| **P0 分叉与改名** | 获取 itlwm v2.3.0 全量源码；拷入桥接层与 `itl80211/`；类名/bundle ID/全局符号/日志前缀全面改名；wrapper 只匹配 `0x061614c3`；HAL 换成 `hal_mwx` 空壳 | 1 周 | 工程可在本机编译出 `AirportMtk7922.kext`；Info.plist 无 Intel 匹配项与旧符号；与 `AirportItlwm` 无重名符号 | **已完成**（2026-12-22，见 §7） |
| **P1 空壳上线** | stub HAL 真正 attach：用 `itl80211` 初始化 `ieee80211com`（`ieee80211_ifattach` 等）并注册最小 `ic_ops`；注入 OpenCore，验证 `NetworkController` 人格 attach 成功；修复与 `AirportItlwm` 的 `CTimeout` 类名冲突（→`MtkTimeout`） | 1–2 周 | 系统出现第二个 Wi-Fi 接口（en2），`AirportItlwm`（en1）照常联网和扫描；日志可抓；可回滚 | **已完成**（2026-12-22 第 2 次真机验证：stub=Wi-Fi en1 `02:4d:54:4b:00:01`，Intel=Wi-Fi en2 `28:a0:6b:62:12:e5`，两 kext 同时加载、无冲突） |
| **P2 HAL bring-up** | 移植 `mwx(4)` 到 `hal_mwx/`：PCIe BAR、MSI、efuse 读 MAC、下载 patch + RAM code、MCU 初始化、TX/RX ring；回填 `itl80211` 缺失的 net80211 API | 3–5 周 | 打印正确 chip ID、MAC、固件版本；冷/热启 1 次无 panic（不要求反复 20 次） | **已完成**（2026-12-22：B1–B9 通过；chip ID=`0x7922`、MAC=`58:cd:c9:21:e2:4b`（MCU GET_NIC_CAPAB/efuse）、固件版本=`____000000`（RAM code trailer）；多次热启无 panic。MSI 中断与剩余 MCU 初始化归入 P3 前置） |
| **P3 扫描** | 实现 `ic_scan` 等 ops、scan-done 事件解析、信道/CLC 校准（带越界检查，规避 2026-08 固件 CLC `idx=3` 问题） | 2–3 周 | 原生 Wi-Fi 菜单列出周边 SSID/RSSI/信道，与 Intel 网卡结果一致 | **已完成**（2026-12-22：P3 前置 MCU 初始化（deep_sleep/mac_enable/channel_domain/rate_txpower/mac_init/add_dev/EDCA）全部真机 ok；`hw_scan`/scan-done/RX 帧解析（NORMAL_MCU）/net80211 节点树注入完成；接口默认发布（en3，真实 MAC `58:cd:c9:21:e2:4b`）；用户态 CoreWLAN `scanForNetworks` 实测返回 11 条 SSID/信道/RSSI，与 Intel 一致；RSSI 多链路校准并入 P4 验证） |
| **P4 关联与加密** | auth/assoc/deauth、STA 记录、CCMP/GCMP 密钥下发；WPA2-PSK 四次握手由 `itl80211` 完成，HAL 同步状态与密钥 | 3–5 周 | 连接 5 GHz WPA2-PSK 路由器，DHCP 成功、ping 通网关、iperf3 可跑 | **已完成**（2026-12-23：airportd setASSOCIATE Home → AUTH/ASSOC/4-way（EAPOL msg1-4、tx2/tx4/rx1/rx3 正常）→ `pair=1 group=1 port=1`；采用 net80211 软件 CCMP（TX `ieee80211_encrypt`/RX `ieee80211_decrypt`，DATA 固定速率）；en3 获得 IPv4 `10.67.1.81/24`、`ping -b en3` 网关 10.67.1.1 与公网 223.5.5.5 均 0% 丢包、无 panic；iperf3 本机未安装，吞吐验证归入 P5） |
| **P5 数据面与稳定** | TX/RX ring、AMPDU/BA、WMM、速率控制、省电、睡眠唤醒、吞吐优化 | 4–6 周 | 5 GHz 80 MHz iperf3 可用（≥ 400 Mbps 为参考，不强制）；短时使用无 panic；睡眠唤醒后能自动重连（一次即可） | **已完成（按放宽标准）**（2026-12-23：RX BA/AMPDU 接受 + net80211 重排（`deliv` 顺序完美、`MtkBa starts=2 rv=0 bs=2`）；WMM/QoS（TID0）；~100ms 延迟根因修复；`networksetup -setairportpower en3 off/on` 自动重连回归通过（init→scan→auth→assoc→RUN、WPA2/BA/DHCP 恢复，实际系统睡眠唤醒待人工一次验证）；软 CCMP；短时使用无 panic。**性能优化里程碑**：VHT80 2SS MCS9（866.7Mbps）、干净路径单流 6.6–9.9 MB/s、驱动每帧 ~20 µs（详见 docs/PERFORMANCE.md 与 docs/ACCEPTANCE.md）） |
| **P6 进阶** | WPA3-SAE、160 MHz、6 GHz、AWDL/AirDrop（桥接层已有 `AirportAWDL.cpp`）、与 Intel 网卡共存策略打磨 | 按需 | 逐项验收 | **按需（P6a 160MHz 已实现并回归通过）**（`CMD_CBW_160MHZ`、VHT160 通道 flags `vht160=16`、`ic_vhtcaps` 160 位、mcuSetChannel/RLM WIDTH_160；80MHz AP 下 VHT80 7.52MB/s 无回归，真实 160MHz 验收待 160MHz AP）；WPA3-SAE/6GHz/AWDL 评估后暂缓（见 [docs/P6-ASSESSMENT.md](P6-ASSESSMENT.md)） |
| **P7 下载速率逼近 Intel** | **主要目标（验收口径条件性达标、约 0.90 边界波动，持续监控；截至 07:42 累计 55 次中位 0.876、干净窗口 0.812；剩余差距为固件 3.4ms TX 等待）**：以 `tools/wifi_bench.py` 对 MTK en3 与 Intel en2 做交替短时单流下载基准，定位并消除吞吐差距（AP/mesh 节点选择、上行 TX 速率/带宽与 BA 聚合、空闲 poll/延迟、TCP 流控等），每轮/每次改动复测并在面板「主要目标」卡片追踪进度 | 持续迭代 | 交替单流基准中 en3 中位下载速率 ≥ en2 的 **90%**（“逼近”；100% 为追平），且无 panic/连接异常；每次结果记录于 `.tmp/bench/` 并在 dashboard 展示比值与趋势 | **条件性达标（验收口径 25 次多-run 中位 0.903×、均值 0.996；干净窗口 14 次中位 0.806×；持续监控）**：2026-12-24 默认启用 TX A-MPDU originator BA（`IEEE80211_C_TX_AMPDU` + port_valid 后立即 ADDBA + WTBL_BA/STA_REC_BA originator + 采用 AP ADDBA Response bufsz=64 作为窗口），TX 帧由硬件聚合为 A-MPDU（实测 ~7–10 MPDU/PPDU），TX 重传从 ~0.78/msdu 降至 ~0，en3 单流下载从 ~19–22 MB/s 提升至 **25–30 MB/s**；同 boot 3-run 基准中位比多次 0.88–1.31×（en2 随环境 18–32 MB/s 波动），（2026-12-24 23:29 已修复 3.4ms TX 等待根因：mt7916 偏移+ODTR+PCR1，ping en3 2.6–2.8ms，见 PERFORMANCE §5.7）；`mwxDmaInit` DMASHDL 初始化顺序已对齐 Linux 并真机验证（`MtkDmasdInit=ext0=28c0049f sw=10000000`）；详见 `docs/PERFORMANCE.md` 与 dashboard |
| **P8 国家/地区识别与定位支持（后置）** | **已完成（2026-12-24 真机验证，结果见状态列）**：① Wi-Fi 识别到的国家/地区（regulatory country code）——当前 HAL `getFirmwareCountryCode()` 恒返回 `"00"`、`getLOCALE()` 恒返回 FCC，需从固件/AP 802.11d Country IE 或系统地理定位获取并正确上报（`APPLE80211_IOC_COUNTRY_CODE`/`APPLE80211_IOC_LOCALE`/Country IE 解析），使系统 Wi-Fi 详情显示正确国家/地区（如 CN）并同步信道/发射功率约束；② **支持定位（必须实现该功能，非仅评估）**——实现 macOS 定位服务（CoreLocation/Wi-Fi 定位）所需的驱动与接口能力（扫描结果/位置相关 IO80211 属性与权限路径），使系统与 App 能通过 MTK Wi-Fi 正常完成定位 | 待实施 | 系统正确显示 Wi-Fi 国家/地区（与 AP/区域一致，非 `00`/占位值），信道列表符合该区域法规；**在系统/App 中通过 MTK Wi-Fi 实际完成定位（CoreLocation 成功获取位置），而非仅给出结论**；不影响 P7 下载速率与现有稳定性 | **已完成（2026-12-24 真机验证）**：① Country IE：HAL 解析 AP 802.11d Country IE（`MtkCountry="cc=US src=1 hits=..."`），`getFirmwareCountryCode()` 返回学习值 + `COUNTRY_CODE_CHANGED` 事件；`getCOUNTRY_CODE` 对 `"00"/"ZZ"` 回退 geo；`getLOCALE()` 按国家码映射（`mtk7922LocaleForCountry`）；`system_profiler SPAirPortDataType` en3 由 Country Code 0 → **Locale FCC / Country Code US**（与 AP/en2 一致）。② 定位：实现 `ic_bgscan_start` 关联态后台扫描 + `setBgscanChannels()` 按 `apple80211_scan_data.channels` 子集扫描 + `setSCAN_REQ` FAST/PASSIVE 触发 bgscan；`MtkBgScan end done=1 ok=1 state=RUN`，关联态 `MtkScanAll` 11–16 节点，CoreWLAN en3 扫描 1→15/16 结果；**locationd 消费 en3 扫描结果完成定位**：`Apple80211Scan ifname['en3']`（cw_scan_en3，returned 4）→ locationd `WifiService event scanCache resultCount 4` → `WifiLoc usableAps 2 conf 67` → `@ClxWifi Fix 1 / outcome fix`（05:03:46）；注：双 Wi-Fi 下 airportd 的 locationd 定期 live scan 仍按系统网络服务顺序选 en2，MTK 为主 Wi-Fi 时 locationd 直接扫描 en3；CLI 进程 CoreLocation 授权未授予（notDetermined），系统 locationd 已用 en3 结果出 fix。**扫描收敛（2026-12-24 追加真机验证）**：`APPLE80211_M_SCAN_DONE` 延迟至固件 bgscan 完成（`MtkScanDoneDefer`）+ 4s bgscan 冷却合并（`bgscanRecent()`/`skip=`），AutoJoin en3 全信道 burst 由 13 次扫描 8–9s → 1 次 bgscan 0.406s（bgscan dwell 60ms）+ 12×0.105s（1.7s），每子集 15 results，locationd `resultCount 9 usableAps 6 confidence 75 @ClxWifi Fix 1 acc 44`；`cw_scan_en3` 2s，扫描期间 en3 ping avg 8.3ms / max 48ms（24/24/20 包无丢） |

预计 P0–P5 合计 14–22 周。

## 5. 风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| `itl80211/` 是较早的 OpenBSD net80211 快照，`mwx(4)` 可能用到缺少的 API/加密接口（11ax 字段、GCMP 等） | P2/P4 返工 | 先做 P1 空壳跑通链路；P2 开始时列出 `mwx(4)` 对 net80211 的全部依赖清单，逐项回填，保持与 OpenBSD 上游同步的最小 diff |
| 内核 panic / 无法启动 | 开发中断 | 每次改动前保留可启动 EFI 备份；P1 之前不改中断/DMA 路径以外的东西；HAL 所有等待带超时与失败清理 |
| 与 `AirportItlwm` 类名/符号/匹配冲突 | kext 加载失败 | 见 3.1 命名规范；P0 验收用 `nm` 检查导出符号无重名，并确认匹配表只有 `14c3:0616` |
| Sonoma 小版本 `IO80211` 私有 ABI 变化 | 桥接层崩溃 | 固定以 itlwm v2.3.0 的 Sonoma 14.4+ 路径为基线，不随意升级桥接层；每个系统小版本更新后回归 P1/P3/P4 |
| 固件许可与 CLC 越界 | 法务 / 固件加载失败 | 固件不入 git，由脚本下载并校验 SHA256；CLC 解析加速边界检查 |
| MT7922 蓝牙端点不存在 | 蓝牙不可用 | 已列为非目标；如后续需要，在 BIOS/Windows 侧确认后再评估 `MT7922Bluetooth` 等方案 |

## 6. 目录结构

```
/Volumes/Data/driver-dev/wifi/
├── docs/ROADMAP.md        本文档
├── README.md              项目说明与构建方法
├── NOTICE.md              许可证与来源声明
├── LICENSE                GPL-2.0
├── kext/                  kext 源码与工程文件（AirportMtk7922）
│   ├── AirportMtk7922/    桥接层（分叉自 itlwm）+ hal_mwx（新写）
│   ├── itl80211/          OpenBSD net80211 移植层（取自 itlwm）
│   └── include/           头文件（IO80211 / Skywalk / HAL 等）
├── fw/                    固件下载脚本、校验和（二进制不入 git）
├── tools/                 调试与验证脚本（符号冲突检查、plist 检查等）
└── .tmp/                  临时与参考源码（不入 git，重启不丢）
```

## 7. 变更记录

- 2026-12-22：初版。确定以 itlwm v2.3.0 Sonoma 14.4+ 桥接层为基线，原生 AirPort 集成提前到 P1，路线图压缩为 P0–P6。
- 2026-12-22：**P0 完成**。
  - 从 itlwm v2.3.0 分叉并改名：`AirportMtk7922V2.*`、`AirportMtk7922SkywalkInterface.*`、`AirportMtk7922EthernetInterface.*`、`MtkPCIEDeviceWrapper.*`、`include/*`、`itl80211/*`；全局符号 `gMtkWorkloop` / `gMtkCommandGate`；`os` 层日志前缀改为 `AirportMtk7922`。
  - 新写 `kext/AirportMtk7922/hal_mwx/MtkMwx.{hpp,cpp}`（P0 stub：`mtk_match` 只认 `14c3:0616`/`14c3:7922`，`attach()` 打印 PCI ID 后返回 false 以便干净退出）。
  - `Info.plist`：bundle ID `com.tomheaven.AirportMtk7922`，`IOPCIMatch = 0x061614c3 0x792214c3`。
  - 编译期替换：桥接层引用的 `IWM_MIN_DBM` 改为 `MTK_MIN_DBM (-100)`（定义在 `MtkMwx.hpp`）；`ITLWM_VERSION` → `AIRPORT_MTK7922_VERSION`。
  - 构建：`kext/AirportMtk7922.xcodeproj`（由 itlwm 工程裁剪，仅保留 `AirportMtk7922` 与 `fw_gen` 两个 target）；`kext/scripts/gen_fw.py` + `fw_gen.sh` 把 `fw/cache/` 的两个 MT7922 固件压缩进 `include/FwBinary.cpp`；`tools/build.sh` 一键构建；`tools/check_kext.py` 静态检查。
  - 固件：`WIFI_MT7922_patch_mcu_1_1_hdr.bin`（SHA256 `7fc9075d…`）与 `WIFI_RAM_CODE_MT7922_1.bin`（SHA256 `d100e5e0…`），由 `fw/fetch_firmware.sh` 下载校验。
  - 验收结果：`sh tools/build.sh clean` 通过；产物 `kext/build/Release/AirportMtk7922.kext`（x86_64，约 1.7 MB）；导出符号 839 个，无 `AirportItlwm` / `_fWorkloop` / `_fCommandGate` / `Itl*` / `zxystd` 残留；plist 匹配表只含 MediaTek ID。
  - 注：`AirportSTAIOCTL.cpp`、`AirportVirtualIOCTL.cpp`、`AirportAWDL.cpp` 已拷入源码目录并改名，但与原 itlwm 一样不在 Sonoma 14.4 target 的编译列表里。
  - 后续：P1 需先在 stub 中完成 `ieee80211com` 初始化，再由用户在真机上备份 EFI、注入 OpenCore 后重启验证。
- 2026-12-22：**P1 代码完成**（等待真机重启验证）。
  - `kext/AirportMtk7922/hal_mwx/MtkMwx.cpp`：`attach()` 现在真正初始化 net80211 —— 设置 `ic_phytype/opmode/state/caps`（仅 legacy 速率，`ic_htcaps=ic_vhtcaps=ic_hecaps=0`）、`ic_sup_rates`（11a/11b/11g）、占位 MAC `02:4d:54:4b:00:01`（本地管理位，P2 改为 efuse 真值）、2.4 GHz 1–13 与 5 GHz 非 DFS 信道表、`ifp->if_softc/if_flags/if_ioctl/if_start/if_watchdog/if_xname="mtk0"`，然后 `if_attach` → `ieee80211_ifattach` → `ieee80211_media_init`。
  - 最小回调：`mtk_stub_start`（无硬件 TX 路径，排空 `ic_mgtq` 与 `if_snd` 并释放）、`mtk_stub_watchdog`（转发 `ieee80211_watchdog`）、`mtk_stub_ioctl`（`SIOCSIFADDR/SIOCSIFFLAGS` 只改标志，其余转发 `ieee80211_ioctl`）。`ic_newstate` 保持默认 `ieee80211_newstate`；P1 不启动扫描，`ic_state` 停在 `IEEE80211_S_INIT`，完全不访问芯片寄存器。
  - `detach()` 调用 `ieee80211_ifdetach` + `if_detach`；`enable()/disable()` 只维护 `IFF_UP`；`free()` 释放 `ieee80211com`。
  - `AirportMtk7922V2.cpp`：删除 itlwm 遗留的 Intel 专用写寄存器 `pciNub->configWrite8(0x41, 0)`；`setPOWER` 日志前缀、CC 管道日志文件名 `Mtk7922_Logs`、boot-arg `itlwm_cc` → `mtk7922_cc`、`MtkHalService` 锁组名 `MtkMwx_tsleep`、`CTimeout` 日志前缀一并改名。
  - 构建：`sh tools/build.sh` 通过，静态检查通过（839 个导出符号，无遗留符号）。
  - 新增验收脚本 `tools/verify_p1.sh`（重启后只读检查 kext 加载、IORegistry、硬件端口、内核日志、Intel 网卡是否仍加载）与 README 的 OpenCore 注入/回滚步骤。
  - 待办：用户备份 EFI → 注入 kext → 重启 → 运行 `tools/verify_p1.sh` 确认 `en2` 出现且 `en1` 正常；通过后进入 P2（`mwx(4)` 硬件 bring-up）。
- 2026-12-22：**自动闭环与任务面板**。
  - 登录 LaunchAgent `com.tomheaven.mtk7922.autoloop`（`tools/auto_loop.sh`）：同 boot 去重 → `tools/p1_autocheck.sh` 自动采集/分析/刷新面板 → 若 `.tmp/auto-loop/enabled` 存在则 `claude -p --resume <session_id> --permission-mode auto` 无头续跑开发（提示词 `tools/auto_prompt.md`）。
  - 新增 `tools/deploy_usb.sh` + `tools/oc_add_kext.py`（幂等部署 kext 到 TomU100 U 盘 EFI，拒绝内置盘）、`tools/auto_reboot.sh`、受限 root helper `tools/helper/mtk7922-helper`（仅 `mount-efi`/`unmount-efi`/`reboot`/`status`）与一次性安装脚本 `tools/install-autoloop-privileges.sh`（sudoers 仅放行该 helper；不启用 root 账户）。
  - 新增 `tools/gen_dashboard.py` → `dashboard.html`：突出当前阶段/最新检查结论/KPI/路线图步进器/检查明细/历史/闭环状态，完整开发目标与路线图可折叠展开，支持明暗主题，30 s 自动刷新（open 状态存 localStorage）。
  - 修正 `p1_analyze.py` 的 panic 误报（裸 `panic` 会命中 `IOExtensiblePaniclog`/watchdog 正常日志），改为 `panic(cpu|Kernel panic|panic: |Debugger called` 签名。
  - 待用户一次性授权：`! sudo sh /Volumes/Data/driver-dev/wifi/tools/install-autoloop-privileges.sh`；`.claude/settings.json` 白名单待确认。
- 2026-12-22：**P1 第 1 次真机验证 / 冲突修复**。
  - U 盘 EFI 启动 + 自动登录后 LaunchAgent 自动运行：`com.tomheaven.AirportMtk7922` 加载、`AirportMtk7922` 实例与 Wi-Fi 接口出现（attach 成功）。
  - **但** `AirportItlwm` 因 `CTimeout` OSMetaClass 重名加载失败（`0xdc008017`），Intel Wi-Fi 掉了；分析器当时误报 PASS。
  - 修复：`CTimeout`→`MtkTimeout`、`pci_intr_handle`→`MtkPciIntrHandle`（文件与 pbxproj 同步），与 AirportItlwm 导出符号对比无 OSMetaClass 重名；`p1_analyze.py` 增加 `FAIL(KEXT-CONFLICT)`、PASS 改为需 2 个 Wi-Fi 端口且本次启动日志无冲突，修复 `boot_epoch` 解析与日志过滤（只见本次启动、排除 Sandbox/watchdog 噪声）。
  - 无头 Claude 在 LaunchAgent 中报 `Not logged in`：鉴权变量在 `~/.zshrc`，`auto_loop.sh` 改为 `TERM=xterm zsh -lic` 启动 `claude -p --resume`；在干净环境中验证通过（返回 PONG）。
  - 写入 `.claude/settings.json`（用户批准的 `permissions.allow` 白名单）。
  - 重新 `build.sh clean` + `deploy_usb.sh`，触发第 2 次重启验证（期望：两个 Wi-Fi 端口，Intel 恢复）。
- 2026-12-22（第 2 次自动闭环迭代）：**P1 真机验证通过，P1 完成，P2 启动**。
  - U 盘 EFI 启动后自动检查 `SUMMARY: PASS`：`com.tomheaven.AirportMtk7922` 与 `com.zxystd.AirportItlwm` 同时加载、无 OSMetaClass 冲突；两个 Wi-Fi 硬件端口：`en1 02:4d:54:4b:00:01`（MT7922 stub）与 `en2 28:a0:6b:62:12:e5`（Intel AX210，已恢复联网）。
  - 无头 Claude 经 `zsh -lic` 成功鉴权并自动续跑本轮（即本记录）。
  - P2 第一小步：OpenBSD `mwx(4)` 参考源码拉取到 `.tmp/ref/openbsd-mwx/`，在 `kext/AirportMtk7922/hal_mwx/` 增加移植笔记 `PORTING-NOTES.md` 与骨架头文件 `mtk_mwx_reg.h` / `mtk_mwx_var.h`（未编译进 kext，下一轮再动手实现 bring-up）。
- 2026-12-22：**自动重启配额 + 面板配额磁贴 + 第 2 次闭环续跑成功**。
  - 配额：`.tmp/auto-loop/reboot_budget` 初始 10；`tools/auto_reboot.sh` 每次成功发起重启 -1（失败回滚），为 0 时拒绝重启并写 `REBOOT-BUDGET-EXHAUSTED` + `stop`；`auto_prompt.md`/`docs/AUTO-LOOP.md` 同步说明；已实测配额 0 的拒绝路径并恢复为 10。
  - 面板（`tools/gen_dashboard.py`）新增「重启配额 N / 10」磁贴（含进度条与状态徽标）与「自动闭环 → 重启配额」状态行；另修正 Intel 端口识别（按非 stub MAC 的 Wi-Fi 端口）与续跑次数统计（按 finished 行）。
  - 第 2 次真机启动自动闭环：`SUMMARY: PASS`（两 Wi-Fi 端口，Intel 恢复）；无头 Claude 续跑 rc=0，已将 P1 标为已完成、P2 标为进行中，拉取 OpenBSD `mwx(4)` 源码（`.tmp/ref/openbsd-mwx/if_mwx.c`、`if_mwxreg.h`）并写出 `hal_mwx/PORTING-NOTES.md`、`mtk_mwx_reg.h`、`mtk_mwx_var.h` 骨架。
- 2026-12-22：**P2 第二步（B1 + B3）**（自动闭环 round 1/3）。`hal_mwx/MtkMwx.cpp` 移植 mwx 寄存器访问（`mt7921_fixed_map` + HIF L1 remap + `regRead/regWrite/regRmw/regPoll`）、`mcuFwPmctrl/mcuDrvPmctrl` 握手，`attach()` 中 `hwProbe()` 映射 BAR0 并读 `MT_HW_CHIPID/MT_HW_REV/MT_HW_BOUND`（失败回退 P1 行为）；`p1_analyze.py`/`gen_dashboard.py` 增加 `P2 hwProbe 日志` 等信号。已构建、部署到 U 盘 EFI 并触发重启验证。
- 2026-12-22：**P2 第三步（hwProbe 结果可见化）**（自动闭环 boot 3BAC round 1/3）。
  - 发现 `XYLog`→`kprintf` 不进 unified log 且 `dmesg` 需 root，上一轮 B1/B3 结果不可观测；改为在 `MtkMwx::hwProbe()` 用 `setProperty` 在 `AirportMtk7922` 上发布 IORegistry 属性 `MtkHwProbe`（`probing`/`ok`/`unavailable:bar-map(err=N)`/`unavailable:fw-own-timeout`/`unavailable:drv-own-timeout`）、`MtkChipId`、`MtkHwRev`、`MtkBound`、`MtkBarSize`。
  - `p1_autocheck.sh` 抓取 `Mtk*` 属性；`p1_analyze.py` 用 ioreg 属性替代 kprintf 日志信号并在报告输出 `[P2 hwProbe (ioreg 属性)]` 段与对应提示；`gen_dashboard.py` 在检查明细里展示这些字段。
  - build clean 通过（849 符号）；已部署并重启（配额 9→8）。下一轮按 `MtkHwProbe` 值决定进入 B4/B5 或按 diag 修复 B1/B3。
- 2026-12-22：重启配额初始值调整为 100（`tools/auto_reboot.sh` 的 `BUDGET_INIT=100`、`tools/gen_dashboard.py` 的 `budget_init=100`、`.tmp/auto-loop/reboot_budget=100`；面板显示 `100 / 100`，文档同步）。
- 2026-12-22：补上「3 轮结束未重启」的闭环缺口：`tools/auto_loop.sh` 在同 boot 续跑达到 `ROUNDS_PER_BOOT=3`、最后一轮有进展且无 stop/REBOOTING/REBOOT-NEEDED/DEPLOY-BLOCKED/no-reboot 标记时，自动调用 `tools/auto_reboot.sh`（消耗 1 次重启配额）开启下一个 boot 批次；无进展或异常则保持空闲。面板空闲文案与 `docs/AUTO-LOOP.md`、`auto_prompt.md` 同步。
- 2026-12-22：**闭环改为“同 boot 连续续跑、重启只用于真机验证”**（用户要求：不得用重启续轮次，伤硬件）。
  - `tools/auto_loop.sh` 重写为常驻长跑（单实例锁，`auto_loop.pid`）：每 boot 首次跑一次 `p1_autocheck.sh`；之后同 boot 连续续跑无头 Claude（`progress.md` 有更新即 `sleep 5` 后下一轮，**不重启**）；`REBOOTING` 出现才退出等重启。安全阀：连续无进展 2 次 / 连续 `rc!=0` 3 次 → 写 `stop`；空闲 60 s 重试；同 boot 30 轮冷却 300 s；累计 300 轮写 `stop`；`VERIFY-PENDING` 存在时等待手动重启不开始新轮次。
  - `tools/auto_reboot.sh`：新增 `verify-mode`（`.tmp/auto-loop/verify-mode`，默认 `auto`；`manual` 时只写 `VERIFY-PENDING` 并返回 4，`--force` 绕过）；移除任何“达到轮次上限自动重启”的路径。
  - `tools/auto_prompt.md` 重写：普通轮次只开发不重启；鼓励合并验证点（可本地验证的小步攒到硬件检查点再 `deploy_usb.sh` + `auto_reboot.sh`）；加入 `verify-mode=manual` 返回 4 的处理。
  - `tools/gen_dashboard.py` / `docs/AUTO-LOOP.md`：实时横幅支持“同 boot 第 N 轮（连续续跑，不重启）”与“待重启验证（手动档）”；自动闭环区新增 verify-mode / VERIFY-PENDING 状态行；文档同步。
- 2026-12-22：**验收标准放宽（用户指示）**：P2 的“冷/热启 20 次无 panic”改为“冷/热启 1 次无 panic”；P5 等类似重复性/长时指标同理放宽（短时使用无 panic、睡眠唤醒一次即可、吞吐作为参考值）。
- 2026-12-22：**P2 完成（B7b 固件下载 → B8 读 MAC → B9 MCU 初始化）**。
  - B7b：修复 MCU 应答路径（下载前应答在 RX ring 0 `0xd4500`，下载后在 ring 4 `0xd4540`，两 ring 都轮询；`PATCH_SEM_CONTROL` 状态字节按 Linux/OpenBSD 取 mcu_rxd 第 4 个 dword 即 offset 32）；补齐 `MT_WFDMA0_HOST_INT_ENA` 掩码、DMASHDL bypass、第二次 WFSYS reset、`MT_SWDEF_MODE=NORMAL`、DMA 物理地址 32 位约束。真机：`MtkFw=ok`，固件版本 `____000000`（`20260724143402`）。
  - B8：新增 `mcuGetNicCapability()`（`MCU_CE_CMD_GET_NIC_CAPAB 0x0004008a`，TLV 解析 `MT_NIC_CAP_MAC_ADDR=7` / `MT_NIC_CAP_PHY=8`）；`mcuSendCmd()` 补全 CE/ext 命令的 `ext_cid`/`set_query`；真机：`MtkMac=58:cd:c9:21:e2:4b`、`MtkNicCap=ok (n=22 nss=2 path=0xf)`，`ic_myaddr` 使用真实 MAC。
  - B9：`mcuFwLog2Host(1)`（`MCU_CE_CMD_FWLOG_2_HOST 0x000400c5`，fire-and-forget）+ `mcuSetEeprom()`（`MCU_EXT_CMD_EFUSE_BUFFER_MODE 0x000021ed`，等应答），对应 OpenBSD `mwx_init_hardware` 中 nic capability 之后的初始化顺序。
  - 真机自动检查连续 `SUMMARY: PASS`、无 panic，Intel Wi-Fi 保持唯一/默认口（P2 暂停发布 stub 接口）。面板新增「路线图进度」下方「每轮重启后的进展」列表；「当前检查明细」默认折叠。
- 2026-12-22：重启配额初始值调整为 1000（`tools/auto_reboot.sh` `BUDGET_INIT=1000`、`tools/gen_dashboard.py` `budget_init=1000`、`.tmp/auto-loop/reboot_budget=1000`；面板显示 `1000 / 1000`，`auto_prompt.md` / `docs/AUTO-LOOP.md` 同步）。
- 2026-12-22：**P3 扫描链路真机跑通**。MCU 前置初始化（deep_sleep/mac_enable/channel_domain/rate_txpower/mac_init/reset_counters/UNI add_dev/set_edca）全部 `Mtk*=ok`；`START_HW_SCAN`（active wildcard，38 信道）约 5s 完成，scan-done eid=0x0d，`beacon_scan_num` 与返回帧数一致；扫描结果实际以 `PTK_TYPE_RX_EVENT(7)+flag=1 → NORMAL_MCU` 经 ring4 送达，帧偏移按 rxd1 GROUP 位计算（24 + groups + pad），已解析并注入 net80211（`ieee80211_find_rxnode`/`ieee80211_inputm`），支持 beacon/probe-resp/SSID/信道/RSSI；P3 默认发布接口（`MtkInterface=enabled`，`-mtknone` 可关闭），本卡为 en3（真实 MAC）、Intel 仍 en2；用户态 CoreWLAN `scanForNetworks` 在本卡返回 11 条网络（Home/Modern/iTV-42NV 等，信道/RSSI 与 Intel 一致）。另修复 `auto_loop.sh` 单实例锁在重启后 PID 复用导致闭环不启动的问题（校验进程命令行）。
- 2026-12-22（P4 第一批，同 boot 续跑）：**TX 路径 + 信道切换 + STA_REC_UPDATE + AUTH 自测**。`hal_mwx/MtkMwx.cpp` 新增 `mwxTxFrame`（TX data ring 0xd4300，64B txwi/TXP + 帧、TXP ptr、OpenBSD txwi 字段）、`startTx`（if_start drain `ic_mgtq`/`if_snd`）、`mcuSetChannel`（EXT CHANNEL_SWITCH 0x8ed）、`mcuStaUpdate`（UNI STA_REC_UPDATE 0x20003，basic/phy/ra/state/wtbl TLVs，wcid=1）、`mwxAuthTest`（扫描后自动选最强 AP → 切信道 → STA 更新 → `ieee80211_node_join_bss` 发 AUTH → 轮询注入 AUTH/ASSOC_RESP 3s）；`rxParseFrame` 增加 auth/assoc 计数与 AUTH 状态后 mgmt 注入；接口 `if_softc` 改指 HAL 实例。属性新增 `MtkChanSet/MtkStaUpd/MtkTx/MtkTxLast/MtkAuthTest/MtkStaState`，分析器/自检脚本同步。待真机验证。
- 2026-12-22（P4 真机验证 1 + 第二批，同 boot 续跑）：**AUTH/ASSOC 真机打通（SCAN→AUTH→ASSOC→RUN，Home ch149），TX data ring/STA_REC_UPDATE/信道切换均 ok**；随后实现连续 RX 轮询（bridge 50ms `rxPollTimer`→`MtkHalService::pollRx`）、RUN 状态 DATA 帧注入 net80211、`ic_newstate` 包装（SCAN 异步 hw scan→`ieee80211_end_scan`；AUTH 自动 `assocSetup`；消除默认状态机 PROBE_REQ 重试风暴）、关联后 `mwxDataTest`（DHCP Discover DATA 帧 TX+3s RX DATA 统计）。新增属性 `MtkAssocSetup/MtkDataTest/MtkNewState/MtkScanAsync`，分析器/自检脚本同步。待真机验证。
- 2026-12-22（P4 真机验证 2 后续修复，同 boot 续跑）：**连续 RX 轮询/50ms 定时器/异步扫描循环真机工作**（MtkScanAsync runs/done 持续增长、无 PROBE_REQ 风暴、无 panic）；发现二次 STA_REC_UPDATE 失败（status=0x10003）与 MCU 响应缓冲竞争/未删旧 STA 项有关，且 `mwxTxFrame` 帧类型比较把 DATA 当 MGMT。修复：MCU 响应按 seq 独立保存 + 过滤 unsolicited 事件、`assocSetup` 先 add=false 删除旧 STA 再重加、TX 类型 raw 比较、`MtkStaUpd` 增加 seq/rsp 诊断、`MtkAssocSetup` 增加 net80211 flags/des/rsn/psk 诊断。待真机验证。
- 2026-12-23（panic 修复，交互轮）：23:42 部署版（UUID 47687AFB…）启动约 36s 后 double fault；符号化确认是 RX 重入递归：`mcuPollRing` 在 `rxParseFrame`（注入 DEAUTH→`recv_deauth`→`new_state(AUTH)`→`assocSetup`→`mcuWaitResp`→`mcuPollRx`→`mcuPollRing`）返回前未推进 `q->cons`，嵌套轮询重复读到同一 DEAUTH 帧，无限递归导致栈溢出。修复：`mcuPollRing`/`rxPollDataRing` 改为先回填+推进 `prod/cons/CPU_IDX` 再分发；`handleNewState` 增加重入保护（嵌套请求延迟到 `pollRx` 顶层处理，`defer=` 计数）；`assocSetup` 执行 MCU 命令期间临时关闭 RX 注入；`attach` 初始化相关标志。已构建（906 符号）并部署到 U 盘 EFI（内置 EFI 未动）；待用户从 USB EFI 重新启动验证。
- 2026-12-23（P4 WPA2 offload，同 boot 续跑）：修复版 kext 在 USB EFI 启动稳定无 panic（`SUMMARY: PASS`），airportd 自动 setASSOCIATE Home（flags 0x10660001 des=4 rsn=1 psk=1），AUTH/ASSOC/RUN 循环并收发 EAPOL/数据帧（MtkTx data=135、MtkRxFrames data=127；4-way 未完成）。本轮实现硬件 CCMP 密钥下发：`ic_set_key/ic_delete_key` 覆写 → `mcuStaKeyUpdate()`（UNI STA_REC_UPDATE + STA_REC_KEY TLV，add/delete，pairwise wcid=1/group wcid=19 muar 0x0e），RX `rxd1 SEC_MODE` 判定 `IEEE80211_RXI_HWDEC` 并清除 Protected bit（OpenBSD mwx 方式），TX 统计 EAPOL/Protected，属性 `MtkKey/MtkWpa` 与 p1_analyze 信号。待真机验证。
- 2026-12-23（P4 WPA2 offload 验证 1）：key-offload 版启动稳定无 panic；真机 `MtkWpa eapol_tx=154 eapol_rx=154 pair=0 group=0 port=0`，4-way 卡在 AP msg1→STA msg2（ic_set_key 未触发），判断 DATA 帧走硬件 RA 未真正发出（mgmt 走 FIX_RATE 正常）。本轮将 DATA 也强制固定速率（FIX_RATE|HTC_VLD + txwi[6] 速率），并新增 EAPOL msg1..4 TX/RX 分类计数诊断（MtkWpa tx1..4/rx1..4）。待真机验证。
- 2026-12-23（P4 WPA2 软件加密切换，同 boot 续跑）：固定速率 DATA 后 4-way 握手真机打通（EAPOL msg2→msg3→msg4、`STA_REC_KEY` pair/group add status=0、`port=1`、protected TX 帧发出），但 `prot_rx=0/hwdec=0` 且约 4s 后 AP 断开重连 → 硬件 CCMP 未实际生效。本轮切换 `fHwCrypto=false` 软件 CCMP 路径：`ic_set_key` 回到默认 `ieee80211_set_key`（SWCRYPTO+AES ctx）、`startTx` 对 Protected 帧调用 `ieee80211_encrypt`、txwi 不再置 PROTECT_FRAME、RX 保持加密帧交 net80211 软件 `ieee80211_decrypt`；修正 EAPOL MIC 位（0x0100）分类。待真机验证。

- 2026-12-23（P5 验收完成，同 boot 续跑/交互轮）：RX BA/AMPDU 接受路径（`ic_ampdu_rx_start` 下发 WTBL_BA RECIPIENT + STA_REC_BA，net80211 ADDBA Response SUCCESS）验证稳定，A-MPDU 下行正常；修复 AP ADDBA Request 被丢弃导致的 ~100ms 延迟问题（ACTION 帧注入 net80211）；实现关/开 Wi-Fi（setPOWER off/on）自动重扫+重新认证关联（`fReconnecting`，两次 off/on 均恢复 RUN/WPA2/BA/IP/ping），`setPowerStateOn()` 补 `enableAdapter`；实现 TX 平滑 RSSI 速率阶梯 + TXFREE 自适应降速（修复 RSSI 陈旧选 36Mbps 导致上行全部 drop 断网的问题）；新增 `MtkBa/MtkRxTid/MtkTcpDiag gapx+deliv/MtkTxCtrl/MtkTiming hal` 等诊断；外置天线 RSSI -46、下行 HT MCS7、上行 54M 0% 丢包；吞吐参考项实测 ~1.4–1.6 MB/s（瓶颈在 AP 封 802.11 SN 前的 TCP 段缺失/重传与批处理 ACK 延迟，非 RF；尝试分批 if_input 反而降低吞吐已回退）。面板“每轮重启后的进展”增加每页 10 条分页；ROADMAP P5 标为已完成（实际系统睡眠唤醒待人工一次验证）。
- 2026-12-23（MTK vs Intel 速度对比，用户交互轮）：新 boot（2ms idle poll 回退版）同网络 aliyun `ls-lR.gz`：MTK en3 8s 2.17MB/s、6s×4 轮 1.44/2.03/2.48/1.95MB/s（平均约 1.98MB/s ≈15.8Mbps），Intel en2 8s 16.5MB/s、6s×4 轮 28.6/24.3/22.5/24.0MB/s（平均约 23.2MB/s ≈186Mbps）；网关 ping（0% 丢包）MTK avg 9.9/11.6ms vs Intel 2.7/3.2ms。外置天线 RSSI -32~-36dBm、下行 HT MCS7、上行 54M drop=0 retry 极低 → 瓶颈不在 RF。README 同步更新当前状态、诊断属性与已知限制。
- 2026-12-23（P4 验收完成，同 boot 续跑）：软件 CCMP 路径真机打通 WPA2-PSK 全链路：`MtkWpa eapol_tx=8 eapol_rx=11 prot_tx=153 prot_rx=71 pair=1 group=1 port=1 keyflags=0x18 tx2=4 tx4=4 rx1=4 rx3=7`、`MtkStaState=RUN` 稳定（`MtkNewState n=28` 不再 4s 循环）、无 panic；en3 获得 `10.67.1.81/24` 且 status active，`ping -b en3` 网关 10.67.1.1 与公网 223.5.5.5 均 2/2 通。自检脚本/分析器新增 `MTK connectivity`（IP/ping 网关）段与 P4 验收信号；ROADMAP P3/P4 标为已完成，进入 P5（速率控制/AMPDU/吞吐/稳定性）。
- 2026-12-23（**性能优化里程碑，同 boot 多轮自动闭环**）：对照 Linux mt76/mt7921 与 itlwm net80211，将 MT7922 链接从 HT20 1SS 推进到 **VHT80 2SS MCS9（866.7Mbps）**并消除驱动侧 RX 每帧瓶颈：
  - 协商/固件：STA_REC_STATE=ASSOC、AP AMPDU params、RLM+IFS_TIME、硬件 RA；HT40（5G 配对/center/bw/sco/ht_op_info，S_RUN 重发 chanctx 修复关联后才协商 40MHz 的时序）；VHT80（5G VHT flags、ic_vhtcaps/vht_mcs_map、F_VHTON+F_HTON 并存、PHY_MODE_AC、STA_REC_VHT/WTBL_VHT TLV、mcuSetChannel/RLM bw=80 与中心信道、channel_init 仅置 11AC）。真机采样 `rxrate mode=4 idx=9 nsts=2 fm=2`、TXS `rate=0x508`（VHT MCS8 2SS）。
  - 软件 CCMP：每帧 180 次单块 AES-CT bitslice 约 80–100us → 改为表驱动 `crypto/rijndael.c`（单块 75ns vs 457ns，实测 `dec` 9–20us）；并实现单段 mbuf 原地解密剥离 CCMP 头/MIC 快路径（`fast=all slow=0`，降 `copy=0`）。
  - 每帧开销：修复 RX 热路径每帧 `timeout_*` 经 `gMtkCommandGate` 跨 IO80211 workloop 调用（`ba_gap_armed/ba_to_armed` 影子状态 + 节流、`timeout_pending` 直接读）；发现 `dmaAlloc` 的 `kIOMapInhibitCache` 使 RX ring uncached（memcpy 53–86us/帧）→ 改 cacheable coherent DMA（`copy_avg 53–86us→0us`、`loop_avg 143→~21us`、`parse_avg→~20us`）；`MT_TXD5_TX_STATUS_HOST` 仅限 mgmt/ping，避免每 TCP ACK 回写 TXS。
  - 实测：干净路径（HuaweiCloud 镜像）en3 单流 **6.63–7.53MB/s**（26.5–30.1MB/4s，VHT80 ch44 中心42，BSSID .53），`deliv ok 无 gap/dup`、`tx free drop=0`、空闲 ping 9.3ms；低吞吐时段对照 Tsinghua/Tencent（0.56–2.3MB/s）与 en2 显示主要受上游/TCP 重排与 AP bufferbloat 影响（交叉负载实验：en3 下载时 en2 ping 600ms、en2 下载时 en3 ping 397ms）；驱动每帧处理已降至 ~21–23us。
  - 诊断新增：`MtkTiming split[prep/node/rel/copy/set/loop]/dec[avg/max/fast/slow]/ifin_int`、`MtkChanSet bw/cc`、`MtkBss chw/htop/cf1/vhtc/vhtw`、`MtkBa tmo/gapw/garm/tarm`、`MtkScanAll`（节点 BSSID/RSSI/信道/htop/VHT 宽度与能力）、`MtkRing rxrate fm/bssrssi`。
- 2026-12-23（补充复测/回归）：干净路径（HuaweiCloud 镜像）MTK en3 单流实测再达 **8.06MB/s（24.2MB/3s）**；`networksetup -setairportpower en3 off/on`（P5 power toggle）回归通过：自动 init→scan→auth→assoc→RUN、WPA2 端口授权恢复、BA 重建（`bs=2`）、DHCP 恢复、重连后 **9.90MB/s（29.75MB/3s）**，无 panic；`MtkScanAll` 可列出 e8:9f:80 与 c4:41:1e 两组 Home BSSID 节点（RSSI/信道/htop/VHT 宽度/能力）。
- 2026-12-23（收尾）：新增 `docs/ACCEPTANCE.md` 验收总结（P0–P5 + 性能里程碑证据矩阵/复现命令/待办）与 `docs/P6-ASSESSMENT.md` 评估；README 文档索引更新；P5 行同步为 VHT80/6.6–9.9MB/s 实测结果。
- 2026-12-23（P6a）：实现 160MHz 支持并部署验证：`CMD_CBW_160MHZ=3`、`IEEE80211_CHAN_VHT160`（36–64/100–128 共 16 通道，`MtkChanCap vht160=16 vht80=24 ht40=24 c5g=25`）、`ic_vhtcaps` 加 `SUPP_CHAN_WIDTH_160MHZ|SHORT_GI_160`、`mcuSetChannel`/`mcuUpdateBss` 支持 `WIDTH_160`；当前 80MHz AP 回归通过（`chw=3 vhtw=1 cf1=5210`、`MtkChanSet cc=42 bw=2`、WPA2/BA ok、3s 单流 22.59MB=7.52MB/s、`deliv` 无 gap/dup、`rxrate mode=4 idx=9 msg fm=2`、无 panic；`dec 16us copy=0 loop=18us`）。
- 2026-12-23（**主要目标切换 P7 + dashboard 目标进度监控**，用户交互轮）：用户明确将「下载速度逼近 Intel WiFi」作为接下来的主要目标。ROADMAP 新增 P7（进行中）；`tools/gen_dashboard.py` 新增首页「主要目标 · 下载速率逼近 Intel WiFi」卡片：读取 `.tmp/bench/bench-*.json`，展示最新完整基准 en3/en2 中位速率比（进度条满格=追平 100%，刻度线=90% 逼近目标）、en2/en3 对比条（MB/s 与 Mbps）、距目标差距、历史最佳/首次基线、en3 关联 BSSID/cf1、样本与方法、复测命令，以及最近 10 次基准表（时间/标签/BSSID/双接口速率/比值/完成或中止）；`wifi_bench.py` 每次结束自动刷新 dashboard。首批基线（交替 3s 单流，HuaweiCloud）：干净窗口 en3 11.7–13.2 MB/s vs en2 20.8–26.8 MB/s（0.41–0.52×）；en3 漫游到卫星节点 `.53`/屏幕共享噪声时 en3 0–4.8 MB/s vs en2 27–31 MB/s（比值最低 0.02×）。
- 2026-12-23（用户交互轮：新增后置目标 P8）：按用户要求将「Wi-Fi 识别到的国家和地区」「是否支持定位」列入后续必须完成的目标，**优先级低于下载速率（P7）**。ROADMAP 新增 **P8 国家/地区与定位支持（后置，未开始）** 并在顶部状态与面板首页目标卡片「后续目标」栏展示；现状核查：HAL `getFirmwareCountryCode()` 返回 `"00"`、`getLOCALE()` 返回 `APPLE80211_LOCALE_FCC`、`getCOUNTRY_CODE()` 仅回退 boot-arg/geo override，尚无 802.11d Country IE 解析与固件国家码读取；桥接层未发现定位服务相关能力上报。待 P7 达成后再启动 P8。
- 2026-12-23（用户交互轮：P8 定位目标修正）：用户明确「是否支持定位」改为「**支持定位**」——本质是要**完成定位功能**，而不仅是判断是否可行。P8 阶段名更新为「国家/地区识别与定位支持（后置）」，② 改为必须实现 macOS 定位服务（CoreLocation/Wi-Fi 定位）所需驱动/接口能力，验收标准改为“在系统/App 中通过 MTK Wi-Fi 实际完成定位（CoreLocation 成功获取位置）”；优先级仍低于 P7 下载速率。

- 2026-12-24（**P7 重大进展：TX A-MPDU originator BA 默认启用**）：对照 Linux mac80211/mt7921 补齐 TX 方向 Block Ack 会话：`IEEE80211_C_TX_AMPDU` 默认开启；port_valid 后立即触发 ADDBA Request（不再等首个 QoS 数据帧的 1s 定时器）；收到 ADDBA Response 后经 `ic_ampdu_tx_start` → `mcuTxBaUpdate` 配置 `WTBL_BA`/`STA_REC_BA` originator（ba_type=1, sn=ssn, ba_en=1）；net80211 `ieee80211_recv_addba_resp` 采用 AP 响应窗口（实测 bufsz=64，修复此前 256 超出 AP 重排窗口导致的 ~0.78/msdu 重传）；`mwxTxFrame` 对已建立 BA 的 TID 去除 `MT_TXD3_BA_DISABLE`，并对 ADDBA Request 置 `MT_TXD5_ADD_BA`；重关联/MTTB0 正确复位（per-tid 待处理队列，重连后自动重新握手）。同 boot A/B：TX BA off 19.5–20.6 MB/s → on 24.9–29.8 MB/s；3-run ratio 0.75（off）→ 0.80–1.31（on，环境波动）。另纠正历史认知：AP→en3 下行其实是平均 ~54 MPDU/PPDU 的大 A-MPDU（RX 描述符 MACTIME 为 per-MPDU 时间戳）；`MTRP`（RX poll 上限 16 会降至 18.1 MB/s，32–256 无显著差异，保持默认 256）；`MTIF` 槽位覆盖经安全重连实测：BSS IFS_TIME slot=20/9 对 txdel（107）与 AIFS 斜率（+8 units/AIFS）无影响。

- 2026-12-24（**P8 完成**）：① 802.11d Country IE 解析/上报与 LOCALE 映射，en3 显示 Locale FCC / Country Code US（原 0）；② 关联态后台扫描（`ic_bgscan_start`/`MtkBgScan`/信道子集）使 en3 CoreWLAN 扫描 1→15/16 结果，locationd 收到 en3 scanCache 4 条结果后完成 Wi-Fi 定位 fix（usableAps 2 conf 67 outcome fix）。
- 2026-12-24（P8 扫描收敛收尾）：`fakeScanDone()` 延迟至 `bgscanBusy()` 结束（`MtkScanDoneDefer` 属性）、`pollRx()` 在 `ieee80211_end_scan()` 后再清 `fBgScanActive`；新增 bgscan 结束后 4s 冷却（`fBgScanEndTick`/`bgscanRecent()`/`fBgScanSkips`，`MtkBgScan` 带 `skip=`），冷却期 `setSCANCACHE_CLEAR()` 保留节点树，使 airportd channel-subset burst 只做 1 次固件扫描。真机（boot 05:19）：开机 AutoJoin en3 burst 1.8s（1×bgscan 0.609s + 12×0.105s），每子集 15 results，locationd resultCount 9 usableAps 6 conf 75 fix acc 44；`cw_scan_en3` 2s（原 8–9s），扫描期间 en3 ping avg 8.3ms/max 48ms（原 90/286ms）；`MtkBgScan end done=1 runs=2 ok=2 skip=12 state=RUN`；`p7-check-10` ratio median 1.031（en2 22.33 / en3 23.03 MB/s）无回归。
- 2026-12-24（P7 持续采样 + 稳定性巡检，boot 05:19 同 boot 续跑）：`p7-check-10`（en2 中位 22.33 / en3 23.03 MB/s，ratio 1.031，均值 0.934）、`p7-check-11`（en2 28.30 / en3 27.96 MB/s，ratio 0.988，均值 1.082；en3 26.72–29.23 稳定）；按现行口径累计 TX BA on 多-run 27 次 ratio 中位 0.903 / 均值 0.977 / 范围 0.726–2.133，en2 干净窗口（中位≥28MB/s）16 次 ratio 中位 0.810（0.726–0.988）。无新 panic（最新 Kernel panic 仍 01:46），`MtkRing bus=0 mism=0`、`MtkWpa rx_err=0 prot_rx=86777`、`dec fast=86774 slow=0`、`MtkBa fix=0 tmo=0 bs=2`、`MtkCountry cc=US hits=3945`；`system_profiler` en3 仍 Locale FCC / Country Code US；`MtkBgScan runs=2 ok=2 skip=12`。
- 2026-12-24（README 同步 P7/P8 完成状态 + P7 采样）：README 当前状态/性能/已知限制/诊断属性更新为 P7 条件性达标与 P8 完成（含扫描收敛与定位证据）；`p7-check-12` en2 中位 29.81 / en3 26.10 MB/s → ratio 0.876、均值 0.843（累计 30 次多-run 中位 0.911，不含实验恢复行 27 次中位 0.903；en2 干净窗口 17 次中位 0.812，0.726–0.988）；`docs/ACCEPTANCE.md` P7 行追加后续监控数据。当前工作区含两处 P8 收尾小改动（`MtkScanDoneDefer posts` 全量刷新、`getLOCALE` geo 回退）已构建 987 符号，待下次验证点合并部署；无新 panic。
- 2026-12-24（bgscan dwell 60ms + 两项 P8 收尾小改 真机验证，boot 05:36）：`mcuHwScanChans()` 增加 dwell 参数，关联态 bgscan 用 60ms（初始连接全信道扫描仍 120ms）、`fScanDonePosts` 每次 post 刷新、`getLOCALE` 回退 `geo_location_cc`。真机：`MtkScanDoneDefer="defers=3 posts=14 last_wait=0"`（posts 准确）；开机 AutoJoin en3 burst 首子集 **0.406s**（原 0.609s）+ 12×~0.105s（总 ~1.7s），13 子集均 `returned 15 results`；locationd 启动期 `usableAps 6 / Fix acc 44`（05:36:07–23）、burst 后 `resultCount 9`；`cw_scan_en3` 首子集 **0.916s**（原 1.214s）、总 ~1.7s，`MtkBgScan runs 1→2 ok=2 skip=12`、`defers 3→11 posts 14→21`，扫描期间 en3 ping 20/20（avg 11.45ms / max 115.6ms；dwell120 时单次 avg 8.3 / max 48ms）、扫描后 locationd 按 60s 定时恢复；`p7-check-13` en2 28.46 / en3 25.68 MB/s（en3 24.7/31.5/25.7，三次 rx_gap=0 rx_dup=0）ratio 中位 0.902 / 均值 0.920 无回归；无 panic。
- 2026-12-24（P7 持续采样）：`p7-check-13` en2 28.46 / en3 25.68 MB/s（24.69/31.48/25.68，三次 rx_gap=0 rx_dup=0）ratio 0.902；`p7-check-14` en2 29.44 / en3 24.73（18.50/24.73/26.08，三次 rx_gap=0 rx_dup=0）ratio 0.840；累计 32 次多-run 中位 0.903（排除实验恢复行 30 次 0.897 / 29 次 0.902），en2 干净窗口 19 次中位 0.840（0.726–0.988）；docs/ACCEPTANCE.md、README 统计同步。
- 2026-12-24（扫描与数据并发健壮性验证）：`cw_scan_en3` 与 en3 单流下载并发进行（扫描开始 0.5s 后发起 6s 上限单流 curl，HuaweiCloud）：curl `http=200 size=41133765 time=1.83s speed=22.43MB/s`（224Mbps，与常规 ~24–28MB/s 基本持平，扫描未造成明显吞吐损失）；`MtkBgScan runs 2→3 ok=3 skip=18`、`MtkScanDoneDefer defers 11→19 posts 21→28`；`MtkStaState=RUN`、`MtkRing seen=frm=92395 bus=0 mism=0`；扫描后 ping -b en3 5.69ms（5 包 0 丢）；无 panic。
- 2026-12-24（P7 持续采样/健康巡检，boot 05:36）：`p7-check-15` en2 22.42/32.05/35.73（中位 32.05）/ en3 29.40/25.79/22.77（中位 25.79）→ ratio 中位 0.805 / 均值 0.864，三次 en3 `rx_gap=0 rx_dup=0`；累计 33 次多-run 中位 0.902（排除实验恢复行 31 次 0.891 / 30 次 0.897），en2 干净窗口 20 次中位 0.826（0.726–0.988）；README/ACCEPTANCE/ROADMAP 统计同步。健康：`MtkStaState=RUN`、`MtkNewState n=4`、`MtkRing seen=frm=144880 bus=0 mism=0`、`MtkWpa prot_rx=144877 rx_err=0`、`MtkBa bs=2 fix=0`、`MtkBgScan runs=3 ok=3 skip=18`、`MtkScanDoneDefer defers=19 posts=28`、无新 panic。
- 2026-12-24（P5 回归：Wi-Fi 关/开自动重连，最终 kext boot 05:36）：`networksetup -setairportpower en3 off` → `status: inactive`；`on` 后 **9s 恢复** `MtkStaState=RUN` + IP 10.67.1.81；`MtkNewState n 4→14`（scan=4 auth=3 assoc=3 run=3 init=1）；WPA2 重新握手 `MtkWpa eapol_tx 2→6 eapol_rx 3→7 tx2=3 rx3=3 pair=1 group=1 port=1 rx_err=0`；TX BA 重建 `MtkTxBaState st0=2 act0=1 last[tid=0 ssn=2 win=64]`；`MtkBgScan runs=3 ok=3`；`MtkRing seen=frm=81 bus=0 mism=0`；ping -b en3 5/5 0 丢 avg 6.30ms；随后单流下载 `http=200 41.1MB/1.755s = 23.43MB/s`；无 panic。
- 2026-12-24（重连后 en3 后台扫描 + locationd 消费 en3 结果，boot 05:36）：`setairportpower en3 on` 恢复后机场 AutoJoin 自动在 en3 发起 BEST CONNECTED 全信道 burst（05:48:22，13 子集）：首子集 **0.406s**（dwell 60ms）+ 12×~0.105s（总 ~1.6s），各子集 `returned 12 results`；`MtkBgScan runs 3→4 ok=4 skip=24`、`MtkScanDoneDefer defers 19→22 posts 28→42 last_wait=0`；locationd 同期 `scanCache resultCount 6 → usableAps 4 → @ClxWifi Fix 1 acc 53.00 → outcome fix`（05:48:22.233，来自 en3 scanCache 通知）；随后 `nexttimer 300`。
- 2026-12-24（P7 采样 + locationd 300s 周期复核，boot 05:36）：`p7-check-16`（重连后）en2 32.62/25.55/28.51（中位 28.51）/ en3 31.88/29.41/25.17（中位 **29.41**，均值 28.82；三次 `rx_gap=0 rx_dup=0`）→ ratio 中位 **1.032** / 均值 0.998；累计 34 次多-run 中位 0.903（排除实验恢复行 32 次 0.897 / 31 次 0.902），en2 干净窗口 21 次中位 0.840（0.726–1.032）。locationd 300s 周期 05:53:22（scanType=2）由 en2 执行 → `resultCount 4 → usableAps 2 → @ClxWifi Fix 1 acc 53.00 → outcome fix`，`nexttimer 300`；`MtkStaState=RUN`、`MtkBgScan runs=4 ok=4 skip=24`、`MtkCountry cc=US hits=10319`；无 panic。
- 2026-12-24（P7 持续采样）：`p7-check-17` en2 24.36/26.09/27.36（中位 26.09）/ en3 27.61/23.97/23.06（中位 23.97）→ ratio 中位 0.919 / 均值 0.959，三次 en3 `rx_gap=0 rx_dup=0`；累计 35 次多-run 中位 0.903 / 均值 0.980（排除实验恢复行 33 次中位 0.902；再排除 MTPI 32 次中位 0.903），en2 干净窗口 21 次中位 0.840（0.726–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-18` en2 22.40/28.81/33.82（中位 28.81）/ en3 26.88/25.90/20.53（中位 25.90）→ ratio 中位 0.899 / 均值 0.881，三次 en3 `rx_gap=0 rx_dup=0`；累计 36 次多-run 中位 0.903 / 均值 0.978（排除实验恢复行 34 次中位 0.901；再排除 MTPI 33 次中位 0.902），en2 干净窗口 22 次中位 0.849（0.726–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-19` en2 26.04/29.03/29.77（中位 29.03）/ en3 29.06/27.04/23.23（中位 27.04）→ ratio 中位 0.931 / 均值 0.935，三次 en3 `rx_gap=0 rx_dup=0`；累计 37 次多-run 中位 0.903 / 均值 0.977（排除实验恢复行 35 次中位 0.902；再排除 MTPI 34 次中位 0.903），en2 干净窗口 23 次中位 0.858（0.726–1.032）；docs/README 统计同步。
- 2026-12-24（重连后 P8 扫描回归）：`cw_scan_en3` 在 en3 off/on 重连后再次执行正常：首子集 0.908s + 6×~0.103s（总 ~1.5s），`MtkBgScan runs 4→5 ok=5 skip=24→36`、`MtkScanDoneDefer defers 22→30 posts 42→49 last_wait=0`，`MtkScanAll` 12+ 节点（含 1401 ch1），`en3 scan count=4`（airportd 非授权过滤），扫描后 ping -b en3 5/5 0 丢 avg 6.52ms；无 panic。
- 2026-12-24（手动 en3 扫描后 locationd 直接获 fix）：06:04:34 `cw_scan_en3`（en3 重连后）首子集 0.908s + 6×0.103s；`SCAN_CACHE_UPDATED (en3)` → locationd 06:04:34.078 `resultCount 4 → usableAps 2 → @ClxWifi Fix 1 acc 53.00 → outcome fix`（`nexttimer 300`），本次未出现 nofix；后续各子集持续 resultCount 4（05:39 无重连时曾出现 resultCount 0/nofix 后 60s 恢复）。
- 2026-12-24（系统可见状态复核，重连后）：`system_profiler SPAirPortDataType` en3：Card Type Wi-Fi (0x14C3,0xE0CD)、MAC 58:cd:c9:21:e2:4b、Locale FCC、Country Code US、Supported PHY a/b/g/n/ac、Channels 1–13 + 36–165、Status Connected、Current Network 802.11ac ch149 (5GHz,80MHz) US WPA2 Personal、Signal/Noise -44/95 dBm、Transmit Rate 867、MCS 9，并列出多个 Other Local Wi-Fi Networks（2.4G ch1/3/6/11 与 5G ch149 等）。
- 2026-12-24（CoreWLAN API 可见状态复核）：新增 `.tmp/cw_info_en3.swift`/`.tmp/cw_info_en3` 查询 `CWWiFiClient.interface(withName:"en3")`：`powerOn=true`、`hwAddr=58:cd:c9:21:e2:4b`、`rssi=-43 noise=95 txrate=867.0`、`channel=149 band=2(5GHz) width=3(80MHz)`、`security=4(WPA2 Personal)`；`ssid/bssid=<nil>`（未授权进程被系统隐去，符合 TCC/airportd 过滤行为）。与 `system_profiler` 显示一致（802.11ac ch149 80MHz -43dBm 867Mbps WPA2）。
- 2026-12-24（P7 持续采样）：`p7-check-20` en2 30.95/32.03/33.35（中位 32.03，干净窗口）/ en3 29.29/24.23/21.99（中位 24.23）→ ratio 中位 0.757 / 均值 0.784，三次 en3 `rx_gap=0 rx_dup=0`；累计 38 次多-run 中位 0.903 / 均值 0.971（排除实验恢复行 36 次中位 0.901；再排除 MTPI 35 次中位 0.902），en2 干净窗口 24 次中位 0.849（0.726–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-21` en2 25.07/29.36/30.29（中位 29.36）/ en3 14.85/25.76/25.10（中位 25.10，均值 21.90；run1 14.85 为环境瞬时，三次 `rx_gap=0 rx_dup=0`）→ ratio 中位 0.855 / 均值 0.776；累计 39 次多-run 中位 0.902 / 均值 0.968（排除实验恢复行 37 次中位 0.899；再排除 MTPI 36 次中位 0.901），en2 干净窗口 25 次中位 0.855（0.726–1.032）。
- 2026-12-24（P7 持续采样）：`p7-check-22` en2 23.36/30.45/37.75（中位 30.45）/ en3 26.66/23.96/23.58（中位 23.96）→ ratio 中位 0.787 / 均值 0.810，三次 en3 `rx_gap=0 rx_dup=0`；累计 40 次多-run 中位 0.901 / 均值 0.964（排除实验恢复行 38 次中位 0.895；再排除 MTPI 37 次中位 0.899），en2 干净窗口 26 次中位 0.848（0.726–1.032）；docs/README 统计同步。
- 2026-12-24（P7 低值归因统计）：汇总 02:15:35 起全部 `bench-*.json` 的 146 条 en3 单次记录：低速样本（<22MB/s，25 条）中 14 条 `rx_dup=0/rx_gap=0`（56%），高速样本（≥25MB/s，77 条）中 39 条 `rx_dup=0`（51%）——**低速与驱动侧 TCP dup/gap 无明显相关**，低速样本 ping_pre 均 ~4–7ms 正常；支持“en3 单次波动主要来自上游/服务器/AP 调度与固件 3.4ms TX 等待，而非驱动丢包/重复”结论。
- 2026-12-24（P7 持续采样）：`p7-check-23` en2 21.33/31.06/40.08（中位 31.06）/ en3 26.54/24.14/21.39（中位 24.14）→ ratio 中位 0.777 / 均值 0.779，三次 en3 `rx_gap=0 rx_dup=0`；累计 41 次多-run 中位 0.899 / 均值 0.959（排除实验恢复行 39 次中位 0.891；再排除 MTPI 38 次中位 0.895），en2 干净窗口 27 次中位 0.840（0.726–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-24` en2 27.93/36.91/38.09（中位 36.91，干净窗口高峰）/ en3 25.31/24.94/20.12（中位 24.94）→ ratio 中位 0.676 / 均值 0.684，三次 en3 `rx_gap=0 rx_dup=0`；累计 42 次多-run 中位 0.895 / 均值 0.952（排除实验恢复行 40 次中位 0.887；再排除 MTPI 39 次中位 0.891），en2 干净窗口 28 次中位 0.826（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-25` en2 27.03/29.09/32.10（中位 29.09）/ en3 29.82/22.45/17.22（中位 22.45，均值 23.16）→ ratio 中位 0.772 / 均值 0.788，三次 en3 `rx_gap=0 rx_dup=0`；累计 43 次多-run 中位 0.891 / 均值 0.948（排除实验恢复行 41 次中位 0.882；再排除 MTPI 40 次中位 0.887），en2 干净窗口 29 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（1 小时稳定性里程碑，boot 05:36 最终 kext）：uptime 1:02，`MtkStaState=RUN`、`MtkNewState n=14`（含 05:48 off/on 重连后无异常）、`MtkTxBaState st0=2 act0=1`、`MtkBgScan runs=5 ok=5 skip=36`、`MtkScanDoneDefer defers=30 posts=49`、`MtkCountry cc=US hits=35936`；en3 ping 10/10 0 丢 avg 6.18ms；无新 panic（最新 01:46）/无驱动错误；期间完成 P7 采样（43 次中位 0.891，干净窗口 29 次中位 0.812）、P8 扫描/定位/重连回归、P5 power toggle 回归。
- 2026-12-24（P7 持续采样）：`p7-check-26` en2 22.76/31.04/35.23（中位 31.04）/ en3 26.14/24.66/20.10（中位 24.66）→ ratio 中位 0.795 / 均值 0.796，三次 en3 `rx_gap=0 rx_dup=0`；累计 44 次多-run 中位 0.887 / 均值 0.945（排除实验恢复行 42 次中位 0.879；再排除 MTPI 41 次中位 0.882），en2 干净窗口 30 次中位 0.810（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-27` en2 18.65/21.87/24.77（中位 21.87，上游偏慢）/ en3 28.61/25.73/25.27（中位 25.73）→ ratio 中位 1.176 / 均值 1.219（en3 反超）；三次 en3 `rx_gap=0 rx_dup=0`；累计 45 次多-run 中位 0.891 / 均值 0.950（排除实验恢复行 43 次中位 0.882；再排除 MTPI 42 次中位 0.887），en2 干净窗口 30 次中位 0.810（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-28` en2 25.08/28.11/34.21（中位 28.11）/ en3 25.99/24.16/16.70（中位 24.16，均值 22.28）→ ratio 中位 0.860 / 均值 0.765，三次 en3 `rx_gap=0 rx_dup=0`；累计 46 次多-run 中位 0.887 / 均值 0.948（排除实验恢复行 44 次中位 0.879；再排除 MTPI 43 次中位 0.882），en2 干净窗口 31 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-29` en2 20.90/31.96/32.77（中位 31.96）/ en3 27.31/25.95/22.91（中位 25.95，均值 25.39）→ ratio 中位 0.812 / 均值 0.890，三次 en3 `rx_gap=0 rx_dup=0`；累计 47 次多-run 中位 0.882 / 均值 0.945（排除实验恢复行 45 次中位 0.876；再排除 MTPI 44 次中位 0.879），en2 干净窗口 32 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-30` en2 20.55/23.32/35.33（中位 23.32，上游偏慢）/ en3 30.95/30.49/24.90（中位 **30.49**，均值 28.78，接近峰值）→ ratio 中位 1.307 / 均值 1.090（en3 反超）；三次 en3 `rx_gap=0 rx_dup=0`；累计 48 次多-run 中位 0.887 / 均值 0.952（排除实验恢复行 46 次中位 0.879；再排除 MTPI 45 次中位 0.882），en2 干净窗口 32 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-31` en2 24.65/27.27/32.70（中位 27.27）/ en3 27.62/23.11/20.85（中位 23.11，均值 23.86）→ ratio 中位 0.847 / 均值 0.846，三次 en3 `rx_gap=0 rx_dup=0`；累计 49 次多-run 中位 0.882 / 均值 0.950（排除实验恢复行 47 次中位 0.876；再排除 MTPI 46 次中位 0.879），en2 干净窗口 32 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-32` en2 24.83/27.52/27.74（中位 27.52）/ en3 25.92/23.05/15.37（中位 23.05，均值 21.45）→ ratio 中位 0.838 / 均值 0.803，三次 en3 `rx_gap=0 rx_dup=0`；累计 50 次多-run 中位 0.879 / 均值 0.948（排除实验恢复行 48 次中位 0.868；再排除 MTPI 47 次中位 0.876），en2 干净窗口 32 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-33` en2 25.38/28.36/29.70（中位 28.36）/ en3 26.87/23.49/18.69（中位 23.49）→ ratio 中位 0.828 / 均值 0.828，三次 en3 `rx_gap=0 rx_dup=0`；累计 51 次多-run 中位 0.876 / 均值 0.946（排除实验恢复行 49 次中位 0.860；再排除 MTPI 48 次中位 0.868），en2 干净窗口 33 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-34` en2 26.85/28.13/35.09（中位 28.13）/ en3 33.30/22.61/21.76（中位 22.61，均值 25.89；run1 **33.30MB/s = 266.4Mbps 新峰值**）→ ratio 中位 0.804 / 均值 0.862，三次 en3 `rx_gap=0 rx_dup=0`；累计 52 次多-run 中位 0.868 / 均值 0.943（排除实验恢复行 50 次中位 0.859；再排除 MTPI 49 次中位 0.860），en2 干净窗口 34 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-35` en2 19.91/22.73/29.23（中位 22.73，上游偏慢）/ en3 28.61/26.28/23.75（中位 26.28，均值 26.21）→ ratio 中位 1.156 / 均值 1.094（en3 反超）；三次 en3 `rx_gap=0 rx_dup=0`；累计 53 次多-run 中位 0.876 / 均值 0.947（排除实验恢复行 51 次中位 0.860；再排除 MTPI 50 次中位 0.868），en2 干净窗口 34 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-36` en2 29.17/30.86/32.59（中位 30.86）/ en3 25.76/25.00/23.74（中位 25.00）→ ratio 中位 0.810 / 均值 0.804，三次 en3 `rx_gap=0 rx_dup=0`；累计 54 次多-run 中位 0.868 / 均值 0.945（排除实验恢复行 52 次中位 0.859；再排除 MTPI 51 次中位 0.860），en2 干净窗口 35 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（P7 持续采样）：`p7-check-37` en2 28.22/28.41/29.95（中位 28.41）/ en3 28.50/26.88/25.30（中位 26.88，均值 26.89）→ ratio 中位 0.946 / 均值 0.932，三次 en3 `rx_gap=0 rx_dup=0`；累计 55 次多-run 中位 0.876 / 均值 0.945（排除实验恢复行 53 次中位 0.860；再排除 MTPI 52 次中位 0.868），en2 干净窗口 36 次中位 0.812（0.676–1.032）；docs/README 统计同步。
- 2026-12-24（**人工睡眠触发 wake panic 修复 + P7 技术路线文档**）：用户在 boot 05:36（uptime 2h10m）手动睡眠后 wake 触发 panic（`Kernel-2026-12-24-074705.panic`：invalid opcode @ IO80211Family `0x101d603c`，backtrace 经 `AirportMtk7922::fakeScanDone+0x168` 调 `fNetIf->postMessage(M_SCAN_DONE)`；wake 后 ~13 s 触发）。根因：睡眠前 AutoJoin/BEST CONNECTED 扫描正在进行时 `disableAdapter()` 未取消 `scanSource` 计时器、HAL `disable()` 未清 `fBgScanActive/fBgScanReq/fScanActive/fScanPending` 等扫描状态；醒来后 `setPowerStateOn()` 在 IOPM 回调内同步跑 `mwxScanTest`（~7 s）期间/之后挂起的 scanSource 回调按 `bgscanBusy` 延迟 60 tick（6 s）后强制 post `M_SCAN_DONE`，在 IO80211 接口电源过渡期调用 `postMessage` 触发内核 invalid opcode。修复：`disableAdapter()` 取消/禁用 `scanSource` 并清 `fScanDoneWait/fNextNodeToSend/fScanResultWrapping`；`MtkMwx::disable()` 取消固件 scan、清 bgscan/scan 状态与 `F_BGSCAN/F_ASCAN`、`fBgScanEndTick=0`、`fPendingNsValid=false`；`fakeScanDone()` 增加 `pmPowerState==On`、`fNetIf/fHalService` 非空、`scanMsgAllowed()`（`ic_state > INIT`）守卫；`setPowerStateOn()` 先 `acknowledgeSetPowerState()`，再经新增 `powerWakeThreadCall` 在 command gate 异步执行 `wakeReconnect()`（`MtkMwx::enable` 用 `fTxLock` 串行化 IFF_UP 检查，避免与 setPOWER/IO80211 enable 并发双扫描）。已 clean build（989 符号）部署并重启验证；**需用户再次手动睡眠/唤醒确认**。同时新增 `docs/P7-SPEED-OPTIMIZATION.md` 总结当前有效下载速率技术路线（并在 README/PERFORMANCE 链接）。
- 2026-12-24（人工睡眠验证 2 + suspend/resume 协议）：第 2 次人工睡眠（08:03:54 Sleep → 08:04:20 DarkWake → 08:04:39 FullWake）**无 panic/不重启**（上一轮 `fakeScanDone`/电源过渡守卫生效），但唤醒后 en3 未自动重连：`MtkStaState=SCAN`、`MtkWpa pair=0/port=0`、唤醒后 `MtkScanDiag runs=3 iters=140 ms=7000 ev=0`（scan 超时）、`MtkChanSet rv=60`/`MtkStaUpd rv=60`（MCU 命令 ETIMEDOUT）→ 判定为睡眠时未执行 MT7921 PCI suspend 协议，PCI D3 后固件不响应 MCU。按 Linux `mt7921_pci_suspend/resume` + OpenBSD `mwx_activate` 实现：`hwSuspend()`（`MCU_UNI_CMD_HIF_CTRL` hif_suspend=1 → `set_deep_sleep(1)` → 停 WFDMA DMA/中断/DMASHDL → `MT_CONN_ON_LPCTL SET_OWN` fw_pmctrl，属性 `MtkPmSuspend`）；`hwResume()`（`mcuDrvPmctrl` CLR_OWN → `mwxDmaResume()` 重建 6 环/重填 RX 环/重开 DMA+MCU 唤醒（属性 `MtkDmaResume`）→ `set_deep_sleep(0)` → `hif_suspend(0)`（属性 `MtkPmResume`）→ 属性 `MtkPmWake`）；已 clean build 994 符号部署重启（boot 08:09，开机验证 PASS、p7-check-38 ratio 0.889）。第 3 次睡眠验证待用户操作；08:12–08:22 等待 12.5 min 无睡眠事件。
- 2026-12-24（P7 持续采样汇总 + 第 3 次睡眠等待）：`p7-check-38..42` ratio 中位 0.889 / 0.891 / 0.782 / 0.860 / 0.925（en2 27.85/28.62/27.87/30.32/25.25 MB/s vs en3 24.77/25.50/21.79/26.08/23.37 MB/s；p7-check-41 en3 单次最高 29.67 MB/s，无回归）；按同口径（各样本 ratio 中位统计）复算：累计 **60 次多-run ratio 中位 0.879 / 均值 0.938**，排除实验恢复行 58 次中位 0.868，en2 干净窗口 38 次中位 **0.820（0.676–1.032）**；docs/README/PERFORMANCE/ACCEPTANCE 统计已同步。boot 09:21（996 符号 kext）后 HIDIdleTime 持续增长（≈71→103 min 无输入），用户不在机器旁，第 3 次人工睡眠尚未发生（`Total Sleep/Wakes :0`）；无新 panic、RUN/WPA2/ping 正常。
- 2026-12-24（P7 持续采样汇总 2 + 第 3 次睡眠等待）：`p7-check-43..45`：43 en2 中位 21.47（上游偏慢）vs en3 24.61 → ratio 1.146（en3 反超）；44 en2 27.34 vs en3 24.31 → 0.889（run3 `rx_gap=0 rx_dup=0`）；45 en2 27.52 vs en3 27.88（26.66–28.11）→ ratio 1.013 / 均值 1.076（en3 反超，三次 `rx_gap=0 rx_dup=0`）。累计（追加 38..45 共 **63 次**多-run）ratio **中位 0.889 / 均值 0.942**；排除实验恢复行 61 次中位 0.882；en2 干净窗口 38 次中位 0.820（0.676–1.032）；docs/README/PERFORMANCE/ACCEPTANCE 已同步并重新生成 dashboard。boot 09:21 后 150 min 仍无睡眠（HIDIdleTime≈9000 s，用户不在），无新 panic、RUN/WPA2 正常。
- 2026-12-24（P7 持续采样汇总 3 + 第 3 次睡眠等待）：`p7-check-46..48`：46 en2 19.19（上游偏慢）vs en3 23.31 → ratio 1.214；47 en2 24.12 vs en3 23.60 → 0.979；48 en2 20.09 vs en3 27.61（**单次最高 31.30 MB/s**）→ ratio **1.374 / 均值 1.261**；46/47/48 run3 均 `rx_gap=0 rx_dup=0`。累计（追加 38..48 共 **66 次**多-run）ratio **中位 0.890 / 均值 0.953**；排除实验恢复行 64 次中位 0.889；en2 干净窗口 38 次中位 0.820（0.676–1.032）；docs/README/PERFORMANCE/ACCEPTANCE 已同步并重新生成 dashboard。boot 09:21 后 196 min 仍无睡眠（HIDIdleTime≈11750 s，用户不在），无新 panic、RUN/WPA2 正常。
- 2026-12-24（系统睡眠/唤醒最终验证 + 两项遗留修复）：第 3 次人工睡眠（13:19:16 Sleep → 13:19:38 DarkWake → 13:19:50 FullWake，boot 09:21，996 符号）：**无 panic/不重启**，`MtkPmSuspend="hif=0 ds=0 dma=0 fw=0"`、`MtkPciCmd="pre=0006 post=0016"`、`MtkPmWake=ok`、`MtkDmaResume=cfg=5030b875 base=17fda000`；`MtkPmResume="drv=0 dma=0 ds=0 hif=60 reinit=0"` → `hif_suspend(0)` 超时后自动 `hwReinitFull`（`MtkPmReinit="ok scanReady=1"`），重连 `MtkAuthTest ok ssid=Home`、`MtkStaState=RUN`、`MtkWpa eapol 4/4 pair=1 port=1`、DHCP `10.67.1.81`、ping 0% 丢；但重连选中同 AP 的 2.4 GHz BSS `...:52 ch3 HT20`（`MtkBss chw=1 vhtw=0 cf1=2422`，网关 ping avg 13.8ms），且 `hif_suspend(0)` 超时导致重载慢。修复：① `mwxAuthTest` BSS 权重 5GHz UNII-3 +24 dB / 其他 5GHz +14 dB / 2.4GHz 0（原 +8）；② `hwResume` 增加 `pollIrqAck`、`mcuWaitResp` 轮询 ack、`deep_sleep(0)` 后 `hif_suspend(0)` 短超时+重试，成功恢复 `hwIntMask`、fallback 条件加 `rv_ds`。部署重启（boot 14:33:14，997 符号前身）后第 4 次人工睡眠（14:36:20 Sleep → 14:36:45 Wake，WakeTime 13.092s）：**无 panic/不重启**；`MtkPmSuspend=hif=0 ds=0 dma=0 fw=0`、`MtkPmResume="drv=0 dma=0 ds=0 hif=60 reinit=0"`（3 次 3s hif 尝试全超时，确认为 D3cold 固件丢失，正常 resume 路径不可用；重试未改善且多耗 ~6s）→ `MtkPmReinit="ok scanReady=1"` 兜底成功；**重连回到 5 GHz VHT80 `e8:9f:80:e8:73:54` ch149**（`MtkBss chw=3 vhtw=1 cf1=5775 vhtw=1 txmcs=9`、`MtkAuthTest ok ch=149 rssi=-44`、`MtkTxBaState act0=1`）、`MtkWpa pair=1 group=1 port=1`、`MtkCountry cc=US`、网关 ping avg 5.49ms、公网 0% 丢（27.1ms）。随后优化：新增 `mcuSendWaitStatusT` / `mcuSetHifSuspend(suspend, timeoutMs)`，`hwResume` 改为单次 400ms 探活（失败立即 `hwReinitFull`），clean build 997 符号。
- 2026-12-24（第 5 次人工睡眠：快速失败优化复测通过）：部署 997 符号并重启（boot 14:38:50）后第 5 次睡眠（14:40:02 Sleep → 14:40:23 DarkWake，21s；14:40:42 FullWake due to UserActivity）：**无 panic/不重启**；`MtkPmSuspend="hif=0 ds=0 dma=0 fw=0"`、`MtkPciCmd="pre=0006 post=0016"`、`MtkPmWake=ok`、`MtkDmaResume="cfg=5030b875 base=321d6000"`、`MtkPmResume="drv=0 dma=0 ds=0 hif=60 reinit=0"`（单次 400ms 探活失败即 fallback）、`MtkPmReinit="ok scanReady=1"`；**WakeTime 13.092s → 8.415s**，en3 `DidChangeState to 1` **13.061s → 7.965s**（减少 ~5.1s；剩余 ~8s = 0.4s 探活 + ~2s 固件重载 + 5.0s 全信道扫描/认证）。重连保持 5 GHz VHT80 `e8:9f:80:e8:73:54` ch149（`MtkBss chw=3 vhtw=1 cf1=5775`、`MtkAuthTest ok ch=149 rssi=-44`、`MtkWpa pair=1 group=1 port=1`、`MtkTxBaState act0=1`、`MtkCountry cc=US`）；网关 ping 3/3 0% 丢 avg 7.9ms（min 5.8ms），DHCP 保留；后续可选优化：唤醒后扫描用信道子集（~0.5–1s）替代全信道 5s。
- 2026-12-25（bgscan 标志泄漏修复 + 真机验证）：稳态 `MtkRoam dis=1` 根因 `IEEE80211_F_DISABLE_BG_AUTO_CONNECT` 粘滞；修复 `begin_bgscan`/`begin_cache_bgscan` 启动失败清标志、`join_bss` 离 RUN 同清 `F_BGSCAN|DISABLE`、`handleBgscanStart` 在 `fBgScanActive` 返回 `EOPNOTSUPP`、`pollRx` bgscan 失败/无法启动分支同清两标志；bundle `91212e79…`（999 符号）部署重启验证 `SUMMARY: PASS`、`dis=0` 全程保持、`MTRM` roam `roam=1`/`bgfails=1`、`MTBP …53b` 切 `.53`（`cf1=5210`）并清除 9s 回 `.54`、CoreWLAN 扫描冷却 `skip 12→18` 后仍 `dis=0`、power toggle 10s 回 `.54`、ping 0% loss、txdel 3–4；Sequoia/Tahoe（`AIRPORT_WCL`）1050 符号构建通过；详见 PERFORMANCE §5.12。
- 2026-12-25（P9a-2 同族固件 + P9a-5 MT7902 DMA 布局接入 + 真机回归）：用户明确授权第三方镜像+完整性校验后补入 MT7961/MT7961_1a/MT7902 共 6 固件（pop-os/endlessm 镜像与 Debian `firmware-mediatek_20261124-1_all.deb` 三方 SHA256 一致、结构校验通过；`fw/SHA256SUMS` 8 行、`FwBinary.cpp` 8 blobs；bundle `47ec0cba…` 真机 `SUMMARY: PASS`、`MtkFwSel=MT7922`、`MtkFwVer/Build=20261202143312` 无回归）；`MwxDmaLayout.h` 布局表 + host 单测 `mwx_dmalayout_test` 接入 `mwxDmaInit`/`mwxRxFill`/`mwxDmaResume`/`mcuPollRx`（MT7902 TX MCU 环 15、RX ring0 512 共享、无 WA 环、prefetch 表、清 WM2 IRQ 位；默认路径与旧硬编码等价）；bundle `feebe14b…`（999 符号，Sonoma clean/Sequoia 1050/Tahoe 1050）真机重启 `SUMMARY: PASS`、`MtkDma=ok`、`MtkDmaRings=6`、`MtkRxFill=ok`、`.54` VHT80 MCS9、`fixes=0`、`txdel=4`、WPA pair/group/port=1、CoreWLAN 扫描 `runs=2 ok=2`、`MTRM` `runs=3 ok=3 roam=1 bgfails=1 dis=0`、power toggle `MtkDmaResume cfg=5030b875 base=23f80000` 10s 恢复、`MTBP …53b` 切 `.53`（`cf1=5210`）清除 6s 回 `.54`、`monitor_r107`/`monitor_r114` en3 中位 25.63/26.07MB/s（ratio 0.909/0.786）、缓存 bgscan `runs=6 ok=6 dis=0`、ping 0% loss、无新 kernel panic；P9a-4/P9a-5 真机仍待 MT7921/MT7920/MT7902 网卡；详见 PERFORMANCE §5.13。

- 2026-12-25（**硬件 CCMP offload 打通并设为默认**）：修复 `STA_REC_WTBL` 嵌套 TLV 布局 BUG（外层 TLV 预分配 84B/52B 零洞、nested TLVs 被 append 到外层之外 → 固件从未编程 peer_addr/WTBL_RX/hdr_trans/HT/VHT；`MtkStaUpd len 248→176`、`MtkBssWtbl 100→60`）；硬件密钥生效后 `hwdec==prot_rx`、`wepfail=0`、`MtkTiming dec n=0`（软件 AES 旁路）；定位 `DCR0` DAMSDU_EN/RX_HDR_TRANS_EN 会导致 hwdec 下 A-MPDU SN 重复两份（`MtkSnTrace`：1.67MB/s），保持默认 `DCR0=0x34200` 零重复；默认 `fHwCrypto=true`（`MTHW0` 回退 SW CCMP）、组播 TX wcid=19；真机 boot `SUMMARY: PASS`、DHCP/IP/bound ping 0% loss、CoreWLAN 扫描、MTBP `.53b`→`.54`、`.52` 2.4GHz、power off/on 重连均通过；bench `hwccmp_default_r1..r3` en3 中位 43.99/48.07/47.77MB/s vs en2 47.02/46.50/46.45 → ratio **0.936/1.034/1.029**（与 Intel 持平/略优，软件 CCMP 为 38.4/0.808）；curl 单次最高 48.67MB/s（389Mbps）；文档 PERFORMANCE §5.14/TODO §3/README/ACCEPTANCE 已更新。
