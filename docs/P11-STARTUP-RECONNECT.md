# P11：修复 MT7922 启动/冷启动重连时间偏长（已完成 2026-12-27）

日期：2026-12-27
状态：**已完成（2026-12-27）**；根因定位、驱动修复、USB EFI 真机验证（Debug + Release）全部通过，自动化开发已停止（`touch .tmp/auto-loop/stop`）。

## 目标

修复 MT7922 冷启动/重启后 Wi‑Fi 重连时间偏长的问题（当前实测可长达 2 分钟以上，期间反复 AP `Disassoc reason=2`）。要求：
- 通过同机 Intel AX210（ForbiddenItlwm）与 MT7922（AirportMtk7922）对照，定位偏长根因；
- 用 USB EFI（TomU100）开展对照重启/冷启动测试；
- 自动修复并验证通过后停止自动化开发。

## 当前现场证据（2026-12-27）

- 硬件：Intel Wi‑Fi 6E AX210（`pci8086,2725`）与 MediaTek MT7922（`pci14c3,616`）均在主板。
- 当前 USB EFI 无 ForbiddenItlwm；macOS 15 下 Intel AX210 未加载驱动（旧 `AirportItlwm*` 条目仅覆盖 Darwin 23/24 之外，不匹配 24.2–24.99 或版本过旧）。
- 近期 boot 重连记录（boot→DHCP BOUND，AP `e8:9f:80:e8:73:54`）：
  - 08:58 `AD6366F1`（USB EFI Debug 变体）：9 轮 `Disassoc reason=2`，约 49s；
  - 09:01 `361A440B`（USB EFI Release 变体）：7 轮，约 39s；
  - 09:31 `907FB56B`（内置 EFI 冷启动，加载同一 Release kext UUID `6716AA10…`）：**33 轮**（09:31:37–09:33:48，约 3.1–3.4s/轮），最终 09:33:49 关联、09:33:52 DHCP BOUND，boot→IP 约 **146s**；无 panic，最终链路正常（ping 0%、curl 206）。
- 结论：目前仅凭 MT7922 无法判定 33 轮 stale 是 AP 侧外部窗口还是 MTK 驱动/关联行为触发；需 Intel 对照。

## ForbiddenItlwm 构建记录

- 源码：`https://github.com/retropineaple/ForbiddenItlwm`（commit `3caa21b`，克隆到 `.tmp/ref/ForbiddenItlwm`，经 LightWAN 直连成功）。
- 构建：`python3 tools/build.py --target sequoia --out build-sequoia -j 8`（MacKernelSDK commit `3f750085…` 放入 `.tmp/ref/ForbiddenItlwm/MacKernelSDK`）。
- 产物：`.tmp/ref/ForbiddenItlwm/build-sequoia/ForbiddenItlwm.kext`（可执行文件 17,174,656B，SHA256 `fd2c3e26…d8dea6c`，bundle id `com.retropineaple.ForbiddenItlwm`，IOPCIMatch 含 `0x27258086` AX210）。
- 说明：ForbiddenItlwm 自带 AWDL/AirDrop 与蓝牙配套（BTLEAdvFixup）；本次仅用于 Wi‑Fi 对照，不部署 BTLEAdvFixup、不修改现有蓝牙配置；ForbiddenItlwm 与 AirportMtk7922 的 IOClass（`AirportItlwm` vs `AirportMtk7922`）不冲突。

## USB EFI 对照部署计划

通过 `tools/deploy_usb.sh`（仅写 TomU100 外置 EFI）新增 `MTK_DEPLOY_FORBIDDEN=1` 选项：
- 复制 `ForbiddenItlwm.kext` 到 `EFI/OC/Kexts/`；
- `tools/oc_forbidden.py add` 在 `Kernel → Add` 添加 `ForbiddenItlwm.kext`（MinKernel `24.2.0` / MaxKernel `24.99.99`），自动禁用与之冲突的 Darwin 24 旧 `AirportItlwm*` 条目，写前备份 `config.plist.bak-forbidden`；
- 保留 `AirportMtk7922-Sequoia.kext`（同一台机同时有 MTK 与 Intel Wi‑Fi 接口）。

