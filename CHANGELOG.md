# Changelog

ProperOS 的版本变更记录。

- 系统标识：`ProperOS`
- 系统版本：`25.0.0`

## [25.0.0v8] - 2026-12-26

对应 issue #3（25.0.0v5 虚拟 GPU：Plasma 点不亮扫描输出、会话回落不彻底）
与 design-proposal/proloader-and-stboot.md v2.1（§13–§16 多卷组与分区感知启动）。

### 新增

- 多卷组启动（v2.1 §13–§14）：系统卷与数据卷各带一份
  `/etc/properos/volume.conf`（`volume_uuid` `role` `pair_data_uuid` /
  `pair_system_uuid` `esp_uuid` `slot` `kernel` `initrd` `bootloader`
  `version` `arch` `schema`）。ProLoader 扫描 `PARTNAME=properos-system` /
  `properos-data` / `properos-recovery` 分区，只把 `role=system` / `recovery`
  放进文本启动菜单（`version / arch / volume_uuid 短码`，恢复卷单独成组，
  `menu_timeout` 默认 5 秒）；`role=data` 只参与配对，永不引导。
- `ESP:/proloader/bootorder.conf` 的 `default_volume=<volume_uuid>` 决定默认卷；
  `properos-bootctl list` / `info <卷>` / `role <卷>` / `set-default <卷>` /
  `bless <卷>` 提供查询与选择接口，`set-default` 与 `bless` 只接受 `role=system`。
- 槽状态按卷隔离到 `ESP:/proloader/volumes/<volume_uuid>/slotstate`；旧版全局
  `proloader/slotstate` 在单卷首次升级时自动迁移，无 volume.conf 的设备继续走旧单卷路径。
- 数据卷配对：ProLoader 优先用系统卷的 `pair_data_uuid`（数据卷 PARTUUID）解析，
  其次用数据卷的 `pair_system_uuid` 反查，并通过 `PROPEROS_DATA` 交给 StBoot；
  `pair_data_uuid` 指向 system/recovery 卷时拒绝挂载。`/data/.pending-confirm` 带上
  `volume_uuid`，StBoot 下次启动补写到对应卷的 slotstate。
- 安装器卷组感知（v2.1 §15）：新装写入系统/数据卷 `volume.conf`、按卷 slotstate
  与 `bootorder.conf`；新增 `--reinstall <system卷>`（只格式化系统卷，保留配对
  数据卷及其 `volume_uuid` / `pair_data_uuid` / `schema`）、`--erase-data <data卷>`
  （只抹数据卷并重建空卷，保留 `volume_uuid` / `pair_system_uuid` / `schema`，
  重置 `/data/schema`）、`--erase-all` 与 `--allow-unknown-role` 显式确认开关。
  整盘新装若发现磁盘已有 ProperOS 卷组默认拒绝，必须显式确认或改用保留数据流程。
- 共享 `common/volume.c`：`volume_scan()`、`volume_read_conf()`、
  `volume_resolve_data()`、`volume_state_relpath()` 等；ProLoader / StBoot /
  bootctl / 安装器共用同一套角色过滤与配对规则。
- 新增 `system/src/tests/test_volume.c` 与 `test-volume-contract.sh`，覆盖
  volume.conf 解析、角色/配对过滤、按卷状态路径、跨组件契约与安装器安全流程。
- M4 Recovery TUI：连续 rescue 第 3 次起在交互控制台进入恢复菜单——重试启动
  （同时清 `a_tries`/`b_tries`/`rescue_count`）、回滚到另一槽并清除其 tries、
  恢复 shell（子进程，退出回菜单）、导出 `boot.log` 到 ESP、关机；
  `properos.recovery=1` 在加载本卷 slotstate 后直接进入恢复菜单，不再丢状态。
- M4/L4 引导耗时：ProLoader 每个阶段写 `boot stage: ... elapsed_ms=...` 到
  `boot.log`，移交前把 `last_boot_elapsed_ms` 写入本卷 slotstate；StBoot 的
  `/run/properos/boot.status` 增加 `elapsed_ms`、`volume`、`data`；
  `proloader status` / `properos-bootctl status` 显示 `last boot ms`。
- ProSD M2 配置库：`config.db` 按设计落地二进制格式（`PSDB` header + CRC32）、
  原子写 + `.bak` 备份 + 更高 schema 只读；实现 `CFG_GET` / `CFG_SET` / `CFG_DEL`
  （按主体归属 `app.<id>.*` / `system.*` / `ui.*` / `device.*`，写操作全量审计）；
  `libpro` 的 `pro_cfg_get_str` / `pro_cfg_set_str` 不再是 stub，从 PING 响应的
  第 4 参数取服务端 subject 并为 `app:` 主体自动补键前缀；PING 的健康字段会带上
  `degraded:config`；旧 `/data/home/.config/properos/system.conf` 首次启动一次性迁移。
  新增 `system/src/tests/test_cfgdb.c` 与 `test-prosd-contract.sh` 并挂进 `make test`。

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
  看门狗（`late_session_janitor`，12 × 5 秒）在退出本单元前跑完，只在真的
  拉起过 Plasma 时启用，避免误杀 systemd 重启后的新会话。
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
- StBoot 不再把带 volume.conf 的 `/data/etc` 误当成旧版 `/etc` 种子迁进
  overlay upper（否则数据卷的 `role=data` 会覆盖系统卷元数据）；旧种子迁移后
  也会移除混入的 `properos/volume.conf`。
- 补齐 v2.0 方案中的两处遗留：`/data` 的 ext4 以 `errors=remount-ro` 挂载（M5
  最低保障）；旧式无 volume.conf 的单卷兜底识别 GRUB 传入的 `root=PARTUUID=`
  （M10，多卷菜单仍以选中的 volume.conf 为准）。

### 测试

- 新增 `system/src/tests/test-session-script.sh`：`pkill -x startplasma*`
  残留守卫、扫描输出判定（primary 点亮 / 只有 cursor / CRTC 未激活 /
  plane 无名字 / 无 state）、`--cleanup` 缺 prokmg 兜底、安装器空密码三件套；
  已挂进 `make test`。
- 修复 `test-session-script.sh` 在 `set -o pipefail` 下 `sed | grep -q` 提前
  退出触发 SIGPIPE 的偶发失败；改为先生成去注释临时文件再断言。
- 新增多卷组单元/契约测试并挂进 `make test`（`volume`、`volume-contract`），
  新增 60 秒迟到进程看门狗断言。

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
