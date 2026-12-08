# ProKmg — ProperOS Kill Manager

按**完整命令行**匹配的进程清理与查询工具，替代 `pkill -x` / `pgrep -x`，并支持"等待进程真正退出"。

实现对应 `design-proposal/ProKmg.md`（v0.1.0，**M1–M4 全部交付**，逐条对照见 `IMPLEMENTATION.md`）。

## 为什么需要它

`pkill -x startplasmamobile` 在 Plasma Mobile 上永远杀不掉会话：

- `-x` 匹配 `/proc/<pid>/comm`，内核把 comm 截断到 **15 字节**，`startplasmamobile`（17 字符）实际是 `startplasmamobi`；
- `startplasma-wayland`（19 字符）同理。

于是 KWin 残留、抢走 DRM 输出，回落 framebuffer 桌面就是一屏黑 + 一个鼠标指针。

ProKmg 用 `/proc/<pid>/cmdline` 整串匹配 + `ProcKey{pid,starttime}` 防 PID 复用 + 重扫防 fork 逃逸，把这类"看起来杀了其实没杀"的情况变成**可观测的退出码**。

## 匹配字段：按进程类型选（最容易踩的坑）

| 进程类型 | 字段 | 写法 | 原因 |
|---|---|---|---|
| 真 ELF（`kwin_wayland`） | `exe` | `--match '^/usr/bin/kwin_wayland$'` | 内核映像路径，与 `argv[0]` 写法无关 |
| 脚本启动器（`startplasmamobile`） | `cmdline` + `--unanchored` | `--unanchored --match '/usr/bin/startplasmamobile'` | `exe` 对 `#!/bin/sh` 指向解释器 |
| 短名兼容旧脚本 | `comm` | `--match-field comm --match 'sleep'` | 注意 15 字符截断 |

**`exe` 对脚本恒零匹配**——这是内核语义，不是 bug：

```console
$ prokmg list --match-field exe --match '^/usr/bin/startplasma-wayland$' --count
0
$ prokmg list --unanchored --match-field cmdline --match '/usr/bin/startplasma-wayland' --count
1
```

## 用法

```
prokmg kill  [选项]     终止匹配进程
prokmg alive [选项]     查询是否存活
prokmg list  [选项]     列出匹配进程（只读）
prokmg wait  [选项]     等待匹配进程退出（不杀）
```

通用选项：

| 选项 | 说明 |
|---|---|
| `--match <RE>` | 匹配正则（默认字段 cmdline），默认锚定到开头 |
| `--match-field <cmdline\|comm\|exe>` | 匹配字段，默认 `cmdline` |
| `--unanchored` | 关闭默认锚定 `^(?:<re>)` |
| `--allow-empty` | 零匹配视为成功（退出 0） |
| `--tree` | 命中进程的全部后代一并纳入 |
| `--exclude-pid <PID>` | 排除 PID（可多次） |
| `--exclude-match <RE>` | 排除目标字段匹配者（可多次） |
| `--exclude-file <PATH>` | 从文件读排除正则（一行一条，`#` 注释） |
| `--json` / `--count` | 结构化输出 / 只输出数量；二者互斥（同给退出 2） |
| `--verbose` | 扫描统计与提示只写 stderr |
| `--no-protect-parent` | 不保护父进程（默认保护） |

`kill` 专用：`--timeout <SEC>`（默认 5，`0` = 只发一次信号即返回）、`--signal <TERM|KILL|INT|HUP>`（`STOP`/`CONT` 需 `--allow-stop`）、`--allow-stop`、`--list-signals`、`--dry-run`。

`wait` 专用：`--timeout <SEC>`（默认 10，`0` = 只查一次）、`--dry-run`（不阻塞）。

### JSON 输出

```json
{"schema":1,"matched":[{"pid":123,"starttime":456789,"ppid":1,"state":"S",
  "comm":"kwin_wayland","cmdline":"/usr/bin/kwin_wayland --wayland","exe":"/usr/bin/kwin_wayland"}],
 "count":1,"stats":{"scanned":120,"unreadable":0,"matched":1},
 "zero_match":false,"remaining":null}
```

`schema` 用于演进；`remaining` 只由 `wait` 赋值，其余子命令为 `null`。

### 退出码

| 码 | 含义 |
|---|---|
| 0 | 成功（kill：全部退出；alive/list：有命中；wait：已全部退出；或 `--allow-empty` 下的零匹配） |
| 1 | 失败（kill/wait：超时仍有残留；alive：不存在） |
| 2 | 参数或运行时错误（正则非法、`--json`+`--count`、STOP 未配 `--allow-stop`、`--exclude-file` 问题、`/proc` 不可读） |
| 3 | 零匹配（kill/list/wait，`--allow-empty` 可豁免） |

> 与设计文档 §五 表格的一处有意收紧：表格里 `list：成功 → 0`，本实现让 `list` 零匹配也返回 3。
> 理由：文档自身的不变量"零匹配可见"与 §十一 的用例（`list --count --allow-empty` 断言为 0）都要求退出码能区分"没有残留"和"没找到目标"，否则脚本无法断言。`alive` 仍用 1 表示"不存在"。

### 示例

