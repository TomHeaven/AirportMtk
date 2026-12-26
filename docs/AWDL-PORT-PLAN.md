# AirDrop / AWDL 移植方案（参考 Arxusion/AirportMtkWlan）

状态：调研完成（2026-12-25），尚未开始编码。参考源码已拉取到 `.tmp/ref/amw_tree/`（GPL-3.0-or-later，仅作参考，不删除）。

## 1. 目标

在 AirportMtk7922（macOS 15 Sequoia，USB EFI）上，在保持基础设施 Wi-Fi（en3 连接/下载）稳定的前提下，
提供原生 `awdl0`（`IO80211AWDLProtocol`）虚拟接口，使 Finder AirDrop / AirPlay 能够发现对端并传输。

## 2. 参考实现架构（AirportMtkWlan v2.4.7）

参考项目 native AWDL 分为「host 协议层」与「HAL 引擎层」两部分：

### 2.1 Host / IO80211 层（AirportMtkWlan/ 下）
- `MtkAwdlInterface.cpp`（约 190 KB）— `MtkAWDLInterface : IO80211AWDLProtocol`，
  实现 Apple 的 AWDL ioctl（election/sync params/channel sequence/peer traffic/...）、
  AirDrop 服务发现、TX/RX 数据泵、IPv6/NDP、告警/诊断属性、`MtkSequoiaAwdlRegistration.hpp` 的 Sequoia 注册路径。
- `MtkAwdlInterface.hpp`、`MtkAwdlConfiguration.hpp`、`MtkAwdlNeighbors.*`、`MtkSequoiaAwdlRegistration.hpp`。
- `MtkLLWInterface.*`（可选 llw0 Continuity Camera，暂不做）。
- `AirportItlwmV2.cpp` 中约 161 处 `MTK_NATIVE_AWDL` 钩子：
  * 启动/`CARD_CAPABILITIES` 通告 AWDL 能力 + 探针/`-mtkawdl=1` 门控（`MtkAwdlStage` 属性）；
  * 覆写 `createVirtualInterface(ether_addr*, UInt role)`，role=AWDL 时 `new MtkAWDLInterface` 并调用 `initializeNetwork`；
  * RX/Radio 回调：`observeAction(...)`、`observeData(...)`、`flushRxBatch()`、`radioChanged(...)`；
  * 停用/释放路径清理 `fAwdlIf`。
- `AirportItlwmSkywalkInterface.cpp`：`setVIRTUAL_IF_CREATE` 走到原生 AWDL 工厂，而不是旧 P2P stub。
- `WCL/WCL.cpp`：`finishWCLJoin` 成功时调用 `enableVirtualInterface(getAwdlInterface())`。
- 所需 headers（参考仓库 include/，均可复制到本仓库 include 下）：
  `include/Airport/AWDLCompat.h`、`include/Airport/macOS15/IO80211AWDLProtocol.h`（24H241 布局注释很多）、
  `include/HAL/Awdl/*.hpp`（`AWDLChannels/FrameBuilder/FrameParser/VisitPlan/PeerSchedule/SessionState/SyncPrefix/LocalSchedule/DataFrame/DataPayload` 等纯逻辑）、
  `include/HAL/MtkAwdl*.hpp`（Announcement/Ba/Data/PeerCache/PeerIdentity/ServiceRecord/UnicastMI/Diagnostics 等）。

### 2.2 HAL 层（参考 SimpleMtkWlan/hal_mwx/MtkMwx.cpp 中 `MTK_AWDL_HAL`）
- 参考 MtkMwx.cpp 中约 4221 行（73 个 `#if defined(MTK_AWDL_HAL)` 块）实现：
  * AWDL vif 的 `HW_BSSID_1` / `DEV_INFO` 添加/移除与 AWDL MAC 切换（`mcu_awdl_dev_update`）；
  * offchannel 调度与信道切换（`MwxOffchannel`，visit plan、home/away dwell，`amtk_awdl_offchan_*`）；
  * WCID 14 对端 WTBL/STA_REC（`MtkMwxAwdlPeer.hpp` 35KB + `MtkMwxAwdlHe.hpp`）、TX/RX BA、HE80/VHT80 降级；
  * 接收路径 AWDL 帧识别/分发/重排（RX reorder、A-MSDU、数据/action/sync 帧）与 802.11 头转换；
  * TX 引擎：sync/announcement/service/action/data 注入、硬编码速率/带宽、TX completion 队列、pacing；
  * `readAwdlAnnouncementCompletions` / `transmitAwdlAnnouncement` / `serviceAwdlSlots` / `setAwdlMacAddress` / `flushAwdlData` 等 controller 侧 API（被 MtkAwdlInterface 调用）。
