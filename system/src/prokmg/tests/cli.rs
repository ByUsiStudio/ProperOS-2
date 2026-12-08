//! CLI 集成测试：退出码语义、字段分流、timeout 0 不升级、tree、输出通道分离。
//!
//! 被测二进制通过 `CARGO_BIN_EXE_prokmg` 定位；子进程一律 Stdio::null()，
//! 避免游离进程继承测试进程的 stdout 句柄导致 CI 管道不退出。

use std::fs;
use std::path::PathBuf;
use std::process::{Child, Command, Output, Stdio};
use std::thread::sleep;
use std::time::{Duration, Instant};

const BIN: &str = env!("CARGO_BIN_EXE_prokmg");

fn run(args: &[&str]) -> Output {
    Command::new(BIN).args(args).output().expect("spawn prokmg")
}

fn code(o: &Output) -> i32 {
    o.status.code().unwrap_or(-1)
}

fn stdout(o: &Output) -> String {
    String::from_utf8_lossy(&o.stdout).into_owned()
}

fn stderr(o: &Output) -> String {
    String::from_utf8_lossy(&o.stderr).into_owned()
}

/// 子进程守卫：测试结束时兜底清理（断言失败 panic 时同样生效）。
struct Guard(Child);

impl Drop for Guard {
    fn drop(&mut self) {
        let pid = self.0.id() as i32;
        let _ = self.0.kill();
        let _ = self.0.wait();
        let _ = Command::new("kill").args(["-9", &pid.to_string()]).output();
    }
}

fn spawn(cmd: &mut Command) -> Guard {
    cmd.stdout(Stdio::null()).stderr(Stdio::null());
    Guard(cmd.spawn().expect("spawn child"))
}

fn sleep_proc(secs: &str) -> Guard {
    spawn(Command::new("sleep").arg(secs))
}

fn state_of(pid: u32) -> Option<char> {
    let s = fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    let rest = s.rsplit_once(')')?.1;
    rest.split_whitespace().next()?.chars().next()
}

fn tmp_script(name: &str, body: &str) -> PathBuf {
    let p = std::env::temp_dir().join(name);
    fs::write(&p, body).unwrap();
    let _ = Command::new("chmod")
        .args(["+x", p.to_str().unwrap()])
        .output();
    p
}

/// 等进程消失，最多 3 秒（避免固定 sleep 造成的不稳定）。
fn wait_gone(pid: u32) -> bool {
    let deadline = Instant::now() + Duration::from_secs(3);
    while Instant::now() < deadline {
        match state_of(pid) {
            None => return true,
            Some('Z') => return true,
            _ => sleep(Duration::from_millis(50)),
        }
    }
    false
}

// ---------- 退出码与参数校验 ----------

#[test]
fn zero_match_exits_3() {
    let o = run(&["list", "--match", "prokmg-no-such-proc-xyz"]);
    assert_eq!(code(&o), 3, "stderr={}", stderr(&o));
    assert_eq!(stdout(&o).trim(), "");
}

#[test]
fn zero_match_allow_empty_exits_0() {
    let o = run(&[
        "list",
        "--match",
        "prokmg-no-such-proc-xyz",
        "--allow-empty",
    ]);
    assert_eq!(code(&o), 0);
}

#[test]
fn json_and_count_are_mutually_exclusive() {
    let o = run(&["list", "--match", "x", "--json", "--count"]);
    assert_eq!(code(&o), 2, "--json 与 --count 同给必须退出 2");
    assert!(stderr(&o).contains("互斥"));
}

#[test]
fn missing_match_is_bad_args() {
    let o = run(&["list"]);
    assert_eq!(code(&o), 2);
}

#[test]
fn illegal_regex_is_bad_args() {
    let o = run(&["list", "--match", "(["]);
    assert_eq!(code(&o), 2);
}

#[test]
fn stop_without_allow_stop_is_bad_args() {
    let o = run(&["kill", "--match", "x", "--signal", "STOP"]);
    assert_eq!(code(&o), 2);
    assert!(stderr(&o).contains("--allow-stop"));
}

#[test]
fn unknown_signal_is_bad_args() {
    let o = run(&["kill", "--match", "x", "--signal", "USR1"]);
    assert_eq!(code(&o), 2);
}

#[test]
fn exclude_file_missing_is_bad_args() {
    let o = run(&[
        "list",
        "--match",
        "x",
        "--exclude-file",
        "/nonexistent/prokmg-exclude.re",
    ]);
    assert_eq!(code(&o), 2);
}

