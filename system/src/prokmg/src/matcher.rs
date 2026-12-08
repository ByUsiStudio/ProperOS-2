//! 匹配引擎：正则编译（默认锚定）+ 按字段取值。

use anyhow::{bail, Context, Result};
use clap::ValueEnum;
use regex::Regex;
use std::path::Path;

use crate::proc::ProcInfo;

#[derive(Clone, Copy, PartialEq, Eq, Debug, ValueEnum)]
pub enum MatchField {
    /// /proc/<pid>/cmdline，NUL→空格整串。脚本进程的 argv[0] 是解释器，脚本路径在 argv[1]。
    Cmdline,
    /// /proc/<pid>/comm，内核截断至 15 字符；脚本进程的 comm 是脚本名。
    Comm,
    /// /proc/<pid>/exe，内核实际映像；对 #!/bin/sh 脚本指向解释器（只对 ELF 有效）。
    Exe,
}

pub struct Matcher {
    pub re: Regex,
    pub field: MatchField,
    /// 排除规则与目标使用同一字段（§五）。
    pub excludes: Vec<Regex>,
}

/// 编译单条正则：默认锚定到开头（`^(?:<re>)`），`--unanchored` 关闭。
///
/// 只锚定开头不锚定结尾：调用方若要整串相等需自己写 `$`。
pub fn compile(raw: &str, unanchored: bool) -> Result<Regex> {
    let pat = if unanchored {
        raw.to_string()
    } else {
        format!("^(?:{raw})")
    };
    Regex::new(&pat).with_context(|| format!("正则非法: {raw}"))
}

/// 读 `--exclude-file`：一行一条，跳过空行与 `#` 注释；任一非法即整体失败（退出 2）。
pub fn read_exclude_file(path: &Path) -> Result<Vec<String>> {
    let text = std::fs::read_to_string(path)
        .with_context(|| format!("--exclude-file 不可读: {}", path.display()))?;
    let mut out = Vec::new();
    for (idx, line) in text.lines().enumerate() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        if let Err(e) = Regex::new(line) {
            bail!(
                "--exclude-file {} 第 {} 行正则非法: {e}",
                path.display(),
                idx + 1
            );
        }
        out.push(line.to_string());
    }
    Ok(out)
}

impl Matcher {
    pub fn new(
        raw: &str,
        field: MatchField,
        unanchored: bool,
        exclude_patterns: &[String],
    ) -> Result<Self> {
        let re = compile(raw, unanchored)?;
        let mut excludes = Vec::with_capacity(exclude_patterns.len());
        for p in exclude_patterns {
            excludes.push(compile(p, unanchored)?);
        }
        Ok(Self {
            re,
            field,
            excludes,
        })
    }

    /// 目标字段是否命中。
    ///
    /// `exe` 字段不可读时返回 `None`，由调用方计入 unreadable 并跳过，
    /// 绝不静默当作空串参与匹配。
    pub fn matches(&self, info: &ProcInfo) -> Option<bool> {
        let v = field_value(info, self.field)?;
        if !self.re.is_match(v) {
            return Some(false);
        }
        Some(!self.excludes.iter().any(|e| e.is_match(v)))
    }

    /// comm 是否被内核截断（15 字符），供 `--verbose` 提示。
    pub fn comm_truncation_hint(&self, info: &ProcInfo) -> bool {
        self.field == MatchField::Comm && info.comm.len() >= 15
    }
}

pub fn field_value(info: &ProcInfo, field: MatchField) -> Option<&str> {
    match field {
        MatchField::Cmdline => Some(&info.cmdline),
        MatchField::Comm => Some(&info.comm),
        MatchField::Exe => info.exe.as_deref(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::proc::ProcKey;

    fn info(cmdline: &str, comm: &str, exe: Option<&str>) -> ProcInfo {
        ProcInfo {
            key: ProcKey {
                pid: 1,
                starttime: 1,
            },
            cmdline: cmdline.to_string(),
            comm: comm.to_string(),
            exe: exe.map(str::to_string),
            state: 'S',
            ppid: 0,
        }
    }

    #[test]
    fn default_anchors_to_start() {
        let m = Matcher::new("/usr/bin/kwin_wayland", MatchField::Cmdline, false, &[]).unwrap();
        let p = info("/usr/bin/kwin_wayland --x", "kwin_wayland", None);
        assert_eq!(m.matches(&p), Some(true));
    }

    #[test]
    fn anchored_misses_mid_string() {
        // 脚本启动器的真实 cmdline：`/bin/sh /usr/bin/startplasmamobile`
        let m = Matcher::new(
            "/usr/bin/startplasmamobile",
            MatchField::Cmdline,
            false,
            &[],
        )
        .unwrap();
        let p = info(
            "/bin/sh /usr/bin/startplasmamobile",
            "startplasmamobi",
            None,
        );
        assert_eq!(m.matches(&p), Some(false), "锚定下脚本路径不在开头");
    }

    #[test]
    fn unanchored_hits_script_launcher() {
        let m = Matcher::new("/usr/bin/startplasmamobile", MatchField::Cmdline, true, &[]).unwrap();
        let p = info(
            "/bin/sh /usr/bin/startplasmamobile",
            "startplasmamobi",
            None,
        );
        assert_eq!(m.matches(&p), Some(true));
    }

    #[test]
    fn exe_unreadable_is_none_not_empty() {
        let m = Matcher::new(".*", MatchField::Exe, false, &[]).unwrap();
        let p = info("x", "x", None);
        assert_eq!(m.matches(&p), None);
    }

    #[test]
    fn exe_keeps_deleted_suffix() {
        let m = Matcher::new(r"^/usr/bin/foo \(deleted\)$", MatchField::Exe, true, &[]).unwrap();
        let p = info("foo", "foo", Some("/usr/bin/foo (deleted)"));
        assert_eq!(m.matches(&p), Some(true));
    }

    #[test]
    fn excludes_apply_same_field() {
        let m = Matcher::new(
            "startplasma",
            MatchField::Cmdline,
            true,
            &["--type=renderer".to_string()],
        )
        .unwrap();
        let hit = info("/usr/bin/startplasma-wayland", "startplasma-way", None);
        assert_eq!(m.matches(&hit), Some(true));
        let skipped = info("startplasma --type=renderer", "x", None);
        assert_eq!(m.matches(&skipped), Some(false));
    }

    #[test]
    fn illegal_regex_is_error() {
        assert!(compile("([", false).is_err());
    }

    #[test]
    fn exclude_file_skips_blank_and_comment() {
        let dir = std::env::temp_dir().join("prokmg-test-exclude");
        let _ = std::fs::create_dir_all(&dir);
        let f = dir.join("ok.re");
        std::fs::write(&f, "# comment\n\n^/usr/bin/kwin_wayland$\n").unwrap();
        let got = read_exclude_file(&f).unwrap();
        assert_eq!(got, vec!["^/usr/bin/kwin_wayland$".to_string()]);
    }

    #[test]
    fn exclude_file_illegal_regex_is_error() {
        let dir = std::env::temp_dir().join("prokmg-test-exclude");
        let _ = std::fs::create_dir_all(&dir);
        let f = dir.join("bad.re");
        std::fs::write(&f, "([\n").unwrap();
        assert!(read_exclude_file(&f).is_err());
    }

    #[test]
    fn exclude_file_missing_is_error() {
        assert!(read_exclude_file(Path::new("/nonexistent/prokmg.re")).is_err());
    }
}
