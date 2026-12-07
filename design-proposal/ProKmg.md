# ProKmg 设计方案（Rust 实现）

> **ProKmg —— ProperOS Kill Manager，按完整命令行匹配的进程清理与查询工具。**

## 一、设计目标与边界

**目标**：提供一个按完整命令行匹配的进程清理与查询工具 ProKmg（ProperOS Kill Manager），用于替代 `pkill -x` / `pgrep -x`，并支持"等待进程真正退出"的能力。

**明确不做**：不做通用 init/服务管理器，不做显示判据检测，不涉及会话启动策略——只聚焦进程匹配、终止与存活查询。

**设计原则**：
1. **匹配语义单一**：`kill` 与 `alive` 共享同一套匹配规则，杜绝"杀的和查的不一致"。
2. **失败可见**：有意义的退出码，禁止内部吞错。
3. **最小依赖**：静态链接，可在无 systemd 的极简环境运行。
4. **防误杀优先于便利**：默认保护 PID 1 与自身、提供 dry-run。

**命名说明**：`ProKmg` 是 **Pro**perOS **K**ill **M**anager 的缩写——`Pro` 沿用 ProperOS 生态前缀（与 `ProLoader`、`properos-shell`、`properos-session` 一致），`K` 对应核心动作 kill（对标 `pkill`），`mg` 表明它是可复用的管理器而非单条命令。文档与帮助中首次出现时统一展开为 "ProKmg（ProperOS Kill Manager）"。

## 二、技术选型

| 项 | 选择 | 理由 |
|---|---|---|
| 语言 | Rust（edition 2021） | 内存安全、静态链接友好 |
| 目标平台 | `aarch64-unknown-linux-musl`（兼顾 `x86_64`） | 单文件二进制，无 glibc 依赖 |
| CLI 解析 | `clap` v4（derive） | 子命令 + 参数声明式定义 |
| 信号 | `nix` v0.29（`signal`、`process`） | 安全的 `kill`/`Signal` 封装 |
| 正则 | `regex` v1 | POSIX 风格 ERE 匹配 cmdline |
| 错误处理 | `anyhow` v1 | 简洁的错误上下文 |
| /proc 解析 | 标准库 `std::fs` 手写 | 无需 `sysinfo` 等重型 crate |

**不引入 `sysinfo`**：ProKmg 只需读 `/proc/<pid>/cmdline` 与 `/proc/<pid>/stat`（取 PPID），直接读文件更轻量、可控。**进程树遍历**自行实现，约几十行。

## 三、总体架构

```
┌─────────────────────────────────────────────┐
│  CLI 层 (clap)                              │
│  kill / alive / list 子命令 + 参数解析        │
├─────────────────────────────────────────────┤
│  匹配引擎 (matcher)                          │
│  读 /proc/<pid>/cmdline → NUL→空格 → 正则匹配 │
├─────────────────────────────────────────────┤
│  进程树遍历 (tree)                           │
│  按 PPID 递归构建目标集，去重                 │
├─────────────────────────────────────────────┤
│  终止执行器 (terminator)                     │
│  TERM → 轮询 → 超时 KILL，统计结果            │
├─────────────────────────────────────────────┤
│  安全护栏 (guard)                            │
│  排除 PID 1 / 自身 / --exclude-*，dry-run     │
└─────────────────────────────────────────────┘
```

单进程、无守护、无状态文件——每次调用独立读取 `/proc`，天然幂等。

## 四、CLI 接口设计

```text
prokmg <subcommand> [options]

子命令：
  kill   终止匹配进程
  alive  查询匹配进程是否存活（退出码 0=存在 / 1=不存在）
  list   列出匹配进程（pid + cmdline），只读

通用选项：
  --match <regex>        匹配 /proc/<pid>/cmdline（NUL→空格 后的整串）
  --tree                 命中进程的全部后代一并纳入目标集
  --exclude-pid <pid>    排除指定 PID（可多次）
  --exclude-match <re>   排除命令行匹配该正则的进程（可多次）
  --json                 结构化输出

kill 专用：
  --timeout <sec>        优雅终止等待秒数，默认 5
  --signal <TERM|KILL>   首选信号，默认 TERM（超时后总是 KILL）
  --dry-run              只打印将终止的进程，不实际发信号

退出码（kill / alive / list 统一约定）：
  0  成功（kill：目标集已全部退出；alive：存在；list：列出成功）
  1  失败/残留（kill：超时后仍有存活；alive：不存在）
  2  参数或运行时错误（正则非法、/proc 不可读等）
```

**匹配语义细则**：
- `--match` 作用于 `/proc/<pid>/cmdline`，NUL 字节替换为空格后取整串。
- 默认不锚定，但文档与示例一律建议写 `^`；提供 `--anchor-start` 快捷等价 `^<regex>`。
- 正则语法明确为 POSIX ERE，避免实现歧义。
- `alive` 与 `kill` 的匹配集必须由同一函数计算，代码层面共享。

## 五、核心流程

### 5.1 `kill` 流程

