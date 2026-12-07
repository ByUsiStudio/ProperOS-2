# ProKmg 设计方案（修订版）

> **ProKmg —— ProperOS Kill Manager，按完整命令行匹配的进程清理与查询工具。**

## 〇、修订说明

本版针对前一版的三类隐患做了修正：

| 隐患 | 问题 | 本版修正 |
|---|---|---|
| **PID 复用竞态** | 扫描得 PID 集合后发信号，期间 PID 可能被回收并分配给新进程，导致误杀 | 引入"启动时间（starttime）校验"，发信号前二次确认 PID 与 cmdline/starttime 未变；`kill` 改为逐 PID 校验-发送 |
| **匹配集漂移** | `kill` 扫描一次、轮询时按 PID 存在性判断，若进程 fork 出新后代则漏杀 | `--tree` 在发 TERM 后**重新扫描**后代并入目标集；轮询基于"重新匹配"而非"旧 PID 存在性" |
| **dry-run 与真实执行不一致** | 两套路径计算目标集，预览可能与实际不符 | 目标集计算抽成单一函数，`--dry-run` 与真实执行共用，仅最后一步"发信号"分支 |
| **`/proc/<pid>` 存在即存活** | 僵尸进程占目录，误判为存活，导致超时后仍报残留 | 读 `/proc/<pid>/stat` 的 state 字段，`Z`（僵尸）视为已退出 |
| **`read_dir` 遍历竞态** | 进程在遍历中消失，`read_to_string` 失败被静默丢弃 | 统一 `match` 分支，消失视为跳过而非错误；显式记录扫描错误数 |
| **自身/父进程保护不足** | 只排除自身 PID，若脚本经 `sh -c` 调用可能误伤父 shell | 默认保护 PID 1、自身、自身父进程；提供 `--no-protect-parent` 逃生 |

## 一、设计目标与边界

**目标**：提供按完整命令行匹配的进程清理与查询工具 ProKmg（ProperOS Kill Manager），替代 `pkill -x` / `pgrep -x`，并支持"等待进程真正退出"。

**明确不做**：不做通用 init/服务管理器，不做显示判据检测，不涉及会话启动策略。

**设计原则**：
1. **匹配语义单一**：`kill` / `alive` / `list` 共用同一匹配函数。
2. **失败可见**：有意义的退出码，禁止内部吞错。
3. **最小依赖**：静态链接，可在无 systemd 的极简环境运行。
4. **防误杀优先于便利**：PID 1 / 自身 / 父进程保护、starttime 校验、dry-run 共用路径。
5. **幂等**：目标已不存在视为成功，重复调用无副作用。

**命名说明**：`ProKmg` = **Pro**perOS **K**ill **M**anager。`Pro` 沿用生态前缀，`K` 对应 kill（对标 `pkill`），`mg` 表明可复用管理器。文档与帮助首次出现展开为 "ProKmg（ProperOS Kill Manager）"。

## 二、技术选型

| 项 | 选择 | 理由 |
|---|---|---|
| 语言 | Rust 2021 | 内存安全、静态链接友好 |
| 目标 | `aarch64-unknown-linux-musl`（兼顾 `x86_64`） | 单文件二进制，无 glibc 依赖 |
| CLI | `clap` v4（derive） | 子命令 + 参数声明式 |
| 信号 | `nix` v0.29（`signal`、`process`） | 安全 `kill`/`Signal` 封装 |
| 正则 | `regex` v1 | ERE 匹配 cmdline |
| 错误 | `anyhow` v1 | 错误上下文 |
| /proc | 标准库 `std::fs` 手写 | 不引入 `sysinfo` |

## 三、总体架构

```
┌──────────────────────────────────────────────┐
│ CLI 层 (clap)                                │
│ kill / alive / list + 参数解析                │
├──────────────────────────────────────────────┤
│ 目标集解析 (target)  ← 唯一入口               │
│ 扫描→匹配→树展开→护栏→starttime 快照          │
├──────────────────────────────────────────────┤
│ 匹配引擎 (matcher)                           │
│ 读 cmdline / stat → 匹配 → 返回 ProcInfo      │
├──────────────────────────────────────────────┤
│ 进程树 (tree)  按 PPID 递归，带回环防护        │
├──────────────────────────────────────────────┤
│ 终止执行器 (terminator)                      │
│ 逐 PID 校验 starttime → TERM → 重扫 → KILL    │
├──────────────────────────────────────────────┤
│ 护栏 (guard)  PID1/自身/父进程/--exclude-*    │
└──────────────────────────────────────────────┘
```

