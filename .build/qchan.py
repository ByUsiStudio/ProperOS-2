#!/usr/bin/env python3
"""判定显示通道归属：fbdev 能不能画、KWin 有没有把输出关掉、framebuffer 兜底是否可见。

步骤：
  1) 启会话，等到等离子体稳定，记录 connector enabled/dpms 与 fb0 blank
  2) 直接往 /dev/fb0 写噪声 → 截图（验证 QEMU 扫描输出链路是否通）
  3) 杀掉会话，启动 properos-shell → 截图（验证 framebuffer 桌面兜底可用）
"""
import json, os, shutil, socket, subprocess, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify6"
SER = 4465
QMP = "/tmp/qmp-a.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-a.fd"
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


D = "/sys/class/drm/card0-Virtual-1"

try:
    q = Q(); t = Term()
    print("等待 live 就绪 ...", flush=True)
    if not t.wait_for(b"login:", 340):
        print("!! 无 login", flush=True); raise SystemExit(1)
    t.send("root\n"); time.sleep(4); t.drain(6)
    t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)

    t.run("sed -i '/MESA_LOADER_DRIVER_OVERRIDE/d' /usr/bin/properos-session", 20)
    t.run("systemctl stop properos-live-installer; sleep 2; chvt 1; "
          "systemctl unmask properos-session 2>/dev/null; systemctl restart properos-session; sleep 2", 40)
    shot(q, "00-session-start")

    print("等 Plasma 稳定", flush=True)
    time.sleep(300)
    shot(q, "01-plasma")
    print(t.run(f"echo enabled=$(cat {D}/enabled)", 15), flush=True)
    print(t.run(f"echo dpms=$(cat {D}/dpms)", 15), flush=True)
    print(t.run("echo blank=$(cat /sys/class/graphics/fb0/blank)", 15), flush=True)
    print(t.run("cat /proc/fb", 15), flush=True)
    print(t.run("echo p=$(pgrep -c plasmashell) k=$(pgrep -c kwin_wayland)", 15), flush=True)

    print("\n[实验1] 直接写 /dev/fb0，验证 fbdev→QEMU 链路", flush=True)
    print(t.run("echo 0 > /sys/class/graphics/fb0/blank 2>&1; "
                "dd if=/dev/urandom of=/dev/fb0 bs=1024 count=600 2>&1; echo done", 40), flush=True)
    time.sleep(3)
    shot(q, "02-fb-noise")

    print("\n[实验2] 杀掉会话，起 framebuffer 桌面", flush=True)
    print(t.run("systemctl stop properos-session; pkill -x kwin_wayland; pkill -x plasmashell; "
                "sleep 3; echo left=$(pgrep -c kwin_wayland)", 40), flush=True)
    time.sleep(3)
    shot(q, "03-after-kill")
    print(t.run("systemctl start properos-shell 2>&1; sleep 5; systemctl is-active properos-shell", 30), flush=True)
    time.sleep(30)
    shot(q, "04-shell")

    print("\n=== properos-shell 日志 ===", flush=True)
    print(t.run("journalctl -b -u properos-shell --no-pager | tail -25", 30), flush=True)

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
