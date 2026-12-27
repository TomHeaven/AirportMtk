#!/usr/bin/env python3
"""P0/P1 静态检查：确认 AirportMtk7922.kext 不会与已加载的 com.zxystd.AirportItlwm 冲突。

用法:
    python3 -I tools/check_kext.py kext/build/sonoma-Release/AirportMtk7922.kext
    python3 -I tools/check_kext.py --plist kext/AirportMtk7922/Info-Sonoma.plist
    python3 -I tools/check_kext.py --source   # 仅源码级 WTBL 嵌套 TLV 静态检查

检查项:
  1. bundle id 是 com.tomheaven.AirportMtk7922；
  2. 所有 IOPCIMatch 只包含 MediaTek MT79xx Connac2/Connac3 (0616/7922/7961/0608/7920/7902/7925/0717)，没有任何 Intel 8086 ID；
  3. IOClass 只有 AirportMtk7922 / MtkPCIEDeviceWrapper；
  4. 二进制导出符号里没有 itlwm 遗留的全局符号/类名（AirportItlwm、_fWorkloop、_fCommandGate、
     IOPCIEDeviceWrapper、ItlIwx/ItlIwm/ItlIwn、zxystd）；
  5. 源码里的 WTBL 嵌套 TLV 编码正确（STA_REC_WTBL 外框按 sizeof(*wtbl) 追加、随后 mtk_append_tlv
     追加嵌套 TLV，并用 wtbl->h.len = off - wstart 回填总长）。2026-12-25 修复的硬件 CCMP offload
     回归即源于此处的预分配零空洞 bug，用静态检查防止回退。
"""
import os
import plistlib
import re
import subprocess
import sys

BUNDLE_ID = "com.tomheaven.AirportMtk7922"
ALLOWED_PCI = {
    "0x061614c3", "0x792214c3",  # MT7922 / RZ616
    "0x796114c3", "0x060814c3",  # MT7921 / MT7921K
    "0x792014c3", "0x790214c3",  # MT7920 / MT7902
    "0x792514c3", "0x071714c3",  # MT7925 (Connac3)
}
ALLOWED_CLASSES = {"AirportMtk7922", "MtkPCIEDeviceWrapper"}
FORBIDDEN_SYMBOLS = [
    "AirportItlwm",
    "IOPCIEDeviceWrapper",
    "ItlHalService",
    "ItlDriverInfo",
    "ItlDriverController",
    "ItlIwx",
    "ItlIwm",
    "ItlIwn",
    "ItlNetworkUserClient",
    "_fWorkloop",
    "_fCommandGate",
    "zxystd",
]


def err(msg, errors):
    errors.append(msg)
    print("  FAIL:", msg)


def check_plist(plist_path, errors):
    with open(plist_path, "rb") as f:
        info = plistlib.load(f)
    bid = info.get("CFBundleIdentifier", "")
    print(f"  CFBundleIdentifier = {bid}")
    if bid != BUNDLE_ID:
        err(f"bundle id 应为 {BUNDLE_ID}，实际 {bid}", errors)
    pers = info.get("IOKitPersonalities", {})
    for name, p in pers.items():
        cls = p.get("IOClass")
        if cls not in ALLOWED_CLASSES:
            err(f"personality {name}: IOClass={cls} 不在允许列表 {sorted(ALLOWED_CLASSES)}", errors)
        match = p.get("IOPCIMatch")
        if match:
            ids = match.split()
            for i in ids:
                if i not in ALLOWED_PCI:
                    err(f"personality {name}: IOPCIMatch 含不允许的 ID {i}", errors)
            print(f"  personality {name}: class={cls} match={ids}")
        else:
            print(f"  personality {name}: class={cls} provider={p.get('IOProviderClass')}")
    if not pers:
        err("没有 IOKitPersonalities", errors)


