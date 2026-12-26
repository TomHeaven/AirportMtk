#!/bin/sh
# check_awdl_enabled.sh — 用 MTK_NATIVE_AWDL 宏做语法检查（不改变默认构建输出）
set -u
cd "$(dirname "$0")/.."
CLANGXX="$(xcrun -f clang++)"
SDK="$(xcrun --show-sdk-path)"
FLAGS="-x c++ -std=gnu++14 -fsyntax-only -Wno-everything -mkernel -fapple-kext -fno-rtti -fno-exceptions -fno-builtin -fno-common -nostdlib -fno-use-cxa-atexit -fno-asynchronous-unwind-tables -DKERNEL -DIEEE80211_STA_ONLY -D__PRIVATE_SPI__ -DAIRPORT_WCL -DAIRPORT_VTD -DAIRPORT -DIO80211FAMILY_V2 -D__IO80211_TARGET=__MAC_15_2 -DAIRPORT_MTK7922_VERSION=\"2.3.0\" -DGIT_COMMIT=\"\" -DMTK_NATIVE_AWDL -include kext/AirportMtk7922/PrivateSPI.pch -I kext/AirportMtk7922/awdl/include -I kext/AirportMtk7922/awdl/include/Airport -I kext/AirportMtk7922 -I kext/itl80211/openbsd -I kext/itl80211 -I kext/itl80211/linux -I kext/include -I kext/MacKernelSDK/Headers -I $SDK/usr/include"
fail=0
for f in "$@"; do
    printf 'CHECK %s ... ' "$f"
    if "$CLANGXX" $FLAGS "$f" 2>/tmp/awdl_en_err.$$; then
        echo OK
    else
        echo FAIL
        head -n 20 /tmp/awdl_en_err.$$
        fail=1
    fi
done
rm -f /tmp/awdl_en_err.$$
[ "$fail" = 0 ] && echo "AWDL-enabled syntax check: 全部通过" || echo "AWDL-enabled syntax check: 存在失败"
exit "$fail"
