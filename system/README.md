# ProperOS 25.0.0 Mobile

面向手机的 Linux 发行版：**ARM64** 为主。自研的是引导链与服务层（ProLoader / StBoot / bootctl / properd / prosd / prokmg），**界面与系统软件一律来自 Debian/KDE**：桌面是 Plasma Mobile 本体（KWin + mobileshell），包管理器就是 `apt`（没有任何拦截与自研包格式）。安装器是 whiptail 控制台向导；无 GPU 时 KWin 用 llvmpipe 软件渲染。

- 开发者：**ByUsi Studio · 北啊呢**
- 应用包名前缀：`miao.byusistudio.***`
- 内核：**Linux 7.3.6**（LTS 主线，自编配置）
- 安装器：**图形向导**（触摸 / 键盘可操作），默认 root，**root 密码可留空**；无 framebuffer 时自动回退文本向导
- 容器：rootful podman + netavark + cgroup v2（overylay 存储）

---

## 1. 交付物

| 文件 | 大小 | 说明 |
|---|---|---|
| `dist/ProperOS-25.0.0-arm64.iso` | 752 MB | **ARM64 安装 ISO**（UEFI El Torito），图形安装向导，可刻盘 / dd 到 U 盘 / 挂虚拟机光驱 |
| `dist/ProperOS-25.0.0-arm64.iso.sha256` | — | ISO 校验值 |
| `dist/ProperOS-25.0.0-arm64.img` | 7.3 GB | **ARM64 预装磁盘镜像**，GPT 三分区（ESP + 只读系统 + /data），UEFI 直接启动，可 dd 到手机 / eMMC / SD / U 盘 |
| `dist/ProperOS-25.0.0-arm64.img.sha256` | — | 镜像校验值 |
| `dist/ProperOS-25.0.0-source.zip` | 2.9 MB | **全部源码**（`src/`、`installer/`、`build/`、`overlay/`、`tools/`、`docs/`、内核 defconfig），不含二进制产物 |
| `dist/ProperOS-25.0.0-source.zip.sha256` | — | 源码包校验值 |
| `dist/kernel/Image-properos-25.0.0` | 50 MB | ARM64 内核（容器 / 网络 / 显示 / 触摸 / 存储驱动全部内建，无需 initrd 加载模块） |
| `dist/kernel/config-25.0.0-properos-arm64` | 239 KB | 完整内核配置 |

仓库内目录：

| 目录 | 内容 |
|---|---|
| `src/` | 原生组件 C / 汇编源码：`proloader` `stboot` `bootctl` `properd` `prosd` `prokmg` `sudo-gate` `common` `tests` |
| `src/common/` | 公共库：SHA-256、解锁记录、日志与配置解析 |
| `src/prokmg/` | 进程匹配与清理（会话收尸，替代 `pkill -x`） |
| `installer/` | 安装脚本（分区/格式化/拷贝）与 whiptail 向导、live init、控制台字体 |
| `build/` | 可复现构建脚本，`build/arch/arm64/*.sh` 五步出镜像 |
| `overlay/` | 系统根叠加层：systemd 单元、会话启动器、网络/时区/firstboot、EFI 引导器 |
| `tools/` | Secure Boot MOK 登记（`mok-enroll.sh`）、源码打包（`package-source.sh`） |
| `server/` | Python 后端：注册/登录、应用商店、`/ht_admin` 管理后台（0.0.0.0:9790） |
| `docs/` | 架构、构建、验证记录、设备移植，以及 `screenshots/` 实机截图 |
| `site/` | 官网工程（Vue + Vite，`npm run dev` / `npm run build`） |

图形部分只有一套实现：KWin（Wayland）合成 + Plasma Mobile 外壳，
系统不再自带自绘图形层或 framebuffer 桌面。桌面、会话与安装器的说明见
`docs/08-图形界面与桌面实现.md` 与 `docs/09-桌面与会话.md`。

安装器、桌面与各系统应用的截图见 `docs/screenshots/`。

## 1.1 官网

`site/` 可直接部署，不需要打包工具：

```bash
# 本地预览（在仓库根执行，下载链接指向 ../dist/）
python3 -m http.server 8848
# 打开 http://127.0.0.1:8848/site/

# 部署：把 site/ 的内容放到站点根，dist/ 放在站点根的上一级
# 即 https://example.com/  ← site/*
#    https://example.com/dist/  ← dist/*
```

