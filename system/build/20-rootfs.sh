#!/bin/bash
# 阶段 2：构建 live 根文件系统并注入安装器、容器运行时、内核
source "$(dirname "$0")/00-env.sh"
require debootstrap chroot

if [ ! -d "$ROOTFS/etc" ]; then
    log "debootstrap $DEBIAN_SUITE → $ROOTFS"
    debootstrap --variant=minbase --arch=amd64 \
        --include=systemd,systemd-sysv,systemd-timesyncd,udev,dbus,sudo,ca-certificates,iproute2,iputils-ping,\
curl,wget,nano,less,openssh-server,podman,buildah,skopeo,uidmap,slirp4netns,\
fuse-overlayfs,netavark,aardvark-dns,nftables,iptables,busybox-static,parted,dosfstools,e2fsprogs,grub-pc-bin,grub-efi-amd64-bin,grub2-common,\
console-setup,kbd,locales,tzdata,file,rsync,psmisc \
        "$DEBIAN_SUITE" "$ROOTFS" "$DEBIAN_MIRROR"
fi

# 只读系统分区上的挂载点必须预先存在（StBoot 挂 /data 用）
mkdir -p "$ROOTFS"/{data,boot/efi,tmp,run}

log "写入系统标识"
cat > "$ROOTFS/etc/properos-release" <<EOF
NAME="ProperOS"
VERSION="25.0.0"
VERSION_ID="25.0.0"
PRETTY_NAME="ProperOS 25.0.0 (Kernel $KVER)"
ID=properos
ID_LIKE=debian
HOME_URL="https://www.520world.top"
EOF
cp -f "$ROOTFS/etc/properos-release" "$ROOTFS/etc/os-release"
echo "properos" > "$ROOTFS/etc/hostname"
echo "LANG=zh_CN.UTF-8" > "$ROOTFS/etc/default/locale"
if [ -f "$ROOTFS/etc/locale.gen" ]; then
    sed -i -E 's/^# *((zh_CN|en_US)\.UTF-8 UTF-8)/\1/' "$ROOTFS/etc/locale.gen" || true
    chroot "$ROOTFS" locale-gen >/dev/null 2>&1 || true
fi

log "部署安装器"
install -D -m 0755 "$PROJECT/installer/install.sh" "$ROOTFS/usr/local/sbin/properos-install"
install -D -m 0644 "$PROJECT/installer/proloader.conf" "$ROOTFS/usr/local/share/properos/proloader.conf" 2>/dev/null || true
install -D -m 0644 "$PROJECT/installer/properos-live-installer.service" \
    "$ROOTFS/etc/systemd/system/properos-live-installer.service"

log "sudo 门禁"
if [ -x "$ROOTFS/usr/bin/sudo" ] && [ -x "$ROOTFS/usr/lib/properos/sudo-gate" ]; then
    if [ ! -e "$ROOTFS/usr/bin/sudo.real" ]; then
        chroot "$ROOTFS" dpkg-divert --divert /usr/bin/sudo.real --rename /usr/bin/sudo \
            >/dev/null 2>&1 || mv "$ROOTFS/usr/bin/sudo" "$ROOTFS/usr/bin/sudo.real"
    fi
    install -m 4755 "$ROOTFS/usr/lib/properos/sudo-gate" "$ROOTFS/usr/bin/sudo"
fi

log "dpkg 劫持（.deb 安装统一转 .ppkg）"
if [ -x "$ROOTFS/usr/lib/properos/dpkg-shim" ] && [ -x "$ROOTFS/usr/lib/properos/deb2ppkg" ]; then
    if [ ! -e "$ROOTFS/usr/bin/dpkg.real" ]; then
        chroot "$ROOTFS" dpkg-divert --divert /usr/bin/dpkg.real --rename /usr/bin/dpkg \
            >/dev/null 2>&1 || mv "$ROOTFS/usr/bin/dpkg" "$ROOTFS/usr/bin/dpkg.real"
    fi
    install -m 0755 "$ROOTFS/usr/lib/properos/dpkg-shim" "$ROOTFS/usr/bin/dpkg"
