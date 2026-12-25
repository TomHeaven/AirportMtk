#!/bin/sh
# deploy_usb.sh — 把 kext/build/Release/AirportMtk7922.kext 部署到 TomU100 优盘的 EFI 分区
# （只动外置盘；绝不动内置盘 EFI）。幂等。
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

KEXT="$PROJECT/kext/build/Release/AirportMtk7922.kext"
[ -d "$KEXT" ] || fail "kext not built: $KEXT"

# 1) 定位 U 盘（含 TomU100 卷的物理盘）
DEV="$(diskutil list 2>/dev/null | awk '/TomU100/ {print $NF; exit}')"
[ -n "$DEV" ] || fail "volume TomU100 not found (USB not plugged?)"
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
plutil -lint "$MP/EFI/OC/config.plist" >/dev/null || fail "config.plist lint failed"

# 5) 校验哈希一致
A="$(shasum -a 256 "$KEXT/Contents/MacOS/AirportMtk7922" | awk '{print $1}')"
B="$(shasum -a 256 "$MP/EFI/OC/Kexts/AirportMtk7922.kext/Contents/MacOS/AirportMtk7922" | awk '{print $1}')"
[ "$A" = "$B" ] || fail "hash mismatch after copy ($A vs $B)"

sync
rm -f "$LOOP/DEPLOY-BLOCKED"
log "OK: deployed kext ($A) to $MP/EFI/OC/Kexts"
echo "deploy_usb: OK -> $MP/EFI/OC/Kexts/AirportMtk7922.kext"
exit 0
