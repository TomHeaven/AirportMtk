#!/usr/bin/env python3
"""gen_dashboard.py — 生成自包含的 dashboard.html 任务面板。

数据来源（全部只读）：
  - docs/ROADMAP.md                   开发目标、路线图 P0–P6、架构、风险、变更
  - .tmp/p1-auto/latest.txt           最近一次自动检查报告
  - .tmp/p1-auto/report-*.txt         检查历史
  - .tmp/auto-loop/*                  自动闭环状态（state.log / progress.md / 标记文件 / claude 输出）

用法: python3 -I tools/gen_dashboard.py
"""
import glob
import html
import json
import os
import re
import subprocess
import time
from pathlib import Path

PROJECT = Path(__file__).resolve().parent.parent
ROADMAP = PROJECT / "docs" / "ROADMAP.md"
AUTO = PROJECT / ".tmp" / "p1-auto"
LOOP = PROJECT / ".tmp" / "auto-loop"
BENCH = PROJECT / ".tmp" / "bench"
OUT = PROJECT / "dashboard.html"

# 主要性能目标：target(MTK en3) / ref(Intel en2) 中位下载速率比。
# ≥ 0.90 记为“逼近 Intel”，1.00 为追平。
GOAL_RATIO_TARGET = 0.90


# --------------------------------------------------------------------------
# helpers
# --------------------------------------------------------------------------
def read(path, default=""):
    try:
        return Path(path).read_text(encoding="utf-8", errors="replace")
    except Exception:
        return default


def esc(s):
    return html.escape(str(s), quote=True)


def md_inline(s):
    s = html.escape(s, quote=False)
    s = re.sub(r"`([^`]+)`", r"<code>\1</code>", s)
    s = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", s)
    s = re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)", r'<a href="\2">\1</a>', s)
    return s


def md_to_html(md):
    """极简 Markdown -> HTML（标题/表格/列表/代码块/引用/段落）。"""
    lines = md.splitlines()
    out = []
    i = 0
    n = len(lines)
    while i < n:
        ln = lines[i]
        if ln.strip().startswith("```"):
            j = i + 1
            buf = []
            while j < n and not lines[j].strip().startswith("```"):
                buf.append(lines[j])
                j += 1
            out.append('<pre class="code">' + html.escape("\n".join(buf)) + "</pre>")
            i = j + 1
            continue
        m = re.match(r"^(#{1,6})\s+(.*)$", ln)
        if m:
            lvl = min(len(m.group(1)) + 1, 5)
            out.append("<h%d>%s</h%d>" % (lvl, md_inline(m.group(2)), lvl))
            i += 1
            continue
        if ln.lstrip().startswith("|"):
            rows = []
            while i < n and lines[i].lstrip().startswith("|"):
                rows.append(lines[i].strip())
                i += 1
            cells = lambda r: [c.strip() for c in r.strip("|").split("|")]
            tbl = ['<div class="table-scroll"><table class="md-table"><thead><tr>']
            tbl += ["<th>%s</th>" % md_inline(c) for c in cells(rows[0])]
            tbl.append("</tr></thead><tbody>")
            for r in rows[1:]:
                if re.match(r"^\|?[\s:|-]+\|?$", r):
                    continue
                tbl.append("<tr>" + "".join("<td>%s</td>" % md_inline(c) for c in cells(r)) + "</tr>")
            tbl.append("</tbody></table></div>")
            out.append("".join(tbl))
            continue
        if re.match(r"^\s*[-*]\s+", ln):
            items = []
            while i < n and re.match(r"^\s*[-*]\s+", lines[i]):
                items.append("<li>%s</li>" % md_inline(re.sub(r"^\s*[-*]\s+", "", lines[i])))
                i += 1
            out.append("<ul>" + "".join(items) + "</ul>")
            continue
        if re.match(r"^\s*\d+\.\s+", ln):
            items = []
            while i < n and re.match(r"^\s*\d+\.\s+", lines[i]):
                items.append("<li>%s</li>" % md_inline(re.sub(r"^\s*\d+\.\s+", "", lines[i])))
                i += 1
            out.append("<ol>" + "".join(items) + "</ol>")
            continue
        if ln.startswith(">"):
            buf = []
            while i < n and lines[i].startswith(">"):
                buf.append(lines[i].lstrip(">").strip())
                i += 1
            out.append("<blockquote>%s</blockquote>" % md_inline(" ".join(buf)))
            continue
        if not ln.strip():
            i += 1
            continue
        buf = [ln]
        i += 1
        while i < n and lines[i].strip() and not re.match(r"^(#{1,6}\s|\||\s*[-*]\s+|\s*\d+\.\s+|```|>)", lines[i]):
            buf.append(lines[i])
            i += 1
        out.append("<p>%s</p>" % md_inline(" ".join(x.strip() for x in buf)))
    return "\n".join(out)


# --------------------------------------------------------------------------
# roadmap
# --------------------------------------------------------------------------
def parse_roadmap():
    text = read(ROADMAP)
    secs = {}
    order = []
    cur = None
    for ln in text.splitlines():
        m = re.match(r"^##\s+(.+?)\s*$", ln)
        if m:
            cur = m.group(1)
            secs[cur] = []
            order.append(cur)
            continue
        if cur is not None:
            secs[cur].append(ln)
    secs = {k: "\n".join(v).strip("\n") for k, v in secs.items()}

    def find(prefix):
        for k in secs:
            if k.startswith(prefix):
                return secs[k]
        return ""

    stages = []
    for ln in find("4.").splitlines():
        if not ln.strip().startswith("| **P"):
            continue
        cells = [c.strip() for c in ln.strip().strip("|").split("|")]
        if len(cells) < 5:
            continue
        phase = cells[0].replace("**", "").strip()
        m = re.match(r"(P\d+)\s*(.*)", phase)
        pid, ptitle = (m.group(1), m.group(2)) if m else (phase, "")
        plain_status = cells[4].replace("**", "").replace("`", "").strip()
        if "按需" in plain_status:
            kind, label = "optional", "按需"
        elif "已完成" in plain_status:
            kind, label = "done", "已完成"
        elif "未开始" in plain_status:
            kind, label = "pending", "未开始"
        else:
            kind, label = "active", "进行中"
        stages.append({
            "id": pid, "title": ptitle, "content": cells[1], "duration": cells[2],
            "acceptance": cells[3], "full_status": plain_status, "kind": kind, "label": label,
        })
    return {
        "stages": stages,
        "sections": secs,
        "goals": find("1."), "refs": find("2."), "arch": find("3."),
        "roadmap": find("4."), "risks": find("5."), "tree": find("6."), "changes": find("7."),
        "status_line": (re.search(r"^>\s*状态：(.+)$", text, re.M) or [None, ""])[1],
    }


# --------------------------------------------------------------------------
# progress.md → 每轮（每次重启后）的进展条目
# --------------------------------------------------------------------------
def parse_progress_entries(md):
    """把 progress.md 按 `## <日期 时间> ...` 切成条目（新的在后），提取摘要。"""
    entries = []
    cur = None
    for ln in md.splitlines():
        m = re.match(r"^##\s+(.+?)\s*$", ln)
        if m:
            h = m.group(1)
            if re.match(r"^\d{4}-\d{2}-\d{2}", h):
                cur = {"heading": h, "lines": []}
                entries.append(cur)
            else:
                cur = None   # 如 “## 下一轮要做” 不是轮次条目
            continue
        if cur is not None:
            cur["lines"].append(ln)
    for e in entries:
        m = re.match(r"^(\d{4}-\d{2}-\d{2})\s+(\d{2}:\d{2})\s+(.*)$", e["heading"])
        if m:
            e["date"], e["time"], e["title"] = m.group(1), m.group(2), m.group(3)
        else:
            e["date"], e["time"], e["title"] = "", "", e["heading"]
        body = "\n".join(e["lines"]).strip("\n")
        e["body"] = body
        bullets = []
        for ln in body.splitlines():
            s = ln.strip()
            if s.startswith("- "):
                bullets.append(s[2:].strip())
            if len(bullets) >= 2:
                break
        e["summary"] = bullets
    return entries


def latest_next_plan(md):
    """从最新轮次条目中提取“下一轮先看/下一轮计划/下一步”列表，供面板“下一步”实时展示。"""
    entries = parse_progress_entries(md)
    for e in reversed(entries):
        lines = e["body"].splitlines()
        for i, ln in enumerate(lines):
            st = ln.strip()
            if not st.startswith("- "):
                continue
            rest0 = st[2:]
            head = re.split(r"[：:]", rest0, 1)[0]
            if not (rest0.startswith("下一轮") or rest0.startswith("下一步") or
                    rest0.startswith("重启后验证清单") or rest0.startswith("后续计划") or
                    re.search(r"(下一轮|下一步)", head)):
                continue
            items = []
            rest = st[2:]
            m = re.search(r"[：:]\s*(.+)$", rest)
            if m and m.group(1).strip():
                items.append(m.group(1).strip())
            j = i + 1
            while j < len(lines):
                nxt = lines[j]
                if not nxt.strip():
                    j += 1
                    continue
                if not nxt.startswith((" ", "\t")):
                    break
                t = nxt.strip()
                t = re.sub(r"^(?:\d+[)）.、]|[-*•])\s*", "", t).strip()
                if t:
                    items.append(t)
                j += 1
            if items:
                clean = []
                for it in items:
                    it = re.sub(r"[*`]", "", it)
                    it = re.sub(r"\s+", " ", it).strip()
                    if it:
                        clean.append(it)
                if clean:
                    return clean
    return []