```
1. 解析参数，编译正则（非法 → 退出码 2）
2. 扫描 /proc/*/cmdline，得到初始命中集 H
3. 若 --tree：对每个 h ∈ H 递归收集后代，合并去重 → 目标集 T
4. 应用护栏：
   - 移除 PID 1
   - 移除 --exclude-pid 列表
   - 移除命中 --exclude-match 的进程
   - 移除 ProKmg 自身 PID
5. 若 --dry-run：打印 T，退出 0
6. 若 T 为空：退出 0（幂等，视为成功）
7. 向 T 发 TERM（或 --signal 指定）
8. 轮询：每 200ms 重新扫描 T 中各 PID 是否存活，直到全部退出或达 --timeout
9. 超时仍有存活 → 对存活者发 KILL → 再轮询至 --timeout
10. 全部退出 → 0；仍有残留 → 打印残留并退出 1
```

### 5.2 `alive` 流程

```
1. 解析参数，编译正则（非法 → 2）
2. 扫描 /proc/*/cmdline，得命中集 H
3. 应用护栏（排除 PID 1 / 自身 / --exclude-*）
4. H 非空 → 0；空 → 1
```

关键：`alive` 与 `kill` 第 2 步调用**同一个 `match_cmdline()` 函数**，从源头保证一致。

### 5.3 `list` 流程

同 `alive` 的匹配与护栏，输出 `pid\tcmdline`（或 `--json`），始终退出 0（除非参数错误）。供诊断与 CI 断言。

## 六、核心实现要点

### 6.1 cmdline 匹配

```rust
fn read_cmdline(pid: u32) -> Option<String> {
    let data = std::fs::read(format!("/proc/{}/cmdline", pid)).ok()?;
    if data.is_empty() { return None; } // 内核线程
    let s = data.split(|&b| b == 0)
        .filter(|s| !s.is_empty())
        .map(|s| String::from_utf8_lossy(s).into_owned())
        .collect::<Vec<_>>()
        .join(" ");
    Some(s)
}

fn scan_all(re: &regex::Regex, guards: &Guards) -> Vec<u32> {
    std::fs::read_dir("/proc").ok().into_iter().flatten()
        .flatten()
        .filter_map(|e| e.file_name().to_str()?.parse::<u32>().ok())
        .filter(|&pid| read_cmdline(pid).map_or(false, |c| re.is_match(&c)))
        .filter(|&pid| !guards.is_excluded(pid))
        .collect()
}
```

`filter(|s| !s.is_empty())` 去掉尾部 NUL 产生的空串；`join(" ")` 还原完整命令行。`kill`/`alive`/`list` 共用此函数。

### 6.2 信号发送（nix）

```rust
use nix::sys::signal::{kill, Signal};
use nix::unistd::Pid;

fn send_signal(pid: u32, sig: Signal) -> bool {
    kill(Pid::from_raw(pid as i32), sig).is_ok()
}
```

`nix` 返回 `Result`，失败（进程已死、权限不足）可区分。不用 `std::process::Child::kill`——它只支持 SIGKILL。

### 6.3 超时轮询与升级

```rust
fn wait_gone(pids: &[u32], timeout: Duration) -> Vec<u32> {
    let deadline = Instant::now() + timeout;
    let mut alive = pids.to_vec();
    while !alive.is_empty() && Instant::now() < deadline {
        std::thread::sleep(Duration::from_millis(200));
        alive.retain(|&pid| std::path::Path::new(&format!("/proc/{}", pid)).exists());
    }
    alive
}
```

以 `/proc/<pid>` 目录存在判断存活，简单且不涉及 `EPERM` 歧义。

### 6.4 进程树收集

```rust
fn descendants(root: u32) -> Vec<u32> {
    let mut children: HashMap<u32, Vec<u32>> = HashMap::new();
    for entry in std::fs::read_dir("/proc").ok().into_iter().flatten().flatten() {
        let Ok(pid) = entry.file_name().to_str().unwrap_or("").parse::<u32>() else { continue };
        let Ok(stat) = std::fs::read_to_string(format!("/proc/{}/stat", pid)) else { continue };
        if let Some(ppid) = parse_ppid(&stat) {
            children.entry(ppid).or_default().push(pid);
        }
    }
    let mut result = vec![root];
    let mut stack = vec![root];
    while let Some(p) = stack.pop() {
        if let Some(cs) = children.get(&p) {
            result.extend(cs);
            stack.extend(cs);
        }
    }
    result
}
```

`/proc/<pid>/stat` 的 PPID 是第 4 字段，但 comm 可能含空格，需从 `)` 之后分割再取第 2 个数值。

## 七、模块划分

| 模块 | 职责 | 关键函数 |
|---|---|---|
| `cli` | 参数解析、子命令分派、退出码映射 | `parse_args()`, `dispatch()` |
| `matcher` | 读 cmdline、NUL→空格、正则匹配 | `read_cmdline()`, `scan_all()` |
| `tree` | 按 PPID 递归求后代 | `parse_ppid()`, `descendants()` |
| `terminator` | 发信号、轮询、超时升级 | `send_signal()`, `wait_gone()` |
| `guard` | 护栏过滤 | `Guards::is_excluded()` |
| `output` | 人类可读 / JSON | `print_result()` |

