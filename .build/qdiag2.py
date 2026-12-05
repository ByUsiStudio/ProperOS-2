#!/usr/bin/env python3
"""长时间观察 Plasma 会话：区分「只是慢」与「真的画不出来」。

每 45 秒截图一次，共 11 次（约 8 分钟），同时记录 plasmashell 进程数、
KWin 是否持有 DRM master、以及 connector 的 enabled/dpms 变化。
最后落盘 plasmashell 自己的 journal。
"""
import json, os, shutil, socket, subprocess, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify4"
SER = 4463
QMP = "/tmp/qmp-l.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-l.fd"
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
    return nz


STATUS = ("echo $(pgrep -c plasmashell)/$(pgrep -c kwin_wayland)"
          " master=$(KP=$(pgrep -x kwin_wayland | head -1); "
          "if [ -n \"$KP\" ]; then for f in /proc/$KP/fdinfo/*; do grep -l . $f >/dev/null 2>&1; "
          "grep -q 'drm-master:[[:space:]]*1' $f 2>/dev/null && { echo YES; break; }; done | head -1; fi)"
          " conn=$(cut -d' ' -f1 /sys/class/drm/card0-Virtual-1/enabled 2>/dev/null)$(cat /sys/class/drm/card0-Virtual-1/dpms 2>/dev/null)")

try:
    q = Q(); t = Term()
    print("等待 live 就绪 ...", flush=True)
    if not t.wait_for(b"login:", 340):
        print("!! 无 login", flush=True); raise SystemExit(1)
    t.send("root\n"); time.sleep(4); t.drain(6)
    t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)

    print("停安装器 / 启会话", flush=True)
    print(t.run("systemctl stop properos-live-installer; sleep 2; chvt 1; "
                "systemctl unmask properos-session 2>/dev/null; "
                "systemctl restart properos-session; sleep 2; "
                "systemctl is-active properos-session", 40), flush=True)

    t0 = time.time()
    for i in range(11):
        time.sleep(45)
        nz = shot(q, f"t{i}")
        st = t.run(STATUS, 20).strip().replace("\n", " ")
        print(f"  +{int(time.time()-t0)}s  非黑 {nz}/5400   {st}", flush=True)

    print("\n=== plasmashell journal ===", flush=True)
    out = t.run("journalctl -b _COMM=plasmashell --no-pager | tail -60", 40)
    open(f"{OUT}/plasmashell.txt", "w").write(out)
    print(out.strip()[:4000], flush=True)

    print("\n=== kwin tail ===", flush=True)
    out = t.run("KP=$(pgrep -x kwin_wayland | head -1); journalctl -b _PID=$KP --no-pager | tail -25", 35)
    open(f"{OUT}/kwin.txt", "w").write(out)
    print(out.strip()[:2500], flush=True)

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
