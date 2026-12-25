# P6 进阶功能评估（WPA3-SAE / 160 MHz / 6 GHz / AWDL）

> 2026-12-23 评估，基于当前优化基线（P0–P5 完成、VHT80 2SS MCS9 稳定）。目的：在不动稳定基线的前提下，明确各项的现状、改动面、可验证性与优先级。

## 结论速览

| 项 | net80211 现状 | HAL/桥接层现状 | 工作量 | 当前环境可验证 | 建议 |
|---|---|---|---|---|---|
| 160 MHz (VHT) | 已有协商代码（`ieee80211_vht_negotiate` `CHANWIDTH_160MHZ`、`WIDTH_160`、`ieee80211_node_supports_vht_sgi160`、ra 速表） | **已实现 P6a（2026-12-23）**：`ic_vhtcaps` 增加 `SUPP_CHAN_WIDTH_160MHZ|SHORT_GI_160`；36–64/100–128 通道加 `VHT160` flags（`MtkChanCap vht160=16`）；`mcuSetChannel`/RLM 支持 `WIDTH_160`（`CMD_CBW_160MHZ=3`、center 取 `ic_center_freq1`、`ht_op_info=4`、`sco`）；桥接 `ieeeChanFlag2apple` 已映射 `APPLE80211_C_FLAG_160MHZ` | 已完成代码；回归通过 | 仅 80MHz AP 回归（VHT80 MCS9 7.52MB/s、`chw=3 vhtw=1`、无 panic）；**160MHz 真机验收待 160MHz AP** | P6a 代码就绪；有 160MHz AP 时直接验收 |
| WPA3-SAE | **无**：net80211 无 SAE/dragonfly 状态机、无 `AKM_SAE`（0x8/0x9）解析；现有 AKM 仅 PSK/8021X/SHA256 | 4-way/软 CCMP 走 net80211；SAE 需在 assoc 前完成 Commit/Confirm + PMK 派生 | 大（ECC/dragonfly 密码学 + MLME + RSN IE 解析 + Apple80211 联动） | 否（当前 AP WPA2-PSK；需 WPA3 AP） | 暂缓；如需建议单独阶段并复用 corecrypto/自实现 P-256 |
| 6 GHz | 仅有 HE 元素解析/部分常量（`ELEMID_EXT_HE_*`、`he_negotiate`），无 6GHz 通道/regulatory/HE 驱动能力 | HAL 未实现 HE（`ic_hecaps=0`、无 `PHY_MODE_AX_6G`/HE caps TLV/WTBL HE/HE RLM），无 6GHz 通道表；IO80211 侧 6GHz 支持未验证 | 很大 | 否（无 6E AP；MT7922 6E 固件/regdomain 未确认） | 暂缓 |
| AWDL / AirDrop | 桥接层有 `AirportAWDL.cpp` / AWDL ioctl | HAL 无 AWDL 信道调度/monitor/专用组播与 action 处理；需与主链路共存调度 | 很大 | 否 | 暂缓 |

## P6a（160 MHz）实现状态与改动清单

> 状态（2026-12-23）：以下 1–3 已在工作区/USB EFI 实现并构建（`MtkChanCap` 验证 `vht160=16`），当前 80MHz AP 回归验证通过（VHT80 协商/吞吐/BA 无回归、无 panic）；第 4 项桥接映射已存在（已核对 `ieeeChanFlag2apple`）；待 160MHz AP 做真实 160MHz 协商验收。

1. `MtkMwx.cpp attach`：`ic_vhtcaps |= IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_160MHZ | IEEE80211_VHTCAP_SHORT_GI_160`（与 Linux `mt7921_init.c` 对 mt7922 一致；需确认 `setup_vhtcaps` 与 AP `vhtcap` 取 MIN 后 80MHz AP 不受影响）。
2. `mtk_stub_init_channels()`：按 5GHz 160MHz 块（如 36–64 中心 50；100–128 中心 114）加 `IEEE80211_CHAN_VHT160`（并确认 net80211 `ieee80211_vht_negotiate` 按 AP VHT Operation `CHANWIDTH_160MHZ` + `ccf1` 计算 `ic_center_freq1`）。
3. `mcuSetChannel()` / `mcuUpdateBss() RLM`：新增 `ni_chw == IEEE80211_CHAN_WIDTH_160` 分支：`bw = CMD_CBW_160MHZ (3)`，`center_chan = mhz2ieee(ic_center_freq1)`，RLM `ht_op_info=4`、`sco` 按 control/center 比较（Linux `mt76_connac_mcu_uni_set_chctx` 同为 >20MHz 统一处理）。
4. 桥接层 `getCHANNELS_INFO`/`getMCS_VHT`：`getMCS_VHT` 已把 `WIDTH_160/80P80` 报 160；`support_80Mhz` 字段是否需扩展需查 Apple80211 结构（当前结构无 160 字段，可能需要 `APPLE80211_IOC_CHANNELS_INFO` 其他标志）。
5. 验证：需要 160MHz 能力的 AP；测试 `MtkBss chw=... vhtw=2`, `MtkChanSet bw=3`, `rxrate fm` 160MHz 编码（P-RXV frame mode=3）。在当前 80MHz AP 上只能回归验证“不破坏 80MHz 协商”。

