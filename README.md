# ProperOS 25.0.0 "Two Dot Five"

---

> 软件设计方案
> - [**design-proposal**](/design-proposal)

---

系统源码、Linux 内核源码、
应用源码、官网工程、构建脚本、安装器、overlay、文档、内核产物一次性齐全。

## 一、目录结构
```text
system/                       系统本体（原 properos-2.5 仓库）
  src/                        引导（ProLoader/StBoot/bootctl）、properd、prosd、libpro、
                              prokmg、sudo-gate（C / 汇编）
  build/arch/arm64/           构建流水线：00-env → 10-kernel → 20-rootfs →
                              30-initramfs → 40-image → 50-iso
  installer/                  控制台安装器（whiptail，install.sh）与 live init/单元
  overlay/                    写入镜像的 etc/usr 定制文件（os-release、session、apt 等）
  tools/                      mok-enroll.sh（MOK 登记）、package-source.sh
  docs/                       设计与验证文档
  kernel/                     内核配置（properos_25.0.0_arm64_defconfig 等）
  site/                       官网工程（Node.js + EJS，npm start 运行）
  container/                  容器相关资源
  dist/kernel/                内核构建产物（Image 与 config）

kernel/arm64/                 实际用于 arm64 构建的 Linux 7.3.6 源码树
  .config                     arm64 实际构建配置
  （已剔除 *.o/*.a/*.cmd/*.d/*.ko/vmlinux 等编译中间物）

kernel/host/                  同版本 Linux 7.3.6 宿主（x86）源码树
  Makefile / Kconfig / COPYING / CREDITS / MAINTAINERS / .config / LICENSES/
  io_uring/ 以及 arch block certs crypto Documentation drivers fs include
  init ipc kernel lib mm net rust samples scripts security sound tools usr virt
  （同样剔除编译中间物，源码完整）

kernel/source-tarball/        linux-7.3.6.tar.xz（离线构建用原始源码包，156MB）

build-artifacts/              三个 initramfs 产物（host / arm64 / live-arm64），
                              含定制 init 脚本，可直接比对

vm-test/                      QEMU 验证脚本（vmlib.py、probe-*.py、test-*.py、
                              install-plasma.sh、rebuild-25.sh）
```


## 二、有意排除的内容（非源码，可重建）

```text
site/node_modules/            npm 依赖，执行 npm install 恢复
dist/*.iso  dist/*.img        发行产物，单独交付，
                              不进 Git（GitHub 单文件上限 100MB，建议放 Release）
*.qcow2  payload*.img  *.fd   QEMU 测试用硬盘与固件变量，测试时临时创建
cache/                       下载缓存（内核源码包已单列到 kernel/source-tarball/）
rootfs/ rootfs-arm64/         由 20-rootfs.sh + debootstrap 生成的根文件系统
                              （2.4GB，非源码，脚本可完整重建）
img-stage-arm64/ iso-stage-arm64/ iso-auto/ isofix/ iso/
                              打包中间目录，由 40-image.sh / 50-iso.sh 生成
*.o *.a *.cmd *.d *.ko vmlinux  编译中间物
日志、临时脚本输出             *.log 等
```

## 三、重建方式

1. 系统组件（需 aarch64-linux-gnu- 交叉工具链）
     ```bash
     cd system/src && make ARCH=arm64
     ```

2. 内核
     ```bash
     export KERNEL_SRC_ARM64=<本包>/kernel/arm64
     bash system/build/arch/arm64/10-kernel.sh
     ```

3. 根文件系统 / 镜像 / ISO（需 root）
     ```bash
     sudo bash system/build/arch/arm64/all.sh      # 或分步执行：
     sudo bash system/build/arch/arm64/20-rootfs.sh
     sudo bash system/build/arch/arm64/30-initramfs.sh
     sudo bash system/build/arch/arm64/40-image.sh
     sudo bash system/build/arch/arm64/50-iso.sh
     ```

   在 WSL2 里构建时建议把仓库复制到 ext4（`~/po25`）而不是 `/mnt/c|e`，
   构建需要 root，测试不需要：`bash system/src/tests/run-tests.sh`。

   本轮修复与测试记录见 `[system/docs/12-缺陷修复与回归测试.md](/system/docs/12-缺陷修复与回归测试.md)`。

4. 官网
     ```bash
     cd system/site && npm install && npm start        # 或 npm run export 静态导出
     ```

## 四、ProLoader 安全开关、账户与软件来源

- **引导链解锁**：ESP 上的 `/proloader/unlock` 需通过本机设备码 + HMAC 校验，
  只有校验通过才设置 `PROPEROS_UNLOCKED`，并在启动日志给出红色警告；未解锁时
  StBoot 关闭 root 密码/控制台入口。当前 `proloader` 命令行保留 `verify` / `status`。
- **sudo 门禁**：默认禁止提权；只有引导链确认已解锁才放行 `sudo`。
- **强制普通账户**：安装器必须创建管理员账户，root 仅保留空密码兜底。
- **软件来源**：系统本体与应用统一来自 Debian trixie 的 `apt` / KDE；自研应用
  运行时 `papp` 与包管理器 `ppkg`（`.ppkg`/`.papp`）已移除，Discover 走
  PackageKit + apt 后端。
- **云端后端**：`system/server/`（Python 标准库，0.0.0.0:9790）提供账户、
  ProLoader 解锁密钥、应用商店与 `/ht_admin` 管理后台；首次启动打印临时
  管理密钥并强制改密，其他路径 302 到 [**https://www.520world.top**](https://www.520world.top)。
- **官网账户**：[**system/site/account.html**](/system/site/account.html) 对接 [**https://yunserverapi.520world.top**](https://yunserverapi.520world.top)；
  后端可通过 `CDIFIT_MODE=proxy` 对接 [**https://www.cdifit.cn**](https://www.cdifit.cn)
  的登录/用户信息/OAuth API（[**https://docs.cdifit.com**](https://docs.cdifit.com) 仅为文档站）。
- **多卷组启动**：系统卷与数据卷在 `/etc/properos/volume.conf` 声明
  `role` 与配对关系，ProLoader 按 ESP 的 `proloader/bootorder.conf` 选择默认卷，
  多卷时显示可交互文本启动菜单；`properos-bootctl list / info / role / set-default / bless`
  管理卷组。安装器支持保留数据卷重装系统卷（`--reinstall`）与只抹数据卷
  （`--erase-data`），详见 `system/docs/03-构建安装与使用.md`。

完整说明与验证记录见 [**system/docs/03-构建安装与使用.md**](/system/docs/03-构建安装与使用.md) 与
[**system/docs/13-ProLoader解锁与云端账户.md**](/system/docs/13-ProLoader解锁与云端账户.md)。

## 五、版本

当前发布标识：**25.0.0v8**（系统标识/版本仍为 `ProperOS 25.0.0`）

ProperOS 25.0.0 (Two Dot Five) · arm64 · Debian trixie 基底 · Plasma Mobile 6.3.6
Linux 7.3.6 · 引导 ProLoader / GRUB EFI · 包管理 apt · 应用 Debian/KDE
