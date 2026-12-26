#!/usr/bin/env python3
"""oc_bt_airport_patch.py — 为 OpenCore config.plist 配置 AirportMtkBt 蓝牙套件（参考 Arxusion/AirportMtkWlan Full Suite）。

用法: python3 -I tools/oc_bt_airport_patch.py <config.plist>

动作（幂等）:
  - 禁用 IntelBluetoothFirmware.kext / IntelBTPatcher.kext；
  - 移除旧的 SimpleMtkBtFw.kext / SimpleMtkBtPatcher.kext / BlueToolFixup.kext 条目（避免冲突）；
  - 确保 Lilu.kext 启用，并在其后加入 AirportMtkBtFw.kext、AirportMtkBtPatcher.kext；
  - NVRAM（7C436110-AB2A-4BBB-A880-FE41995C9F82）Add + Delete:
      bluetoothInternalControllerInfo = 14 个 0 字节
      bluetoothExternalDongleFailed   = 00
    并移除旧 CSR external-dongle 路径遗留的 bluetoothHostControllerSwitchBehavior；
  - 写前备份 config.plist -> config.plist.bak-btairport（若不存在）。
"""
import copy
import os
import plistlib
import shutil
import sys

NVRAM_GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
BT_NVRAM_ADD = {
    "bluetoothInternalControllerInfo": b"\x00" * 14,
    "bluetoothExternalDongleFailed": b"\x00",
}
REMOVE_NVRAM_KEYS = ("bluetoothHostControllerSwitchBehavior",)

AIRPORT_ENTRIES = [
    {
        "Arch": "Any",
        "BundlePath": "AirportMtkBtFw.kext",
        "Comment": "AirportMtkBt | MediaTek BT firmware loader (Arxusion AirportMtkWlan, GPL-3.0)",
        "Enabled": True,
        "ExecutablePath": "Contents/MacOS/AirportMtkBtFw",
        "MaxKernel": "",
        "MinKernel": "",
        "PlistPath": "Contents/Info.plist",
    },
    {
        "Arch": "Any",
        "BundlePath": "AirportMtkBtPatcher.kext",
        "Comment": "AirportMtkBt | MediaTek BT bluetoothd patcher (Lilu plugin, GPL-3.0)",
        "Enabled": True,
        "ExecutablePath": "Contents/MacOS/AirportMtkBtPatcher",
        "MaxKernel": "",
        "MinKernel": "",
        "PlistPath": "Contents/Info.plist",
    },
]
OLD_BT_BUNDLES = {"SimpleMtkBtFw.kext", "SimpleMtkBtPatcher.kext", "BlueToolFixup.kext"}
DISABLE_BUNDLES = {"IntelBluetoothFirmware.kext", "IntelBTPatcher.kext"}


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    with open(path, "rb") as f:
        raw = f.read()
    fmt = plistlib.FMT_BINARY if raw[:8] == b"bplist00" else plistlib.FMT_XML
    d = plistlib.loads(raw)
    add = d.setdefault("Kernel", {}).setdefault("Add", [])
    old_add = copy.deepcopy(add)
    changed = False

    # 1) disable conflicting Intel BT kexts; keep Lilu enabled
    for e in add:
        bp = e.get("BundlePath", "")
        if bp in DISABLE_BUNDLES and e.get("Enabled", True):
            e["Enabled"] = False
            changed = True
        if bp == "Lilu.kext" and not e.get("Enabled", True):
            e["Enabled"] = True
            changed = True

    # 2) drop old BT/BlueToolFixup entries and previous AirportMtkBt entries
    keep = []
    for e in add:
        bp = e.get("BundlePath", "")
        if bp in OLD_BT_BUNDLES or bp in ("AirportMtkBtFw.kext", "AirportMtkBtPatcher.kext"):
            continue
        keep.append(e)
    add = keep
    d["Kernel"]["Add"] = add

    # 3) insert AirportMtkBt entries right after Lilu (Lilu must load first)
    idx = None
    for i, e in enumerate(add):
        if e.get("BundlePath") == "Lilu.kext":
            idx = i + 1
            break
    if idx is None:
        # 没有 Lilu 条目的极端情况：附加到末尾，由部署/配置检查提示
        idx = len(add)
    for k, ent in enumerate(AIRPORT_ENTRIES):
        add.insert(idx + k, dict(ent))
    if add != old_add:
        changed = True

    # 4) NVRAM
    nv = d.setdefault("NVRAM", {}).setdefault("Add", {}).setdefault(NVRAM_GUID, {})
    for key, val in BT_NVRAM_ADD.items():
        if nv.get(key) != val:
            nv[key] = val
            changed = True
    for key in REMOVE_NVRAM_KEYS:
        if key in nv:
            del nv[key]
            changed = True
    nv_del = d.setdefault("NVRAM", {}).setdefault("Delete", {}).setdefault(NVRAM_GUID, [])
    for key in list(BT_NVRAM_ADD) + list(REMOVE_NVRAM_KEYS):
        if key not in nv_del:
            nv_del.append(key)
            changed = True

    if not changed:
        # 仍做一次结构自检
        pass

    bak = path + ".bak-btairport"
    if changed and not os.path.exists(bak):
        shutil.copyfile(path, bak)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        plistlib.dump(d, f, fmt=fmt, sort_keys=False)
    with open(tmp, "rb") as f:
        d2 = plistlib.load(f)
    bps = [e.get("BundlePath") for e in d2["Kernel"]["Add"]]
    assert "AirportMtkBtFw.kext" in bps and "AirportMtkBtPatcher.kext" in bps
    assert "SimpleMtkBtFw.kext" not in bps and "SimpleMtkBtPatcher.kext" not in bps
    assert "BlueToolFixup.kext" not in bps
    if "Lilu.kext" in bps:
        assert bps.index("Lilu.kext") < bps.index("AirportMtkBtPatcher.kext")
    for e in d2["Kernel"]["Add"]:
        if e.get("BundlePath") in DISABLE_BUNDLES:
            assert e.get("Enabled") is False
    nv2 = d2["NVRAM"]["Add"][NVRAM_GUID]
    for key, val in BT_NVRAM_ADD.items():
        assert nv2.get(key) == val, "NVRAM readback mismatch for %s" % key
    assert "bluetoothHostControllerSwitchBehavior" not in nv2
    os.replace(tmp, path)
    print("oc_bt_airport_patch: %s (AirportMtkBt enabled after Lilu; old BT/BlueToolFixup removed; NVRAM 14-zero + dongleFailed=00)"
          % ("updated" if changed else "already up to date"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
