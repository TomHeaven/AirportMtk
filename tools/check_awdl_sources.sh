#!/bin/sh
# check_awdl_sources.sh — 独立语法检查 staged AWDL 源文件（不并入/不改动主构建）
set -eu
cd "$(dirname "$0")/.."
CLANGXX="$(xcrun -f clang++)"
SDK="$(xcrun --show-sdk-path)"
FLAGS="-x c++ -std=gnu++14 -fsyntax-only -Wno-everything \
  -include kext/AirportMtk7922/awdl/include/awdl_abi_prelude.h \
  -include net80211/ieee80211_var.h \
  -D__IO80211_TARGET=__MAC_15_2 -DAIRPORT_WCL -DAIRPORT -DIO80211FAMILY_V2 -DKERNEL -DMAC_KERNEL -DMTK_NATIVE_AWDL -DMODULE_VERSION=\"2.4.7\" \
  -I kext/AirportMtk7922/awdl/standalone -I kext/AirportMtk7922/awdl \
  -I kext/AirportMtk7922/awdl/include -I kext/AirportMtk7922/awdl/include/Airport \
  -I kext/itl80211/openbsd -I kext/itl80211 -I kext/include \
  -I kext/MacKernelSDK/Headers -I $SDK/usr/include"
fail=0
for f in kext/AirportMtk7922/awdl/MtkAwdlInterface.cpp \
         kext/AirportMtk7922/awdl/MtkLLWInterface.cpp \
         kext/AirportMtk7922/awdl/MtkAwdlNeighbors.cpp; do
    if $CLANGXX $FLAGS "$f" 2>/tmp/awdl_src_err.$$; then
        echo "OK   $f"
    else
        echo "FAIL $f"; head -n 12 /tmp/awdl_src_err.$$; fail=1
    fi
done
rm -f /tmp/awdl_src_err.$$
[ "$fail" = 0 ] && echo "AWDL source check: 全部通过" || echo "AWDL source check: 存在失败"
exit "$fail"
