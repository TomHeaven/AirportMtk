#!/usr/bin/env python3
"""verify_fw_embed.py — 校验 kext/include/FwBinary.cpp 内嵌固件与 fw/SHA256SUMS 一致。

解析 FwBinary.cpp 的 fwList（固件名 -> C 数组变量）与各 `const unsigned char`
字节数组，zlib 解压后计算 SHA256，并与 fw/SHA256SUMS 对比；同时确认
fwNumber 与条目数一致、SHA256SUMS 中每个固件都已嵌入。

用法: python3 -I tools/verify_fw_embed.py
"""
import hashlib
import os
import re
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SUMS = os.path.join(ROOT, "fw", "SHA256SUMS")
EMBED = os.path.join(ROOT, "kext", "include", "FwBinary.cpp")


def main():
    expected = {}
    with open(SUMS, "r", encoding="utf-8") as f:
        for lineno, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split()
            if len(parts) != 2 or len(parts[0]) != 64:
                print("bad SHA256SUMS line %d" % lineno, file=sys.stderr)
                return 2
            expected[parts[1]] = parts[0].lower()
    if not expected:
        print("no entries in %s" % SUMS, file=sys.stderr)
        return 2

    with open(EMBED, "r", encoding="utf-8") as f:
        src = f.read()

    # fwList: {IWL_FW("name", var, var_size)}
    entries = re.findall(r'IWL_FW\("([^"]+)"\s*,\s*([A-Za-z0-9_]+)\s*,', src)
    if not entries:
        print("no fwList entries in %s" % EMBED, file=sys.stderr)
        return 2
    names = [n for n, _ in entries]
    if len(names) != len(set(names)):
        print("duplicate firmware name in fwList", file=sys.stderr)
        return 2

    m_num = re.search(r'const\s+int\s+fwNumber\s*=\s*(\d+)\s*;', src)
    if not m_num or int(m_num.group(1)) != len(entries):
        print("fwNumber mismatch (entries=%d)" % len(entries), file=sys.stderr)
        return 2

    arrays = {}
    for m in re.finditer(r'const\s+unsigned\s+char\s+([A-Za-z0-9_]+)\s*\[\]\s*=\s*\{(.*?)\}\s*;',
                         src, re.S):
        arrays[m.group(1)] = m.group(2)

    ok = 0
    failed = 0
    for name, var in entries:
        body = arrays.get(var)
        if body is None:
            print("MISSING array %s for %s" % (var, name))
            failed += 1
            continue
        data = bytes(int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', body))
        try:
            raw = zlib.decompress(data)
        except zlib.error as e:
            print("BAD   %s (zlib: %s)" % (name, e))
            failed += 1
            continue
        got = hashlib.sha256(raw).hexdigest()
        want = expected.get(name)
        if want is None:
            print("EXTRA %s (not in SHA256SUMS, sha256=%s)" % (name, got))
            failed += 1
        elif got != want:
            print("BAD   %s sha256=%s want=%s" % (name, got, want))
            failed += 1
        else:
            print("OK    %s %d bytes %s" % (name, len(raw), got[:16]))
            ok += 1

    missing = sorted(set(expected) - set(names))
    for name in missing:
        print("NOT_EMBEDDED %s" % name)
        failed += 1

    print("embedded firmware: %d/%d OK" % (ok, len(expected)))
    if failed or ok != len(expected):
        return 1
    print("FW_EMBED_OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
