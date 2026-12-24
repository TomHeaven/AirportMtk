#!/bin/sh
# p1_autocheck.sh — 由 LaunchAgent「com.tomheaven.mtk7922.p1check」在每次登录时自动运行。
# 无需用户输入：自动收集 P1 冒烟测试所需信息 → 调用 p1_analyze.py 生成结论 →
# 写入 .tmp/p1-auto/report-<时间>.txt 与 latest.txt，并弹出一条系统通知。
set -u
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin"
PROJECT="/Volumes/Data/driver-dev/wifi"
OUT="$PROJECT/.tmp/p1-auto"

# /Volumes/Data 若是后挂载的卷，最多等 180 秒
i=0
while [ ! -d "$PROJECT/tools" ] && [ "$i" -lt 90 ]; do
    sleep 2
    i=$((i + 1))
done

mkdir -p "$OUT"
TS="$(date '+%Y%m%d-%H%M%S')"
RAW="$OUT/raw-$TS.txt"
BOOT_EPOCH="$(sysctl -n kern.boottime 2>/dev/null | awk '{print $4}' | tr -d ',')"

{
    echo "=== meta ==="
    echo "date: $(date '+%Y-%m-%d %H:%M:%S %z')"
    echo "uname: $(uname -a)"
    echo "darwin: $(uname -r)"
    echo "sw_vers: $(sw_vers -productVersion 2>/dev/null) ($(sw_vers -buildVersion 2>/dev/null))"
    echo "bootsessionuuid: $(sysctl -n kern.bootsessionuuid 2>/dev/null)"
    echo "boot_epoch: $BOOT_EPOCH"

    echo
    echo "=== kextstat ==="
    kextstat 2>/dev/null | grep -E 'com\.tomheaven\.AirportMtk7922|com\.zxystd\.AirportItlwm|com\.zxystd' || echo "(none)"

    echo
    echo "=== ioreg ==="
    ioreg -l -w0 -p IOService 2>/dev/null | grep -E 'MtkPCIEDeviceWrapper|AirportMtk7922|MtkMwx' | head -20 || true
    echo "-- AirportMtk7922 props --"
    ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null | grep -E '"(IOClass|IOModel|IOVendor|built-in|Mtk[A-Za-z0-9]+)"' | head -120 || true
    echo "-- MtkPCIEDeviceWrapper --"
    ioreg -r -c MtkPCIEDeviceWrapper -l -w0 2>/dev/null | head -15 || true
    echo "-- IO80211Interface instances --"
    ioreg -r -c IO80211Interface -l -w0 2>/dev/null | grep -E '^\+-o |  \+-o ' | head -10 || true

    echo
    echo "=== hardware ports ==="
    networksetup -listallhardwareports 2>&1

    echo
    echo "=== ifconfig (names + ether) ==="
    ifconfig -a 2>/dev/null | grep -E '^[a-z0-9]+:|^\tether ' | head -40

    echo
    echo "=== ifconfig detail ==="
    ifconfig -a 2>/dev/null | head -120 || true

    echo
    echo "=== MTK connectivity ==="
    MTK_MAC="$(ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null | sed -n 's/.*"MtkMac" = "\([^"]*\)".*/\1/p' | head -1 | tr 'A-F' 'a-f')"
    MTK_DEV=""
    if [ -n "$MTK_MAC" ]; then
        for _d in $(ifconfig -l 2>/dev/null); do
            if ifconfig "$_d" 2>/dev/null | grep -qi "ether $MTK_MAC"; then
                MTK_DEV="$_d"
                break
            fi
        done
    fi
    echo "mtk_dev: ${MTK_DEV:-unknown} mac: ${MTK_MAC:-unknown}"
    if [ -n "$MTK_DEV" ]; then
        MTK_IP="$(ifconfig "$MTK_DEV" 2>/dev/null | awk '/inet /{print $2; exit}')"
        _j=0
        while [ -z "$MTK_IP" ] && [ "$_j" -lt 15 ]; do
            sleep 1
            MTK_IP="$(ifconfig "$MTK_DEV" 2>/dev/null | awk '/inet /{print $2; exit}')"
            _j=$((_j + 1))
        done
        GW="$(route -n get default 2>/dev/null | awk '/gateway:/{print $2; exit}')"
        echo "iface: $(ifconfig "$MTK_DEV" 2>/dev/null | grep -E 'status:|inet ' | tr '\n' ' ')"
        echo "mtk_ip: ${MTK_IP:-none} gateway: ${GW:-none}"
        if [ -n "$MTK_IP" ] && [ -n "$GW" ]; then
            ping -b "$MTK_DEV" -c 2 -W 2000 "$GW" 2>&1 | tail -4
        fi
    fi

    echo
    echo "=== kernel log (last 3h, filtered) ==="
    # 涵盖本次启动以及（若上次启动失败）上一次启动的持久化内核日志
    /usr/bin/log show --last 3h --style compact --predicate 'process == "kernel"' 2>/dev/null \
        | grep -iE 'MT7922|AirportMtk7922|MtkMwx|MtkPCIEDeviceWrapper|ieee80211_ifattach|net80211 attached|com\.tomheaven|panic\(cpu|Kernel panic|panic: |Debugger called|Can.t load kext|failed to load|Kernel extension|attach fail|OSMetaClass' \
        | grep -viE 'IOExtensiblePaniclog|watchdog|\(Sandbox\)' \
        | tail -150 || true

    echo
    echo "=== panics (last 24h) ==="
    find /Library/Logs/DiagnosticReports -maxdepth 1 -iname '*panic*' -mtime -1 -print 2>/dev/null | head -10
    newest="$(ls -t /Library/Logs/DiagnosticReports/panic* 2>/dev/null | head -1)"
    if [ -n "${newest:-}" ]; then
        echo "-- newest panic report: $newest"
        echo "-- mtime: $(stat -f '%Sm' "$newest" 2>/dev/null)"
        head -c 3000 "$newest" 2>/dev/null
        echo
    fi
    echo "=== END ==="
} > "$RAW" 2>&1

python3 -I "$PROJECT/tools/p1_analyze.py" "$RAW" > "$OUT/report-$TS.txt" 2>&1 || true
cp "$OUT/report-$TS.txt" "$OUT/latest.txt" 2>/dev/null || true

python3 -I "$PROJECT/tools/gen_dashboard.py" >/dev/null 2>&1 || true

STATUS="$(grep -m1 '^SUMMARY:' "$OUT/report-$TS.txt" 2>/dev/null | sed 's/^SUMMARY: *//')"
[ -n "$STATUS" ] || STATUS="UNKNOWN"
/usr/bin/osascript -e "display notification \"P1 auto-check: $STATUS (report: .tmp/p1-auto/latest.txt)\" with title \"AirportMtk7922\"" >/dev/null 2>&1 || true