数据结构：`HashSet<u32>` 或 `Vec<u32>` 贯穿，去重避免重复信号；`scan_all` 是唯一匹配入口。

## 八、安全护栏

1. **硬编码保护**：PID 1 永不可杀；ProKmg 自身 `std::process::id()` 排除。
2. **锚定建议**：帮助与示例一律带 `^`；提供 `--anchor-start`。
3. **dry-run 一等公民**：`--dry-run` 与真实执行走同一目标集计算，确保预览即所得。
4. **排除机制**：`--exclude-pid` / `--exclude-match` 覆盖自保护场景：
   ```sh
   prokmg kill --match '^kwin_wayland' --exclude-match '^/usr/bin/properos-shell'
   ```
5. **信号白名单**：只允许 TERM/KILL/INT/HUP，拒绝 SIGSTOP 等易致挂起不可恢复的信号。

## 九、调用方集成示例

```sh
cleanup_session() {
    if command -v prokmg >/dev/null 2>&1; then
        prokmg kill --match '^/usr/bin/startplasmamobile' --tree --timeout 5 || log "warn: 残留"
        prokmg kill --match '^startplasma-wayland'        --tree --timeout 5 || log "warn: 残留"
        prokmg kill --match '^kwin_wayland'               --tree --timeout 5 --signal KILL || log "warn: 残留"
    else
        pkill -f '^/usr/bin/startplasmamobile' 2>/dev/null || true
        pkill -f '^startplasma-wayland'        2>/dev/null || true
        pkill -f '^kwin_wayland'               2>/dev/null || true
    fi
}

start_shell() {
    cleanup_session
    n=0
    while command -v prokmg >/dev/null 2>&1 \
          && prokmg alive --match '^kwin_wayland' >/dev/null 2>&1 \
          && [ $n -lt 10 ]; do
        sleep 1; n=$((n+1))
    done
    exec /usr/bin/properos-shell
}
```

要点：
- `command -v prokmg` 探测可用性，保留 `pkill -f` 兜底，避免 ProKmg 成为单点故障。
- 不用 `|| true` 吞掉一切，失败时 `log` 告警。
- `alive` 轮询与 `kill` 共用 `--match`，保证"等退出"判断的就是"刚杀的那批"。

## 十、构建与部署

```toml
# .cargo/config.toml
[target.aarch64-unknown-linux-musl]
linker = "aarch64-linux-musl-gcc"
```

```bash
cargo build --release --target aarch64-unknown-linux-musl
# 产出 target/aarch64-unknown-linux-musl/release/prokmg（单文件静态二进制）
```

无 glibc 依赖，可直接放入 initramfs 或会话脚本所在目录。

## 十一、测试策略

| 层级 | 用例 | 断言 |
|---|---|---|
| 单元 | `read_cmdline` 对 15/17/19 字符进程名 | 长名可匹配（核心） |
| 单元 | 正则非法 | 退出码 2 |
| 单元 | `descendants` 递归（父→子→孙） | 后代全部入集 |
| 单元 | `parse_ppid` 处理 comm 含空格的 stat | PPID 正确 |
| 集成 | dry-run 不产生副作用 | 进程仍在 |
| 集成 | TERM 忽略进程 → 超时升级 KILL | 最终退出 0 |
| 集成 | `--exclude-match` 自保护 | 自身不被杀 |
| 集成 | PID 1 保护 | init 存活 |
| 故障注入 | ProKmg 不存在 → 走 pkill 兜底 | 清理仍执行 |
| 端到端 | 会话退出后目标进程全部消失 | 无残留 |

## 十二、交付里程碑

1. **M1（必需能力）**：`list` / `alive` / `kill` + `--match` + `--tree` + 退出码 + 护栏。
2. **M2（健壮性）**：`--dry-run`、`--timeout`、信号升级、`--exclude-*`、`--json`。
3. **M3（集成与验收）**：接入调用方、保留 `pkill -f` 兜底、跑完第十一节端到端。

## 十三、风险与对策

| 风险 | 对策 |
|---|---|
| 正则误杀 | 示例锚定 `^`；`--dry-run` 强制预览；`--exclude-match` 自保护 |
| ProKmg 成单点故障 | `command -v` 探测 + `pkill -f` 兜底 + 故障注入测试 |
| `/proc` 不可读 | 退出码 2 并告警，调用方走兜底 |
| 匹配集在 kill 与 alive 间漂移 | 代码层共享 `scan_all`，不靠文档约定 |
| comm 含空格的 stat 解析错误 | 专用 `parse_ppid` 从 `)` 后取字段 + 单元测试覆盖 |

## 十四、一句话总结

ProKmg（ProperOS Kill Manager）的定位是**带进程树、可轮询、防误杀、失败可见的按命令行清理器**：用 `--match` 绕开 `comm` 15 字节限制，用 `--tree` 解决父死子活，用 `alive` + 共享 `scan_all` 解决"等真正退出"，用 `--dry-run`/护栏/`pkill -f` 兜底解决误杀与单点风险。Rust 技术栈为 `clap` + `nix` + `regex` + 手写 `/proc` 解析，静态链接产出单文件二进制。