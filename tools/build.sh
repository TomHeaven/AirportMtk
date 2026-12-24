#!/bin/sh
# 一键构建 AirportMtk7922.kext 并做静态检查。
# 用法: sh tools/build.sh [clean]
set -eu
cd "$(dirname "$0")/.."

if [ "${1:-}" = "clean" ]; then
    rm -rf kext/build kext/DerivedData kext/include/FwBinary.cpp
fi

# 1. 固件（已缓存则只校验，不联网）
sh fw/fetch_firmware.sh

# 2. 生成 include/FwBinary.cpp（Xcode 构建阶段也会调用，这里提前生成便于看输出）
sh kext/scripts/fw_gen.sh

# 3. 构建 kext
xcodebuild -project kext/AirportMtk7922.xcodeproj -scheme AirportMtk7922 \
    -configuration Release -arch x86_64 CODE_SIGNING_ALLOWED=NO -quiet build

# 4. 静态检查（bundle id / 匹配表 / 符号冲突）
python3 -I tools/check_kext.py kext/build/Release/AirportMtk7922.kext
echo "OK: kext/build/Release/AirportMtk7922.kext"
