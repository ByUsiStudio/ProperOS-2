# ProKmg 设计方案

> **ProKmg —— ProperOS Kill Manager，按完整命令行匹配的进程清理与查询工具。**

## 一、设计目标与边界

**目标**：按完整命令行匹配的进程清理与查询工具 ProKmg（ProperOS Kill Manager），替代 `pkill -x` / `pgrep -x`，支持等待进程真正退出。

**明确不做**：不做通用 init/服务管理器，不做显示判据检测，不涉及会话启动策略；不引入常驻守护、不做阈值自动杀、不做远程清理、不做自动重启。

**设计原则**：
1. **匹配语义单一**：所有子命令共用 `resolve_target()`。
2. **失败可见**：有意义的退出码，零匹配不冒充成功。
3. **最小依赖**：静态链接，可在无 systemd 的极简环境运行。
4. **防误杀优先于便利**：默认锚定、PID 1/自身/父进程保护、starttime 校验、dry-run 共用路径。
5. **幂等**：目标已不存在视为成功，重复调用无副作用。
6. **单一入口不变量**：新增子命令与选项必须走 `resolve_target()`。
7. **输出通道分离**：数据走 stdout，诊断/统计走 stderr。

**命名说明**：`ProKmg` = **Pro**perOS **K**ill **M**anager。文档与帮助首次出现展开为 "ProKmg（ProperOS Kill Manager）"。

## 二、技术选型

| 项 | 选择 | 理由 |
|---|---|---|
| 语言 | Rust 2021 | 内存安全、静态链接友好 |
| 目标 | `aarch64-unknown-linux-musl`（兼顾 `x86_64`） | 单文件二进制，无 glibc 依赖 |
| CLI | `clap` v4（derive） | 子命令 + 参数声明式 |
| 信号 | `nix` v0.29（`signal`、`process`） | 安全 `kill`/`Signal` 封装 |
| 正则 | `regex` v1 | ERE 匹配 cmdline/comm/exe |
| JSON | `serde` + `serde_json` | 结构化输出 |
| 错误 | `anyhow` v1 | 错误上下文 |
| /proc | 标准库 `std::fs` 手写 | 不引入 `sysinfo` |

## 三、总体架构

```
┌──────────────────────────────────────────────┐
│ CLI 层 (clap)                                │
│ kill / alive / list / wait + 参数解析         │
│ 统一编译 --match / --exclude-* 为 Regex 对象  │
├──────────────────────────────────────────────┤
│ 目标集解析 (target)  ← 唯一入口               │
│ 扫描→匹配→树展开→护栏→starttime 快照          │
│ 返回 TargetSet + ScanStats                    │
├──────────────────────────────────────────────┤
│ 匹配引擎 (matcher)                           │
│ 按 field 读 cmdline/comm/exe → 匹配           │
├──────────────────────────────────────────────┤
│ 进程树 (tree)  按 PPID 递归，带回环防护        │
├──────────────────────────────────────────────┤
│ 执行器 (executor)                            │
│ kill：校验→信号→重扫→升级；wait：只读轮询     │
├──────────────────────────────────────────────┤
│ 输出层 (output)  stdout=数据 / stderr=诊断    │
├──────────────────────────────────────────────┤
│ 护栏 (guard)  PID1/自身/父进程/--exclude-*    │
└──────────────────────────────────────────────┘
```

## 四、核心数据结构

```rust
#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
struct ProcKey { pid: u32, starttime: u64 }

struct ProcInfo {
    key: ProcKey,
    cmdline: String,
    comm: String,
    exe: Option<String>,   // 解析后真实路径；"(deleted)" 后缀保留
    state: char,
    ppid: u32,
}

type TargetSet = HashSet<ProcKey>;
struct ScanStats { scanned: usize, unreadable: usize, matched: usize }
```

## 五、CLI 接口

