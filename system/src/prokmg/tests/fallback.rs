//! 调用方脚本层测试：ProKmg 缺失时的 pkill -f 兜底、日志能区分 rc=1 / rc=3。
//!
//! 这两条是 §十一 的「故障注入」与「示例回归」行，只能在 shell 层验证。

use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::thread::sleep;
use std::time::{Duration, Instant};

fn manifest_dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn cleanup_script() -> PathBuf {
    manifest_dir().join("examples/session-cleanup.sh")
}

struct Guard(Child);

impl Drop for Guard {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn spawn(cmd: &mut Command) -> Guard {
    cmd.stdout(Stdio::null()).stderr(Stdio::null());
    Guard(cmd.spawn().expect("spawn"))
}

/// 等子进程退出并回收（被杀的子进程会成为僵尸，仅看 /proc 是否存在会误判）
fn wait_child_exit(c: &mut Child) -> bool {
    let deadline = Instant::now() + Duration::from_secs(3);
    while Instant::now() < deadline {
        match c.try_wait() {
            Ok(Some(_)) => return true,
            Ok(None) => sleep(Duration::from_millis(50)),
            Err(_) => return false,
        }
    }
    false
}

fn tmp(name: &str, body: &str) -> PathBuf {
    let p = std::env::temp_dir().join(name);
    fs::write(&p, body).unwrap();
    let _ = Command::new("chmod")
        .args(["+x", p.to_str().unwrap()])
        .output();
    p
}

fn run_cleanup(prokmg: &str, launcher: &Path) -> Output {
    Command::new("sh")
        .arg(cleanup_script())
        .env("PROKMG", prokmg)
        .env("SESSION_LAUNCHERS", launcher.to_str().unwrap())
        .env("KWIN_EXE", "/nonexistent/kwin_wayland")
        .output()
        .expect("run session-cleanup.sh")
}

/// 故障注入：prokmg 不存在时，pkill -f 兜底仍能清掉脚本启动器
#[test]
fn fallback_pkill_reaps_script_launcher_without_prokmg() {
    let launcher = tmp("prokmg-fb-launcher.sh", "#!/bin/sh\nsleep 300\n");
    let mut g = spawn(Command::new("sh").arg(&launcher));
    sleep(Duration::from_millis(200));

    // PATH 里没有 prokmg；PROKMG 指向不存在的名字 → 走兜底分支
    let out = Command::new("sh")
        .arg(cleanup_script())
        .env("PROKMG", "prokmg-not-installed")
        .env("PATH", "/usr/bin:/bin")
        .env("SESSION_LAUNCHERS", launcher.to_str().unwrap())
        .env("KWIN_EXE", "/nonexistent/kwin_wayland")
        .output()
        .expect("run fallback");

    assert!(
        wait_child_exit(&mut g.0),
        "pkill -f 兜底应清掉 /bin/sh <launcher>, stderr={}",
        String::from_utf8_lossy(&out.stderr)
    );
}

/// 示例回归：日志能区分 rc=3（本就没起）
#[test]
fn log_distinguishes_rc_3() {
    let launcher = tmp("prokmg-rc3-launcher.sh", "#!/bin/sh\nexit 0\n");
    let shim = tmp("prokmg-shim-3", "#!/bin/sh\nexit 3\n");
    let out = run_cleanup(shim.to_str().unwrap(), &launcher);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(err.contains("rc=3"), "应记录零匹配 rc=3，实得: {err}");
    assert!(!err.contains("rc=1"), "不应出现 rc=1: {err}");
}

/// 示例回归：日志能区分 rc=1（清理失败/残留）
#[test]
fn log_distinguishes_rc_1() {
    let launcher = tmp("prokmg-rc1-launcher.sh", "#!/bin/sh\nexit 0\n");
    let shim = tmp("prokmg-shim-1", "#!/bin/sh\nexit 1\n");
    let out = run_cleanup(shim.to_str().unwrap(), &launcher);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(err.contains("rc=1"), "应记录残留 rc=1，实得: {err}");
    assert!(!err.contains("rc=3"), "不应出现 rc=3: {err}");
}

/// 示例脚本的字段分流：脚本启动器走 cmdline 不锚定，KWin 走 exe 锚定
#[test]
fn cleanup_uses_cmdline_for_scripts_and_exe_for_elf() {
    let recorder = std::env::temp_dir().join("prokmg-argv-record");
    let _ = fs::remove_file(&recorder);
    let shim = tmp(
        "prokmg-shim-record",
        &format!(
            "#!/bin/sh\nprintf '%s\\n' \"$*\" >> {}\nexit 3\n",
            recorder.display()
        ),
    );
    let launcher = tmp("prokmg-argv-launcher.sh", "#!/bin/sh\nexit 0\n");
    let _ = run_cleanup(shim.to_str().unwrap(), &launcher);

    let calls = fs::read_to_string(&recorder).unwrap_or_default();
    assert!(
        calls.contains("kill --unanchored --match-field cmdline --match"),
        "脚本启动器必须用 cmdline 不锚定: {calls}"
    );
    assert!(
        calls.contains("kill --match-field exe --match ^/nonexistent/kwin_wayland$"),
        "ELF 必须用 exe 锚定: {calls}"
    );
}