#[test]
fn exclude_file_illegal_regex_is_bad_args() {
    let f = std::env::temp_dir().join("prokmg-bad-exclude.re");
    fs::write(&f, "([\n").unwrap();
    let o = run(&[
        "list",
        "--match",
        "x",
        "--exclude-file",
        f.to_str().unwrap(),
    ]);
    assert_eq!(code(&o), 2);
}

#[test]
fn list_signals_lists_stop_and_cont() {
    let o = run(&["kill", "--list-signals"]);
    assert_eq!(code(&o), 0);
    let s = stdout(&o);
    assert!(s.contains("TERM"));
    assert!(s.contains("STOP") && s.contains("--allow-stop"));
}

// ---------- 匹配与查询 ----------

#[test]
fn list_finds_spawned_process() {
    let g = sleep_proc("9876.543");
    let o = run(&["list", "--match", "sleep 9876.543"]);
    assert_eq!(code(&o), 0, "stderr={}", stderr(&o));
    let out = stdout(&o);
    assert!(
        out.contains(&g.0.id().to_string()),
        "应列出子进程 pid: {out}"
    );
}

#[test]
fn alive_returns_1_when_absent() {
    let o = run(&["alive", "--match", "prokmg-no-such-proc-xyz"]);
    assert_eq!(code(&o), 1);
}

#[test]
fn default_anchoring_misses_substring() {
    let _g = sleep_proc("9876.777");
    let anchored = run(&["list", "--match", "876.777", "--count"]);
    assert_eq!(stdout(&anchored).trim(), "0", "默认锚定不应命中子串");
    let unanchored = run(&["list", "--match", "876.777", "--unanchored", "--count"]);
    assert_eq!(stdout(&unanchored).trim(), "1", "--unanchored 应命中");
}

#[test]
fn json_and_verbose_channels_are_separate() {
    let _g = sleep_proc("9876.888");
    let o = run(&["list", "--match", "sleep 9876.888", "--json", "--verbose"]);
    assert_eq!(code(&o), 0);
    let v: serde_json::Value =
        serde_json::from_str(stdout(&o).trim()).expect("stdout 必须是纯 JSON");
    assert_eq!(v["schema"], 1, "JSON schema 版本号");
    assert_eq!(v["count"], 1);
    assert_eq!(v["zero_match"], false);
    assert!(v["remaining"].is_null(), "list 的 remaining 必须为 null");
    assert!(v["stats"]["scanned"].as_u64().unwrap() > 0);
    assert!(stderr(&o).contains("scanned="), "统计必须走 stderr");
}

#[test]
fn comm_field_hits_short_name() {
    let _g = sleep_proc("9876.999");
    let o = run(&[
        "list",
        "--match-field",
        "comm",
        "--match",
        "sleep",
        "--count",
    ]);
    assert!(stdout(&o).trim().parse::<usize>().unwrap() >= 1);
}

// ---------- 文档核心结论：脚本启动器必须用 cmdline ----------

#[test]
fn script_launcher_needs_cmdline_not_exe() {
    let script = tmp_script("prokmg-launcher.sh", "#!/bin/sh\nsleep 9875.111\n");
    let _g = spawn(Command::new("sh").arg(&script));
    let path = script.to_str().unwrap();

    // exe 指向解释器（dash/sh），匹配脚本路径恒零命中
    let by_exe = run(&["list", "--match-field", "exe", "--match", path, "--count"]);
    assert_eq!(
        stdout(&by_exe).trim(),
        "0",
        "exe 对脚本路径必须零命中（可预期，不是 bug）"
    );

    // 默认锚定下 cmdline 以 /bin/sh 开头，脚本路径不在开头 → 零命中
    let anchored = run(&["list", "--match", path, "--count"]);
    assert_eq!(stdout(&anchored).trim(), "0");

    // --unanchored + cmdline 才命中
    let unanchored = run(&[
        "list",
        "--unanchored",
        "--match-field",
        "cmdline",
        "--match",
        path,
        "--count",
    ]);
    assert_eq!(
        stdout(&unanchored).trim(),
        "1",
        "cmdline 不锚定应命中脚本启动器"
    );
}

// ---------- kill 语义 ----------

#[test]
fn kill_terminates_process() {
    let g = sleep_proc("9874.111");
    let pid = g.0.id();
    let o = run(&["kill", "--match", "sleep 9874.111", "--timeout", "3"]);
    assert_eq!(code(&o), 0, "stderr={}", stderr(&o));
    assert!(wait_gone(pid), "进程应已退出");
}

