#!/usr/bin/env bash
set -u
ROOT=/root/build/rootfs-arm64
MIRROR=http://mirrors.tuna.tsinghua.edu.cn/debian
PKGS="systemd,systemd-sysv,systemd-timesyncd,udev,dbus,sudo,ca-certificates,iproute2,iputils-ping,curl,wget,nano,less,openssh-server,podman,buildah,skopeo,uidmap,slirp4netns,fuse-overlayfs,netavark,aardvark-dns,nftables,iptables,busybox-static,parted,dosfstools,e2fsprogs,grub-efi-arm64-bin,grub2-common,console-setup,kbd,locales,tzdata,file,rsync,psmisc,procps,kmod,util-linux,tar,gzip,xz-utils,zstd,whiptail,libwayland-dev,libc6-dev,linux-libc-dev,gdisk"
rm -rf "$ROOT"; mkdir -p "$ROOT"
echo "START $(date -Is)"
debootstrap --variant=minbase --arch=arm64 --foreign --include="$PKGS" trixie "$ROOT" "$MIRROR" > /root/build/logs/dbg-debootstrap.log 2>&1
rc=$?
echo "RC=$rc END $(date -Is)"
tail -20 /root/build/logs/dbg-debootstrap.log
ls -la "$ROOT/etc/debian_version" 2>&1
