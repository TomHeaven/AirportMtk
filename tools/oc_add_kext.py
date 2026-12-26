#!/usr/bin/env python3
"""oc_add_kext.py — 幂等地确保 OpenCore config.plist 的 Kernel->Add 含按系统版本选择的
AirportMtk7922 条目：

  - AirportMtk7922.kext          macOS 14 Sonoma  (Darwin 23.4+ .. 23.x)
  - AirportMtk7922-Sequoia.kext  macOS 15 Sequoia (Darwin 24.2+ .. 24.x)

OpenCore 通过 Kernel->Add 的 MinKernel/MaxKernel 选择对应版本，同一时刻只注入一个
（两个 bundle 内部 CFBundleIdentifier 相同，均为 com.tomheaven.AirportMtk7922）。

用法: python3 -I tools/oc_add_kext.py <config.plist>
"""
import os
import plistlib
import shutil
import sys

ENTRIES = [
    {
        "Arch": "Any",
        "BundlePath": "AirportMtk7922.kext",
        "Comment": "AirportMtk7922 | macOS 14 Sonoma (14.4+)",
        "Enabled": True,
        "ExecutablePath": "Contents/MacOS/AirportMtk7922",
        "MaxKernel": "23.99.99",
        "MinKernel": "23.4.0",
        "PlistPath": "Contents/Info.plist",
    },
    {
        "Arch": "Any",
        "BundlePath": "AirportMtk7922-Sequoia.kext",
        "Comment": "AirportMtk7922 | macOS 15 Sequoia (15.2+)",
        "Enabled": True,
        "ExecutablePath": "Contents/MacOS/AirportMtk7922",
        "MaxKernel": "24.99.99",
        "MinKernel": "24.2.0",
        "PlistPath": "Contents/Info.plist",
    },
]


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    with open(path, "rb") as f:
        d = plistlib.load(f)
    add = d.setdefault("Kernel", {}).setdefault("Add", [])
    changed = False
    for ent in ENTRIES:
        found = False
        for e in add:
            if e.get("BundlePath") == ent["BundlePath"]:
                found = True
                for k, v in ent.items():
                    if e.get(k) != v:
                        e[k] = v
                        changed = True
        if not found:
            add.append(dict(ent))
            changed = True
    if changed:
        bak = path + ".bak-auto"
        if not os.path.exists(bak):
            shutil.copyfile(path, bak)
        tmp = path + ".tmp"
        with open(tmp, "wb") as f:
            plistlib.dump(d, f, fmt=plistlib.FMT_XML, sort_keys=False)
        # sanity re-read
        with open(tmp, "rb") as f:
            d2 = plistlib.load(f)
        bps = {e.get("BundlePath") for e in d2["Kernel"]["Add"]}
        assert all(ent["BundlePath"] in bps for ent in ENTRIES)
        os.replace(tmp, path)
        print("oc_add_kext: entries updated in %s" % path)
    else:
        print("oc_add_kext: entries already up to date")
    return 0


if __name__ == "__main__":
    sys.exit(main())
