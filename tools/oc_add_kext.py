#!/usr/bin/env python3
"""oc_add_kext.py — 幂等地确保 OpenCore config.plist 的 Kernel->Add 含 AirportMtk7922.kext 条目。

用法: python3 -I tools/oc_add_kext.py <config.plist>
"""
import os
import plistlib
import shutil
import sys

ENTRY = {
    "Arch": "Any",
    "BundlePath": "AirportMtk7922.kext",
    "Comment": "P1 stub | AirportMtk7922.kext",
    "Enabled": True,
    "ExecutablePath": "Contents/MacOS/AirportMtk7922",
    "MaxKernel": "",
    "MinKernel": "23.4.0",
    "PlistPath": "Contents/Info.plist",
}


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    with open(path, "rb") as f:
        d = plistlib.load(f)
    add = d.setdefault("Kernel", {}).setdefault("Add", [])
    changed = False
    found = False
    for e in add:
        if e.get("BundlePath") == ENTRY["BundlePath"]:
            found = True
            for k, v in ENTRY.items():
                if e.get(k) != v:
                    e[k] = v
                    changed = True
    if not found:
        add.append(dict(ENTRY))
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
        assert any(e.get("BundlePath") == ENTRY["BundlePath"] for e in d2["Kernel"]["Add"])
        os.replace(tmp, path)
        print("oc_add_kext: entry updated in %s" % path)
    else:
        print("oc_add_kext: entry already up to date")
    return 0


if __name__ == "__main__":
    sys.exit(main())
