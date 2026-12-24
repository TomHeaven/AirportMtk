#!/usr/bin/env python3
"""AirportMtk7922 双 Wi-Fi 下载速率基准（MTK en3 vs Intel en2）。

安全约束（内置，故意不做并发/长时压测）：
  - 单流下载，每次 curl 超时硬上限 4s（默认 3s）；
  - 两个接口交替顺序（奇偶轮反向），避免只测到同一时段的网络波动；
  - 每次下载前后用绑定接口 ping 网关探活；任一接口网关不通立即中止并报错；
  - 仅写 /dev/null，不落盘大文件；仅只读 ioreg 采集 Mtk* 诊断属性。

用法:
  python3 -I tools/wifi_bench.py [--runs 3] [--secs 3] [--interfaces en2,en3]
                                 [--ref en2] [--target en3] [--gateway 10.67.1.1]
                                 [--url https://mirrors.huaweicloud.com/ubuntu/ls-lR.gz]
                                 [--out .tmp/bench] [--label 说明] [--no-diag]

输出:
  - 终端表格：每轮各接口 MB/s、Mbps、字节数；汇总 均值/中位数/min/max 与 target/ref 比值；
  - 日志: <out>/bench-<ts>.txt 和 <out>/bench-<ts>.json（en3 侧附 Mtk* 诊断快照）。
退出码: 0 成功；1 网关探活失败/网络异常中止；2 参数错误。
"""
import argparse
import datetime
import json
import os
import re
import subprocess
import sys
import time

MAX_SECS = 4.0
DEFAULT_URL = "https://mirrors.huaweicloud.com/ubuntu/ls-lR.gz"
DEFAULT_OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), ".tmp", "bench")
MTK_DIAG_KEYS = ("MtkStaState", "MtkBss", "MtkBa", "MtkRing", "MtkTiming", "MtkTcpDiag", "MtkWpa")


def now_str():
    return datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")


def wait_gateway(iface, gateway, max_wait_s=12.0, wait_s=2.0):
    """链接探活：网关可达返回 (True, rtt_ms, waited_s)；最多等 max_wait_s。

    兼容 AP 漫游/重关联（实测 mesh 节点切换会有数秒不可达）与下载后 AP
    bufferbloat（ICMP 往返可达数秒）：短暂失败会重试，超过 max_wait_s 才判异常。
    """
    t0 = time.time()
    ok, rtt = ping_gateway(iface, gateway, tries=1)
    while not ok and (time.time() - t0) < max_wait_s:
        time.sleep(wait_s)
        ok, rtt = ping_gateway(iface, gateway, tries=1)
    return ok, rtt, time.time() - t0


def ping_gateway(iface, gateway, tries=2):
    """绑定接口 ping 网关，返回 (ok, rtt_ms_or_None)。

    下载后 AP 可能存在 bufferbloat（实测 ICMP 往返峰值 ~1.6s），单次 1.5s 超时
    会误判为链路断开；因此用 3s 等待并最多重试 tries 次。
    """
    rtt = None
    for _ in range(tries):
        try:
            p = subprocess.run(
                ["ping", "-b", iface, "-c", "1", "-W", "3000", gateway],
                capture_output=True, text=True, timeout=6,
            )
        except Exception:
            continue
        if p.returncode == 0:
            m = re.search(r"time=([0-9.]+)\s*ms", p.stdout)
            rtt = float(m.group(1)) if m else rtt
            return True, rtt
    return False, rtt


def read_ioreg_props(keys):
    """只读采集 AirportMtk7922 的 Mtk* 字符串属性。"""
    try:
        p = subprocess.run(
            ["ioreg", "-r", "-n", "AirportMtk7922", "-l", "-w", "0"],
            capture_output=True, text=True, timeout=5,
        )
    except Exception:
        return {}
    out = p.stdout or ""
    res = {}
    for k in keys:
        m = re.search(r'"%s" = "([^"]*)"' % re.escape(k), out)
        if m:
            res[k] = m.group(1)
    return res


