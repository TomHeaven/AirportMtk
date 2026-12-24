#!/bin/sh
# dashboard_tick.sh — 由 LaunchAgent com.tomheaven.mtk7922.dashboard 每 10 秒调用一次，
# 重新生成 dashboard.html，使「后台 Claude 工作状态」等实时信息保持最新。
export PATH="/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
python3 -I /Volumes/Data/driver-dev/wifi/tools/gen_dashboard.py >/dev/null 2>&1
