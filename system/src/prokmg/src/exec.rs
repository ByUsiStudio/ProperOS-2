//! 执行器：kill（校验→信号→重扫→升级）与 wait（只读轮询）。

use anyhow::{bail, Result};
use nix::sys::signal::{kill, Signal};
use nix::unistd::Pid;
use std::collections::HashSet;
use std::time::{Duration, Instant};

use crate::matcher::Matcher;
use crate::proc::{read_stat, ProcInfo, ProcKey};
use crate::target::{self, Guards};

pub const POLL: Duration = Duration::from_millis(200);

/// 信号白名单；STOP/CONT 必须显式 `--allow-stop`（§7.4）。
pub fn parse_signal(raw: &str, allow_stop: bool) -> Result<Signal> {
    let up = raw.trim().to_ascii_uppercase();
    let name = up.strip_prefix("SIG").unwrap_or(&up);
    match name {
        "TERM" => Ok(Signal::SIGTERM),
        "KILL" => Ok(Signal::SIGKILL),
        "INT" => Ok(Signal::SIGINT),
        "HUP" => Ok(Signal::SIGHUP),
        "STOP" if allow_stop => Ok(Signal::SIGSTOP),
        "CONT" if allow_stop => Ok(Signal::SIGCONT),
        "STOP" | "CONT" => bail!("--signal {name} 需同时传 --allow-stop"),
        _ => bail!("不支持的信号: {raw}（支持 TERM/KILL/INT/HUP，STOP/CONT 需 --allow-stop）"),
    }
}

/// 校验 starttime 后再发信号：PID 已被复用或进程已死则放弃（§7.3）。
pub fn send_if_match(key: ProcKey, sig: Signal) -> bool {
    match read_stat(key.pid) {
        Some((_, _, st)) if st == key.starttime => kill(Pid::from_raw(key.pid as i32), sig).is_ok(),
        _ => false,
    }
}

pub struct KillOutcome {
    pub signalled: usize,
    pub escalated: usize,
    pub residual: Vec<ProcInfo>,
}

/// kill 主流程（§6.2）。`initial` 为调用方已解析出的目标集，避免重复扫描。
pub fn run_kill(
    matcher: &Matcher,
    tree: bool,
    guards: &Guards,
    sig: Signal,
    timeout: Duration,
    initial: Vec<ProcInfo>,
) -> Result<KillOutcome> {
    let mut sent: HashSet<ProcKey> = HashSet::new();
    let mut signalled = 0usize;

    // 第一轮：对命中集发送首选信号
    for p in &initial {
        if sent.insert(p.key) && send_if_match(p.key, sig) {
            signalled += 1;
        }
    }

    // --timeout 0：发信号即返回，绝不进入会升级 KILL 的轮询
    if timeout.is_zero() {
        let residual = target::resolve(matcher, tree, guards)?.items;
        return Ok(KillOutcome {
            signalled,
            escalated: 0,
            residual,
        });
    }

    // 轮询：重扫捕获 fork 逃逸，只对新出现的 key 发信号（sent 集合防重复打扰）
    let start = Instant::now();
    let mut current = initial;
    while start.elapsed() < timeout {
        let remaining = timeout.saturating_sub(start.elapsed());
        std::thread::sleep(POLL.min(remaining));
        current = target::resolve(matcher, tree, guards)?.items;
        if current.is_empty() {
            return Ok(KillOutcome {
                signalled,
                escalated: 0,
                residual: Vec::new(),
            });
        }
        for p in &current {
            if !sent.contains(&p.key) && sent.insert(p.key) && send_if_match(p.key, sig) {
                signalled += 1;
            }
        }
    }

    // 超时仍有存活：对残留项升级 KILL。首选信号已是 KILL 时不重复发送。
    let mut escalated = 0usize;
    if sig != Signal::SIGKILL {
        let mut kill_sent: HashSet<ProcKey> = HashSet::new();
        for p in &current {
            if kill_sent.insert(p.key) && send_if_match(p.key, Signal::SIGKILL) {
                escalated += 1;
            }
        }
    }

    let residual = target::resolve(matcher, tree, guards)?.items;
    Ok(KillOutcome {
        signalled,
        escalated,
        residual,
    })
}

/// wait 主流程（§6.5）：只读轮询，不发任何信号。返回最终仍存活的目标集。
pub fn run_wait(
    matcher: &Matcher,
    tree: bool,
    guards: &Guards,
    timeout: Duration,
    initial: Vec<ProcInfo>,
) -> Result<Vec<ProcInfo>> {
    if initial.is_empty() {
        return Ok(Vec::new());
    }
    if timeout.is_zero() {
        // 只做一次检查
        return Ok(initial);
    }

    let start = Instant::now();
    let mut current = initial;
    while start.elapsed() < timeout {
        let remaining = timeout.saturating_sub(start.elapsed());
        std::thread::sleep(POLL.min(remaining));
        current = target::resolve(matcher, tree, guards)?.items;
        if current.is_empty() {
            return Ok(Vec::new());
        }
    }
    Ok(current)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stop_requires_allow_stop() {
        assert!(parse_signal("STOP", false).is_err());
        assert!(parse_signal("CONT", false).is_err());
        assert!(parse_signal("STOP", true).is_ok());
        assert!(parse_signal("CONT", true).is_ok());
    }

    #[test]
    fn known_signals_ok() {
        for s in ["TERM", "KILL", "INT", "HUP", "term", "SIGTERM"] {
            assert!(parse_signal(s, false).is_ok(), "{s} 应被接受");
        }
    }

    #[test]
    fn unknown_signal_rejected() {
        assert!(parse_signal("USR1", false).is_err());
        assert!(parse_signal("9", false).is_err());
    }

    #[test]
    fn send_with_stale_starttime_is_noop() {
        let key = ProcKey {
            pid: std::process::id(),
            starttime: 1, // 必然与真实 starttime 不符
        };
        assert!(!send_if_match(key, Signal::SIGCONT), "过期 key 不得发信号");
    }
}
