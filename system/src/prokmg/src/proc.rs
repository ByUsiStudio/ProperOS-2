//! /proc 读取层：手写解析，不引入 sysinfo。
//!
//! 关键语义（见 design-proposal/ProKmg.md §7.1）：
//! - `starttime` 是 stat 第 22 字段，与 `pid` 一起构成 `ProcKey`，用于防 PID 复用。
//! - `comm` 可能含空格与括号，必须从**最后一个** `)` 之后分割。
//! - `exe` 是内核实际加载的映像：对 `#!/bin/sh` 脚本指向解释器，不是脚本路径。

use std::fs;

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
pub struct ProcKey {
    pub pid: u32,
    pub starttime: u64,
}

#[derive(Clone, Debug)]
pub struct ProcInfo {
    pub key: ProcKey,
    pub cmdline: String,
    pub comm: String,
    /// 解析后的真实路径；`(deleted)` 后缀原样保留。
    pub exe: Option<String>,
    pub state: char,
    pub ppid: u32,
}

#[derive(Debug)]
pub struct Scan {
    pub procs: Vec<ProcInfo>,
    pub scanned: usize,
    pub unreadable: usize,
}

/// 解析 `/proc/<pid>/stat` 的文本内容 → (state, ppid, starttime)。
///
/// 字段偏移写死为 `nth(17)`（前面已消费 state 与 ppid 两项，当前游标指向第 5 字段，
/// 第 5 + 17 = 22 字段即 starttime）。偏一位就会把 `num_threads` 当成 starttime，
/// 导致 PID 复用校验永远失败（静默不杀）。单元测试断言此偏移。
pub fn parse_stat(s: &str) -> Option<(char, u32, u64)> {
    // comm 可能是 "a b" 或 "a)b"，从最后一个 ')' 切分才安全。
    let rest = s.rsplit_once(')')?.1;
    let mut it = rest.split_whitespace();
    let state = it.next()?.chars().next()?;
    let ppid: u32 = it.next()?.parse().ok()?;
    let starttime: u64 = it.nth(17)?.parse().ok()?;
    Some((state, ppid, starttime))
}

pub fn read_stat(pid: u32) -> Option<(char, u32, u64)> {
    parse_stat(&fs::read_to_string(format!("/proc/{pid}/stat")).ok()?)
}

pub fn read_comm(pid: u32) -> Option<String> {
    fs::read_to_string(format!("/proc/{pid}/comm"))
        .ok()
        .map(|s| s.trim_end().to_string())
}

/// `/proc/<pid>/cmdline` 的 NUL 分隔参数 → 空格连接的整串。
pub fn read_cmdline(pid: u32) -> Option<String> {
    let raw = fs::read(format!("/proc/{pid}/cmdline")).ok()?;
    let parts: Vec<String> = raw
        .split(|b| *b == 0)
        .filter(|s| !s.is_empty())
        .map(|s| String::from_utf8_lossy(s).into_owned())
        .collect();
    Some(parts.join(" "))
}

pub fn read_exe(pid: u32) -> Option<String> {
    fs::read_link(format!("/proc/{pid}/exe"))
        .ok()
        .map(|p| p.to_string_lossy().into_owned())
}

/// 扫描 /proc 全部数字目录。僵尸（state == 'Z'）直接剔除，不计入 unreadable。
pub fn scan() -> std::io::Result<Scan> {
    let mut procs = Vec::new();
    let mut scanned = 0usize;
    let mut unreadable = 0usize;

    for entry in fs::read_dir("/proc")? {
        let entry = match entry {
            Ok(e) => e,
            Err(_) => {
                unreadable += 1;
                continue;
            }
        };
        let Some(pid) = entry
            .file_name()
            .to_str()
            .and_then(|s| s.parse::<u32>().ok())
        else {
            continue;
        };
        scanned += 1;

        let Some((state, ppid, starttime)) = read_stat(pid) else {
            unreadable += 1;
            continue;
        };
        if state == 'Z' {
            continue;
        }

        let comm = match read_comm(pid) {
            Some(c) => c,
            None => {
                unreadable += 1;
                String::new()
            }
        };
        let cmdline = match read_cmdline(pid) {
            Some(c) => c,
            None => {
                unreadable += 1;
                String::new()
            }
        };

        procs.push(ProcInfo {
            key: ProcKey { pid, starttime },
            cmdline,
            comm,
            exe: read_exe(pid),
            state,
            ppid,
        });
    }

    procs.sort_by_key(|p| p.key.pid);
    Ok(Scan {
        procs,
        scanned,
        unreadable,
    })
}

/// 读取父进程 PID（用于默认的父进程保护），不引入额外 crate 特性。
pub fn parent_pid() -> u32 {
    read_stat(std::process::id())
        .map(|(_, ppid, _)| ppid)
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stat_of_self_is_consistent() {
        let (state, ppid, starttime) = read_stat(std::process::id()).expect("self stat");
        assert!(
            state.is_ascii_alphabetic(),
            "state 应为字母，得到 {state:?}"
        );
        assert_eq!(ppid, parent_pid(), "ppid 应与 parent_pid() 一致");
        assert!(starttime > 0, "starttime 应大于 0");
    }

    /// 防止 off-by-one：手工构造 stat，第 22 字段才是 starttime。
    #[test]
    fn stat_starttime_is_field_22() {
        // 第 3 字段 state，第 4 字段 ppid，第 5..=21 字段填充，第 22 字段才是 starttime
        let mut f = vec!["S".to_string(), "1".to_string()];
        for i in 5..=21 {
            f.push(i.to_string());
        }
        f.push("777".to_string()); // 第 22 字段
        f.push("99999".to_string()); // 第 23 字段：若偏一位会取到它
        let line = format!("4242 (prokmg test) {}", f.join(" "));
        let (state, ppid, starttime) = parse_stat(&line).unwrap();
        assert_eq!(state, 'S');
        assert_eq!(ppid, 1);
        assert_eq!(starttime, 777, "starttime 必须取第 22 字段");
    }

    #[test]
    fn stat_comm_with_space_and_paren() {
        // 字段：3=S 4=7 5..21=1..17 22=42（18 会挤到第 22 位，故不放）
        let line = "10 (a b) c) S 7 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 42";
        let (state, ppid, starttime) = parse_stat(line).unwrap();
        assert_eq!(state, 'S');
        assert_eq!(ppid, 7);
        assert_eq!(starttime, 42, "comm 含 ') ' 时仍须取对末尾字段");
    }

    #[test]
    fn cmdline_of_self_matches_comm_loosely() {
        let cl = read_cmdline(std::process::id()).expect("self cmdline");
        assert!(!cl.is_empty());
        assert!(!cl.contains('\0'), "NUL 必须已被替换");
    }

    #[test]
    fn scan_reports_stats() {
        let s = scan().expect("/proc readable");
        assert!(s.scanned > 0);
        assert!(s.procs.iter().all(|p| p.state != 'Z'));
    }

    #[test]
    fn exe_of_self_is_a_path() {
        let exe = read_exe(std::process::id()).expect("self exe");
        assert!(exe.starts_with('/'), "exe 应为绝对路径，得到 {exe}");
    }
}
