//! 目标集解析 —— 唯一入口（§6.1）。
//!
//! 扫描 → 匹配 → 树展开 → 护栏 → 返回 (目标集, 统计)。
//! 零匹配语义**不在本模块决定**，由各子命令映射到退出码，避免入口耦合退出码。
//!
//! 树展开与护栏过滤被拆成纯函数，可以在不依赖 `/proc` 的情况下断言
//! PPID 回环与僵尸剔除（§十一 单测行）。

use anyhow::Result;
use std::collections::{HashMap, HashSet, VecDeque};

use crate::matcher::{MatchField, Matcher};
use crate::proc::{self, ProcInfo, ProcKey};

#[derive(Clone, Copy, Debug, Default)]
pub struct ScanStats {
    pub scanned: usize,
    pub unreadable: usize,
    pub matched: usize,
}

pub struct Guards {
    pub exclude_pids: HashSet<u32>,
    pub protect_parent: bool,
    /// PID 1 与自身永远受保护，不提供关闭开关。
    pub self_pid: u32,
    pub parent_pid: u32,
}

impl Guards {
    pub fn new(exclude_pids: &[u32], protect_parent: bool) -> Self {
        Self {
            exclude_pids: exclude_pids.iter().copied().collect(),
            protect_parent,
            self_pid: std::process::id(),
            parent_pid: proc::parent_pid(),
        }
    }

    /// 测试用：显式指定自身/父进程，避免依赖真实进程关系。
    #[cfg(test)]
    fn pinned(self_pid: u32, parent_pid: u32, exclude: &[u32]) -> Self {
        Self {
            exclude_pids: exclude.iter().copied().collect(),
            protect_parent: true,
            self_pid,
            parent_pid,
        }
    }

    pub fn blocks(&self, pid: u32) -> bool {
        if pid == 1 || pid == self.self_pid {
            return true;
        }
        if self.protect_parent && pid == self.parent_pid {
            return true;
        }
        self.exclude_pids.contains(&pid)
    }
}

/// 命中集：返回命中的下标，以及 `exe` 不可读而被跳过的数量。
pub fn hit_indices(procs: &[ProcInfo], matcher: &Matcher) -> (Vec<usize>, usize) {
    let mut hits = Vec::new();
    let mut unreadable = 0usize;
    for (i, p) in procs.iter().enumerate() {
        match matcher.matches(p) {
            Some(true) => hits.push(i),
            Some(false) => {}
            None => {
                // exe 不可读：计 unreadable，不参与匹配（不静默当空串）
                debug_assert_eq!(matcher.field, MatchField::Exe);
                unreadable += 1;
            }
        }
    }
    (hits, unreadable)
}

/// 以 `roots` 为根 BFS 全部后代；`visited` 防 PPID 回环，僵尸剔除。
pub fn expand_tree(procs: &[ProcInfo], roots: &[usize]) -> HashSet<ProcKey> {
    let mut children: HashMap<u32, Vec<usize>> = HashMap::new();
    for (i, p) in procs.iter().enumerate() {
        children.entry(p.ppid).or_default().push(i);
    }

    let mut selected = HashSet::new();
    let mut visited: HashSet<u32> = HashSet::new();
    let mut queue: VecDeque<usize> = roots.iter().copied().collect();
    while let Some(i) = queue.pop_front() {
        let p = &procs[i];
        if !visited.insert(p.key.pid) {
            continue; // PPID 成环时不死循环
        }
        if p.state == 'Z' {
            continue; // 僵尸不入目标集
        }
        selected.insert(p.key);
        if let Some(kids) = children.get(&p.key.pid) {
            queue.extend(kids.iter().copied());
        }
    }
    selected
}

/// 护栏过滤 + 按 pid 排序，输出稳定顺序便于 diff 与脚本断言。
pub fn apply_guards(
    procs: Vec<ProcInfo>,
    selected: &HashSet<ProcKey>,
    guards: &Guards,
) -> Vec<ProcInfo> {
    let mut items: Vec<ProcInfo> = procs
        .into_iter()
        .filter(|p| selected.contains(&p.key) && !guards.blocks(p.key.pid))
        .collect();
    items.sort_by_key(|p| p.key.pid);
    items
}

pub struct Resolution {
    pub items: Vec<ProcInfo>,
    pub stats: ScanStats,
}

