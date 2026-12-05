#!/usr/bin/env python3
"""在容器内用 QEMU 复现 ProperOS 启动，抓串口日志 + 截图 + 图形栈状态。"""
import json, os, socket, subprocess, sys, time

ISO = "/build/repo/dist/ProperOS-25.0.0-arm64.iso"
OUT = "/build/shots"
SER_PORT = 4456
QMP = "/tmp/qmp-t.sock"
W, H = 720, 1280

os.makedirs(OUT, exist_ok=True)
if os.path.exists(QMP):
    os.unlink(QMP)
varsf = "/tmp/AAVMF_VARS-t.fd"
import shutil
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
    "-serial", f"tcp:127.0.0.1:{SER_PORT},server,nowait",
    "-qmp", f"unix:{QMP},server,nowait",
    "-display", "none",
    "-nic", "none",
]
print("启动 QEMU ...", flush=True)
p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def qmp():
    for _ in range(60):
        if os.path.exists(QMP):
            s = socket.socket(socket.AF_UNIX)
            try:
                s.connect(QMP)
                s.settimeout(15)
                return s
            except OSError:
                s.close()
        time.sleep(0.2)
    raise SystemExit("qmp 连接失败")


class Q:
    def __init__(self):
        self.s = qmp()
        self.buf = b""
        self.read()
        self.cmd("qmp_capabilities")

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
    try:
        from PIL import Image
        im = Image.open(path).convert("RGB")
        small = im.resize((80, 50)).getdata()
        nz = sum(1 for c in small if sum(c) > 30)
        im.save(f"{OUT}/{name}.png")
        print(f"  截图 {name}: {im.size} 非黑像素 {nz}/4000", flush=True)
        return nz
    except Exception as e:
        print(f"  截图 {name} 失败: {e}", flush=True)
        return -1


class Term:
    def __init__(self):
        self.s = None
        for _ in range(20):
            try:
                self.s = socket.create_connection(("127.0.0.1", SER_PORT), timeout=5)
                break
            except OSError:
                time.sleep(1)
        if not self.s:
            raise SystemExit("串口连接失败")
        self.s.settimeout(1)
        self.all = b""

    def drain(self, t=10):
        buf = b""
        end = time.time() + t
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

    def wait_for(self, needle, t=120):
        buf = b""
        end = time.time() + t
        while time.time() < end:
            try:
                d = self.s.recv(16384)
                if not d:
                    break
                buf += d
                self.all += d
                if needle in self.all:
                    return True
            except socket.timeout:
                continue
        return False

    def send(self, s):
        self.s.sendall(s.encode() if isinstance(s, str) else s)

    def run(self, cmd, t=20):
        self.send(f"\nprintf '<<B>>\\n'; {cmd}; printf '<<EOC>>\\n'\n")
        buf = ""
        end = time.time() + t
        while time.time() < end:
            buf += self.drain(1)
            if "<<EOC>>" in buf:
                break
        self.all += buf.encode()
        return buf.replace("\r", "").split("<<B>>")[-1].split("<<EOC>>")[0]


try:
    q = Q()
    t = Term()
    print("等待启动 ...", flush=True)
    for i, sec in enumerate([30, 60, 90, 120, 180, 240]):
        time.sleep(sec - (0 if i == 0 else [30, 60, 90, 120, 180, 240][i - 1]))
        shot(q, f"boot{i}")

    ok = t.wait_for(b"login:", 240)
    print(f"\n串口出现 login: {ok}", flush=True)
    if ok:
        t.send("root\n"); time.sleep(4); t.drain(6)
        t.send("stty -echo; export TERM=linux\n"); time.sleep(1); t.drain(2)
        print("\n=== 图形栈 ===", flush=True)
        print(t.run("ls -l /dev/dri 2>&1; ls /sys/class/drm/ 2>&1; "
                    "cat /sys/class/drm/card*/device/vendor 2>&1; "
                    "ls -l /dev/fb* 2>&1", 25), flush=True)
        print("\n=== dmesg 显示相关 ===", flush=True)
        print(t.run("dmesg | grep -iE 'efifb|simpledrm|sysfb|virtio_gpu|drm|fb0|Console' | head -40", 25), flush=True)
        print("\n=== 会话状态 ===", flush=True)
        print(t.run("systemctl is-active properos-session properos-shell 2>&1; "
                    "pgrep -a kwin_wayland; pgrep -a plasmashell; pgrep -a properos-shell", 25), flush=True)
        print("\n=== 会话日志 ===", flush=True)
        print(t.run("journalctl -b -u properos-session --no-pager | tail -30", 30), flush=True)
        shot(q, "after-login")
finally:
    with open("/build/serial-boot.log", "wb") as f:
        try:
            f.write(t.all)
        except Exception:
            pass
    p.terminate()
    try:
        p.wait(10)
    except Exception:
        p.kill()
    print("\n完成，串口日志 /build/serial-boot.log", flush=True)