**关键变化**：新增 `target` 模块作为"目标集"唯一来源，`kill`/`alive`/`list`/`dry-run` 全部经它计算，杜绝路径分叉。

## 四、核心数据结构

```rust
/// 进程身份快照：PID + 启动时间，用于防 PID 复用
#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
struct ProcKey {
    pid: u32,
    starttime: u64, // /proc/<pid>/stat 第 22 字段
}

/// 扫描得到的进程信息
struct ProcInfo {
    key: ProcKey,
    cmdline: String,
    state: char,   // /proc/<pid>/stat 第 3 字段，'Z' 为僵尸
    ppid: u32,
}

/// 目标集：去重后的 ProcKey 集合
type TargetSet = HashSet<ProcKey>;
```

**为什么用 `ProcKey` 而非裸 `u32`**：发信号前用 `(pid, starttime)` 二次校验，若 starttime 变了说明 PID 已被复用，**放弃对该 PID 发信号**。这是消除 PID 复用竞态的核心。

## 五、CLI 接口

```text
prokmg <subcommand> [options]

子命令：
  kill   终止匹配进程
  alive  查询匹配进程是否存活（0=存在 / 1=不存在）
  list   列出匹配进程（pid + cmdline），只读

通用选项：
  --match <regex>        匹配 /proc/<pid>/cmdline（NUL→空格 整串）
  --tree                 命中进程的全部后代一并纳入
  --exclude-pid <pid>    排除 PID（可多次）
  --exclude-match <re>   排除命令行匹配者（可多次）
  --json                 结构化输出
  --no-protect-parent    不保护父进程（默认保护）

kill 专用：
  --timeout <sec>        优雅终止等待秒数，默认 5
  --signal <TERM|KILL>   首选信号，默认 TERM（超时后总是 KILL）
  --dry-run              只打印目标集，不发信号

退出码：
  0  成功（kill：目标全部退出；alive：存在；list：成功）
  1  失败/残留（kill：超时后仍存活；alive：不存在）
  2  参数/运行时错误（正则非法、/proc 不可读）
```

**匹配语义细则**（写入帮助与文档）：
- 作用于 `/proc/<pid>/cmdline`，NUL→空格后取整串。
- 默认不锚定，示例一律建议 `^`；提供 `--anchor-start` 等价 `^<re>`。
- POSIX ERE。
- `alive`/`kill`/`list` 共用 `resolve_target()`。

## 六、核心流程（含竞态防护）

### 6.1 `resolve_target()` —— 唯一目标集入口

```
输入：regex, tree?, guards
1. 扫描 /proc：对每个 pid 读 stat + cmdline
   - 读失败 → 跳过（进程已消失），计入 scan_errors
   - state == 'Z' → 跳过（僵尸不算存活）
2. 正则匹配 cmdline，得命中集 H（ProcInfo 列表）
3. 若 --tree：以 H 为根，按 PPID 建图，BFS 收集后代
   - 回环防护：visited 集合，防 PPID 环导致死循环
   - 后代中 state=='Z' 的剔除
4. 应用护栏：剔除 PID 1 / 自身 / 父进程（除非 --no-protect-parent）
   / --exclude-pid / --exclude-match
5. 返回 TargetSet（ProcKey 集合）+ scan_errors
```

**修正点**：`kill`/`alive`/`list`/`dry-run` 全部调用此函数，**不存在第二套计算路径**。

### 6.2 `kill` 流程