- 参考构建标志：`-DAIRPORT -DAIRPORT_WCL -DIO80211FAMILY_V2 -D__IO80211_TARGET=__MAC_15_2 -DMTK_NATIVE_AWDL`（AWDL=1 时；Wi-Fi-only 为 `-DMTK_WIFI_ONLY`）。

### 2.3 关键风险
1. **体积/耦合**：总计约 190KB 接口 + 4221 行 HAL + ~150KB 纯逻辑头 + 多个新头文件；参考 HAL 与我们的 C++ `MtkMwx`（自有 ring/WCL 胶水）不同源，需要逐函数适配而不是直接替换。
2. **Sequoia ABI 版本**：参考文档 `awdl-sequoia-24H241.md` 的 `IO80211AWDLProtocol` vtable 是按 15.8.3 (24H241) 反推并做 guard 的；
   本机为 **macOS 15.7.5 (24G624)**，框架 `IO80211Family` 版本 1485.13（2026-02-27），vtable 槽位可能不同。
   需要先用 BootKC/IO80211Family 符号核对 `IO80211AWDLProtocol` vtable/大小/纯虚槽位，再决定是否可直接使用参考 macOS15 头文件。
   参考实现用 `-mtkawdl=1` 显式 opt-in + guard（`mtkAwdlTahoeAbiMatches()`）避免发布不可用接口。
3. **AirDrop 实际依赖**：除驱动外还需要 `sharingd`、`awdl_d2d`、`WiFiPeerToPeer` 与 IO80211 的 `IO80211AWDLProtocol` 注册链路；不能只发布名为 awdl0 的 BSD 接口。

## 3. 分阶段实施计划（本仓库）

### Stage 0（离线验证，无重启）
- [x] **真机 vtable ABI 实测（2026-12-25，boot AF2934E9）**：`MtkAwdlAbiDiag = "os=24G624 match=1 chk=111111111 found[d1=0 wake=299 cca=380 dump=420 stats=453 r15=499 pure=415 p2=500 z=563]"` —— 本机 macOS 15.7.5 (24G624) 的 `IO80211AWDLProtocol` vtable 槽位与参考 24H241 完全一致（guard 的 9 项检查全为 1），`-mtkawdl=1` 缺席是此前 `MtkAwdlDisableReason=abi-mismatch` 的唯一原因。无需为本机重映射槽位。
- [x] **本机 BootKC 离线符号核对（2026-12-25）**：`/System/Library/KernelCollections/BootKernelExtensions.kc`
      为 FILESET，内嵌 `com.apple.iokit.IO80211Family` fileset entry（fileoff 33619968，vmaddr 0xffffff8002110000，__TEXT 0x2ac000）。
      解析该子镜像 `LC_SYMTAB`（symoff/stroff 为父文件绝对偏移）确认符号存在：
      `__ZTV19IO80211AWDLProtocol @ 0xffffff80023c3b60`、`IO80211AWDLProtocol::D1/D0/D2`、`IO80211AWDLProtocol::metaClass/gMetaClass/superClass`、
      `IO80211AWDLPeerManager::findAWDLPeer(unsigned char*)`、`IO80211SkywalkInterface::getPeerManager()`、
      `IO80211Peer::getMacAddress()`、`IO80211AWDLPeer::getHostname()`、
      `IO80211PeerManager::setLastUnicastTxLinkActivity(unsigned long long)/Rx...`、
      `IO80211SkywalkInterface::setInterfaceCCA(apple80211_channel,int)`、`statsDump()`、
      `updateInterfaceDataStats(apple80211_data_path_interface_stats*)`、
      `IO80211VirtualInterface::_RESERVEDIO80211VirtualInterface15()`。
      `IOSkywalkNetworkInterface::getSupportedWakeFlags(unsigned int*)` 与 `___cxa_pure_virtual` 在该镜像中是未定义导入（n_type=1, n_value=0），运行时由内核解析（继续由参考运行时 guard 比较实时 vtable 值）。
      加载版本：`kmutil showloaded` 显示 IO80211Family 1200.13.1（UUID 9B80C406…）。系统为 macOS 15.7.5 (24G624)，
      参考文档验证版为 15.8.3 (24H241)；参考 `mtkAwdlTahoeAbiMatches()` 运行时逐槽比较（slots[0]=D1, [299]=wakeFlags, [380]=CCA, [420]=statsDump,
      [453]=updateStats, [499]=RESERVED15, [500]/[562]=pure, [563]=0），不匹配时自动置 `MtkAwdlDisableReason=abi-mismatch` 且不发布 awdl0，
      因此可安全在真机加载后读取 guard 结果决定是否需要 24G624 专用槽位。
      注意：本机 `BootKernelExtensions.kc` 的 vtable 数据经启动链 chained fixups，静态文件内不能直接读出最终指针，需运行时 guard 或进一步解析 fixups。
