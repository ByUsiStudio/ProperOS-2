#!/usr/bin/env python3
"""排查 Plasma 会话黑屏：一次性抓 DRM/EGL/会话环境/日志/截图/fb0 内容。

与 qstop.py 的区别：不只截图，还把「KWin 到底有没有拿到 DRM master、
有没有 modeset、EGL 后端是什么」的证据全部落到 verify3/ 里。
"""
import json, os, shutil, socket, subprocess, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify3"
SER = 4462
QMP = "/tmp/qmp-d.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-d.fd"
shutil.copy("/usr/share/AAVMF/AAVMF_VARS.fd", varsf)

args = [
    "qemu-system-aarch64", "-M", "virt", "-cpu", "cortex-a72", "-m", "3072", "-smp", "2",
    "-drive", "if=pflash,format=raw,readonly=on,file=/usr/share/AAVMF/AAVMF_CODE.fd",
    "-drive", f"if=pflash,format=raw,file={varsf}",
    "-device", f"virtio-gpu-pci,xres={W},yres={H}",
    "-device", "virtio-keyboard-pci", "-device", "virtio-tablet-pci",
    "-drive", f"if=none,id=cd0,media=cdrom,file={ISO},format=raw,readonly=on",
    "-device", "virtio-scsi-pci,id=scsi0", "-device", "scsi-cd,drive=cd0,bus=scsi0.0",
    "-serial", f"tcp:127.0.0.1:{SER},server,nowait",
    "-qmp", f"unix:{QMP},server,nowait", "-display", "none", "-nic", "none",
]
p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def conn():
    for _ in range(80):
        if os.path.exists(QMP):
            s = socket.socket(socket.AF_UNIX)
            try:
                s.connect(QMP); s.settimeout(20); return s
            except OSError:
                s.close()
        time.sleep(0.2)
    raise SystemExit("qmp fail")


class Q:
    def __init__(self):
        self.s = conn(); self.buf = b""; self.read(); self.cmd("qmp_capabilities")

    def read(self):
        while b"\n" in self.buf:
            l, self.buf = self.buf.split(b"\n", 1)
            if l.strip():
                return json.loads(l)
        while True:
            self.buf += self.s.recv(65536)
            while b"\n" in self.buf:
                l, self.buf = self.buf.split(b"\n", 1)
                if l.strip():
                    return json.loads(l)

    def cmd(self, n, **a):
        r = {"execute": n}
        if a:
            r["arguments"] = a
        self.s.sendall((json.dumps(r) + "\n").encode())
        while True:
            m = self.read()
            if "return" in m or "error" in m:
                return m


class Term:
    def __init__(self):
        self.s = None
        for _ in range(30):
            try:
                self.s = socket.create_connection(("127.0.0.1", SER), timeout=5); break
            except OSError:
                time.sleep(1)
        self.s.settimeout(1); self.all = b""

    def drain(self, t=8):
        buf = b""; end = time.time() + t
        while time.time() < end:
            try:
                d = self.s.recv(16384)
                if not d: break
                buf += d
            except socket.timeout:
                continue
        self.all += buf
        return buf.decode("utf-8", "replace")

    def wait_for(self, needle, t=300):
        end = time.time() + t
        while time.time() < end:
            try:
                d = self.s.recv(16384)
                if not d: continue
                self.all += d
                if needle in self.all: return True
            except socket.timeout:
                continue
        return False

    def send(self, s):
        self.s.sendall(s.encode() if isinstance(s, str) else s)

    def run(self, cmd, t=30):
        self.send(f"\nprintf '<<B>>\\n'; {cmd}; printf '<<EOC>>\\n'\n")
        buf = ""; end = time.time() + t
        while time.time() < end:
            buf += self.drain(1)
            if "<<EOC>>" in buf: break
        self.all += buf.encode()
        return buf.replace("\r", "").split("<<B>>")[-1].split("<<EOC>>")[0]


def shot(q, name):
    path = f"{OUT}/{name}.ppm"
    q.cmd("screendump", filename=path)
    from PIL import Image
    im = Image.open(path).convert("RGB")
    im.save(f"{OUT}/{name}.png")
    px = list(im.resize((90, 60)).getdata())
    nz = sum(1 for c in px if sum(c) > 30)
    print(f"  截图 {name}: 非黑 {nz}/5400", flush=True)
    return nz


