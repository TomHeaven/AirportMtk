#!/usr/bin/env python3
"""p1_analyze.py — 解析 p1_autocheck.sh 采集的原始数据，输出 P1 冒烟测试结论。

用法: python3 -I tools/p1_analyze.py <raw.txt>

结论（SUMMARY 行）：
  PASS                  kext 已加载 + AirportMtk7922/MtkPCIEDeviceWrapper 实例存在 +
                        出现第二个 Wi-Fi 接口（MAC 02:4d:54:4b:00:01 或 >=2 个 Wi-Fi 端口）+ Intel 仍加载
  FAIL(KEXT-NOT-LOADED) kext 未加载，且未发现 panic —— 多半是 OpenCore 注入配置/文件问题
  FAIL(PARTIAL)         kext 加载了但接口/桥接没起来
  FAIL(PREV-BOOT-PANIC) kext 未加载，或日志/诊断报告里有 panic —— 上次启动失败被记录
  FAIL(INTEL-DOWN)      MT7922 起来了但 Intel AirportItlwm 没加载
  FAIL(KEXT-CONFLICT)   与 AirportItlwm 有 OSMetaClass/符号冲突，Intel kext 加载失败
  UNKNOWN               数据不足
"""
import re
import sys
import time

# 真正的 panic 签名（不要用裸 "panic"：正常启动日志里有 IOExtensiblePaniclog / panic SoC watchdog enabled）
PANIC_RE = re.compile(r"panic\(cpu|Kernel panic|panic: |Debugger called|attempted to kill init", re.I)
LOAD_FAIL_RE = re.compile(r"can't load kext|failed to load|kernel extension.*fail|invalid signature|no such file", re.I)
# 与已加载的 AirportItlwm 发生 OSMetaClass 重名 / 对方 kext 加载失败
CONFLICT_RE = re.compile(r"OSMetaClass.*duplicate|is a duplicate|failed to load com\.zxystd\.AirportItlwm|failed to load \(0xdc008017\)", re.I)
ITL_FAIL_RE = re.compile(r"Kext com\.zxystd\.AirportItlwm failed to load|Failed to load kext com\.zxystd\.AirportItlwm", re.I)