## 对照实验步骤（待 USB 接入）

1. 插入 TomU100，部署 USB EFI：`MTK_DEPLOY_AWDL=1 MTK_DEPLOY_VARIANT=debug MTK_DEPLOY_FORBIDDEN=1 sh tools/deploy_usb.sh`（先 Debug 变体保留 MTK 诊断属性；也可 Release 复测）。
2. 从 USB EFI 冷启动/重启；采集两个接口的时间线：
   - 接口识别：`networksetup -listallhardwareports` / `ioreg`（Intel en?、MTK en3）；
   - `airportd` `Successfully associated`、`Join SUCCEEDED`、DHCP BOUND 时间；
   - kernel `handleDeauthDisassoc reason=2` 次数/间隔（区分 Intel vs MTK）；
   - Intel/MTK 各自选择的 BSSID、信道、带宽、RSSI、关联耗时；
   - MTK Debug 属性 `MtkEvtLog`/`MtkDeauth`/`MtkWclDbg`/`MtkTiming`/`MtkNewState`。
3. 根据对照结论定位根因并修复 MT7922 启动重连路径；候选方向包括但不限于：关联/认证帧参数与 802.11 IE 对齐、BSS 选择/回退策略、上电/重连时序、WCL join/scan 状态机、AP `.54` stale 窗口绕行或快速切换其他 BSS/频段。
4. 修复后重新构建/部署 USB EFI，重复冷启动/重启多次验证；达标后停自动化（`touch .tmp/auto-loop/stop`）。

## 2026-12-27 10:05 更新：USB EFI 已部署 Debug MTK + ForbiddenItlwm

- 外置盘 TomU100（Lenovo TU100Pro 1TB）：EFI 分区 OpenCore 完整（数据卷为 Install macOS Sequoia 15.7.5/24G624 安装盘，已将卷名恢复为 `TomU100` 以便 helper 识别；安装盘内容未动）。
- 已将 `AirportMtk7922-Sequoia.kext`（Debug，`4d59c5fe…`）+ `ForbiddenItlwm.kext`（`fd2c3e26…`）部署至 USB EFI；`config.plist` 已备份 `.bak-forbidden`，`oc_forbidden.py add` 添加条目（Darwin 24.2–24.99）。
- 基线当前 boot `0DC1BF80-…`（MTK Release 单驱动）：11 轮 `handleDeauthDisassoc reason=2 addr=e8:9f:80:e8:73:54`（boot 后 14–49s），最终 link UP t+53.5s。已用 `tools/p11_collect.py` 采集基线到 `.tmp/p11/0DC1BF80-…/summary.txt`。
- 下一步：经 `tools/auto_reboot.sh` 重启，从 USB EFI 启动后同 boot 对比 Intel（ForbiddenItlwm）与 MTK（Debug）时间线。

## 2026-12-27 10:12 对照结果 1（Intel + MTK 同 boot）

Boot `3F9BEE19-…`（USB EFI：Debug MTK + ForbiddenItlwm）：

| 接口 | 驱动 | 自动加入 | 关联耗时 | DHCP | `handleDeauthDisassoc` |
| --- | --- | --- | --- | --- | --- |
| en2（Wi‑Fi 2，服务顺序前） | ForbiddenItlwm（Intel AX210） | t+8.0s | **3160ms（一次成功）** | t+12s 左右获得 IP | **0** |
| en3（Wi‑Fi 3） | AirportMtk7922 Debug | 未被 airportd 选中（joinReq=0） | — | 无 IP（INACTIVE） | 0 |

- 对比：MTK-only 基线 `0DC1BF80` 有 11 轮 `reason=2`（t+14..49s，boot→link 53s）；Intel 同 AP 一次成功、无 reason=2 → stale 循环高度指向 MTK 驱动侧。
- 下一步：移除 ForbiddenItlwm 条目部署 MTK-only Debug，采集 `MtkEvtLog`/`MtkDeauth`/`MtkWclDbg`/`MtkTiming` 定位 MTK 侧根因。