- [x] **纯逻辑/协议头整理（2026-12-25）**：已复制参考 `include/HAL/Awdl/*.hpp`（10 个）与 `include/HAL/MtkAwdl*.hpp`（9 个）到 `kext/AirportMtk7922/awdl/include/HAL/`（保留源码注释与出处）；新增 `tools/check_awdl_headers.sh` 用 clang++ 独立语法检查，19/19 通过（给 `MtkAwdlData.hpp` 补了缺失的 `<string.h>`）。尚未并入主构建（不影响 Wi-Fi）。
- [x] **Apple/宿主侧头整理（2026-12-25）**：已复制参考 `include/Airport/*.h` + `include/Airport/macOS15/*.h` 到 `kext/AirportMtk7922/awdl/include/Airport/`（隔离目录，不加入主构建 include 搜索路径）；复制参考 `MtkAwdlConfiguration.hpp`、`MtkAwdlNeighbors.hpp`、`MtkSequoiaAwdlRegistration.hpp` 与 `include/HAL/MtkLLWSetup.hpp`、`MtkLLWTxAudit.hpp` 到 `awdl/`。新增 `awdl/include/awdl_abi_prelude.h`（预包含 `apple_private_spi.h`、`IOKit/IOReturn.h`、`__MAC_15_2/__MAC_26_0` 版本宏、`ifnet_init_eparams` 前向声明以适配旧 MacKernelSDK）。`tools/check_awdl_headers.sh` 扩展为检查全部 26 个头（HAL/Awdl + HAL/Mtk* + AWDLCompat/IO80211AWDLProtocol + 配置/邻居/注册），26/26 通过。
- [ ] （原计划行）将参考纯逻辑头（`include/HAL/Awdl/*`、`include/HAL/MtkAwdl*.hpp`、`AWDLCompat.h`、`IO80211AWDLProtocol.h`）整理到 `kext/include/`（保留 GPL 头与出处注释），
      先做到可被独立 TU 编译通过（静态编译检查，默认不加入运行路径）。注意参考 `include/Airport/IO80211VirtualInterface.h`（268 行）与
      `include/Airport/macOS15/IO80211SkywalkInterface.h` 与本仓库现有版本不同（参考为 Skywalk AWDL/24H241 ABI 更新），整合时需用 `#ifdef` 隔离或谨慎升级，避免破坏现有 Wi-Fi 构建。
- [ ] 将参考纯逻辑头（`include/HAL/Awdl/*`、`include/HAL/MtkAwdl*.hpp`、`AWDLCompat.h`、`IO80211AWDLProtocol.h`）整理到 `kext/include/`（保留 GPL 头与出处注释），
      先做到可被独立 TU 编译通过（静态编译检查，默认不加入运行路径）。
- [ ] 梳理 HAL 适配清单：把参考 4221 行 HAL 依赖的 C 结构字段/函数映射到我们 `MtkMwx` 的对应物（寄存器访问、mcuSendWait、wtblUpdate、mcuStaUpdate、mcuRxBaUpdate、DMA TX/RX、net80211 hooks）。

