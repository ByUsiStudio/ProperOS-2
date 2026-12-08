//! 输出层：stdout 只放数据，stderr 只放诊断/统计（§八.11）。

use serde::Serialize;

use crate::proc::ProcInfo;
use crate::target::ScanStats;

#[derive(Clone, Copy, Debug, Default)]
pub struct OutOpts {
    pub json: bool,
    pub count: bool,
    pub verbose: bool,
}

#[derive(Serialize)]
struct JsonProc<'a> {
    pid: u32,
    starttime: u64,
    ppid: u32,
    state: String,
    comm: &'a str,
    cmdline: &'a str,
    exe: Option<&'a str>,
}

#[derive(Serialize)]
struct JsonStats {
    scanned: usize,
    unreadable: usize,
    matched: usize,
}

#[derive(Serialize)]
struct JsonOut<'a> {
    /// schema 版本号，便于未来演进（§十四 开放问题已决：加）。
    schema: u32,
    matched: Vec<JsonProc<'a>>,
    count: usize,
    stats: JsonStats,
    zero_match: bool,
    /// 仅 `wait` 输出，其余子命令为 null。
    remaining: Option<usize>,
}

pub struct Report<'a> {
    pub items: &'a [ProcInfo],
    pub stats: &'a ScanStats,
    pub opts: &'a OutOpts,
    /// `--count` 要打印的值（wait 用最后剩余数，其余用目标集大小）。
    pub count_value: usize,
    pub remaining: Option<usize>,
    pub zero_match: bool,
    /// 追加到 stderr 的诊断行（如 comm 截断提示）。
    pub notes: Vec<String>,
}

pub fn emit(r: &Report<'_>) {
    if r.opts.count {
        println!("{}", r.count_value);
    } else if r.opts.json {
        let out = JsonOut {
            schema: 1,
            matched: r
                .items
                .iter()
                .map(|p| JsonProc {
                    pid: p.key.pid,
                    starttime: p.key.starttime,
                    ppid: p.ppid,
                    state: p.state.to_string(),
                    comm: &p.comm,
                    cmdline: &p.cmdline,
                    exe: p.exe.as_deref(),
                })
                .collect(),
            count: r.items.len(),
            stats: JsonStats {
                scanned: r.stats.scanned,
                unreadable: r.stats.unreadable,
                matched: r.stats.matched,
            },
            zero_match: r.zero_match,
            remaining: r.remaining,
        };
        match serde_json::to_string(&out) {
            Ok(s) => println!("{s}"),
            Err(e) => eprintln!("prokmg: JSON 序列化失败: {e}"),
        }
    } else {
        for p in r.items {
            let shown = if p.cmdline.is_empty() {
                format!("[{}]", p.comm)
            } else {
                p.cmdline.clone()
            };
            println!("{}\t{}", p.key.pid, shown);
        }
    }

    if r.opts.verbose {
        eprintln!(
            "scanned={} unreadable={} matched={}",
            r.stats.scanned, r.stats.unreadable, r.stats.matched
        );
        for n in &r.notes {
            eprintln!("{n}");
        }
    }
}

/// 残留进程打印到 stderr（诊断通道），不污染 `--json` / `--count` 的 stdout。
pub fn report_residual(items: &[ProcInfo]) {
    for p in items {
        eprintln!(
            "residual: pid={} state={} {}",
            p.key.pid, p.state, p.cmdline
        );
    }
}