```
1. resolve_target() → T（ProcKey 集）
2. 若 --dry-run：打印 T，退出 0
3. 若 T 空：退出 0（幂等）
4. 第一轮：对 T 中每个 key：
     - 重新读 /proc/<pid>/stat
     - 若读失败或 starttime != key.starttime → 跳过（PID 已复用/进程已死）
     - 否则发 TERM（或 --signal）
5. 轮询阶段（每 200ms，至 --timeout）：
     a. 重新 resolve_target()（同 regex/tree/guards）→ T'
        —— 捕获 fork 出的新后代，也自动剔除已死进程
     b. 对 T' 中尚未发过 KILL 的 key，重复第 4 步的校验-发送逻辑
        （第一轮已发 TERM，此阶段维持 TERM 或按超时升级 KILL）
     c. T' 为空 → 提前成功
6. 超时后：对仍存活的 key（再次校验 starttime）发 KILL
7. 最终 resolve_target() 确认：
     - 空 → 退出 0
     - 非空 → 打印残留（pid + cmdline），退出 1
```

**修正点**：
- **PID 复用防护**：每次发信号前校验 `starttime`。
- **fork 逃逸防护**：轮询阶段**重新扫描**而非只看旧 PID，新后代被捕获。
- **僵尸不算存活**：`state=='Z'` 在 `resolve_target` 阶段剔除，避免"超时报残留"。

### 6.3 `alive` 流程

```
1. resolve_target() → T
2. T 非空 → 0；空 → 1
```

### 6.4 `list` 流程

同 `alive`，输出 `pid\tcmdline`（或 `--json`），成功退出 0（参数错误除外）。

## 七、核心实现要点

### 7.1 读 stat（含 starttime 与 state）

```rust
fn read_stat(pid: u32) -> Option<(char, u32, u64)> {
    let s = std::fs::read_to_string(format!("/proc/{}/stat", pid)).ok()?;
    // comm 可能含空格/括号，从最后一个 ')' 之后分割
    let rest = s.rsplit_once(')')?.1;
    let mut it = rest.split_whitespace();
    let state = it.next()?.chars().next()?;      // 第 3 字段
    let ppid: u32 = it.next()?.parse().ok()?;    // 第 4 字段
    // 第 22 字段 = 第 3 字段之后第 20 个；用 skip 定位
    let starttime: u64 = it.nth(20 - 2)?.parse().ok()?; // 见下方说明
    Some((state, ppid, starttime))
}
```

> 字段偏移需按实际 `/proc/pid/stat` 布局校准（comm 后 state 为第 3 字段，starttime 为第 22 字段）。实现时以**单元测试对真实 `/proc/self/stat` 断言**为准，不靠注释。

### 7.2 cmdline 匹配

```rust
fn read_cmdline(pid: u32) -> Option<String> {
    let data = std::fs::read(format!("/proc/{}/cmdline", pid)).ok()?;
    if data.is_empty() { return None; } // 内核线程
    Some(data.split(|&b| b == 0)
        .filter(|s| !s.is_empty())
        .map(|s| String::from_utf8_lossy(s).into_owned())
        .collect::<Vec<_>>()
        .join(" "))
}
```

### 7.3 校验-发送（防 PID 复用）

```rust
fn send_if_match(key: ProcKey, sig: Signal) -> bool {
    match read_stat(key.pid) {
        Some((_, _, st)) if st == key.starttime => {
            nix::sys::signal::kill(Pid::from_raw(key.pid as i32), sig).is_ok()
        }
        _ => false, // PID 已复用或进程已死，放弃
    }
}
```

### 7.4 树遍历（带回环防护）

```rust
fn descendants(roots: &[ProcInfo]) -> Vec<ProcInfo> {
    let mut by_ppid: HashMap<u32, Vec<ProcInfo>> = HashMap::new();
    // 全量扫描一次，建 PPID 索引（含 state 过滤）
    // ...
    let mut out = Vec::new();
    let mut visited = HashSet::new(); // 回环防护
    let mut stack: Vec<ProcInfo> = roots.to_vec();
    while let Some(p) = stack.pop() {
        if !visited.insert(p.key) { continue; }
        if let Some(cs) = by_ppid.get(&p.key.pid) {
            stack.extend(cs.iter().cloned());
        }
        out.push(p);
    }
    out
}
```

## 八、安全护栏