- [x] **独立源文件语法检查（2026-12-25）**：已把参考 `MtkAwdlInterface.cpp/.hpp`、`MtkLLWInterface.cpp/.hpp`、`MtkAwdlNeighbors.cpp` 复制到 `kext/AirportMtk7922/awdl/`；新增 `awdl/standalone/AirportItlwmV2.hpp`（仅语法检查用的 `AirportItlwm : IO80211Controller` 桩，声明 7 个 AWDL controller 方法，不参与任何构建）与 `tools/check_awdl_sources.sh`（独立 clang++ `-fsyntax-only`，含 net80211/ref 头路径）。结果：`MtkAwdlInterface.cpp`、`MtkLLWInterface.cpp`、`MtkAwdlNeighbors.cpp` 均语法通过，确认 staged host 源码可独立编译，Stage 1 只需把 controller/HAL 方法真正接入。

### Stage 1（host 骨架，默认关闭）
- [ ] 移植 `MtkAwdlConfiguration.hpp`、`MtkAwdlNeighbors.*`、`MtkSequoiaAwdlRegistration.hpp`、`MtkAwdlInterface.hpp/.cpp` 到 `kext/AirportMtk7922/awdl/`。
- [ ] 在 `AirportMtk7922V2` 增加 `fAwdlIf`、`createVirtualInterface` 覆写、能力通告与 `-mtkawdl=1` 守卫（默认关闭，不影响 Wi-Fi）。
- [ ] 在 `AirportMtk7922SkywalkInterface` 接通 `setVIRTUAL_IF_CREATE`；在 `WCL.cpp` join 成功路径接通 `enableVirtualInterface`。
- [ ] 目标：`sh tools/build.sh sequoia` 通过；运行时无 `awdl0`（未开 flag），Wi-Fi 回归通过。

- [x] (2026-12-25 部分完成) MtkHalService.hpp 增加 AWDL virtual 默认 stub + isMT7922；MtkMwx 实现 isMT7922；AirportMtk7922V2.hpp/.cpp 增加 7 个 AWDL controller wrapper（转发 fHalService）与 fAwdlIf/fAwdlMac/fAwdlEnabled 字段（全部 `#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)`；主构建未定义宏，Sonoma/Sequoia 仍通过）。

- [x] **MTK_NATIVE_AWDL 启用态语法检查全通过（2026-12-25）**：新增 `awdl/AirportItlwmV2.hpp` 兼容 shim（`#include "../AirportMtk7922V2.hpp"` + `#define AirportItlwm AirportMtk7922`）与 `tools/check_awdl_enabled.sh`（`-DMTK_NATIVE_AWDL` + staged Apple headers + net80211/linux include）。7 个源文件全部通过：`AirportMtk7922V2.cpp`、`AirportMtk7922SkywalkInterface.cpp`、`WCL/WCL.cpp`、`hal_mwx/MtkMwx.cpp`、`awdl/MtkAwdlInterface.cpp`、`awdl/MtkLLWInterface.cpp`、`awdl/MtkAwdlNeighbors.cpp`。修正：V2.hpp 在 AWDL 宏下需 `#include <HAL/MtkAwdlPeerIdentity.hpp>` 以完整定义 `awdlTestPeer`；编译需 `-I kext/itl80211/linux` 提供 `types.h`。
- [ ] 注意 `awdl/include/Airport/macOS15/IOSkywalkQueueFactories.h` 中的 `itlMakeTxSubmission/itlMakeRxCompletion` 是 asm 别名到 IOSkywalkFamily 导出符号（无需额外实现），并需核对 IOSkywalkFamily 导出可见性（参考项目在 Sequoia 已用）。
- [ ] 下一步：把 AWDL 宏启用态接入真实构建（头文件合并/隔离 + AWDL 源文件加入编译 + HAL AWDL 引擎移植）。

