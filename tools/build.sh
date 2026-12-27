#!/bin/sh
# 一键构建 AirportMtk7922.kext 并做静态检查。
# 用法: sh tools/build.sh [clean] [sonoma|sequoia|sequoia-awdl|tahoe] [debug|release]
#   sonoma       (默认) macOS 14.4+        -> kext/build/sonoma-<Release|Debug>/AirportMtk7922.kext
#   sequoia      macOS 15.2+ (Darwin 24.2+) -> kext/build/sequoia-<Release|Debug>/AirportMtk7922.kext
#   sequoia-awdl macOS 15.2+ 含 AWDL 宿主代码（MTK_NATIVE_AWDL；Sequoia 需 -mtkawdl=1 才 arm）
#                                            -> kext/build/sequoia-awdl-<Release|Debug>/AirportMtk7922.kext
#   tahoe        macOS 26.x  (Darwin 25.x)  -> kext/build/tahoe-<Release|Debug>/AirportMtk7922.kext
#   默认 Release（低诊断开销，正式发布）；加 `debug` 定义 MTK_DIAG，保留完整诊断
#   日志/属性/触发。两者均使用 Release 优化配置（-O2），仅诊断宏不同。
set -eu
cd "$(dirname "$0")/.."

OS="sonoma"
CLEAN=0
DEBUG=0
for a in "$@"; do
    case "$a" in
        clean) CLEAN=1 ;;
        debug) DEBUG=1 ;;
        release) DEBUG=0 ;;
        sonoma|sequoia|sequoia-awdl|tahoe) OS="$a" ;;
        *) echo "usage: sh tools/build.sh [clean] [sonoma|sequoia|sequoia-awdl|tahoe] [debug|release]" >&2; exit 2 ;;
    esac
done

if [ "$DEBUG" = 1 ]; then
    VARIANT="Debug"
    DD_SUFFIX="-debug"
else
    VARIANT="Release"
    DD_SUFFIX=""
fi

if [ "$CLEAN" = 1 ]; then
    rm -rf kext/build kext/DerivedData kext/DerivedData-* kext/DerivedData-*.noindex kext/include/FwBinary.cpp
fi

# 1. 固件（已缓存则只校验，不联网）
sh fw/fetch_firmware.sh

# 2. 生成 include/FwBinary.cpp（Xcode 构建阶段也会调用，这里提前生成便于看输出）
sh kext/scripts/fw_gen.sh
# 校验内嵌固件解压后与 SHA256SUMS 一致（失败即中止构建）
python3 -I tools/verify_fw_embed.py

# 3. 构建 kext
case "$OS" in
    sonoma)
        OUT="kext/build/sonoma-$VARIANT"
        rm -rf "$OUT" "/tmp/mtksonoma${DD_SUFFIX}"
        if [ "$DEBUG" = 1 ]; then
            xcodebuild -project kext/AirportMtk7922.xcodeproj -scheme AirportMtk7922 \
                -configuration Release -arch x86_64 -derivedDataPath "/tmp/mtksonoma${DD_SUFFIX}" \
                CODE_SIGNING_ALLOWED=NO \
                GCC_PREPROCESSOR_DEFINITIONS='AIRPORT __PRIVATE_SPI__ IO80211FAMILY_V2 __IO80211_TARGET=__MAC_14_4 IEEE80211_STA_ONLY AIRPORT_MTK7922_VERSION=\"2.3.0\" GIT_COMMIT=\"\" MTK_DIAG' \
                CONFIGURATION_BUILD_DIR="$PWD/$OUT" -quiet build
        else
            xcodebuild -project kext/AirportMtk7922.xcodeproj -scheme AirportMtk7922 \
                -configuration Release -arch x86_64 -derivedDataPath "/tmp/mtksonoma${DD_SUFFIX}" \
                CODE_SIGNING_ALLOWED=NO \
                CONFIGURATION_BUILD_DIR="$PWD/$OUT" -quiet build
        fi
        ;;
    sequoia)
        OUT="kext/build/sequoia-$VARIANT"
        rm -rf "$OUT" "/tmp/mtkseqdd${DD_SUFFIX}"
        DEFS='AIRPORT_WCL AIRPORT_VTD AIRPORT __PRIVATE_SPI__ IO80211FAMILY_V2 __IO80211_TARGET=__MAC_15_2 IEEE80211_STA_ONLY AIRPORT_MTK7922_VERSION=\"2.3.0\" GIT_COMMIT=\"\"'
        [ "$DEBUG" = 1 ] && DEFS="$DEFS MTK_DIAG"
        xcodebuild -project kext/AirportMtk7922.xcodeproj -scheme AirportMtk7922 \
            -configuration Release -arch x86_64 -derivedDataPath "/tmp/mtkseqdd${DD_SUFFIX}" \
            CODE_SIGNING_ALLOWED=NO \
            GCC_PREPROCESSOR_DEFINITIONS="$DEFS" \
            CONFIGURATION_BUILD_DIR="$PWD/$OUT" -quiet build
        ;;
    sequoia-awdl)
        OUT="kext/build/sequoia-awdl-$VARIANT"
        rm -rf "$OUT" "/tmp/mtkseqawdldd${DD_SUFFIX}"
        DEFS='AIRPORT_WCL AIRPORT_VTD AIRPORT __PRIVATE_SPI__ IO80211FAMILY_V2 __IO80211_TARGET=__MAC_15_2 IEEE80211_STA_ONLY AIRPORT_MTK7922_VERSION=\"2.3.0\" GIT_COMMIT=\"\" MTK_NATIVE_AWDL'
        [ "$DEBUG" = 1 ] && DEFS="$DEFS MTK_DIAG"
        xcodebuild -project kext/AirportMtk7922.xcodeproj -scheme AirportMtk7922 \
            -configuration Release -arch x86_64 -derivedDataPath "/tmp/mtkseqawdldd${DD_SUFFIX}" \
            CODE_SIGNING_ALLOWED=NO \
            GCC_PREPROCESSOR_DEFINITIONS="$DEFS" \
            CONFIGURATION_BUILD_DIR="$PWD/$OUT" -quiet build
        ;;
    tahoe)
        OUT="kext/build/tahoe-$VARIANT"
        rm -rf "$OUT" "/tmp/mtktahdd${DD_SUFFIX}"
        DEFS='AIRPORT_WCL AIRPORT_VTD AIRPORT __PRIVATE_SPI__ IO80211FAMILY_V2 __IO80211_TARGET=__MAC_26_0 IEEE80211_STA_ONLY AIRPORT_MTK7922_VERSION=\"2.3.0\" GIT_COMMIT=\"\"'
        [ "$DEBUG" = 1 ] && DEFS="$DEFS MTK_DIAG"
        xcodebuild -project kext/AirportMtk7922.xcodeproj -scheme AirportMtk7922 \
            -configuration Release -arch x86_64 -derivedDataPath "/tmp/mtktahdd${DD_SUFFIX}" \
            CODE_SIGNING_ALLOWED=NO \
            GCC_PREPROCESSOR_DEFINITIONS="$DEFS" \
            CONFIGURATION_BUILD_DIR="$PWD/$OUT" -quiet build
        ;;
esac

# 4. 静态检查（bundle id / 匹配表 / 符号冲突）
python3 -I tools/check_kext.py "$OUT/AirportMtk7922.kext"
python3 -I tools/check_variant.py "$OUT/AirportMtk7922.kext" "$VARIANT" "$OS"
echo "OK: $OUT/AirportMtk7922.kext (os=$OS, variant=$VARIANT)"
