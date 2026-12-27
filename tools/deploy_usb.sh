#!/bin/sh
# deploy_usb.sh — 把构建产物部署到 TomU100 优盘的 EFI 分区
# （只动外置盘；绝不动内置盘 EFI）。幂等。
# 变体：MTK_DEPLOY_VARIANT=release（默认，kext/build/sonoma-Release + sequoia-awdl-Release）
#       MTK_DEPLOY_VARIANT=debug  （kext/build/sonoma-Debug + sequoia-awdl-Debug）
#
# 挂载依赖：普通用户无法挂载 EFI 分区，需要一次性安装
#   sudo sh tools/install-autoloop-privileges.sh
# （允许免密执行 diskutil mount/unmount disk3s1 与 shutdown -r now）。
# 若 EFI 已经挂载则直接使用。
set -u
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin"
PROJECT="/Volumes/Data/driver-dev/wifi"
LOOP="$PROJECT/.tmp/auto-loop"
mkdir -p "$LOOP"
log() { echo "$(date '+%F %T') deploy_usb: $*" >> "$LOOP/state.log"; }
fail() {
    log "FAIL: $*"
    date '+%F %T' > "$LOOP/DEPLOY-BLOCKED"
    echo "deploy_usb: $*" >&2
    /usr/bin/osascript -e "display notification \"$*\" with title \"AirportMtk7922 deploy\"" >/dev/null 2>&1 || true
    exit 2
}

# 读取 diskutil plist 字段: $1=field
dinfo() {
    diskutil info -plist "$1" 2>/dev/null | python3 -I -c '
import plistlib, sys
d = plistlib.loads(sys.stdin.buffer.read())
v = d.get(sys.argv[1], "")
print("" if v is None else ("true" if v is True else ("false" if v is False else v)))
' "$2"
}

DEPLOY_VARIANT="$(printf '%s' "${MTK_DEPLOY_VARIANT:-release}" | tr 'A-Z' 'a-z')"
case "$DEPLOY_VARIANT" in
    release) VARIANT_DIR="Release" ;;
    debug) VARIANT_DIR="Debug" ;;
    *) fail "invalid MTK_DEPLOY_VARIANT=$MTK_DEPLOY_VARIANT (use release or debug)" ;;
esac
KEXT="$PROJECT/kext/build/sonoma-$VARIANT_DIR/AirportMtk7922.kext"
[ -d "$KEXT" ] || fail "kext not built: $KEXT"
[ -x "$KEXT/Contents/MacOS/AirportMtk7922" ] || fail "kext executable missing (incomplete build): $KEXT/Contents/MacOS/AirportMtk7922"

# 1) 定位 U 盘（含 TomU100 卷的物理盘；可用 MTK_DEPLOY_VOLUME 指定外置卷名）
USB_VOL="${MTK_DEPLOY_VOLUME:-TomU100}"
DEV="$(diskutil list 2>/dev/null | awk -v n="$USB_VOL" 'index($0, n) {print $NF; exit}')"
[ -n "$DEV" ] || fail "volume $USB_VOL not found (USB not plugged?)"
USB_DISK="$(dinfo "$DEV" ParentWholeDisk)"
[ -n "$USB_DISK" ] || fail "cannot resolve parent disk of $DEV"
if [ "$(dinfo "$USB_DISK" Internal)" != "false" ]; then
    fail "refuse: $USB_DISK is not an external disk"
fi
EFI_DEV="$(diskutil list "$USB_DISK" 2>/dev/null | awk '/EFI EFI/ {print $NF; exit}')"
[ -n "$EFI_DEV" ] || fail "no EFI partition on $USB_DISK"

# 2) 挂载（若未挂载；先直接试，再免密 sudo）
MP="$(dinfo "$EFI_DEV" MountPoint)"
if [ -z "$MP" ] || [ ! -d "$MP" ]; then
    /usr/sbin/diskutil mount "$EFI_DEV" >/dev/null 2>&1 || true
    MP="$(dinfo "$EFI_DEV" MountPoint)"
fi
if [ -z "$MP" ] || [ ! -d "$MP" ]; then
    sudo -n /usr/local/sbin/mtk7922-helper mount-efi >/dev/null 2>&1 || true
    MP="$(dinfo "$EFI_DEV" MountPoint)"