- [x] **AWDL 启用态真实 Xcode 构建成功（2026-12-25）**：
  * 将参考 AWDL 头合并进主 include 树：`kext/include/Airport/apple80211_ioctl.h`（参考版，含 AWDL structs + static_asserts）、`AWDLCompat.h`、`macOS15/{IO80211AWDLProtocol,IO80211ManagementBuffer,IO80211VirtualInterface,IOSkywalkPacketView,IOSkywalkQueueFactories}.h` 新增，及 `macOS15/{IO80211InfraInterface,IO80211SkywalkInterface,IOSkywalkEthernetInterface}.h` 更新；`IO80211VirtualInterface.h` 顶部加 `#if MTK_NATIVE_AWDL && AIRPORT_WCL && __IO80211_TARGET == __MAC_15_2 → macOS15/IO80211VirtualInterface.h` 条件分支（非 AWDL 路径不变）。`HAL/MtkAwdl*.hpp`、`HAL/MtkLLWSetup.hpp`、`HAL/MtkLLWTxAudit.hpp`、`HAL/Awdl/*` 复制进 `kext/include/HAL/`。`AirportVirtualIOCTL.cpp` 旧 `setAWDL_OOB_AUTO_REQUEST` 日志改用新 `data_len` 字段。
  * `project.pbxproj` 将 `awdl/MtkAwdlInterface.cpp`、`awdl/MtkLLWInterface.cpp`、`awdl/MtkAwdlNeighbors.cpp` 加入 `AirportMtk7922` 目标 Sources（文件本身被 `#if MTK_NATIVE_AWDL && AIRPORT_WCL` 包裹，无宏构建为空对象；正常 Sequoia/Sonoma 构建仍通过）。
  * 用 xcodebuild 手动加 `-DMTK_NATIVE_AWDL`（同 Sequoia flags）完整构建成功：`/tmp/awdl-build/AirportMtk7922.kext`（4,082,328 字节 vs 普通 3,837,624，UUID EE424676-B6A7-32A0-AC73-E9D088BCCE9A），包含 MtkAWDLInterface/MtkLLWInterface/MtkSequoiaAwdl symbols。
  * 离线符号校验：解析 BootKC 211 个 fileset 的导出符号（93,551 个），AWDL kext 1127 个未定义符号 **0 个缺失**（全部可由 BootKC 解析），具备安全加载前提。
  * 注意：当前 HAL AWDL 方法仍为 MtkHalService 默认 stub（Unsupported/false/0），AWDL arm 由 `mtkAwdlTahoeAbiMatches()` 守卫（Sequoia 需 `-mtkawdl=1`），默认 boot 不启用 AWDL。

### Stage 2（HAL：接口注册 + 基础帧）
- [ ] 适配 `HW_BSSID_1` DEV_INFO、AWDL MAC 切换、offchannel 信道切换与时间表。
- [ ] 适配 Action/TX/RX 钩子（`observeAction/observeData`），先验证 `awdl0` 创建、ioctl 应答、`MtkAwdlStage` 到 registered/link-requested。
- [ ] 单次真机验证点（需 reboot）。

### Stage 3（AirDrop 数据通路）
- [ ] 对端 WTBL/WCID14、TX/RX BA、数据注入与重排、A-MSDU、速率/带宽（VHT80→HE80）、IPv6/NDP。
- [ ] 用 Finder AirDrop 与 iPhone/Mac 对端做双向传输验收（至少 1–2.5 MB/s 级别；记录驱动计数器）。

### 备选/降级
- 若 24G624 IO80211AWDLProtocol ABI 与参考 24H241 不兼容，先以“仅注册 + 诊断”验证 vtable，再补 ABI 适配；期间 Wi-Fi 保持不受影响。
- 如 AWDL 移植周期过长，可并行先完成 Bluetooth 替换（见 `docs/BLUETOOTH-MACOS15-PLAN.md`），互不阻塞。

## 4. 参考文件位置
- `.tmp/ref/amw_tree/AirportMtkWlan/`：MtkAwdlInterface.cpp/.hpp、MtkAwdlConfiguration.hpp、MtkAwdlNeighbors.*、MtkSequoiaAwdlRegistration.hpp、MtkLLWInterface.*
- `.tmp/ref/amw_tree/include/HAL/`、`include/HAL/Awdl/`、`include/Airport/`
- `.tmp/ref/amw_api/MtkMwx.cpp`：参考 HAL（含 `#if defined(MTK_AWDL_HAL)` 块）
- `.tmp/ref/amw_api/awdl/awdl-sequoia-24H241.md`、`README.md`、`docs/RELEASE_NOTES.md`
- `.tmp/ref/amw_tree/build-macos.sh`：参考编译 flags

