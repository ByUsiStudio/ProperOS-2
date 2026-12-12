#!/usr/bin/env bash
# ProperOS 25.0.0 Mobile · ARM64 rootfs 装配
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/00-env.sh"

ROOT="$ROOTFS_ARM64"
ARCH=arm64
export ARCH

MIRROR="${DEBIAN_MIRROR_ARM64:-http://mirrors.cloud.tencent.com/debian}"
SUITE="${DEBIAN_SUITE_ARM64:-${DEBIAN_SUITE:-trixie}}"
PKGS="systemd,systemd-sysv,systemd-timesyncd,udev,dbus,sudo,ca-certificates,iproute2,iputils-ping,curl,wget,nano,less,\
openssh-server,podman,buildah,skopeo,uidmap,slirp4netns,fuse-overlayfs,netavark,aardvark-dns,\
nftables,iptables,busybox-static,parted,dosfstools,e2fsprogs,grub-efi-arm64-bin,grub2-common,\
console-setup,kbd,locales,tzdata,file,rsync,psmisc,procps,kmod,util-linux,tar,gzip,xz-utils,zstd,whiptail,\
libwayland-dev,libc6-dev,linux-libc-dev,gdisk"

# 旧 rootfs 不能原地跨版本升级到 Plasma 6：那会把 glibc/Qt/KDE 混在一起。
# 发现 suite 不一致时直接报错，要求删掉 rootfs 重新 debootstrap。
if [ -f "$ROOT/etc/os-release" ]; then
    ROOT_CODENAME=$(sed -n 's/^VERSION_CODENAME=//p' "$ROOT/etc/os-release" | tr -d '"' | head -1)
    if [ -n "$ROOT_CODENAME" ] && [ "$ROOT_CODENAME" != "$SUITE" ]; then
        warn "现有 rootfs 是 Debian $ROOT_CODENAME，与目标 $SUITE 不一致"
        warn "请先删除 $ROOT 重新 debootstrap，避免 Qt5/Qt6 与 glibc 混装"
        exit 1
    fi
fi

if [ ! -f "$ROOT/etc/debian_version" ]; then
    log "debootstrap arm64 → $ROOT"
    rm -rf "$ROOT"; mkdir -p "$ROOT"
    debootstrap --variant=minbase --arch=arm64 --foreign --include="$PKGS" \
        "$SUITE" "$ROOT" "$MIRROR" >"$WORK/debootstrap-arm64.log" 2>&1
    cp /usr/bin/qemu-aarch64-static "$ROOT/"
    chroot "$ROOT" /debootstrap/debootstrap --second-stage >"$WORK/debootstrap-arm64-second.log" 2>&1
fi

log "挂载伪文件系统"
mkdir -p "$ROOT"/{proc,sys,dev,dev/pts,run}
mountpoint -q "$ROOT/proc" || mount -t proc proc "$ROOT/proc"
mountpoint -q "$ROOT/sys"  || mount -t sysfs sys "$ROOT/sys"
mountpoint -q "$ROOT/dev"  || mount --bind /dev "$ROOT/dev"
mountpoint -q "$ROOT/dev/pts" || mount --bind /dev/pts "$ROOT/dev/pts"
cp -f /etc/resolv.conf "$ROOT/etc/resolv.conf"

# 挂载点必须存在于只读系统分区里：StBoot 要在这里挂 /data，
# 缺了它 mkdir_p 会因 EROFS 失败，数据分区永远挂不上。
mkdir -p "$ROOT"/{data,boot/efi,tmp,run,opt}

# ---- Plasma Mobile：真正的 KDE 桌面，不是自绘复刻 ----
# 需要构建机能透明执行 aarch64 程序：
#   sudo update-binfmts --import     # 注册 qemu-aarch64
#
# 「已装」的判据不能只看 startplasmamobile：Plasma 6 的会话入口是
# startplasma-wayland，startplasmamobile 只是它前面套的一层移动端配置脚本，
# 部分镜像里并不存在。只看前者会导致每次构建都重装一遍 Plasma。
plasma_installed() {
    [ -d "$ROOT/usr/share/plasma/shells/org.kde.plasma.mobileshell" ] || return 1
    [ -x "$ROOT/usr/bin/startplasmamobile" ] || [ -x "$ROOT/usr/bin/startplasma-wayland" ]
}

