# 自动闭环与任务面板

目标：**登录（自动登录）→ 自动分析日志 → 同 boot 内连续续跑无头 Claude 开发（不重启）→ 修复/构建 → 仅在“新 kext 真机验证点”部署并重启一次**。
用户只需看面板，不必输入命令；**重启只用于加载新 kext 做真机验证，绝不用于“开启下一轮”**。

## 组件总览

| 组件 | 位置 | 作用 |
|---|---|---|
| 任务面板 | `dashboard.html`（项目根，浏览器打开） | 10 秒自动刷新；顶部显著位置显示**后台 Claude 实时状态**（运行中/同 boot 第 N 轮/已运行时长/最近改动文件，或空闲/暂停/待重启验证）；突出当前阶段与最新结论，目标/路线图可折叠展开 |
| 面板生成器 | `tools/gen_dashboard.py` | 读 `docs/ROADMAP.md`、`.tmp/p1-auto/latest.txt`、`.tmp/auto-loop/*` 生成自包含 HTML |
| 自动检查 | `tools/p1_autocheck.sh` + `tools/p1_analyze.py` | 每个 boot 首次运行时采集 kext/ioreg/硬件端口/内核日志/panic → 输出 `SUMMARY: PASS|FAIL(...)` → 刷新面板 → 系统通知 |
| 闭环入口 | `tools/auto_loop.sh` | 登录后**常驻长跑**（单实例锁）：每 boot 首次检查一次，然后同 boot 内连续续跑无头 Claude；无进展/异常进入空闲并周期重试 |
| 续跑提示词 | `tools/auto_prompt.md` | 告知无头 Claude：普通轮次只开发不重启；合并验证点，只在验证点 deploy + auto_reboot |
| 部署脚本 | `tools/deploy_usb.sh` + `tools/oc_add_kext.py` | 把 `kext/build/sonoma-Release/AirportMtk7922.kext` 写入 TomU100 优盘 EFI（拒绝内置盘），幂等更新 `Kernel → Add` |
| 重启脚本 | `tools/auto_reboot.sh` | 真机验证点用：受配额限制；支持 `verify-mode`：`auto` 直接重启 / `manual` 只写 `VERIFY-PENDING` 等手动重启 |
| root helper | `tools/helper/mtk7922-helper` → `/usr/local/sbin/mtk7922-helper` | 唯一 root 入口：`mount-efi` / `unmount-efi` / `reboot` / `status`（操作 `disk3s1`） |
| 一次性安装 | `tools/install-autoloop-privileges.sh` | 以 root 安装 helper 并写 `/etc/sudoers.d/mtk7922-autoloop`（仅免密放行该 helper） |
| 登录任务 | `~/Library/LaunchAgents/com.tomheaven.mtk7922.autoloop.plist`（副本在 `tools/`） | 登录（自动登录）后 `RunAtLoad` 启动 `tools/auto_loop.sh`（常驻，直到 stop/退出条件） |
| 面板刷新任务 | `~/Library/LaunchAgents/com.tomheaven.mtk7922.dashboard.plist` + `tools/dashboard_tick.sh` | `StartInterval=10s` 重新生成 `dashboard.html`，使「后台 Claude 工作状态」等实时刷新（页面自身 10s 自动刷新） |

## 一次性准备（只需做一次）

1. 安装受限 root helper（需要管理员密码一次；在 Claude Code 输入框中）：

   ```
   ! sudo sh /Volumes/Data/driver-dev/wifi/tools/install-autoloop-privileges.sh
   ```

2. 项目级权限白名单 `.claude/settings.json`：允许无头续跑直接执行 `sh tools/*` 等脚本，减少自动模式拦截。

## 状态文件（都在 `.tmp/`，不入库）

| 路径 | 说明 |
|---|---|
| `.tmp/p1-auto/latest.txt` | 最近一次检查报告（`SUMMARY:` 行是结论；boot 内不变） |
| `.tmp/p1-auto/report-*.txt` / `raw-*.txt` | 历史报告 / 原始采集 |
| `.tmp/auto-loop/enabled` | 存在 => 登录后自动续跑 Claude |
| `.tmp/auto-loop/stop` | 暂停标记（存在时 `auto_loop.sh` 退出循环、不再续跑/部署/重启） |
| `.tmp/auto-loop/no-reboot` | 禁止自动重启（`auto_reboot.sh` 直接返回 1） |
| `.tmp/auto-loop/verify-mode` | `auto`（默认：验证点自动重启）\| `manual`（`auto_reboot.sh` 只写 `VERIFY-PENDING` 并返回 4，等手动重启；`auto_reboot.sh --force` 可强制） |
| `.tmp/auto-loop/VERIFY-PENDING` | 手动档：新 kext 已部署待重启验证（`auto_loop.sh` 期间不开始新轮次；下次 boot 自动清除） |
| `.tmp/auto-loop/REBOOTING` | `auto_reboot.sh` 发出重启前写入（防止重启前又开下一轮；下次 boot 自动清除） |
| `.tmp/auto-loop/reboot_budget` | **重启配额**（初始 1000；每次成功重启 -1；为 0 后拒绝重启、写 `stop`） |
| `.tmp/auto-loop/no_progress_count` / `error_count` | 连续无进展/异常轮次计数（成功/有进展即清零；达到 2 / 3 次写 `stop`） |
| `.tmp/auto-loop/session_id` | 要 `--resume` 的会话 UUID（当前为 `f9a4cf28-…`） |
| `.tmp/auto-loop/state.log` | 闭环事件日志（boot、check verdict、claude 起止、deploy、reboot） |
| `.tmp/auto-loop/progress.md` | 每轮续跑由 Claude 更新的进度与下一步（**调度器据此判断是否有进展**） |
| `.tmp/auto-loop/run-*.out/.err` | 每轮无头 Claude 输出 |
| `.tmp/auto-loop/auto_loop.pid` | 长跑进程的单实例锁 |
| `.tmp/auto-loop/DEPLOY-BLOCKED` / `REBOOT-NEEDED` | 部署或重启失败的现场标记 |
| `.tmp/auto-loop/last_boot_uuid` | 记录本 boot 是否已做过首次检查 |

