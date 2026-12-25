#!/usr/bin/env python3
"""oc_usb_disable_intel_bt.py — 从 UTBMap USB 端口映射中移除 Intel AX210 蓝牙端口（HS05）。

用法: python3 -I tools/oc_usb_disable_intel_bt.py <UTBMap.kext/Contents/Info.plist>

背景:
  - Intel AX210 蓝牙（USB 8087:0032）在 HS05@14500000（port <06000000>, UsbConnector=0）。
  - 仅禁用 IntelBluetoothFirmware/IntelBTPatcher kext 不够：bluetoothd 的 bm3_usb 仍枚举
    到该 USB 设备并选中它做 HCI 初始化，失败后写入 bluetoothExternalDongleFailed=01，
    导致 MediaTek 蓝牙永远无法被选中。
  - 由 OpenCore 注入的 USBToolBox/UTBMap 只创建 ports 字典中列出的端口；删除 HS05 条目
    后该端口不再暴露给 macOS（MTK 蓝牙在 HS08@14800000，UsbConnector=255，不受影响）。

动作（幂等）:
  - 校验 HS05 条目存在且 port=<06 00 00 00>、UsbConnector=0 后删除该条目
  - 写前备份 Info.plist -> Info.plist.bak-hide-intelbt（若不存在）
"""
import os
import plistlib
import shutil
import sys


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    with open(path, "rb") as f:
        raw = f.read()
    fmt = plistlib.FMT_BINARY if raw[:8] == b"bplist00" else plistlib.FMT_XML
    d = plistlib.loads(raw)
    try:
        ports = d["IOKitPersonalities"]["XHCI"]["IOProviderMergeProperties"]["ports"]
    except KeyError as e:
        print("oc_usb_disable_intel_bt: missing key in UTBMap: %s" % e, file=sys.stderr)
        return 1

    if "HS05" not in ports:
        print("oc_usb_disable_intel_bt: HS05 already absent (Intel BT hidden)")
        return 0

    ent = ports["HS05"]
    port = ent.get("port")
    conn = ent.get("UsbConnector")
    if port != bytes.fromhex("06000000") or conn != 0:
        print("oc_usb_disable_intel_bt: refusing: HS05 has unexpected port=%r UsbConnector=%r" %
              (port, conn), file=sys.stderr)
        return 1
    for k, v in ports.items():
        if k != "HS05" and v.get("port") == port:
            print("oc_usb_disable_intel_bt: refusing: port 0x06 shared by %s" % k, file=sys.stderr)
            return 1

    bak = path + ".bak-hide-intelbt"
    if not os.path.exists(bak):
        shutil.copyfile(path, bak)
    del ports["HS05"]
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        plistlib.dump(d, f, fmt=fmt, sort_keys=False)
    with open(tmp, "rb") as f:
        d2 = plistlib.load(f)
    p2 = d2["IOKitPersonalities"]["XHCI"]["IOProviderMergeProperties"]["ports"]
    assert "HS05" not in p2
    assert "HS08" in p2 and p2["HS08"].get("UsbConnector") == 255
    assert "SS04" in p2
    os.replace(tmp, path)
    print("oc_usb_disable_intel_bt: removed HS05; ports=%s" % ",".join(sorted(p2.keys())))
    return 0


if __name__ == "__main__":
    sys.exit(main())