def if_bytes(iface):
    """读取接口累计字节 (rx, tx)；失败返回 None。"""
    try:
        p = subprocess.run(["netstat", "-I", iface, "-b", "-n"], capture_output=True, text=True, timeout=4)
    except Exception:
        return None
    for ln in (p.stdout or "").splitlines():
        if ln.startswith(iface) and "<Link#" in ln:
            f = ln.split()
            try:
                return int(f[6]), int(f[9])  # Ibytes, Obytes
            except (IndexError, ValueError):
                return None
    return None


def sample_noise(ifaces, dur=1.0):
    """空闲背景流量采样（用于标记 screen sharing/后台传输等环境干扰）。"""
    a = {i: if_bytes(i) for i in ifaces}
    time.sleep(dur)
    b = {i: if_bytes(i) for i in ifaces}
    out = {}
    for i in ifaces:
        if a.get(i) and b.get(i):
            drx, dtx = b[i][0] - a[i][0], b[i][1] - a[i][1]
            out[i] = {"rx_Bps": int(drx / dur), "tx_Bps": int(dtx / dur),
                      "total_Bps": int((drx + dtx) / dur)}
    return out


def parse_tcpdiag_rx(s):
    """从 MtkTcpDiag 提取关键计数: rx data/bytes/dup/gap, tx acks。"""
    if not s:
        return {}
    d = {}
    m = re.search(r"rx\[tcp=(\d+) data=(\d+) bytes=(\d+)", s)
    if m:
        d["rx_tcp"], d["rx_data"], d["rx_bytes"] = map(int, m.groups())
    m = re.search(r"gap=(\d+)", s)
    if m:
        d["rx_gap"] = int(m.group(1))
    m = re.search(r" dup=(\d+)", s)
    if m:
        d["rx_dup"] = int(m.group(1))
    m = re.search(r"tx\[tcp=(\d+) data=(\d+) bytes=(\d+) acks=(\d+)", s)
    if m:
        d["tx_tcp"], d["tx_data"], d["tx_bytes"], d["tx_acks"] = map(int, m.groups())
    return d


def dl_once(iface, url, secs):
    """单流短时下载。返回 dict(bytes, speed_bps, time_total, http_code, rc)。"""
    fmt = "%{size_download} %{speed_download} %{time_total} %{http_code}"
    try:
        p = subprocess.run(
            ["curl", "--interface", iface, "--max-time", str(secs), "-o", "/dev/null",
             "-s", "-w", fmt, url],
            capture_output=True, text=True, timeout=secs + 3,
        )
        rc = p.returncode
        raw = (p.stdout or "").strip()
    except subprocess.TimeoutExpired:
        return {"bytes": 0, "speed_bps": 0.0, "time_total": secs, "http_code": 0, "rc": -9, "error": "curl-timeout"}
    except Exception as e:
        return {"bytes": 0, "speed_bps": 0.0, "time_total": 0.0, "http_code": 0, "rc": -1, "error": str(e)}
    parts = raw.split()
    if len(parts) < 4:
        return {"bytes": 0, "speed_bps": 0.0, "time_total": 0.0, "http_code": 0, "rc": rc, "error": "no-stats"}
    try:
        nb = int(float(parts[0]))
        sp = float(parts[1])
        tt = float(parts[2])
        code = int(float(parts[3])) if parts[3].isdigit() else int(float(parts[3] or 0))
    except ValueError:
        return {"bytes": 0, "speed_bps": 0.0, "time_total": 0.0, "http_code": 0, "rc": rc, "error": "parse"}
    d = {"bytes": nb, "speed_bps": sp, "time_total": tt, "http_code": code, "rc": rc}
    if rc not in (0, 28):  # 28 = --max-time 正常截断
        d["error"] = "curl-rc=%d" % rc
    return d