```text
prokmg <subcommand> [options]

子命令：
  kill   终止匹配进程
  alive  查询匹配进程是否存活
  list   列出匹配进程，只读
  wait   等待匹配进程退出（不杀）

通用选项：
  --match <regex>        匹配目标字段（默认 cmdline）
  --match-field <f>      cmdline（默认）| comm | exe
  --unanchored           关闭默认锚定（默认编译为 ^(?:<re>)）
  --allow-empty          零匹配时视为成功（退出 0），默认零匹配退出 3
  --tree                 命中进程的全部后代一并纳入
  --exclude-pid <pid>    排除 PID（可多次）
  --exclude-match <re>   排除目标字段匹配者（可多次）
  --exclude-file <path>  从文件读排除正则（一行一条，跳过空行/#注释）
  --json                 结构化输出到 stdout
  --count                只输出匹配数量到 stdout（list/alive/wait 适用）
  --verbose              扫描统计输出到 stderr
  --no-protect-parent    不保护父进程（默认保护）

kill 专用：
  --timeout <sec>        优雅终止等待秒数，默认 5（0 = 只发信号不等待）
  --signal <SIG>         TERM（默认）|KILL|INT|HUP；STOP|CONT 需 --allow-stop
  --allow-stop           放行 STOP/CONT
  --list-signals         列出支持的信号与是否需 --allow-stop
  --dry-run              只打印目标集，不发信号

wait 专用：
  --timeout <sec>        最长等待秒数，默认 10；0 = 只做一次检查
  --dry-run              打印当前匹配集与是否已退出，不阻塞

退出码（统一）：
  0  成功（kill：目标非空且全部退出，或 --allow-empty 下零匹配；
          alive：存在；list：成功；wait：已全部退出）
  1  失败/残留/超时（kill：超时仍存活；alive：不存在；wait：超时仍存活）
  2  参数/运行时错误（正则非法、/proc 不可读、--signal STOP 未配 --allow-stop、
          --exclude-file 不存在/不可读/含非法正则）
  3  零匹配（kill/wait：未匹配到任何进程；需 --allow-empty 才视为成功）
```

**匹配语义细则**：
- `--match-field` 决定匹配对象：`cmdline`（NUL→空格 整串）、`comm`（短名，**内核截断至 15 字符**，`--verbose` 时对该模式打印提示）、`exe`（`/proc/<pid>/exe` 解析路径，保留 `" (deleted)"` 后缀，匹配时按原样）。
- **默认锚定**：编译为 `^(?:<re>)`；`--unanchored` 关闭。示例中的 `^` 与默认锚定叠加幂等。
- POSIX ERE；`--match` 与所有 `--exclude-match` / `--exclude-file` 规则**在 CLI 层一次性编译**，任一非法 → 退出 2。
- 正则对象贯穿 `kill`/`wait` 全流程，重扫复用同一对象。
- **`--json` 与 `--count` 互斥**（同时给 → 退出 2）；`--verbose` 可与两者共存，但只写 stderr。

## 六、核心流程

### 6.1 `resolve_target()` —— 唯一目标集入口

```
输入：已编译 Regex（match + excludes）、match_field、tree?、guards
1. 扫描 /proc：
   - 读 stat/comm/field 失败 → unreadable++，跳过
   - state == 'Z' → 跳过
   - 按 field 取值，match Regex 匹配 → 命中集 H
2. tree：以 H 为根 BFS 后代，visited 防环，'Z' 剔除
3. 护栏：PID 1 / 自身 / 父进程（除非 --no-protect-parent）
   / --exclude-pid / exclude Regex 列表
4. 返回 TargetSet + ScanStats{scanned, unreadable, matched}
```

零匹配语义**不在本函数内决定**，由各子命令按 §6.2–§6.5 统一映射，避免入口函数耦合退出码。

### 6.2 `kill` 流程