## 5. 接缝差异与 HAL 适配清单（2026-12-25 调研，Stage 0 产物）

### 5.1 参考 host 侧需要本仓库 controller（`AirportMtk7922` / 参考名 `AirportItlwm`）提供的方法
`MtkAwdlInterface.cpp` 中通过 `AirportItlwm *controller` 调用（全部经 `fHalService->...` 转发）：
| 方法 | 签名（参考 AirportItlwmV2.hpp） | 本仓库状态 |
|---|---|---|
| `transmitAwdlAnnouncement` | `IOReturn (const uint8_t *, size_t, MtkAwdl::TxKind, uint8_t channel, bool doorbell=true)` | 无 → 需在 AirportMtk7922 + MtkHalService/MtkMwx 实现 |
| `flushAwdlData` | `void ()` | 无 |
| `setAwdlMacAddress` | `IOReturn (const uint8_t *mac, bool enable)` | 无 |
| `getAwdlChannel` | `uint8_t (bool &allowed, uint8_t *visitHome=nullptr, uint8_t *windowChannel=nullptr)` | 无 |
| `serviceAwdlSlots` | `void (const uint8_t *slots, const MtkAwdl::VisitIntent * = nullptr)` | 无 |
| `readAwdlAnnouncementCompletions` | `bool (MtkAwdl::AnnouncementCompletions &)` | 无 |
| `tuneAwdlPeer` / `readAwdlWtblDiag` | 诊断用（`MtkAwdl::PeerTuneRequest`/`WtblDiag`） | 无（可先返回 Unsupported/false） |
| `isMT7922` | via `fHalService->isMT7922()` 或 `MtkDriverInfo` | 需查 fHalService 是否已有；参考在 MtkHalService 加 virtual |

`AirportMtk7922V2.hpp` 需新增 `fAwdlIf`（`IO80211VirtualInterface*`）与 `getAwdlInterface()`；参考 `AirportItlwmV2.hpp:233-249, 348`。
`MtkAwdlInterface.cpp` include 的是 `"AirportItlwmV2.hpp"` 且类名 `AirportItlwm`；移植时需提供兼容层（例如 awdl 目录内 `AirportAwdlCompat.hpp` 或按 TU 用 `#define AirportItlwm AirportMtk7922`，并把 `fHalService` 类型保持不变为 `MtkHalService*`）。

### 5.2 Skywalk 接口（`AirportMtk7922SkywalkInterface`）需要新增/覆写
参考 `AirportItlwmSkywalkInterface.cpp`（`MTK_NATIVE_AWDL` 分支）：
- `setVIRTUAL_IF_CREATE(apple80211_virt_if_create_data*)`：当前本仓库 stub 返回 Unsupported（`AirportMtk7922SkywalkInterface.hpp:304`）→ 改为调用 `instance->registerAwdlInterface(address)`（参考；需本仓库实现）且仅当 AWDL guard/`-mtkawdl=1` 允许时。
- `getAWDL_RSDB_CAPS(apple80211_rsdb_capability*)`：当前 stub Unsupported（hpp:180）→ 返回 cores/rsdb（参考 diagnose 模式 cores=1/RSDB=0）。
- 参考 V2/Skywalk 的 RX/TX/radio 回调接口：`observeAction(controller, mbuf, channel, rssi)`、`observeData(mbuf, channel, batch, rxTimeUS)`、`flushRxBatch()`、`radioChanged(controller)`、`onTxCompleted(controller)`、`publishCompletions(controller)`；由 HAL 在 RX action/data、TX 完成、信道变更路径调用。
- 参考 `AirportItlwmSkywalkInterface.cpp:1186-1240` 还处理 `setVIRTUAL_IF_CREATE` 的角色判断（`APPLE80211_VIF_AWDL`）与现有 AWDL 接口复用。