#[test]
fn timeout_zero_does_not_escalate() {
    let g = sleep_proc("9874.222");
    let pid = g.0.id();
    // STOP 后进程必然存活：若错误地在 timeout 0 升级 KILL，进程会消失
    let o = run(&[
        "kill",
        "--match",
        "sleep 9874.222",
        "--signal",
        "STOP",
        "--allow-stop",
        "--timeout",
        "0",
    ]);
    sleep(Duration::from_millis(300));
    assert_eq!(
        state_of(pid),
        Some('T'),
        "timeout 0 只发一次信号，不得升级 KILL"
    );
    assert_eq!(code(&o), 1, "残留进程应返回 1");

    let _ = run(&[
        "kill",
        "--match",
        "sleep 9874.222",
        "--signal",
        "CONT",
        "--allow-stop",
        "--timeout",
        "0",
    ]);
}

#[test]
fn kill_escalates_to_sigkill_after_timeout() {
    let script = tmp_script(
        "prokmg-ignore-term.sh",
        "#!/bin/sh\ntrap '' TERM\nwhile :; do sleep 0.2; done\n",
    );
    let g = spawn(Command::new("sh").arg(&script));
    let pid = g.0.id();
    let o = run(&[
        "kill",
        "--unanchored",
        "--match",
        "prokmg-ignore-term.sh",
        "--timeout",
        "1",
    ]);
    assert_eq!(
        code(&o),
        0,
        "TERM 被忽略后应升级 KILL, stderr={}",
        stderr(&o)
    );
    assert!(wait_gone(pid), "升级 KILL 后进程应消失");
}

#[test]
fn kill_tree_reaps_children() {
    // $0 放唯一标记，避免误伤其他 sh 进程
    let g = spawn(Command::new("sh").args(["-c", "sleep 300", "prokmg-tree-marker"]));
    let parent = g.0.id();
    sleep(Duration::from_millis(300));
    let child: u32 = Command::new("pgrep")
        .args(["-P", &parent.to_string()])
        .output()
        .ok()
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .and_then(|s| s.lines().next().and_then(|l| l.parse().ok()))
        .expect("--tree 用例需要一个真实子进程");

    let o = run(&[
        "kill",
        "--unanchored",
        "--tree",
        "--match",
        "prokmg-tree-marker",
        "--timeout",
        "3",
    ]);
    assert_eq!(code(&o), 0, "stderr={}", stderr(&o));
    assert!(wait_gone(child), "子进程也应被回收");
}

#[test]
fn dry_run_lists_without_signalling() {
    let mut g = sleep_proc("9874.333");
    let o = run(&["kill", "--match", "sleep 9874.333", "--dry-run"]);
    assert_eq!(code(&o), 0);
    assert!(stdout(&o).contains("9874.333"));
    sleep(Duration::from_millis(200));
    assert!(g.0.try_wait().unwrap().is_none(), "dry-run 不得发信号");
}

#[test]
fn guards_protect_self() {
    let o = run(&[
        "kill",
        "--unanchored",
        "--match",
        "prokmg",
        "--timeout",
        "0",
        "--dry-run",
        "--json",
    ]);
    let v: serde_json::Value = serde_json::from_str(stdout(&o).trim()).unwrap_or_default();
    if let Some(items) = v["matched"].as_array() {
        let self_pid = std::process::id();
        assert!(
            !items.iter().any(|p| p["pid"] == self_pid),
            "自身 PID 必须被护栏挡住"
        );
    }
}

// ---------- wait 语义 ----------

#[test]
fn wait_returns_0_when_process_exits() {
    let g = sleep_proc("0.4");
    let o = run(&["wait", "--match", "sleep 0.4", "--timeout", "5"]);
    assert_eq!(code(&o), 0, "stderr={}", stderr(&o));
    drop(g);
}

#[test]
fn wait_returns_1_on_timeout() {
    let _g = sleep_proc("9874.444");
    let o = run(&["wait", "--match", "sleep 9874.444", "--timeout", "0"]);
    assert_eq!(code(&o), 1);
}

#[test]
fn wait_dry_run_is_non_blocking() {
    let _g = sleep_proc("9874.555");
    let start = Instant::now();
    let o = run(&[
        "wait",
        "--match",
        "sleep 9874.555",
        "--timeout",
        "10",
        "--dry-run",
    ]);
    assert!(start.elapsed() < Duration::from_secs(2), "dry-run 不得阻塞");
    assert_eq!(code(&o), 1);

    let j = run(&[
        "wait",
        "--match",
        "sleep 9874.555",
        "--timeout",
        "0",
        "--dry-run",
        "--json",
    ]);
    let v: serde_json::Value = serde_json::from_str(stdout(&j).trim()).expect("JSON");
    assert_eq!(v["remaining"], 1, "wait 的 remaining 应为剩余数");
}

