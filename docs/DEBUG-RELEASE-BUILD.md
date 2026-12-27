# Debug / Release 诊断变体构建

日期：2026-12-27

## 目标

把正式发布版（Release）与开发诊断版（Debug）分开构建：

- **Release（默认）**：正式发布/日常使用。关闭高频与大体积诊断日志、全量 IORegistry 诊断属性、逐包诊断解析/计时和 UDP 调试触发，只保留错误/恢复日志与少量关键状态属性。
- **Debug（`debug` 参数）**：保留完整 `XYLog`/`IOLog` 日志、全部 `Mtk*` 诊断属性、逐包计时/快照/直方图和 UDP 调试触发，用于真机排查、自动验收和性能分析。

两套变体使用**同一套源码与 Release 优化配置**（`-configuration Release`，不是 `-O0` Debug），仅 `MTK_DIAG` 预处理器定义不同；kext 名、bundle id 与 OpenCore 注入方式保持不变。运行时通过 IORegistry 属性 `MtkBuild=debug|release` 识别当前加载的变体。

## 编译期开关

`kext/itl80211/linux/types.h`：

- `MTK_DIAG` 定义（Debug）：`MTK_BUILD_VARIANT="debug"`，`XYLog`/`MTK_DBG` 保持原 `kprintf` 输出，`MTK_ERR` 恒定输出。
- `MTK_DIAG` 未定义（Release）：`MTK_BUILD_VARIANT="release"`，`XYLog`/`MTK_DBG` 编译为空操作；只有 `MTK_ERR`（附加/固件/DMA/崩溃恢复等关键错误）保留。

`kext/include/HAL/MtkBuildDiag.hpp` 提供 `mtkDiagSetProp(obj, key, value...)`：Debug 转发 `setProperty`，Release 为空操作，使 AWDL/WCL/控制器中的诊断属性及其字符串常量在 Release 中被优化掉。

## Release 中关闭的诊断面

1. **日志**
   - 全部 `XYLog`（约 230 处，覆盖桥接层/net80211/HAL 的状态、扫描、连接、密钥、IOCTL 细节）编译为空。
   - AWDL `MTK AWDL:` `IOLog`（12 处）、控制器/AirportSTAIOCTL `setPOWER`/AWDL 创建/PCI wrapper `IOLog` 仅在 Debug 输出；`_task.cpp` 的 taskq 调度日志仅 Debug 输出。
   - 保留 `MTK_ERR`：固件加载失败、WFSYS/DMA/RX 分配失败、hwProbe 回退、BAR0 映射失败、固件 coredump、崩溃恢复 `RECOVER`，以及控制器 attach 失败原因。

2. **IORegistry 诊断属性**
   - `MtkMwx::hwProp()` 在 Release 增加白名单（仅以下 17 个属性可发布）：
     `MtkBuild`、`MtkInterface`、`MtkHwType`、`MtkChipId`、`MtkHwRev`、`MtkHwProbe`、`MtkFw`、`MtkFwSel`、`MtkMac`、`MtkWfsysRst`、`MtkDma`、`MtkRxFill`、`MtkNicCap`、`MtkStaState`、`MtkWpa`、`MtkCrashDiag`、`MtkPmReinit`。
   - `reportRxTxProps()` 在 Debug 保持原有 54 个 `Mtk*` 属性/秒全量发布；Release 改为轻量状态路径：`MtkStaState` 在状态变化时发布，`MtkWpa` 仅在 `pair/group/port/rx_err` 变化时发布紧凑格式（`pair= group= port= rx_err=`），并保留 `fFastScanStreak` 复位这一功能副作用。`MtkEvtLog`、`MtkTiming`、`MtkRing`、`MtkHwTiming`、`MtkTcpDiag`、`MtkTxs`、`MtkDeauth` 等不再发布。
   - `noteEvent()` 事件环在 Release 为空操作，`MtkEvtLog` 不发布。
   - WCL 的 `MtkWclDbg`/`MtkWclJoinSel`、控制器/AWDL/LLW 的全部 `MtkAwdl*`/`MtkLLW*` 及 `MtkScanDoneDefer` 等诊断属性通过 `mtkDiagSetProp` 在 Release 关闭。
   - 仅 Debug 构建发布全部 `Mtk*` 属性（硬件实测 Debug 约 259 个、Release 仅白名单内少量）。

3. **逐包诊断/计时与调试触发**
   - 发送路径 `mtk_tcp_diag_tx_pkt` / 接收路径 `mtk_tcp_diag_rx_pkt`（逐包 TCP 解析）仅在 Debug 执行。
   - 收包注入 `rxInjectNet80211`、`rxInject` 调用处的逐帧分配/复制/节点查找/`ieee80211_inputm`/释放计时，发送提交时间戳 `fTxSubmitTick`，`pollRx` 轮询间隔与 poll 耗时统计，`_if_input` 计时，`ieee80211_input.c` 的软件解密/交付序列统计，均在 Release 关闭。
   - UDP 9999 调试标记链（`MTBX`/`MTAP`/`MTED`/`MTHW`/`MTCD`/`MTXD`/`MTTM`/`MTPM`/`MTLV`/`MTBP`/`MTNA`/`MTBD`/`MTPF`/`MTDB`/`MTDM`/`MTAM`/`MTGC`/`MTRD`/`MTIF`/`MTWR`/`MTPI`/`MTRP`/`MTBZ`/`MTAC`/`MTTB` 等）整体编译在 `#ifdef MTK_DIAG` 内；Release 无调试触发入口。
   - 保留但不发布的轻量逻辑：ICMP 诊断/TXS 状态策略（影响小数据帧 TX 状态行为，为保持 Release 行为一致未改动）、基础帧/字节/状态计数。

