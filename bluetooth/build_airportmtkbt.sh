#!/bin/sh
# build_airportmtkbt.sh — 本地构建 AirportMtkBt 蓝牙套件（本地脚本，不执行外部仓库脚本）
# 源文件来自参考项目 Arxusion/AirportMtkWlan（GPL-3.0-or-later），见 bluetooth/AirportMtkBt/LICENSE。
# 产物:
#   bluetooth/AirportMtkBt/build/Release/AirportMtkBtFw.kext
#   bluetooth/AirportMtkBt/build/Release/AirportMtkBtPatcher.kext
# 用法: sh bluetooth/build_airportmtkbt.sh [clean]
set -eu
cd "$(dirname "$0")/AirportMtkBt"
BT_DIR="$(pwd)"
ROOT="$(cd ../.. && pwd)"

if [ "${1:-}" = "clean" ]; then
    rm -rf "$BT_DIR/build"
fi

VERSION="${MODULE_VERSION:-2.4.7}"
KSDK="${MACKERNELSDK:-$ROOT/kext/MacKernelSDK}"
[ -e "$KSDK/Library/x86_64/libkmod.a" ] || { echo "MacKernelSDK not found: $KSDK" >&2; exit 2; }
SDKHDR="$KSDK/Headers"
LIBKMOD="$KSDK/Library/x86_64/libkmod.a"
CLANGXX="$(xcrun -f clang++)"
CLANG="$(xcrun -f clang)"
LD64="$(xcrun -f ld)"
OUT="$BT_DIR/build/Release"
mkdir -p "$OUT"

echo "=== [1/2] AirportMtkBtFw.kext ==="
FW_OBJ="$OUT/obj-AirportMtkBtFw"
FW_BUNDLE="$OUT/AirportMtkBtFw.kext"
rm -rf "$FW_OBJ" "$FW_BUNDLE"
mkdir -p "$FW_OBJ" "$FW_BUNDLE/Contents/MacOS"

FW_FLAGS="-target x86_64-apple-macos10.12 -std=gnu++14 -mkernel -fapple-kext -fno-rtti -fno-exceptions -fno-builtin -fno-common -nostdlib -fno-use-cxa-atexit -fno-asynchronous-unwind-tables -DKERNEL -D__PRIVATE_SPI__ -DMODULE_VERSION=\"$VERSION\" -DPRODUCT_NAME=\"AirportMtkBtFw\" -O2 -Wno-everything -Werror=return-type"

FW_OBJS=""
for src in BtMtk.cpp FwBinary.cpp AirportMtkBtFw.cpp USBDeviceController.cpp zutil.c; do
    o="$FW_OBJ/$(basename "$src").o"
    FW_OBJS="$FW_OBJS $o"
    # shellcheck disable=SC2086
    "$CLANGXX" -x c++ $FW_FLAGS -I "$SDKHDR" -I "$BT_DIR/AirportMtkBtFw" -c "$BT_DIR/AirportMtkBtFw/$src" -o "$o"
done

cat > "$FW_OBJ/kmod_info.c" <<KMOD
#include <mach/kmod.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) kmod_start_func_t *_realmain = 0;
__attribute__((visibility("default"))) kmod_stop_func_t *_antimain = 0;
__attribute__((visibility("default"))) kmod_info_t kmod_info = {
    0, KMOD_INFO_VERSION, -1U, "com.arxusion.AirportMtkBtFw", "$VERSION", -1, 0, 0, 0, 0, _start, _stop,
};
KMOD
"$CLANG" -target x86_64-apple-macos10.12 -mkernel -fno-builtin -fno-common -nostdlib -DKERNEL \
    -I "$SDKHDR" -c "$FW_OBJ/kmod_info.c" -o "$FW_OBJ/kmod_info.o"
FW_OBJS="$FW_OBJS $FW_OBJ/kmod_info.o"
"$LD64" -arch x86_64 -kext -static -macos_version_min 10.12 -undefined dynamic_lookup \
    -o "$FW_BUNDLE/Contents/MacOS/AirportMtkBtFw" $FW_OBJS "$LIBKMOD"

