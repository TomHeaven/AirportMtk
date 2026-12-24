#!/bin/sh
# 下载并校验 MT7922 固件到 fw/cache/（二进制不入 git）。
# 用法: sh fw/fetch_firmware.sh
set -eu
cd "$(dirname "$0")"
mkdir -p cache

# 固件来源: linux-firmware mediatek/ 目录。上游在 2026-08 更新过 RAM code，
# 本项目固定到与 SHA256SUMS 对应的版本；通过 GitHub mirror 的 blob API 获取。
REPO="hbyonly1/itlmt7922-wifi"
fetch_blob() {
    name="$1"; sha="$2"
    [ -s "cache/$name" ] && return 0
    echo "fetching $name ..."
    curl -fsSL --retry 5 -H 'Accept: application/vnd.github+json' \
        -o "cache/$name.b64.json" "https://api.github.com/repos/$REPO/git/blobs/$sha"
    python3 -I -c 'import json,base64,sys; d=json.load(open(sys.argv[1])); sys.stdout.buffer.write(base64.b64decode(d["content"]))' \
        "cache/$name.b64.json" > "cache/$name"
    rm -f "cache/$name.b64.json"
}

fetch_blob WIFI_MT7922_patch_mcu_1_1_hdr.bin 9d990796d74e1658b7bc5699ac2ea52d741f3c48
fetch_blob WIFI_RAM_CODE_MT7922_1.bin       c18871c47e6a57e9755a2d42e1bb8b21ac28ef36

(cd cache && shasum -a 256 -c ../SHA256SUMS)
echo "firmware OK (fw/cache/)"