```
1. 编译 Regex 与信号校验（STOP/CONT 无 --allow-stop → 2）
2. resolve_target() → T, stats
3. --dry-run：输出 T 与 stats，按零匹配规则定退出码，结束
4. T 空：--allow-empty → 0；否则 → 3
5. 第一轮：对每个 key 校验 starttime → 发首选信号，记入 sent 集合
6. 若 --timeout == 0：不轮询，直接进入第 8 步（发信号即返回）
7. 轮询（每 200ms 至 --timeout）：
   a. 用同一 Regex 重新 resolve_target() → T'
   b. 对 T' 中 key ∉ sent 的项：校验 starttime → 发首选信号，加入 sent
      —— 只对新出现者发送，不重复打扰已发者
   c. T' 空 → 提前成功
8. 超时后：对 T'（或第 6 步的 T）中仍存活且尚未发过 KILL 的 key，
   校验 starttime → 发 KILL，加入 sent
9. 最终 resolve_target()：
     空 → 0；非空 → 打印残留，1
```

**修正点**：`sent` 集合避免轮询阶段对已发 TERM 的 key 重复发送；`--timeout 0` 明确"只发一次信号即返回"，与 STOP/CONT 诊断用法兼容（不进入会误发 KILL 的轮询）。

### 6.3 `alive` 流程

```
1. resolve_target() → T, stats
2. --count：stdout 输出数量；否则 --json 输出 {matched,count,stats} 或逐行
3. T 非空 → 0；空 → 1（--count 不改变退出码语义）
```

### 6.4 `list` 流程

同 `alive` 的匹配与护栏；`--count` 只输出数量；`--json` 输出结构化；成功退出 0（参数错误除外）。

### 6.5 `wait` 流程

```
1. 编译 Regex；resolve_target() → T, stats
2. --dry-run：输出 T 与"是否已退出"，不阻塞；T 空按零匹配规则（3 或 0），非空 → 1
3. T 空：--allow-empty → 0；否则 → 3
4. --timeout == 0：只做一次检查，T 非空 → 1
5. 轮询（每 200ms 至 --timeout）：同一 Regex 重扫
   - 空 → 0；超时仍非空 → 1
6. --count：stdout 输出最后一次剩余数（不改变退出码）
   --json：输出 {remaining,count,stats,zero_match:false}
```

**修正点**：`wait --count` 语义定为"最后一次轮询的剩余数"，与退出码解耦；`wait --dry-run` 的零匹配与非零匹配退出码显式给出。

## 七、核心实现要点

### 7.1 读 stat / comm / exe

```rust
fn read_stat(pid: u32) -> Option<(char, u32, u64)> { /* rsplit_once(')') 同前 */ }
fn read_comm(pid: u32) -> Option<String> {
    std::fs::read_to_string(format!("/proc/{}/comm", pid)).ok().map(|s| s.trim_end().to_string())
}
fn read_exe(pid: u32) -> Option<String> {
    std::fs::read_link(format!("/proc/{}/exe", pid)).ok()
        .map(|p| p.to_string_lossy().into_owned()) // 保留 " (deleted)" 后缀
}
```

### 7.2 按字段匹配

```rust
fn field_value<'a>(info: &'a ProcInfo, f: MatchField) -> Option<&'a str> {
    match f {
        MatchField::Cmdline => Some(&info.cmdline),
        MatchField::Comm    => Some(&info.comm),
        MatchField::Exe     => info.exe.as_deref(), // None → 计 unreadable
    }
}
```

`exe` 不可读或字段缺失 → `field_value` 返回 `None`，该进程**不参与匹配**并计入 `unreadable`，不静默当作空串匹配。

### 7.3 校验-发送（防 PID 复用）

```rust
fn send_if_match(key: ProcKey, sig: Signal) -> bool {
    match read_stat(key.pid) {
        Some((_, _, st)) if st == key.starttime =>
            nix::sys::signal::kill(Pid::from_raw(key.pid as i32), sig).is_ok(),
        _ => false, // PID 已复用或进程已死，放弃
    }
}
```

### 7.4 信号白名单与 `--allow-stop`

