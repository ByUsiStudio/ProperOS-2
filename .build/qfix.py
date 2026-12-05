#!/usr/bin/env python3
"""验证假设：MESA_LOADER_DRIVER_OVERRIDE=kms_swrast 污染了 Wayland 客户端。

在 live 的可写 overlay 上直接改 /usr/bin/properos-session（去掉该导出），
重启会话后观察 plasmashell 是否还崩溃、屏幕是否出画面。
"""
import json, os, shutil, socket, subprocess, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify5"
SER = 4464
QMP = "/tmp/qmp-f.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-f.fd"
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
    return sum(1 for c in px if sum(c) > 30)


try:
    q = Q(); t = Term()
    print("等待 live 就绪 ...", flush=True)
    if not t.wait_for(b"login:", 340):
        print("!! 无 login", flush=True); raise SystemExit(1)
    t.send("root\n"); time.sleep(4); t.drain(6)
    t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)

    print("打补丁：去掉全局 MESA_LOADER_DRIVER_OVERRIDE", flush=True)
    print(t.run("sed -i '/MESA_LOADER_DRIVER_OVERRIDE/d' /usr/bin/properos-session; "
                "grep -n 'MESA_LOADER' /usr/bin/properos-session; echo rc=$?; "
                "sh -n /usr/bin/properos-session && echo syntax-ok", 30), flush=True)

    print("停安装器 / 启会话", flush=True)
    print(t.run("systemctl stop properos-live-installer; sleep 2; chvt 1; "
                "systemctl unmask properos-session 2>/dev/null; "
                "systemctl restart properos-session; sleep 2; "
                "systemctl is-active properos-session", 40), flush=True)

    t0 = time.time()
    for i in range(10):
        time.sleep(45)
        nz = shot(q, f"t{i}")
        st = t.run("echo p=$(pgrep -c plasmashell) k=$(pgrep -c kwin_wayland)", 15).strip().replace("\n", " ")
        print(f"  +{int(time.time()-t0)}s  非黑 {nz}/5400   {st}", flush=True)

    print("\n=== fdinfo 格式 ===", flush=True)
    print(t.run("KP=$(pgrep -x kwin_wayland | head -1); for f in /proc/$KP/fdinfo/*; do "
                "grep -q drm /sys/kernel/debug 2>/dev/null; "
                "if grep -qs 'drm-driver' $f; then echo \"--- $f\"; cat $f; break; fi; done", 30), flush=True)

    print("\n=== plasmashell 崩溃统计 ===", flush=True)
    print(t.run("journalctl -b --no-pager | grep -c 'KCrash: crashing' ; echo ---; "
                "journalctl -b --no-pager | grep -c 'CREATE_DUMB failed'; echo ---; "
                "journalctl -b _COMM=plasmashell --no-pager | tail -25", 40), flush=True)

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
