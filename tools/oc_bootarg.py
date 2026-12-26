#!/usr/bin/env python3
"""oc_bootarg.py — 管理 OpenCore USB EFI config.plist NVRAM boot-args 中的单个参数（仅 deploy_usb.sh 调用）。

用法: python3 -I tools/oc_bootarg.py <config.plist> add|remove <token>
  add    : 若 boot-args 中无该 token 则追加（保留原顺序）
  remove : 删除该 token
  - 写前备份 <config.plist>.bak-bootarg（若不存在）；幂等；保留 plist 格式。
"""
import os
import plistlib
import shutil
import sys

GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"


def main():
    if len(sys.argv) != 4 or sys.argv[2] not in ("add", "remove"):
        print(__doc__)
        return 2
    path, op, token = sys.argv[1], sys.argv[2], sys.argv[3]
    if not token or any(c.isspace() for c in token):
        print("oc_bootarg: invalid token", file=sys.stderr)
        return 2
    with open(path, "rb") as f:
        raw = f.read()
    fmt = plistlib.FMT_BINARY if raw[:8] == b"bplist00" else plistlib.FMT_XML
    d = plistlib.loads(raw)
    nv = d.setdefault("NVRAM", {}).setdefault("Add", {}).setdefault(GUID, {})
    cur = nv.get("boot-args", "")
    if isinstance(cur, bytes):
        cur = cur.decode("utf-8", "replace")
    tokens = cur.split()
    if op == "add":
        if token in tokens:
            print("oc_bootarg: already present")
            return 0
        tokens.append(token)
    else:
        if token not in tokens:
            print("oc_bootarg: not present")
            return 0
        tokens = [t for t in tokens if t != token]
    new = " ".join(tokens)
    if new == cur:
        return 0
    nv["boot-args"] = new
    bak = path + ".bak-bootarg"
    if not os.path.exists(bak):
        shutil.copyfile(path, bak)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        plistlib.dump(d, f, fmt=fmt, sort_keys=False)
    with open(tmp, "rb") as f:
        d2 = plistlib.load(f)
    assert d2["NVRAM"]["Add"][GUID]["boot-args"] == new
    os.replace(tmp, path)
    print("oc_bootarg: %s '%s' -> boot-args='%s'" % (op, token, new))
    return 0


if __name__ == "__main__":
    sys.exit(main())
