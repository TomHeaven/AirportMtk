#!/bin/sh
# check_awdl_headers.sh — 独立语法/静态断言编译检查 AWDL 头（不并入主 kext 构建）
# 用法: sh tools/check_awdl_headers.sh
set -eu
cd "$(dirname "$0")/.."
CLANGXX="$(xcrun -f clang++)"
SDK="$(xcrun --show-sdk-path)"
PRE="kext/AirportMtk7922/awdl/include/awdl_abi_prelude.h"
INC="-I kext/AirportMtk7922/awdl -I kext/AirportMtk7922/awdl/include -I kext/AirportMtk7922/awdl/include/Airport -I kext/include -I kext/MacKernelSDK/Headers -I $SDK/usr/include"
DEFS="-D__IO80211_TARGET=__MAC_15_2 -DAIRPORT_WCL -DAIRPORT -DIO80211FAMILY_V2 -DKERNEL -DMAC_KERNEL"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
fail=0
check() {
    hdr="$1"
    printf '#include "%s"\nint main() { return 0; }\n' "$hdr" > "$TMP/t.cpp"
    if $CLANGXX -x c++ -std=gnu++14 -fsyntax-only -Wno-everything \
        -include "$PRE" $DEFS $INC "$TMP/t.cpp" 2>"$TMP/err"; then
        echo "OK   $hdr"
    else
        echo "FAIL $hdr"
        head -n 12 "$TMP/err"
        fail=1
    fi
}
for h in kext/AirportMtk7922/awdl/include/HAL/Awdl/*.hpp \
         kext/AirportMtk7922/awdl/include/HAL/Mtk*.hpp; do
    check "${h#kext/AirportMtk7922/awdl/include/}"
done
check "Airport/AWDLCompat.h"
check "Airport/macOS15/IO80211AWDLProtocol.h"
check "MtkAwdlConfiguration.hpp"
check "MtkAwdlNeighbors.hpp"
check "MtkSequoiaAwdlRegistration.hpp"
if [ "$fail" = "0" ]; then
    echo "AWDL header check: 全部通过"
else
    echo "AWDL header check: 存在失败"
fi
exit "$fail"