/// 解析目标集。`/proc` 本身不可读直接报错（→ 退出 2）。
pub fn resolve(matcher: &Matcher, tree: bool, guards: &Guards) -> Result<Resolution> {
    let scan = proc::scan()?;
    let (hits, exe_unreadable) = hit_indices(&scan.procs, matcher);

    let selected = if tree {
        expand_tree(&scan.procs, &hits)
    } else {
        hits.iter().map(|&i| scan.procs[i].key).collect()
    };

    let items = apply_guards(scan.procs, &selected, guards);
    let stats = ScanStats {
        scanned: scan.scanned,
        unreadable: scan.unreadable + exe_unreadable,
        matched: items.len(),
    };
    Ok(Resolution { items, stats })
}

/// 供 `--verbose` 输出：命中项里 comm 达到截断长度的数量。
pub fn count_truncated_comm(items: &[ProcInfo], matcher: &Matcher) -> usize {
    items
        .iter()
        .filter(|p| matcher.comm_truncation_hint(p))
        .count()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn p(pid: u32, ppid: u32, comm: &str, state: char) -> ProcInfo {
        ProcInfo {
            key: ProcKey {
                pid,
                starttime: 1000 + pid as u64,
            },
            cmdline: format!("{comm} --flag"),
            comm: comm.to_string(),
            exe: Some(format!("/usr/bin/{comm}")),
            state,
            ppid,
        }
    }

    #[test]
    fn tree_includes_descendants() {
        let procs = vec![
            p(10, 1, "root", 'S'),
            p(11, 10, "kid", 'S'),
            p(12, 11, "grandkid", 'S'),
            p(20, 1, "other", 'S'),
        ];
        let sel = expand_tree(&procs, &[0]);
        let mut pids: Vec<u32> = sel.iter().map(|k| k.pid).collect();
        pids.sort();
        assert_eq!(pids, vec![10, 11, 12], "根 + 两层后代，不含无关进程");
    }

    /// §十一「树遍历 PPID 环 → 不死循环」
    #[test]
    fn tree_survives_ppid_cycle() {
        let procs = vec![p(2, 3, "a", 'S'), p(3, 2, "b", 'S')];
        assert_eq!(
            expand_tree(&procs, &[0]).len(),
            2,
            "环内两个进程都纳入且能终止"
        );
        assert_eq!(
            expand_tree(&procs, &[1]).len(),
            2,
            "从环的另一端进入同样终止"
        );
    }

    /// §十一「僵尸 state='Z' → 不入目标集」
    #[test]
    fn tree_excludes_zombies() {
        let procs = vec![p(10, 1, "root", 'S'), p(11, 10, "dead", 'Z')];
        let sel = expand_tree(&procs, &[0]);
        assert_eq!(sel.len(), 1, "僵尸不得进入目标集");
        assert!(sel.iter().all(|k| k.pid == 10));
    }

    #[test]
    fn non_tree_selection_keeps_only_hits() {
        let procs = vec![p(10, 1, "root", 'S'), p(11, 10, "kid", 'S')];
        let m = Matcher::new("^root", MatchField::Cmdline, false, &[]).unwrap();
        let (hits, unreadable) = hit_indices(&procs, &m);
        assert_eq!(hits, vec![0]);
        assert_eq!(unreadable, 0);
    }

    #[test]
    fn guards_block_pid1_self_parent_and_excludes() {
        let g = Guards::pinned(500, 400, &[700, 800]);
        assert!(g.blocks(1), "PID 1 永远保护");
        assert!(g.blocks(500), "自身永远保护");
        assert!(g.blocks(400), "父进程默认保护");
        assert!(g.blocks(700), "--exclude-pid");
        assert!(!g.blocks(1234));
    }

    #[test]
    fn guards_can_disable_parent_protection() {
        let mut g = Guards::pinned(500, 400, &[]);
        g.protect_parent = false;
        assert!(!g.blocks(400));
    }

    #[test]
    fn apply_guards_filters_and_sorts() {
        let procs = vec![p(30, 1, "c", 'S'), p(10, 1, "a", 'S'), p(20, 1, "b", 'S')];
        let sel: HashSet<ProcKey> = procs.iter().map(|x| x.key).collect();
        let g = Guards::pinned(999, 998, &[20]);
        let out = apply_guards(procs, &sel, &g);
        let pids: Vec<u32> = out.iter().map(|x| x.key.pid).collect();
        assert_eq!(pids, vec![10, 30], "排除 20 且按 pid 升序");
    }

    #[test]
    fn exe_unreadable_counts_once() {
        let mut a = p(10, 1, "a", 'S');
        a.exe = None;
        let procs = vec![a, p(11, 1, "b", 'S')];
        let m = Matcher::new(".*", MatchField::Exe, true, &[]).unwrap();
        let (hits, unreadable) = hit_indices(&procs, &m);
        assert_eq!(hits.len(), 1);
        assert_eq!(unreadable, 1);
    }
}
