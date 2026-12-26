/** 站点文案与结构化内容：集中维护，组件只负责呈现。 */

export const nav = [
  { label: '特性', to: { path: '/', hash: '#features' }, section: 'features' },
  { label: '架构', to: { path: '/', hash: '#stack' }, section: 'stack' },
  { label: '安装', to: { path: '/', hash: '#installer' }, section: 'installer' },
  { label: '应用', to: { path: '/', hash: '#apps' }, section: 'apps' },
  { label: '下载', to: { path: '/', hash: '#download' }, section: 'download' },
  { label: '上手', to: { path: '/', hash: '#start' }, section: 'start' },
  { label: '账户', to: { path: '/account' }, section: null },
  { label: '上传', to: { path: '/upload' }, section: null },
];

export const hero = {
  eyebrow: 'ARM64 · Linux 7.3.6 · KDE Plasma Mobile 6.3.6',
  title: ['把完整的 Linux', '装进口袋'],
  lede: 'ProperOS 25.0.0 Mobile 是面向 ARM64 移动设备的完整发行版。不是模拟器，也不是启动器：自研引导链、图形安装向导、真实的 Plasma 桌面，以及 11 个直接读取 `procfs`、`sysfs`、V4L2 的系统应用，全部在你的设备上运行。',
  primaryCta: '下载安装 ISO',
  secondaryCta: '查看上手步骤',
  meta: [
    { value: '770.58 MB', label: 'UEFI 安装镜像' },
    { value: '4 步', label: '图形安装向导' },
    { value: '11 个', label: '系统应用' },
    { value: 'GPL-2.0', label: '源码开放' },
  ],
  bootLog: [
    { state: 'ok', text: 'ProLoader · slot A verified' },
    { state: 'ok', text: 'StBoot · /data mounted' },
    { state: 'ok', text: 'plasma-mobile 6.3.6 · ready' },
    { state: 'ok', text: 'maliit · text-input-v3' },
  ],
};

export const stats = [
  { value: 'Linux 7.3.6', label: '自编 LTS 内核，驱动全内建' },
  { value: '3 分区', label: 'ESP / 只读系统 / 独立数据' },
  { value: 'A/B 双槽', label: '校验失败自动回滚' },
  { value: 'rootless 体验', label: '默认 root，密码可留空' },
];

export const features = [
  {
    id: 'plasma',
    icon: 'desktop',
    size: 'lg',
    title: '真正的 Plasma Mobile 桌面',
    body: '桌面是 KDE Plasma Mobile 本体：KWin 合成、mobileshell、QuickSettings 与抽屉。无 GPU 时由 Mesa 的 kms_swrast 软件渲染；没有 DRM 设备时会话直接失败重试，不再有 fallback 桌面。',
    ticks: ['会话由 systemd 拉起，`plasmashellrc` 锁定 mobileshell', '触摸 / 鼠标 / 键盘走 Wayland seat，输入框由 KWin 拉起 Maliit 系统输入法'],
  },
  {
    id: 'terminal',
    icon: 'terminal',
    size: 'lg',
    title: '真终端，不是回显框',
    body: '终端应用用 `posix_openpt` 开伪终端，`setsid` + `TIOCSCTTY` 起登录 shell，自己解析 VT100/xterm 转义序列，支持 256 色、光标控制、滚动区与 1000 行回看。',
    ticks: ['UTF-8 增量解码，CJK 双宽对齐', '内置六行触摸键盘，Ctrl 粘滞'],
    terminal: [
      { type: 'prompt', text: 'uname -a' },
      { type: 'out', text: 'Linux properos 7.3.6 #1 SMP aarch64 GNU/Linux' },
      { type: 'prompt', text: 'apt list --installed | head' },
      { type: 'out', text: 'kwin-wayland/trixie  plasma-mobile/trixie  ...' },
    ],
  },
  {
    id: 'apps',
    icon: 'cube',
    size: 'md',
    title: '应用来自 Debian/KDE',
    body: '系统本体与用户应用统一由 Debian trixie 的 `apt` / `dpkg` 管理；桌面应用以标准 `.desktop` 注册，Discover 走 PackageKit + apt 后端。',
    ticks: [
      '普通 Wayland 客户端，输入与输入法由 KWin 统一投递',
      '`apt install` / `apt remove` 行为与 Debian 一致',
      '安装文件落在 `/data` 的 `/usr` overlay，可按槽回滚',
    ],
  },
  {
    id: 'packages',
    icon: 'layers',
    size: 'md',
    title: 'apt 直接管理，无自研包格式',
    body: '25.0.0 已移除 papp / ppkg / .ppkg / .papp 与 dpkg-shim；apt/dpkg 原生工作，dpkg 数据库与 apt lists 按 A/B 槽隔离在 /data/slots/<slot>。',
    ticks: ['`apt update && apt install <包>`', '`plasma-discover`（PackageKit + apt）'],
  },
  {
    id: 'boot',
    icon: 'shield',
    size: 'md',
    title: 'ProLoader · A/B 引导',
    body: 'initramfs 第一阶段即 ProLoader：多卷组 volume.conf、启动菜单、SHA-256/Ed25519 校验、失败回滚与恢复菜单。StBoot 负责挂载配对 `/data`、首启播种可写层，再 `switch_root`。',
    ticks: ['`properos-bootctl status / confirm / rollback / sync / list`', '启动 90 秒后由 health 门控 confirm，清零未确认 tries'],
  },
  {
    id: 'containers',
    icon: 'server',
    size: 'wide',
    title: '容器与沙箱运行时',
    body: '系统内建 rootful podman（netavark 网络、overlay 存储、cgroup v2），可直接跑容器。',
    ticks: ['`podman run --rm -p 8080:80 nginx:alpine`', '默认不 privileged、不暴露端口'],
  },
];