python3 -I - "$BT_DIR/AirportMtkBtFw/Info.plist" "$FW_BUNDLE/Contents/Info.plist" "$VERSION" "AirportMtkBtFw" "com.arxusion.AirportMtkBtFw" <<'PY'
import sys
src, dst, ver, name, bid = sys.argv[1:6]
s = open(src).read()
for k, v in {"$(DEVELOPMENT_LANGUAGE)": "en", "$(EXECUTABLE_NAME)": name,
             "$(PRODUCT_BUNDLE_IDENTIFIER)": bid, "$(PRODUCT_NAME)": name,
             "$(PRODUCT_BUNDLE_PACKAGE_TYPE)": "KEXT", "$(MODULE_VERSION)": ver,
             "$(CURRENT_PROJECT_VERSION)": ver, "$(MARKETING_VERSION)": ver}.items():
    s = s.replace(k, v)
open(dst, "w").write(s)
PY
plutil -lint -s "$FW_BUNDLE/Contents/Info.plist"
echo "OK: $FW_BUNDLE"

echo "=== [2/2] AirportMtkBtPatcher.kext ==="
P_OBJ="$OUT/obj-AirportMtkBtPatcher"
P_BUNDLE="$OUT/AirportMtkBtPatcher.kext"
rm -rf "$P_OBJ" "$P_BUNDLE"
mkdir -p "$P_OBJ" "$P_BUNDLE/Contents/MacOS"

P_FLAGS="-target x86_64-apple-macos10.12 -std=gnu++14 -mkernel -fapple-kext -fno-rtti -fno-exceptions -fno-builtin -fno-common -nostdlib -fno-use-cxa-atexit -fno-asynchronous-unwind-tables -DKERNEL -DMODULE_VERSION=\"$VERSION\" -DPRODUCT_NAME=AirportMtkBtPatcher -DPRODUCT_NAME_VALUE=\"AirportMtkBtPatcher\" -O2 -Wno-everything -Werror=return-type"

P_OBJS=""
for src in plugin_start.cpp AirportMtkBtPatcher.cpp; do
    o="$P_OBJ/$src.o"
    P_OBJS="$P_OBJS $o"
    # shellcheck disable=SC2086
    "$CLANGXX" -x c++ $P_FLAGS -I "$SDKHDR" -I "$BT_DIR/include/Lilu" -I "$BT_DIR/AirportMtkBtPatcher" -c "$BT_DIR/AirportMtkBtPatcher/$src" -o "$o"
done

cat > "$P_OBJ/kmod_info.c" <<KMOD
#include <mach/kmod.h>
extern kern_return_t AirportMtkBtPatcher_kern_start(kmod_info_t *, void *);
extern kern_return_t AirportMtkBtPatcher_kern_stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) kmod_start_func_t *_realmain = 0;
__attribute__((visibility("default"))) kmod_stop_func_t *_antimain = 0;
__attribute__((visibility("default"))) kmod_info_t kmod_info = {
    0, KMOD_INFO_VERSION, -1U, "com.arxusion.AirportMtkBtPatcher", "$VERSION", -1, 0, 0, 0, 0,
    AirportMtkBtPatcher_kern_start, AirportMtkBtPatcher_kern_stop,
};
KMOD
"$CLANG" -target x86_64-apple-macos10.12 -mkernel -fno-builtin -fno-common -nostdlib -DKERNEL \
    -I "$SDKHDR" -c "$P_OBJ/kmod_info.c" -o "$P_OBJ/kmod_info.o"
P_OBJS="$P_OBJS $P_OBJ/kmod_info.o"
"$LD64" -arch x86_64 -kext -static -macos_version_min 10.12 -undefined dynamic_lookup \
    -o "$P_BUNDLE/Contents/MacOS/AirportMtkBtPatcher" $P_OBJS "$LIBKMOD"

python3 -I - "$BT_DIR/AirportMtkBtPatcher/Info.plist" "$P_BUNDLE/Contents/Info.plist" "$VERSION" "AirportMtkBtPatcher" "com.arxusion.AirportMtkBtPatcher" <<'PY'
import sys
src, dst, ver, name, bid = sys.argv[1:6]
s = open(src).read()
for k, v in {"$(DEVELOPMENT_LANGUAGE)": "en", "$(EXECUTABLE_NAME)": name,
             "$(PRODUCT_BUNDLE_IDENTIFIER)": bid, "$(PRODUCT_NAME)": name,
             "$(PRODUCT_NAME:rfc1034identifier)": name,
             "$(PRODUCT_BUNDLE_PACKAGE_TYPE)": "KEXT", "$(MODULE_VERSION)": ver,
             "$(CURRENT_PROJECT_VERSION)": ver, "$(MARKETING_VERSION)": ver}.items():
    s = s.replace(k, v)
open(dst, "w").write(s)
PY
plutil -lint -s "$P_BUNDLE/Contents/Info.plist"
echo "OK: $P_BUNDLE"
echo "=== Done ==="
