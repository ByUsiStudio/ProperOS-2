//! ProKmg（ProperOS Kill Manager）—— 按完整命令行匹配的进程清理与查询工具。
//!
//! 设计文档：`design-proposal/ProKmg.md`。
//! 输出通道：stdout 只放数据，诊断/统计只走 stderr。

mod exec;
mod matcher;
mod output;
mod proc;
mod target;

use anyhow::{bail, Result};
use clap::{Args, Parser, Subcommand};
use std::path::PathBuf;
use std::time::Duration;

use matcher::{read_exclude_file, MatchField, Matcher};
use output::{emit, report_residual, OutOpts, Report};
use target::{resolve, Guards};

const OK: i32 = 0;
const FAIL: i32 = 1;
const BAD_ARGS: i32 = 2;
const NO_MATCH: i32 = 3;

#[derive(Parser, Debug)]
#[command(
    name = "prokmg",
    version,
    about = "ProKmg（ProperOS Kill Manager）：按完整命令行匹配的进程清理与查询工具",
    long_about = None,
    disable_help_subcommand = true,
    after_help = "退出码: 0 成功 | 1 失败/残留/超时 | 2 参数或运行时错误 | 3 零匹配（--allow-empty 可视为成功）"
)]
struct Cli {
    #[command(subcommand)]
    cmd: Cmd,
}

#[derive(Subcommand, Debug)]
enum Cmd {
    /// 终止匹配进程
    Kill(KillArgs),
    /// 查询匹配进程是否存活
    Alive(CommonArgs),
    /// 列出匹配进程（只读）
    List(CommonArgs),
    /// 等待匹配进程退出（不杀）
    Wait(WaitArgs),
}

#[derive(Args, Debug)]
struct CommonArgs {
    /// 匹配目标字段的正则（POSIX ERE 语义，regex crate 实现）
    #[arg(long = "match", value_name = "RE")]
    match_re: Option<String>,

    /// 匹配字段：cmdline | comm | exe（脚本启动器用 cmdline + --unanchored，ELF 用 exe）
    #[arg(long, value_name = "FIELD", default_value = "cmdline")]
    match_field: MatchField,

    /// 关闭默认锚定（默认编译为 ^(?:<re>)）
    #[arg(long)]
    unanchored: bool,

    /// 零匹配时视为成功（退出 0），默认零匹配退出 3
    #[arg(long)]
    allow_empty: bool,

    /// 命中进程的全部后代一并纳入
    #[arg(long)]
    tree: bool,

    /// 排除 PID（可多次）
    #[arg(long = "exclude-pid", value_name = "PID")]
    exclude_pid: Vec<u32>,

    /// 排除目标字段匹配者（可多次）
    #[arg(long = "exclude-match", value_name = "RE")]
    exclude_match: Vec<String>,

    /// 从文件读排除正则（一行一条，跳过空行与 # 注释）
    #[arg(long = "exclude-file", value_name = "PATH")]
    exclude_file: Option<PathBuf>,

    /// 结构化输出到 stdout
    #[arg(long)]
    json: bool,

    /// 只输出匹配数量到 stdout（list/alive/wait 适用）
    #[arg(long)]
    count: bool,

    /// 扫描统计输出到 stderr
    #[arg(long)]
    verbose: bool,

    /// 不保护父进程（默认保护）
    #[arg(long)]
    no_protect_parent: bool,
}

#[derive(Args, Debug)]
struct KillArgs {
    #[command(flatten)]
    common: CommonArgs,

    /// 优雅终止等待秒数，默认 5（0 = 只发信号不等待）
    #[arg(long, value_name = "SEC", default_value_t = 5)]
    timeout: u64,

    /// 信号：TERM（默认）| KILL | INT | HUP；STOP | CONT 需 --allow-stop
    #[arg(long, value_name = "SIG", default_value = "TERM")]
    signal: String,

    /// 放行 STOP/CONT
    #[arg(long)]
    allow_stop: bool,