```rust
fn parse_signal(s: &str, allow_stop: bool) -> Result<Signal> {
    match s {
        "TERM" => Ok(Signal::SIGTERM), "KILL" => Ok(Signal::SIGKILL),
        "INT"  => Ok(Signal::SIGINT),  "HUP"  => Ok(Signal::SIGHUP),
        "STOP" if allow_stop => Ok(Signal::SIGSTOP),
        "CONT" if allow_stop => Ok(Signal::SIGCONT),
        "STOP" | "CONT" => bail!("--signal {s} 需同时传 --allow-stop"),
        _ => bail!("不支持的信号: {s}"),
    }
}
```

### 7.5 正则编译与锚定

```rust
fn compile(raw: &str, unanchored: bool) -> Result<Regex> {
    let pat = if unanchored { raw.to_string() } else { format!("^(?:{})", raw) };
    Regex::new(&pat).map_err(Into::into) // 非法 → 调用方映射 2
}
// --exclude-file：逐行读，跳过空行与 # 开头，逐条 compile；任一失败 → 退出 2
```

### 7.6 输出层（stdout/stderr 分离）

```rust
fn emit(json: bool, count: bool, verbose: bool,
        matched: &[ProcInfo], stats: &ScanStats) {
    if count { println!("{}", matched.len()); }
    else if json { println!("{}", serde_json::to_string(&json_view(matched, stats))?); }
    else { for p in matched { println!("{}\t{}", p.key.pid, p.cmdline); } }
    if verbose {
        eprintln!("scanned={} unreadable={} matched={}",
                  stats.scanned, stats.unreadable, stats.matched);
    }
}
```

JSON schema 固定：`matched[]`、`count`、`stats{scanned,unreadable,matched}`、`zero_match: bool`、`remaining: Option<usize>`（仅 `wait`）。

## 八、安全护栏

1. **硬编码保护**：PID 1、自身、父进程（除非 `--no-protect-parent`）。
2. **默认锚定**：堵住子串误匹配与重扫漂移。
3. **starttime 校验**：所有信号发送前二次确认。
4. **dry-run 共用 `resolve_target()`**：预览即所得。
5. **信号白名单 + `--allow-stop`**：STOP/CONT 默认拒绝。
6. **僵尸剔除**：`state=='Z'` 不计入。
7. **回环防护**：树遍历 `visited`。
8. **零匹配可见**：默认 3，`--allow-empty` 豁免。
9. **`--exclude-file` 容错**：不存在/不可读/含非法正则 → 2，不静默忽略。
10. **`sent` 集合**：轮询阶段不重复对同一 key 发信号。
11. **输出通道分离**：`--verbose` 只写 stderr，不污染 `--json`/`--count` 的 stdout。
12. **`--json` 与 `--count` 互斥**：同时给 → 2，避免输出歧义。

## 九、调用方集成示例

```sh
cleanup_session() {
    if command -v prokmg >/dev/null 2>&1; then
        prokmg kill --match '^/usr/bin/startplasmamobile' --tree --timeout 5 --allow-empty \
            || log "warn: startplasmamobile 残留或异常"
        prokmg kill --match '^startplasma-wayland' --tree --timeout 5 --allow-empty \
            || log "warn: startplasma-wayland 残留或异常"
        prokmg kill --match '^kwin_wayland' --tree --timeout 5 --signal KILL --allow-empty \
            || log "warn: kwin 残留或异常"
    else
        pkill -f '^/usr/bin/startplasmamobile' 2>/dev/null || true
        pkill -f '^startplasma-wayland'        2>/dev/null || true
        pkill -f '^kwin_wayland'               2>/dev/null || true
    fi
}

start_shell() {
    cleanup_session
    if command -v prokmg >/dev/null 2>&1; then
        prokmg wait --match '^kwin_wayland' --timeout 10 --allow-empty \
            || log "warn: kwin 未在 10s 内退出"
    fi
    exec /usr/bin/properos-shell
}
```

其他用法：

