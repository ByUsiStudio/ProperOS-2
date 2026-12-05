#!/usr/bin/env python3
"""验证 DPMS：KWin 走 legacy 路径时没把 connector 重新点亮。

若 `echo on > /sys/class/drm/*/dpms` 之后画面出现，则根因确定，
修法就是在会话脚本里于 KWin 就绪后补一次点亮。
同时验证 framebuffer 兜底桌面能否真正画出来。
"""
import json, os, shutil, socket, subprocess, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify7"
SER = 4466
QMP = "/tmp/qmp-p.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-p.fd"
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
    print("等 Plasma 稳定（300s）", flush=True)
    time.sleep(300)
    shot(q, "00-before-dpms")
    print(t.run(f"echo dpms=$(cat {D}/dpms) enabled=$(cat {D}/enabled)", 15), flush=True)

    print("\n[实验1] 把 connector 点亮", flush=True)
    print(t.run(f"echo on > {D}/dpms; echo rc=$?; sleep 3; echo dpms=$(cat {D}/dpms)", 30), flush=True)
    time.sleep(20)
    shot(q, "01-dpms-on")
    time.sleep(40)
    shot(q, "02-dpms-on-later")

    print("\n[实验2] 重设模式后再点亮（模拟 KWin 重新 modeset）", flush=True)
    print(t.run(f"echo detect > {D}/trigger 2>&1; echo rc=$?; "
                f"echo on > {D}/dpms; sleep 5; echo dpms=$(cat {D}/dpms)", 30), flush=True)
    time.sleep(25)
    shot(q, "03-retrigger")

    print("\n[实验3] framebuffer 兜底桌面", flush=True)
    print(t.run("systemctl stop properos-session; pkill -x kwin_wayland; pkill -x plasmashell; "
                "systemctl unmask properos-shell 2>&1; sleep 2; "
                "systemctl start properos-shell 2>&1; sleep 5; systemctl is-active properos-shell", 40), flush=True)
    time.sleep(20)
    shot(q, "04-shell")
    time.sleep(20)
    shot(q, "05-shell-later")
    print(t.run("journalctl -b -u properos-shell --no-pager | tail -20", 30), flush=True)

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
