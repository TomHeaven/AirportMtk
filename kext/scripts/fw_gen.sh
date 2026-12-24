#!/bin/sh
# fw_gen.sh — Xcode "Generate Firmware" 构建阶段调用。
# 用法: scripts/fw_gen.sh -P <fw_cache_dir>
# 生成 $(PROJECT_DIR)/include/FwBinary.cpp（仅当不存在或固件更新时重新生成）。
set -eu
script_dir="$(cd "$(dirname "$0")" && pwd)"
proj_dir="$(cd "$script_dir/.." && pwd)"
fw_dir="${proj_dir}/../fw/cache"
out="${proj_dir}/include/FwBinary.cpp"

while [ $# -gt 0 ]; do
    case "$1" in
        -P) fw_dir="$2"; shift ;;
    esac
    shift
done

if [ -z "${PROJECT_DIR:-}" ]; then
    proj_dir="$proj_dir"
fi

if [ ! -d "$fw_dir" ] || ! ls "$fw_dir"/*.bin >/dev/null 2>&1; then
    echo "error: MT7922 firmware not found in $fw_dir — run fw/fetch_firmware.sh first" >&2
    exit 1
fi

need=0
if [ ! -s "$out" ]; then
    need=1
else
    for f in "$fw_dir"/*.bin; do
        if [ "$f" -nt "$out" ]; then need=1; fi
    done
fi

if [ "$need" = 1 ]; then
    python3 -I "$script_dir/gen_fw.py" "$fw_dir" "$out"
fi
