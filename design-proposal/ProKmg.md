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
8. **规范与示例一致**：示例不得豁免规范刚立的规则；示例必须能暴露而非掩盖失效。
9. **匹配字段按进程类型选择**：ELF 用 `exe`，脚本启动器用 `cmdline`（不锚定）——`exe` 对 `#!/bin/sh` 脚本指向解释器，一刀切会恒零匹配。

**命名说明**：`ProKmg` = **Pro**perOS **K**ill **M**anager。文档与帮助首次出现展开为 "ProKmg（ProperOS Kill Manager）"。

## 二、技术选型

| 项 | 选择 | 理由 |
|---|---|---|
| 语言 | Rust 2021 | 内存安全、静态链接友好 |
| 目标 | `aarch64-unknown-linux-musl`（兼顾 `x86_64`）；构建链集成见 §十四 | 单文件二进制，无 glibc 依赖 |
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
- `--match-field` 决定匹配对象：
  - `cmdline`：`/proc/<pid>/cmdline` 的 NUL→空格整串。**对脚本进程，argv[0] 是解释器、脚本路径在 argv[1]**（如 `/bin/sh /usr/bin/startplasma-wayland`），因此匹配脚本路径通常需要 `--unanchored` + 路径子串。
  - `comm`：`/proc/<pid>/comm` 短名，**内核截断至 15 字符**（`startplasmamobile` 17 字符会变 `startplasmamobi`）；**对脚本进程，comm 是脚本名而非解释器名**（如 `t.sh`）。`--verbose` 时提示截断。
  - `exe`：`/proc/<pid>/exe` 解析路径，保留 `" (deleted)"` 后缀。**对 `#!/bin/sh` 脚本，exe 指向解释器**（如 `/usr/bin/dash`），不是脚本本身——用 `exe` 匹配脚本路径恒零匹配。
- **默认锚定**：编译为 `^(?:<re>)`；`--unanchored` 关闭。示例中的 `^` 与默认锚定叠加幂等。
- POSIX ERE；`--match` 与所有 `--exclude-match` / `--exclude-file` 规则在 CLI 层一次性编译，任一非法 → 退出 2。
- 正则对象贯穿 `kill`/`wait` 全流程，重扫复用同一对象。
- `--json` 与 `--count` 互斥（同给 → 2）；`--verbose` 可与两者共存，只写 stderr。
- **字段选择指导（按进程类型）**：

| 进程类型 | 推荐字段 | 写法 | 理由 |
|---|---|---|---|
| 真 ELF（如 `kwin_wayland`） | `exe` | `^/usr/bin/kwin_wayland$`（锚定） | 内核映像路径，与 `argv[0]` 无关 |
| 脚本启动器（如 `startplasmamobile`） | `cmdline` | `--unanchored --match '/usr/bin/startplasmamobile'` | exe 指向解释器；脚本路径在 argv[1] |
| 明确知道 `argv[0]` 形态 | `cmdline` | 视形态决定锚定 | 需自行考虑默认锚定影响 |
| 短名兼容旧脚本 | `comm` | 注意 15 字符截断与脚本名为 comm | 迁移用，不推荐新代码 |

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

**要点**：`sent` 集合避免轮询重复发信号；`--timeout 0` 明确"只发一次信号即返回"，与 STOP/CONT 诊断用法兼容。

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

## 七、核心实现要点

### 7.1 读 stat / comm / exe

```rust
fn read_stat(pid: u32) -> Option<(char, u32, u64)> {
    let s = std::fs::read_to_string(format!("/proc/{}/stat", pid)).ok()?;
    // comm 可能含空格/括号，从最后一个 ')' 之后分割：
    // index 0 = state（第 3 字段）
    // index 1 = ppid（第 4 字段）
    // index 19 = starttime（第 22 字段）→ next() 两次后 nth(17)
    let rest = s.rsplit_once(')')?.1;
    let mut it = rest.split_whitespace();
    let state = it.next()?.chars().next()?;
    let ppid: u32 = it.next()?.parse().ok()?;
    let starttime: u64 = it.nth(17)?.parse().ok()?;
    Some((state, ppid, starttime))
}

fn read_comm(pid: u32) -> Option<String> {
    std::fs::read_to_string(format!("/proc/{}/comm", pid)).ok()
        .map(|s| s.trim_end().to_string())
}

fn read_exe(pid: u32) -> Option<String> {
    std::fs::read_link(format!("/proc/{}/exe", pid)).ok()
        .map(|p| p.to_string_lossy().into_owned()) // 保留 " (deleted)" 后缀
}
```