def stats(vals):
    if not vals:
        return None
    vs = sorted(vals)
    n = len(vs)
    med = vs[n // 2] if n % 2 else (vs[n // 2 - 1] + vs[n // 2]) / 2.0
    return {
        "n": n, "mean": sum(vs) / n, "median": med,
        "min": vs[0], "max": vs[-1],
    }


def mbps(mb_s):
    return mb_s * 8.0


def main():
    ap = argparse.ArgumentParser(description="双 Wi-Fi 下载速率基准（单流、短时、交替）")
    ap.add_argument("--interfaces", default="en2,en3", help="参与测试的接口，逗号分隔（默认 en2,en3）")
    ap.add_argument("--ref", default="en2", help="参考接口（Intel，默认 en2）")
    ap.add_argument("--target", default="en3", help="目标接口（MTK，默认 en3）")
    ap.add_argument("--url", default=DEFAULT_URL, help="下载 URL")
    ap.add_argument("--secs", type=float, default=3.0, help="每次下载最长秒数（硬上限 4s）")
    ap.add_argument("--runs", type=int, default=3, help="每个接口重复次数")
    ap.add_argument("--gateway", default="10.67.1.1", help="网关（探活用）")
    ap.add_argument("--out", default=DEFAULT_OUT, help="日志输出目录")
    ap.add_argument("--label", default="", help="本次实验标签（写入日志）")
    ap.add_argument("--no-diag", action="store_true", help="不采集 Mtk* 诊断快照")
    ap.add_argument("--max-wait", type=float, default=12.0, help="探活失败时等待/重试上限秒数（默认 12）")
    args = ap.parse_args()

    ifaces = [x.strip() for x in args.interfaces.split(",") if x.strip()]
    if len(ifaces) < 2:
        print("wifi_bench: 需要至少两个接口", file=sys.stderr)
        return 2
    if args.runs < 1 or args.runs > 10:
        print("wifi_bench: --runs 需在 1..10", file=sys.stderr)
        return 2
    if args.secs <= 0 or args.secs > MAX_SECS:
        print("wifi_bench: --secs 需在 (0, %.1f]（安全上限）" % MAX_SECS, file=sys.stderr)
        return 2
    for k in ("ref", "target"):
        v = getattr(args, k)
        if v not in ifaces:
            print("wifi_bench: --%s %s 不在 interfaces 中" % (k, v), file=sys.stderr)
            return 2

    os.makedirs(args.out, exist_ok=True)
    ts = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    log_path = os.path.join(args.out, "bench-%s.txt" % ts)
    json_path = os.path.join(args.out, "bench-%s.json" % ts)
    lines = []

    def emit(s=""):
        print(s)
        lines.append(s)

    emit("==== WiFi Bench %s ====" % ts)
    emit("time: %s  label: %s" % (now_str(), args.label or "-"))
    emit("interfaces: %s  ref=%s target=%s  url=%s" % (",".join(ifaces), args.ref, args.target, args.url))
    emit("secs=%.1f (max %.1f)  runs=%d  gateway=%s  mode=sequential-single-stream-alternating"
         % (args.secs, MAX_SECS, args.runs, args.gateway))
    emit("")

    # 背景流量采样：用户态屏幕共享/同步等会显著扰动结果，只警告不中止
    noise = sample_noise(ifaces, 1.0)
    if noise:
        parts = []
        busy = []
        for ifc in ifaces:
            n = noise.get(ifc)
            if n:
                parts.append("%s rx=%dKB/s tx=%dKB/s" % (ifc, n["rx_Bps"] // 1024, n["tx_Bps"] // 1024))
                if n["total_Bps"] > 150 * 1024:
                    busy.append(ifc)
        emit("noise precheck: %s" % " | ".join(parts))
        if busy:
            emit("WARN: 背景流量较大（%s），结果可能受环境干扰；建议空闲时复测" % ",".join(busy))
    emit("")

    # 预检：所有接口绑定网关 ping 必须通（安全门；允许短暂漫游/缓存等待）
    pre = {}
    for ifc in ifaces:
        ok, rtt, waited = wait_gateway(ifc, args.gateway, args.max_wait)
        pre[ifc] = {"ok": ok, "rtt_ms": rtt, "waited_s": round(waited, 2)}
        emit("precheck ping %-4s -> %-12s : %s%s%s" % (
            ifc, args.gateway, "OK" if ok else "FAIL",
            (" rtt=%.1fms" % rtt) if rtt is not None else "",
            (" (waited %.1fs)" % waited) if waited > 0.5 else ""))
    if not all(v["ok"] for v in pre.values()):
        emit("ABORT: 预检网关不通，按安全约束停止测试")
        with open(log_path, "w") as f:
            f.write("\n".join(lines) + "\n")
        return 1
    emit("")

    records = []
    diag_snaps = []
    aborted = False
    for r in range(args.runs):
        order = ifaces if (r % 2 == 0) else list(reversed(ifaces))
        for ifc in order:
            # 下载前探活（允许短暂漫游/重关联恢复）
            ok, rtt_pre, wait_pre = wait_gateway(ifc, args.gateway, args.max_wait)
            if not ok:
                emit("ABORT: run %d 前 ping %s 网关不通（等待 %.1fs 仍失败）" % (r + 1, ifc, wait_pre))
                aborted = True
                break
            if wait_pre > 0.5:
                emit("note: run %d 前 %s 链路短暂不可达，等待 %.1fs 后恢复" % (r + 1, ifc, wait_pre))

            snap_pre = None
            if not args.no_diag and ifc == args.target:
                snap_pre = read_ioreg_props(MTK_DIAG_KEYS)

            res = dl_once(ifc, args.url, args.secs)

            snap_post = None
            if not args.no_diag and ifc == args.target:
                snap_post = read_ioreg_props(MTK_DIAG_KEYS)

            # 下载后探活（AP bufferbloat 可让 ICMP 延迟数秒；最多等 max_wait）
            ok2, rtt_post, wait_post = wait_gateway(ifc, args.gateway, args.max_wait)
            if not ok2:
                emit("ABORT: run %d 后 ping %s 网关不通（等待 %.1fs 仍失败，下载中连接异常）" % (r + 1, ifc, wait_post))
                aborted = True
            elif wait_post > 0.5:
                emit("note: run %d 后 %s ping 首次成功耗时 %.1fs（AP bufferbloat/排队）" % (r + 1, ifc, wait_post))

            mb_s = res["bytes"] / 1e6 / max(res["time_total"], 0.001) if res.get("time_total") else 0.0
            # 优先用 curl 自身 speed_download（字节/秒）
            if res.get("speed_bps", 0) > 0:
                mb_s = res["speed_bps"] / 1e6
            rec = {
                "run": r + 1, "order": order, "iface": ifc,
                "bytes": res["bytes"], "time_total": res["time_total"],
                "http_code": res.get("http_code", 0), "curl_rc": res.get("rc", 0),
                "error": res.get("error", ""),
                "mb_s": mb_s, "mbps": mbps(mb_s),
                "ping_pre_ms": rtt_pre, "ping_post_ms": rtt_post,
            }
            diag_delta = {}
            if snap_pre is not None and snap_post is not None:
                a = parse_tcpdiag_rx(snap_pre.get("MtkTcpDiag", ""))
                b = parse_tcpdiag_rx(snap_post.get("MtkTcpDiag", ""))
                for k in b:
                    if k in a:
                        diag_delta[k] = b[k] - a[k]
                mb_pre = re.search(r"bssid=([0-9a-f:]{17}).*?cf1=(\d+)", snap_pre.get("MtkBss", ""))
                mb_post = re.search(r"bssid=([0-9a-f:]{17}).*?cf1=(\d+)", snap_post.get("MtkBss", ""))
                if mb_pre:
                    rec["mtk_bssid_pre"], rec["mtk_cf1_pre"] = mb_pre.group(1), int(mb_pre.group(2))
                if mb_post:
                    rec["mtk_bssid_post"], rec["mtk_cf1_post"] = mb_post.group(1), int(mb_post.group(2))
                snap = {"run": r + 1, "pre": snap_pre, "post": snap_post, "delta": diag_delta}
                diag_snaps.append(snap)
                rec["mtk_delta"] = diag_delta
            records.append(rec)
            emit("run %d  %-4s  %8.2f MB/s  %7.1f Mbps  bytes=%-9d t=%.2fs  http=%s rc=%s  ping_pre=%s ping_post=%s%s%s" % (
                r + 1, ifc, mb_s, mbps(mb_s), res["bytes"], res["time_total"],
                res.get("http_code", 0), res.get("rc", 0),
                ("%.1fms" % rtt_pre) if rtt_pre is not None else "-",
                ("%.1fms" % rtt_post) if rtt_post is not None else "-",
                ("  " + res["error"]) if res.get("error") else "",
                ("  bssid=%s cf1=%s" % (rec.get("mtk_bssid_post", rec.get("mtk_bssid_pre", "-")),
                                        rec.get("mtk_cf1_post", rec.get("mtk_cf1_pre", "-")))) if ("mtk_bssid_pre" in rec or "mtk_bssid_post" in rec) else ""))
            if diag_delta:
                emit("        Mtk delta: %s" % " ".join("%s=%+d" % (k, v) for k, v in diag_delta.items()))
        if aborted:
            break

    emit("")
    summary = {}
    for ifc in ifaces:
        vals = [x["mb_s"] for x in records if x["iface"] == ifc and not x.get("error")]
        st = stats(vals)
        summary[ifc] = st
        if st:
            emit("%-4s n=%d  mean=%.2f  median=%.2f  min=%.2f  max=%.2f MB/s   (median %.1f Mbps)" % (
                ifc, st["n"], st["mean"], st["median"], st["min"], st["max"], mbps(st["median"])))
        else:
            emit("%-4s n=0 (无有效样本)" % ifc)

    sr = summary.get(args.ref)
    stt = summary.get(args.target)
    ratio_med = ratio_mean = None
    if sr and stt:
        ratio_med = stt["median"] / sr["median"] if sr["median"] > 0 else None
        ratio_mean = stt["mean"] / sr["mean"] if sr["mean"] > 0 else None
        emit("")
        emit("RATIO target(%s)/ref(%s): median=%.3f  mean=%.3f  (1.000 = 追平)" % (
            args.target, args.ref,
            ratio_med if ratio_med is not None else float("nan"),
            ratio_mean if ratio_mean is not None else float("nan")))
    if aborted:
        emit("STATUS: ABORTED (网络探活失败，已停止)")

    emit("log: %s" % os.path.relpath(log_path))
    with open(log_path, "w") as f:
        f.write("\n".join(lines) + "\n")
    payload = {
        "ts": ts, "time": now_str(), "label": args.label, "url": args.url,
        "secs": args.secs, "runs": args.runs, "gateway": args.gateway,
        "interfaces": ifaces, "ref": args.ref, "target": args.target,
        "precheck": pre, "noise": noise, "records": records, "summary": summary,
        "ratio_median": ratio_med, "ratio_mean": ratio_mean,
        "aborted": aborted, "diag": diag_snaps,
    }
    with open(json_path, "w") as f:
        json.dump(payload, f, ensure_ascii=False, indent=1)
    # 同步刷新 dashboard.html 的「主要目标 · 下载速率逼近 Intel WiFi」卡片
    # （gen_dashboard.py 只读 .tmp/bench/bench-*.json，失败不影响基准结果）。
    try:
        gen = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gen_dashboard.py")
        subprocess.run([sys.executable, "-I", gen], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, timeout=30)
    except Exception:
        pass
    print("json: %s" % os.path.relpath(json_path))
    return 1 if aborted else 0


if __name__ == "__main__":
    sys.exit(main())
