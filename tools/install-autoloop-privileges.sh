#!/bin/sh
# install-autoloop-privileges.sh — 一次性以 root 运行：安装受限 root helper 并放行免密 sudo。
#   /usr/local/sbin/mtk7922-helper   仅支持 mount-efi / unmount-efi / reboot / status
#   /etc/sudoers.d/mtk7922-autoloop  tomheaven 免密执行该 helper
# 用法（在 Claude Code 里输入）:  ! sudo sh /Volumes/Data/driver-dev/wifi/tools/install-autoloop-privileges.sh
set -eu
if [ "$(id -u)" != "0" ]; then
    echo "usage: sudo sh tools/install-autoloop-privileges.sh" >&2
    exit 1
fi
SRC="$(cd "$(dirname "$0")" && pwd)/helper/mtk7922-helper"
TARGET_USER="${SUDO_USER:-tomheaven}"
install -o root -g wheel -m 0755 "$SRC" /usr/local/sbin/mtk7922-helper
FILE=/etc/sudoers.d/mtk7922-autoloop
cat > "$FILE" <<EOS
# AirportMtk7922 auto-loop: 仅放行受限 helper（U 盘 EFI 挂载/卸载、重启）
$TARGET_USER ALL=(root) NOPASSWD: /usr/local/sbin/mtk7922-helper
EOS
chmod 440 "$FILE"
/usr/sbin/visudo -c -f "$FILE"
echo "installed /usr/local/sbin/mtk7922-helper + $FILE for user $TARGET_USER"
