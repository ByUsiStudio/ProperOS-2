# 实现对照表

`design-proposal/ProKmg.md` 每一条的落地位置。**M1–M4 全部完成**，65 个测试全绿。

## §十二 里程碑

| 里程碑 | 状态 | 落点 |
|---|---|---|
| M1 核心：默认锚定 + `resolve_target` + kill/alive/list + `--tree` + 护栏 + `ProcKey` 校验 + 零匹配 3 + `sent` + `--timeout 0` | 完成 | `matcher::compile`、`target::resolve`、`exec::run_kill` |
| M2 可观测：`--json`（与 `--count` 互斥）、`--count`、`--verbose`（stderr）、`--exclude-file`（非法→2）、`--match-field` | 完成 | `output::emit`、`matcher::read_exclude_file`、`main::prepare` |
| M3 等待与信号：`wait`（`--dry-run`/`--count`）、`--signal STOP/CONT` + `--allow-stop`、`--list-signals` | 完成 | `exec::run_wait`、`exec::parse_signal`、`main::do_kill` |
| M4 验收：接入调用方 + `pkill -f` 兜底 + 竞态/故障注入 + 示例回归 | 完成 | `integration/properos-session-prokmg.patch`、`tests/fallback.rs` |

## §五 CLI 接口

| 选项 | 实现 |
|---|---|
| `--match` / `--match-field` / `--unanchored` | `matcher::Matcher::new` + `compile` |
| `--allow-empty` | `main::do_kill/do_list/do_wait` 的零匹配分支 |
| `--tree` | `target::expand_tree` |
| `--exclude-pid` / `--exclude-match` / `--exclude-file` | `target::Guards`、`matcher::read_exclude_file` |
| `--json` / `--count` 互斥 | `main::prepare`（退出 2） |
| `--verbose` 只写 stderr | `output::emit`（`eprintln!`） |
| `--no-protect-parent` | `target::Guards::new(.., protect_parent)` |
| `--timeout` / `--signal` / `--allow-stop` / `--list-signals` / `--dry-run` | `exec::parse_signal`、`main::do_kill` |
| 退出码 0/1/2/3 | `main.rs` 的 `OK/FAIL/BAD_ARGS/NO_MATCH` |

匹配语义三条（§五）都有对应断言：锚定 `default_anchoring_misses_substring`、comm 截断 `comm_truncates_at_15_bytes`、exe 脚本零命中 `script_launcher_needs_cmdline_not_exe`。

## §六 核心流程

- **6.1 `resolve_target`**：`target::resolve` = `hit_indices` → `expand_tree` → `apply_guards`，零匹配不在此决定。
- **6.2 kill**：`exec::run_kill` 依次做「首轮发送 →（`timeout==0` 直接返回）→ 轮询重扫补发 → 超时升级 KILL → 最终重扫」。
- **6.3 alive / 6.4 list**：`main::do_alive` / `do_list`。
- **6.5 wait**：`exec::run_wait`（只读轮询，`--dry-run` 不阻塞，`--count` 输出最后剩余数）。

## §八 14 条护栏

| # | 护栏 | 实现 | 测试 |
|---|---|---|---|
| 1 | PID 1 / 自身 / 父进程保护 | `Guards::blocks` | `guards_block_pid1_self_parent_and_excludes`、`guards_protect_self` |
| 2 | 默认锚定 | `compile` | `default_anchoring_misses_substring` |
| 3 | starttime 二次校验 | `exec::send_if_match` | `send_with_stale_starttime_is_noop` |
| 4 | dry-run 共用入口 | `do_kill` 复用 `resolve` | `dry_run_matches_real_target_set` |
| 5 | 信号白名单 + `--allow-stop` | `parse_signal` | `stop_requires_allow_stop`、`unknown_signal_rejected` |
| 6 | 僵尸剔除 | `proc::scan` + `expand_tree` | `tree_excludes_zombies`、`zombie_is_not_a_target` |
| 7 | 回环防护 | `expand_tree` 的 `visited` | `tree_survives_ppid_cycle` |
| 8 | 零匹配可见 | `NO_MATCH=3` | `zero_match_exits_3`、`zero_match_allow_empty_exits_0` |
| 9 | `--exclude-file` 容错 | `read_exclude_file` | `exclude_file_missing/illegal_regex` |
| 10 | `sent` 集合 | `run_kill` | `sent_set_prevents_duplicate_term` |
| 11 | 输出通道分离 | `output::emit` | `json_and_verbose_channels_are_separate` |
| 12 | `--json`/`--count` 互斥 | `prepare` | `json_and_count_are_mutually_exclusive` |
| 13 | 示例不豁免规范 | `examples/session-cleanup.sh` | `log_distinguishes_rc_1/rc_3` |
| 14 | 字段按进程类型选择 | `README` §字段 + `session-cleanup.sh` | `cleanup_uses_cmdline_for_scripts_and_exe_for_elf` |

## §九 调用方接入

- `integration/properos-session-prokmg.patch`：`system/overlay/usr/bin/properos-session` 的补丁，`cleanup_session()` + `wait_kwin_gone()` 替代 5 行 `pkill -x`，未装 prokmg 时自动退回 `pkill -f`（脚本用路径子串，ELF 用 `-x` 短名）。
- `examples/session-cleanup.sh`：可 source 的同款实现，路径与 prokmg 名可环境变量覆盖，供测试与调试。
- 补丁已应用到本地工作区（未提交），`git checkout -- system/overlay/usr/bin/properos-session` 可还原。

## §十 构建与部署