页面结构：首屏、六项特性、五层架构、六帧安装向导、八个应用截图、三个下载入口、三条上手路径、已知限制。图片为 WebP，总计约 300 KB；字体走系统栈，离线环境不会白屏。

官网新增 `account.html` 账户入口，登录/注册调用 `yunserverapi.520world.top`；
后端再由 `CDIFIT_MODE=proxy` 对接 `docs.cdifit.com` 账户 API。详见
`docs/13-ProLoader解锁与云端账户.md` 与 `server/README.md`。

## 2. 架构分层

```text
  ┌─ 界面层 ───────────────────────────────────────────────
  │  桌面    Plasma Mobile（KDE mobileshell + KWin Wayland）
  │  会话    properos-session（systemd 拉起，失败重试，无 fallback）
  │  安装器  whiptail 控制台向导（installer/install.sh）
  │  应用    Wayland 客户端，`.desktop` 注册进 Plasma 抽屉
  ├─ 系统层 ───────────────────────────────────────────────
  │  properd  服务/应用管理器（Unix socket，崩溃重启）
  │  apt      Debian trixie 源，默认包管理器（/usr 落 /data overlay）
  ├─ 运行层 ───────────────────────────────────────────────
  │  systemd + podman（rootful、netavark、overlay、cgroup v2）
  ├─ 引导层 ───────────────────────────────────────────────
  │  StBoot    挂载 /data，首启播种 /etc /var /home，可写叠加
  │  ProLoader A/B 槽选择、SHA-256 校验、失败回滚、应急 shell
  │  GRUB 2.06 (arm64-efi) → Linux 7.3.6
  └────────────────────────────────────────────────────────
```

与原始 ProperOS 2 概念的对应关系：

| 原始概念（iApp 应用） | 25.0.0 实现 |
|---|---|
| ProLoader（切界面的 Activity） | `src/proloader`：initramfs 第一阶段，槽选择/校验/挂载 |
| StBoot（第二段初始化） | `src/stboot`：数据分区、首启播种、switch_root |
| system.myu / core.myu | `properd` + systemd 单元 |
| 系统包 | `apt` / `dpkg`（Debian trixie 源）；安装文件落在 `/data` 的 `/usr` overlay 上 |
| 应用 | Debian/KDE 应用包自带 `.desktop`，Plasma 抽屉直接可见；应用作为普通 Wayland 客户端开窗口 |
| 内核与引导 | 由 ProLoader/bootctl 管理；`apt` 用 pin 拒绝 `linux-image-*` / `grub-*` 覆盖引导链 |
| Termux 终端 | 终端应用：openpty + 登录 shell，VT100 解析、256 色、回看与触摸键盘 |

## 3. 分区布局

| 分区 | 大小 | 类型 | 挂载 |
|---|---|---|---|
| 1 `properos-esp` | 256 MiB | FAT32 | `/boot/efi`（内核、initramfs、ProLoader 状态） |
| 2 `properos-system` | 3–4 GiB | ext4 | `/`（只读挂载由 ProLoader 完成） |
| 3 `properos-data` | 剩余 | ext4 | `/data`（应用、用户数据、可写层） |

ARM64 无 BIOS 兼容分区；AMD64 额外有 1 MiB `bios_grub`。

## 4. 烧写与首次启动

```bash
# 方式一：直接烧写预装镜像（UEFI 固件设备：postmarketOS 设备、树莓派 4 UEFI、QEMU virt）
sudo dd if=ProperOS-25.0.0-arm64.img of=/dev/sdX bs=4M status=progress oflag=sync

# 方式二：烧写安装 ISO，走图形安装向导（推荐，可自选磁盘与 root 密码）
sudo dd if=ProperOS-25.0.0-arm64.iso of=/dev/sdX bs=4M status=progress oflag=sync
# 或刻录为光盘 / 挂到虚拟机光驱

# 启动后默认进入 root（安装/镜像默认无密码）
```

在 QEMU 中体验 ARM64：