fi
if [ -z "$MP" ] || [ ! -d "$MP" ]; then
    fail "cannot mount $EFI_DEV (re-run: sudo sh tools/install-autoloop-privileges.sh — helper now auto-detects the external TomU100 EFI partition)"
fi
[ -d "$MP/EFI/OC" ] || fail "OC folder not found at $MP/EFI/OC"

# 3) 拷贝 kext（无 AppleDouble 垃圾）
COPYFILE_DISABLE=1 rm -rf "$MP/EFI/OC/Kexts/AirportMtk7922.kext" "$MP/EFI/OC/Kexts/._AirportMtk7922.kext"
COPYFILE_DISABLE=1 cp -RX "$KEXT" "$MP/EFI/OC/Kexts/" || fail "copy kext failed"
rm -f "$MP/EFI/OC/Kexts/._AirportMtk7922.kext" 2>/dev/null || true

# 3b) 可选：同时部署 macOS 15 Sequoia 版本（OpenCore 按 MinKernel/MaxKernel 选择）
SEQ_KEXT="$PROJECT/kext/build/sequoia-$VARIANT_DIR/AirportMtk7922.kext"
if [ "${MTK_DEPLOY_AWDL:-0}" = "1" ]; then
    SEQ_KEXT="$PROJECT/kext/build/sequoia-awdl-$VARIANT_DIR/AirportMtk7922.kext"
fi
SEQ_DEST="$MP/EFI/OC/Kexts/AirportMtk7922-Sequoia.kext"
if [ "${MTK_DEPLOY_AWDL:-0}" = "1" ] && [ ! -x "$SEQ_KEXT/Contents/MacOS/AirportMtk7922" ]; then
    fail "MTK_DEPLOY_AWDL=1 but sequoia-awdl kext missing: $SEQ_KEXT/Contents/MacOS/AirportMtk7922"
fi
if [ -d "$SEQ_KEXT" ]; then
    [ -s "$SEQ_KEXT/Contents/MacOS/AirportMtk7922" ] || fail "sequoia kext binary missing/empty: $SEQ_KEXT/Contents/MacOS/AirportMtk7922 (build failed?)"
    COPYFILE_DISABLE=1 rm -rf "$SEQ_DEST" "$MP/EFI/OC/Kexts/._AirportMtk7922-Sequoia.kext"
    COPYFILE_DISABLE=1 cp -RX "$SEQ_KEXT" "$SEQ_DEST" || fail "copy sequoia kext failed"
    rm -f "$MP/EFI/OC/Kexts/._AirportMtk7922-Sequoia.kext" 2>/dev/null || true
fi

# 4) 确保 config.plist 条目存在
python3 -I "$PROJECT/tools/oc_add_kext.py" "$MP/EFI/OC/config.plist" >/dev/null || fail "oc_add_kext failed"

# 4b) 可选：部署 MediaTek 蓝牙固件加载器并临时禁用 Intel 蓝牙（MTK_DEPLOY_BT=1）
if [ "${MTK_DEPLOY_BT:-0}" = "1" ]; then
    BT_DIR="$PROJECT/bluetooth/SimpleMtkBtFw/build/Release"
    for k in SimpleMtkBtFw SimpleMtkBtPatcher; do
        [ -d "$BT_DIR/$k.kext" ] || fail "BT kext not built: $BT_DIR/$k.kext (run sh bluetooth/build_bt.sh)"
        COPYFILE_DISABLE=1 rm -rf "$MP/EFI/OC/Kexts/$k.kext" "$MP/EFI/OC/Kexts/._$k.kext"
        COPYFILE_DISABLE=1 cp -RX "$BT_DIR/$k.kext" "$MP/EFI/OC/Kexts/" || fail "copy $k.kext failed"
        rm -f "$MP/EFI/OC/Kexts/._$k.kext" 2>/dev/null || true
    done
    python3 -I "$PROJECT/tools/oc_bt_patch.py" "$MP/EFI/OC/config.plist" >/dev/null || fail "oc_bt_patch failed"
    if [ "${MTK_HIDE_INTEL_BT:-0}" = "1" ]; then
        UTB="$MP/EFI/OC/Kexts/UTBMap.kext/Contents/Info.plist"
        [ -f "$UTB" ] || fail "UTBMap Info.plist not found: $UTB"
        python3 -I "$PROJECT/tools/oc_usb_disable_intel_bt.py" "$UTB" >/dev/null || fail "oc_usb_disable_intel_bt failed"
    fi
