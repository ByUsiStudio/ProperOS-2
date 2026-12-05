#!/usr/bin/env python3
"""新 ISO 验收：

  1) live 介质仍然进安装器（截图应能看到图形安装向导）
  2) 停掉安装器后启会话：KWin 点不亮输出时应自动回落到 framebuffer 桌面，
     屏幕上必须有东西，而不是黑的。
"""
import json, os, shutil, socket, subprocess, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify9"
SER = 4468
QMP = "/tmp/qmp-c.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-c.fd"
shutil.copy("/usr/share/AAVMF/AAVMF_VARS.fd", varsf)

args = [
    "qemu-system-aarch64", "-M", "virt", "-cpu", "cortex-a72", "-m", "3584", "-smp", "4",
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

try:
    q = Q(); t = Term()
    print("等待 live 就绪 ...", flush=True)
    if not t.wait_for(b"login:", 340):
        print("!! 无 login", flush=True); raise SystemExit(1)
    t.send("root\n"); time.sleep(4); t.drain(6)
    t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)

    print("\n[1] 安装器画面", flush=True)
    print(t.run("systemctl is-active properos-live-installer", 15), flush=True)
    print(t.run("echo fb=$(cat /proc/fb); grep -c . /proc/cmdline", 15), flush=True)
    time.sleep(90)
    shot(q, "10-installer")

    print("\n[2] 停安装器 / 启会话", flush=True)
    print(t.run("systemctl stop properos-live-installer; sleep 2; chvt 1; "
                "systemctl unmask properos-session 2>/dev/null; "
                "systemctl restart properos-session; sleep 2; "
                "systemctl is-active properos-session", 40), flush=True)

    t0 = time.time()
    for i in range(7):
        time.sleep(45)
        nz = shot(q, f"2{i}-session")
        st = t.run("echo p=$(pgrep -c plasmashell) k=$(pgrep -c kwin_wayland) "
                   "s=$(pgrep -c properos-shell)", 15).strip().replace("\n", " ")
        print(f"  +{int(time.time()-t0)}s  非黑 {nz}/5400  {st}", flush=True)

    print("\n=== 会话日志 ===", flush=True)
    print(t.run("journalctl -b -u properos-session --no-pager | tail -20", 35), flush=True)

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
