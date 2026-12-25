#!/bin/sh
# auto_reboot.sh — 自动闭环：受「重启配额」限制的自动重启。
#   配额文件: .tmp/auto-loop/reboot_budget（初始 10）
#   每次成功发起重启 -1；配额为 0 时拒绝重启，写 stop 标记并停止自动闭环。
# 验证模式: .tmp/auto-loop/verify-mode = auto（默认，自动重启）| manual（只写 VERIFY-PENDING 等手动重启）
# 用法: sh tools/auto_reboot.sh [--force]（--force 忽略 no-reboot 与 manual 模式，不绕过配额）
set -u
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin"
PROJECT="/Volumes/Data/driver-dev/wifi"
LOOP="$PROJECT/.tmp/auto-loop"
BUDGET_FILE="$LOOP/reboot_budget"
BUDGET_INIT=1000
mkdir -p "$LOOP"
log() { echo "$(date '+%F %T') reboot: $*" >> "$LOOP/state.log"; }

if [ -f "$LOOP/no-reboot" ] && [ "${1:-}" != "--force" ]; then
    log "suppressed (no-reboot marker present)"
    echo "auto_reboot: suppressed by .tmp/auto-loop/no-reboot"
    exit 1
fi

# ---- 重启配额检查 ----
if [ ! -s "$BUDGET_FILE" ]; then
    echo "$BUDGET_INIT" > "$BUDGET_FILE"
fi
BUDGET="$(tr -dc '0-9' < "$BUDGET_FILE" 2>/dev/null)"
[ -n "$BUDGET" ] || BUDGET=0
if [ "$BUDGET" -le 0 ]; then
    date '+%F %T' > "$LOOP/REBOOT-BUDGET-EXHAUSTED"
    touch "$LOOP/stop"
    log "BLOCKED: reboot budget exhausted (0/${BUDGET_INIT}); stop marker written"
    echo "auto_reboot: reboot budget exhausted (0/${BUDGET_INIT}); not rebooting" >&2
    /usr/bin/osascript -e "display notification \"自动重启配额已用完（0/${BUDGET_INIT}），已停止自动闭环\" with title \"AirportMtk7922 auto-loop\"" >/dev/null 2>&1 || true
    exit 3
fi

# ---- 验证模式：manual 时只写 VERIFY-PENDING，不自动重启（--force 可强制立即重启） ----
VMODE="$(cat "$LOOP/verify-mode" 2>/dev/null || echo auto)"
[ -n "$VMODE" ] || VMODE=auto
if [ "$VMODE" = "manual" ] && [ "${1:-}" != "--force" ]; then
    date '+%F %T' > "$LOOP/VERIFY-PENDING"
    log "manual verify mode: reboot deferred; VERIFY-PENDING written (run: sh tools/auto_reboot.sh --force or reboot manually)"
    echo "auto_reboot: manual verify mode — 新 kext 已部署，等待手动重启验证（VERIFY-PENDING）"
    exit 4
fi

# 先扣减配额（重启成功即生效；如果所有重启方式都失败则回滚）
REMAIN=$((BUDGET - 1))
echo "$REMAIN" > "$BUDGET_FILE"
date '+%F %T' > "$LOOP/REBOOTING"

# 0) Wake the display before shutdown: on this hackintosh a reboot issued
# while the display is asleep has been observed to hang with a black screen
# (2026-12-25 00:45, required hard reset).  caffeinate -u declares user
# activity so the panel is on before the shutdown transition starts.
if [ -x /usr/bin/caffeinate ]; then
    /usr/bin/caffeinate -u -t 2 >/dev/null 2>&1 || true
    sleep 1
fi

# 1) 受限 root helper（sudoers 免密放行，LaunchAgent 上下文可靠）
if sudo -n /usr/local/sbin/mtk7922-helper reboot >/dev/null 2>&1; then
    log "OK: reboot via mtk7922-helper (reboot budget ${BUDGET}->${REMAIN}, remaining ${REMAIN}/${BUDGET_INIT})"
    echo "auto_reboot: reboot issued (budget remaining ${REMAIN}/${BUDGET_INIT})"
    exit 0
fi

# 2) 交互会话里的 osascript（LaunchAgent 上下文可能卡 TCC，故超时保护）
(/usr/bin/osascript -e 'tell application "System Events" to restart' >/dev/null 2>&1) &
pid=$!
i=0
while [ "$i" -lt 8 ]; do
    kill -0 "$pid" 2>/dev/null || break
    sleep 1; i=$((i + 1))
done
if kill -0 "$pid" 2>/dev/null; then
    kill "$pid" 2>/dev/null
else
    wait "$pid"; rc=$?
    if [ "${rc:-1}" = "0" ]; then
        log "OK: restart via System Events (osascript) (reboot budget ${BUDGET}->${REMAIN}, remaining ${REMAIN}/${BUDGET_INIT})"
        echo "auto_reboot: reboot issued (budget remaining ${REMAIN}/${BUDGET_INIT})"
        exit 0
    fi
fi

# 所有方式失败：回滚配额，清 REBOOTING，写标记
rm -f "$LOOP/REBOOTING"
echo "$BUDGET" > "$BUDGET_FILE"
date '+%F %T' > "$LOOP/REBOOT-NEEDED"
log "FAIL: no reboot method available; quota restored to ${BUDGET}/${BUDGET_INIT}; REBOOT-NEEDED written"
echo "auto_reboot: cannot reboot automatically (install privileges: sudo sh tools/install-autoloop-privileges.sh)" >&2
/usr/bin/osascript -e 'display notification "自动重启未执行：需要一次 sudo 安装权限脚本（见 tools/install-autoloop-privileges.sh）" with title "AirportMtk7922 auto-loop"' >/dev/null 2>&1 || true
exit 2