```bash
# 预装镜像直接启动（-vnc 换成 -display gtk 可开窗口；键盘必须显式挂
# virtio-keyboard-pci，否则 ARM virt 机器上没有可用键盘设备）
qemu-system-aarch64 -M virt -cpu cortex-a72 -m 2048 -smp 2 \
  -drive if=pflash,format=raw,file=/usr/share/AAVMF/AAVMF_CODE.fd,readonly=on \
  -drive if=none,file=ProperOS-25.0.0-arm64.img,format=raw,id=hd0 \
  -device virtio-blk-device,drive=hd0 \
  -device virtio-gpu-pci -device virtio-keyboard-pci -device virtio-tablet-pci \
  -netdev user,id=n0 -device virtio-net-device,netdev=n0 \
  -vnc 127.0.0.1:0

# 从 ISO 启动安装器（光驱用 virtio-scsi + scsi-cd，El Torito 才认）
qemu-system-aarch64 -M virt -cpu cortex-a72 -m 2048 -smp 2 \
  -drive if=pflash,format=raw,file=/usr/share/AAVMF/AAVMF_CODE.fd,readonly=on \
  -drive if=none,file=ProperOS-25.0.0-arm64.iso,format=raw,media=cdrom,readonly=on,id=cd0 \
  -device virtio-scsi-device -device scsi-cd,drive=cd0 \
  -drive if=none,file=target.img,format=raw,id=hd0 \
  -device virtio-blk-device,drive=hd0 \
  -device virtio-gpu-pci -device virtio-keyboard-pci -device virtio-tablet-pci \
  -vnc 127.0.0.1:0 -boot d
```

## 5. 安装器（Ubuntu 风格图形向导）

从 ISO 启动后自动进入图形安装器，四步走完，触摸 / 键盘都能操作：

1. **欢迎** — 版本、架构、特性摘要
2. **安装位置** — 整盘清除 / 手动分区，目标磁盘单选，分区预览条
3. **账户与设备** — 设备名称、**root 密码（可留空）**、不设密码勾选框
4. **确认** — 汇总后写入，进度分七段：分区 → 格式化 → 挂载 → 拷贝 → 配置 → 引导 → 同步

root 密码留空时不设密码，`tty1` 自动登录并直接进桌面；

无人值守：

```bash
properos-install --disk /dev/mmcblk0 --yes --blank-password
# 或内核参数
properos.autoinstall=/dev/mmcblk0 properos.blankpass=1
```

## 6. 开发一个应用（.ppkg）

应用就是一个普通程序 + 一条 `.desktop`：在 KWin 会话里作为 Wayland 客户端
开窗口，没有中间层运行时，也没有声明式 UI。

```bash
# 目录结构 = 装到目标系统的文件树
mkdir -p myapp/opt/properos/apps/myapp myapp/usr/share/applications
cp myapp.bin myapp/opt/properos/apps/myapp/
cat > myapp/usr/share/applications/properos-myapp.desktop <<'EOF'
[Desktop Entry]
Type=Application
Name=示例
Exec=/opt/properos/apps/myapp/myapp.bin
Icon=application-x-executable
Categories=Utility;
EOF

ppkg build myapp myapp.ppkg      # PKGINFO + FILES + payload/
ppkg verify myapp.ppkg           # 逐文件 SHA-256
sudo ppkg install myapp.ppkg     # → /opt/properos/apps/myapp
```

`payload/` 里的文件按原路径落地，所以「装应用」与「装系统组件」是同一条路径；
`.desktop` 落在 `/usr/share/applications` 后，Plasma 的应用抽屉直接可见。

## 7. 常用命令

```bash
proloader status                 # ProLoader 解锁状态（0=已解锁）
proloader device-id              # 设备码，用于换取官方解锁密钥
proloader unlock                 # 图形弹窗输入官方注册服务器密钥

properos-bootctl status          # A/B 槽状态
properos-bootctl mark-good       # 标记本次启动成功（首启已自动执行）
properos-bootctl rollback        # 回滚到另一槽
properos-bootctl sync            # 把当前槽复制到另一槽（补 B 槽）

properos-app /opt/properos/apps/clock                # 直接运行已装应用
properos-mok-enroll              # 生成 MOK 密钥并签名引导器（Secure Boot）

papp install hello.papp          # 安装应用
papp list                        # 已安装应用
papp run miao.byusistudio.hello  # 沙箱运行（uid 10000，无网络）
papp pack ./myapp myapp.papp     # 打包

ppkg install foo.ppkg            # 系统包
ppkg verify foo.ppkg             # 哈希 + 签名校验
ppkg list

properd status properd           # 服务状态（socket: /run/properd.sock）
podman run --rm -p 8080:80 nginx:alpine
```