### 5.3 `AirportMtk7922V2.cpp` 需要的 AWDL 钩子（参考 `AirportItlwmV2.cpp`）
- `#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)` 段约 161 处，关键：
  * 启动/attach 完成后的 AWDL auto-arm：检查 `-mtknoawdl`、`mtkAwdlTahoeAbiMatches()`（含 `-mtkawdl=1` 门控），设置属性 `MtkAwdlAutoArmed`/`MtkAwdlDisableReason`（`abi-mismatch`/`boot-arg`）/`MtkAwdlChipMode`；本仓库 V2.cpp 目前无任何 `MTK_NATIVE_AWDL`。
  * `CARD_CAPABILITIES` 回复（getFeatures/支持能力）：参考在 AWDL probe 时设置 `capabilities[4] |= 1<<0`、`capabilities[9] |= 1<<0`（AWDL feature bits）与 `MtkAwdlProbeArmedCapsRead`/`MtkAwdlDualBandAdvertised`；本仓库 getFeatures 仅到 `APPLE80211_CAPA_AWDL_FEATURE_*` 宏（V2.cpp:1107），需核对本仓库对应能力查询路径。
  * `createVirtualInterface(ether_addr*, UInt role)` 覆写：`role==APPLE80211_VIF_AWDL` 时 `new MtkAWDLInterface` / `registerAwdlInterface` 并保存 `fAwdlIf`（参考 `AirportItlwmV2.cpp:2497-2560`）。
  * `registerAwdlInterface`（参考 `AirportItlwmV2.cpp` 内实现，需确认具体行）、WCL `finishWCLJoin` 成功后 `enableVirtualInterface(fAwdlIf)`（参考 WCL.cpp）。
  * stop/free 清理 `fAwdlIf`（`stopLLW`/置空）。
- 本仓库 V2 已有遗留字段 `awdlBSSID/awdlSyncState/awdlElectionId/...`（V2.hpp:276-287），非 native AWDL 路径，可复用或忽略。

### 5.4 HAL 层（`MtkHalService.hpp` + `MtkMwx`）
- 参考 `include/HAL/MtkHalService.hpp` 在 `#ifdef MTK_NATIVE_AWDL` 下新增 pure virtual 默认实现：
  `transmitAwdlAnnouncement`、`flushAwdlData`、`getAwdlChannel`、`serviceAwdlSlots`、`readAwdlAnnouncementCompletions`、`setAwdlMacAddress`、`tuneAwdlPeer`、`readAwdlWtblDiag`（本仓库 MtkHalService.hpp 86 行，缺这些与 `isMT7922`/`setCountryCode`/`debugPoll`/`suspend/resume` 等；可先把 AWDL 组按 `#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)` 加为默认 stub，保持无 AWDL 构建不变）。
- HAL AWDL 实现参考分布在参考 `MtkMwx.cpp` 的 73 个 `#if defined(MTK_AWDL_HAL)` 块（约 4221 行）：`mcu_awdl_dev_update`（HW_BSSID_1 DEV_INFO）、`MtkAwdl::RxReorder`/`MwxAwdlPeer`（WCID14/BA/HE）、`MwxOffchannel` visit plan/dwell、AWDL TX/RX 路径与 `mtkAwdlChannelChanged/ObserveAction/ObserveData/FlushRx/TxCompleted` 五个回调入口。
- 本仓库 HAL 是 C++ `MtkMwx` class（非参考的 C `mwx_softc` 风格），需把参考 AWDL 引擎按本仓库的 `regRead/regWrite/mcuSendWait/mcuSendWaitStatus/wtblUpdate/mcuStaUpdate/mcuRxBaUpdate/DMA ring/TX 路径` 逐块移植；建议先移植 host 接口 + 最小注册（Stage 1/2），再移植 offchannel/数据面（Stage 3）。
- 参考 HAL 方法的入口/回调对外符号：`mwx_awdl_*`/`mtkAwdl*` 见参考 `MtkMwx.cpp:60-94` 与 `#if defined(MTK_AWDL_HAL)` 块。

---

## Stage 2 实机进展（2026-12-26，macOS 15.7.5 24G624 / MT7922）