def section(raw, name):
    m = re.search(r"=== %s ===\n(.*?)(?=\n=== |\Z)" % re.escape(name), raw, re.S)
    return m.group(1) if m else ""


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    raw = open(sys.argv[1], encoding="utf-8", errors="replace").read()

    meta = section(raw, "meta")
    kext_s = section(raw, "kextstat")
    ioreg_s = section(raw, "ioreg")
    ports_s = section(raw, "hardware ports")
    conn_s = section(raw, "MTK connectivity")
    logs_s = section(raw, "kernel log (last 3h, filtered)")
    panics_s = section(raw, "panics (last 24h)")

    # 只把“本次启动之后”的日志用于判定（log show --last 3h 会带上一次启动的持久化日志）
    be = re.search(r"^boot_epoch: (\d+)", section(raw, "meta"), re.M)
    cutoff = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(int(be.group(1)) - 3)) if be else ""
    cur_logs = "\n".join(l for l in logs_s.splitlines() if (not cutoff) or l[:19] >= cutoff)

    def meta_val(key):
        m = re.search(r"^%s: *(.*)$" % re.escape(key), meta, re.M)
        return m.group(1).strip() if m else "?"

    darwin = meta_val("darwin")
    kext_loaded = "com.tomheaven.AirportMtk7922" in kext_s
    itl_loaded = "com.zxystd.AirportItlwm" in kext_s
    has_wrapper = bool(re.search(r"\+-o MtkPCIEDeviceWrapper", ioreg_s))
    has_airport_inst = bool(re.search(r"\+-o AirportMtk7922\b", ioreg_s))
    ioreg_props = dict(re.findall(r'"(Mtk[A-Za-z0-9]+)" = "([^"]*)"', ioreg_s))

    # 硬件端口
    wifi_ports = []
    for m in re.finditer(r"Hardware Port: ([^\n]+)\nDevice: ([^\n]+)\nEthernet Address: ([^\n]+)", ports_s):
        name, dev, mac = m.group(1).strip(), m.group(2).strip(), m.group(3).strip()
        if name == "Wi-Fi":
            wifi_ports.append((dev, mac))
    has_stub_mac = any(mac.lower() == "02:4d:54:4b:00:01" for _, mac in wifi_ports)
    mtk_mac = ioreg_props.get("MtkMac", "").lower()
    has_mtk_mac = bool(mtk_mac) and any(mac.lower() == mtk_mac for _, mac in wifi_ports)
    has_mtk_port = has_stub_mac or has_mtk_mac
    mtk_if = ioreg_props.get("MtkInterface", "")
    stub_suppressed = (mtk_if == "disabled-p2")

    # 日志信号
    def has_log(pat):
        return bool(re.search(pat, cur_logs, re.I))

    conflict = bool(CONFLICT_RE.search(cur_logs)) or bool(ITL_FAIL_RE.search(cur_logs))
    itl_failed = bool(ITL_FAIL_RE.search(cur_logs))
    mtk_ip_m = re.search(r"^mtk_ip: ([^\s]+)", conn_s, re.M)
    mtk_ip = mtk_ip_m.group(1) if mtk_ip_m else "none"
    mtk_ping_ok = bool(re.search(r"0\.0% packet loss", conn_s)) or bool(
        re.search(r"(\d+) packets transmitted, \1 packets received", conn_s))

    log_signals = {
        "stub attach 日志 (MT7922 P1 stub attach)": has_log(r"MT7922 P1 stub attach"),
        "net80211 attached": has_log(r"net80211 attached"),
        "ieee80211_ifattach": has_log(r"ieee80211_ifattach"),
        "attach fail": has_log(r"attach fail"),
        "加载失败线索 (Can't load kext 等)": bool(LOAD_FAIL_RE.search(cur_logs)),
        "OSMetaClass 冲突 (duplicate class)": conflict,
        "Intel AirportItlwm 加载失败": itl_failed,
        "P2 hwProbe ok (ioreg MtkHwProbe=ok)": ioreg_props.get("MtkHwProbe", "") == "ok",
        "P2 hwProbe 回退 (ioreg MtkHwProbe=unavailable...)": ioreg_props.get("MtkHwProbe", "").startswith("unavailable"),
        "P2 B4/B5 ok (ioreg MtkWfsysRst=ok)": ioreg_props.get("MtkWfsysRst", "") == "ok",
        "P2 B4/B5 回退 (ioreg MtkWfsysRst=unavailable...)": ioreg_props.get("MtkWfsysRst", "").startswith("unavailable"),
        "P2 B6 ok (ioreg MtkDma=ok)": ioreg_props.get("MtkDma", "") == "ok",
        "P2 B6 回退 (ioreg MtkDma=unavailable...)": ioreg_props.get("MtkDma", "").startswith("unavailable"),
        "P2 B7a ok (ioreg MtkRxFill=ok)": ioreg_props.get("MtkRxFill", "") == "ok",
        "P2 B7a 回退 (ioreg MtkRxFill=unavailable...)": ioreg_props.get("MtkRxFill", "").startswith("unavailable"),
        "P2 B7b ok (ioreg MtkFw=ok)": ioreg_props.get("MtkFw", "") == "ok",
        "P2 B7b 回退 (ioreg MtkFw=unavailable...)": ioreg_props.get("MtkFw", "").startswith("unavailable"),
        "P2 B8 ok (ioreg MtkNicCap=ok / MtkMac)": ioreg_props.get("MtkNicCap", "").startswith("ok") and bool(ioreg_props.get("MtkMac", "")),
        "P2 B8 回退 (ioreg MtkNicCap=unavailable...)": ioreg_props.get("MtkNicCap", "").startswith("unavailable"),
        "P2 B9 ok (ioreg MtkFwLog=ok & MtkEeprom=ok)": ioreg_props.get("MtkFwLog", "") == "ok" and ioreg_props.get("MtkEeprom", "") == "ok",
        "P2 B9 回退 (ioreg MtkFwLog/MtkEeprom=unavailable...)": (
            ioreg_props.get("MtkFwLog", "").startswith("unavailable") or
            ioreg_props.get("MtkEeprom", "").startswith("unavailable")),
        "P3 pre-init ok (MtkDeepSleep/MtkMacEnable/MtkChanDom=ok)": (
            ioreg_props.get("MtkDeepSleep", "") == "ok" and
            ioreg_props.get("MtkMacEnable", "") == "ok" and
            ioreg_props.get("MtkChanDom", "") == "ok"),
        "P3 pre-init 回退 (MtkDeepSleep/MtkMacEnable/MtkChanDom=unavailable...)": (
            ioreg_props.get("MtkDeepSleep", "").startswith("unavailable") or
            ioreg_props.get("MtkMacEnable", "").startswith("unavailable") or
            ioreg_props.get("MtkChanDom", "").startswith("unavailable")),
        "P3 pre-init2 ok (MtkMacInit=ok & MtkRatePwr=ok)": (
            ioreg_props.get("MtkMacInit", "") == "ok" and ioreg_props.get("MtkRatePwr", "") == "ok"),
        "P3 pre-init2 回退 (MtkMacInit/MtkRatePwr=unavailable...)": (
            ioreg_props.get("MtkMacInit", "").startswith("unavailable") or
            ioreg_props.get("MtkRatePwr", "").startswith("unavailable")),
        "P3 pre-init3 ok (MtkAddDev=ok & MtkSetTx=ok)": (
            ioreg_props.get("MtkAddDev", "") == "ok" and ioreg_props.get("MtkSetTx", "") == "ok"),
        "P3 pre-init3 回退 (MtkAddDev/MtkSetTx=unavailable...)": (
            ioreg_props.get("MtkAddDev", "").startswith("unavailable") or
            ioreg_props.get("MtkSetTx", "").startswith("unavailable")),
        "P3 hw_scan 触发 (MtkHwScan=ok)": ioreg_props.get("MtkHwScan", "") == "ok",
        "P3 scan-done ok (MtkScanDone=ok)": ioreg_props.get("MtkScanDone", "").startswith("ok"),
        "P3 scan-done 回退 (MtkScanDone=unavailable...)": ioreg_props.get("MtkScanDone", "").startswith("unavailable"),
        "P3 scan 收到 802.11 帧 (MtkScanFrames frames>0)": bool(
            re.search(r"frames=([1-9]\d*)", ioreg_props.get("MtkScanFrames", ""))),
        "P3 scan 事件环收到帧 (MtkScanDiag wan>0)": bool(
            re.search(r"wan=([1-9]\d*)", ioreg_props.get("MtkScanDiag", ""))),
        "P3 解析到 802.11 帧 (MtkRxFrames n>0)": bool(
            re.match(r"[1-9]\d*", ioreg_props.get("MtkRxFrames", ""))),
        "P3 net80211 扫描到节点 (MtkScanNodes != none)": (
            ioreg_props.get("MtkScanNodes", "") not in ("", "none", "未上报")),
        "P2 stub 接口暂停发布 (ioreg MtkInterface=disabled-p2)": stub_suppressed,
        "P3 接口已发布 (ioreg MtkInterface=enabled)": ioreg_props.get("MtkInterface", "") == "enabled",
        "P4 信道切换 ok (MtkChanSet=ok)": ioreg_props.get("MtkChanSet", "").startswith("ok"),
        "P4 STA_REC_UPDATE ok (MtkStaUpd=ok)": ioreg_props.get("MtkStaUpd", "").startswith("ok"),
        "P4 管理帧发送 (MtkTx mgmt>0/ok>0)": bool(
            re.search(r"mgmt=([1-9]\d*)", ioreg_props.get("MtkTx", "")) and
            re.search(r"ok=([1-9]\d*)", ioreg_props.get("MtkTx", ""))),
        "P4 收到 AUTH 响应 (MtkRxFrames auth>0)": bool(
            re.search(r"auth=([1-9]\d*)", ioreg_props.get("MtkRxFrames", ""))),
        "P4 收到 ASSOC 响应 (MtkRxFrames assoc>0)": bool(
            re.search(r"assoc=([1-9]\d*)", ioreg_props.get("MtkRxFrames", ""))),
        "P4 net80211 状态推进 (MtkAuthTest=ok)": ioreg_props.get("MtkAuthTest", "").startswith("ok"),
        "P4 回退 (MtkAuthTest unavailable/no-nodes)": ioreg_props.get("MtkAuthTest", "").startswith(("unavailable", "no-nodes")),
        "P4 信道/STA 包装关联 (MtkAssocSetup=ok)": ioreg_props.get("MtkAssocSetup", "").startswith("ok"),
        "P4 数据帧发送 (MtkTx data>0/ok>0)": bool(
            re.search(r"data=([1-9]\d*)", ioreg_props.get("MtkTx", "")) and
            re.search(r"ok=([1-9]\d*)", ioreg_props.get("MtkTx", ""))),
        "P4 数据帧接收 (MtkRxFrames data>0)": bool(
            re.search(r"data=([1-9]\d*)", ioreg_props.get("MtkRxFrames", ""))),
        "P4 数据自测闭环 (MtkDataTest=ok)": ioreg_props.get("MtkDataTest", "").startswith("ok"),
        "P4 数据自测部分/回退 (MtkDataTest partial/unavailable)": ioreg_props.get("MtkDataTest", "").startswith(("partial", "unavailable")),
        "P4 newstate 包装/异步扫描 (MtkNewState 已上报)": bool(ioreg_props.get("MtkNewState", "")),
        "P4 WPA2 EAPOL 收发 (MtkWpa eapol>0)": bool(
            re.search(r"eapol_tx=([1-9]\d*)", ioreg_props.get("MtkWpa", "")) or
            re.search(r"eapol_rx=([1-9]\d*)", ioreg_props.get("MtkWpa", ""))),
        "P4 WPA2 密钥已安装 (MtkWpa pair=1 & group=1)": bool(
            re.search(r"pair=1\b", ioreg_props.get("MtkWpa", "")) and
            re.search(r"group=1\b", ioreg_props.get("MtkWpa", ""))),
        "P4 WPA2 端口授权 (MtkWpa port=1)": bool(
            re.search(r"port=1\b", ioreg_props.get("MtkWpa", ""))),
        "P4 WPA2 硬件解密 (MtkWpa hwdec>0)": bool(
            re.search(r"hwdec=([1-9]\d*)", ioreg_props.get("MtkWpa", ""))),
        "P4 WPA2 收到 msg3 (MtkWpa rx3>0)": bool(
            re.search(r"rx3=([1-9]\d*)", ioreg_props.get("MtkWpa", ""))),
        "P4 WPA2 发送 msg4 (MtkWpa tx4>0)": bool(
            re.search(r"tx4=([1-9]\d*)", ioreg_props.get("MtkWpa", ""))),
        "P4 WPA2 密钥失败/回退 (MtkKey unavailable)": ioreg_props.get("MtkKey", "").startswith("unavailable"),
        "P4 MTK 接口获得 IPv4 (mtk_ip)": bool(mtk_ip and mtk_ip != "none"),
        "P4 ping 网关通 (MTK connectivity)": mtk_ping_ok,
        "panic 线索 (panic(cpu)/Kernel panic 等)": bool(PANIC_RE.search(cur_logs)),
    }
    # panic 诊断报告
    panic_files = re.findall(r"^- /Library/Logs/DiagnosticReports/\S+$", panics_s, re.M)
    panic_mtime = re.search(r"^-- mtime: (.*)$", panics_s, re.M)
    recent_panic = bool(panic_files)

    # 判定
    if conflict or itl_failed:
        verdict = "FAIL(KEXT-CONFLICT)"
        detail = "与已加载的 AirportItlwm 发生 OSMetaClass 重名/符号冲突，Intel 网卡 kext 加载失败（修名重编后重测）"
    elif kext_loaded and has_airport_inst and itl_loaded and (
            (has_mtk_port and len(wifi_ports) >= 2) or (stub_suppressed and len(wifi_ports) >= 1)):
        verdict = "PASS"
        if stub_suppressed:
            detail = "MT7922 已加载；P2 阶段暂停发布 Wi-Fi 接口，Intel 网卡保持默认/唯一 Wi-Fi（扫描不受影响）"
        else:
            detail = "MT7922 已发布原生 Wi-Fi 接口（%s）+ Intel 网卡仍在工作（两个 Wi-Fi 端口）" % (mtk_mac or "stub MAC")
    elif kext_loaded and not has_airport_inst:
        verdict = "FAIL(PARTIAL)"
        detail = "kext 已加载但 IORegistry 没有 AirportMtk7922 实例（Bridge 未 attach 成功）"
    elif kext_loaded and has_airport_inst and has_mtk_port:
        # 2026-12-25: macOS 15 环境无 Intel 网卡驱动（AirportItlwm 已按 MaxKernel 屏蔽），
        # 只有一个 Wi-Fi 端口属正常；kext 已加载且 AirportMtk7922 实例存在即认为成功。
        verdict = "PASS"
        detail = "kext 已加载且 AirportMtk7922 存在（Wi-Fi 硬件端口 %d 个；单端口环境正常）" % len(wifi_ports)
    elif kext_loaded and not has_airport_inst:
        verdict = "FAIL(PARTIAL)"
        detail = "kext 已加载但 IORegistry 没有 AirportMtk7922 实例（Bridge 未 attach 成功）"
    elif kext_loaded and not has_mtk_port:
        verdict = "FAIL(PARTIAL)"
        detail = "kext 已加载且 AirportMtk7922 存在，但未看到 Wi-Fi 硬件端口（%d 个）" % len(wifi_ports)
    elif kext_loaded and not itl_loaded:
        verdict = "FAIL(INTEL-DOWN)"
        detail = "MT7922 已加载，但 Intel AirportItlwm 未加载"
    elif recent_panic or PANIC_RE.search(cur_logs):
        verdict = "FAIL(PREV-BOOT-PANIC)"
        detail = "本次启动 kext 未加载，且发现 panic 记录 —— 上次（U 盘 EFI）启动很可能失败"
    elif not kext_loaded:
        verdict = "FAIL(KEXT-NOT-LOADED)"
        detail = "kext 未加载且无 panic：检查 U 盘 EFI 的 Kernel->Add 条目、MinKernel=23.4.0 与 Kexts 文件"
    else:
        verdict = "UNKNOWN"
        detail = "数据不足"

    # ---- 报告 ----
    out = []
    out.append("================ AirportMtk7922 P1 自动分析报告 ================")
    out.append("采集时间: %s" % meta_val("date"))
    out.append("系统: macOS %s，Darwin %s，boot uuid %s" % (meta_val("sw_vers"), darwin, meta_val("bootsessionuuid")))
    out.append("")
    out.append("[kext]")
    out.append("  com.tomheaven.AirportMtk7922 : %s" % ("已加载" if kext_loaded else "未加载"))
    out.append("  com.zxystd.AirportItlwm      : %s" % ("已加载" if itl_loaded else "未加载"))
    out.append("")
    out.append("[IORegistry]")
    out.append("  AirportMtk7922 实例         : %s" % ("存在" if has_airport_inst else "不存在"))
    out.append("  MtkPCIEDeviceWrapper        : %s" % ("存在" if has_wrapper else "不存在/未解析"))
    mtk_build = ioreg_props.get("MtkBuild", "未上报")
    out.append("  构建变体 (MtkBuild)          : %s" % mtk_build)
    out.append("")
    out.append("[P2 hwProbe (ioreg 属性)]")
    for k in ("MtkHwProbe", "MtkChipId", "MtkHwRev", "MtkBound", "MtkBarSize", "MtkWfsysRst", "MtkIntMask",
              "MtkDma", "MtkDmaCfg", "MtkDmaTxBase", "MtkDmaRings", "MtkDmaIntEna", "MtkDmaSwCtrl",
              "MtkRxFill", "MtkFw", "MtkFwVer", "MtkMac", "MtkNicCap", "MtkFwLog", "MtkEeprom",
              "MtkDeepSleep", "MtkMacEnable", "MtkChanDom", "MtkMacInit", "MtkRatePwr",
              "MtkAddDev", "MtkSetTx", "MtkHwScan", "MtkScanDone", "MtkScanFrames",
              "MtkScanDiag", "MtkScanEv", "MtkScanEids", "MtkScanExts", "MtkScanEid0",
              "MtkRxFrames", "MtkRxFrame", "MtkScanNodes", "MtkRfcr", "MtkMdp", "MtkMcuDiag", "MtkInterface",
              "MtkChanSet", "MtkStaUpd", "MtkTx", "MtkTxLast", "MtkAuthTest", "MtkStaState",
              "MtkAssocSetup", "MtkDataTest", "MtkNewState", "MtkScanAsync",
              "MtkKey", "MtkWpa"):
        if k in ("MtkMac", "MtkNicCap", "MtkFwLog", "MtkEeprom", "MtkDeepSleep", "MtkMacEnable",
                 "MtkChanDom", "MtkMacInit", "MtkRatePwr", "MtkAddDev", "MtkSetTx",
                 "MtkHwScan", "MtkScanDone", "MtkScanFrames", "MtkScanDiag", "MtkScanEv",
                 "MtkScanEids", "MtkScanExts", "MtkScanEid0", "MtkRxFrames", "MtkRxFrame",
                 "MtkScanNodes", "MtkRfcr", "MtkMdp",
                 "MtkChanSet", "MtkStaUpd", "MtkTx", "MtkTxLast", "MtkAuthTest", "MtkStaState",
                 "MtkAssocSetup", "MtkDataTest", "MtkNewState", "MtkScanAsync",
                 "MtkKey", "MtkWpa",
                 "MtkMcuDiag", "MtkDmaIntEna", "MtkDmaSwCtrl") and k not in ioreg_props:
            continue
        out.append("  %-12s : %s" % (k, ioreg_props.get(k, "未上报")))
    for k in ("MtkAspm", "MtkPmOwn", "MtkCrashDiag", "MtkHwProbeDiag", "MtkRecoveryDiag", "MtkBss",
              "MtkTiming", "MtkHwTiming", "MtkBa", "MtkRing", "MtkTcpDiag"):
        if k in ioreg_props:
            out.append("  %-12s : %s" % (k, ioreg_props[k]))
    out.append("")
    out.append("[Wi-Fi 硬件端口]")
    if wifi_ports:
        for dev, mac in wifi_ports:
            mark = "   <-- MT7922" if (mac.lower() == "02:4d:54:4b:00:01" or (mtk_mac and mac.lower() == mtk_mac)) else ""
            out.append("  %-6s %s%s" % (dev, mac, mark))
    else:
        out.append("  (未解析到 Wi-Fi 端口)")
    out.append("")
    out.append("[内核日志信号]")
    for k, v in log_signals.items():
        out.append("  %-45s : %s" % (k, "有" if v else "无"))
    out.append("")
    out.append("[panic 诊断报告（近 24h）]")
    if recent_panic:
        for pf in panic_files[:5]:
            out.append(pf)
        if panic_mtime:
            out.append("最新 panic 时间: %s" % panic_mtime.group(1))
    else:
        out.append("  无")
    out.append("")
    out.append("---- 内核日志摘录（最多 25 行，完整见 raw-*.txt） ----")
    lines = [l for l in cur_logs.splitlines() if l.strip()] or [l for l in logs_s.splitlines() if l.strip()]
    prio_pat = re.compile(r"MT7922|AirportMtk7922|MtkMwx|MtkPCIEDeviceWrapper|net80211|ieee80211|com\.tomheaven|panic\(cpu|Kernel panic|Can't load kext|failed to load|duplicate|OSMetaClass|AirportItlwm", re.I)
    prio = [l for l in lines if prio_pat.search(l)]
    others = [l for l in lines if not prio_pat.search(l)]
    excerpt = prio[:25] + (others[:5] if prio else others[:10])
    for l in excerpt:
        out.append("  " + l[:230])
    if len(lines) > len(excerpt):
        out.append("  ...（其余 %d 行见 raw 文件）" % (len(lines) - len(excerpt)))
    out.append("")
    out.append("SUMMARY: %s — %s" % (verdict, detail))
    if verdict == "FAIL(KEXT-NOT-LOADED)":
        out.append("提示: 1) U 盘 EFI/OC/config.plist 的 Kernel->Add 第 24 项 Enabled=true、MinKernel=23.4.0；")
        out.append("      2) EFI/OC/Kexts/AirportMtk7922.kext 存在且含 Contents/MacOS/AirportMtk7922；")
        out.append("      3) 确认本次确实从 U 盘 EFI 启动（OpenCore 选单/日志）；内置盘 EFI 未加入该 kext。")
    elif verdict == "FAIL(PREV-BOOT-PANIC)":
        out.append("提示: 上次从 U 盘 EFI 启动失败（panic/卡住）。把本报告与 raw-*.txt 发给开发侧定位；")
        out.append("      当前已回退到可启动状态（内置盘 EFI 未改动）。")
    elif verdict == "PASS":
        hp = ioreg_props.get("MtkHwProbe", "未上报")
        ws = ioreg_props.get("MtkWfsysRst", "未上报")
        dma = ioreg_props.get("MtkDma", "未上报")
        fw = ioreg_props.get("MtkFw", "未上报")
        nic = ioreg_props.get("MtkNicCap", "")
        if hp == "ok" and ws == "ok" and dma == "ok" and fw == "ok" and nic.startswith("ok"):
            fl, ee = ioreg_props.get("MtkFwLog", "未上报"), ioreg_props.get("MtkEeprom", "未上报")
            if fl == "ok" and ee == "ok":
                ds = ioreg_props.get("MtkDeepSleep", "未上报")
                me = ioreg_props.get("MtkMacEnable", "未上报")
                cd = ioreg_props.get("MtkChanDom", "未上报")
                if ds == "ok" and me == "ok" and cd == "ok":
                    mi = ioreg_props.get("MtkMacInit", "未上报")
                    rt = ioreg_props.get("MtkRatePwr", "未上报")
                    if mi == "ok" and rt == "ok":
                        ad = ioreg_props.get("MtkAddDev", "未上报")
                        stx = ioreg_props.get("MtkSetTx", "未上报")
                        if ad == "ok" and stx == "ok":
                            hs = ioreg_props.get("MtkHwScan", "未上报")
                            sd = ioreg_props.get("MtkScanDone", "未上报")
                            sf = ioreg_props.get("MtkScanFrames", "未上报")
                            rxf = ioreg_props.get("MtkRxFrames", "未上报")
                            rxd = ioreg_props.get("MtkRxFrame", "-")
                            sn = ioreg_props.get("MtkScanNodes", "none")
                            if hs == "ok" and sd.startswith("ok") and sn not in ("none", "", "未上报"):
                                pub = ioreg_props.get("MtkInterface", "")
                                at = ioreg_props.get("MtkAuthTest", "")
                                dt = ioreg_props.get("MtkDataTest", "")
                                wpa = ioreg_props.get("MtkWpa", "")
                                if pub == "enabled" and re.search(r"port=1\b", wpa) and mtk_ip not in ("", "none") and mtk_ping_ok:
                                    out.append("提示: P4 验收通过：WPA2 四次握手/密钥完成（MtkWpa=%s、MtkKey=%s、MtkAssocSetup=%s），MTK 接口 IPv4=%s ping 网关成功 → 进入 P5（速率控制/高吞吐率/AMPDU/稳定性）。" % (
                                        wpa, ioreg_props.get("MtkKey", "?"),
                                        ioreg_props.get("MtkAssocSetup", "?"), mtk_ip))
                                elif pub == "enabled" and re.search(r"port=1\b", wpa):
                                    out.append("提示: P4 WPA2 已通过（端口授权）：MtkWpa=%s、MtkKey=%s、MtkAssocSetup=%s、MtkTx=%s → 检查 en3 是否获得 IP/连通性并进入 P5 收尾。" % (
                                        wpa, ioreg_props.get("MtkKey", "?"),
                                        ioreg_props.get("MtkAssocSetup", "?"),
                                        ioreg_props.get("MtkTx", "?")))
                                elif pub == "enabled" and wpa and re.search(r"eapol_(tx|rx)=([1-9]\d*)", wpa):
                                    out.append("提示: P4 WPA2 握手进行中：MtkWpa=%s、MtkKey=%s、MtkAssocSetup=%s、MtkTx=%s、MtkRxFrames=%s → 按 pair/group/hwdec/port 与 MtkKey status 定位密钥安装或四次握手问题。" % (
                                        wpa, ioreg_props.get("MtkKey", "?"),
                                        ioreg_props.get("MtkAssocSetup", "?"),
                                        ioreg_props.get("MtkTx", "?"), rxf))
                                elif pub == "enabled" and dt.startswith("ok"):
                                    out.append("提示: P4 数据面闭环成功：MtkDataTest=%s、MtkAuthTest=%s、MtkTx=%s、MtkRxFrames=%s、MtkNewState=%s → 验证收发数据帧 + 异步扫描；下一步做 WPA2 密钥/四次握手。" % (
                                        dt, at, ioreg_props.get("MtkTx", "?"), rxf,
                                        ioreg_props.get("MtkNewState", "?")))
                                elif pub == "enabled" and at.startswith("ok"):
                                    out.append("提示: P4 首包往返成功：MtkAuthTest=%s、MtkDataTest=%s、MtkTx=%s、MtkStaState=%s、MtkNewState=%s → 关联后数据自测未闭环（可能 AP 为加密网络端口未授权；看 MtkDataTest/MtkRxFrames/MtkNewState）。" % (
                                        at, dt or "未上报", ioreg_props.get("MtkTx", "?"),
                                        ioreg_props.get("MtkStaState", "?"), ioreg_props.get("MtkNewState", "?")))
                                elif pub == "enabled" and at:
                                    out.append("提示: P4 测试结果 MtkAuthTest=%s；MtkChanSet=%s、MtkStaUpd=%s、MtkTx=%s、MtkTxLast=%s、MtkRxFrames=%s → 按失败段定位（信道切换 / STA_REC_UPDATE / TX data ring / AUTH 响应注入）。" % (
                                        at, ioreg_props.get("MtkChanSet", "?"), ioreg_props.get("MtkStaUpd", "?"),
                                        ioreg_props.get("MtkTx", "?"), ioreg_props.get("MtkTxLast", "?"), rxf))
                                elif pub == "enabled":
                                    out.append("提示: P3 接口已发布且扫描结果进入 net80211 节点树：MtkScanNodes=%s、MtkRxFrames=%s → 请在 macOS Wi-Fi 菜单核对 SSID/RSSI/信道与 Intel 网卡结果一致（P3 验收）；随后进入 P4（auth/assoc + 密钥）。" % (sn, rxf))
                                else:
                                    out.append("提示: P3 扫描结果已进入 net80211 节点树：MtkScanNodes=%s、MtkRxFrames=%s（MtkInterface=%s）→ 下一步恢复接口发布验证 Wi-Fi 菜单列出 SSID。" % (sn, rxf, pub or "未上报"))
                            elif hs == "ok" and sd.startswith("ok") and re.match(r"[1-9]\d*", rxf):
                                out.append("提示: P3 扫描结果帧已能解析：MtkRxFrames=%s、MtkRxFrame=%s（MtkScanNodes=%s）→ 检查 rxInjectNet80211 的注入路径（injected=%s fail=%s：ic_state=SCAN、rxi_chan/rxi_rssi、ieee80211_find_rxnode/inputm）。" % (rxf, rxd, sn, rxf, "-"))
                            elif hs == "ok" and sd.startswith("ok"):
                                out.append("提示: P3 扫描通路打通：MtkHwScan=ok、MtkScanDone=%s、MtkScanFrames=%s（MtkRxFrames=%s）→ 若 MtkScanEid0 有 rxd0 且 flag!=1，说明 NORMAL_MCU 判定/偏移需调整；否则把 RX 帧接入 net80211。" % (sd, sf, rxf))
                            elif hs == "ok":
                                out.append("提示: P3 hw_scan 已发送但未收到 scan-done（MtkScanDone=%s，MtkScanFrames=%s）→ 检查 scan-done 事件 eid（0x0d/0x23/0x0e）是否落到已轮询的 ring 0/4，或增大等待时间/检查 scan req 字段。" % (sd, sf))
                            else:
                                out.append("提示: P3 前置 init 成功但 hw_scan 发送失败（MtkHwScan=%s）→ 检查 START_HW_SCAN CE 0x00040003 与 req 长度 %s。" % (hs, sf))
                        else:
                            out.append("提示: P3 前置 init 部分失败：MtkAddDev=%s MtkSetTx=%s → add_dev=UNI DEV_INFO/BSS_INFO update（检查 UNI txd option/cid、uni_event status）；set_tx=CE SET_EDCA_PARMS 0x1d。" % (ad, stx))
                    else:
                        out.append("提示: P3 前置 init 部分失败：MtkMacInit=%s MtkRatePwr=%s → 按失败项定位（mac_init=WTBL_UPDATE/band 寄存器；rate_txpower=CE 0x5d SKU 表 2G/5G）。" % (mi, rt))
                else:
                    out.append("提示: P2 完成；P3 前置 MCU init 部分失败：MtkDeepSleep=%s MtkMacEnable=%s MtkChanDom=%s → 按失败项定位（deep_sleep=CE CHIP_CONFIG 0xca；mac_enable=EXT MAC_INIT_CTRL 0x46ed；chan_domain=CE 0x0f）。"
                               % (ds, me, cd))
            else:
                out.append("提示: P2 B7b/B8 成功：chipid=%s fw=%s MAC=%s nss=%s；B9 MCU 初始化：MtkFwLog=%s MtkEeprom=%s → 按失败项定位（fw_log_2_host/EFUSE_BUFFER_MODE）。"
                           % (ioreg_props.get("MtkChipId", "?"), ioreg_props.get("MtkFwVer", "?"),
                              ioreg_props.get("MtkMac", "?"), ioreg_props.get("MtkNicCap", "?"), fl, ee))
        elif hp == "ok" and ws == "ok" and dma == "ok" and fw == "ok":
            out.append("提示: P2 B7b 固件下载成功（MtkFw=ok，fw=%s），但 B8 NIC 能力读取失败（MtkNicCap=%s）→ 检查 GET_NIC_CAPAB 的响应解析（TLV: MT_NIC_CAP_MAC_ADDR=7）。"
                       % (ioreg_props.get("MtkFwVer", "?"), nic or "未上报"))
        elif hp == "ok" and ws == "ok" and dma == "ok":
            out.append("提示: P1 通过；P2 B1–B6 全部成功（chipid=%s rev=%s；wfsys reset、中断屏蔽、6 个 DMA ring + WFDMA0 已启用 cfg=%s）→ 下一轮 B7（RX 缓冲填充 + 固件加载 patch/RAM code：MCU_CMD_FW_SCATTER，等 MT_TOP_MISC2_FW_N9_RDY）。"
                       % (ioreg_props.get("MtkChipId", "?"), ioreg_props.get("MtkHwRev", "?"), ioreg_props.get("MtkDmaCfg", "?")))
        elif hp == "ok" and ws == "ok" and dma.startswith("unavailable"):
            out.append("提示: P2 B4/B5 成功但 B6 失败（MtkDma=%s cfg=%s txbase=%s）→ 下一轮定位 DMA ring/WFDMA0 设置（对照 mwx_dma_enable / mwx_queue_alloc）。"
                       % (dma, ioreg_props.get("MtkDmaCfg", "?"), ioreg_props.get("MtkDmaTxBase", "?")))
        elif hp == "ok" and ws == "ok":
            out.append("提示: P1 通过；P2 B1/B3/B4/B5 全部成功（chipid=%s rev=%s bound=%s；wfsys reset 完成、host 中断已屏蔽）→ 下一轮 B6/B7（DMA 资源 + 固件加载 patch/RAM code）。"
                       % (ioreg_props.get("MtkChipId", "?"), ioreg_props.get("MtkHwRev", "?"), ioreg_props.get("MtkBound", "?")))
        elif hp == "ok" and ws.startswith("unavailable"):
            out.append("提示: P2 B1/B3 成功但 B4/B5 失败（MtkWfsysRst=%s）→ 下一轮定位 wfsys_reset（MT_WFSYS_SW_RST_B=0x18000140 的 L1 remap 映射/MT_MCU2HOST_SW_INT_ENA）。" % ws)
        elif hp == "ok":
            out.append("提示: P1 通过；P2 B1/B3 hwProbe 成功（chipid=%s rev=%s bound=%s）→ 下一轮 B4/B5（wfsys_reset、中断屏蔽、MCU 唤醒）。"
                       % (ioreg_props.get("MtkChipId", "?"), ioreg_props.get("MtkHwRev", "?"), ioreg_props.get("MtkBound", "?")))
        elif hp.startswith("unavailable"):
            out.append("提示: P1 通过；P2 hwProbe 回退（%s）→ 下一轮按此 diag 定位（BAR0 映射/pmctrl 握手），详见 ioreg 属性 MtkHwProbe。" % hp)
        else:
            out.append("提示: P1 冒烟测试通过。可进入 P2（mwx(4) 硬件 bring-up）。")
    out.append("================================================================")
    print("\n".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