## 最终结论（2026-12-27）

### 根因
1. **冷启动早期 AP 拒绝窗口**：快速重启后 AP 对同一 BSS（airportd 请求的 `.29`，cc=CN VHT80）约有 ~40s 冷却；在冷却内 ASSOC 成功但 AP 不发 EAPOL-1，3.1s 后以 IEEE reason 15（4-way handshake timeout）拆链。Intel/ForbiddenItlwm 两次快速重启均在 reboot issue 后约 41s 完成关联（`Join SUCCEEDED` 3.15–3.16s，`handleDeauthDisassoc` 0 次），MTK 早期 auto-join（t+4–7s）连续撞窗口（6–8 轮）。
2. **MTK 驱动侧放大问题（核心修复点）**：
   - `startWCLJoin`/`SCAN_DONE` 的 `wclSelectBetterBss` 在冷启动首连把 airportd 请求的 `.29` 改选为 VHT160 优选节点 `.54`；`.54` 被 AP 以 `reason=2` 拒绝 8–11 轮，延长启动。
   - `handleNewState(IEEE80211_S_RUN)` 在 4-way 完成（`ni_port_valid`）之前就设置硬件 RFCR **DROP_OTHER_UC=1**，会把 AP 发往私有 MAC 的 EAPOL-1 丢在 MAC/固件 RX 过滤层，驱动 RX 解析层看不到（失败轮 `DEARUN data=0 bcn=30 eap=0`、`MtkWpa eapol_rx=0`），AP 3.1s 后 reason 15；port_valid 前保持该位 clearance 后首次尝试即可收到 EAPOL-1（fix5 将失败轮从 7 降到 2，且 AP 冷却结束后首次即成功）。
3. **其他对照事实**：Mac TB 对照（MTBP pin `.29`）证实 `.29` 在 AP 冷却结束后 1.7s 完成 4-way；pin `.54` 反复 reason=2，确认 `.54` startup 不可用；Intel 对照证实非 AP 对全平台通用 stale。

### 最终修复内容
- `WCL/AirportMtk7922SkywalkInterface.hpp` + `WCL/WCL.cpp`：
  - 新增 `wclStartupJoinSettled`（首次 link up 后置 true）与 `wclReselectDisabled`（早发 deauth 触发）；冷启动首连不重选，保留 airportd 请求 BSS `.29`；首次 early deauth（`reason==2 || reason==15` 且关联后 <6s）立即 `wclReselectDisabled=true`，后续保持请求 BSS 回退；后续重连仍可尝试 `.54` 优选（失败自动回退 `.29`）。
  - `MtkMwx.hpp` `noteDeauthForFastScan` 同时记录 reason15 的 `DEARUN`（data/prot/bcn/mgmt/notme/obss/eap）。
- `hal_mwx/MtkMwx.cpp`：
  - `RUN` 进入及 RFCR watchdog：仅当 `ic_state==RUN && ic_bss->ni_port_valid` 才重新打开 `DROP_OTHER_UC(bit18)`；port authorized 前保持 relaxed（由软件 prefilter 过滤其他客户端单播），port_valid 后恢复过滤保持 P7 吞吐优化。
- `itl80211/openbsd/net80211/ieee80211_output.c`：`ieee80211_get_assoc_req` 追加 Intel 同款 9 字节 Apple Device IE（OUI 00:17:f2/type 0x0a/TLV 0x00 len1 val 0x04），对齐 ForbiddenItlwm。
- `itl80211/openbsd/net80211/ieee80211_proto.c`：RUN link-up 条件补 `|| ic->ic_wcl_enterprise`（对齐 Intel；个人网络仍 gate 在 port_valid）。
- 失败实验已回退并记录：hold LinkStatus/FirstBeacon 直到 portAuthorized（导致 4-way 死锁/eapol_rx=0/airportd 10s timeout）；冷 boot 固定 8s `DRIVER_READY` 延迟（修复后仅减少 deauth 次数但总时延不降且伤及 AP 干净时快连，最终移除）。

