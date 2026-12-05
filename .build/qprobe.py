#!/usr/bin/env python3
"""只做一件事：把访客里 DRM 设备的 sysfs 事实抓清楚，确定怎么识别虚拟 GPU。"""
import json, os, shutil, socket, subprocess, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/verify10"
SER = 4469
QMP = "/tmp/qmp-x.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-x.fd"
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


def say(t, title, cmd, tmo=25):
    out = t.run(cmd, tmo)
    open(f"{OUT}/{title}.txt", "w").write(out)
    print(f"\n===== {title} =====\n{out.strip()[:1800]}", flush=True)

try:
    q = Q(); t = Term()
    print("等待 live 就绪 ...", flush=True)
    if not t.wait_for(b"login:", 340):
        print("!! 无 login", flush=True); raise SystemExit(1)
    t.send("root\n"); time.sleep(4); t.drain(6)
    t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)

    say(t, "01-links", "ls -l /sys/class/drm/ | head -12")
    say(t, "02-uevent", "echo '--- card0/device:'; readlink -f /sys/class/drm/card0/device; "
                        "echo '--- uevent:'; cat /sys/class/drm/card0/device/uevent")
    say(t, "03-parent", "P=/sys/class/drm/card0/device; echo '--- parent:'; readlink -f $P/..; "
                        "echo '--- parent uevent:'; cat $P/../uevent 2>/dev/null; "
                        "echo '--- driver link:'; readlink -f $P/driver; "
                        "echo '--- driver link up:'; readlink -f $P/../driver")
    say(t, "04-func", "drm_driver() { if [ -r /sys/class/drm/card0/device/uevent ]; then "
                      "sed -n 's/^DRIVER=//p' /sys/class/drm/card0/device/uevent 2>/dev/null | head -1; "
                      "fi; }; echo \"DRV=[$(drm_driver)]\"; echo \"PATH=$PATH\"; command -v sed head")
    say(t, "05-virtio", "ls -d /sys/bus/virtio/devices/* 2>/dev/null | head; "
                        "echo '--- drivers:'; ls /sys/bus/virtio/drivers/ 2>/dev/null | head -20; "
                        "echo '--- gpu dev uevent:'; cat /sys/bus/virtio/devices/*/uevent 2>/dev/null | grep -E 'DRIVER|virtio' | head -10")
    say(t, "06-script", "grep -n 'virtio_gpu' /usr/bin/properos-session; "
                        "sh -n /usr/bin/properos-session && echo syntax-ok; "
                        "md5sum /usr/bin/properos-session")
    say(t, "07-module", "cat /sys/class/drm/card0/device/uevent; echo '---'; "
                        "for f in /sys/class/drm/card0/device/modalias; do cat $f; done")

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