def diag(t, title, cmd, tmo=25):
    out = t.run(cmd, tmo)
    with open(f"{OUT}/{title}.txt", "w") as f:
        f.write(out)
    print(f"\n===== {title} =====\n{out.strip()[:3000]}", flush=True)


try:
    q = Q(); t = Term()
    print("等待 live 就绪 ...", flush=True)
    if not t.wait_for(b"login:", 320):
        print("!! 无 login", flush=True); raise SystemExit(1)
    t.send("root\n"); time.sleep(4); t.drain(6)
    t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)

    diag(t, "00-drm-boot", "dmesg | grep -Ei 'drm|fb0|simpledrm|virtio_gpu|efifb|Console:' | tail -40")
    diag(t, "01-drm-dev", "ls -l /dev/dri/; echo ---; for s in /sys/class/drm/card0-*/status; do echo \"$s: $(cat $s)\"; done; echo ---; cat /sys/class/graphics/fb0/name /sys/class/graphics/fb0/virtual_size 2>&1; echo ---; cat /proc/fb")

    print("停安装器，让 KWin 独占显示", flush=True)
    print(t.run("systemctl stop properos-live-installer; sleep 2; "
                "chvt 1 2>/dev/null; systemctl unmask properos-session 2>/dev/null; "
                "systemctl restart properos-session; sleep 3; "
                "systemctl is-active properos-session; systemctl status properos-session --no-pager | tail -15", 40), flush=True)

    for i in range(5):
        time.sleep(40)
        shot(q, f"session-{i}")
        got = t.run("echo p=$(pgrep -c plasmashell) k=$(pgrep -c kwin_wayland)", 10).strip()
        print(f"    {got}", flush=True)

    diag(t, "02-session-status", "systemctl status properos-session --no-pager | head -20")
    diag(t, "03-session-journal", "journalctl -b -u properos-session --no-pager | tail -60", 35)
    diag(t, "04-kwin-journal", "KP=$(pgrep -x kwin_wayland | head -1); echo PID=$KP; [ -n \"$KP\" ] && journalctl -b _PID=$KP --no-pager | tail -80", 35)
    diag(t, "05-kwin-env", "KP=$(pgrep -x kwin_wayland | head -1); [ -n \"$KP\" ] && tr '\\0' '\\n' < /proc/$KP/environ | sort", 25)
    diag(t, "06-master-check", "KP=$(pgrep -x kwin_wayland | head -1); [ -n \"$KP\" ] && (ls -l /proc/$KP/fd | grep -E 'dri|card' ; echo ---; grep -E 'Cap|Uid|Gid' /proc/$KP/status; echo ---; cat /proc/$KP/cmdline | tr '\\0' ' '; echo; echo ---; ls -l /proc/$KP/fd/1; cat /proc/$KP/comm)", 25)
    diag(t, "07-fb-content", "dd if=/dev/fb0 bs=1M count=4 2>/dev/null | md5sum; echo ---; hexdump -C -n 128 /dev/fb0 2>/dev/null | head -4; echo ---; cat /sys/class/graphics/fb0/blank")
    diag(t, "08-egl", "KP=$(pgrep -x kwin_wayland | head -1); [ -n \"$KP\" ] && (ls -l /proc/$KP/fd | wc -l; grep -l . /dev/null; echo ---; journalctl -b --no-pager | grep -Ei 'egl|gbm|glx|swrast|virgl|kwin.*(error|fail|master)|drmSetMaster' | tail -40)", 30)
    diag(t, "09-graphic-target", "systemctl get-default; systemctl list-units --state=running --no-pager | grep -Ei 'properos|plasma|kwin|getty|apt'")

    shot(q, "final")
finally:
    with open(f"{OUT}/serial.log", "wb") as f:
        try:
            f.write(t.all)
        except Exception:
            pass
    p.terminate()
    try:
        p.wait(10)
    except Exception:
        p.kill()
    print(f"\n完成，证据在 {OUT}/", flush=True)