### 真机验证（USB EFI，macOS 15.7.5 24G624）
| 配置/Boot | 驱动 | deauth（reason） | boot→PORT1 | boot→DHCP/IP | 备注 |
| --- | --- | --- | --- | --- | --- |
| 基线 `0DC1BF80`（修复前 Release） | MTK | 11（reason2） | ~53.5s | — | 历史基线 |
| 冷启动 `907FB56B`（修复前内置 EFI） | MTK | 33（reason2） | — | ~146s | 原问题 |
| `E7748310`（fix1 Debug） | MTK | 6（5×15 on `.29`, 1×2 on `.54`） | 36.1s | ~36s+ | 首连尊重 `.29` |
| `027E1C20`（fix4 Debug，Apple IE+reason15） | MTK | 7（全 15 on `.29`） | ~35s | — | DEARUN data=0 eap=0 |
| `D734CBA9`（fix5 Debug，RFCR port_valid gate） | MTK | **2**（全 15 on `.29`） | **20.1s** | **~23.0s**（t+23 DHCP） | 无 reselect，sel=0 |
| `9B18C8A6`（fix6 Debug，fix5+8s delay） | MTK | **0** | 20.6s | ~22.4s | 延迟删除（仅作对照） |
| **`99174938`（最终 Release，fix5 无延迟）** | **MTK Release** | **2**（全 15 on `.29`） | **~21s** | **~23.4s** | `verify_variant_boot --variant release --curl` **RESULT: PASS**；16 白名单属性；ping 0% loss；curl http=206；awdl0 UP；无 panic |
| `57A95D4F` / `81A69D2C`（Intel 对照快速重启） | Intel ForbiddenItlwm | **0** | assoc t+15–16 | DHCP t+17–18（~18.8s） | `Join SUCCEEDED` 3.16s/3.15s，`handleDeauthDisassoc total=0` |

- 最终 Release boot 详情：boot `99174938-35CD-4079-BA29-B57B11D67DE7`（boot 11:14:20）；`handleDeauthDisassoc` total=2（t+13s、t+20s ieee=15 on `.29`）；airportd 首次 assoc t+10s、重连 t+17s、最终 t+21.1s `Join SUCCEEDED`，DHCP `airport_changed=1` t+23s（boot→DHCP ~23.4s）；en3 `02:54:0b:fd:77:e1`、IP `10.67.1.171`；`MtkBuild=release`、`MtkStaState=RUN`、`MtkWpa pair=1 group=1 port=1 rx_err=0`；无新 panic；`awdl0`/`MtkAWDLInterface` 正常。对比修复前 8–33 轮/39–146s，启动重连时间稳定缩短至 ~20–23s（最坏），AP 无冷却时可达 ~10s 级。
- 回归：`sh tools/build.sh clean sonoma release` + `sequoia/sequoia-awdl/tahoe release` 与 4 个 Debug 变体全部通过 `check_kext`/`check_variant`；`sh tools/run_host_tests.sh` → `HOST_TESTS_OK`；`sh tools/package_variants.sh` 刷新 `dist/` 8 个 zip + `MANIFEST.txt`/`SHA256SUMS.txt`。
- 产物哈希（Release）：sonoma `61b65fd14ca91aa8a8e2019c38e732dae2b96b94a7627b76d94f78640edf64fa`；sequoia `bfe82f8add61d7392610b67ab20814e7535f985359cde2b5a06d4be9d3d93420`；sequoia-awdl `6b6d3aaa3de5992a080c5bd0599db6d115b1b2c686475d2999b4908c75718b78`；tahoe `0228ee86d3a51d1abd41c134b414f50ccbb6161206d73b46da1db6b731d1c178`。USB EFI（TomU100）当前 = 最终 Release（sonoma-Release + sequoia-awdl-Release，config 无 ForbiddenItlwm 条目）。
- power toggle 回归（Debug fix6 上，`power_toggle_test.py --cycles 1` rc=0）：连接时先尝试 `.54` 优选（1 轮失败），随后 AP 离开后冷却期间 `.29` 4 轮 reason15，最终恢复 `.29`、IP/ping/WPA 正常、无 panic；属 AP 离开后 ~40s 外部冷却/预期现象，不影响冷启动修复结论。
- 后续：自动化开发已停止（`.tmp/auto-loop/stop`），无阻塞；未执行 git commit/push（按自动闭环规则）。