```sh
# 只数数量，脚本断言
[ "$(prokmg list --match '^kwin_wayland' --count --allow-empty)" -eq 0 ] || log "残留"

# 诊断：统计走 stderr，JSON 走 stdout，互不干扰
prokmg list --match '^kwin_wayland' --json --verbose 2>/dev/null | jq .count

# 按 exe 真实路径匹配（注意 (deleted) 后缀）
prokmg kill --match '^/usr/bin/kwin_wayland$' --match-field exe --tree

# 排除规则集中管理
prokmg kill --match '^kwin_wayland' --exclude-file /etc/prokmg/protect.re

# 临时冻结诊断：timeout 0 表示发信号即返回，不进入会升级 KILL 的轮询
prokmg kill --match '^kwin_wayland' --signal STOP --allow-stop --timeout 0
prokmg kill --match '^kwin_wayland' --signal CONT --allow-stop --timeout 0
```

## 十、构建与部署

```toml
# .cargo/config.toml
[target.aarch64-unknown-linux-musl]
linker = "aarch64-linux-musl-gcc"
```

```bash
cargo build --release --target aarch64-unknown-linux-musl
# target/aarch64-unknown-linux-musl/release/prokmg
```

## 十一、测试策略（含 v5 修正项回归）

| 层级 | 用例 | 断言 |
|---|---|---|
| 单元 | `read_stat` 对 `/proc/self/stat` | state/ppid/starttime 正确 |
| 单元 | comm 含空格/括号 | 从最后一个 `)` 分割 |
| 单元 | `read_cmdline` 15/17/19 字符名 | 长名可匹配 |
| 单元 | 默认锚定 vs `--unanchored` | 开头命中 / 子串命中 |
| 单元 | `--match-field comm` | 按短名匹配；`--verbose` 有截断提示 |
| 单元 | `--match-field exe` 含 `(deleted)` | 按原样匹配 |
| 单元 | `exe` 不可读 | 计入 unreadable，不误匹配 |
| 单元 | 零匹配 + 无 `--allow-empty` | 退出 3 |
| 单元 | 零匹配 + `--allow-empty` | 退出 0 |
| 单元 | `--json` + `--count` 同给 | 退出 2 |
| 单元 | `--signal STOP` 无 `--allow-stop` | 退出 2 |
| 单元 | `--signal STOP --allow-stop` | 成功发送 |
| 单元 | `--list-signals` | 标注需 `--allow-stop` 者 |
| 单元 | `--exclude-file` 不存在 | 退出 2 |
| 单元 | `--exclude-file` 含非法正则 | 退出 2 |
| 单元 | `--exclude-file` 含空行/`#` | 正确跳过 |
| 单元 | 树遍历 PPID 环 | 不死循环 |
| 单元 | 僵尸 state='Z' | 不入目标集 |
| 集成 | **`--timeout 0` 不进入轮询** | 发信号后立即返回，无 KILL 升级 |
| 集成 | **`sent` 防重复**：TERM 后进程存活至轮询 | 轮询阶段不重复发 TERM |
| 集成 | PID 复用竞态 | starttime 不匹配，不误杀 |
| 集成 | fork 逃逸 | 轮询重扫捕获新后代并发送 |
| 集成 | dry-run 与真实目标集一致 | PID 集合相等 |
| 集成 | `wait` 自行退出 / 超时 | 0 / 1 |
| 集成 | `wait --dry-run` 非阻塞 | 立即返回 |
| 集成 | `wait --count` 语义 | 输出最后剩余数，退出码独立 |
| 集成 | `--json` 的 `remaining` 仅 wait 出现 | 其他子命令为 null |
| 集成 | `--verbose` 只写 stderr | stdout 不被污染（重定向断言） |
| 故障注入 | ProKmg 缺失 → `pkill -f` 兜底 | 清理仍执行 |
| 端到端 | 会话退出后无残留 | `list --count --allow-empty` 为 0 |

## 十二、交付里程碑