```sh
# 清理会话（脚本启动器用 cmdline 不锚定，ELF 用 exe 锚定）
prokmg kill --unanchored --match '/usr/bin/startplasmamobile' --tree --timeout 5
prokmg kill --unanchored --match '/usr/bin/startplasma-wayland' --tree --timeout 5
prokmg kill --match-field exe --match '^/usr/bin/kwin_wayland$' --tree --timeout 5 --signal KILL

# 等 KWin 真的退出，再 exec 桌面
prokmg wait --match-field exe --match '^/usr/bin/kwin_wayland$' --timeout 10

# 诊断：数字进 stdout，统计进 stderr
prokmg list --unanchored --match-field cmdline --match '/usr/bin/startplasma-wayland' --json --verbose 2>/dev/null | jq .count

# 临时冻结（timeout 0：发信号即返回，绝不升级 KILL）
prokmg kill --match-field exe --match '^/usr/bin/kwin_wayland$' --signal STOP --allow-stop --timeout 0
prokmg kill --match-field exe --match '^/usr/bin/kwin_wayland$' --signal CONT --allow-stop --timeout 0
```

调用方完整片段见设计文档 §九；`examples/session-cleanup.sh` 是本仓库可直接 source 的版本。

## 接入会话脚本

`integration/properos-session-prokmg.patch` 把 `system/overlay/usr/bin/properos-session`
里 5 行永远失效的 `pkill -x` 换成按类型分流的清理：

```sh
git apply ProKmg/integration/properos-session-prokmg.patch   # 在 properos-2 仓库根执行
```

补丁保留 `pkill -f` 兜底，所以镜像里没装 prokmg 也不会退化；
`cleanup_session` 之后会 `prokmg wait` 等 KWin 真正退出再 `exec properos-shell`，
避免 DRM master 还被占着就切 framebuffer。`examples/session-cleanup.sh` 是同款可 source 版本。

## CI

`.github/workflows/ci.yml`：`fmt --check` + `clippy -D warnings` + 全量测试；
另一个 job 用 musl 交叉工具链构建 ARM64，断言静态性并用 `qemu-aarch64-static` 冒烟，产物作为 artifact 上传。

## 构建

```bash
# ARM64（静态 musl，单文件，无 glibc 依赖）
./build.sh                 # 需要 aarch64-linux-musl-gcc 在 PATH 中

# 本机调试
cargo test                 # 20 单元 + 26 集成用例
cargo build --release
```

`build.sh` 会检查工具链、可选下载 musl 交叉编译器、产出 `dist/prokmg-aarch64` 并跑 `file` / `readelf` 自检。

## 实现要点

| 关注点 | 做法 |
|---|---|
| PID 复用 | `ProcKey{pid,starttime}`，每次发信号前用 `read_stat` 二次校验 starttime |
| fork 逃逸 | 轮询期间重扫，只对 `key ∉ sent` 发送 |
| 重复打扰 | `sent` 集合，TERM 后不会在轮询里反复补发 |
| `--timeout 0` | 发信号后直接返回，不进轮询、不升级 KILL（有回归测试） |
| 僵尸 | `state == 'Z'` 不入集合 |
| 回环 | 树遍历 `visited` 集合 |
| 默认锚定 | 正则编译为 `^(?:<re>)`，只编译一次并贯穿 kill/wait |
| 零匹配 | 退出码 3 + `--allow-empty`，不静默成功 |
| 输出通道 | stdout 只有数据；`--verbose` / 残留 / 提示只走 stderr |
| `/proc` 解析 | 手写：stat 从最后一个 `)` 切割，`starttime` 为第 22 字段（`nth(17)`，有防 off-by-one 测试） |

依赖：`clap` / `nix` / `regex` / `serde_json` / `anyhow`，无 `sysinfo`、无常驻进程。

## 测试

```
cargo test        # 65 个用例，并行安全
   28 unit        —— stat 偏移（第 22 字段）、comm 含空格/括号、锚定、exe (deleted)、
                     PPID 环、僵尸剔除、护栏、排除文件、信号白名单…
   33 integration —— 退出码 0/1/2/3、脚本启动器 exe 恒零匹配、comm 15 字节截断、
                     timeout 0 不升级、sent 防重复、fork 逃逸、tree 回收子进程、
                     dry-run 与真实一致、僵尸不入集、端到端无残留…
    4 fallback    —— 无 prokmg 时 pkill -f 兜底、示例日志区分 rc=1/rc=3、字段分流
```

集成用例全部通过真实 spawn 的子进程断言，不 mock `/proc`。

## 与设计文档的差异

1. `list` 零匹配返回 3（见上文说明）。
2. `kill --json` 的 `matched` 是**首轮目标集**（即实际收到信号的集合），残留打到 stderr；`remaining` 恒为 `null`（保留给 `wait`）。
3. 文本模式下 cmdline 为空的内核线程显示为 `[comm]`，避免输出空列。
4. 设计文档 §6.2 第 8 步"超时后升级 KILL"限定在 `--timeout > 0`；`--timeout 0` 的语义按文档 §九"发信号即返回"实现（有 `timeout_zero_does_not_escalate` 回归用例）。

## License

GPL-3.0-only（与 ProperOS 仓库一致）。