> **`exe` 的语义边界**：`read_exe` 返回的是内核实际加载的映像。对 `#!/bin/sh` 脚本，这是解释器（`/usr/bin/dash`），不是脚本路径。因此 `--match-field exe` **只对 ELF 有效**；匹配脚本启动器必须用 `cmdline`（不锚定）。这是字段选择指导（§五）的根据，也是 §九 示例按进程类型分流的原因。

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

`exe` 不可读或字段缺失 → `field_value` 返回 `None`，该进程不参与匹配并计入 `unreadable`，不静默当作空串匹配。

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
    Regex::new(&pat).map_err(Into::into) // 非法 → 2
}
// --exclude-file：逐行读，跳过空行与 # 开头，逐条 compile；任一失败 → 2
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
11. **输出通道分离**：`--verbose` 只写 stderr，不污染 stdout。
12. **`--json` 与 `--count` 互斥**：同给 → 2。
13. **示例不豁免规范**：示例必须让零匹配（3）和残留（1）可区分，日志带 `$?`。
14. **字段按进程类型选择**：ELF 用 `exe` + 锚定；脚本启动器用 `cmdline` + `--unanchored`。示例不得对脚本启动器用 `exe`。

## 九、调用方集成示例

> **示例设计约束**：
> 1. 不滥用 `--allow-empty`，按 rc 分支处理，日志带 `$?`，让 0/1/2/3 可区分。
> 2. **按进程类型分流**：`startplasmamobile` / `startplasma-wayland` 是 `#!/bin/sh` 脚本，用 `--unanchored --match-field cmdline` 匹配脚本路径；`kwin_wayland` 是 ELF，用 `--match-field exe` + 完整路径 + `$`。
> 3. 兜底 `pkill -f` 同样按类型写：脚本用不锚定的子串，ELF 用全路径锚定。

```sh
cleanup_session() {
    if ! command -v prokmg >/dev/null 2>&1; then
        # 脚本启动器：cmdline 为 /bin/sh /usr/bin/<script>，必须不锚定、匹配路径子串
        pkill -f 'startplasmamobile' 2>/dev/null || true
        pkill -f 'startplasma-wayland' 2>/dev/null || true
        # ELF：可锚定全路径
        pkill -f '^/usr/bin/kwin_wayland' 2>/dev/null || true
        return
    fi

    # 脚本启动器：exe 指向解释器（dash/sh），必须走 cmdline 且不锚定
    for pat in '/usr/bin/startplasmamobile' '/usr/bin/startplasma-wayland'; do
        prokmg kill --unanchored --match-field cmdline --match "$pat" --tree --timeout 5
        rc=$?
        case "$rc" in
            0) ;;
            3) log "info: $pat 本就没起（零匹配）" ;;
            *) log "warn: $pat 清理失败 rc=$rc" ;;
        esac
    done

    # ELF：exe 精确匹配最可靠
    prokmg kill --match-field exe --match '^/usr/bin/kwin_wayland$' \
        --tree --timeout 5 --signal KILL
    rc=$?
    case "$rc" in
        0) ;;
        3) log "info: kwin_wayland 本就没起（零匹配）" ;;
        *) log "warn: kwin 清理失败 rc=$rc" ;;
    esac
}

start_shell() {
    cleanup_session
    if command -v prokmg >/dev/null 2>&1; then
        # 等 KWin 真正退出：ELF 用 exe
        prokmg wait --match-field exe --match '^/usr/bin/kwin_wayland$' --timeout 10
        rc=$?
        case "$rc" in
            0) ;;
            3) log "info: kwin 本就没起" ;;
            *) log "warn: kwin 未在 10s 内退出 rc=$rc" ;;
        esac
    fi
    exec /usr/bin/properos-shell
}
```

其他用法：

