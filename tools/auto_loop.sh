#!/bin/sh
# auto_loop.sh — 由 LaunchAgent「com.tomheaven.mtk7922.autoloop」在登录时启动（同一 boot 常驻长跑）：
#   1) 每个 boot 首次进入时运行 tools/p1_autocheck.sh（采集 + 分析 + 刷新 dashboard.html）
#   2) 同 boot 内连续续跑无头 Claude Code（不重启）：每轮更新 progress.md → 立即下一轮
#   3) 无进展 / 异常进入空闲并周期重试；连续无进展或连续异常则写 stop
#   4) 重启只用于「新 kext 真机验证」：由 Claude 调用 tools/auto_reboot.sh（verify-mode: auto/manual）
set -u
export PATH="/Users/tomheaven/.npm-global/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
export HOME="/Users/tomheaven"
PROJECT="/Volumes/Data/driver-dev/wifi"
LOOP="$PROJECT/.tmp/auto-loop"
CLAUDE="/Users/tomheaven/.npm-global/bin/claude"
SOFT_MAX_ROUNDS="${AUTOLOOP_MAX_ROUNDS_PER_BOOT:-30}"
GLOBAL_MAX_RUNS="${AUTOLOOP_MAX_TOTAL_RUNS:-0}"  # 2026-12-25: 按用户要求默认不设全局轮次上限（0=无限；如需上限设 AUTOLOOP_MAX_TOTAL_RUNS>0）
IDLE_RETRY_SEC="${AUTOLOOP_IDLE_RETRY_SEC:-60}"
COOLDOWN_SEC="${AUTOLOOP_COOLDOWN_SEC:-300}"
ROUND_BUDGET="${AUTOLOOP_ROUND_BUDGET_USD:-30}"

i=0
while [ ! -d "$PROJECT/tools" ] && [ "$i" -lt 90 ]; do sleep 2; i=$((i + 1)); done
mkdir -p "$LOOP"
log() { echo "$(date '+%F %T') loop: $*" >> "$LOOP/state.log"; }

# 单实例锁（防止重复启动长跑进程）。必须校验旧 PID 的命令行确实是
# auto_loop.sh：重启后旧 PID 可能被系统进程复用（曾出现 908=askpermissiond），
# 仅 kill -0 会误判“已有实例”导致新 boot 的 auto_loop 直接退出。
PIDFILE="$LOOP/auto_loop.pid"
if [ -f "$PIDFILE" ]; then
    OLD="$(cat "$PIDFILE" 2>/dev/null)"
    if [ -n "$OLD" ] && [ "$OLD" != "$$" ] && kill -0 "$OLD" 2>/dev/null; then
        OLDCMD="$(ps -p "$OLD" -o command= 2>/dev/null)"
        case "$OLDCMD" in
            *auto_loop.sh*)
                exit 0 ;;
            *)
                log "stale pidfile $OLD (pid now: ${OLDCMD:-?}); taking over" ;;
        esac
    fi
fi
echo "$$" > "$PIDFILE"
trap 'rm -f "$PIDFILE"' EXIT INT TERM

BOOT="$(sysctl -n kern.bootsessionuuid 2>/dev/null)"
FIRST_IN_BOOT=0
if [ -f "$LOOP/last_boot_uuid" ] && [ "$(cat "$LOOP/last_boot_uuid" 2>/dev/null)" = "$BOOT" ]; then
    log "same boot ${BOOT} resume (skip check)"
else
    FIRST_IN_BOOT=1
    echo "$BOOT" > "$LOOP/last_boot_uuid"
    rm -f "$LOOP/REBOOTING" "$LOOP/VERIFY-PENDING" "$LOOP/no_progress_count" "$LOOP/error_count"
    log "boot $BOOT start"
fi

