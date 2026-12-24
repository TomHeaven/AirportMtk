#!/bin/sh
# dashboard_watch.sh — 后台监视 progress.md / state.log / 最新报告，变更即刷新 dashboard.html
PROJECT="/Volumes/Data/driver-dev/wifi"
LOOP="$PROJECT/.tmp/auto-loop"
LAST=""
while :; do
    [ -f "$LOOP/enabled" ] || exit 0
    [ -f "$LOOP/stop" ] && exit 0
    if [ -f "$LOOP/REBOOTING" ]; then
        sleep 2
        continue
    fi
    SUM="$(cat "$LOOP/progress.md" "$LOOP/state.log" "$LOOP/reboot_budget" 2>/dev/null | shasum -a 256 | awk '{print $1}')"
    RP="$(ls -t "$LOOP"/report-*.txt 2>/dev/null | head -1)"
    if [ -n "$RP" ]; then
        SUM="$SUM $(stat -f '%m' "$RP" 2>/dev/null)"
    fi
    SUM="$SUM $(pgrep -f 'npm-global/bin/claude -p' 2>/dev/null | tr '\n' ',')"
    if [ "$SUM" != "$LAST" ]; then
        /usr/bin/python3 -I "$PROJECT/tools/gen_dashboard.py" >/dev/null 2>&1
        LAST="$SUM"
    fi
    sleep 2
done