## Debug 中保留的内容

- 上述全部日志、全部 `Mtk*` 属性、事件环、逐包计时/直方图/快照、UDP 调试触发均与改动前一致。
- `MtkBuild=debug` 便于确认。

## 构建与产物

`tools/build.sh` 语法：

```sh
sh tools/build.sh [clean] [sonoma|sequoia|sequoia-awdl|tahoe] [debug|release]
```

- 默认 `release`；加 `debug` 定义 `MTK_DIAG`。
- 输出目录统一命名：`kext/build/<os>-<Release|Debug>/AirportMtk7922.kext`：
  - `kext/build/sonoma-Release`、`kext/build/sonoma-Debug`
  - `kext/build/sequoia-Release`、`kext/build/sequoia-Debug`
  - `kext/build/sequoia-awdl-Release`、`kext/build/sequoia-awdl-Debug`
  - `kext/build/tahoe-Release`、`kext/build/tahoe-Debug`
- 每次构建自动执行 `tools/check_kext.py`（plist/符号/WTBL）与 `tools/check_variant.py`（Debug/Release 字面量核对：Debug 必须包含调试日志/属性标记，Release 必须不含）。

部署到 USB EFI（TomU100，macOS 15 使用 `sequoia-awdl-*`）：

```sh
MTK_DEPLOY_AWDL=1 MTK_DEPLOY_VARIANT=debug   sh tools/deploy_usb.sh
MTK_DEPLOY_AWDL=1 MTK_DEPLOY_VARIANT=release sh tools/deploy_usb.sh
```

打包：

```sh
sh tools/package_variants.sh
```

生成 `dist/AirportMtk7922-<os>-<Release|Debug>.zip`（共 8 个）、`dist/SHA256SUMS.txt`、`dist/MANIFEST.txt`。

## 验证状态（2026-12-27 完成）

### 本地构建/测试

- `sh tools/run_host_tests.sh` → `HOST_TESTS_OK`（24 项）。
- `sh tools/build.sh clean` 后 4 平台 × Debug/Release 共 8 个变体全部构建通过，且 `check_kext.py` + `check_variant.py` 通过（Debug 含调试日志/属性标记，Release 无调试标记）；`kext/build/{sonoma,sequoia,sequoia-awdl,tahoe}-{Release,Debug}` 命名统一，旧无前缀 `kext/build/Release|Debug` 已清理。
- 产物：`dist/AirportMtk7922-<os>-<Release|Debug>.zip`（8 个）+ `dist/SHA256SUMS.txt` + `dist/MANIFEST.txt`；已核对 manifest 与 `kext/build` 二进制 SHA256/大小全部一致。
- 关键二进制：
  - `sonoma-Release` `9329ce9b…`（5,181,840B） / `sonoma-Debug` `1a1aae0a…`（5,248,928B）
  - `sequoia-awdl-Release` `b2db200d…`（5,505,584B） / `sequoia-awdl-Debug` `4d59c5fe…`（5,589,504B）

### 真机验证（macOS 15.7.5，USB EFI，验证脚本 `tools/verify_variant_boot.py`）

| 项目 | Debug 变体（boot `AD6366F1-F5FA-45A2-ACEF-62464B849ABF`） | Release 变体（boot `361A440B-A1AB-4D66-8C52-E0D462DFBEAA`） |
|---|---|---|
| `MtkBuild` | `debug` | `release` |
| `Mtk*` 属性数 | **242**（`MtkTiming`/`MtkRing`/`MtkEvtLog`/`MtkDeauth`/`MtkWclDbg` + 122 个 AWDL/MT7925 诊断属性均有内容） | **16**（仅白名单：Build/ChipId/Dma/Fw/FwSel/HwProbe/HwRev/HwType/Interface/Mac/NicCap/PmReinit/RxFill/StaState/WfsysRst/Wpa） |
| 调试属性 | 全部保留 | `MtkTiming`/`MtkRing`/`MtkEvtLog`/`MtkTcpDiag`/`MtkDeauth`/`MtkWclDbg`/`MtkAwdl*`/`MtkMt7925*` 等全部不存在 |
| 硬件/驱动 | `MtkHwType=MT7922`、`MtkHwProbe=ok`、`MtkFw=ok`、`MtkMac=58:cd:c9:21:e2:4b`、`MtkStaState=RUN` | 同左；`MtkWpa` 紧凑输出 `pair=1 group=1 port=1 rx_err=0` |
| 网络 | en3 `10.67.1.171`；ping 网关 3/3 0.0% loss；curl HTTP 206（65536B，0.033s） | en3 `10.67.1.171`；ping 网关 3/3 0.0% loss；curl HTTP 206（65536B，0.050s） |
| AWDL | `awdl0` UP/RUNNING（mtu 1484）；`MtkAWDLInterface` registered/matched/active | 同左（调试属性关闭不影响 AWDL 接口注册） |
| 其它 | `latest.txt SUMMARY: PASS`；无新 panic | `latest.txt SUMMARY: PASS` 且报告显示 `构建变体 (MtkBuild): release`；无新 panic |

- 证据：`.tmp/variant-verify/debug-AD6366F1-20261227-090039.txt`、`.tmp/variant-verify/release-361A440B-20261227-090342.txt`、`.tmp/variant-verify-debug-run.log`、`.tmp/variant-verify-release-run.log`。
- 验证顺序与重启配额：`732 → 729`（Debug 验证重启）→ `728`（Release 验证重启，最终 USB EFI 保留 Release 变体：`sonoma-Release` `9329ce9b…` / `sequoia-awdl-Release` `b2db200d…`）。验证完成后已写入 `.tmp/auto-loop/stop`，自动闭环停止。
