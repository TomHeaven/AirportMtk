#!/usr/bin/env python3
"""oc_bt_patch.py — 在 OpenCore config.plist 中启用 MediaTek USB 蓝牙加载器、禁用 Intel 蓝牙并写入蓝牙 NVRAM。

用法: python3 -I tools/oc_bt_patch.py <config.plist>

动作（幂等）:
  - Kernel->Add 增加/更新 SimpleMtkBtFw.kext、SimpleMtkBtPatcher.kext（紧跟在 BlueToolFixup.kext 之后）
  - 临时禁用 IntelBluetoothFirmware.kext、IntelBTPatcher.kext（避免与 MediaTek 蓝牙冲突）
  - NVRAM->Add（Apple boot GUID）写入:
      bluetoothExternalDongleFailed           = 00
      bluetoothHostControllerSwitchBehavior   = always
      bluetoothInternalControllerInfo         = 8 个零字节 + 02:1a:7d:da:71:14
    （MT7922 走 external dongle 路径；内置地址 14 必须与芯片 BD 地址 2a 不同，避免
      "Third Party Dongle has the same address as the internal module"）
  - 写前备份 config.plist -> config.plist.bak-bt（若不存在）
"""
import os
import plistlib
import shutil
import sys

NVRAM_GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
BT_NVRAM_ADD = {
    "bluetoothExternalDongleFailed": b"\x00",
    "bluetoothHostControllerSwitchBehavior": "always",
    "bluetoothInternalControllerInfo": b"\x00" * 8 + bytes.fromhex("021a7dda7114"),
}

MTK_ENTRIES = [
    {
        "Arch": "Any",
        "BundlePath": "SimpleMtkBtFw.kext",
        "Comment": "MediaTek BT firmware loader | SimpleMtkBtFw.kext",
        "Enabled": True,
        "ExecutablePath": "Contents/MacOS/SimpleMtkBtFw",
        "MaxKernel": "",
        "MinKernel": "",
        "PlistPath": "Contents/Info.plist",
    },
    {
        "Arch": "Any",
        "BundlePath": "SimpleMtkBtPatcher.kext",
        "Comment": "MediaTek BT bluetoothd compat | SimpleMtkBtPatcher.kext",
        "Enabled": True,
        "ExecutablePath": "Contents/MacOS/SimpleMtkBtPatcher",
        "MaxKernel": "",
        "MinKernel": "",
        "PlistPath": "Contents/Info.plist",
    },
]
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
    changed = False

    # disable conflicting Intel BT kexts
    for e in add:
        bp = e.get("BundlePath", "")
        if bp in DISABLE_BUNDLES and e.get("Enabled", True):
            e["Enabled"] = False
            changed = True

    # remove old MTK entries then re-insert in right place
    old = [e for e in add if e.get("BundlePath") in
           ("SimpleMtkBtFw.kext", "SimpleMtkBtPatcher.kext")]
    for e in old:
        add.remove(e)
        changed = True
    idx = None
    for i, e in enumerate(add):
        if e.get("BundlePath") == "BlueToolFixup.kext":
            idx = i + 1
            break
    if idx is None:
        for i, e in enumerate(add):
            if e.get("BundlePath") == "Lilu.kext":
                idx = i + 1
        if idx is None:
            idx = 0
    for k, ent in enumerate(MTK_ENTRIES):
        add.insert(idx + k, dict(ent))
        changed = True

    # NVRAM keys required for the external MediaTek dongle path
    nv = d.setdefault("NVRAM", {}).setdefault("Add", {}).setdefault(NVRAM_GUID, {})
    for key, val in BT_NVRAM_ADD.items():
        if nv.get(key) != val:
            nv[key] = val
            changed = True
    # Clear stale runtime values (e.g. bluetoothExternalDongleFailed=01) each boot before Add.
    nv_del = d.setdefault("NVRAM", {}).setdefault("Delete", {}).setdefault(NVRAM_GUID, [])
    for key in BT_NVRAM_ADD:
        if key not in nv_del:
            nv_del.append(key)
            changed = True

    if not changed:
        print("oc_bt_patch: already up to date")
        return 0

    bak = path + ".bak-bt"
    if not os.path.exists(bak):
        shutil.copyfile(path, bak)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        plistlib.dump(d, f, fmt=fmt, sort_keys=False)
    with open(tmp, "rb") as f:
        d2 = plistlib.load(f)
    bps = [e.get("BundlePath") for e in d2["Kernel"]["Add"]]
    assert "SimpleMtkBtFw.kext" in bps and "SimpleMtkBtPatcher.kext" in bps
    for e in d2["Kernel"]["Add"]:
        if e.get("BundlePath") in DISABLE_BUNDLES:
            assert e.get("Enabled") is False
    nv2 = d2["NVRAM"]["Add"][NVRAM_GUID]
    for key, val in BT_NVRAM_ADD.items():
        assert nv2.get(key) == val, "NVRAM readback mismatch for %s" % key
    os.replace(tmp, path)
    print("oc_bt_patch: updated %s (Intel BT disabled, SimpleMtkBtFw/Patcher enabled, BT NVRAM keys set)" % path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