export const layers = [
  { idx: '01', title: '界面层', body: 'Plasma Mobile（KWin + mobileshell）· properos-session 会话 · whiptail 安装向导 · Wayland 应用', tag: 'Qt / Wayland / KDE' },
  { idx: '02', title: '系统层', body: 'properd 服务管理（Unix socket，崩溃重启）· prosd 系统属性与配置库 · libpro 客户端库 · apt/dpkg（Debian trixie）', tag: 'C · daemon' },
  { idx: '03', title: '运行层', body: 'systemd 单元 · podman（rootful、netavark、overlay、cgroup v2）· 网络与时间同步', tag: 'systemd · OCI' },
  { idx: '04', title: '引导层', body: 'ProLoader 槽选择与校验 · StBoot 数据分区与首启播种 · GRUB 2.06 arm64-efi', tag: 'initramfs' },
  { idx: '05', title: '内核层', body: 'Linux 7.3.6 LTS，显示 / 触摸 / 存储 / 网络 / 容器驱动全部内建，无需 initrd 加载模块', tag: 'aarch64' },
];

export const stackCompare = [
  { from: 'ProLoader Activity', to: 'initramfs 第一阶段' },
  { from: 'StBoot 初始化', to: '数据分区 + 首启播种' },
  { from: 'system.myu', to: 'properd + systemd' },
  { from: '.jupk 模块', to: 'apt 应用包（Debian/KDE）' },
  { from: 'Termux 终端', to: '内建 PTY 终端' },
];

export const installerSteps = [
  {
    id: '1', n: '1', title: '欢迎', desc: '版本、架构与特性摘要，约 3 分钟',
    image: '/assets/img/welcome.webp', caption: '步骤 1 / 4 · 欢迎',
    alt: '安装器欢迎页：ProperOS 25.0.0，ARM64 / Linux 7.3.6，三项特性说明与开始安装按钮',
  },
  {
    id: '2', n: '2', title: '安装位置', desc: '整盘清除或手动分区，磁盘单选与预览条',
    image: '/assets/img/step-2.webp', caption: '步骤 2 / 4 · 安装位置',
    alt: '安装器磁盘选择页：安装类型、目标磁盘单选与分区预览条',
  },
  {
    id: '3', n: '3', title: '账户与设备', desc: '设备名称、root 密码（可留空，开机直进桌面）',
    image: '/assets/img/step-3.webp', caption: '步骤 3 / 4 · 账户与设备',
    alt: '安装器账户页：设备名称、root 密码输入框与不设密码选项',
  },
  {
    id: '4', n: '4', title: '确认', desc: '核对版本、目标盘、容量与账户设置',
    image: '/assets/img/step-4.webp', caption: '步骤 4 / 4 · 确认安装',
    alt: '安装器确认页：系统版本、目标磁盘、容量、设备名称、root 密码与覆盖警告',
  },
  {
    id: '5', n: '5', title: '写入', desc: '分区 → 格式化 → 挂载 → 拷贝 → 配置 → 引导 → 同步',
    image: '/assets/img/step-5.webp', caption: '写入中 · 复制系统文件',
    alt: '安装器写入进度页：正在复制系统文件，42% 进度条与安装日志',
  },
  {
    id: '6', n: '6', title: '完成', desc: '移除介质，重启即进桌面',
    image: '/assets/img/step-6.webp', caption: '完成 · 重启进入系统',
    alt: '安装器完成页：系统已写入设备，提示移除介质并重启',
  },
];

