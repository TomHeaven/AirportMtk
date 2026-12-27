# 关机前确认 leave ACK → 下次 boot 观察 stale 轮数（专用实验）

日期：2026-12-27
机台：macOS 15.7.5 (24G624) / MT7922 (`14c3:0616`) / USB EFI TomU100
AP：`Home` mesh BSSID `e8:9f:80:e8:73:54`（`.54`，5GHz ch149 VHT80）

## 目的

验证“关机/重启前驱动未向 AP 发送被 ACK 的 leave 帧，导致下次 boot AP `.54` 反复 stale `DEAUTH reason=2`”这一假设。实验需在重启前明确确认 leave（DISASSOC+DEAUTH）已被 AP ACK，再观察下一次 boot 的 stale 轮数。

## 方法

1. 在 `MtkMwx` 增加仅用于实验的 `MTLV` UDP 标记触发（目的端口 9999，payload `MTLV1`，同现有 MTCD 调试标记位置），在独立 `thread_call` 线程调用与 `AirportMtk7922::systemWillShutdown()` 相同的 `MtkMwx::shutdownLeave()`：
   - DISASSOC reason 3 → 等待 TXS（≤80ms）；
   - `IOSleep(10)` → DEAUTH reason 3 → 等待 TXS（≤80ms）；
   - 通过 `MtkLeaveTx` 与 `MtkEvtLog` 的 `SHUTDOWN dis/dea` 记录确认发送结果。
2. 使用 `tools/leave_experiment.py`：
   - `trigger`：通过 en3 发送 `MTLV1`，轮询 ioreg 确认 `MTLV req`/`SHUT leave`/`SHUTDOWN dis`/`SHUTDOWN dea`，要求 `mgmt+1 fail+0 err+0 txs+N/1 dma=1`；保存 `.tmp/experiment/pre-*.txt`；
   - `post`：等待 `RUN` + WPA `port=1` + IPv4，采集 `MtkDeauth`/`MtkRxMgmt`/`MtkWclDbg`/`MtkNewState`/`MtkEvtLog` 与 airportd/configd 时间线，保存 `.tmp/experiment/post-*.txt`。
3. 三个 boot 对照：
   - **boot A（基线，旧构建，普通重启）**：`4BD95F39-9282-4B5D-A16F-012DA8B3A886`
   - **boot B（控制组，MTLV 构建，普通重启）**：`153B5392-481F-4165-B981-6B96CD0CAF2D`
   - **boot C（治疗组，MTLV 构建，重启前已确认 leave ACK）**：`CB0FCF88-37E3-432A-9316-EEB08C325B44`

## 关机前 leave ACK 确认（boot B 上触发，随后立即重启）

`python3 -I tools/leave_experiment.py trigger --timeout 3` 输出（节选）：

```
marker_payload: MTLV1 dst=10.67.1.1:9999 ifindex=5 sent=2
marker_seen_new_count: 1
66768 MTLV req st=4
66768 SHUT leave b=e89f80
66769 SHUTDOWN dis mgmt+1 fail+0 err+0 txs+1/1 dma=1 1ms
66780 SHUTDOWN dea mgmt+1 fail+0 err+0 txs+1/1 dma=1 1ms
ACK dis: PASS
ACK dea: PASS
TRIGGER_ACK_CONFIRMED
```

- DISASSOC 与 DEAUTH 均在 **1ms** 内完成 TXS（`txs+1/1 dma=1 fail+0 err+0`），即两帧均被 AP ACK。
- 随后 AP 主动回 `DEAUTH reason=6`（`MtkDeauth n=10 reason=6`），en3 IPv4 被清除，说明 AP 已处理离网并拆除该 STA 会话。
- 立即调用 `sh tools/auto_reboot.sh`（budget 731→730）执行实验重启。
- 证据文件：
  - `.tmp/experiment/pre-153B5392-20261227-083908.txt`
  - `.tmp/experiment/trigger-bootB.log`

## 三 boot 对比

| boot | 构建/条件 | stale 轮数（`MtkDeauth n` reason=2） | `MtkWclDbg` | DHCP BOUND（相对 boot） | 证据 |
|---|---|---|---|---|---|
| A `4BD95F39` | 旧构建，普通重启 | **8** | `assoc=9/9/0 deauth=8 fb=9 conn=9` | +38.633s | `.tmp/experiment/post-4BD95F39-20261227-083630.txt` |
| B `153B5392` | MTLV 构建，普通重启（控制组） | **9** | `assoc=10/10/0 deauth=9 fb=10 conn=10` | +49.033s | `.tmp/experiment/post-153B5392-20261227-083902.txt` |
| C `CB0FCF88` | MTLV 构建，重启前 leave ACK 已确认（治疗组） | **10** | `assoc=11/11/0 deauth=10 fb=11 conn=11` | +50.779s | `.tmp/experiment/post-CB0FCF88-20261227-084052.txt` |

治疗组 boot C 细节：

- 10 轮失败均为 AP `DEAUTH reason=2`，每轮失败窗口 `DEARUN ms≈3100–3103 data=0 prot=0 bcn=30–31`（3.1s 内无任何数据帧/EAPOL M1）。
- 第 11 次关联成功：`AUTH leave bss=e89f80` → `WCLassoc` → `EAPOL rx k1` → `EAPOL tx k2/k3/k4` → `PORT 1 st=4`（`MtkEvtLog` `49621ms`）。
- 连接后：`MtkStaState=RUN`、`MtkWpa pair=1 group=1 port=1 hwdec=454 rx_err=0`、en3 `10.67.1.171/24`、ping 网关 3/3 0% loss (avg 1.89ms)，无 panic。
- 重启配额：732→731（部署 MTLV 构建控制组重启）→730（实验治疗组重启）。

## 结论

1. **本次额外重启是实验计划内的**：第一次（boot B）为部署 MTLV 构建后的普通重启控制组；确认 leave ACK 后立即执行的第二次（boot C）为治疗组实验重启，重启过程正常。
2. 关机/重启前 leave 路径工作正常：`shutdownLeave()` 的 DISASSOC+DEAUTH 在 1ms 内获得 TXS/ACK，AP 随后回 `DEAUTH r=6` 并清除 STA 会话。不存在“关机时没发 leave / leave 未被 AP ACK”的动作缺失。
3. **即使确认 leave ACK，下一 boot 的 AP `.54` stale `DEAUTH r=2` 轮数没有减少**（治疗组 10 轮 vs 控制组 9 轮、历史基线 8 轮；三组均在历史 0–15 轮波动范围内），连接时间随轮数变化（+38.6s / +49.0s / +50.8s，每轮约 4.1s）。
4. 结论与 P9 一致：AP `.54` 的 stale `DEAUTH r=2` 属 AP/回传侧外部行为，与客户端是否在关机前完成被 ACK 的 clean leave 无关；驱动侧 `systemWillShutdown() → shutdownLeave()` 保留为规范离网路径即可，无需再为 stale 追加重试或更改离网流程。

## 复现/工具

- 触发/采集工具：`tools/leave_experiment.py`（`snapshot` / `trigger` / `post`）
- 实验构建：`kext/AirportMtk7922/hal_mwx/MtkMwx.{hpp,cpp}` 中 `MTLV` 调试触发（仅匹配 UDP 9999 payload `MTLV1` 时激活，不改变正常路径；Sonoma/sequoia-awdl 双构建及 24 项 host 测试通过）
- 实验证据目录：`.tmp/experiment/`
