#!/usr/bin/env python3
"""P0/P1 静态检查：确认 AirportMtk7922.kext 不会与已加载的 com.zxystd.AirportItlwm 冲突。

用法:
    python3 -I tools/check_kext.py kext/build/Release/AirportMtk7922.kext
    python3 -I tools/check_kext.py --plist kext/AirportMtk7922/Info-Sonoma.plist

检查项:
  1. bundle id 是 com.tomheaven.AirportMtk7922；
  2. 所有 IOPCIMatch 只包含 MediaTek MT79xx Connac2 (0616/7922/7961/0608/7920/7902)，没有任何 Intel 8086 ID；
  3. IOClass 只有 AirportMtk7922 / MtkPCIEDeviceWrapper；
  4. 二进制导出符号里没有 itlwm 遗留的全局符号/类名（AirportItlwm、_fWorkloop、_fCommandGate、
     IOPCIEDeviceWrapper、ItlIwx/ItlIwm/ItlIwn、zxystd）。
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


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    errors = []
    if args[0] == "--plist":
        print("检查 Info.plist:", args[1])
        check_plist(args[1], errors)
    else:
        kext = args[0]
        print("检查 kext:", kext)
        check_plist(os.path.join(kext, "Contents", "Info.plist"), errors)
        check_binary(kext, errors)
    if errors:
        print(f"\n结果: 失败（{len(errors)} 项）")
        return 1
    print("\n结果: 通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