    /// 列出支持的信号与是否需 --allow-stop
    #[arg(long)]
    list_signals: bool,

    /// 只打印目标集，不发信号
    #[arg(long)]
    dry_run: bool,
}

#[derive(Args, Debug)]
struct WaitArgs {
    #[command(flatten)]
    common: CommonArgs,

    /// 最长等待秒数，默认 10；0 = 只做一次检查
    #[arg(long, value_name = "SEC", default_value_t = 10)]
    timeout: u64,

    /// 打印当前匹配集与是否已退出，不阻塞
    #[arg(long)]
    dry_run: bool,
}

struct Prepared {
    matcher: Matcher,
    guards: Guards,
    out: OutOpts,
    tree: bool,
    allow_empty: bool,
}

fn prepare(c: &CommonArgs) -> Result<Prepared> {
    if c.json && c.count {
        bail!("--json 与 --count 互斥");
    }
    let Some(raw) = c.match_re.as_deref() else {
        bail!("缺少 --match <RE>（或改用 --list-signals）");
    };

    let mut excludes = c.exclude_match.clone();
    if let Some(path) = &c.exclude_file {
        excludes.extend(read_exclude_file(path)?);
    }

    Ok(Prepared {
        matcher: Matcher::new(raw, c.match_field, c.unanchored, &excludes)?,
        guards: Guards::new(&c.exclude_pid, !c.no_protect_parent),
        out: OutOpts {
            json: c.json,
            count: c.count,
            verbose: c.verbose,
        },
        tree: c.tree,
        allow_empty: c.allow_empty,
    })
}

fn verbose_notes(p: &Prepared, items: &[proc::ProcInfo]) -> Vec<String> {
    let mut notes = Vec::new();
    if p.matcher.field == MatchField::Comm {
        let truncated = target::count_truncated_comm(items, &p.matcher);
        if truncated > 0 {
            notes.push(format!(
                "note: {truncated} 个命中的 comm 达到 15 字符，可能被内核截断（长名请用 --match-field cmdline）"
            ));
        }
    }
    if p.matcher.field == MatchField::Exe && items.is_empty() {
        notes.push(
            "note: exe 是内核实际映像；对 #!/bin/sh 脚本它指向解释器，匹配脚本路径请用 --match-field cmdline --unanchored"
                .to_string(),
        );
    }
    notes
}

fn do_kill(a: KillArgs) -> Result<i32> {
    if a.list_signals {
        for (name, need) in [
            ("TERM", false),
            ("KILL", false),
            ("INT", false),
            ("HUP", false),
            ("STOP", true),
            ("CONT", true),
        ] {
            println!(
                "{name}\t{}",
                if need {
                    "需 --allow-stop"
                } else {
                    "无需 --allow-stop"
                }
            );
        }
        return Ok(OK);
    }

    let p = prepare(&a.common)?;
    let sig = exec::parse_signal(&a.signal, a.allow_stop)?;
    let res = resolve(&p.matcher, p.tree, &p.guards)?;
    let zero = res.items.is_empty();
    let notes = verbose_notes(&p, &res.items);

    if a.dry_run {
        emit(&Report {
            items: &res.items,
            stats: &res.stats,
            opts: &p.out,
            count_value: res.items.len(),
            remaining: None,
            zero_match: zero,
            notes,
        });
        return Ok(if zero && !p.allow_empty { NO_MATCH } else { OK });
    }

    if zero {
        emit(&Report {
            items: &[],
            stats: &res.stats,
            opts: &p.out,
            count_value: 0,
            remaining: None,
            zero_match: true,
            notes,
        });
        return Ok(if p.allow_empty { OK } else { NO_MATCH });
    }

    let outcome = exec::run_kill(
        &p.matcher,
        p.tree,
        &p.guards,
        sig,
        Duration::from_secs(a.timeout),
        res.items.clone(),
    )?;

    emit(&Report {
        items: &res.items,
        stats: &res.stats,
        opts: &p.out,
        count_value: res.items.len(),
        remaining: None,
        zero_match: false,
        notes,
    });

    if !outcome.residual.is_empty() {
        report_residual(&outcome.residual);
        if p.out.verbose {
            eprintln!(
                "signalled={} escalated={} residual={}",
                outcome.signalled,
                outcome.escalated,
                outcome.residual.len()
            );
        }
        return Ok(FAIL);
    }
    if p.out.verbose {
        eprintln!("signalled={} escalated=0 residual=0", outcome.signalled);
    }
    Ok(OK)
}