- `.cargo/config.toml`：musl（主）与 gnu-static（备）两套 linker。
- `build.sh`：检查/可选下载 musl 交叉工具链 → 编译 → 复制到 `dist/prokmg-aarch64` → `file`/`readelf` 自检（断言无 `NEEDED`）。
- `.github/workflows/ci.yml`：`test` job（fmt + clippy -D warnings + 全量测试）+ `arm64` job（musl 交叉编译 + qemu-aarch64 冒烟 + 上传产物）。

## §十一 测试策略逐行对照

| 层级 | 用例 | 测试 |
|---|---|---|
| 单元 | `read_stat` 对 `/proc/self/stat` | `stat_of_self_is_consistent`、`stat_starttime_is_field_22`（第 22 字段，防 off-by-one） |
| 单元 | comm 含空格/括号 | `stat_comm_with_space_and_paren` |
| 单元 | 15/17/19 字符长名可匹配 | `comm_truncates_at_15_bytes`（17/19 截断）、`script_launcher_needs_cmdline_not_exe` |
| 单元 | 默认锚定 vs `--unanchored` | `default_anchors_to_start`、`anchored_misses_mid_string`、`unanchored_hits_script_launcher` |
| 单元 | `--match-field comm` + `--verbose` 截断提示 | `comm_field_hits_short_name`、`comm_truncates_at_15_bytes` |
| 单元 | `exe` 含 `(deleted)` | `exe_keeps_deleted_suffix` |
| 单元 | `exe` 不可读计入 unreadable | `exe_unreadable_is_none_not_empty`、`exe_unreadable_counts_once` |
| 单元 | 零匹配 ± `--allow-empty` | `zero_match_exits_3`、`zero_match_allow_empty_exits_0` |
| 单元 | `--json` + `--count` | `json_and_count_are_mutually_exclusive` |
| 单元 | STOP 无/有 `--allow-stop` | `stop_requires_allow_stop` |
| 单元 | `--list-signals` 标注 | `list_signals_lists_stop_and_cont` |
| 单元 | `--exclude-file` 不存在/非法/空行/`#` | `exclude_file_*`（4 条） |
| 单元 | 树遍历 PPID 环 | `tree_survives_ppid_cycle` |
| 单元 | 僵尸不入目标集 | `tree_excludes_zombies` |
| 集成 | ELF 回归：`exe` 全路径锚定命中 | `elf_exe_anchored_match_hits` |
| 集成 | 脚本启动器回归：`exe` 零命中 / `cmdline` 命中 | `script_launcher_needs_cmdline_not_exe` |
| 集成 | 脚本启动器 comm 截断为 15 字符 | `comm_truncates_at_15_bytes` |
| 集成 | 兜底 `pkill -f` 仍能清理 | `fallback_pkill_reaps_script_launcher_without_prokmg` |
| 集成 | 示例日志区分 rc=1 / rc=3 | `log_distinguishes_rc_1`、`log_distinguishes_rc_3` |
| 集成 | `--timeout 0` 不进入轮询 | `timeout_zero_does_not_escalate` |
| 集成 | `sent` 防重复 | `sent_set_prevents_duplicate_term` |
| 集成 | PID 复用不误杀 | `send_with_stale_starttime_is_noop` |
| 集成 | fork 逃逸重扫捕获 | `fork_escape_is_caught_by_rescan` |
| 集成 | dry-run 与真实一致 | `dry_run_matches_real_target_set` |
| 集成 | `wait` 退出 / 超时 | `wait_returns_0_when_process_exits`、`wait_returns_1_on_timeout` |
| 集成 | `wait --dry-run` 非阻塞 | `wait_dry_run_is_non_blocking` |
| 集成 | `wait --count` 语义 | `wait_count_reports_remaining` |
| 集成 | `remaining` 仅 wait | `json_and_verbose_channels_are_separate`、`wait_dry_run_is_non_blocking` |
| 集成 | `--verbose` 只写 stderr | `json_and_verbose_channels_are_separate` |
| 故障注入 | ProKmg 缺失 → 兜底 | `fallback_pkill_reaps_script_launcher_without_prokmg` |
| 端到端 | 会话退出后无残留 | `session_cleanup_leaves_no_residual` |

## §十四 开放问题：决策

| 问题 | 决策 | 理由 |
|---|---|---|
| `--json` 是否加版本号 | **加** `schema: 1` | 加字段对 `jq` 使用者向后兼容，省掉将来的破坏性改名 |
| `exe` 的 `(deleted)` 是否单独过滤 | **不做**，按原样匹配 | 过滤会引入"看不见的目标"，与"失败可见"冲突；需要时用正则排除 |
| `exe` 是否加"脚本回退"语义 | **不做** | 保持 `exe` 与内核语义一致；回退会让 `exe` 名不副实，且掩盖调用方用错字段 |
| `wait --count` 零匹配输出 | 输出 `0` | 与 `--json.remaining` 一致，脚本不必特判 |
| musl 还是 gnu-static | **musl 为主**，gnu-static 保留为备用 target | 与文档 §二 目标一致；CI 已验证 musl 链路可复现，§十四 的"未定"风险已消除 |
| `prokmg top` | 不做 | 文档明确"本版不做" |

## 与文档的 4 处有意差异

1. `list` 零匹配返回 **3**（文档 §五 表格写作 0）：为了守住"零匹配可见"与 §十一 的 `list --count --allow-empty` 断言。
2. `kill --json` 的 `matched` 是**首轮目标集**，残留写 stderr；`remaining` 恒 `null`（保留给 wait）。
3. 文本模式下 cmdline 为空的内核线程显示 `[comm]`。
4. §6.2 第 8 步的 KILL 升级限定在 `--timeout > 0`；`--timeout 0` 按 §九"发信号即返回"实现。