# 后台面板刷新监视器：progress.md/state.log 变更即重生成 dashboard.html，
# 避免长时间轮次中“下一步”要等轮次结束才更新（旧 PID 复用校验同上）。
# 必须在 FIRST_IN_BOOT 清理 REBOOTING 标记之后启动，否则 watcher 会误判正在重启退出。
WPIDFILE="$LOOP/dashboard_watch.pid"
WSTART=0
if [ -f "$WPIDFILE" ]; then
    WOLD="$(cat "$WPIDFILE" 2>/dev/null)"
    if [ -n "$WOLD" ] && kill -0 "$WOLD" 2>/dev/null; then
        WOLDCMD="$(ps -p "$WOLD" -o command= 2>/dev/null)"
        case "$WOLDCMD" in
            *dashboard_watch.sh*) : ;;
            *) WSTART=1 ;;
        esac
    else
        WSTART=1
    fi
else
    WSTART=1
fi
if [ "$WSTART" = 1 ]; then
    /bin/sh "$PROJECT/tools/dashboard_watch.sh" >/dev/null 2>&1 &
    echo $! > "$WPIDFILE"
fi

if [ "$FIRST_IN_BOOT" = 1 ]; then
    # 等默认路由就绪（最多 120 秒），无头 Claude 需要联网
    j=0
    while ! /sbin/route -n get default >/dev/null 2>&1 && [ "$j" -lt 60 ]; do sleep 2; j=$((j + 1)); done
    /bin/sh "$PROJECT/tools/p1_autocheck.sh" >/dev/null 2>&1 || true
    VERDICT="$(grep -m1 '^SUMMARY:' "$PROJECT/.tmp/p1-auto/latest.txt" 2>/dev/null | sed 's/^SUMMARY: *//')"
    log "check verdict: ${VERDICT:-UNKNOWN}"
fi

cd "$PROJECT" || exit 0

# 鉴权环境变量（ANTHROPIC_AUTH_TOKEN / BASE_URL / MODEL）定义在 ~/.zshrc，需用交互式登录 zsh 才能加载
run_claude() {
    if [ "$1" = "resume" ]; then
        TERM=xterm /bin/zsh -lic 'exec "$0" -p "$(cat tools/auto_prompt.md)" --resume "$1" --permission-mode auto --output-format text --max-budget-usd "$2"' "$CLAUDE" "$2" "$3" > "$OUT" 2> "$ERR"
    else
        TERM=xterm /bin/zsh -lic 'exec "$0" -p "$(cat tools/auto_prompt.md)" --continue --permission-mode auto --output-format text --max-budget-usd "$1"' "$CLAUDE" "$3" > "$OUT" 2> "$ERR"
    fi
}

# 带 stop/enabled/REBOOTING 感知的等待（每 10 秒醒来检查标记）
wait_sec() {
    w=0
    while [ "$w" -lt "$1" ]; do
        sleep 10
        w=$((w + 10))
        [ -f "$LOOP/stop" ] && return 0
        [ -f "$LOOP/enabled" ] || return 0
        [ -f "$LOOP/REBOOTING" ] && return 0
    done
    return 0
}

ROUND_IN_BOOT=0
IDLE_LOGGED=0