def load_bench_runs():
    """读取 tools/wifi_bench.py 写出的 .tmp/bench/bench-*.json，按时间升序返回。"""
    runs = []
    for p in glob.glob(str(BENCH / "bench-*.json")):
        try:
            d = json.loads(read(p))
        except Exception:
            continue
        if not isinstance(d, dict) or not isinstance(d.get("summary"), dict):
            continue
        ref = d.get("ref", "en2")
        tgt = d.get("target", "en3")
        sr = d["summary"].get(ref) or {}
        st = d["summary"].get(tgt) or {}
        recs = d.get("records") or []
        ratio = d.get("ratio_median")
        if ratio is None and sr.get("median") and st.get("median"):
            ratio = st["median"] / sr["median"]
        bssid = ""
        cf1 = None
        for r in recs:
            if r.get("iface") != tgt:
                continue
            b = r.get("mtk_bssid_pre") or r.get("mtk_bssid_post") or ""
            if b:
                bssid = b
                cf1 = r.get("mtk_cf1_pre") or r.get("mtk_cf1_post")
                break
        if not bssid:
            for s in d.get("diag") or []:
                snap = s.get("pre") or s.get("post") or {}
                m = re.search(r"bssid=([0-9a-f:]+)", snap.get("MtkBss", "") or "")
                if m:
                    bssid = m.group(1)
                    break
        runs.append({
            "file": os.path.basename(p),
            "mtime": os.path.getmtime(p),
            "ts": d.get("ts", ""),
            "time": d.get("time", ""),
            "label": d.get("label", "") or "",
            "ref": ref, "target": tgt,
            "secs": d.get("secs"), "runs": d.get("runs"),
            "aborted": bool(d.get("aborted")),
            "ref_med": sr.get("median"), "ref_mean": sr.get("mean"), "ref_n": sr.get("n", 0),
            "tgt_med": st.get("median"), "tgt_mean": st.get("mean"), "tgt_n": st.get("n", 0),
            "ratio": ratio, "bssid": bssid, "cf1": cf1,
        })
    runs.sort(key=lambda x: (x["ts"] or "", x["mtime"]))
    return runs


def load_parallel_benches():
    """读取多流对比测速结果（bench-*-parallel.json，含 results:[{streams,iface,mbps}]）。"""
    runs = []
    for path in glob.glob(str(BENCH / "bench-*.json")):
        try:
            d = json.loads(read(path))
        except Exception:
            continue
        if not isinstance(d, dict) or not isinstance(d.get("results"), list):
            continue
        by_stream = {}
        for item in d["results"]:
            if not isinstance(item, dict):
                continue
            try:
                streams = int(item.get("streams", 0))
                mbps = float(item.get("mbps", 0))
            except Exception:
                continue
            iface = str(item.get("iface", ""))
            if streams <= 0 or mbps <= 0 or not iface:
                continue
            by_stream.setdefault(streams, {}).setdefault(iface, []).append(mbps)
        if not by_stream:
            continue
        rows = []
        for streams in sorted(by_stream):
            items = by_stream[streams]
            tgt = items.get("en3") or []
            if not tgt:
                continue
            ref_name, ref_vals = None, []
            for name in ("en0", "en2"):
                if items.get(name):
                    ref_name, ref_vals = name, items[name]
                    break
            if not ref_vals:
                for name, vals in items.items():
                    if name != "en3" and vals:
                        ref_name, ref_vals = name, vals
                        break
            if not ref_vals:
                continue
            ref_mean = sum(ref_vals) / len(ref_vals)
            tgt_mean = sum(tgt) / len(tgt)
            rows.append({
                "streams": streams, "ref": ref_name, "ref_mean": ref_mean,
                "ref_n": len(ref_vals), "ref_min": min(ref_vals), "ref_max": max(ref_vals),
                "tgt_mean": tgt_mean, "tgt_n": len(tgt), "tgt_min": min(tgt), "tgt_max": max(tgt),
                "ratio": tgt_mean / ref_mean if ref_mean > 0 else None,
            })
        if rows:
            runs.append({
                "file": os.path.basename(path),
                "mtime": os.path.getmtime(path),
                "time": d.get("time", "") or d.get("ts", ""),
                "url": d.get("url", ""),
                "rows": rows,
            })
    runs.sort(key=lambda x: (x["time"] or "", x["mtime"]))
    return runs


def parallel_bench_html(runs):
    """多流下载对比卡片：只展开最近 3 组，更早记录默认折叠。"""
    if not runs:
        return ""
    ordered = list(reversed(runs))
    recent, older = ordered[:3], ordered[3:]

    def render_group(run, latest=False):
        trs = []
        for r in run["rows"]:
            ratio = r.get("ratio")
            ratio_txt = ("%.2f× (%.0f%%)" % (ratio, ratio * 100.0)) if ratio is not None else "—"
            ref_txt = "%s %.2f MB/s（n=%d，%.2f–%.2f）" % (
                esc(r["ref"]), r["ref_mean"], r["ref_n"], r["ref_min"], r["ref_max"])
            tgt_txt = "en3 %.2f MB/s（n=%d，%.2f–%.2f）" % (
                r["tgt_mean"], r["tgt_n"], r["tgt_min"], r["tgt_max"])
            if ratio is not None:
                if ratio >= 0.90:
                    verdict = '<span class="pill good">接近有线</span>'
                elif ratio >= 0.60:
                    verdict = '<span class="pill warning">仍有差距</span>'
                else:
                    verdict = '<span class="pill critical">差距较大</span>'
            else:
                verdict = '<span class="pill muted">—</span>'
            trs.append('<tr><td class="num">%d 流</td><td>%s</td><td>%s</td><td class="num">%s</td><td>%s</td></tr>'
                       % (r["streams"], ref_txt, tgt_txt, esc(ratio_txt), verdict))
        when = (run.get("time") or "").replace("T", " ")[5:16] or "—"
        url = run.get("url") or "—"
        badge = '<span class="pill good">最新</span>' if latest else ""
        return (
            '<div class="pgroup">'
            '<div class="pgroup-head"><h3>%s</h3>%s</div>'
            '<p class="sub">来源 <code>%s</code> · 下载源 <code>%s</code> · '
            '每流 4s，en0（有线）与 en3（MTK Wi-Fi）交替测试；表中为均值与样本范围。</p>'
            '<div class="table-scroll"><table class="tbl"><thead><tr>'
            '<th>并发流</th><th>有线对照</th><th>Wi-Fi en3</th><th>en3 / 有线</th><th>结论</th>'
            '</tr></thead><tbody>%s</tbody></table></div></div>'
            % (esc(when), badge, esc(run["file"]), esc(url), "".join(trs)))

    cards = [render_group(r, latest=(i == 0)) for i, r in enumerate(recent)]
    fold = ""
    if older:
        fold = ('<details class="fold"><summary>更早的测速记录（%d 组，点击展开）</summary>%s</details>'
                % (len(older), "".join(render_group(r) for r in older)))
    return (
        '<section class="card" id="parallelSpeed">'
        '<div class="goal-head"><h2>速度对比测试结果 · 多流下载（Wi-Fi en3 vs 有线 en0）</h2>'
        '<span class="pill muted">最近 3 组</span></div>'
        '<p class="sub">仅展开最近 3 组，更早记录默认折叠。</p>%s%s</section>'
        % ("".join(cards), fold))