def check_binary(kext_path, errors):
    exe = os.path.join(kext_path, "Contents", "MacOS", os.path.splitext(os.path.basename(kext_path))[0])
    if not os.path.exists(exe):
        err(f"找不到可执行文件 {exe}", errors)
        return
    out = subprocess.run(["nm", "-gU", exe], capture_output=True, text=True).stdout
    syms = [line.split()[-1] for line in out.splitlines() if line.strip()]
    print(f"  导出符号数: {len(syms)}")
    hits = [s for s in syms if any(k in s for k in FORBIDDEN_SYMBOLS)]
    for h in hits[:40]:
        err(f"遗留符号/类名: {h}", errors)
    if len(hits) > 40:
        print(f"  ... 其余 {len(hits) - 40} 个命中省略")
    # 字符串层面也检查：OSMetaClass 名称会以字符串形式出现在 __TEXT
    raw = open(exe, "rb").read()
    for pat in (b"com.zxystd", b"AirportItlwm"):
        if pat in raw:
            print(f"  WARN: 二进制字符串中出现 {pat.decode()}（注释/日志文本，非导出符号）")


def check_wtbl_nested_tlv(errors):
    """静态守卫 WTBL 嵌套 TLV 布局（见 2026-12-25 硬件 CCMP offload 修复）。

    规则：凡是以 `STA_REC_WTBL, sizeof(*wtbl)` 追加的 TLV，
      - 若同行后接 `+ sizeof(*wba)`（BA 内联单 TLV）→ 允许；
      - 否则必须是在 wstart 处追加的嵌套容器：前面有 `wstart = off`，且随后用
        `wtbl->h.len = htole16((uint16_t)(off - wstart))` 回填总长。
    任何其它预分配形式（旧的 `+ 48 + 12 + 12` / `+ sizeof(*gen)` 等）一律 FAIL，
    因为零填充空洞会让固件把嵌套 TLV 解析在 STA_REC_WTBL 之外。
    """
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    src_path = os.path.join(root, "kext", "AirportMtk7922", "hal_mwx", "MtkMwx.cpp")
    if not os.path.exists(src_path):
        err(f"WTBL 检查找不到源码 {src_path}", errors)
        return
    src = open(src_path, encoding="utf-8").read()
    pat = re.compile(r"STA_REC_WTBL,\s*sizeof\(\*wtbl\)\s*([^,\n]*)")
    sites = 0
    nested = 0
    bad = 0
    ms = list(pat.finditer(src))
    for idx, m in enumerate(ms):
        sites += 1
        tail = " ".join(m.group(1).split())
        line_no = src.count("\n", 0, m.start()) + 1
        if "+ sizeof(*wba)" in tail:
            continue
        nested += 1
        prev_end = ms[idx - 1].end() if idx > 0 else 0
        before = src[max(prev_end, m.start() - 1500):m.start()]
        next_start = ms[idx + 1].start() if idx + 1 < len(ms) else len(src)
        after = src[m.end():min(next_start, m.end() + 6000)]
        if tail != "":
            bad += 1
            err(f"MtkMwx.cpp:{line_no}: STA_REC_WTBL 预分配长度异常（'{tail}'），"
                f"嵌套 TLV 只能用 sizeof(*wtbl) 后逐个追加", errors)
            continue
        if "wstart = off" not in before:
            bad += 1
            err(f"MtkMwx.cpp:{line_no}: 嵌套 WTBL 缺少 wstart = off 起点记录", errors)
            continue
        if "wtbl->h.len = htole16((uint16_t)(off - wstart))" not in after:
            bad += 1
            err(f"MtkMwx.cpp:{line_no}: 嵌套 WTBL 未用 h.len = off - wstart 回填总长"
                f"（预分配空洞回归）", errors)
    print(f"  WTBL TLV 站点: {sites}（嵌套容器 {nested}，BA 内联 {sites - nested}，异常 {bad}）")
    if nested == 0:
        err("WTBL 检查未找到任何嵌套 WTBL TLV 站点（源码被改？）", errors)


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    errors = []
    if args[0] == "--plist":
        print("检查 Info.plist:", args[1])
        check_plist(args[1], errors)
    elif args[0] == "--source":
        print("检查源码: kext/AirportMtk7922/hal_mwx/MtkMwx.cpp")
        check_wtbl_nested_tlv(errors)
    else:
        kext = args[0]
        print("检查 kext:", kext)
        check_plist(os.path.join(kext, "Contents", "Info.plist"), errors)
        check_binary(kext, errors)
        check_wtbl_nested_tlv(errors)
    if errors:
        print(f"\n结果: 失败（{len(errors)} 项）")
        return 1
    print("\n结果: 通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
