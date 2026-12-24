#!/bin/sh
# AirportMtk7922 轻量性能/诊断探针（只读 ioreg；可选短时单流下载测试）。
# 用法: sh tools/perf_probe.sh [--curl] [--iface en3]
#   --curl   额外执行一次 3s 单流下载（HuaweiCloud 镜像；避免长时间/并发压测）
# 输出: 关键 Mtk* 诊断属性 + 可选吞吐。
set -eu
cd "$(dirname "$0")/.."

IFACE=en3
DO_CURL=0
while [ $# -gt 0 ]; do
    case "$1" in
        --curl) DO_CURL=1 ;;
        --iface) shift; IFACE="${1:-en3}" ;;
        *) echo "usage: $0 [--curl] [--iface en3]" >&2; exit 2 ;;
    esac
    shift
done

IOREG=$(ioreg -r -n AirportMtk7922 -l -w 0 2>/dev/null || true)
if [ -z "$IOREG" ]; then
    echo "perf_probe: AirportMtk7922 not found in IORegistry" >&2
    exit 1
fi

prop() {
    printf '%s\n' "$IOREG" | grep -o "\"$1\" = \"[^\"]*\"" | head -n 1 | sed 's/^"[^"]*" = "//; s/"$//'
}

echo "time: $(date '+%Y-%m-%d %H:%M:%S')  uptime: $(uptime | sed 's/^.*up //; s/,.*load/ load/')"
for k in MtkStaState MtkChanCap MtkChanSet MtkScanAll MtkBss MtkBa MtkWpa MtkRing MtkTiming MtkTcpDiag MtkRxTid MtkTx MtkTxs MtkTxCtrl; do
    v=$(prop "$k")
    [ -n "$v" ] && echo "$k: $v"
done

if [ "$(ifconfig "$IFACE" 2>/dev/null | grep -c 'inet ')" -gt 0 ]; then
    echo "iface $IFACE: $(ifconfig "$IFACE" | grep 'inet ' | head -n 1 | awk '{print $2}')"
fi

if [ "$DO_CURL" = "1" ]; then
    if ! ping -c 1 -W 1000 10.67.1.1 >/dev/null 2>&1; then
        echo "perf_probe: gateway unreachable, skip --curl" >&2
    else
        printf 'dl(3s,%s): ' "$IFACE"
        # Note: curl exits 28 (timeout) when --max-time stops a streaming
        # download, so capture its -w output instead of testing exit code.
        _dl=$(curl --interface "$IFACE" --max-time 3 -o /dev/null -s \
            -w 'bytes=%{size_download} speed=%{speed_download}' \
            https://mirrors.huaweicloud.com/ubuntu/ls-lR.gz || true)
        printf '%s\n' "${_dl:-bytes=0 speed=0}"
        unset _dl
    fi
fi
