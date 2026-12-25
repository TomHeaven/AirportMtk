#!/bin/sh
# 编译 MediaTek USB 蓝牙固件加载驱动（SimpleMtkBtFw.kext）
# 用法: sh bluetooth/build_bt.sh [clean]
# 说明: 硬件枚举/OpenCore 注入由用户手动处理；本脚本只负责在 workspace 内产出 kext。
set -eu
cd "$(dirname "$0")"
ROOT="$(cd .. && pwd)"

if [ "${1:-}" = "clean" ]; then
    rm -rf SimpleMtkBtFw/build SimpleMtkBtFw/SimpleMtkBtFw.xcodeproj/xcuserdata
fi

cd SimpleMtkBtFw
# 复用主工程的 MacKernelSDK（避免重复拷贝 16MB）
if [ ! -e MacKernelSDK ]; then
    ln -sfn ../../kext/MacKernelSDK MacKernelSDK
fi
# Patcher 需要 Lilu 头文件/plugin_start（已从 acidanthera/Lilu 源码复制到
# bluetooth/SimpleMtkBtFw/Lilu.kext/Contents/Resources/{Headers,Library}）
xcodebuild -project SimpleMtkBtFw.xcodeproj -target SimpleMtkBtFw \
    -configuration Release -arch x86_64 CODE_SIGNING_ALLOWED=NO -quiet build
xcodebuild -project SimpleMtkBtFw.xcodeproj -target SimpleMtkBtPatcher \
    -configuration Release -arch x86_64 CODE_SIGNING_ALLOWED=NO -quiet build

OUT="build/Release/SimpleMtkBtFw.kext"
echo "OK: bluetooth/SimpleMtkBtFw/$OUT"
ls -l "$OUT/Contents/MacOS/SimpleMtkBtFw" build/Release/SimpleMtkBtPatcher.kext/Contents/MacOS/SimpleMtkBtPatcher
echo "提示: 部署到 U 盘 EFI（含临时禁用 Intel 蓝牙）: MTK_DEPLOY_BT=1 sh tools/deploy_usb.sh"