def bench_goal_html(runs, later_html=""):
    """主要目标“下载速度逼近 Intel WiFi”的进度卡片（无数据时给出运行方式）。"""
    valid = [r for r in runs
             if r.get("ratio") is not None and r.get("tgt_med") is not None
             and r.get("ref_med") is not None and r["ref_med"] > 0]
    if not valid:
        return ('<section class="card goal-card" id="speedGoal">'
                '<div class="goal-head"><h2>主要目标 · 下载速率逼近 Intel WiFi</h2>'
                '<span class="pill warning">○ 尚无基准数据</span></div>'
                '<p class="sub">运行 <code>python3 -I tools/wifi_bench.py --runs 3 --secs 3 --label "&lt;说明&gt;"</code> '
                '生成 MTK en3 / Intel en2 交替短时单流下载基准；结果自动汇总到本卡片。</p>%s</section>'
                % later_html)
    completed = [r for r in valid if not r["aborted"]]
    latest = valid[-1]
    latest_ok = completed[-1] if completed else None
    cur = latest_ok if latest_ok is not None else latest
    best = max(valid, key=lambda x: x["ratio"])
    first = valid[0]
    ratio = float(cur["ratio"])
    ratio_pct = ratio * 100.0
    goal_pct = GOAL_RATIO_TARGET * 100.0
    fill_pct = max(0.0, min(100.0, ratio_pct))
    if ratio >= GOAL_RATIO_TARGET:
        role, status_txt = "good", "✓ 已逼近 Intel（≥ 90%）"
    elif ratio >= 0.60:
        role, status_txt = "warning", "◐ 接近中（< 90%）"
    else:
        role, status_txt = "critical", "✕ 差距较大（< 60%）"
    gap = GOAL_RATIO_TARGET - ratio
    if gap > 0:
        gap_txt = "距 90%% 目标线还差 %.1f 个百分点（%.1f MB/s）" % (
            gap * 100.0, max(0.0, cur["ref_med"] - cur["tgt_med"]))
    else:
        gap_txt = "已超过 90%% 目标线 %.1f 个百分点" % (-gap * 100.0)
    ref_med = float(cur["ref_med"])
    tgt_med = float(cur["tgt_med"])
    ref_bar = 100.0
    tgt_bar = max(0.0, min(100.0, 100.0 * tgt_med / max(ref_med, 0.01)))
    when = (cur["time"] or "")[5:16] or (cur["ts"] or "")
    bssid_txt = cur["bssid"] or "—"
    if cur.get("cf1"):
        bssid_txt += " cf1=%s" % cur["cf1"]
    if latest["aborted"]:
        abort_note = ('<div class="hintbox">最近一次基准（%s，%s）因网关探活失败中止，未计入进度；'
                      '下面展示最近一次完整基准。</div>'
                      % (esc((latest["time"] or "")[5:16]), esc(latest["label"] or latest["file"])))
    else:
        abort_note = ""
    best_meta = "%s · %s" % ((best["time"] or "")[5:16], best["label"] or best["file"])
    rows = []
    for r in list(reversed(runs))[:10]:
        rr = r.get("ratio")
        ratio_cell = ("%.2f× (%.0f%%)" % (rr, rr * 100.0)) if rr is not None else "—"
        ref_cell = ("%.2f MB/s" % r["ref_med"]) if r.get("ref_med") is not None else "—"
        tgt_cell = ("%.2f MB/s" % r["tgt_med"]) if r.get("tgt_med") is not None else "—"
        st_pill = ('<span class="pill warning">中止</span>' if r["aborted"]
                   else '<span class="pill good">完成</span>')
        bss = r.get("bssid") or "—"
        if r.get("cf1"):
            bss += " / %s" % r["cf1"]
        lab = r.get("label") or "—"
        if len(lab) > 44:
            lab = lab[:43] + "…"
        rt = (r["time"] or "")[5:16] or (r["ts"] or "")
        rows.append('<tr><td class="num">%s</td><td>%s</td><td class="mono">%s</td>'
                    '<td class="num">%s</td><td class="num">%s</td><td class="num">%s</td><td>%s</td></tr>'
                    % (esc(rt), esc(lab), esc(bss), esc(ref_cell), esc(tgt_cell), esc(ratio_cell), st_pill))
    table = ('<div class="table-scroll"><table class="tbl"><thead><tr>'
             '<th>时间</th><th>基准标签</th><th>en3 BSSID</th><th>Intel en2</th><th>MTK en3</th>'
             '<th>en3 / en2</th><th>状态</th></tr></thead><tbody>%s</tbody></table></div>'
             % "".join(rows))
    return (
        '<section class="card goal-card" id="speedGoal">'
        '<div class="goal-head"><h2>主要目标 · 下载速率逼近 Intel WiFi</h2>'
        '<span class="pill %s">%s</span></div>'
        '<div class="goal-grid">'
        '  <div class="goal-left">'
        '    <div class="hero-label">最新完整基准 en3(MTK) / en2(Intel) 中位下载速率比</div>'
        '    <div class="goal-big">%.2f× <span class="goal-pct">%.0f%%</span></div>'
        '    <div class="goal-meter" role="img" aria-label="相对 Intel 速率 %.0f%%，目标线 90%%">'
        '      <i style="width:%.1f%%"></i><span class="goal-mark" style="left:%.0f%%"></span></div>'
        '    <div class="sub">%s</div>'
        '    <div class="sub">满格 100%% = 追平 Intel en2；刻度线 %.0f%% = 逼近目标。历史最佳 <strong>%.2f×（%.0f%%）</strong>（%s）；首次基准 %.2f×。</div>'
        '  </div>'
        '  <div class="goal-right">'
        '    <div class="cmp-row"><span class="cmp-name">Intel %s</span>'
        '      <span class="cmp-bar"><i style="width:%.1f%%"></i></span>'
        '      <span class="cmp-val">%.2f MB/s · %.0f Mbps</span></div>'
        '    <div class="cmp-row"><span class="cmp-name">MTK %s</span>'
        '      <span class="cmp-bar tgt"><i style="width:%.1f%%"></i></span>'
        '      <span class="cmp-val">%.2f MB/s · %.0f Mbps</span></div>'
        '    <div class="kv goal-meta">'
        '      <div class="k">基准时间</div><div class="v">%s</div>'
        '      <div class="k">基准标签</div><div class="v">%s</div>'
        '      <div class="k">en3 关联</div><div class="v mono">%s</div>'
        '      <div class="k">样本 / 方法</div><div class="v">每个接口 n=%s/%s · 单流 %ss 交替（HuaweiCloud ls-lR.gz）</div>'
        '      <div class="k">复测命令</div><div class="v mono">python3 -I tools/wifi_bench.py --runs 3 --secs 3 --label "说明"</div>'
        '    </div>'
        '  </div>'
        '</div>%s'
        '<h3>最近 10 次基准（最新在上）</h3>%s%s'
        '</section>'
        % (
            role, status_txt,
            ratio, ratio_pct,
            ratio_pct, fill_pct, goal_pct,
            esc(gap_txt),
            goal_pct, best["ratio"], best["ratio"] * 100.0, esc(best_meta), first["ratio"],
            esc(cur["ref"]), ref_bar, ref_med, ref_med * 8.0,
            esc(cur["target"]), tgt_bar, tgt_med, tgt_med * 8.0,
            esc(when), esc(cur["label"] or "—"), esc(bssid_txt),
            esc(cur.get("tgt_n", "—")), esc(cur.get("ref_n", "—")), esc(cur.get("secs", "—")),
            abort_note, table, later_html,
        )
    )


def det_html(key, title, body_html, open_default=False):
    op = " open" if open_default else ""
    return ('<details data-key="%s"%s><summary>%s</summary><div class="body">%s</div></details>'
            % (esc(key), op, esc(title), body_html))


# --------------------------------------------------------------------------
# report
# --------------------------------------------------------------------------
def parse_report_text(text):
    if not text.strip():
        return None
    d = {"verdict": "", "detail": "", "hints": [], "time": "", "system": "",
         "kext_loaded": None, "itl_loaded": None, "airport_inst": None, "wrapper": None,
         "wifi_ports": [], "signals": [], "panic": [], "excerpt": [], "p2": []}
    m = re.search(r"采集时间:\s*(.+)", text)
    if m:
        d["time"] = m.group(1).strip()
    m = re.search(r"系统:\s*(.+)", text)
    if m:
        d["system"] = m.group(1).strip()
    m = re.search(r"com\.tomheaven\.AirportMtk7922\s*:\s*(已加载|未加载)", text)
    if m:
        d["kext_loaded"] = (m.group(1) == "已加载")
    m = re.search(r"com\.zxystd\.AirportItlwm\s*:\s*(已加载|未加载)", text)
    if m:
        d["itl_loaded"] = (m.group(1) == "已加载")
    m = re.search(r"AirportMtk7922 实例\s*:\s*(存在|不存在)", text)
    if m:
        d["airport_inst"] = (m.group(1) == "存在")
    m = re.search(r"MtkPCIEDeviceWrapper\s*:\s*(\S+)", text)
    if m:
        d["wrapper"] = m.group(1) == "存在"
    wm = re.search(r"\[Wi-Fi 硬件端口\]\n(.*?)\n\s*\n", text, re.S)
    if wm:
        for pm in re.finditer(r"^\s+(en\d+)\s+([0-9a-fA-F:]{17})(.*)$", wm.group(1), re.M):
            d["wifi_ports"].append({"dev": pm.group(1), "mac": pm.group(2), "stub": "stub MAC" in pm.group(3)})
    sm = re.search(r"\[内核日志信号\]\n(.*?)\n\s*\n", text, re.S)
    if sm:
        for lm in re.finditer(r"^\s+(.+?)\s*:\s*(有|无)\s*$", sm.group(1), re.M):
            d["signals"].append({"name": lm.group(1).strip(), "ok": lm.group(2) == "有"})
    p2m = re.search(r"\[P2 hwProbe \(ioreg 属性\)\]\n(.*?)\n\s*\n", text, re.S)
    if p2m:
        for lm in re.finditer(r"^\s+(\w+)\s*:\s*(.+?)\s*$", p2m.group(1), re.M):
            d["p2"].append({"name": lm.group(1), "val": lm.group(2)})
    pm = re.search(r"\[panic 诊断报告（近 24h）\]\n(.*?)\n\s*\n", text, re.S)
    if pm:
        for line in pm.group(1).splitlines():
            line = line.strip()
            if line.startswith("- /Library"):
                d["panic"].append(line.lstrip("- "))
            elif line.startswith("最新 panic 时间"):
                d["panic"].append(line)
    m = re.search(r"^SUMMARY:\s*(\S+)\s*[—-]+\s*(.*)$", text, re.M)
    if m:
        d["verdict"] = m.group(1).strip()
        d["detail"] = m.group(2).strip()
        tail = text[m.end():]
        for line in tail.splitlines():
            ls = line.strip()
            if ls.startswith("===="):
                break
            if ls and not ls.startswith("SUMMARY"):
                d["hints"].append(ls)
    em = re.search(r"---- 内核日志摘录.*?----\n(.*?)\n\s*\n", text, re.S)
    if em:
        for line in em.group(1).splitlines():
            if line.strip():
                d["excerpt"].append(line.strip())
    return d


def verdict_role(v):
    if v == "PASS":
        return "good", "✓", "通过"
    if v.startswith("FAIL"):
        return "critical", "✕", v
    if v:
        return "warning", "!", v
    return "muted", "?", "未知"