fi

log "内置 SSL CA 证书包"
if [ ! -f "$ROOTFS/etc/ssl/certs/ca-certificates.crt" ]; then
    chroot "$ROOTFS" update-ca-certificates >/dev/null 2>&1 || true
fi
if [ -f "$ROOTFS/etc/ssl/certs/ca-certificates.crt" ]; then
    install -D -m 0644 "$ROOTFS/etc/ssl/certs/ca-certificates.crt" \
        "$ROOTFS/usr/lib/properos/ssl/ca-certificates.crt"
fi

log "部署容器运行时"
install -D -m 0755 "$PROJECT/container/properos-container-setup" "$ROOTFS/usr/local/sbin/properos-container-setup"
install -D -m 0755 "$PROJECT/container/properos-container" "$ROOTFS/usr/local/bin/properos-container"

log "部署内核"
install -D -m 0644 "$DIST/kernel/vmlinuz-properos-25.0.0" "$ROOTFS/boot/vmlinuz-properos-25.0.0"

log "配置 live 启动行为"
# 安装器独占 tty1；tty2 保留交互登录，便于安装器异常时排查
ln -sf /dev/null "$ROOTFS/etc/systemd/system/getty@tty1.service"
mkdir -p "$ROOTFS/etc/systemd/system/multi-user.target.wants"
ln -sf /etc/systemd/system/properos-live-installer.service \
    "$ROOTFS/etc/systemd/system/multi-user.target.wants/properos-live-installer.service"
ln -sf /lib/systemd/system/getty@.service \
    "$ROOTFS/etc/systemd/system/getty.target.wants/getty@tty2.service" 2>/dev/null || true

cat > "$ROOTFS/etc/issue" <<'EOF'

  ██████╗ ██████╗  ██████╗ ██████╗ ███████╗██████╗  ██████╗ ███████╗
  ██╔══██╗██╔══██╗██╔═══██╗██╔══██╗██╔════╝██╔══██╗██╔═══██╗██╔════╝
  ██████╔╝██████╔╝██║   ██║██████╔╝█████╗  ██████╔╝██║   ██║███████╗
  ██╔═══╝ ██╔══██╗██║   ██║██╔══██╗██╔══╝  ██╔══██╗██║   ██║╚════██║
  ██║     ██║  ██║╚██████╔╝██║  ██║███████╗██║  ██║╚██████╔╝███████║
  ╚═╝     ╚═╝  ╚═╝ ╚═════╝ ╚═╝  ╚═╝╚══════╝╚═╝  ╚═╝ ╚═════╝ ╚══════╝

  ProperOS 25.0.0  ·  Kernel KVER_PLACEHOLDER  ·  \l

EOF
sed -i "s/KVER_PLACEHOLDER/$KVER/" "$ROOTFS/etc/issue"

log "启用时间同步（live 与安装后的系统都需要，否则 APT 会因时钟不准失败）"
mkdir -p "$ROOTFS/etc/systemd/system/sysinit.target.wants"
ln -sf /lib/systemd/system/systemd-timesyncd.service \
    "$ROOTFS/etc/systemd/system/sysinit.target.wants/systemd-timesyncd.service" 2>/dev/null || true

log "清理 live 环境残留"
rm -rf "$ROOTFS/var/cache/apt/archives/"*.deb
rm -f "$ROOTFS/etc/ssh/ssh_host_"*
: > "$ROOTFS/etc/machine-id"

# live 环境不需要 sshd 与串口登录，避免启动期反复失败与设备超时噪音
ln -sf /dev/null "$ROOTFS/etc/systemd/system/ssh.service"
ln -sf /dev/null "$ROOTFS/etc/systemd/system/serial-getty@ttyS0.service"

log "rootfs 就绪：$(du -sh "$ROOTFS" | cut -f1)"