fi

# 4c) 可选：部署 AirportMtkBt 蓝牙套件（替代 SimpleMtkBt*；MTK_DEPLOY_BT=airport）
if [ "${MTK_DEPLOY_BT:-0}" = "airport" ]; then
    BT_DIR="$PROJECT/bluetooth/AirportMtkBt/build/Release"
    for k in AirportMtkBtFw AirportMtkBtPatcher; do
        [ -d "$BT_DIR/$k.kext" ] || fail "BT kext not built: $BT_DIR/$k.kext (run sh bluetooth/build_airportmtkbt.sh)"
        COPYFILE_DISABLE=1 rm -rf "$MP/EFI/OC/Kexts/$k.kext" "$MP/EFI/OC/Kexts/._$k.kext"
        COPYFILE_DISABLE=1 cp -RX "$BT_DIR/$k.kext" "$MP/EFI/OC/Kexts/" || fail "copy $k.kext failed"
        rm -f "$MP/EFI/OC/Kexts/._$k.kext" 2>/dev/null || true
    done
    # 旧 SimpleMtkBt*/BlueToolFixup 仅从配置中移除条目（不加载）；kext 文件保留在 EFI 便于回退
    python3 -I "$PROJECT/tools/oc_bt_airport_patch.py" "$MP/EFI/OC/config.plist" >/dev/null || fail "oc_bt_airport_patch failed"
    for k in AirportMtkBtFw AirportMtkBtPatcher; do
        A="$(shasum -a 256 "$BT_DIR/$k.kext/Contents/MacOS/$k" | awk '{print $1}')"
        B="$(shasum -a 256 "$MP/EFI/OC/Kexts/$k.kext/Contents/MacOS/$k" | awk '{print $1}')"
        [ "$A" = "$B" ] || fail "BT hash mismatch for $k ($A vs $B)"
    done
fi
# 4d) 可选：管理 NVRAM boot-args（MTK_AWDL_BOOTARG=1 添加 -mtkawdl=1；=remove 移除；默认不动）
if [ -n "${MTK_AWDL_BOOTARG:-}" ]; then
    case "$MTK_AWDL_BOOTARG" in
        1) python3 -I "$PROJECT/tools/oc_bootarg.py" "$MP/EFI/OC/config.plist" add -mtkawdl=1 >/dev/null || fail "oc_bootarg add failed" ;;
        remove) python3 -I "$PROJECT/tools/oc_bootarg.py" "$MP/EFI/OC/config.plist" remove -mtkawdl=1 >/dev/null || fail "oc_bootarg remove failed" ;;
        *) fail "invalid MTK_AWDL_BOOTARG=$MTK_AWDL_BOOTARG (use 1 or remove)" ;;
    esac
fi
# 4e) 可选：AWDL 数据面自测 boot-arg（MTK_AWDL_FORCE_SYNC=1 添加 amtk_awdl_force_sync=1；=remove 移除；默认不动）
if [ -n "${MTK_AWDL_FORCE_SYNC:-}" ]; then
    case "$MTK_AWDL_FORCE_SYNC" in
        1) python3 -I "$PROJECT/tools/oc_bootarg.py" "$MP/EFI/OC/config.plist" add amtk_awdl_force_sync=1 >/dev/null || fail "oc_bootarg force_sync add failed" ;;
        remove) python3 -I "$PROJECT/tools/oc_bootarg.py" "$MP/EFI/OC/config.plist" remove amtk_awdl_force_sync=1 >/dev/null || fail "oc_bootarg force_sync remove failed" ;;
        *) fail "invalid MTK_AWDL_FORCE_SYNC=$MTK_AWDL_FORCE_SYNC (use 1 or remove)" ;;
    esac
fi
# 4f) 可选：AWDL 自测用 timing peer（MTK_AWDL_TESTPEER=1 添加 amtk_awdl_testpeer=1；=remove 移除；默认不动）
if [ -n "${MTK_AWDL_TESTPEER:-}" ]; then
    case "$MTK_AWDL_TESTPEER" in
        1) python3 -I "$PROJECT/tools/oc_bootarg.py" "$MP/EFI/OC/config.plist" add amtk_awdl_testpeer=1 >/dev/null || fail "oc_bootarg testpeer add failed" ;;
        remove) python3 -I "$PROJECT/tools/oc_bootarg.py" "$MP/EFI/OC/config.plist" remove amtk_awdl_testpeer=1 >/dev/null || fail "oc_bootarg testpeer remove failed" ;;
        *) fail "invalid MTK_AWDL_TESTPEER=$MTK_AWDL_TESTPEER (use 1 or remove)" ;;
    esac