### 已完成并通过真机验证
- **ABI/守卫**：`MtkAwdlAbiDiag` match=1（24G624 vtable 槽位全匹配）；`-mtkawdl=1` 启动，`MtkAwdlDisableReason=hal-stub` 安全门演变为 `awdlEngineReady()=true`（仅 MT7922）。
- **awdl0 创建**：`MtkAwdlStage=registered`、`MtkAwdlCreateResult=0`；MTU 1484、链路本地 IPv6；Wi-Fi/蓝牙共存正常。
- **DEV_INFO HW_BSSID_1**：`setAwdlMacAddress` 发送 UNI DEV_INFO_UPDATE（omac_idx=1 + DEV_INFO_ACTIVE），固件 rv=0/st=0；`MtkAwdlDev=on ... active=1`。
- **TX/RX 最小 HAL**：
  - `transmitAwdlAnnouncement`：数据 TX ring 原始帧注入（own_mac=HW_BSSID_1、固定 OFDM、SN_VALID/BA_DISABLE；单播数据可配 `amtk_awdl_rate` 0..5=6..54Mbps，默认 24Mbps；peer 安装后单播使用 WCID 14）。
  - `readAwdlAnnouncementCompletions`：真实 ch149/44/6 allowed、offchan=false/HomeOnly 149、radioBw=20、peerWcid/peerWcidActive/peerMac/peerChannel、ann/service/data/verifiedService 计数；`MtkAwdlHalStats` 诊断属性。
  - RX：watchdog RX 线程识别 Apple AWDL Action（`7f 00 17 f2 08`）/ AWDL Data（addr3 `00:25:00:ff:94:73`）入队，gMtkWorkloop 上 2ms `awdlRxTimer` 在 gate 内 `serviceAwdlRx()` 投递 host；**A-MSDU 软件解聚合**（QoS Data A-MSDU present → 拆 24 字节普通 Data 子帧）。
  - **RFCR**：armed 时清除 A2/A3/mcast-filtered 位使 AWDL 帧可收；RUN 状态重新置位 `DROP_OTHER_UC(bit18)` 让硬件丢弃他机单播（`notme_drop` 265k→5，多流吞吐提升）。watchdog 按 RUN/AUTH 状态维持。
- **Peer WTBL（WCID 14）**：单播 DATA 前 `awdlPeerInstall` 依次发送 BSS1 BASIC（AP-role、HW_BSSID_1）→ BSS1 RLM（149/20MHz）→ STA_REC create（STA role、VHT 2SS、WTBL generic/rx/hdr_trans/ht/vht/smps）→ STA_REC associate；失败回滚；`setAwdlMacAddress(disable/换 MAC)` 与 `disable()` 前 `awdlPeerRemove`（STA remove → BSS disable）。
  - 自测（临时 `amtk_awdl_force_sync=1 amtk_awdl_testpeer=1`）：`MtkAwdlPeer="on mac=02:11:22:33:44:55 ch=149 wcid=14 rv=0"`、`PeerWcidActive=Yes`、`dataOk=2`、固件/Wi-Fi 无异常；测试后已通过 `MTK_AWDL_FORCE_SYNC=remove MTK_AWDL_TESTPEER=remove` 移除这两个 boot-arg。
- **真实 AirDrop sync 观察**（用户开启 Everyone 时）：`MtkAwdlSyncEnableCalls>0`、`MtkAwdlMIServiceRecordStatus="AirDrop PTR decoded"`（MIBytes=289、MIServices=3）、RX Action `RxCandidates=192 / RxSubmitted=138`、发现 peer（`MtkAwdlPeerCandidate0`、`MtkAwdlTimingPeer`、窗口匹配 32/32、peer 序列 149/80×3,6/20×1）；`WindowAirDropPTRQueued` 增长。

### 仍需真机（iPhone）验证/后续
- 双向 AirDrop 数据：A-MSDU RX 路径、QoS/BA 数据、NDP 路由（需对端活跃）；offchannel 访问/信道切换（HomeOnly 149 可用，其他 home 信道需要）；peer WTBL 拆除/重连与 sleep/wake 流程；HE80/AMPDU 吞吐优化（参考 `MwxAwdlPeer` BA/HE）。