# 全部「能用在移动设备上的 KDE 组件」。25.x 起系统的界面与系统级应用一律
# 由 KDE 提供，自研的那套应用运行时/包管理器已经移除，所以这里要求装齐：
#
#   外壳与会话   plasma-mobile（mobileshell）/ plasma-workspace / plasma-desktop
#   合成器       kwin-wayland / kwin-common / kwin-addons / kscreen
#   硬件集成     plasma-nm / plasma-pa / powerdevil / upower / bluez+bluedevil
#                modemmanager + mobile-broadband-provider-info（蜂窝数据）
#   移动设置     plasma-settings / plasma-dialer / plasma-phonebook
#   应用         kclock kalk krecorder kasts plasmatube angelfish keysmith
#                kamoso elisa merkuro（KDE 移动 PIM）
#   通用桌面应用 dolphin konsole kate okular ark spectacle systemsettings
#   包管理       plasma-discover + packagekit（apt 后端，默认包管理器是 apt）
#   输入与渲染   maliit-keyboard / qt6-wayland / Mesa / QML 模块
#
# 用 --no-install-recommends 保证镜像体积可预期，所以 QML 模块必须显式列出：
# 缺 qml6-module-* 时 mobileshell 会加载失败，表现为「进程活着、界面空白」。
KDE_MOBILE_PKGS="
    plasma-mobile plasma-workspace plasma-workspace-wayland plasma-desktop
    kwin-wayland kwin-common kwin-addons kscreen powerdevil upower
    plasma-nm plasma-pa plasma-settings plasma-dialer plasma-phonebook
    plasma-mobile-tweaks plasma-discover plasma-discover-backend-packagekit packagekit
    polkit-kde-agent-1 xdg-desktop-portal xdg-desktop-portal-kde
    modemmanager mobile-broadband-provider-info usb-modeswitch
    bluedevil bluez bluez-obexd power-profiles-daemon
    network-manager pipewire pipewire-pulse wireplumber libspa-0.2-bluetooth dbus-x11
    maliit-keyboard milou
    kclock kalk krecorder kasts plasmatube angelfish keysmith kamoso elisa merkuro
    dolphin konsole kate okular ark spectacle systemsettings
    breeze breeze-icon-theme fonts-noto-cjk fonts-noto-color-emoji fontconfig
    mesa-utils libgl1-mesa-dri libegl-mesa0 libgbm1 xwayland
    qt6-wayland
    qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-templates
    qml6-module-qtquick-layouts qml6-module-qtquick-window qml6-module-qtquick-shapes
    qml6-module-qtquick-particles qml6-module-qtquick-effects qml6-module-qtquick-dialogs
    qml6-module-qtqml qml6-module-qtqml-models qml6-module-qtqml-workerscript
    qml6-module-qt-labs-platform qml6-module-qt-labs-folderlistmodel
    qml6-module-qt-labs-settings
"

