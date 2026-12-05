#!/usr/bin/env python3
"""验证新 ISO：能启动到安装器、dmesg 无 efifb 报错、Plasma 会话可起。
用法：python3 qverify.py [ISO路径]
"""
import json, os, shutil, socket, subprocess, sys, time

ISO = sys.argv[1] if len(sys.argv) > 1 else "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify"
SER = 4459
QMP = "/tmp/qmp-verify.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-verify.fd"
shutil.copy("/usr/share/AAVMF/AAVMF_VARS.fd", varsf)

args = [
    "qemu-system-aarch64", "-M", "virt", "-cpu", "cortex-a72",
    "-m", "3072", "-smp", "2",
    "-drive", "if=pflash,format=raw,readonly=on,file=/usr/share/AAVMF/AAVMF_CODE.fd",
    "-drive", f"if=pflash,format=raw,file={varsf}",
    "-device", f"virtio-gpu-pci,xres={W},yres={H}",
    "-device", "virtio-keyboard-pci",
    "-device", "virtio-tablet-pci",
    "-drive", f"if=none,id=cd0,media=cdrom,file={ISO},format=raw,readonly=on",
    "-device", "virtio-scsi-pci,id=scsi0",
    "-device", "scsi-cd,drive=cd0,bus=scsi0.0",
    "-serial", f"tcp:127.0.0.1:{SER},server,nowait",
    "-qmp", f"unix:{QMP},server,nowait",
    "-display", "none", "-nic", "none",
]
print("启动 QEMU（ISO: %s）" % ISO, flush=True)
p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def _conn():
    for _ in range(80):
        if os.path.exists(QMP):
            s = socket.socket(socket.AF_UNIX)
            try:
                s.connect(QMP); s.settimeout(20); return s
            except OSError:
                s.close()
        time.sleep(0.2)
    raise SystemExit("qmp 连接失败")


class Q:
    def __init__(self):
        self.s = _conn(); self.buf = b""; self.read(); self.cmd("qmp_capabilities")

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


def shot(q, name):
    path = f"{OUT}/{name}.ppm"
    q.cmd("screendump", filename=path)
    from PIL import Image
    im = Image.open(path).convert("RGB")
    px = list(im.resize((90, 60)).getdata())
    nz = sum(1 for c in px if sum(c) > 30)
    im.save(f"{OUT}/{name}.png")
    print(f"  截图 {name}: 非黑像素 {nz}/{len(px)}", flush=True)
    return nz


class Term:
    def __init__(self):
        self.s = None
        for _ in range(30):
            try:
                self.s = socket.create_connection(("127.0.0.1", SER), timeout=5); break
            except OSError:
                time.sleep(1)
        if not self.s:
            raise SystemExit("串口连接失败")
        self.s.settimeout(1); self.all = b""

    def drain(self, t=8):
        buf = b""; end = time.time() + t
        while time.time() < end:
            try:
                d = self.s.recv(16384)
                if not d:
                    break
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
                if not d:
                    continue
                self.all += d
                if needle in self.all:
                    return True
            except socket.timeout:
                continue
        return False

    def send(self, s):
        self.s.sendall(s.encode() if isinstance(s, str) else s)

    def run(self, cmd, t=25):
        self.send(f"\nprintf '<<B>>\\n'; {cmd}; printf '<<EOC>>\\n'\n")
        buf = ""; end = time.time() + t
        while time.time() < end:
            buf += self.drain(1)
            if "<<EOC>>" in buf:
                break
        self.all += buf.encode()
        return buf.replace("\r", "").split("<<B>>")[-1].split("<<EOC>>")[0]


try:
    q = Q(); t = Term()
    print("等待 live 系统起来 ...", flush=True)
    for name, sec in [("t60", 60), ("t120", 60), ("t180", 60)]:
        time.sleep(sec); shot(q, "boot-" + name)

    if not t.wait_for(b"login:", 300):
        print("!! 串口未出现 login —— 启动失败，看 /build/verify/serial.log", flush=True)
        raise SystemExit(1)

    t.send("root\n"); time.sleep(4); t.drain(6)
    t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)
    print("\n=== 启动阶段 ===", flush=True)
    print(t.run("systemctl is-system-running 2>&1; "
                "journalctl -b --no-pager | grep -ciE 'kernel panic|applet not found' || true", 25), flush=True)
    print("\n=== 显示栈 ===", flush=True)
    print(t.run("dmesg | grep -iE 'simpledrm|efifb|sysfb|virtio_gpu|Console: switching|fb0' | head -20", 25), flush=True)
    print("\n=== DRM / fb 设备 ===", flush=True)
    print(t.run("ls -l /dev/dri 2>&1; ls /sys/class/drm/ 2>&1; ls -l /dev/fb* 2>&1", 25), flush=True)
    print("\n=== 关键脚本行尾（应为 LF，无 \\r）===", flush=True)
    print(t.run("for f in /init /usr/bin/properos-session /etc/os-release; do "
                "printf '%s: ' $f; grep -c $'\\r' $f 2>/dev/null || echo 0; done 2>&1", 20), flush=True)
    print("\n=== 会话脚本语法检查 ===", flush=True)
    print(t.run("sh -n /usr/bin/properos-session && echo 'properos-session 语法 OK'", 20), flush=True)

    shot(q, "installer")
    print("\n=== 试启 Plasma 会话 ===", flush=True)
    print(t.run("systemctl unmask properos-session properos-shell >/dev/null 2>&1; "
                "systemctl start properos-session; sleep 3; "
                "systemctl is-active properos-session", 30), flush=True)
    for i in range(4):
        time.sleep(60)
        nz = shot(q, f"plasma-{i}")
        if nz > 200:
            break
    print("\n=== KWin/plasmashell ===", flush=True)
    print(t.run("pgrep -a kwin_wayland; pgrep -a plasmashell; "
                "journalctl -b -u properos-session --no-pager | tail -15", 30), flush=True)
finally:
    with open("/build/verify/serial.log", "wb") as f:
        try:
            f.write(t.all)
        except Exception:
            pass
    p.terminate()
    try:
        p.wait(10)
    except Exception:
        p.kill()
    print("\n完成。截图 /build/verify/*.png，串口 /build/verify/serial.log", flush=True)