while :; do
    # ---- 退出/暂停条件 ----
    [ -f "$LOOP/enabled" ] || { log "autoloop disabled (no enabled marker); exit"; break; }
    [ -f "$LOOP/stop" ] && { log "stop marker present; exit loop"; break; }
    [ -f "$LOOP/REBOOTING" ] && { log "REBOOTING marker present; exit (reboot in progress)"; break; }
    [ -f "$LOOP/REBOOT-NEEDED" ] && { log "REBOOT-NEEDED marker present; exit loop"; break; }
    [ -f "$LOOP/DEPLOY-BLOCKED" ] && { log "DEPLOY-BLOCKED marker present; exit loop"; break; }
    if [ -f "$LOOP/VERIFY-PENDING" ]; then
        [ "$IDLE_LOGGED" = 2 ] || { log "VERIFY-PENDING: waiting for manual reboot verification (no round started)"; IDLE_LOGGED=2; }
        wait_sec 10
        continue
    fi
    RUNS="$(grep -c ' claude: finished' "$LOOP/state.log" 2>/dev/null)" || RUNS=0
    if [ "${GLOBAL_MAX_RUNS:-0}" -gt 0 ] && [ "${RUNS:-0}" -ge "$GLOBAL_MAX_RUNS" ]; then
        touch "$LOOP/stop"
        log "global run cap ${GLOBAL_MAX_RUNS} reached ($RUNS); stop marker written"
        break
    fi
    if [ "$ROUND_IN_BOOT" -ge "$SOFT_MAX_ROUNDS" ]; then
        log "soft cap ${SOFT_MAX_ROUNDS} rounds in this boot reached; cooldown ${COOLDOWN_SEC}s (no reboot)"
        wait_sec "$COOLDOWN_SEC"
        ROUND_IN_BOOT=0
        continue
    fi

    # ---- 跑一轮无头 Claude ----
    ROUND_IN_BOOT=$((ROUND_IN_BOOT + 1))
    SID="$(cat "$LOOP/session_id" 2>/dev/null || true)"
    TS="$(date '+%Y%m%d-%H%M%S')"
    OUT="$LOOP/run-$TS.out"
    ERR="$LOOP/run-$TS.err"
    BEFORE="$(shasum -a 256 "$LOOP/progress.md" 2>/dev/null | awk '{print $1}')"
    log "claude: starting round $ROUND_IN_BOOT (same-boot, resume=${SID:-none})"
    if [ -n "$SID" ] && [ -f "$HOME/.claude/projects/-Volumes-Data-driver-dev-wifi/$SID.jsonl" ]; then
        run_claude resume "$SID" "$ROUND_BUDGET"; RC=$?
    else
        run_claude continue "" "$ROUND_BUDGET"; RC=$?
    fi
    if [ "$RC" != 0 ] && grep -qiE 'no conversation found|session.*not found' "$ERR" 2>/dev/null; then
        log "claude: resume failed (rc=$RC), retrying with --continue"
        run_claude continue "" "$ROUND_BUDGET"; RC=$?
    fi
    log "claude: finished round $ROUND_IN_BOOT rc=$RC out=run-$TS.out err=run-$TS.err"
    python3 -I "$PROJECT/tools/gen_dashboard.py" >/dev/null 2>&1 || true
    IDLE_LOGGED=0

    # ---- 轮次结果判定（不触发重启；重启只可能来自轮内 auto_reboot.sh 写的 REBOOTING） ----
    if [ -f "$LOOP/REBOOTING" ]; then
        log "reboot requested by verification round $ROUND_IN_BOOT; exit (machine rebooting)"
        break
    fi
    if [ "$RC" != 0 ] && grep -q 'Exceeded USD budget' "$OUT" 2>/dev/null; then
        log "round $ROUND_IN_BOOT hit per-round budget (${ROUND_BUDGET} USD); treat as incomplete round (not an error), idle then retry"
        wait_sec "$IDLE_RETRY_SEC"
        continue
    fi
    if [ "$RC" != 0 ]; then
        EC="$(cat "$LOOP/error_count" 2>/dev/null || echo 0)"; EC=$((EC + 1)); echo "$EC" > "$LOOP/error_count"
        log "round $ROUND_IN_BOOT rc=$RC (consecutive errors $EC / 3); idle"
        if [ "$EC" -ge 3 ]; then
            touch "$LOOP/stop"
            log "3 consecutive round errors; stop marker written"
            break
        fi
        wait_sec "$IDLE_RETRY_SEC"
        continue
    fi
    echo 0 > "$LOOP/error_count"
    if [ -f "$LOOP/VERIFY-PENDING" ]; then
        log "VERIFY-PENDING written in round $ROUND_IN_BOOT (manual verify mode); wait for manual reboot"
        continue
    fi
    AFTER="$(shasum -a 256 "$LOOP/progress.md" 2>/dev/null | awk '{print $1}')"
    if [ "$BEFORE" = "$AFTER" ]; then
        NP="$(cat "$LOOP/no_progress_count" 2>/dev/null || echo 0)"; NP=$((NP + 1)); echo "$NP" > "$LOOP/no_progress_count"
        log "no progress.md change after round $ROUND_IN_BOOT (consecutive no-progress $NP / 2); idle"
        if [ "$NP" -ge 2 ]; then
            touch "$LOOP/stop"
            log "2 consecutive no-progress rounds; stop marker written"
            break
        fi
        wait_sec "$IDLE_RETRY_SEC"
        continue
    fi
    echo 0 > "$LOOP/no_progress_count"
    sleep 5
done
exit 0
