# ProLoader 解锁工具（proloader）

`proloader` 是运行在已安装 ProperOS 上的解锁命令。它向官方注册服务器校验
解锁密钥，通过后把解锁状态写入 ESP 的 `/proloader/unlock`，供 ProLoader
首阶段 / StBoot 判断是否已解锁。

## 文件

| 文件 | 说明 |
| --- | --- |
| `proloader_cmd.c` | 完整实现：设备码、终端/GUI 交互、curl 校验、ESP 挂载与状态写入 |
| `README.md` | 本文件 |

## 编译

在 `system/src/unlock/` 下：

```sh
gcc -O2 -std=gnu11 -DPROPEROS_WAYLAND \
    -I.. -I../gfx -I../common \
    -o proloader \
    proloader_cmd.c \
    ../gfx/gfx.c ../gfx/ui.c ../gfx/input.c ../gfx/wl.c \
    ../gfx/proto/xdg-shell-protocol.c \
    ../gfx/proto/text-input-unstable-v3-protocol.c \
    ../common/util.c ../common/sha256.c ../common/unlock_record.c \
    -lm -lwayland-client
```

不需要 Wayland 头文件时，可以只做非 Wayland 分支的语法检查：

```sh
gcc -fsyntax-only -std=gnu11 -DPROPEROS_WAYLAND=0 \
    -I.. -I../gfx -I../common proloader_cmd.c
```

主线 `system/src/Makefile` 已集成目标 `build/$(ARCH)/properos-proloader`，
安装为 `/usr/bin/proloader`。运行时依赖系统已安装的 `curl`（HTTPS 由 curl
子进程完成，不在本程序里实现 TLS）。

## 用法

```text
proloader                      # 打开图形解锁窗口（无图形环境时自动转终端）
proloader unlock               # 同上（解锁时必须设置 6 位数字回锁密码）
proloader relock               # 输入回锁密码，删除解锁记录
proloader status               # 打印解锁状态；0=已解锁，1=未解锁
proloader device-id            # 打印本机设备码
proloader --server <URL>       # 覆盖解锁服务器（root 调试用）
proloader --no-gui             # 强制终端交互
proloader --version | --help
```

服务器地址优先级：

```text
--server > /etc/properos/unlock.conf 的 server= > 默认值
```

环境变量不能改写服务器地址。

默认值：`https://yunserverapi.520world.top`。

设备码：按 `SoC/设备树 serial-number > DMI product_uuid > eMMC CID`
的顺序取硬件唯一标识，做 SHA-256 后取前 16 个十六进制字符转大写，按 `4-4-4-4`
分组，例如 `A1B2-C3D4-E5F6-7890`。设备码只依赖硬件，重启、重装、重建数据
分区后都保持不变；完全取不到硬件标识时（如部分虚拟机）使用固定兜底标识。

## 校验协议与兼容性

首选请求（任务约定的表单）：

```text
POST {server}/api/v1/unlock/verify
Content-Type: application/x-www-form-urlencoded

device_id=<设备码>&key=<密钥>
```

成功响应包含 `"ok":true` 时视为通过，并读取可选的 `key_id` / `user`
（也兼容仓库服务端的 `unlock_id` / `username`）。

仓库内 `system/server/app.py` 的同一接口读取 JSON 而不是表单；因此当服务端
明确返回 `invalid_json` / `empty_body` / `unsupported_media_type` 时，客户端
会用一次 JSON 请求重试：

```json
{"device_id":"A1B2-C3D4-E5F6-7890","key":"PR-XXXX-XXXX-XXXX-XXXX"}
```

失败时优先显示服务端 `message`，其次 `error`；网络层失败显示 curl 退出码与
友好提示，可继续重试。

## ESP 与解锁状态

挂载顺序：

1. `/boot/efi` 已挂载则直接使用；
2. 否则尝试 `/dev/disk/by-partlabel/properos-esp`；
3. 再回退到 `properos-bootctl` 的候选盘（`/dev/vda1`、`/dev/sda1`、
   `/dev/mmcblk0p1`、`/dev/nvme0n1p1`、`/dev/vdb1` 等）。

写入 `/boot/efi/proloader/unlock`（优先 0600，原子写 + fsync）：

```text
unlocked=1
epoch=1764331200
device=A1B2-C3D4-E5F6-7890
key_id=...
user=...
relock_salt=...
relock_hash=<sha256(salt|6 位回锁密码)>
mac=<HMAC-SHA256(device, 上面各行)>
```

ESP 在运行期只读挂载；解锁/回锁需要写入时临时 remount rw。
ProLoader 首阶段会重算 `mac` 并比对设备码，手工创建或复制到其他设备
的记录不会被当成已解锁。

挂载或写入失败不会静默成功：终端/图形界面都会显示具体错误并返回非 0。

## 测试

### 1. 不需要服务器的检查

```sh
./proloader device-id
./proloader --help
./proloader status; echo "exit=$?"
```

### 2. 本地 mock 服务器（终端模式）

```sh
# 在 /tmp/mock.py 起一个最小 mock，接受表单并返回成功
python3 - <<'PY'
from http.server import BaseHTTPRequestHandler, HTTPServer
class H(BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get('Content-Length', 0))
        body = self.rfile.read(n).decode()
        print('BODY:', body)
        data = b'{"ok":true,"key_id":"K-1","user":"tester"}'
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def log_message(self, *a): pass
HTTPServer(('127.0.0.1', 9790), H).serve_forever()
PY

# 另开终端（测试环境里 /boot/efi 可以是 tmpfs 或目录挂载）
sudo mkdir -p /boot/efi
sudo mount -t tmpfs tmpfs /boot/efi        # 容器/测试机常用；真机不要这样做
printf 'PR-AAAA-BBBB-CCCC-DDDD\n123456\n123456\n' | \
    ./proloader --no-gui --server http://127.0.0.1:9790
cat /boot/efi/proloader/unlock
./proloader status; echo "exit=$?"         # 期望 0
printf '123456\n' | ./proloader --no-gui relock   # 回锁
./proloader status; echo "exit=$?"         # 期望 1
```

### 3. 图形界面

在有 Wayland 会话（`WAYLAND_DISPLAY` / `XDG_RUNTIME_DIR`）或 `/dev/fb0`
的环境直接运行 `./proloader`；否则会自动回退到终端输入。`--no-gui` 可强制
终端模式。图形界面已按 720×1280 竖屏与 1280×800 横屏做过离屏渲染检查。

## 已知限制

- **图形环境**：Wayland 后端（`gfx/wl.c`）转发 pointer/touch/keyboard，
  并通过 text-input-v3 使用 KWin 的系统输入法；framebuffer/控制台路径仍然
  使用内置软键盘或 evdev 物理键盘。
- **权限**：挂载 ESP 与写 `/boot/efi` 通常需要 root（或 CAP_SYS_ADMIN）。
- **vfat 权限**：文件按 0600 创建；vfat 由挂载选项模拟权限，`chmod` 可能
  不生效，但不会因此把写失败误报为成功。
- **一次性密钥**：服务端在成功响应时可能已消费密钥；若随后 ESP 写入失败，
  重试同一密钥可能得到“已被使用”，需要重新申请。
- **成功页停留 2 秒**后自动退出 0；写入失败则留在界面并明确报错。