## 运行时序

1. 自动登录 → launchd 加载 `com.tomheaven.mtk7922.autoloop` → `auto_loop.sh`（单实例常驻）
2. **每个 boot 首次**：等待默认路由（≤120 s）→ `p1_autocheck.sh` 采集 → `p1_analyze.py` 判定 → `latest.txt` → 面板 → 通知；清除上轮的 `REBOOTING`/`VERIFY-PENDING`/计数
3. **同 boot 连续续跑（不重启）**：循环执行
   `claude -p "$(cat tools/auto_prompt.md)" --resume <session_id> --permission-mode auto --max-budget-usd 30`（`AUTOLOOP_ROUND_BUDGET_USD`，默认 30；预算用尽视为未完成轮次、不计入 error_count）
   - 每轮结束后：若 `progress.md` 哈希有变化、`rc=0`、无 `REBOOTING`/`stop`/阻塞标记 → `sleep 5` 后直接开始下一轮
   - `REBOOTING` 出现（轮内 `auto_reboot.sh` 已发出真机验证重启）→ 退出（机器重启，下个 boot 自动继续）
   - `progress.md` 无变化：连续 2 次 → 写 `stop`；否则空闲 60 s 后重试
   - `rc != 0`：若输出含 `Exceeded USD budget` → 视为预算受限的未完成轮次（不计 error），空闲 60 s 后重试；其他错误连续 3 次 → 写 `stop`，否则空闲 60 s 后重试
   - `stop` / `REBOOT-NEEDED` / `DEPLOY-BLOCKED` / 无 `enabled` → 退出循环
   - 同 boot 连续 30 轮（`SOFT_MAX_ROUNDS`）→ 冷却 300 s（不重启）后计数归零继续
   - 累计 `claude: finished` ≥ 300（`GLOBAL_MAX_RUNS`）→ 写 `stop`
   - `VERIFY-PENDING` 存在（手动验证档）→ 空闲等待用户重启，不开始新轮次
4. **重启只发生在真机验证点**：prompt 要求普通轮次只开发（可本地 `build.sh`），把多个可在编译/静态验证的小步合并，到达需要硬件反馈的检查点才 `deploy_usb.sh` → `auto_reboot.sh`（1 次重启 / 验证点，消耗 1 次配额）

## 重启配额与验证档

- 初始 1000 次（`.tmp/auto-loop/reboot_budget`，`BUDGET_INIT=1000`）；每次 `auto_reboot.sh` 成功发起重启 -1，失败回滚；为 0 拒绝重启并写 `REBOOT-BUDGET-EXHAUSTED` + `stop`。
- `verify-mode`：默认 `auto`；写成 `manual` 后 `auto_reboot.sh` 只写 `VERIFY-PENDING`（返回 4），面板顶部显示“待重启验证（手动档）”，由用户执行 `sh tools/auto_reboot.sh --force` 或手动重启。
- `no_progress_count` / `error_count` 只影响是否写 `stop`，与配额无关。

## 手动控制

```sh
touch .tmp/auto-loop/stop        # 立即暂停（停止续跑/不再开始新轮次）
rm .tmp/auto-loop/stop           # 恢复
echo manual > .tmp/auto-loop/verify-mode   # 验证档改为手动（重启需确认）
echo auto   > .tmp/auto-loop/verify-mode   # 验证档改回自动
touch .tmp/auto-loop/no-reboot   # 禁止自动重启
sh tools/p1_autocheck.sh         # 手动触发一次检查 + 面板刷新
sh tools/deploy_usb.sh           # 手动部署当前构建到 U 盘 EFI
sh tools/auto_reboot.sh          # 真机验证重启（auto_reboot.sh --force 忽略 manual/no-reboot）
launchctl kickstart -k gui/$(id -u)/com.tomheaven.mtk7922.autoloop   # 手动拉起闭环进程
```

## 安全边界

- 无头 Claude 的提示词只允许修改项目目录；唯一外部写入是 `tools/deploy_usb.sh` 对 U 盘 EFI 的操作，脚本校验目标是**外置盘**且只匹配含 `TomU100` 卷的物理盘。
- 永不因“续轮次”重启；重启只来自验证点的 `auto_reboot.sh`，受配额、`auto_loop.sh` 冷却与 `stop` 约束。
- `auto_loop.sh` 连续无进展/异常与累计 300 轮都会写 `stop`；`auto_prompt.md` 要求阻塞时写 `stop`。
- root 权限仅限 helper 的 4 个固定动作。