```sh
# 脚本启动器诊断：先看真实命中（cmdline 不锚定）
prokmg list --unanchored --match-field cmdline --match '/usr/bin/startplasma-wayland' --json --verbose

# ELF 诊断：exe 锚定
prokmg list --match-field exe --match '^/usr/bin/kwin_wayland$' --count

# 误用回归：对脚本用 exe 恒零匹配——这是可预期的，不是 bug
prokmg list --match-field exe --match '^/usr/bin/startplasma-wayland$' --count
# 输出 0；改用 cmdline 不锚定才能命中

# 排除规则集中管理
prokmg kill --match-field exe --match '^/usr/bin/kwin_wayland$' --exclude-file /etc/prokmg/protect.re

# 临时冻结诊断：timeout 0 表示发信号即返回，不进入会升级 KILL 的轮询
prokmg kill --match-field exe --match '^/usr/bin/kwin_wayland$' --signal STOP --allow-stop --timeout 0
prokmg kill --match-field exe --match '^/usr/bin/kwin_wayland$' --signal CONT --allow-stop --timeout 0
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

> 构建链与仓库现有 CI 的集成方式见 §十四，未定前不应默认接受 musl。

## 十一、测试策略

| 层级 | 用例 | 断言 |
|---|---|---|
| 单元 | `read_stat` 对 `/proc/self/stat` | state/ppid/starttime 正确；**starttime 为第 22 字段（`nth(17)`），防 off-by-one** |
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
| 单元 | `--exclude-file` 不存在/非法正则 | 退出 2 |
| 单元 | `--exclude-file` 含空行/`#` | 正确跳过 |
| 单元 | 树遍历 PPID 环 | 不死循环 |
| 单元 | 僵尸 state='Z' | 不入目标集 |
| 集成 | **ELF 回归**：kwin `argv[0]` 为 `/usr/bin/kwin_wayland` | `--match-field exe` + 全路径锚定命中 |
| 集成 | **脚本启动器回归（本轮新增）**：`#!/bin/sh` 启动器，`exe` 指向解释器 | `--match-field exe` 对脚本路径零命中（退出 3）；`--unanchored --match-field cmdline` 命中 |
| 集成 | **脚本启动器 comm 回归**：`comm` 为脚本名且可能截断 | `startplasmamobile` 的 comm 为 `startplasmamobi`（15 字符） |
| 集成 | **兜底回归**：ProKmg 缺失时脚本启动器仍被杀 | `pkill -f` 不锚定子串命中 `/bin/sh /usr/bin/startplasma-wayland` |
| 集成 | 示例脚本日志能区分 rc=1 / rc=3 | `$?` 出现在日志 |
| 集成 | `--timeout 0` 不进入轮询 | 发信号后立即返回，无 KILL 升级 |
| 集成 | `sent` 防重复：TERM 后进程存活至轮询 | 轮询阶段不重复发 TERM |
| 集成 | PID 复用竞态 | starttime 不匹配，不误杀 |
| 集成 | fork 逃逸 | 轮询重扫捕获新后代并发送 |
| 集成 | dry-run 与真实目标集一致 | PID 集合相等 |
| 集成 | `wait` 自行退出 / 超时 | 0 / 1 |
| 集成 | `wait --dry-run` 非阻塞 | 立即返回 |
| 集成 | `wait --count` 语义 | 输出最后剩余数，退出码独立 |
| 集成 | `--json` 的 `remaining` 仅 wait 出现 | 其他子命令为 null |
| 集成 | `--verbose` 只写 stderr | stdout 不被污染（重定向断言） |
| 故障注入 | ProKmg 缺失 → `pkill -f` 兜底 | 清理仍执行（脚本与 ELF 均覆盖） |
| 端到端 | 会话退出后无残留 | `list --count --allow-empty` 为 0 |

## 十二、交付里程碑

1. **M1（核心）**：`compile` 默认锚定 + `resolve_target` + `kill`/`alive`/`list` + `--tree` + 护栏 + `ProcKey` 校验 + 零匹配退出码 3 + `sent` 集合 + `--timeout 0` 语义。
2. **M2（可观测）**：`--json`（与 `--count` 互斥）、`--count`、`--verbose`（stderr）、`--exclude-file`（含非法正则→2）、`--match-field`。
3. **M3（等待与信号）**：`wait`（含 `--dry-run`、`--count` 语义）、`--signal STOP/CONT` + `--allow-stop`、`--list-signals`。
4. **M4（验收）**：接入调用方（按 §九 示例，**脚本用 cmdline 不锚定 / ELF 用 exe 锚定**）、`pkill -f` 兜底、竞态与故障注入测试、示例回归测试（含脚本启动器用例）。

## 十三、风险与对策