#[test]
fn wait_count_reports_remaining() {
    let _g = sleep_proc("9874.666");
    let o = run(&[
        "wait",
        "--match",
        "sleep 9874.666",
        "--timeout",
        "0",
        "--count",
    ]);
    assert_eq!(stdout(&o).trim(), "1", "wait --count 输出最后剩余数");
    assert_eq!(code(&o), 1);
}

// ---------- §十一 剩余回归用例 ----------

/// ELF 回归：exe 锚定命中真实可执行文件（拷贝一份，路径唯一）
#[test]
fn elf_exe_anchored_match_hits() {
    let elf = std::env::temp_dir().join("prokmg-elf-9873");
    fs::copy("/usr/bin/sleep", &elf).unwrap();
    let _g = spawn(Command::new(&elf).arg("300"));

    let o = run(&[
        "list",
        "--match-field",
        "exe",
        "--match",
        &format!("^{}$", elf.to_str().unwrap()),
        "--count",
    ]);
    assert_eq!(stdout(&o).trim(), "1", "exe 全路径锚定应命中 ELF");

    // 裸名 + 默认锚定在 exe 字段上必然零命中（exe 是绝对路径）
    let bare = run(&[
        "list",
        "--match-field",
        "exe",
        "--match",
        "prokmg-elf-9873",
        "--count",
    ]);
    assert_eq!(stdout(&bare).trim(), "0", "exe 字段是绝对路径，裸名不命中");
}

/// comm 15 字节截断：17/19 字符名都只剩前 15 字符
#[test]
fn comm_truncates_at_15_bytes() {
    let long17 = std::env::temp_dir().join("startplasmamobile"); // 17 字符
    let long19 = std::env::temp_dir().join("startplasma-wayland"); // 19 字符
    fs::copy("/usr/bin/sleep", &long17).unwrap();
    fs::copy("/usr/bin/sleep", &long19).unwrap();
    let _g1 = spawn(Command::new(&long17).arg("300"));
    let _g2 = spawn(Command::new(&long19).arg("300"));
    sleep(Duration::from_millis(200));

    let full = run(&[
        "list",
        "--match-field",
        "comm",
        "--match",
        "^startplasmamobile$",
        "--count",
    ]);
    assert_eq!(stdout(&full).trim(), "0", "comm 被截断，全长名不命中");
    let trunc = run(&[
        "list",
        "--match-field",
        "comm",
        "--match",
        "^startplasmamobi$",
        "--count",
    ]);
    assert_eq!(
        stdout(&trunc).trim(),
        "1",
        "comm 应为 15 字符 startplasmamobi"
    );

    let full19 = run(&[
        "list",
        "--match-field",
        "comm",
        "--match",
        "^startplasma-wayland$",
        "--count",
    ]);
    assert_eq!(stdout(&full19).trim(), "0");
    let trunc19 = run(&[
        "list",
        "--match-field",
        "comm",
        "--match",
        "^startplasma-way$",
        "--count",
    ]);
    assert_eq!(
        stdout(&trunc19).trim(),
        "1",
        "19 字符名截断为 startplasma-way"
    );

    // --verbose 必须提示截断
    let v = run(&[
        "list",
        "--match-field",
        "comm",
        "--match",
        "^startplasma",
        "--verbose",
    ]);
    assert!(
        stderr(&v).contains("15 字符"),
        "stderr 应有截断提示: {}",
        stderr(&v)
    );
}

/// sent 集合：轮询阶段不重复发 TERM（用 trap 计数）
#[test]
fn sent_set_prevents_duplicate_term() {
    let dir = std::env::temp_dir();
    let cnt = dir.join("prokmg-term-count");
    let _ = fs::remove_file(&cnt);
    let script = dir.join("prokmg-count-term.sh");
    fs::write(
        &script,
        format!(
            "#!/bin/sh\ntrap 'echo x >> {}' TERM\nwhile :; do sleep 0.05; done\n",
            cnt.display()
        ),
    )
    .unwrap();
    let _g = spawn(Command::new("sh").arg(&script));

    let o = run(&[
        "kill",
        "--unanchored",
        "--match",
        "prokmg-count-term.sh",
        "--timeout",
        "1",
    ]);
    assert_eq!(code(&o), 0, "stderr={}", stderr(&o));
    let n = fs::read_to_string(&cnt)
        .map(|s| s.lines().count())
        .unwrap_or(0);
    assert_eq!(n, 1, "TERM 只应发送一次，实得 {n} 次");
}

