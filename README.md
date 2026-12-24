# AirportMtk7922

MediaTek MT7922（`14c3:0616`）的原生 macOS Wi-Fi 驱动（kext），面向 macOS 14.4+ Sonoma 黑苹果（OpenCore 注入）。

基于 [OpenIntelWireless/itlwm](https://github.com/OpenIntelWireless/itlwm) v2.3.0 的 Sonoma 桥接层与 OpenBSD net80211 移植层，硬件后端为移植自 OpenBSD `mwx(4)` 的 `hal_mwx`。可与 Intel 网卡的 `AirportItlwm` 同时加载。

- 目标与路线图：[docs/ROADMAP.md](docs/ROADMAP.md)
- 验收总结（P0–P5 + 性能里程碑 + P7/P8）：[docs/ACCEPTANCE.md](docs/ACCEPTANCE.md)
- P7 下载速率有效技术路线总结：[docs/P7-SPEED-OPTIMIZATION.md](docs/P7-SPEED-OPTIMIZATION.md)
- 性能优化记录与诊断指南：[docs/PERFORMANCE.md](docs/PERFORMANCE.md)
- P6 进阶功能评估（WPA3-SAE/160MHz/6GHz/AWDL）：[docs/P6-ASSESSMENT.md](docs/P6-ASSESSMENT.md)
- 任务面板：[dashboard.html](dashboard.html)（浏览器打开，5 s 自动刷新；每轮进展每页 10 条分页；正文见 [docs/AUTO-LOOP.md](docs/AUTO-LOOP.md)）
- 许可证与来源：[NOTICE.md](NOTICE.md)
- 当前状态：**P0–P5 已完成（按用户放宽验收标准，2026-12-23）**；性能优化里程碑已完成（VHT80 2SS MCS9、软件 CCMP/原地解密、cacheable DMA、RX 热路径去跨 workloop 调用）；**P7（下载速率逼近 Intel，2026-12-24）条件性达标（约 0.90 边界波动，持续监控）**：TX A-MPDU originator BA 默认启用后 en3 单流 25–30 MB/s，累计 66 次多-run 交替基准 ratio 中位 0.890（排除实验恢复行 64 次 0.889；en2 干净窗口 38 次中位 0.820，范围 0.676–1.032），剩余 ~3.4 ms/PPDU 为 MT7922 固件 TX 前等待；**P8（国家/地区识别与定位支持，2026-12-24）已完成并真机验证**：802.11d Country IE 学习（en3 显示 Locale FCC / Country Code US）、关联态后台扫描（`ic_bgscan_start`/`MtkBgScan` + 信道子集 + 4 s 冷却合并，全信道 burst ~1.7 s（bgscan dwell 60 ms））、locationd 实际消费 en3 扫描结果完成定位 fix（usableAps 6 / confidence 75 / acc 44）；**P6a（160MHz）已实现并回归通过**（待 160MHz AP 真机验收），P6 其余项（WPA3-SAE/6GHz/AWDL）评估后暂缓。
  - 已真机验证：MT7922 原生 Wi-Fi 接口（en3，真实 MAC `58:cd:c9:21:e2:4b`）与 Intel AirportItlwm（en2）共存；5 GHz WPA2-PSK 关联 Home、四次握手/软件 CCMP、DHCP 获得 `10.67.1.81/24`、ping 网关/公网 0% 丢包、短时使用无 panic。
  - 协商/数据面：2SS HT20→HT40→**VHT80 2SS MCS9（866.7 Mbps）**（`MtkBss chw=3 vhtw=1 cf1=...`、`MtkChanSet cc=... bw=2`、`rxrate mode=4 idx=9 nsts=2 fm=2`、TXS `rate=0x508`）；STA_REC_STATE=ASSOC、AP AMPDU params、RLM+IFS_TIME、硬件 RA（单播 DATA）、STA_REC_VHT/WTBL_VHT；RX BA/AMPDU 接受（WTBL_BA RECIPIENT + STA_REC_BA）+ net80211 重排；WMM/QoS；修复 ADDBA Request 被丢弃导致的 ~100ms 延迟；`networksetup -setairportpower en3 off/on` 自动重连回归通过（init→scan→auth→assoc→RUN、WPA2/BA/DHCP 恢复；**系统级睡眠/唤醒已人工验证通过（2026-12-24，3 次人工睡眠）：无 panic/不重启，挂起 `MtkPmSuspend="hif=0 ds=0 dma=0 fw=0"`，唤醒自动重连并保持 5 GHz VHT80 `e8:9f:80:e8:73:54` ch149、WPA2/DHCP/IP/ping 恢复（D3cold 下固件丢失，经 `MtkPmReinit="ok scanReady=1"` 完整重载兜底）**）。
  - 性能（2026-12-24）：VHT80 2SS MCS9 + TX A-MPDU BA；短时单流下载基准（`tools/wifi_bench.py`，HuaweiCloud 镜像，3 s 交替）en3 常见 **23–30 MB/s**（约 185–235 Mbps），与同网 Intel en2 交替对比 ratio 中位 0.890（66 次多-run；排除实验恢复行 64 次 0.889）；空闲网关 ping 5–7 ms，驱动每帧处理 ~20–30 µs（`dec fast`、`copy_avg=0`、`loop_avg≈20–30 µs`）。
  - 已知限制：吞吐强依赖服务器/上游路径与 AP 节点（en2 偏慢时 en3 24–28 MB/s 可反超；干净窗口 en2 中位≥28 MB/s 时 ratio 中位 0.820（38 次，0.676–1.032），差距为 MT7922 固件 ~3.4 ms/PPDU TX 前等待，已系统排除驱动可见寄存器/队列）；上游/AP 对 IP 包重排会成对产生 TCP gap/dup（`MtkTcpDiag` 累计值随环境波动）；批量下载后 AP/上游队列排空会造成数百 ms ping 延迟（交叉负载实验证实与驱动无关）；P8 限制：双 Wi-Fi 共存时 locationd 周期 live scan 按系统网络服务顺序默认走 en2（en3 自身扫描已被 locationd 消费并出 fix），CLI 进程 CoreLocation 授权为 notDetermined（未授予），bgscan burst 首子集扫描期间 en3 绑定 ping 短暂升高（~0.6–1.2 s，其余子集 100 ms 返回）；160 MHz / WPA3 / 6 GHz / AWDL 属 P6。

## 诊断属性

驱动在 IORegistry（`AirportMtk7922`）上报 `Mtk*` 诊断属性，便于 `ioreg -r -n AirportMtk7922 -l -w 0` 与 `tools/p1_analyze.py` 采集：`MtkFw/MtkMac/MtkDma/MtkBa`（BA 状态）、`MtkTxBa/MtkTxBaState`（TX A-MPDU originator BA）、`MtkRxTid`（TID/ACK policy/SN 序）、`MtkTcpDiag`（TCP gap/dup 与 gapx/deliv 分类）、`MtkRxFrames`、`MtkTx/MtkTxs/MtkTxCtrl`（速率/重试/平滑 RSSI）、`MtkTiming/MtkHwTiming`（poll/批处理/硬件时序）、`MtkWpa/MtkKey/MtkStaState/MtkNewState`、`MtkCountry`（802.11d Country IE 学习：cc/src/hits）、`MtkBgScan/MtkScanAll/MtkScanDoneDefer`（关联态后台扫描/节点树/SCAN_DONE 延迟）、`MtkDmasdInit`（DMASHDL init 终态）等。

## 硬件

| 芯片 | PCI ID | 说明 |
|---|---|---|
| MediaTek MT7922 | `14c3:0616`（子系统 `105b:e0cd`） | 本驱动目标，位于 `RP04` / `pcidebug 8:0:0`，BAR0 16 KB |

## 目录

```
kext/       kext 源码（AirportMtk7922 桥接层 + itl80211 + hal_mwx）
fw/         固件下载脚本与校验和（二进制不入库）
tools/      符号冲突检查、plist 检查、日志抓取脚本
docs/       路线图与设计文档
.tmp/       临时文件与参考源码（不入库）
```

## 构建

依赖：Xcode 15（macOS 14 SDK）、`python3`、`kext/MacKernelSDK`（v1，Apple Public Source License，已放在 `kext/` 下）。

```sh
sh tools/build.sh          # 下载/校验固件 → 生成 FwBinary.cpp → xcodebuild → 静态检查
sh tools/build.sh clean    # 干净重建
# 产物: kext/build/Release/AirportMtk7922.kext
```

等价的手工步骤：

```sh
sh fw/fetch_firmware.sh
sh kext/scripts/fw_gen.sh
xcodebuild -project kext/AirportMtk7922.xcodeproj -scheme AirportMtk7922 \
    -configuration Release -arch x86_64 CODE_SIGNING_ALLOWED=NO build
python3 -I tools/check_kext.py kext/build/Release/AirportMtk7922.kext
```

`tools/check_kext.py` 会校验 bundle ID、`IOPCIMatch` 只含 MediaTek ID、`IOClass` 名称，以及导出符号中不含 `AirportItlwm` / `_fWorkloop` 等 itlwm 遗留符号（避免与本机已加载的 `com.zxystd.AirportItlwm` 冲突）。

## 安装与 P1 冒烟测试（OpenCore 注入）

> 当前版本为完整 HAL（`hal_mwx`：固件下载、MCU 初始化、扫描/关联、WPA2 软件 CCMP、TX/RX、RX BA/AMPDU 重排、HT20/HT40/VHT80），只匹配 MediaTek `14c3:0616` / `14c3:7922`，与 Intel `AirportItlwm`（`8086:*`）互不冲突。
> 务必先备份已验证可启动的 EFI（例如拷到 U 盘）再修改 EFI 配置。

1. 挂载 EFI 分区（`diskutil list` 找到 EFI 分区，`sudo diskutil mount diskXs1`）。
2. 拷贝 kext：`cp -R kext/build/Release/AirportMtk7922.kext /Volumes/EFI/EFI/OC/Kexts/`
3. 在 `EFI/OC/config.plist` 的 `Kernel → Add` 数组中加入一项（可直接用 ProperTree 打开编辑，或参考下面的片段）：

   ```xml
   <dict>
       <key>Arch</key><string>x86_64</string>
       <key>BundlePath</key><string>AirportMtk7922.kext</string>
       <key>Comment</key><string>MediaTek MT7922 Wi-Fi</string>
       <key>Enabled</key><true/>
       <key>ExecutablePath</key><string>Contents/MacOS/AirportMtk7922</string>
       <key>MaxKernel</key><string></string>
       <key>MinKernel</key><string>23.0.0</string>
       <key>PlistPath</key><string>Contents/Info.plist</string>
   </dict>
   ```

4. 保留 `AirportItlwm.kext` 及其配置不动；两者匹配的 PCI ID 不重叠（Intel 为 `8086:*`，本驱动仅 `14c3:0616` / `14c3:7922`）。
5. 重启，然后运行自动检查脚本：

   ```sh
   sh tools/p1_autocheck.sh
   ```

   期望：`SUMMARY: PASS`；`com.tomheaven.AirportMtk7922` 与 `com.zxystd.AirportItlwm` 同时加载；出现两个 Wi-Fi 硬件端口（MTK 接口通常为 `en3`，真实 MAC `58:cd:c9:21:e2:4b`；Intel 为 `en2`）；IORegistry `AirportMtk7922` 上出现 `MtkHwProbe=ok`、`MtkChipId=0x7922`、`MtkFw=ok`、`MtkBss`（关联后 `basic=0 ... chw=3 vhtw=1`）、`MtkBa starts=2 bs=2`、`MtkWpa pair=1 group=1 port=1` 等属性；Intel 接口照常工作。
6. 回滚：删掉 `Kernel → Add` 中新增的条目（或把 `Enabled` 改为 `false`）和 `AirportMtk7922.kext` 即可。
7. 调试：加 `-v` 或 OpenCore `Misc → Debug` 保留日志；系统内可运行 `sh tools/p1_autocheck.sh`（汇总到 `.tmp/p1-auto/latest.txt`），或用 `ioreg -r -n AirportMtk7922 -l -w 0` 查看 `Mtk*` 诊断属性（`MtkTiming`、`MtkRing`、`MtkTcpDiag`、`MtkRxTid`、`MtkScanAll` 等）。