export const installerNotes = [
  { title: '无人值守', code: 'properos-install --disk /dev/mmcblk0 --yes --blank-password' },
  { title: '内核参数', code: 'properos.autoinstall=/dev/mmcblk0 properos.blankpass=1' },
  { title: '默认账户', text: 'root，密码可留空；`tty1` 自动登录进桌面' },
];

export const apps = [
  { image: '/assets/img/app-files.webp', title: '文件', meta: 'opendir / stat 实时结果', alt: '文件应用：主目录、文档、下载、图片、音乐与已安装应用，显示各目录占用的真实分区容量' },
  { image: '/assets/img/app-settings.webp', title: '设置', meta: 'procfs / sysfs / nmcli', alt: '设置应用：电池状态、内存占用、WLAN 状态，网络接口 eth0 与 docker0 的真实地址' },
  { image: '/assets/img/app-clock.webp', title: '时钟', meta: '真实时区换算', alt: '时钟应用：本地时间、北京东京伦敦纽约世界时钟与秒表' },
  { image: '/assets/img/app-terminal.webp', title: '终端', meta: 'PTY + 登录 shell', alt: '终端应用：黑色终端窗口显示 root@properos:~# 提示符' },
  { image: '/assets/img/app-music.webp', title: '音乐', meta: 'WAV 解析 + pacat 送流', alt: '音乐应用：扫描到的音频文件与播放状态' },
  { image: '/assets/img/app-store.webp', title: '软件中心', meta: 'Discover · PackageKit + apt', alt: 'Discover 软件中心：浏览与安装 Debian 软件包' },
  { image: '/assets/img/app-phone.webp', title: '电话', meta: 'ModemManager', alt: '电话应用：调制解调器列表与拨号界面' },
  { image: '/assets/img/app-camera.webp', title: '相机', meta: 'V4L2 单帧抓拍', alt: '相机应用：V4L2 采集设备列表与拍照按钮' },
];

export const downloads = [
  {
    key: 'iso', kind: '推荐', title: '安装 ISO', primary: true, cta: '下载 ISO',
    body: 'UEFI El Torito 引导，启动即进图形安装器。可刻盘、`dd` 到 U 盘，或挂到虚拟机光驱。',
  },
  {
    key: 'img', kind: '预装', title: '磁盘镜像', primary: false, cta: '下载镜像',
    body: 'GPT 三分区，已装好系统与全部应用，UEFI 直接启动。可写入手机、eMMC、SD 卡或 U 盘。',
  },
  {
    key: 'source', kind: '源码', title: '完整源代码', primary: false, cta: '下载源码',
    body: '`src/`、`installer/`、`build/`、`overlay/`、`tools/`、`docs/` 与内核 defconfig，不含二进制产物。',
  },
];

export const downloadFoot = '内核单独提供：`dist/kernel/Image-properos-25.0.0`（50 MB）与 `config-25.0.0-properos-arm64`。全部产物由 `build/arch/arm64/*.sh` 可复现构建。';

