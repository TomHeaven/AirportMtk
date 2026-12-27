#!/bin/sh
# 下载并校验 Connac2 同族固件到 fw/cache/（二进制不入 git）。
# 覆盖 MT7922（现有硬件）以及 P9a 的 MT7921/MT7920/MT7902 固件集。
# 用法: sh fw/fetch_firmware.sh
set -eu
cd "$(dirname "$0")"
mkdir -p cache

# 固件来源: linux-firmware mediatek/ 目录（MT7925 位于 mediatek/mt7925/）。
# 主源 kernel.org cgit plain；备用第三方镜像（2026-12-25 用户明确授权，逐文件
# 按 SHA256SUMS 固定哈希校验后才写入 cache；旧快照镜像若哈希不符会被拒绝）。
# 目前版本：
#   MT7922 patch 构建日期 20261202143209 / RAM build_date 20261202143312
#   MT7921 patch 20260224110909 / RAM build_date 20260224110949
#   MT7920 patch 20260224110857 / RAM build_date 20260224110939
#   MT7902 patch 20251212032046 / RAM build_date 20251212032127
#   MT7925 patch 20261126112940 / RAM build_date 20261126113102
#     （2026-12-26 用户明确授权直接使用 MT7925 固件；patch 与 RAM 哈希已在
#      kernel.org 及三个活跃 GitHub 镜像逐字节核对，详见 fw/README.md）
# 同族 6 个文件已与 pop-os、endlessm GitHub 镜像及 Debian firmware-mediatek
# 20261124-1 包三方逐字节一致核对（详见 fw/README.md）。
KORG="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek"
MIRRORS="https://raw.githubusercontent.com/pop-os/linux-firmware/master/mediatek
https://raw.githubusercontent.com/endlessm/linux-firmware/master/mediatek"
# MT7925 lives in mediatek/mt7925/; pop-os/endlessm only carry the older
# 2026-06-05 snapshot (hash mismatch is rejected), so use active mirrors.
KORG_7925="$KORG/mt7925"
MIRRORS_7925="https://raw.githubusercontent.com/kernelorg-mirror/linux_kernel_git_firmware_linux-firmware/main/mediatek/mt7925
https://raw.githubusercontent.com/external-mirrors/linux-firmware/main/mediatek/mt7925
https://raw.githubusercontent.com/mj22226/linux-firmware/main/mediatek/mt7925"

expected_hash() {
    awk -v n="$1" '$2==n {print $1; exit}' SHA256SUMS
}

hash_ok() {
    [ -s "$1" ] || return 1
    h=$(shasum -a 256 "$1" | awk '{print $1}')
    [ "$h" = "$2" ]
}

fetch_one() {
    name="$1"
    want=$(expected_hash "$name")
    if [ -z "$want" ]; then
        echo "error: no SHA256SUMS entry for $name" >&2
        return 1
    fi
    if hash_ok "cache/$name" "$want"; then
        return 0
    fi
    rm -f "cache/$name"
    for base in "$KORG" $MIRRORS; do
        echo "fetching $name from $base ..."
        rm -f "cache/$name.tmp"
        if curl -4 -fsSL --retry 2 --connect-timeout 15 --max-time 120 \
             -o "cache/$name.tmp" "$base/$name"; then
            if hash_ok "cache/$name.tmp" "$want"; then
                mv "cache/$name.tmp" "cache/$name"
                return 0
            fi
            echo "WARN: hash mismatch for $name from $base — rejected" >&2
        fi
        rm -f "cache/$name.tmp"
    done
    echo "error: failed to fetch verified $name" >&2
    return 1
}

fetch_one_7925() {
    name="$1"
    want=$(expected_hash "$name")
    if [ -z "$want" ]; then
        echo "error: no SHA256SUMS entry for $name" >&2
        return 1
    fi
    if hash_ok "cache/$name" "$want"; then
        return 0
    fi
    rm -f "cache/$name"
    for base in "$KORG_7925" $MIRRORS_7925; do
        echo "fetching $name from $base ..."
        rm -f "cache/$name.tmp"
        if curl -4 -fsSL --retry 2 --connect-timeout 15 --max-time 120 \
             -o "cache/$name.tmp" "$base/$name"; then
            if hash_ok "cache/$name.tmp" "$want"; then
                mv "cache/$name.tmp" "cache/$name"
                return 0
            fi
            echo "WARN: hash mismatch for $name from $base — rejected" >&2
        fi
        rm -f "cache/$name.tmp"
    done
    echo "error: failed to fetch verified $name" >&2
    return 1
}

fetch_one WIFI_MT7922_patch_mcu_1_1_hdr.bin
fetch_one WIFI_RAM_CODE_MT7922_1.bin
fetch_one WIFI_MT7961_patch_mcu_1_2_hdr.bin
fetch_one WIFI_RAM_CODE_MT7961_1.bin
fetch_one WIFI_MT7961_patch_mcu_1a_2_hdr.bin
fetch_one WIFI_RAM_CODE_MT7961_1a.bin
fetch_one WIFI_MT7902_patch_mcu_1_1_hdr.bin
fetch_one WIFI_RAM_CODE_MT7902_1.bin
fetch_one_7925 WIFI_MT7925_PATCH_MCU_1_1_hdr.bin
fetch_one_7925 WIFI_RAM_CODE_MT7925_1_1.bin

(cd cache && shasum -a 256 -c ../SHA256SUMS)
echo "firmware OK (fw/cache/)"