fi
# 4g) 可选：为 Intel AX210 对比测试安装 ForbiddenItlwm（MTK_DEPLOY_FORBIDDEN=1）
if [ "${MTK_DEPLOY_FORBIDDEN:-0}" = "1" ]; then
    FORBIDDEN_KEXT="${MTK_FORBIDDEN_KEXT:-$PROJECT/.tmp/ref/ForbiddenItlwm/build-sequoia/ForbiddenItlwm.kext}"
    [ -d "$FORBIDDEN_KEXT" ] || fail "ForbiddenItlwm.kext not built: $FORBIDDEN_KEXT"
    [ -x "$FORBIDDEN_KEXT/Contents/MacOS/ForbiddenItlwm" ] || fail "ForbiddenItlwm executable missing: $FORBIDDEN_KEXT"
    COPYFILE_DISABLE=1 rm -rf "$MP/EFI/OC/Kexts/ForbiddenItlwm.kext" "$MP/EFI/OC/Kexts/._ForbiddenItlwm.kext"
    COPYFILE_DISABLE=1 cp -RX "$FORBIDDEN_KEXT" "$MP/EFI/OC/Kexts/" || fail "copy ForbiddenItlwm failed"
    rm -f "$MP/EFI/OC/Kexts/._ForbiddenItlwm.kext" 2>/dev/null || true
    python3 -I "$PROJECT/tools/oc_forbidden.py" "$MP/EFI/OC/config.plist" add >/dev/null || fail "oc_forbidden add failed"
    F1="$(shasum -a 256 "$FORBIDDEN_KEXT/Contents/MacOS/ForbiddenItlwm" 2>/dev/null | awk '{print $1}')"
    F2="$(shasum -a 256 "$MP/EFI/OC/Kexts/ForbiddenItlwm.kext/Contents/MacOS/ForbiddenItlwm" 2>/dev/null | awk '{print $1}')"
    [ -n "$F1" ] && [ "$F1" = "$F2" ] || fail "ForbiddenItlwm hash check failed ($F1 vs $F2)"
elif [ "${MTK_DEPLOY_FORBIDDEN:-0}" = "remove" ]; then
    python3 -I "$PROJECT/tools/oc_forbidden.py" "$MP/EFI/OC/config.plist" remove >/dev/null || fail "oc_forbidden remove failed"
fi
plutil -lint "$MP/EFI/OC/config.plist" >/dev/null || fail "config.plist lint failed"

# 5) 校验哈希一致（必须非空且源/目标一致；防止空文件/构建失败被当成成功）
A="$(shasum -a 256 "$KEXT/Contents/MacOS/AirportMtk7922" 2>/dev/null | awk '{print $1}')"
B="$(shasum -a 256 "$MP/EFI/OC/Kexts/AirportMtk7922.kext/Contents/MacOS/AirportMtk7922" 2>/dev/null | awk '{print $1}')"
[ -n "$A" ] && [ -n "$B" ] || fail "hash check failed: missing binary ($A vs $B)"
[ "$A" = "$B" ] || fail "hash mismatch after copy ($A vs $B)"
if [ -d "$SEQ_DEST" ]; then
    C="$(shasum -a 256 "$SEQ_KEXT/Contents/MacOS/AirportMtk7922" 2>/dev/null | awk '{print $1}')"
    D="$(shasum -a 256 "$SEQ_DEST/Contents/MacOS/AirportMtk7922" 2>/dev/null | awk '{print $1}')"
    [ -n "$C" ] && [ -n "$D" ] || fail "sequoia kext executable missing ($C vs $D)"
    [ "$C" = "$D" ] || fail "sequoia hash mismatch after copy ($C vs $D)"
fi

sync
rm -f "$LOOP/DEPLOY-BLOCKED"
log "OK: deployed $DEPLOY_VARIANT kext ($A${C:+, sequoia $C}) to $MP/EFI/OC/Kexts"
echo "deploy_usb: OK ($DEPLOY_VARIANT) -> $MP/EFI/OC/Kexts/AirportMtk7922.kext"
exit 0