## 2026-12-27 P11b 补丁：修复重启后“已连接但无互联网”（169.254）与 P11 竞态

### 现象与现场
- 用户手动重启后（boot `7BA17E55-B213-4BE6-9680-5DC01B1B20A2`，旧 P11 Release），Wi‑Fi 菜单显示已连接 Home，但系统提示“无互联网连接”：`ipconfig getsummary en3` 为 DHCP `INIT / LastFailureStatus: no server`，仅 169.254.61.117 link-local；`MtkStaState=SCAN`、`MtkWpa pair=0 group=0 port=0`、`netstat -I en3` 收包 0。
- 日志：t+8.0s 首次 `Join SUCCEEDED` → t+11.0s AP deauth reason=15（`.29`）→ t+12.0s 第二次 `Join SUCCEEDED`，kernel 18:58:06.576 `setLinkStateInternal UP`；此后**无任何 `handleDeauth` / `setLinkStateInternal DOWN`**，airportd 认为已连接，不再 auto-join。
- 对照同一日更早的 boot `18:56:33`（同 Release）：第二次 join 后成功 DHCP（18:56:45.5）、显示/登录正常，说明是时序竞态而非 AP/配置。
- 附带的“不亮屏”：18:57:02.3 上上次关机最后日志（`shutdownHDAController`）→ 当前内核 18:57:54 才启动（约 52s 空窗），当前 boot 显示正常（AGDP 18:58:03.25、登录窗口 18:58:03.7）；无 panic/WindowServer 崩溃/GPU 新报错，属本机既有偶发 shutdown stall 类问题，与 WiFi 竞态独立。

### 根因
1. **WCL 提前 link-up 与 net80211 `if_link_state` 不同步**：WCL/IO80211 在首 beacon 时即可经 `setWCL_LINK_STATE_UPDATE`/`IO80211InfraInterface::setLinkState` → `setLinkStatus(active)` → handleWCLLink(true) 上报 link UP（`ni_port_valid` 此时仍为 0），而 proto newstate RUN 的链接条件因 `RSNON && port_valid=0` 未调用 `ieee80211_set_link_state(UP)`，`ifp->if_link_state` 仍为 DOWN。
2. **SCAN 快速跳过分支绕过 link-down 通知**：二次关联成功后的 10s `recentDeauth` 窗口内，若有 leave/abort（如排队 auto-join 的取消）调用 `leaveWCLNetwork()`/`abortWCLJoin()`，`handleNewState(S_SCAN)` 的 `post-deauth skip` 分支直接 `ic_state=SCAN` 而绕过 proto newstate（不调用 `ieee80211_set_link_state(DOWN)`）；同时 `teardownPeer()` 清 key/port。于是驱动已回 SCAN/无 key，IO80211/airportd 仍 Link UP → DHCP 无服务/169.254/“无互联网”。
3. `abortWCLJoin()` 原来无条件 `leaveWCLNetwork()`，对已完成 join 的活跃链路也会误拆。

### 修复内容（P11b / P11b2）
- `kext/AirportMtk7922/hal_mwx/MtkMwx.hpp/.cpp`：
  - 新增 `fLinkDownPending`（init/disable 清零）与 `processPendingLinkDown()`（MT7922/MT7925 pollRx 顶部、命令门之外调用）：`handleNewState(S_SCAN)` 的 skip 分支与普通 SCAN 分支在离开活动链路时置位，pollRx 补发 `ieee80211_set_link_state(ic, LINK_STATE_DOWN)` → `setLinkStatus(valid)` → `setLinkStateGated(DOWN)` → `handleWCLLink(false)` → 向 airportd 发 LinkStatus down 并触发重新 auto-join。
