# Changelog

ProperOS 的版本变更记录。

- 系统标识：`ProperOS`
- 系统版本：`25.0.0`

## [未发布]

对应 issue #3（25.0.0v5 虚拟 GPU：Plasma 点不亮扫描输出、会话回落不彻底）。

### 变更

- 移除 `system/src/shell` 与 `system/src/gfx` 两个自绘图形栈组件，彻底拥抱
  KWin + Wayland：桌面只有 Plasma Mobile（mobileshell）一条路径，绘制交给
  KWin 的 DRM/EGL 后端，输入交给合成器与 Maliit 系统输入法，不再维护
  framebuffer 直绘、evdev 抽象与即时模式控件这套平行的桌面栈。
- `properos-session` 的 `start_shell` 更名为 `session_fail`：KWin 起不来时只记
  日志并退出，交由 systemd 重试，不再切换到任何 fallback 桌面。
- 源码打包脚本不再收录 `apps/`（原生应用已在 25.0.0 开发线中移除）。

### 修复

- 虚拟 GPU（virtio-gpu / qxl / bochs / vmwgfx / vboxvideo / vkms）不再短路到
  framebuffer：无 virgl 时 KWin 会退回 legacy `setcrtc`，进程全都健康、
  `dpms` 也是 `On`，但 primary plane 没内容，表现就是 crosvm / QEMU 上的
  「黑屏 + 鼠标」。现在由看门狗按 plane 几何判定，点不亮就退出重试，
  并打印「宿主未开 virgl」的具体建议。
- 会话失败改为「进程真退出 + 迟到进程再收一次尸」：`session_fail` 清理后
  等 KWin 真正退出再退出本单元，并留 60 秒看门狗，处理
  `startplasma-wayland` 在前几秒 fork 出来的新 KWin 抢 DRM master 的问题。
- `drm_is_on()` 不再只看 connector `dpms`，也不再按 plane 名字找 `primary`：
  virtio-gpu 这类驱动用 `drm_universal_plane_init(..., NULL)` 建平面，内核把
  它命名成 `plane-31`，按名字判永远「无法判定」，于是被当成亮着，黑屏永不
  触发。改为按几何判：`fb > 0` + 挂在已激活 CRTC 上 + `crtc-pos` 面积 ≥ 320×240
  才算扫描输出（cursor 只有 64×64，正好排除）。旧内核无 `crtc-pos` 时退回
  按名字判，两者都拿不到才放行，避免误判真机。失败时把各输出 `status`/`dpms`
  与 plane 摘要写进 journal。
- 就绪超时不再给虚拟 GPU 开短超时（原为 90 秒）：issue #3 在 QEMU/TCG 上实测
  KWin 需 3 分钟，90 秒会在 KWin 初始化途中判定失败并清理，迟到的
  `startplasma-wayland` 又拉起新 KWin 抢 DRM master，恰好复现「进程并存 +
  黑屏」。现统一 240 秒，plasmashell 等待时间也提到 240 秒并可用
  `PROPEROS_PLASMA_SHELL_TIMEOUT` 覆盖。虚拟 GPU 上失败时额外打印
  「宿主未开 virgl」与 `virtio-gpu-gl-pci` / crosvm `--gpu` 的具体建议。
- `properos-session.service` 的 `ExecStop` 不再用 `pkill -x startplasmamobile`
  / `pkill -x startplasma-wayland`：`comm` 被内核截断到 15 字节，这两个名字
  永远零匹配。统一改为 `properos-session --cleanup`（prokmg 匹配 + pkill -f 兜底）。
- `cleanup_session` / 存活探测 / `wait_kwin_gone` 增加 prokmg 缺失时的
  `pkill -f` + `pgrep` 兜底，镜像漏装 `/usr/bin/prokmg` 也不会退化成「杀了等于没杀」。
- 安装器空密码 root 真正落地并自检：`passwd -d` 失败时直接清空 `/etc/shadow`
  口令字段、确保 PAM `pam_unix` 带 `nullok`、把 `ttyAMA0`/`ttyS*`/`console`
  写进 `/etc/securetty`（`pam_securetty` 正是限制空密码在哪些终端可用）。
  原来 `passwd -d` 的失败被 `|| true` 吞掉，串口上 `root` + 空密码一直是
  `Login incorrect`。

### 测试

- 新增 `system/src/tests/test-session-script.sh`：`pkill -x startplasma*`
  残留守卫、扫描输出判定（primary 点亮 / 只有 cursor / CRTC 未激活 /
  plane 无名字 / 无 state）、`--cleanup` 缺 prokmg 兜底、安装器空密码三件套；
  已挂进 `make test`。

## [25.0.0v3] - 2026-12-06

### 新增

- 原生应用接入 Wayland `zwp_text_input_v3` 与 `wl_keyboard`：输入框直接使用
  KWin 拉起的 Maliit 系统输入法，支持中文候选、多语言与输入法自带皮肤；
  `properos-app`、终端以及消息/文件/时钟等原生 C 应用统一走这条路径。
- 新增 `src/gfx/proto/text-input-unstable-v3` 客户端协议实现。
- 桌面基线升级到 Debian trixie / Plasma 6.3.6，移动外壳改为
  `org.kde.plasma.mobileshell`。

### 修复

- 修复 `apt install` 绕过 `deb → .ppkg` 转换的问题：`dpkg-shim` 现在扫描完整
  参数表识别 `--unpack` / `-i`，兼容 apt 把 `--status-fd`、`--force-*` 放在
  动作前面的调用方式，并展开 `--recursive` 临时目录。
- 修复原生应用运行在 Wayland 下仍直接读 evdev、收不到合成器键盘与系统输入法
  事件的问题；统一改为 `wl_poll_events()`。
- 修复 KWin 输入法配置：`InputMethod` 改为 Maliit 的 `.desktop` 路径，旧值
  `maliit-keyboard` 不会真正启动输入法。
- 修复 `plasmashellrc` 可能落到空白 `org.kde.plasma.nano` 导致黑屏的问题，
  启动时固定为 mobileshell。
- 虚拟 GPU（virtio-gpu / qxl / bochs 等）不再直接跳过 Plasma：先尝试
  KWin/Wayland，超时仍未点亮输出再回落 framebuffer。

### 变更

- `properos-session` 改用 `startplasmamobile`，`KDE_SESSION_VERSION` 按实际
  Plasma 主版本设置；不再向 `startplasma-wayland` 传无效的 `--inputmethod`。
- ARM64 构建增加 rootfs suite 校验：旧 bookworm rootfs 会直接报错并要求重新
  debootstrap，避免 Qt5/Qt6 与 glibc 混装。
- README、NOTICE、官网站点与相关文档同步 Debian trixie / Plasma Mobile 6.3。

### 兼容性说明

- 系统标识仍为 `ProperOS`，`PROPEROS_VERSION`、`/etc/os-release` 中的版本仍为
  `25.0.0`；`25.0.0v3` 仅作为 GitHub Release 的发布标识/标签使用。
- 从 25.0.0 旧 rootfs 升级时请删除 rootfs 后重新 debootstrap，再重新构建镜像。