/// fork 逃逸：父进程收到 TERM 后 fork 出同 cmdline 的子进程，轮询重扫必须捕获并补发
#[test]
fn fork_escape_is_caught_by_rescan() {
    let dir = std::env::temp_dir();
    let marker = dir.join("prokmg-fork-marker");
    let _ = fs::remove_file(&marker);
    let script = dir.join("prokmg-fork-escape.sh");
    fs::write(
        &script,
        format!(
            "#!/bin/sh\n\
             trap 'if [ ! -f {m} ]; then touch {m}; \"$0\" & fi; exit 0' TERM\n\
             while :; do sleep 0.05; done\n",
            m = marker.display()
        ),
    )
    .unwrap();
    let g = spawn(Command::new("sh").arg(&script));
    let parent = g.0.id();

    let o = run(&[
        "kill",
        "--unanchored",
        "--match",
        "prokmg-fork-escape.sh",
        "--timeout",
        "3",
    ]);
    assert_eq!(code(&o), 0, "逃逸子进程应被重扫捕获, stderr={}", stderr(&o));
    assert!(wait_gone(parent), "父进程应已退出");
    let left = run(&[
        "list",
        "--unanchored",
        "--match",
        "prokmg-fork-escape.sh",
        "--count",
        "--allow-empty",
    ]);
    assert_eq!(stdout(&left).trim(), "0", "不得有残留");
}

/// dry-run 与真实目标集一致
#[test]
fn dry_run_matches_real_target_set() {
    let g1 = sleep_proc("9872.111");
    let g2 = sleep_proc("9872.222");
    let mut expected = vec![g1.0.id(), g2.0.id()];
    expected.sort_unstable();

    let dry = run(&["kill", "--match", "sleep 9872.", "--dry-run", "--json"]);
    let v: serde_json::Value = serde_json::from_str(stdout(&dry).trim()).expect("JSON");
    let mut got: Vec<u32> = v["matched"]
        .as_array()
        .unwrap()
        .iter()
        .map(|p| p["pid"].as_u64().unwrap() as u32)
        .collect();
    got.sort_unstable();
    assert_eq!(got, expected, "dry-run 目标集必须与预期一致");

    let real = run(&["kill", "--match", "sleep 9872.", "--timeout", "3"]);
    assert_eq!(code(&real), 0);
    for pid in expected {
        assert!(wait_gone(pid), "pid {pid} 应被真实 kill 回收");
    }
}

/// 僵尸不入目标集（父进程故意不 wait）
#[test]
fn zombie_is_not_a_target() {
    let child = Command::new("true")
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
        .expect("spawn true");
    let pid = child.id();
    let deadline = Instant::now() + Duration::from_secs(3);
    while state_of(pid) != Some('Z') && Instant::now() < deadline {
        sleep(Duration::from_millis(20));
    }
    assert_eq!(state_of(pid), Some('Z'), "构造僵尸失败");

    let o = run(&[
        "list",
        "--match-field",
        "comm",
        "--match",
        "^true$",
        "--count",
    ]);
    assert_eq!(stdout(&o).trim(), "0", "僵尸不得列入目标集");
    std::mem::forget(child); // 不 wait，保持僵尸直到测试进程退出
}

/// 端到端：清理会话后无残留
#[test]
fn session_cleanup_leaves_no_residual() {
    let dir = std::env::temp_dir();
    let script = dir.join("prokmg-e2e-launcher.sh");
    fs::write(&script, "#!/bin/sh\nsleep 300\n").unwrap();
    let g = spawn(Command::new("sh").arg(&script));
    let pid = g.0.id();

    let cleanup = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("examples/session-cleanup.sh");
    let out = Command::new("sh")
        .arg(&cleanup)
        .env("PROKMG", BIN)
        .env("SESSION_LAUNCHERS", script.to_str().unwrap())
        .env("KWIN_EXE", "/nonexistent/kwin_wayland")
        .output()
        .expect("run session-cleanup.sh");

    assert!(
        wait_gone(pid),
        "启动器应被清理, stderr={}",
        String::from_utf8_lossy(&out.stderr)
    );
    let left = run(&[
        "list",
        "--unanchored",
        "--match",
        "prokmg-e2e-launcher.sh",
        "--count",
        "--allow-empty",
    ]);
    assert_eq!(stdout(&left).trim(), "0", "端到端残留必须为 0");
}