- `kext/AirportMtk7922/WCL/WCL.cpp`：
  - `handleWCLLink(bool up)` 同步 net80211 link state：`up && ic_state==RUN → ieee80211_set_link_state(UP)`；`!up → ieee80211_set_link_state(DOWN)`（内层 `setLinkStatus` 因 currentStatus 相同早退，无递归），保证 WCL 提前 link-up 时 `ifp->if_link_state` 也为 UP，后续 leave/SCAN 的 link-down 通知不丢失。
  - `abortWCLJoin()` 仅在 `joinPending || joinDeferred || state AUTH/ASSOC` 时 `leaveWCLNetwork()`；已完成/活跃连接只记 `abort-noop` 并发 `JoinAbortComplete`。
- 未改动 `tests/` 语义；`sh tools/run_host_tests.sh` → `HOST_TESTS_OK`。

### 真机验证（USB EFI，macOS 15.7.5 24G624）
| 配置/Boot | 驱动 | deauth（reason） | boot→PORT1/DHCP | 备注 |
| --- | --- | --- | --- | --- |
| 旧 P11 Release `7BA17E55`（故障现场） | Release | 1（15 on `.29`） | 无 DHCP（169.254） | 二次关联后无 link-down，驱动 SCAN/OS UP |
| P11b Debug 首版 `90B0304B` | Debug | 2（全 15 on `.29`） | DHCP 19:19:04.6（boot→IP ~20.0s） | ping 0%/3.3ms、curl 200、awdl0 UP；power toggle rc=0（25.5s 恢复） |
| P11b2 Debug `4F512261`（link-state sync） | Debug | 2（全 15 on `.29`） | DHCP 19:28:02.1（boot→IP ~21.1s） | `MtkEvtLog` 确认 deauth 时 `NS 4>2` 后立即 `WCLlink up=0`；桌面后 ~3s 连上；power toggle rc=0（18.4s 恢复） |
| **P11b2 Release `93D82EF5`（最终）** | **Release** | 3（全 15 on `.29`） | DHCP 19:32:06.45（boot→IP ~22.7s） | `verify_variant_boot.py --variant release --curl --wait 180` → **RESULT: PASS**（16 白名单属性、`pair=1 group=1 port=1 rx_err=0`、ping 0%、curl 206、awdl0 UP、无 panic） |

- 用户体感：重启后进入桌面约 3 秒连接；AP 冷却/重启时序导致 2–3 轮 reason15（~20–23s boot→IP），不影响桌面后快速重连。
- 构建/打包：4 个 Release + 4 个 Debug 变体重建并通过 `check_kext`/`check_variant`；`sh tools/package_variants.sh` 刷新 `dist/` 8 个 zip、`MANIFEST.txt`、`SHA256SUMS.txt`。
- P11b2 产物哈希：
  - Release：sonoma `598d9a77e9be74a1050b190742b29df90cd0e476e02b81ed945afb07d1ee4ea2`；sequoia `0b2a4adc6e0f8e07562d3bacb811646f483961986b0960fb33f843502eaa3796`；sequoia-awdl `2011186013ce7bbdb31a40639c865cb5b95239f2deda1350e3f64f1484d92e6c`；tahoe `1c9cb0379adf610c70b8079e59ba20e3cd23ea053ceb70295a718d7e1161e75f`
  - Debug：sonoma `305b3561af158ab5669a20bc9724589027c8c2d0ad5614fd79586b442e3ff250`；sequoia `bd840eba1ed4942eb5f51b3c530db4dbc798607dfca7f7af756a2cd5a55ff56c`；sequoia-awdl `77ae7ae818d3f1293c214bb90157944806dae606dfc6d9703eefd0255a9f825a`；tahoe `bafa16138b984baf5c2b230a859e4eda8a3024d079513f421161223c8a0f96bf`
- 自动化状态：`.tmp/auto-loop/stop` 保持存在；未修改内置盘 EFI/系统配置/LaunchAgent；未 git commit/push。