| 风险 | 对策 |
|---|---|
| PID 复用误杀 | `ProcKey{pid,starttime}` + 发送前校验（§7.3） |
| fork 逃逸漏杀 | 轮询重扫，仅对 `key ∉ sent` 发送（§6.2 步骤 7b） |
| 轮询重复发信号 | `sent` 集合（§6.2、§八.10） |
| `--timeout 0` 误升级 KILL | 明确"发信号即返回"，不进轮询（§6.2 步骤 6） |
| 僵尸误判存活 | `state=='Z'` 剔除（§6.1） |
| 锚定不一致漂移 | 默认锚定 + 正则只编译一次（§7.5） |
| **对脚本启动器用 `exe` 恒零匹配** | 字段按进程类型选择：脚本用 `cmdline` + `--unanchored`；示例按类型分流（§五、§7.1、§八.14、§九） |
| **兜底 `pkill -f` 对脚本锚定开头不匹配** | 兜底按类型写：脚本用不锚定子串，ELF 用全路径锚定（§九） |
| 裸名 + 默认锚定导致零匹配 | 字段选择指导表 + 示例统一完整路径（§五） |
| 示例豁免 `--allow-empty` 架空退出码 3 | 示例不滥用 `--allow-empty`，按 rc 分支，日志带 `$?`（§八.13、§九） |
| 零匹配静默成功 | 退出码 3 + `--allow-empty`（§五、§6.2） |
| STOP 致不可恢复挂起 | 默认拒绝，需 `--allow-stop` 双重确认（§7.4） |
| `exe` 不可读被误判 | 计 unreadable，不参与匹配（§7.2） |
| `exe` 含 `(deleted)` 误匹配 | 保留后缀按原样匹配（§7.1） |
| `--exclude-file` 静默失效 | 不存在/不可读/非法正则 → 2（§7.5、§八.9） |
| `--json` 与 `--count` 输出歧义 | 互斥，同给 → 2（§五、§八.12） |
| `--verbose` 污染 stdout | 只写 stderr（§7.6、§八.11） |
| `wait --count` 语义不清 | 定为"最后剩余数"，与退出码解耦（§6.5） |
| `comm` 15 字符截断 / 脚本名为 comm | `--verbose` 提示 + 文档写明（§五） |
| `read_stat` off-by-one | 字段偏移写死为 `nth(17)` + 单元测试断言（§7.1、§十一） |
| musl 构建链未定 | 列入开放问题，未定前不默认接受（§十四） |
| dry-run 不一致 | 单一 `resolve_target` 入口 |
| ProKmg 单点故障 | `command -v` + `pkill -f` 兜底 + 故障注入 |
| comm 含空格 stat 解析错 | `rsplit_once(')')` + 单元测试 |
| PPID 环 | `visited` 集合（§6.1） |

## 十四、开放问题

- `--json` schema 是否加版本号字段以便演进。
- `--match-field exe` 对 `(deleted)` 是否需要单独的 `--exe-include-deleted` 过滤（当前按原样匹配）。
- **是否为 `--match-field exe` 增加"脚本回退"语义**：当 `read_link(/proc/pid/exe)` 指向 `dash`/`bash`/`sh` 时自动回退匹配 cmdline 的 argv[1]。若做，需改名为"名义可执行路径"并在文档说明，避免 `exe` 名不副实；若不做，调用方须按 §五 的字段选择指导手动分流。当前默认**不做**，保持 `exe` 语义与内核一致。
- `wait --count` 在零匹配时输出 `0` 还是省略（当前：输出 `0`）。
- **musl 交叉工具链与现有 CI 的集成**：仓库 11 个 C 组件均为 `aarch64-linux-gnu-gcc -static`，CI 为 `ubuntu-latest` + binfmt；ProKmg 若走 musl，需自行解决交叉工具链，或统一为 gnu-static 复用现有构建链。此决策未定，不应默认接受。
- 是否需 `prokmg top` 等后续子命令（本版不做）。

## 十五、一句话总结

ProKmg（ProperOS Kill Manager）是**按进程类型选择匹配字段、带 PID 复用防护、fork 逃逸重扫、`sent` 防重复、`--timeout 0` 明确语义、僵尸剔除、默认锚定、零匹配可见、输出通道分离、示例不豁免规范的按命令行清理与等待工具**：ELF 用 `--match-field exe` + 完整路径 + `$`，脚本启动器用 `--unanchored --match-field cmdline` + 路径子串——因为 `exe` 对 `#!/bin/sh` 指向解释器，一刀切会恒零匹配；`--match` + 默认锚定 + `--match-field cmdline|comm|exe` 绕开 `comm` 15 字节限制并杜绝子串误匹配；`--tree` + 重扫 + `sent` 解决父死子活、fork 逃逸与重复打扰；`ProcKey{pid,starttime}` 消除 PID 复用误杀；`resolve_target` 单一入口保证 dry-run 与真实一致；退出码 3 + `--allow-empty` 让零匹配不冒充成功；`wait` 把"等退出"变成一等语义；`--json`/`--count` 互斥、`--verbose` 只写 stderr、`--exclude-file` 非法即报错；STOP/CONT 需 `--allow-stop` 双重确认；`read_stat` 字段偏移写死并配回归测试，musl 构建链作为未定项显式保留。Rust 技术栈为 `clap` + `nix` + `regex` + `serde_json` + 手写 `/proc` 解析，静态链接产出单文件二进制。