# --------------------------------------------------------------------------
# auto loop state
# --------------------------------------------------------------------------
def sudo_granted():
    try:
        r = subprocess.run(["sudo", "-n", "-l", "/usr/local/sbin/mtk7922-helper"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5)
        return r.returncode == 0
    except Exception:
        return False


def loop_state():
    st = {}
    st["agent_installed"] = os.path.exists(os.path.expanduser(
        "~/Library/LaunchAgents/com.tomheaven.mtk7922.autoloop.plist"))
    st["enabled"] = (LOOP / "enabled").exists()
    st["stop"] = (LOOP / "stop").exists()
    st["reboot_needed"] = (LOOP / "REBOOT-NEEDED").exists()
    st["deploy_blocked"] = (LOOP / "DEPLOY-BLOCKED").exists()
    st["privileges"] = sudo_granted()
    st["state_log"] = read(LOOP / "state.log").splitlines()[-8:]
    st["progress"] = read(LOOP / "progress.md")
    outs = sorted(glob.glob(str(LOOP / "run-*.out")), key=os.path.getmtime)[-1:]
    st["last_run"] = os.path.basename(outs[0]) if outs else ""
    st["last_run_tail"] = ""
    if outs:
        lines = read(outs[0]).splitlines()
        st["last_run_tail"] = "\n".join(lines[-25:])
    st["claude_runs"] = sum(1 for l in read(LOOP / "state.log").splitlines() if " claude: finished" in l)
    btxt = re.sub(r"\D", "", read(LOOP / "reboot_budget"))
    st["budget_init"] = 1000
    st["budget"] = int(btxt) if btxt else 10
    st["budget_exhausted"] = (LOOP / "REBOOT-BUDGET-EXHAUSTED").exists()
    st["verify_pending"] = (LOOP / "VERIFY-PENDING").exists()
    st["verify_mode"] = (read(LOOP / "verify-mode").strip() or "auto")
    return st


def fmt_dur(sec):
    sec = int(max(0, sec))
    if sec < 60:
        return "%d 秒" % sec
    if sec < 3600:
        return "%d 分 %d 秒" % (sec // 60, sec % 60)
    return "%d 时 %d 分" % (sec // 3600, (sec % 3600) // 60)


def claude_status():
    """后台（LaunchAgent 启动的）无头 Claude 的实时工作状态。"""
    cs = {"running": False, "pids": []}
    try:
        r = subprocess.run(["pgrep", "-f", "npm-global/bin/claude -p"],
                           capture_output=True, text=True, timeout=5)
        cs["pids"] = [int(x) for x in r.stdout.split() if x.strip().isdigit()]
    except Exception:
        pass
    cs["running"] = bool(cs["pids"])

    slog = read(LOOP / "state.log").splitlines()
    cs["last_state_line"] = slog[-1] if slog else ""
    start_idx = fin_idx = None
    for i, ln in enumerate(slog):
        if " claude: starting" in ln:
            start_idx = i
        if " claude: finished" in ln:
            fin_idx = i
    cs.update({"round": 0, "rounds_max": 0, "start_ts": "", "last_end_ts": "",
               "last_round": 0, "last_rc": ""})
    if start_idx is not None:
        m = re.match(r"^(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}) loop: claude: starting round (\d+)(?:/(\d+))?", slog[start_idx])
        if m:
            cs["start_ts"], cs["round"] = m.group(1), int(m.group(2))
            cs["rounds_max"] = int(m.group(3)) if m.group(3) else 0
    if fin_idx is not None:
        m = re.match(r"^(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}) loop: claude: finished round (\d+) rc=(-?\d+)", slog[fin_idx])
        if m:
            cs["last_end_ts"], cs["last_round"], cs["last_rc"] = m.group(1), int(m.group(2)), m.group(3)
    # 如果最后一次 finished 出现在最后一次 starting 之后，说明当前没有进行中的轮次
    if fin_idx is not None and start_idx is not None and fin_idx > start_idx:
        cs["running"] = cs["running"] and False if False else cs["running"]
    cs["elapsed"] = 0
    if cs["running"] and cs["start_ts"]:
        try:
            t0 = time.mktime(time.strptime(cs["start_ts"], "%Y-%m-%d %H:%M:%S"))
            cs["elapsed"] = max(0, int(time.time() - t0))
        except Exception:
            pass
    # 最近被改动的项目文件（排除临时/构建产物）
    skip_top = {".tmp", "DerivedData", "build", "MacKernelSDK", "node_modules"}
    newest = ("", 0.0)
    for root, dirs, files in os.walk(PROJECT):
        dirs[:] = [d for d in dirs if not d.startswith(".") and d not in skip_top
                   and not (os.path.relpath(root, PROJECT) == "kext" and d in ("DerivedData", "build", "MacKernelSDK"))]
        for f in files:
            if f.startswith(".") or f == "dashboard.html" or f.endswith((".pyc", ".tmp")):
                continue
            # build.sh / Xcode 每次 clean build 都会重新生成 FwBinary.cpp，
            # 它是固件二进制转成的源码产物，不代表本轮人工改动，排除以免
            # “最近改动文件” 永远显示它。
            if f == "FwBinary.cpp":
                continue
            fp = os.path.join(root, f)
            try:
                mt = os.path.getmtime(fp)
            except OSError:
                continue
            if mt > newest[1]:
                newest = (os.path.relpath(fp, PROJECT), mt)
    cs["newest_path"], cs["newest_mtime"] = newest
    cs["newest_age"] = int(max(0, time.time() - newest[1])) if newest[1] else -1
    return cs


# --------------------------------------------------------------------------
# render
# --------------------------------------------------------------------------
CSS = r"""
:root{
  color-scheme: light;
  --page:#f4f4f2; --surface-1:#ffffff; --surface-2:#f8f8f7;
  --ink:#191919; --ink-2:#666666; --ink-3:#8a8a8a;
  --grid:#e7e7e7; --baseline:#c2c2c2; --border:rgba(11,11,11,0.10);
  --accent:#257de0; --accent-track:#cce3fd; --accent-ink:#1757ac;
  --good:#0aac23; --warning:#fbb315; --serious:#f18a59; --critical:#dc3c3d;
  --good-wash:rgba(10,172,35,.10); --crit-wash:rgba(220,60,61,.10); --warn-wash:rgba(251,179,21,.14); --acc-wash:rgba(37,125,224,.10);
  --badge-ink-on-good:#ffffff; --badge-ink-on-warning:#0b0b0b;
  --radius:14px;
}
@media (prefers-color-scheme: dark){
  :root:where(:not([data-theme="light"])){
    color-scheme: dark;
    --page:#0b0b0b; --surface-1:#191919; --surface-2:#202020;
    --ink:#efefef; --ink-2:#9c9c9c; --ink-3:#7d7d7d;
    --grid:#303030; --baseline:#474747; --border:rgba(255,255,255,0.10);
    --accent:#338ced; --accent-track:#0e3d7e; --accent-ink:#84b9f3;
    --good-wash:rgba(10,172,35,.18); --crit-wash:rgba(220,60,61,.20); --warn-wash:rgba(251,179,21,.18); --acc-wash:rgba(51,140,237,.16);
  }
}
:root[data-theme="dark"]{
  color-scheme: dark;
  --page:#0b0b0b; --surface-1:#191919; --surface-2:#202020;
  --ink:#efefef; --ink-2:#9c9c9c; --ink-3:#7d7d7d;
  --grid:#303030; --baseline:#474747; --border:rgba(255,255,255,0.10);
  --accent:#338ced; --accent-track:#0e3d7e; --accent-ink:#84b9f3;
  --good-wash:rgba(10,172,35,.18); --crit-wash:rgba(220,60,61,.20); --warn-wash:rgba(251,179,21,.18); --acc-wash:rgba(51,140,237,.16);
}
*{box-sizing:border-box}
html,body{margin:0;padding:0}
body{
  background:var(--page); color:var(--ink);
  font-family: system-ui, -apple-system, "PingFang SC", "Segoe UI", "Helvetica Neue", sans-serif;
  font-size:15px; line-height:1.55; -webkit-font-smoothing:antialiased;
}
a{color:var(--accent-ink)}
.wrap{max-width:1180px;margin:0 auto;padding:28px 20px 60px}
.top{display:flex;justify-content:space-between;align-items:flex-end;gap:16px;flex-wrap:wrap;margin-bottom:18px}
.eyebrow{font-size:12.5px;color:var(--ink-2);letter-spacing:.02em}
h1{font-size:26px;margin:4px 0 0;font-weight:650;letter-spacing:-.01em}
.top-right{display:flex;align-items:center;gap:10px}
.updated{font-size:12.5px;color:var(--ink-2)}
button.theme{font:inherit;font-size:12.5px;color:var(--ink);background:var(--surface-1);border:1px solid var(--border);border-radius:8px;padding:5px 10px;cursor:pointer}
button.theme:hover{background:var(--surface-2)}
.card{background:var(--surface-1);border:1px solid var(--border);border-radius:var(--radius);padding:20px 22px;margin-bottom:16px}
/* live background-claude band */
.live-card{display:flex;justify-content:space-between;align-items:center;gap:18px;flex-wrap:wrap;border-left:5px solid var(--baseline);padding:16px 22px}
.live-card.running{border-left-color:var(--accent);background:var(--acc-wash)}
.live-card.paused{border-left-color:var(--warning);background:var(--warn-wash)}
.live-card.reboot{border-left-color:var(--serious);background:var(--warn-wash)}
.live-left{display:flex;align-items:center;gap:14px;min-width:0}
.live-dot{width:14px;height:14px;border-radius:50%;background:var(--ink-3);flex:0 0 auto}
.live-card.running .live-dot{background:var(--accent);animation:livepulse 1.4s ease-in-out infinite}
.live-card.paused .live-dot,.live-card.reboot .live-dot{background:var(--warning)}
@keyframes livepulse{0%{box-shadow:0 0 0 0 rgba(37,125,224,.55)}70%{box-shadow:0 0 0 10px rgba(37,125,224,0)}100%{box-shadow:0 0 0 0 rgba(37,125,224,0)}}
@media (prefers-reduced-motion: reduce){.live-card.running .live-dot{animation:none}}
.live-title{font-size:20px;font-weight:680;letter-spacing:-.01em;line-height:1.25}
.live-sub{font-size:13px;color:var(--ink-2);margin-top:3px}
.live-right{text-align:right;min-width:0;max-width:54%}
.live-metric{font-size:14px;color:var(--ink)}
.live-path{font-size:12.5px;color:var(--ink-2);overflow-wrap:anywhere;margin-top:2px}
h2{font-size:15px;margin:0 0 14px;font-weight:640}
h3{font-size:14px;margin:14px 0 6px;font-weight:640}
.sub{font-size:12.5px;color:var(--ink-2)}
.mono{font-family:ui-monospace, SFMono-Regular, Menlo, Monaco, monospace;font-size:12.5px}
/* hero */
.hero{display:grid;grid-template-columns:1.15fr 1.25fr;gap:22px;align-items:stretch}
.hero-main{display:flex;flex-direction:column;justify-content:center;gap:4px}
.hero-label{font-size:12.5px;color:var(--ink-2)}
.hero-value{font-size:44px;font-weight:680;letter-spacing:-.02em;line-height:1.1}
.hero-sub{font-size:14px;color:var(--ink-2)}
.hero-status{display:flex;gap:14px;align-items:flex-start;border-radius:12px;padding:16px 18px;background:var(--surface-2);border:1px solid var(--border)}
.hero-status .s-icon{width:34px;height:34px;border-radius:50%;display:flex;align-items:center;justify-content:center;font-weight:700;font-size:17px;flex:0 0 auto;color:#fff}
.hero-status.good .s-icon{background:var(--good)}
.hero-status.good{background:var(--good-wash)}
.hero-status.critical .s-icon{background:var(--critical)}
.hero-status.critical{background:var(--crit-wash)}
.hero-status.warning .s-icon{background:var(--warning);color:var(--badge-ink-on-warning)}
.hero-status.warning{background:var(--warn-wash)}
.hero-status.muted .s-icon{background:var(--ink-3)}
.s-label{font-size:12.5px;color:var(--ink-2)}
.s-text{font-size:16px;font-weight:650;margin:1px 0 2px}
.s-detail{font-size:13.5px;color:var(--ink)}
.hero-next{grid-column:1/-1;font-size:13.5px;color:var(--ink);border-top:1px solid var(--grid);padding-top:12px}
.hero-next strong{font-weight:640}
/* kpi grid */
.kpis{display:grid;grid-template-columns:repeat(6,1fr);gap:14px;margin-bottom:16px}
.tile{background:var(--surface-1);border:1px solid var(--border);border-radius:var(--radius);padding:16px 18px;min-width:0}
.tile .t-label{font-size:12.5px;color:var(--ink-2)}
.tile .t-value{font-size:26px;font-weight:660;margin-top:4px;letter-spacing:-.01em;overflow-wrap:anywhere}
.tile .t-value.small{font-size:18px;margin-top:7px}
.tile .t-sub{font-size:12.5px;color:var(--ink-2);margin-top:4px;overflow-wrap:anywhere}
.tile .t-status{display:inline-flex;align-items:center;gap:6px;margin-top:8px;font-size:12.5px;font-weight:600;border-radius:999px;padding:2px 9px 2px 8px;background:var(--surface-2);border:1px solid var(--border)}
.dot{width:9px;height:9px;border-radius:50%;display:inline-block;flex:0 0 auto}
.dot.good{background:var(--good)} .dot.critical{background:var(--critical)} .dot.warning{background:var(--warning)} .dot.muted{background:var(--ink-3)} .dot.accent{background:var(--accent)}
/* meter */
.meter{height:8px;border-radius:999px;background:var(--accent-track);overflow:hidden;margin-top:10px}
.meter > i{display:block;height:100%;background:var(--accent);border-radius:999px}
/* goal: download speed approaching Intel */
.goal-card{border-left:5px solid var(--accent);background:linear-gradient(180deg,var(--acc-wash),transparent 60%)}
.goal-head{display:flex;justify-content:space-between;align-items:baseline;gap:12px;flex-wrap:wrap;margin-bottom:6px}
.goal-head h2{margin:0;font-size:16px}
.goal-grid{display:grid;grid-template-columns:1.05fr 1.15fr;gap:24px;margin-top:10px;align-items:start}
.goal-big{font-size:44px;font-weight:680;letter-spacing:-.02em;line-height:1.12;margin-top:2px}
.goal-pct{font-size:22px;font-weight:600;color:var(--ink-2);letter-spacing:0}
.goal-meter{position:relative;height:12px;border-radius:999px;background:var(--accent-track);overflow:hidden;margin-top:8px}
.goal-meter > i{display:block;height:100%;background:var(--accent);border-radius:999px}
.goal-meter .goal-mark{position:absolute;top:0;bottom:0;width:2px;background:var(--ink);opacity:.75}
.goal-left .sub{margin-top:6px}
.goal-right{min-width:0}
.cmp-row{display:grid;grid-template-columns:86px 1fr 176px;gap:10px;align-items:center;font-size:13px;margin-bottom:8px}
.cmp-name{font-weight:600;white-space:nowrap}
.cmp-bar{height:10px;border-radius:999px;background:var(--accent-track);overflow:hidden}
.cmp-bar > i{display:block;height:100%;border-radius:999px;background:var(--accent)}
.cmp-bar.tgt{background:var(--good-wash)}
.cmp-bar.tgt > i{background:var(--good)}
.cmp-val{font-variant-numeric:tabular-nums;text-align:right;white-space:nowrap}
.goal-meta{margin-top:12px;grid-template-columns:auto 1fr}
.goal-card table.tbl{margin-top:4px}
.goal-card .hintbox{margin-top:12px}
.goal-later{margin-top:12px;border-top:1px solid var(--grid);padding-top:10px;font-size:13px;color:var(--ink-2);line-height:1.55}
.goal-later strong{color:var(--ink)}
/* parallel speed groups */
.pgroup{padding-top:12px;margin-top:12px}
.pgroup + .pgroup{border-top:1px solid var(--grid)}
.pgroup-head{display:flex;justify-content:space-between;align-items:center;gap:10px;flex-wrap:wrap;margin-bottom:2px}
.pgroup-head h3{margin:0;font-size:14px;font-weight:640}
details.fold{margin-top:14px;border-top:1px solid var(--grid);padding-top:10px}
details.fold summary{cursor:pointer;color:var(--ink-2);font-size:13px;font-weight:600;user-select:none}
details.fold[open] summary{margin-bottom:2px}
/* stepper */
.stepper{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:10px;list-style:none;margin:0;padding:0}
.step{border:1px solid var(--border);border-radius:12px;padding:11px 12px;background:var(--surface-2);display:flex;flex-direction:column;gap:6px;min-width:0}
.step.current{border-color:var(--accent);background:var(--acc-wash)}
.step .s-id{font-size:12px;color:var(--ink-2);font-weight:600;letter-spacing:.03em}
.step .s-title{font-size:13.5px;font-weight:620;line-height:1.35}
.step .badge{display:inline-flex;align-items:center;gap:5px;font-size:12px;font-weight:600;border-radius:999px;padding:2px 8px;width:max-content;border:1px solid var(--border);background:var(--surface-1);color:var(--ink)}
.step .badge.done{background:var(--good-wash);border-color:transparent}
.step .badge.active{background:var(--acc-wash);border-color:transparent;color:var(--accent-ink)}
.step .badge.pending{color:var(--ink-2)}
.step .badge.optional{border-color:var(--accent);color:var(--accent-ink)}
/* signals */
.sig-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px 22px}
.sig{display:flex;align-items:center;gap:9px;font-size:13.5px;padding:5px 0;border-bottom:1px solid var(--grid)}
.sig .ic{width:20px;height:20px;border-radius:50%;display:inline-flex;align-items:center;justify-content:center;font-size:12px;font-weight:700;color:#fff;flex:0 0 auto}
.sig .ic.ok{background:var(--good)} .sig .ic.no{background:var(--critical)} .sig .ic.n{background:var(--ink-3)}
.sig .nm{flex:1;min-width:0;overflow-wrap:anywhere}
.sig .st{color:var(--ink-2);font-size:12.5px}
.hintbox{margin-top:12px;background:var(--surface-2);border:1px solid var(--border);border-radius:10px;padding:10px 14px;font-size:13px;color:var(--ink)}
.hintbox ul{margin:4px 0 0;padding-left:18px}
/* per-boot / per-round progress list */
.rounds{list-style:none;margin:0;padding:0;display:flex;flex-direction:column;gap:8px}
.rounds li{border:1px solid var(--border);border-radius:10px;background:var(--surface-2);padding:10px 14px}
.rounds .r-head{display:flex;align-items:baseline;gap:10px;flex-wrap:wrap}
.rounds .r-time{font-size:12px;font-weight:600;color:var(--ink-2);font-variant-numeric:tabular-nums;white-space:nowrap}
.rounds .r-title{font-size:13.5px;font-weight:620;line-height:1.4}
.rounds .r-sub{font-size:12.5px;color:var(--ink-2);margin-top:4px;line-height:1.5;overflow-wrap:anywhere}
.rounds .r-sub code{font-family:ui-monospace, SFMono-Regular, Menlo, monospace;font-size:11.5px;background:var(--surface-1);border:1px solid var(--border);border-radius:5px;padding:0 4px}
.rounds .r-more{font-size:12px;color:var(--ink-3);margin-top:3px}
.pager{display:flex;align-items:center;justify-content:center;gap:6px;margin-top:12px;flex-wrap:wrap;font-size:12.5px;color:var(--ink-2)}
.pager button{font:inherit;color:var(--ink);background:var(--surface-1);border:1px solid var(--border);border-radius:8px;padding:4px 10px;cursor:pointer}
.pager button:hover:not(:disabled){border-color:var(--accent);color:var(--accent-ink)}
.pager button:disabled{opacity:.4;cursor:default}
.pager .pg-info{margin:0 6px;font-variant-numeric:tabular-nums}
.pager button.cur{background:var(--acc-wash);border-color:var(--accent);color:var(--accent-ink);font-weight:600}
/* card-style collapsible (当前检查明细等) */
details.card-det{background:var(--surface-1);border:1px solid var(--border);border-radius:var(--radius);margin-bottom:16px}
details.card-det > summary{padding:16px 22px;font-size:15px;font-weight:640}
details.card-det .body{padding:0 22px 18px}
/* two col */
.cols{display:grid;grid-template-columns:1fr 1fr;gap:16px}
.cols > .card{margin-bottom:0}
table.tbl{width:100%;border-collapse:collapse;font-size:13px}
table.tbl th{text-align:left;font-weight:600;color:var(--ink-2);font-size:12px;padding:4px 6px 6px}
table.tbl th{border-bottom:1px solid var(--baseline)}
table.tbl td{padding:6px;border-bottom:1px solid var(--grid);vertical-align:top}
table.tbl tr:last-child td{border-bottom:none}
table.tbl td.num{font-variant-numeric:tabular-nums;white-space:nowrap}
.pill{display:inline-flex;align-items:center;gap:5px;font-size:12px;font-weight:600;border-radius:999px;padding:1px 8px;background:var(--surface-2);border:1px solid var(--border);white-space:nowrap}
.pill.good{background:var(--good-wash);border-color:transparent}
.pill.critical{background:var(--crit-wash);border-color:transparent}
.pill.warning{background:var(--warn-wash);border-color:transparent}
.kv{display:grid;grid-template-columns:auto 1fr;gap:6px 14px;font-size:13px}
.kv .k{color:var(--ink-2);white-space:nowrap}
.kv .v{overflow-wrap:anywhere}
pre.code, pre.raw{background:var(--surface-2);border:1px solid var(--border);border-radius:10px;padding:12px 14px;font-family:ui-monospace, SFMono-Regular, Menlo, monospace;font-size:12px;line-height:1.5;overflow-x:auto;white-space:pre-wrap;word-break:break-word;margin:8px 0}
/* details */
details{border:1px solid var(--border);border-radius:12px;background:var(--surface-2);margin-bottom:10px}
details > summary{cursor:pointer;list-style:none;padding:12px 16px;font-weight:620;font-size:14px;display:flex;align-items:center;gap:8px;user-select:none}
details > summary::-webkit-details-marker{display:none}
details > summary::before{content:"▸";color:var(--ink-2);font-size:12px;transition:transform .15s;display:inline-block}
details[open] > summary::before{transform:rotate(90deg)}
details .body{padding:2px 18px 16px;font-size:13.5px}
details .body h3,details .body h4{margin-top:14px}
details .body p{margin:8px 0}
details .body ul,details .body ol{margin:6px 0;padding-left:20px}
details .body li{margin:3px 0}
details .body code{font-family:ui-monospace, SFMono-Regular, Menlo, monospace;font-size:12px;background:var(--surface-1);border:1px solid var(--border);border-radius:5px;padding:0 4px}
details .body pre.code{margin:8px 0}
details .body blockquote{margin:8px 0;padding:6px 12px;border-left:3px solid var(--baseline);color:var(--ink-2)}
.table-scroll{overflow-x:auto}
table.md-table{width:100%;border-collapse:collapse;font-size:12.5px;margin:8px 0}
table.md-table th{text-align:left;color:var(--ink-2);font-weight:600;border-bottom:1px solid var(--baseline);padding:5px 6px}
table.md-table td{padding:6px;border-bottom:1px solid var(--grid);vertical-align:top}
footer{font-size:12px;color:var(--ink-3);text-align:center;margin-top:22px}
@media (max-width: 980px){
  .hero{grid-template-columns:1fr}
  .goal-grid{grid-template-columns:1fr}
  .kpis{grid-template-columns:repeat(2,1fr)}
  .stepper{grid-template-columns:repeat(2,1fr)}
  .cols{grid-template-columns:1fr}
  .sig-grid{grid-template-columns:1fr}
}
"""

JS = r"""
(function(){
  var root = document.documentElement;
  try {
    var t = localStorage.getItem('mtk-theme');
    if (t === 'dark' || t === 'light') root.setAttribute('data-theme', t);
  } catch(e){}
  var btn = document.getElementById('themeBtn');
  if (btn) btn.addEventListener('click', function(){
    var cur = root.getAttribute('data-theme');
    var dark = cur ? cur === 'dark' : window.matchMedia('(prefers-color-scheme: dark)').matches;
    var next = dark ? 'light' : 'dark';
    root.setAttribute('data-theme', next);
    try { localStorage.setItem('mtk-theme', next); } catch(e){}
  });
  document.querySelectorAll('details[data-key]').forEach(function(d){
    var k = 'mtk-det-' + d.getAttribute('data-key');
    try {
      var v = localStorage.getItem(k);
      if (v === '1') d.open = true;
      else if (v === '0') d.open = false;
    } catch(e){}
    d.addEventListener('toggle', function(){
      try { localStorage.setItem(k, d.open ? '1' : '0'); } catch(e){}
    });
  });
  (function(){
    var list = document.getElementById('roundsList');
    var pager = document.getElementById('roundPager');
    if (!list || !pager) return;
    var items = Array.prototype.slice.call(list.children);
    var size = parseInt(list.getAttribute('data-page-size') || '10', 10) || 10;
    var total = Math.max(1, Math.ceil(items.length / size));
    var cur = 1;
    try {
      var saved = parseInt(localStorage.getItem('mtk-round-page') || '1', 10);
      if (saved >= 1) cur = saved;
    } catch(e){}
    if (cur > total) cur = total;
    function render(){
      if (cur < 1) cur = 1;
      if (cur > total) cur = total;
      for (var i = 0; i < items.length; i++) {
        var p = Math.floor(i / size) + 1;
        items[i].style.display = (p === cur) ? '' : 'none';
      }
      pager.innerHTML = '';
      function mk(label, page, disabled, isCur){
        var b = document.createElement('button');
        b.type = 'button';
        b.textContent = label;
        if (disabled) b.disabled = true;
        if (isCur) b.className = 'cur';
        b.addEventListener('click', function(){ cur = page; save(); render(); });
        return b;
      }
      function save(){ try { localStorage.setItem('mtk-round-page', String(cur)); } catch(e){} }
      pager.appendChild(mk('« 首页', 1, cur === 1, false));
      pager.appendChild(mk('‹ 上一页', cur - 1, cur === 1, false));
      var info = document.createElement('span');
      info.className = 'pg-info';
      info.textContent = '第 ' + cur + ' / ' + total + ' 页 · 共 ' + items.length + ' 条';
      pager.appendChild(info);
      pager.appendChild(mk('下一页 ›', cur + 1, cur === total, false));
      pager.appendChild(mk('末页 »', total, cur === total, false));
      var start = Math.max(1, cur - 2), end = Math.min(total, cur + 2);
      if (start > 1) pager.appendChild(mk('1', 1, false, cur === 1));
      if (start > 2) pager.appendChild(document.createTextNode('…'));
      for (var n = start; n <= end; n++) {
        if (n === 1 && start === 1 && false) continue;
        pager.appendChild(mk(String(n), n, false, n === cur));
      }
      if (end < total - 1) pager.appendChild(document.createTextNode('…'));
      if (end < total) pager.appendChild(mk(String(total), total, false, cur === total));
    }
    render();
  })();
})();
"""


def badge(kind, label, icon=None):
    icons = {"done": "✓", "active": "●", "pending": "○", "optional": "◆", "good": "✓", "critical": "✕", "warning": "!", "muted": "?"}
    ic = icon if icon is not None else icons.get(kind, "•")
    cls = kind if kind in ("good", "critical", "warning", "muted", "done", "active", "pending", "optional") else "muted"
    return '<span class="pill %s">%s %s</span>' % (cls, ic, esc(label))


def main():
    rm = parse_roadmap()
    stages = rm["stages"]
    latest_path = AUTO / "latest.txt"
    latest = parse_report_text(read(latest_path))
    now = time.strftime("%Y-%m-%d %H:%M:%S")
    hostname = os.uname().nodename

    done_n = sum(1 for s in stages if s["kind"] == "done")
    opt_n = sum(1 for s in stages if s["kind"] == "optional")
    total_n = len(stages) or 1
    cur_stage = next((s for s in stages if s["kind"] == "active"), None)
    if cur_stage is None:
        cur_stage = next((s for s in stages if s["kind"] == "pending"), None)
    if cur_stage is None:
        cur_stage = next((s for s in stages if s["kind"] == "optional"), None)
    if cur_stage is None and stages:
        cur_stage = stages[-1]
    ls = loop_state()
    cs = claude_status()

    # ---------- prominent live band: background claude status ----------
    live_right = ""
    if cs["running"]:
        live_kind = "running"
        live_title = "后台 Claude：正在开发中"
        if cs.get("rounds_max"):
            live_sub = "第 %d/%d 轮 · 启动于 %s · 已运行 %s" % (
                cs["round"] or 1, cs["rounds_max"], (cs["start_ts"] or "—")[11:] or "—", fmt_dur(cs["elapsed"]))
        else:
            live_sub = "同 boot 第 %d 轮（连续续跑，不重启）· 启动于 %s · 已运行 %s" % (
                cs["round"] or 1, (cs["start_ts"] or "—")[11:] or "—", fmt_dur(cs["elapsed"]))
        if cs["newest_age"] >= 0:
            live_right = ('<div class="live-right"><div class="live-metric">最近文件改动 <strong>%s前</strong></div>'
                          '<div class="live-path mono">%s</div></div>'
                          % (fmt_dur(cs["newest_age"]), esc(cs["newest_path"])))
    elif (LOOP / "REBOOTING").exists():
        live_kind = "reboot"
        live_title = "后台 Claude：等待重启验证"
        live_sub = "已部署新 kext 并发出重启（REBOOTING 标记）；重启后由登录任务自动继续"
    elif ls.get("verify_pending"):
        live_kind = "reboot"
        live_title = "后台 Claude：待重启验证（手动档）"
        live_sub = "新 kext 已部署并写入 VERIFY-PENDING，等待手动重启验证（sh tools/auto_reboot.sh --force 或手动重启）；重启后自动继续"
    elif (LOOP / "stop").exists():
        live_kind = "paused"
        live_title = "后台 Claude：已暂停（stop 标记）"
        live_sub = "移除 .tmp/auto-loop/stop 后，下次登录或手动 kickstart 会恢复自动续跑"
    elif ls.get("budget", 1) <= 0:
        live_kind = "paused"
        live_title = "后台 Claude：已停止（重启配额用完）"
        live_sub = "补充配额 .tmp/auto-loop/reboot_budget 并移除 stop 后可恢复"
    elif ls["enabled"]:
        live_kind = "idle"
        live_title = "后台 Claude：空闲"
        live_sub = "同 boot 连续续跑（不重启）：每轮更新 progress.md 即自动开始下一轮；无进展/异常时进入空闲并周期重试"
    else:
        live_kind = "idle"
        live_title = "后台 Claude：未启用"
        live_sub = "缺少 .tmp/auto-loop/enabled 标记"
    if not live_right and cs["last_end_ts"]:
        live_right = ('<div class="live-right"><div class="live-metric">最近一轮结束 <strong>%s</strong> · round %d · rc=%s</div>'
                      '<div class="live-path mono">%s</div></div>'
                      % (esc(cs["last_end_ts"][11:]), cs["last_round"], esc(cs["last_rc"]), esc(cs["last_state_line"])))
    live_block = ('<section class="card live-card %s" aria-live="polite">'
                  '<div class="live-left"><span class="live-dot"></span><div>'
                  '<div class="live-title">%s</div><div class="live-sub">%s</div></div></div>%s</section>'
                  % (live_kind, esc(live_title), esc(live_sub), live_right))

    # ---------- history table ----------
    hist = []
    for p in sorted(glob.glob(str(AUTO / "report-*.txt")), key=os.path.getmtime, reverse=True)[:8]:
        r = parse_report_text(read(p))
        if r:
            hist.append(r)

    # ---------- hero ----------
    if latest:
        role, icon, _ = verdict_role(latest["verdict"])
        hero_status = (
            '<div class="hero-status %s">'
            '<div class="s-icon">%s</div>'
            '<div><div class="s-label">最新自动检查 · %s</div>'
            '<div class="s-text">%s</div>'
            '<div class="s-detail">%s</div></div></div>'
            % (role, icon, esc(latest["time"] or "—"), esc(latest["verdict"] or "UNKNOWN"), esc(latest["detail"] or ""))
        )
    else:
        hero_status = ('<div class="hero-status muted"><div class="s-icon">?</div>'
                       '<div><div class="s-label">最新自动检查</div><div class="s-text">尚无报告</div>'
                       '<div class="s-detail">运行 sh tools/p1_autocheck.sh 或重启后由 LaunchAgent 自动生成</div></div></div>')

    plan_items = latest_next_plan(ls["progress"])
    if plan_items:
        next_txt = "；".join(plan_items[:4])
    elif latest and latest["hints"]:
        next_txt = "；".join(latest["hints"][:2])
    elif latest and latest["verdict"] == "PASS":
        next_txt = "P1 通过 → 按路线图进入 P2（mwx(4) 硬件 bring-up）"
    elif cur_stage:
        next_txt = "当前阶段验收：%s" % re.sub(r"[*`]", "", cur_stage["acceptance"])
    else:
        next_txt = "—"

    if cur_stage:
        cur_label = {"optional": "可选阶段", "pending": "下一阶段目标"}.get(cur_stage["kind"], "当前阶段")
        hero_block = (
            '<section class="card hero">'
            '<div class="hero-main"><div class="hero-label">%s</div>'
            '<div class="hero-value">%s · %s</div>'
            '<div class="hero-sub">%s</div></div>'
            '%s'
            '<div class="hero-next"><strong>下一步：</strong>%s</div>'
            '</section>'
            % (cur_label, esc(cur_stage["id"]), esc(cur_stage["title"]), esc(cur_stage["full_status"]), hero_status, esc(next_txt))
        )
    else:
        hero_block = '<section class="card hero">%s</section>' % hero_status

    # ---------- P7 已达成：下线 Intel 单流对比卡片，保留多流 Wi-Fi vs 有线测速 ----------
    goal_block = parallel_bench_html(load_parallel_benches())

    # ---------- KPI tiles ----------
    pct = int(round(100.0 * done_n / total_n))
    t1 = ('<div class="tile"><div class="t-label">阶段进度</div>'
          '<div class="t-value">%d / %d</div>'
          '<div class="t-sub">阶段已完成%s</div>'
          '<div class="meter" role="img" aria-label="阶段进度 %d%%"><i style="width:%d%%"></i></div></div>'
          % (done_n, total_n, ("（另有 %d 个按需阶段）" % opt_n) if opt_n else "", pct, pct))

    if latest and latest["kext_loaded"] is not None:
        krole = "good" if latest["kext_loaded"] else "critical"
        ktxt = "已加载" if latest["kext_loaded"] else "未加载"
        ksub = "com.tomheaven.AirportMtk7922"
    else:
        krole, ktxt, ksub = "muted", "无数据", "尚未采集"
    t2 = ('<div class="tile"><div class="t-label">MT7922 kext</div>'
          '<div class="t-value small">%s</div>'
          '<div class="t-status"><span class="dot %s"></span>%s</div>'
          '<div class="t-sub mono">%s</div></div>' % (esc(ktxt), krole, esc(ktxt), esc(ksub)))

    p2_attrs = {a["name"]: a["val"] for a in (latest["p2"] if latest else [])}
    stub_ports = [p for p in (latest["wifi_ports"] if latest else []) if p["stub"]]
    if p2_attrs.get("MtkInterface") == "disabled-p2":
        t3 = ('<div class="tile"><div class="t-label">stub Wi-Fi 接口</div>'
              '<div class="t-value small">P2 暂停发布</div>'
              '<div class="t-status"><span class="dot muted"></span>○ 保护 Intel 默认 Wi-Fi（-mtkif 可开启）</div></div>')
    elif stub_ports:
        sp = stub_ports[0]
        t3 = ('<div class="tile"><div class="t-label">第二个 Wi-Fi 接口</div>'
              '<div class="t-value small mono">%s · %s</div>'
              '<div class="t-status"><span class="dot good"></span>✓ 已出现</div></div>'
              % (esc(sp["dev"]), esc(sp["mac"])))
    else:
        t3 = ('<div class="tile"><div class="t-label">第二个 Wi-Fi 接口</div>'
              '<div class="t-value small">未出现</div>'
              '<div class="t-status"><span class="dot critical"></span>✕ 尚无 stub MAC 端口</div></div>')

    intel_port = next((p for p in ((latest or {}).get("wifi_ports") or []) if not p["stub"]), None)
    intel_ok = bool(latest and latest["itl_loaded"]) and intel_port is not None
    if latest and latest["itl_loaded"] is not None:
        irole = "good" if intel_ok else "critical"
        if intel_ok:
            itxt = "%s 正常" % intel_port["dev"]
        else:
            itxt = "已加载但未见 Intel 端口" if latest["itl_loaded"] else "未加载"
    else:
        irole, itxt = "muted", "无数据"
    t4 = ('<div class="tile"><div class="t-label">Intel 网卡（对照）</div>'
          '<div class="t-value small">%s</div>'
          '<div class="t-status"><span class="dot %s"></span>%s</div>'
          '<div class="t-sub mono">AirportItlwm 14.4</div></div>' % (esc(itxt), irole, esc(itxt)))

    if ls["enabled"] and not ls["stop"]:
        lrole, ltxt = ("warning" if (ls["deploy_blocked"] or ls["reboot_needed"]) else "good"), "运行中"
    elif ls["stop"]:
        lrole, ltxt = "warning", "已暂停（stop）"
    else:
        lrole, ltxt = "muted", "未启用"
    t5 = ('<div class="tile"><div class="t-label">自动闭环</div>'
          '<div class="t-value small">%d 次续跑</div>'
          '<div class="t-status"><span class="dot %s"></span>%s</div>'
          '<div class="t-sub">%s</div></div>'
          % (ls["claude_runs"], lrole, esc(ltxt),
             "权限就绪" if ls["privileges"] else "免密挂载/重启权限待授权"))

    b = ls["budget"]; bi = max(ls["budget_init"], 1)
    brole = "good" if b > 0 else "critical"
    blabel = "剩余 %d 次" % b if b > 0 else "已用完，停止自动重启"
    bpct = int(round(100.0 * max(0, min(b, bi)) / bi))
    t6 = ('<div class="tile"><div class="t-label">重启配额</div>'
          '<div class="t-value">%d<span style="font-size:15px;color:var(--ink-2);font-weight:500"> / %d</span></div>'
          '<div class="t-status"><span class="dot %s"></span>%s</div>'
          '<div class="t-sub">每次自动重启 -1，为 0 停止</div>'
          '<div class="meter" role="img" aria-label="重启配额 %d/%d"><i style="width:%d%%"></i></div></div>'
          % (b, bi, brole, esc(blabel), b, bi, bpct))

    kpis = '<section class="kpis">%s%s%s%s%s%s</section>' % (t1, t2, t3, t4, t5, t6)

    # ---------- stepper ----------
    steps_html = []
    for s in stages:
        cls = "step" + (" current" if cur_stage and s["id"] == cur_stage["id"] else "")
        is_cur = bool(cur_stage and s["id"] == cur_stage["id"])
        suffix = (" · " + {"optional": "可选", "pending": "下一阶段"}.get(s["kind"], "当前")) if is_cur else ""
        steps_html.append(
            '<li class="%s"><div class="s-id">%s%s</div><div class="s-title">%s</div>%s</li>'
            % (cls, esc(s["id"]), suffix, esc(s["title"]), badge(s["kind"], s["label"]))
        )
    stepper = ('<section class="card"><h2>路线图进度</h2>'
               '<ol class="stepper">%s</ol></section>' % "".join(steps_html))

    # ---------- per-boot / per-round progress list (progress.md) ----------
    entries = parse_progress_entries(ls["progress"])
    r_items = []
    for e in reversed(entries):
        when = (e["date"][5:] + " " + e["time"]).strip() if e["date"] else ""
        subs = []
        for b in e["summary"]:
            txt = b if len(b) <= 220 else b[:217] + "…"
            subs.append('<div class="r-sub">%s</div>' % md_inline(txt))
        if not subs and e["body"].strip():
            first = e["body"].strip().splitlines()[0].strip()
            subs.append('<div class="r-sub">%s</div>' % md_inline(first[:220]))
        r_items.append('<li><div class="r-head"><span class="r-time">%s</span>'
                       '<span class="r-title">%s</span></div>%s</li>'
                       % (esc(when), md_inline(e["title"]), "".join(subs)))
    rounds_block = ('<section class="card"><h2>每轮重启后的进展 <span class="sub">· 共 %d 轮 · 每页 10 条 · 最新在上</span></h2>%s</section>'
                    % (len(entries),
                       ('<ol class="rounds" id="roundsList" data-page-size="10">%s</ol>'
                        '<div class="pager" id="roundPager"></div>') % "".join(r_items) if r_items
                       else '<p class="sub">（progress.md 暂无轮次记录）</p>'))

    # ---------- signals ----------
    sig_items = []
    if latest:
        def sig(name, ok, txt_ok="有", txt_no="无", neutral=False):
            ic = 'n' if neutral else ('ok' if ok else 'no')
            mark = '·' if neutral else ('✓' if ok else '✕')
            st = txt_ok if ok else txt_no
            return ('<div class="sig"><span class="ic %s">%s</span>'
                    '<span class="nm">%s</span><span class="st">%s</span></div>' % (ic, mark, esc(name), esc(st)))
        sig_items.append(sig("kext 已加载 (com.tomheaven.AirportMtk7922)", bool(latest["kext_loaded"]), "是", "否"))
        sig_items.append(sig("IORegistry: AirportMtk7922 实例", bool(latest["airport_inst"]), "存在", "不存在"))
        sig_items.append(sig("IORegistry: MtkPCIEDeviceWrapper", bool(latest["wrapper"]), "存在", "不存在"))
        sig_items.append(sig("Intel 网卡 kext (AirportItlwm)", bool(latest["itl_loaded"]), "已加载", "未加载"))
        for sg in latest["signals"]:
            positive = any(k in sg["name"] for k in ("stub attach", "net80211 attached", "ieee80211_ifattach", "hwProbe 日志", "B1/B3 ok", " ok ("))
            ok = sg["ok"] if positive else (not sg["ok"])
            label_txt = ("有" if sg["ok"] else "无")
            sig_items.append(sig("内核日志 · " + sg["name"], ok, label_txt, label_txt))
        for pp in latest.get("p2", []):
            ok2 = pp["val"] not in ("未上报", "")
            sig_items.append(sig("P2 " + pp["name"], ok2, pp["val"], pp["val"]))
        sig_items.append(sig("panic 诊断报告（近 24h）", not latest["panic"],
                             "无" if not latest["panic"] else "发现 %d 条" % len(latest["panic"]), "无"))
        sig_html = '<div class="sig-grid">%s</div>' % "".join(sig_items)
        hints_html = ""
        if latest["hints"]:
            hints_html = '<div class="hintbox"><strong>分析提示</strong><ul>%s</ul></div>' % "".join(
                "<li>%s</li>" % md_inline(h) for h in latest["hints"])
        cur_acc = ""
        if cur_stage:
            cur_acc = ('<div class="hintbox"><strong>%s 验收标准</strong><div>%s</div></div>'
                       % (esc(cur_stage["id"]), md_inline(cur_stage["acceptance"])))
        sig_title = "当前检查明细 · 最近一次自动检查 %s · %s" % (latest["time"] or "—", latest["verdict"] or "UNKNOWN")
        signals_block = ('<details class="card-det" data-key="signals"><summary>%s</summary>'
                         '<div class="body">%s%s%s</div></details>'
                         % (esc(sig_title), sig_html, hints_html, cur_acc))
    else:
        signals_block = ('<details class="card-det" data-key="signals"><summary>当前检查明细</summary>'
                         '<div class="body"><p class="sub">尚无检查报告。重启后 LaunchAgent 会自动生成；也可手动运行 <code>sh tools/p1_autocheck.sh</code>。</p></div></details>')

    # ---------- history ----------
    hrows = []
    for r in hist:
        role, icon, _ = verdict_role(r["verdict"])
        hrows.append('<tr><td class="num">%s</td><td>%s</td><td>%s</td></tr>'
                     % (esc((r["time"] or "")[5:16]), badge(role, r["verdict"] or "UNKNOWN", icon), esc(r["detail"])))
    hist_block = ('<section class="card"><h2>检查历史</h2>'
                  + ('<table class="tbl"><thead><tr><th>时间</th><th>结论</th><th>说明</th></tr></thead><tbody>%s</tbody></table>' % "".join(hrows)
                     if hrows else '<p class="sub">暂无历史报告</p>') + '</section>')

    # ---------- auto loop ----------
    def mark(ok, yes, no):
        return badge("good" if ok else "muted", yes if ok else no, "✓" if ok else "○")
    loop_rows = [
        ("LaunchAgent 自动继续", mark(ls["agent_installed"], "已安装", "未安装")),
        ("续跑开关 enabled", mark(ls["enabled"], "开启", "关闭")),
        ("stop 标记", mark(not ls["stop"], "无", "存在（已暂停）")),
        ("挂载/重启权限（sudoers）", mark(ls["privileges"], "就绪", "待授权")),
        ("DEPLOY-BLOCKED", mark(not ls["deploy_blocked"], "无", "存在（U 盘 EFI 写入被阻塞）")),
        ("REBOOT-NEEDED", mark(not ls["reboot_needed"], "无", "存在（需手动重启）")),
        ("验证模式 verify-mode", badge("muted", ls.get("verify_mode", "auto"), "·")),
        ("VERIFY-PENDING", mark(not ls.get("verify_pending"), "无", "存在（等待手动重启验证）")),
        ("重启配额", badge("good" if ls["budget"] > 0 else "critical",
                           "%d / %d 剩余" % (ls["budget"], ls["budget_init"]),
                           "✓" if ls["budget"] > 0 else "✕")),
    ]
    kv = "".join('<div class="k">%s</div><div class="v">%s</div>' % (esc(k), v) for k, v in loop_rows)
    priv_hint = ""
    if not ls["privileges"]:
        priv_hint = ('<div class="hintbox">自动挂载 U 盘 EFI 与自动重启需要一次授权：在终端执行 '
                     '<code>sudo sh tools/install-autoloop-privileges.sh</code></div>')
    log_tail = ""
    if ls["state_log"]:
        log_tail = '<h3>最近状态日志</h3><pre class="code">%s</pre>' % esc("\n".join(ls["state_log"]))
    run_tail = ""
    if ls["last_run_tail"]:
        run_tail = '<h3>最近一次 Claude 续跑输出（%s 尾部）</h3><pre class="code">%s</pre>' % (
            esc(ls["last_run"]), esc(ls["last_run_tail"]))
    loop_block = ('<section class="card"><h2>自动闭环</h2><div class="kv">%s</div>%s%s%s</section>'
                  % (kv, priv_hint, log_tail, run_tail))

    # ---------- collapsible sections ----------
    def det(key, title, body_html, open_default=False):
        op = " open" if open_default else ""
        return ('<details data-key="%s"%s><summary>%s</summary><div class="body">%s</div></details>'
                % (esc(key), op, esc(title), body_html))

    cur_body = ""
    if cur_stage:
        cur_body = md_to_html("**%s %s** — %s\n\n**验收标准**：%s\n\n**阶段内容**：%s\n\n**工期**：%s"
                              % (cur_stage["id"], cur_stage["title"], cur_stage["full_status"],
                                 cur_stage["acceptance"], cur_stage["content"], cur_stage["duration"]))
    raw_body = '<pre class="raw">%s</pre>' % esc(read(latest_path) or "（尚无报告）")
    prog_body = md_to_html(ls["progress"]) if ls["progress"].strip() else '<p class="sub">（尚无 progress.md）</p>'
    loop_doc = (
        "<p>闭环流程：<strong>登录 → LaunchAgent <code>com.tomheaven.mtk7922.autoloop</code> 常驻运行 "
        "<code>tools/auto_loop.sh</code> → 每 boot 首次 <code>tools/p1_autocheck.sh</code> 采集/分析/刷新面板 → "
        "同 boot 内连续无头 <code>claude -p --resume</code> 续跑（不重启，每轮更新 progress.md 即开下一轮）→ "
        "仅当到达「新 kext 真机验证点」才 <code>deploy_usb.sh</code> + <code>auto_reboot.sh</code>。"
        "重启只用于真机验证，不会用于续轮次。</strong></p>"
        "<ul><li>开关：<code>.tmp/auto-loop/enabled</code>（存在即启用）；暂停：<code>touch .tmp/auto-loop/stop</code></li>"
        "<li>报告：<code>.tmp/p1-auto/latest.txt</code>、历史 <code>report-*.txt</code>、原始 <code>raw-*.txt</code></li>"
        "<li>状态：<code>.tmp/auto-loop/state.log</code>、<code>progress.md</code>、<code>run-*.out</code></li>"
        "<li>一次性授权（挂载 U 盘 EFI + 重启）：<code>sudo sh tools/install-autoloop-privileges.sh</code></li></ul>"
    )
    details_html = "".join([
        det("current", "阶段验收标准与下一步（%s）" % (cur_stage["id"] + " " + cur_stage["title"] if cur_stage else "—"), cur_body, open_default=True),
        det("goals", "完整开发目标（背景 / 目标 / 非目标）", md_to_html(rm["goals"]), open_default=False),
        det("roadmap", "完整路线图 P0–P10（含每阶段验收标准与风险）", md_to_html(rm["roadmap"]) + md_to_html(rm["risks"]), open_default=False),
        det("arch", "架构、命名规范与参考实现", md_to_html(rm["arch"]) + md_to_html(rm["refs"]), open_default=False),
        det("tree", "目录结构、固件与许可证", md_to_html(rm["tree"]), open_default=False),
        det("progress", "自动续跑进度记录（progress.md）", prog_body, open_default=False),
        det("raw", "最近一次自动检查报告原文", raw_body, open_default=False),
        det("loop", "自动闭环说明与文件位置", loop_doc, open_default=False),
        det("changes", "变更记录", md_to_html(rm["changes"]), open_default=False),
    ])

    page = """<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="refresh" content="5">
<title>AirportMtk7922 · 开发任务面板</title>
<style>%s</style>
</head>
<body>
<div class="wrap">
  <header class="top">
    <div>
      <div class="eyebrow">Hackintosh · macOS 14.8.5 Sonoma · MediaTek MT7922 (14c3:0616) · 与 Intel AirportItlwm 共存</div>
      <h1>AirportMtk7922 开发任务面板</h1>
    </div>
    <div class="top-right">
      <span class="updated">生成于 %s · 每 5 秒自动刷新</span>
      <button class="theme" id="themeBtn" type="button">切换明暗</button>
    </div>
  </header>
  %s
  %s
  %s
  %s
  %s
  %s
  %s
  <div class="cols">%s%s</div>
  <section class="card" style="margin-top:16px">
    <h2>开发目标与路线图（点击展开）</h2>
    %s
  </section>
  <footer>AirportMtk7922 · 数据来源 docs/ROADMAP.md 与 .tmp/p1-auto、.tmp/auto-loop、.tmp/bench · 由 tools/gen_dashboard.py 生成</footer>
</div>
<script>%s</script>
</body>
</html>
""" % (CSS, esc(now), live_block, hero_block, goal_block, kpis, stepper, rounds_block, signals_block, hist_block, loop_block, details_html, JS)

    tmp_out = str(OUT) + ".tmp"
    Path(tmp_out).write_text(page, encoding="utf-8")
    os.replace(tmp_out, OUT)
    print("gen_dashboard: wrote %s (%d bytes)" % (OUT, len(page.encode("utf-8"))))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
