#!/usr/bin/env python3
"""oc_forbidden.py — 管理 USB EFI OpenCore config.plist 中的 ForbiddenItlwm 条目。

仅用于对比测试（Intel AX210 vs MediaTek MT7922 启动重连）。只操作传入的 config.plist，
写前备份 .bak-forbidden；保持其他条目不变（若存在与 24.2–24.99 重叠且启用的
AirportItlwm* 条目，会将其 Enabled 置 False 并记录在输出中，避免 IOClass 冲突）。

用法:
  python3 -I tools/oc_forbidden.py <config.plist> add
  python3 -I tools/oc_forbidden.py <config.plist> remove
"""
import os
import plistlib
import shutil
import sys

ENTRY = {
    "Arch": "Any",
    "BundlePath": "ForbiddenItlwm.kext",
    "Comment": "ForbiddenItlwm | macOS 15 Sequoia (Intel AX210 comparison)",
    "Enabled": True,
    "ExecutablePath": "Contents/MacOS/ForbiddenItlwm",
    "MaxKernel": "24.99.99",
    "MinKernel": "24.2.0",
    "PlistPath": "Contents/Info.plist",
}
TARGET_LO = (24, 2, 0)
TARGET_HI = (24, 99, 99)


def kver(s, default):
    if not s:
        return default
    try:
        parts = [int(x) for x in str(s).split(".")]
    except ValueError:
        return default
    while len(parts) < 3:
        parts.append(0)
    return tuple(parts[:3])


def overlaps_24(e):
    lo = kver(e.get("MinKernel", ""), (0, 0, 0))
    hi = kver(e.get("MaxKernel", ""), (999, 0, 0))
    return lo <= TARGET_HI and hi >= TARGET_LO


def save(path, d, changed):
    if not changed:
        print("oc_forbidden: no changes")
        return
    bak = path + ".bak-forbidden"
    if not os.path.exists(bak):
        shutil.copyfile(path, bak)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        plistlib.dump(d, f, fmt=plistlib.FMT_XML, sort_keys=False)
    with open(tmp, "rb") as f:
        plistlib.load(f)
    os.replace(tmp, path)
    print("oc_forbidden: updated", path)


def main():
    if len(sys.argv) != 3 or sys.argv[2] not in ("add", "remove"):
        print(__doc__)
        return 2
    path, action = sys.argv[1], sys.argv[2]
    with open(path, "rb") as f:
        d = plistlib.load(f)
    add = d.setdefault("Kernel", {}).setdefault("Add", [])
    changed = False
    if action == "add":
        for e in add:
            if e.get("BundlePath") == ENTRY["BundlePath"]:
                for k, v in ENTRY.items():
                    if e.get(k) != v:
                        e[k] = v
                        changed = True
        if not any(e.get("BundlePath") == ENTRY["BundlePath"] for e in add):
            add.append(dict(ENTRY))
            changed = True
        # 防止旧 AirportItlwm* 在 Darwin 24 与 ForbiddenItlwm 的 IOClass=AirportItlwm 冲突
        for e in add:
            bp = e.get("BundlePath", "")
            if bp != ENTRY["BundlePath"] and bp.startswith("AirportItlwm") and \
                    e.get("Enabled", False) and overlaps_24(e):
                e["Enabled"] = False
                changed = True
                print("oc_forbidden: disabled overlapping", bp)
    else:
        before = len(add)
        add[:] = [e for e in add if e.get("BundlePath") != ENTRY["BundlePath"]]
        changed = len(add) != before
    save(path, d, changed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