if ! plasma_installed; then
    if [ ! -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]; then
        warn "缺少 aarch64 binfmt，无法在 chroot 里跑 apt；先执行 sudo update-binfmts --import"
    fi
    log "安装 Plasma Mobile 与 KDE 移动组件（Debian ${SUITE}，Plasma 6 / KWin Wayland）"
    # 先整批装：正常情况一次成功、依赖求解最准。整批失败通常是个别包名在
    # 当前 suite 里不存在（KDE 移动端改名频繁），这时退化为逐个安装，
    # 把装不上的包名汇总告警——不能因为一个包名就让整个镜像构建失败。
    # shellcheck disable=SC2086
    if chroot "$ROOT" /bin/bash -c "
            export DEBIAN_FRONTEND=noninteractive
            apt-get update -qq
            apt-get install -y --no-install-recommends $KDE_MOBILE_PKGS
        " >>"$WORK/plasma-arm64.log" 2>&1; then
        log "KDE 移动组件一次装齐"
    else
        warn "整批安装失败，改为逐个安装（见 $WORK/plasma-arm64.log）"
        KDE_MISSING=""
        for pkg in $KDE_MOBILE_PKGS; do
            if ! chroot "$ROOT" env DEBIAN_FRONTEND=noninteractive \
                    apt-get install -y --no-install-recommends "$pkg" \
                    >>"$WORK/plasma-arm64.log" 2>&1; then
                KDE_MISSING="$KDE_MISSING $pkg"
            fi
        done
        if [ -n "$KDE_MISSING" ]; then
            warn "以下 KDE 组件在 $SUITE 上未能安装：$KDE_MISSING"
            warn "（多为包名变更；核对后补进 KDE_MOBILE_PKGS）"
        else
            log "KDE 移动组件逐个安装完成"
        fi
    fi
    chroot "$ROOT" /bin/bash -c "dpkg-query -W -f='\${Package} \${Version}\n' \
        plasma-workspace kwin-wayland plasma-nm 2>/dev/null" >>"$WORK/plasma-arm64.log" 2>&1 || true
fi

# ---- 桌面可启动性自检 ----
# 装完 Plasma 不等于能亮：缺合成器、缺移动外壳或缺 Mesa 软件渲染时，
# 开机只会得到黑屏（kwin 不启动，或启动了但没有任何可用的 GL/DRM 后端）。
# 这里逐项核对关键文件，缺什么就点名，避免镜像打出来才发现桌面起不来。
for f in /usr/bin/kwin_wayland /usr/bin/plasmashell /usr/bin/startplasma-wayland; do
    [ -e "$ROOT$f" ] || warn "桌面自检：缺少 $f（KWin/Plasma 起不来会导致黑屏）"
done
if [ ! -x "$ROOT/usr/bin/startplasmamobile" ] && [ ! -x "$ROOT/usr/bin/startplasma-wayland" ]; then
    warn "桌面自检：startplasmamobile 与 startplasma-wayland 都不存在，会话无法启动"
fi
[ -d "$ROOT/usr/share/plasma/shells/org.kde.plasma.mobileshell" ] || \
    warn "桌面自检：缺少 org.kde.plasma.mobileshell，plasmashell 会加载空白 shell（黑屏）"