export const startTabs = [
  {
    id: 'flash', label: '烧写到设备',
    lead: '写入后从 UEFI 启动即可；安装器会分区、格式化、拷贝、配置引导，最后重启进桌面。',
    hint: '设备需有可用的 UEFI 固件。写入前确认 `/dev/sdX` 是目标盘，`dd` 会清空整盘。',
    code: String.raw`# 安装 ISO（推荐：可选磁盘、可留空 root 密码）
sudo dd if=ProperOS-25.0.0-arm64.iso of=/dev/sdX bs=4M status=progress oflag=sync

# 或直接写预装镜像（省去安装步骤）
sudo dd if=ProperOS-25.0.0-arm64.img of=/dev/sdX bs=4M status=progress oflag=sync`,
  },
  {
    id: 'qemu', label: '在 QEMU 里试',
    lead: 'ARM64 虚拟机，无需真机。键盘设备必须显式挂载，否则 `virt` 机器上没有可用键盘。',
    hint: '无 KVM 时性能约为真机的十分之一，界面仍可用；真机请启用 KVM。',
    code: String.raw`qemu-system-aarch64 -M virt -cpu cortex-a72 -m 2048 -smp 2 \
  -drive if=pflash,format=raw,file=/usr/share/AAVMF/AAVMF_CODE.fd,readonly=on \
  -drive if=none,file=ProperOS-25.0.0-arm64.img,format=raw,id=hd0 \
  -device virtio-blk-device,drive=hd0 \
  -device virtio-gpu-pci -device virtio-keyboard-pci -device virtio-tablet-pci \
  -netdev user,id=n0 -device virtio-net-device,netdev=n0 \
  -vnc 127.0.0.1:0`,
  },
  {
    id: 'build', label: '从源码构建',
    lead: '依赖交叉工具链与 debootstrap，五步产出内核、rootfs、initramfs、镜像与 ISO。',
    hint: '构建脚本会自检 ISO 是否带 UEFI El Torito 启动项，缺失直接失败，避免交付不可引导的镜像。',
    code: String.raw`# 依赖：gcc-aarch64-linux-gnu qemu-user-static debootstrap grub-efi-arm64-bin
sudo bash build/arch/arm64/10-kernel.sh    # Linux 7.3.6（约 20 分钟）
sudo bash build/arch/arm64/20-rootfs.sh    # debootstrap + 组件 + 应用
sudo bash build/arch/arm64/30-initramfs.sh
sudo bash build/arch/arm64/40-image.sh     # GPT 镜像
sudo bash build/arch/arm64/50-iso.sh       # 安装 ISO`,
  },
  {
    id: 'app', label: '安装应用',
    lead: '系统软件与桌面应用统一由 `apt` 从 Debian trixie 软件源安装；图形入口是 Discover。',
    hint: '`/usr` 与 `/etc` 的写入落在 `/data/overlay/<slot>/`，系统分区保持只读；`dpkg`/`apt lists` 按槽隔离在 `/data/slots/<slot>/`。',
    code: String.raw`sudo apt update
sudo apt install htop
plasma-discover   # 图形软件中心（PackageKit + apt 后端）`,
  },
];

export const cmdGrid = [
  { title: '槽位与回滚', cmds: ['properos-bootctl status', 'properos-bootctl rollback'] },
  { title: '安装应用', cmds: ['sudo apt install htop', 'plasma-discover'] },
  { title: '服务与配置', cmds: ['properd status properd', 'properos-bootctl list'] },
  { title: '容器', cmds: ['podman run --rm -p 8080:80 nginx:alpine'] },
];

export const limits = [
  { no: '01', title: 'Secure Boot', body: '引导器自签，未购买微软 UEFI CA。用 `properos-mok-enroll` 生成 MOK、签名并登记后可在开启 Secure Boot 的固件上启动；否则在固件里关掉。' },
  { no: '02', title: '设备树', body: '通用镜像面向 QEMU virt 与已提供 UEFI 的设备。真机可在构建时指定 `PROPEROS_DTB`，DTB 写入 `/dtb` 由 GRUB 加载。' },
  { no: '03', title: 'A/B 槽', body: '安装器同时填充 A/B 槽；启动 90 秒后由 properd health 门控 `properos-bootctl confirm` 清零 tries，连续未确认才回滚。' },
  { no: '04', title: '中文控制台', body: '图形界面全中文；纯文本控制台仍为 ASCII——内核控制台字体上限 512 字形，放不下 CJK。' },
  { no: '05', title: '渲染性能', body: 'KWin 走 GBM/EGL；没有 virgl 的虚拟 GPU 会退回 kms_swrast 软件渲染，TCG 下首次启动可能很慢（看门狗最多等 240 秒）。', wide: true },
];

export const footerColumns = [
  {
    title: '系统',
    links: [
      { label: '特性', to: { path: '/', hash: '#features' } },
      { label: '架构', to: { path: '/', hash: '#stack' } },
      { label: '安装器', to: { path: '/', hash: '#installer' } },
      { label: '下载', to: { path: '/', hash: '#download' } },
    ],
  },
  {
    title: '开发',
    links: [
      { label: '构建指南', to: { path: '/', hash: '#start' } },
      { label: '应用清单', to: { path: '/', hash: '#apps' } },
      { label: '上传应用包', to: { path: '/upload' } },
      { label: '已知限制', to: { path: '/', hash: '#limits' } },
      { label: '源码包', download: 'source' },
    ],
  },
  {
    title: '链接',
    links: [
      { label: 'Gitee 仓库', href: 'https://gitee.com/properos/properos2', external: true },
      { label: '版本发布', href: 'https://gitee.com/properos/properos2/releases', external: true },
      { label: '回到顶部', href: '#top' },
    ],
  },
];