1. **硬编码保护**：PID 1、ProKmg 自身 `std::process::id()`、父进程 `nix::unistd::getppid()`（除非 `--no-protect-parent`）。
2. **starttime 校验**：所有信号发送前二次确认。
3. **锚定建议**：帮助与示例带 `^`；`--anchor-start`。
4. **dry-run 与真实共用 `resolve_target()`**：预览即所得。
5. **信号白名单**：TERM/KILL/INT/HUP，拒绝 SIGSTOP 等。
6. **僵尸剔除**：`state=='Z'` 不计入目标集与存活判断。
7. **回环防护**：树遍历 `visited` 集合。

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

要点：`command -v` 探测 + `pkill -f` 兜底；不用 `|| true` 吞错；`alive` 与 `kill` 共用 `--match`。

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

## 十一、测试策略（含竞态与边界）

| 层级 | 用例 | 断言 |
|---|---|---|
| 单元 | `read_stat` 对 `/proc/self/stat` 解析 state/ppid/starttime | 字段偏移正确 |
| 单元 | comm 含空格/括号的 stat | 正确从最后一个 `)` 分割 |
| 单元 | `read_cmdline` 15/17/19 字符名 | 长名可匹配 |
| 单元 | 正则非法 | 退出码 2 |
| 单元 | 树遍历 PPID 环 | 不死循环，`visited` 生效 |
| 单元 | 僵尸进程 state='Z' | 不入目标集 |
| 集成 | **PID 复用竞态**：目标进程退出后新进程复用 PID（用短命进程构造） | starttime 不匹配，不误杀 |
| 集成 | **fork 逃逸**：TERM 后目标 fork 子进程 | 轮询重扫捕获新子进程 |
| 集成 | dry-run 与真实执行目标集一致 | 输出 PID 集合相等 |
| 集成 | TERM 忽略 → 超时升级 KILL | 最终 0 |
| 集成 | `--exclude-match` / 父进程保护 | 自身与父 shell 存活 |
| 集成 | PID 1 保护 | init 存活 |
| 故障注入 | ProKmg 缺失 → `pkill -f` 兜底 | 清理仍执行 |
| 端到端 | 会话退出后无残留 | `prokmg list` 为空 |

## 十二、交付里程碑

1. **M1**：`resolve_target` + `list`/`alive` + `--match` + `--tree` + 护栏 + `ProcKey` 校验。
2. **M2**：`kill` 重扫轮询、超时升级、`--dry-run`、`--json`、僵尸剔除。
3. **M3**：接入调用方、`pkill -f` 兜底、竞态与故障注入测试。

## 十三、风险与对策（修订）

| 风险 | 对策 |
|---|---|
| **PID 复用误杀** | `ProcKey{pid,starttime}` + 发送前校验（§7.3） |
| **fork 逃逸漏杀** | 轮询阶段重新 `resolve_target`（§6.2 步骤 5a） |
| **僵尸误判存活** | `state=='Z'` 剔除（§6.1、§6.2 步骤 7） |
| **dry-run 不一致** | 单一 `resolve_target` 入口（§6.1） |
| 正则误杀 | 锚定示例、`--exclude-match`、dry-run |
| ProKmg 单点故障 | `command -v` + `pkill -f` 兜底 + 故障注入 |
| `/proc` 不可读 | 退出码 2 告警，调用方兜底 |
| 匹配集漂移 | 代码层共用 `resolve_target` |
| comm 含空格 stat 解析错 | `rsplit_once(')')` + 单元测试 |
| PPID 环 | `visited` 集合（§7.4） |

## 十四、开放问题

- `--match` 默认锚定与否（当前：不锚定，建议 `^`）。
- `alive --tree` 是否展开后代（当前：默认不展开）。
- 是否需 `prokmg top` 等后续子命令。
- musl 静态链接与仓库现有构建链的集成方式。

## 十五、一句话总结

ProKmg（ProperOS Kill Manager）是**带 PID 复用防护、fork 逃逸重扫、僵尸剔除、单一目标集入口的按命令行清理器**：用 `--match` 绕开 `comm` 15 字节限制，用 `--tree` + 重扫解决父死子活与 fork 逃逸，用 `ProcKey{pid,starttime}` 校验消除 PID 复用误杀，用 `resolve_target` 单一入口保证 dry-run 与真实执行一致，用 `pkill -f` 兜底避免单点故障。Rust 技术栈为 `clap` + `nix` + `regex` + 手写 `/proc` 解析，静态链接产出单文件二进制。