## 8. 从源码构建

```bash
# 依赖：gcc-aarch64-linux-gnu qemu-user-static debootstrap grub-efi-arm64-bin
# 可选：生成应用商店签名密钥，并把公钥装进镜像
bash tools/store-keygen.sh build/keys
export STORE_PUB=$PWD/build/keys/store.pub

# 原生应用默认随 20-rootfs 构建并覆盖 JSON UI；如只想构建应用：
# bash build/arch/arm64/25-native-apps.sh

sudo bash build/arch/arm64/all.sh
```

分步：

```bash
sudo bash build/arch/arm64/10-kernel.sh       # 交叉编译内核（约 20 分钟）
sudo bash build/arch/arm64/20-rootfs.sh       # debootstrap + 组件安装
sudo bash build/arch/arm64/30-initramfs.sh
sudo bash build/arch/arm64/40-image.sh        # 组装 GPT 镜像
sudo bash build/arch/arm64/50-iso.sh          # 生成安装 ISO
```

`build/` 下的 `10-kernel.sh`…`90-test.sh` 是早期 amd64 流程，arm64 请使用
`build/arch/arm64/`。

### 在 WSL2 里构建

- 构建需要 root（debootstrap/chroot/loop 挂载）：`wsl -d Ubuntu -u root` 进入，
  或在命令前加 `sudo`。
- 仓库放在 `/mnt/e/...` 时，drvfs 不保留完整权限位且 IO 很慢。建议先
  `cp -a /mnt/e/ByUsi/Projects/ProperOS_2.5 ~/po25`，在 `~/po25` 里构建；
  并设置 `WORK=$HOME/po25-build`（非 root 时脚本会自动选这个默认值）。
- 需要 `qemu-user-binfmt`（Ubuntu 26.04 起 `qemu-user-static` 已改为该包名），
  否则 aarch64 chroot 里的 apt 无法执行。
- 单元测试不依赖 root：`bash src/tests/run-tests.sh`（gcc + ASan/UBSan）。

## 9. 已知限制

| 项 | 现状 | 处理方式 |
|---|---|---|
| **Secure Boot** | 引导器自签，未购买微软 UEFI CA 签名 | 已提供 `properos-mok-enroll`：生成 MOK 密钥 → `sbsign` 签 `BOOTAA64.EFI` → `mokutil --import` 登记进固件，之后可重新打开 Secure Boot。不想登记就在固件里关掉 |
| **设备树** | 通用镜像面向 QEMU virt 与已跑 UEFI 的设备 | 真机（U-Boot 或固件不提供 DTB）构建时加 `PROPEROS_DTB=board.dtb bash build/arch/arm64/40-image.sh`，DTB 会写进 `/dtb/board.dtb` 并由 GRUB 的 `devicetree` 加载 |
| **A/B 槽** | 安装器只填充 A 槽 | `properos-bootctl sync` 把活动槽的 `Image`/`initramfs.img`/`SHA256SUMS` 复制到另一槽并标记 good，之后 `set-active b` 即可从 B 启动；OTA 沿用同一命令 |
| **中文控制台** | 图形界面全中文；纯文本控制台仍是 ASCII | Linux 内核控制台字体上限 512 字形，放不下 CJK，无法真正解决；控制台要保持英文，中文交互统一走图形界面（安装器、桌面、应用） |
| **中文界面字体** | 内置 Noto Sans CJK 灰度图集（3920 字） | 不依赖系统字体，离线可用；生僻字会走逐像素降采样回退，笔画偏软 |
| **刷新方式** | fbdev 路径每帧 `pan_display` | 无 GPU 用户态，整屏重绘 25–40 ms（720×1280）；壁纸做了缓存，实际每帧只做一次 memcpy |
| **软件来源** | 全部来自 Debian/KDE | `apt` 直连 Debian 源；内核/引导包被 pin 到 -1，避免覆盖自行构建的 `/boot` 与 ESP |
| **TCG 环境** | QEMU 无 KVM 时性能约 1/10 | 真机应使用 KVM；图形界面在 TCG 下仍可用，只是滑动动画掉帧 |

## 10. 许可

GPL-2.0（内核与自有组件），详见 `NOTICE`。