fn do_alive(c: CommonArgs) -> Result<i32> {
    let p = prepare(&c)?;
    let res = resolve(&p.matcher, p.tree, &p.guards)?;
    let zero = res.items.is_empty();
    emit(&Report {
        items: &res.items,
        stats: &res.stats,
        opts: &p.out,
        count_value: res.items.len(),
        remaining: None,
        zero_match: zero,
        notes: verbose_notes(&p, &res.items),
    });
    // alive 的零匹配是"不存在"，语义为 1 而非 3（§9 表）
    Ok(if zero { FAIL } else { OK })
}

fn do_list(c: CommonArgs) -> Result<i32> {
    let p = prepare(&c)?;
    let res = resolve(&p.matcher, p.tree, &p.guards)?;
    let zero = res.items.is_empty();
    emit(&Report {
        items: &res.items,
        stats: &res.stats,
        opts: &p.out,
        count_value: res.items.len(),
        remaining: None,
        zero_match: zero,
        notes: verbose_notes(&p, &res.items),
    });
    // 零匹配可见：list 也遵守 3，否则脚本无法用退出码断言"无残留"
    Ok(if zero && !p.allow_empty { NO_MATCH } else { OK })
}

fn do_wait(a: WaitArgs) -> Result<i32> {
    let p = prepare(&a.common)?;
    let res = resolve(&p.matcher, p.tree, &p.guards)?;
    let zero = res.items.is_empty();
    let notes = verbose_notes(&p, &res.items);

    if a.dry_run {
        let mut notes = notes;
        notes.push(format!(
            "dry-run: {} 个匹配进程{}",
            res.items.len(),
            if zero {
                "（已退出）"
            } else {
                "（仍存活）"
            }
        ));
        emit(&Report {
            items: &res.items,
            stats: &res.stats,
            opts: &p.out,
            count_value: res.items.len(),
            remaining: Some(res.items.len()),
            zero_match: zero,
            notes,
        });
        return Ok(if zero {
            if p.allow_empty {
                OK
            } else {
                NO_MATCH
            }
        } else {
            FAIL
        });
    }

    if zero {
        emit(&Report {
            items: &[],
            stats: &res.stats,
            opts: &p.out,
            count_value: 0,
            remaining: Some(0),
            zero_match: true,
            notes,
        });
        return Ok(if p.allow_empty { OK } else { NO_MATCH });
    }

    let residual = exec::run_wait(
        &p.matcher,
        p.tree,
        &p.guards,
        Duration::from_secs(a.timeout),
        res.items.clone(),
    )?;

    emit(&Report {
        items: &residual,
        stats: &res.stats,
        opts: &p.out,
        count_value: residual.len(),
        remaining: Some(residual.len()),
        zero_match: false,
        notes,
    });

    Ok(if residual.is_empty() { OK } else { FAIL })
}

fn run() -> Result<i32> {
    let cli = Cli::parse();
    match cli.cmd {
        Cmd::Kill(a) => do_kill(a),
        Cmd::Alive(c) => do_alive(c),
        Cmd::List(c) => do_list(c),
        Cmd::Wait(a) => do_wait(a),
    }
}

fn main() {
    let code = match run() {
        Ok(c) => c,
        Err(e) => {
            eprintln!("prokmg: {e:#}");
            BAD_ARGS
        }
    };
    std::process::exit(code);
}