## P6b（WPA3-SAE）风险点

- 需解析 AP RSN IE 的 AKM 0x8（SAE）与 PMKID、实现 SAE Commit/Confirm（802.11-2020 9.4.2.13 / dragonfly），以及 `ieee80211_recv_auth` 对 algorithm=3(SAE) 的分发；派生 PMK 后仍需 4-way（可复用现有 CCMP/PAE 路径）。
- 当前桥接层走 Apple 的 airportd 自动关联，需确认 Apple80211 在 WPA3 下的 setASSOCIATE/RSN IE 覆盖路径（`ic_rsn_ie_override`/`USE_APPLE_SUPPLICANT`）是否可让 net80211 主导 SAE，否则需与 Apple 栈协商。
- 建议先以纯软件实验（用户态 SAE 状态机 + 现有 mgmt 注入/发送）验证，再考虑入 kext。

## 6 GHz / AWDL 备注

- 6 GHz 依赖 HE (802.11ax) 完整链路（HE Cap/Op、PHY_MODE_AX_6G、WTBL HE/HE RLM、6GHz 通道表/regdomain），且需 macOS IO80211 对第三方驱动的 6E 支持验证；投入极大，当前不启动。
- AWDL 依赖 IO80211 的 AWDL 调度接口与专用信道/共存，桥接层虽有文件但 HAL 侧无对应实现，当前不启动。

## 推荐

- 维持当前 **VHT80 2SS MCS9 + TX A-MPDU BA + 时序/PCR1 修复**为已验证交付基线（2026-12-24 更新：tx_delay 107→3–4、ping en3 2.6–2.8ms；单流基准 23–34 MB/s，随 AP/上游波动）。
- 若后续有 160MHz AP，P6a 改动小、风险可控，可优先实施；WPA3-SAE / 6GHz / AWDL 建议作为独立项目阶段另行规划。

## 2026-12-25 静态评估复核（HE/6GHz / AWDL / WPA3 / 802.11w）

- **HE / 6GHz（Task 2）**：net80211 已有 HE 元素常量/解析（`ELEMID_EXT_HE_*`、`ieee80211_input.c` HE IE 处理）与 `ieee80211_he_negotiate()`（`IEEE80211_NODE_HE`，`ieee80211_proto.c:824`），`ieee80211_ra.c` 也有 HE 判断；但 HAL 在 `MtkMwx.cpp:2480` 显式 `ic->ic_hecaps = 0`，未发 HE Cap/Op TLV、未下发 HE WTBL/HE RLM/HE rate/TXWI，也无 6GHz 通道表/regdomain/HE 6GHz Operation；当前 AP 仅 802.11ac，`Supported PHY Modes` 仅到 ac。结论：HE/6GHz 未实现，需 HAL+桥接+HE AP 真机，暂缓。
- **AWDL / AirDrop（Task 4）**：`AirportVirtualIOCTL.cpp` 有 AWDL ioctl 表，`AirportMtk7922V2.hpp` 有 `awdlBSSID/awdlSyncState/awdlElectionId/awdlPresenceMode/awdlMasterChannel/awdlSecondaryMasterChannel` 字段，`V2.cpp` 仅 `awdlSyncEnable = true`；`AirportAWDL.cpp` 仅实现 `getIE/setIE/setP2P_SCAN/setP2P_LISTEN/setP2P_GO_CONF` 桩；构建产物无 AWDL 类符号，`ifconfig -a` 无 `awdl0`/`llw0`（Intel en2 也无）。缺少 AWDL 虚拟接口注册、同步/选举/availability window 调度、action 帧注入与主链路共存时间分片；启用工作量大，暂缓。
- **WPA3-SAE / 802.11w PMF / 802.1X（Task 4）**：net80211 无 SAE/dragonfly/AKM_SAE(0x8/0x9)；桥接 `associateSSID()` 将 WPA3-SAE/WPA3-FT-SAE 伪装为 WPA2-PSK 以兼容 WPA2/WPA3 混合 AP，纯 WPA3 不能连接；当前 AP 为 WPA2-PSK，无 WPA3/PMF 测试条件。802.11w 方面 net80211 构建产物含 `ieee80211_bip_set_key/delete_key/encap/decap` 符号，并有 `IEEE80211_RSNCAP_MFPC/MFPR` 检查与 `AKM_SHA256_PSK/8021X`；但 `AirportMtk7922::getCARD_CAPABILITIES`（`AirportMtk7922V2.cpp:1131`）的 MFP capable 位（`capabilities[6]` bit0）仍被注释关闭，故 PMF 未广告/未实测。802.1X 企业认证需 Apple80211 supplicant 联动，未验证。结论：维持 WPA2-PSK 软件 CCMP 基线，换 WPA3/PMF 路由器后再补 SAE 与 MFP 能力位。