1. **M1（核心）**：`compile` 默认锚定 + `resolve_target` + `kill`/`alive`/`list` + `--tree` + 护栏 + `ProcKey` 校验 + 零匹配退出码 3 + `sent` 集合 + `--timeout 0` 语义。
2. **M2（可观测）**：`--json`（与 `--count` 互斥）、`--count`、`--verbose`（stderr）、`--exclude-file`（含非法正则→2）、`--match-field`。
3. **M3（等待与信号）**：`wait`（含 `--dry-run`、`--count` 语义）、`--signal STOP/CONT` + `--allow-stop`、`--list-signals`。
4. **M4（验收）**：接入调用方、`pkill -f` 兜底、竞态与故障注入测试。

## 十三、风险与对策

| 风险 | 对策 |
|---|---|
| PID 复用误杀 | `ProcKey{pid,starttime}` + 发送前校验（§7.3） |
| fork 逃逸漏杀 | 轮询重扫，仅对 `key ∉ sent` 发送（§6.2 步骤 7b） |
| **轮询重复发信号** | `sent` 集合（§6.2、§八.10） |
| **`--timeout 0` 误升级 KILL** | 明确"发信号即返回"，不进轮询（§6.2 步骤 6） |
| 僵尸误判存活 | `state=='Z'` 剔除（§6.1） |
| 锚定不一致漂移 | 默认锚定 + 正则只编译一次（§7.5） |
| 零匹配静默成功 | 退出码 3 + `--allow-empty`（§五、§6.2） |
| STOP 致不可恢复挂起 | 默认拒绝，需 `--allow-stop` 双重确认（§7.4） |
| `exe` 不可读被误判 | 计 unreadable，不参与匹配（§7.2） |
| `exe` 含 `(deleted)` 误匹配 | 保留后缀按原样匹配，文档说明（§7.1） |
| `--exclude-file` 静默失效 | 不存在/不可读/非法正则 → 2（§7.5、§八.9） |
| **`--json` 与 `--count` 输出歧义** | 互斥，同给 → 2（§五、§八.12） |
| **`--verbose` 污染 stdout** | 只写 stderr（§7.6、§八.11） |
| **`wait --count` 语义不清** | 定为"最后剩余数"，与退出码解耦（§6.5） |
| **`comm` 15 字符截断误导** | `--verbose` 时提示（§五） |
| dry-run 不一致 | 单一 `resolve_target` 入口 |
| 正则误杀 | 默认锚定、`--exclude-match`、dry-run |
| ProKmg 单点故障 | `command -v` + `pkill -f` 兜底 + 故障注入 |
| comm 含空格 stat 解析错 | `rsplit_once(')')` + 单元测试 |
| PPID 环 | `visited` 集合（§6.1） |

## 十四、开放问题

- `--json` schema 是否加版本号字段以便演进。
- `--match-field exe` 对 `(deleted)` 是否需要单独的 `--exe-include-deleted` 过滤（当前按原样匹配）。
- `wait --count` 在零匹配时是否应输出 `0` 还是省略（当前：输出 `0`）。
- 是否需 `prokmg top` 等后续子命令（本版不做）。

## 十五、一句话总结

ProKmg（ProperOS Kill Manager）是**带 PID 复用防护、fork 逃逸重扫、`sent` 防重复、`--timeout 0` 明确语义、僵尸剔除、默认锚定、零匹配可见、输出通道分离的按命令行清理与等待工具**：`--match` + 默认锚定 + `--match-field cmdline|comm|exe` 绕开 `comm` 15 字节限制并杜绝子串误匹配；`--tree` + 重扫 + `sent` 解决父死子活、fork 逃逸与重复打扰；`ProcKey{pid,starttime}` 消除 PID 复用误杀；`resolve_target` 单一入口保证 dry-run 与真实一致；退出码 3 + `--allow-empty` 让零匹配不冒充成功；`wait` 把"等退出"变成一等语义；`--json`/`--count` 互斥、`--verbose` 只写 stderr、`--exclude-file` 非法即报错，保证输出与容错都可预期；STOP/CONT 需 `--allow-stop` 双重确认。Rust 技术栈为 `clap` + `nix` + `regex` + `serde_json` + 手写 `/proc` 解析，静态链接产出单文件二进制。