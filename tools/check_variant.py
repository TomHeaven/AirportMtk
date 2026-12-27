#!/usr/bin/env python3
"""Verify a built AirportMtk7922.kext is the expected Debug or Release variant.

Usage: python3 -I tools/check_variant.py <AirportMtk7922.kext> <Debug|Release> [platform]
"""
import os
import sys

# Core Debug-only literals (must be in Debug, absent in Release).
DEBUG_ONLY_CORE = [
    b"MTLV req",
    b"MTCD test",
    b"MtkTiming",
    b"MtkRing",
    b"MtkEvtLog",
    b"MtkTcpDiag",
    b"MtkDeauth",
]
# WCL/AWDL-only literals (present only when those sources are compiled in).
DEBUG_ONLY_WCL = [
    b"MtkWclDbg",
    b"MtkWclJoinSel",
]
DEBUG_ONLY_AWDL = [
    b"MtkAwdlAbiDiag",
    b"MtkAwdlStage",
    b"MtkAwdlMIServiceRecordStatus",
    b"MTK AWDL:",
]
# Always-present baseline literals (both variants).
ALWAYS = [
    b"com.tomheaven.AirportMtk7922",
    b"MtkBuild",
    b"MtkHwType",
    b"MtkCrashDiag",
]


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__)
        return 2
    kext, variant = sys.argv[1], sys.argv[2].lower()
    platform = sys.argv[3].lower() if len(sys.argv) == 4 else "sonoma"
    need_wcl = platform in ("sequoia", "sequoia-awdl", "tahoe")
    need_awdl = platform == "sequoia-awdl"
    debug_only = list(DEBUG_ONLY_CORE)
    if need_wcl:
        debug_only += DEBUG_ONLY_WCL
    if need_awdl:
        debug_only += DEBUG_ONLY_AWDL
    exe = os.path.join(kext, "Contents", "MacOS", "AirportMtk7922")
    if not os.path.exists(exe):
        print(f"FAIL: missing executable {exe}")
        return 1
    data = open(exe, "rb").read()

    def has_literal(lit):
        # Property-name literals (e.g. "MtkDeauth") need the NUL terminator so
        # longer symbol names (gMtkDeauthRxN) do not produce false positives;
        # format/log strings (e.g. "MTLV req st=%u") are matched as substrings.
        if lit.startswith(b"Mtk") and b" " not in lit and b":" not in lit:
            return (lit + b"\x00") in data
        return lit in data

    errors = []
    for lit in ALWAYS:
        if not has_literal(lit):
            errors.append(f"missing baseline literal {lit!r}")
    if variant == "debug":
        for lit in debug_only:
            if not has_literal(lit):
                errors.append(f"Debug binary missing {lit!r}")
        if not has_literal(b"debug"):
            errors.append("Debug binary lacks debug variant marker")
    elif variant == "release":
        for lit in debug_only:
            if has_literal(lit):
                errors.append(f"Release binary still contains debug literal {lit!r}")
        if not has_literal(b"release"):
            errors.append("Release binary lacks release variant marker")
    else:
        print(f"FAIL: unknown variant {variant} (use Debug or Release)")
        return 2
    if errors:
        for e in errors:
            print("  FAIL:", e)
        print(f"VARIANT CHECK FAIL ({variant})")
        return 1
    print(f"VARIANT CHECK OK ({variant}, {len(data)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