# Mesa 软件渲染：虚拟 GPU（无 virgl）上 KWin 靠 kms_swrast 出图，
# 缺了它 EGL 初始化失败，KWin 直接退出或黑屏。
if ! ls "$ROOT"/usr/lib/*-linux-gnu/dri/kms_swrast_dri.so >/dev/null 2>&1; then
    warn "桌面自检：缺少 kms_swrast_dri.so（libgl1-mesa-dri），虚拟 GPU 上无法软件渲染"
fi
if ! ls "$ROOT"/usr/lib/*-linux-gnu/dri/virtio_gpu_dri.so >/dev/null 2>&1; then
    warn "桌面自检：缺少 virtio_gpu_dri.so，virgl 加速不可用（仅影响虚拟机 GL）"
fi
# 系统级应用与输入法由 KDE 提供，缺了就只是「能进桌面但没东西用」，
# 仍然点名，方便在构建日志里一眼看到漏装了什么。
for f in /usr/bin/maliit-keyboard /usr/bin/plasma-discover /usr/bin/systemsettings \
         /usr/bin/kclock /usr/bin/plasma-settings /usr/bin/org.kde.plasma.nm.kcm; do
    [ -e "$ROOT$f" ] || warn "桌面自检：缺少 $f"
done
# 默认包管理器是 apt：discover 走 PackageKit + apt 后端，apt 本身必须在
# 基础镜像里可用，否则用户装不了任何软件。
for f in /usr/bin/apt /usr/bin/dpkg /usr/bin/apt-get; do
    [ -x "$ROOT$f" ] || warn "包管理自检：缺少 $f（apt 是默认包管理器）"
done

# whiptail 单独判断：debootstrap 的 PKGS 里已有，缺失时才补装
if [ ! -x "$ROOT/usr/bin/whiptail" ]; then
    log "安装 whiptail"
    chroot "$ROOT" bash -c "export DEBIAN_FRONTEND=noninteractive; apt-get update -qq && apt-get install -y -qq whiptail" || warn "whiptail 安装失败"
fi

# systemd-timesyncd 是独立包（只有 systemd 不含该二进制）。Debian 12 的
# debootstrap --include 有时不会真正落这个包，只留下 overlay 里的
# timesyncd.conf 与单元链接，systemd 找不到二进制就静默跳过对时。
# 后果是设备时钟停在上次关机时间，apt 报 "Release file ... is not valid yet"。
# 这里按二进制是否存在来判断并补装，不能只看配置文件。
if [ ! -x "$ROOT/usr/lib/systemd/systemd-timesyncd" ] &&
   [ ! -x "$ROOT/lib/systemd/systemd-timesyncd" ]; then
    log "补装 systemd-timesyncd"
    chroot "$ROOT" bash -c "export DEBIAN_FRONTEND=noninteractive; apt-get update -qq && apt-get install -y -qq systemd-timesyncd" \
        || warn "systemd-timesyncd 安装失败：APT 可能因时间不准而失败"
fi

log "安装 ProperOS 组件"
# 25.x 起系统的软件一律来自 Debian/KDE，自研的应用运行时（papp）与包管理器
# （ppkg）已移除。复用旧 rootfs 时把它们和新版都清掉，避免 /usr/bin 里留着
# 指向已废弃流程的二进制、桌面出现指向不存在程序的历史启动项。
rm -rf "$ROOT/opt/properos/apps" "$ROOT/usr/share/properos/apps"
rm -f "$ROOT/usr/bin/papp" "$ROOT/usr/bin/ppkg" \
      "$ROOT/usr/lib/properos/dpkg-shim" "$ROOT/usr/lib/properos/deb2ppkg"
rm -f "$ROOT"/usr/share/applications/properos-*.desktop
# 组件源码与工具脚本统一成 LF：proloader / stboot / properd / 各 .desktop
# 会原样装进目标系统，CRLF 会让它们首行解析失败或带出尾随 \r。
lf_fix "$REPO/src" "$REPO/tools"

# 引导签名密钥（M3/L1）：公钥必须以 hex 头文件形式在 make 之前就位，
# 否则 ProLoader 编译时拿不到 PROPEROS_BOOT_PUBKEY。-j 并行下先单独构建
# prosign（构建机本地编译器），再生成密钥，最后才编译整套组件。
log "准备引导签名密钥"
mkdir -p "$WORK/keys" "$REPO/src/build/arm64"
BOOT_KEY=""
if make -C "$REPO/src" ARCH=arm64 -s build/host/prosign; then
    BOOT_KEY="$WORK/keys/boot.key"
    if [ ! -f "$BOOT_KEY" ]; then
        "$REPO/src/build/host/prosign" keygen "$BOOT_KEY" > "$REPO/src/build/arm64/boot_pubkey.hex"
    else
        "$REPO/src/build/host/prosign" pubkey "$BOOT_KEY" > "$REPO/src/build/arm64/boot_pubkey.hex"
    fi
    chmod 0600 "$BOOT_KEY"
else
    rm -f "$REPO/src/build/arm64/boot_pubkey.hex"
    warn "无法构建 prosign（缺少 host cc？）：跳过引导签名"
fi

make -C "$REPO/src" ARCH=arm64 -s -j"$JOBS"
make -C "$REPO/src" ARCH=arm64 install DESTDIR="$ROOT"

# sudo 门禁：真实 sudo 改名，/usr/bin/sudo 换成 setuid 包装器，
# 只有引导链写入 /run/properos/unlocked 后才放行。
if [ -x "$ROOT/usr/bin/sudo" ] && [ -x "$ROOT/usr/lib/properos/sudo-gate" ]; then
    if [ ! -e "$ROOT/usr/bin/sudo.real" ]; then
        chroot "$ROOT" dpkg-divert --divert /usr/bin/sudo.real --rename /usr/bin/sudo \
            >/dev/null 2>&1 || mv "$ROOT/usr/bin/sudo" "$ROOT/usr/bin/sudo.real"
    fi
    install -m 4755 "$ROOT/usr/lib/properos/sudo-gate" "$ROOT/usr/bin/sudo"
fi

# apt / dpkg 保持原样：25.x 起 apt 就是默认包管理器，不再有任何劫持。
# 旧镜像可能留下了被改名的 dpkg.real 与 shim，复用 rootfs 时必须还原，
# 否则 apt 会继续把 .deb 转给已经不存在的 ppkg。
if [ -e "$ROOT/usr/bin/dpkg.real" ]; then
    rm -f "$ROOT/usr/bin/dpkg"
    mv "$ROOT/usr/bin/dpkg.real" "$ROOT/usr/bin/dpkg"
    log "已还原被 dpkg-shim 劫持的 /usr/bin/dpkg"
fi
rm -f "$ROOT/usr/lib/properos/dpkg-shim" "$ROOT/usr/lib/properos/deb2ppkg"
rm -rf "$ROOT/var/cache/properos/ppkg"
# apt 自己的状态目录：lists 与 archives 保留在镜像里会被 StBoot 当作
# 「槽内已同步」的旧数据，这里保持干净，装机后第一次 apt update 才准。
install -d "$ROOT/var/lib/apt/lists/partial"

# 内置 SSL 证书包：apt 源、ProLoader 的 HTTPS 下载与验签都依赖它。
# 若 debootstrap 阶段 ca-certificates 的 postinst 没跑成，这里补一次生成，
# 并固定复制到 /usr/lib/properos/ssl，避免 /etc/ssl 被裁剪后不可用。
if [ ! -f "$ROOT/etc/ssl/certs/ca-certificates.crt" ]; then
    chroot "$ROOT" update-ca-certificates >/dev/null 2>&1 || warn "update-ca-certificates 失败"
fi
if [ -f "$ROOT/etc/ssl/certs/ca-certificates.crt" ]; then
    install -Dm644 "$ROOT/etc/ssl/certs/ca-certificates.crt" \
        "$ROOT/usr/lib/properos/ssl/ca-certificates.crt"
else
    warn "缺少 CA 证书包：HTTPS 软件源与商店将无法校验证书"
fi

log "复制系统骨架"
cp -a "$REPO/overlay/." "$ROOT/"
chmod 0755 "$ROOT/usr/lib/properos/firstboot" "$ROOT/usr/lib/properos/bootconfirm" \
            "$ROOT/usr/lib/properos/proloader" "$ROOT/usr/lib/properos/stboot" 2>/dev/null || true

install -Dm755 "$REPO/installer/install.sh" "$ROOT/usr/local/sbin/properos-install"
install -Dm755 "$REPO/installer/tty-console.sh" "$ROOT/usr/local/sbin/properos-tty-console"
install -Dm644 "$REPO/installer/proloader.conf" "$ROOT/etc/properos/proloader.conf" 2>/dev/null || true

# Windows 工作区（core.autocrlf=true）里的脚本是 CRLF：装进系统后
# #!/bin/sh\r 首行解析失败，properos-session 直接退出 → 开机黑屏；
# systemd 单元带尾 \r 也会告警。这里统一清洗成 LF。
log "归一化脚本换行（CRLF → LF）"
lf_fix "$ROOT/etc" "$ROOT/usr/bin" "$ROOT/usr/sbin" "$ROOT/usr/lib/properos" \
       "$ROOT/usr/lib/systemd/system" "$ROOT/usr/share/applications" \
       "$ROOT/root" "$ROOT/usr/local/sbin"

log "安装内核与 initramfs"
install -Dm644 "$DIST/kernel/Image-properos-25.0.0" "$ROOT/boot/Image-properos-25.0.0"
install -Dm644 "$DIST/kernel/config-25.0.0-properos-arm64" "$ROOT/boot/config-25.0.0-properos"

bash "$REPO/build/arch/arm64/30-initramfs.sh"
install -Dm644 "$WORK/initramfs-arm64.cpio.gz" "$ROOT/boot/initramfs-properos.img"

# 引导产物签名（M3）：清单与签名的文件名固定为 slot 内的 Image / initramfs.img；
# 40-image.sh 与 installer 直接复用这两份文件，避免各处重复计算导致不一致。
log "签名引导产物（Ed25519）"
SIGDIR="$WORK/boot-sign"
rm -rf "$SIGDIR"; mkdir -p "$SIGDIR"
cp -f "$DIST/kernel/Image-properos-25.0.0" "$SIGDIR/Image"
cp -f "$WORK/initramfs-arm64.cpio.gz" "$SIGDIR/initramfs.img"
( cd "$SIGDIR" && sha256sum Image initramfs.img > SHA256SUMS )
if [ -n "$BOOT_KEY" ] && [ -f "$BOOT_KEY" ]; then
    "$REPO/src/build/host/prosign" sign "$BOOT_KEY" "$SIGDIR/SHA256SUMS" "$SIGDIR/SHA256SUMS.sig"
    install -Dm644 "$SIGDIR/SHA256SUMS"     "$ROOT/boot/proloader-SHA256SUMS"
    install -Dm644 "$SIGDIR/SHA256SUMS.sig" "$ROOT/boot/proloader-SHA256SUMS.sig"
else
    # 不能留下上一次构建的清单/签名：它们指向旧的内核，会被原样搬进 ESP
    rm -f "$ROOT/boot/proloader-SHA256SUMS" "$ROOT/boot/proloader-SHA256SUMS.sig"
    warn "未生成引导签名私钥：ProLoader 只做 SHA-256 完整性校验"
fi

log "系统默认设置"
echo properos > "$ROOT/etc/hostname"
cat > "$ROOT/etc/hosts" <<'EOF'
127.0.0.1   localhost
127.0.1.1   properos
::1         localhost ip6-localhost ip6-loopback
EOF

echo "LANG=zh_CN.UTF-8" > "$ROOT/etc/default/locale"
# 只写 LANG 不生成 locale 时，Qt/KDE 会退回 C locale：中文显示成方框、
# 排序与字体选择异常。这里显式生成 zh_CN.UTF-8 与 en_US.UTF-8。
if [ -f "$ROOT/etc/locale.gen" ]; then
    sed -i -E 's/^# *((zh_CN|en_US)\.UTF-8 UTF-8)/\1/' "$ROOT/etc/locale.gen" || true
    chroot "$ROOT" locale-gen >/dev/null 2>&1 || warn "locale-gen 失败，中文界面可能显示异常"
fi
cat > "$ROOT/etc/fstab" <<'EOF'
# ProperOS 25.0.0 Mobile
LABEL=properos-system  /          ext4   defaults,noatime              0 1
LABEL=properos-data    /data      ext4   defaults,noatime,nosuid,nodev 0 2
LABEL=PROPEROS         /boot/efi  vfat   rw,umask=0077                  0 2
tmpfs                  /tmp       tmpfs  defaults,nosuid,nodev,mode=1777 0 0
EOF

# 默认 root、无密码、tty1 自动登录（与安装器“留空”策略一致）
chroot "$ROOT" passwd -d root >/dev/null 2>&1 || true
if [ -f "$ROOT/etc/pam.d/common-auth" ] && ! grep -q "pam_unix.so.*nullok" "$ROOT/etc/pam.d/common-auth"; then
    sed -i 's/\(pam_unix\.so\)/\1 nullok/' "$ROOT/etc/pam.d/common-auth" || true
fi
mkdir -p "$ROOT/etc/systemd/system/getty@tty1.service.d"
cat > "$ROOT/etc/systemd/system/getty@tty1.service.d/autologin.conf" <<'EOF'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --noclear %I $TERM
EOF
chroot "$ROOT" usermod -s /bin/bash root >/dev/null 2>&1 || true

# SSH 交由 properd 管理，屏蔽 systemd 自带单元，避免端口冲突
ln -sf /dev/null "$ROOT/etc/systemd/system/ssh.service"
ln -sf /dev/null "$ROOT/etc/systemd/system/sshd.service"

log "启用服务"
W="$ROOT/etc/systemd/system/multi-user.target.wants"
G="$ROOT/etc/systemd/system/graphical.target.wants"
mkdir -p "$W" "$G" "$ROOT/etc/systemd/system/sockets.target.wants" \
         "$ROOT/etc/systemd/system/getty.target.wants" "$ROOT/etc/systemd/system/timers.target.wants"
# 系统级服务进 multi-user.wants；桌面会话（properos-session）由 graphical.target 拉起，
# 不放在这里，避免与 getty 抢 tty1。
for unit in properd.service properos-firstboot.service properos-console.service systemd-networkd.service prosd.service; do
    [ -f "$ROOT/usr/lib/systemd/system/$unit" ] && ln -sf "/usr/lib/systemd/system/$unit" "$W/"
done
# ProSD 由 socket activation 持有监听 fd（沙箱里 bind mount 的 inode 不能变）
ln -sf /usr/lib/systemd/system/prosd.socket "$ROOT/etc/systemd/system/sockets.target.wants/" 2>/dev/null || true
# 启动确认：每次启动 90 s 后由 properd 的 health 报告门控清零 tries
ln -sf /usr/lib/systemd/system/properos-bootconfirm.timer \
       "$ROOT/etc/systemd/system/timers.target.wants/" 2>/dev/null || true
ln -sf /usr/lib/systemd/system/properos-session.service "$G/" 2>/dev/null || true
# 复用旧 rootfs 时清掉历史残留，避免会话链接放错 target
rm -f "$W/properos-session.service"
# 默认目标是图形界面，graphical.target.wants 才会被求值
ln -sf /usr/lib/systemd/system/graphical.target "$ROOT/etc/systemd/system/default.target"
ln -sf /usr/lib/systemd/system/systemd-networkd.socket "$ROOT/etc/systemd/system/sockets.target.wants/" 2>/dev/null || true
for tty in ttyAMA0 ttyS0; do
    ln -sf /usr/lib/systemd/system/serial-getty@.service "$ROOT/etc/systemd/system/getty.target.wants/serial-getty@$tty.service" 2>/dev/null || true
done

log "清理"
# 构建机上拷进去的 /etc/resolv.conf 是机房内网 DNS（如 183.60.x.x），
# 用户设备不在那个网络里，装完系统 apt 会「Temporary failure resolving」。
# 收尾必须换回公共 DNS，否则软件源等于不可用。
cat > "$ROOT/etc/resolv.conf" <<'RESOLV'
# ProperOS · 默认公共 DNS
nameserver 223.5.5.5
nameserver 119.29.29.29
nameserver 1.1.1.1
RESOLV
# 时间偏差同样会让 apt 报 Release file 过期，开机自动对时。
# systemd-timesyncd 在 Debian 12 是独立包（只有 systemd 不含该二进制），
# 漏装时这里的链接会指向不存在的单元，时钟永远停在上次关机的时间，
# apt 就会以 "Release file ... is not valid yet" 失败。
mkdir -p "$ROOT/etc/systemd/system/sysinit.target.wants"
ln -sf /usr/lib/systemd/system/systemd-timesyncd.service \
       "$ROOT/etc/systemd/system/sysinit.target.wants/systemd-timesyncd.service" 2>/dev/null || true
if [ ! -x "$ROOT/usr/lib/systemd/systemd-timesyncd" ] &&
   [ ! -x "$ROOT/lib/systemd/systemd-timesyncd" ]; then
    warn "systemd-timesyncd 未安装：APT 可能因时间不准而失败"
fi

rm -f "$ROOT/qemu-aarch64-static"
rm -rf "$ROOT"/var/cache/apt/archives/*.deb
rm -f "$ROOT"/etc/ssh/ssh_host_* "$ROOT/etc/machine-id"
: > "$ROOT/etc/machine-id"
rm -f "$ROOT/etc/systemd/system/multi-user.target.wants/properos-live-installer.service"

log "卸载伪文件系统"
umount -R "$ROOT/dev/pts" 2>/dev/null || true
umount -R "$ROOT/dev" 2>/dev/null || true
umount -R "$ROOT/proc" 2>/dev/null || true
umount -R "$ROOT/sys" 2>/dev/null || true

du -sh "$ROOT"
log "ARM64 rootfs 完成"
