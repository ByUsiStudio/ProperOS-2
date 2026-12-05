#!/usr/bin/env bash
# ProperOS 25.0.0 Mobile · ARM64 内核构建
# 目标：Linux 7.3.6 / arm64 / 单 Image（无模块，容器与手机基础驱动内建）
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/00-env.sh"

SRC="${KERNEL_SRC_ARM64:-/root/build/linux-arm64}"
JOBS="${JOBS:-5}"
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
export KBUILD_BUILD_USER=byusi KBUILD_BUILD_HOST=properos

if [ ! -f "$SRC/Makefile" ]; then
    log "解压内核源码到 $SRC"
    mkdir -p "$SRC"
    tar -xJf "$CACHE/linux-${KERNEL_VERSION}.tar.xz" -C "$SRC" --strip-components=1
fi

cd "$SRC"
# 内核源码树同样可能是 CRLF 检出（Windows core.autocrlf=true）：
# Makefile 带 \r 会直接 "missing separator"，宏里的续行符 \ + \r 也会失效。
log "归一化内核源码换行（CRLF → LF）"
lf_fix "$SRC"

# 基线配置：优先用仓库里保存的 defconfig（上一次成功构建的完整配置）。
# 只用 `make defconfig` 从零生成会丢驱动——arm64 defconfig 里 BLK_DEV_SR /
# CDROM / SCSI_VIRTIO / DRM_VIRTIO_GPU 等是 =m 或未选，而本内核 CONFIG_MODULES=n，
# 于是安装器找不到光驱（"installation media ... not found"）、qemu 里也没有 GPU
# 节点。保存的 defconfig 已经包含这些内建项，必须作为基线叠加增量修改。
BASE_CFG="$REPO/kernel/properos_25.0.0_arm64_defconfig"
if [ -f "$BASE_CFG" ]; then
    log "使用仓库基线配置 $BASE_CFG"
    # Windows 工作区里该文件可能是 CRLF；kconfig 不接受带 \r 的行
    tr -d '\r' < "$BASE_CFG" > .config
    make -s olddefconfig
else
    log "生成 arm64 基线配置（无保存的 defconfig）"
    make -s defconfig
fi

log "叠加 ProperOS Mobile 配置"
./scripts/config \
    --disable MODULES --disable MODULE_SIG \
    --disable DEBUG_INFO --disable DEBUG_INFO_REDUCED \
    --disable DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT \
    --disable DEBUG_INFO_DWARF4 --disable DEBUG_INFO_DWARF5 \
    --enable DEBUG_INFO_NONE \
    --enable NAMESPACES --enable UTS_NS --enable IPC_NS --enable PID_NS --enable NET_NS --enable USER_NS \
    --enable CGROUPS --enable CGROUP_PIDS --enable CGROUP_FREEZER --enable CGROUP_BPF --enable CGROUP_SCHED \
    --enable MEMCG --enable SECCOMP --enable SECCOMP_FILTER --enable BPF_SYSCALL --enable BPF_JIT \
    --enable OVERLAY_FS --enable EROFS_FS --enable EROFS_FS_ZIP --enable TMPFS --enable DEVTMPFS \
    --enable DEVTMPFS_MOUNT --enable EXT4_FS --enable SQUASHFS --enable SQUASHFS_XZ --enable F2FS_FS \
    --enable BLK_DEV_INITRD --enable RD_GZIP \
    --enable EFI --enable EFI_STUB --enable VIRTIO --enable VIRTIO_PCI --enable VIRTIO_MMIO \
    --enable VIRTIO_BLK --enable VIRTIO_NET --enable VIRTIO_CONSOLE --enable VIRTIO_GPU \
    --enable DRM_VIRTIO_GPU --enable VIRTIO_INPUT \
    --enable SCSI --enable BLK_DEV_SR --enable CDROM --enable CHR_DEV_SG --enable SCSI_VIRTIO \
    --enable USB_STORAGE --enable USB_UAS \
    --enable DRM --enable DRM_SIMPLEDRM --enable FB --enable FRAMEBUFFER_CONSOLE --enable VT \
    --enable SYSFB --enable SYSFB_SIMPLEFB --disable FB_EFI \
    --enable SERIAL_AMBA_PL011 --enable SERIAL_AMBA_PL011_CONSOLE \
    --enable INPUT_EVDEV --enable INPUT_TOUCHSCREEN \
    --enable TOUCHSCREEN_EDT_FT5X06 --enable TOUCHSCREEN_GOODIX --enable TOUCHSCREEN_ATMEL_MXT \
    --enable BACKLIGHT_CLASS_DEVICE --enable BACKLIGHT_PWM --enable DRM_PANEL_SIMPLE \
    --enable MMC --enable MMC_SDHCI --enable MMC_SDHCI_OF_ARASAN --enable MMC_SDHCI_OF_ESDHC \
    --enable USB_SUPPORT --enable USB --enable USB_GADGET --enable USB_CONFIGFS --enable USB_DWC3 \
    --enable PHY_QCOM_QMP --enable PINCTRL_QCOM --enable PINCTRL_MTK \
    --enable POWER_RESET --enable POWER_RESET_SYSCON --enable REGULATOR --enable QCOM_SPMI_REGULATOR \
    --enable ARCH_QCOM --enable ARCH_MEDIATEK --enable ARCH_ROCKCHIP --enable ARCH_SUNXI \
    --enable PCI --enable PCIE_QCOM --enable PCIE_DW \
    --enable INET --enable UNIX --enable PACKET --enable IPV6 --enable NETFILTER --enable NF_CONNTRACK \
    --enable NF_NAT --enable VETH --enable BRIDGE --enable TUN --enable MACVLAN --enable IPVLAN \
    --enable DUMMY --enable NFS_FS --enable CIFS --enable ISO9660_FS --enable VFAT --enable MSDOS_FS \
    --enable CRYPTO_SHA256 --enable CRYPTO_SHA512 --enable CRYPTO_AES --enable CRYPTO_XTS \
    --enable DM_CRYPT --enable BLK_DEV_DM --enable DM_VERITY --enable KEYS \
    --enable NF_TABLES --enable NF_TABLES_INET --enable NF_TABLES_NETDEV --enable NF_TABLES_IPV4 \
    --enable NF_TABLES_IPV6 --enable NFT_NAT --enable NFT_MASQ --enable NFT_CT --enable NFT_COMPAT \
    --enable NFT_FIB_INET --enable NFT_CHAIN_NAT_IPV4 --enable NFT_CHAIN_NAT_IPV6 \
    --enable NFT_REDIR --enable NFT_REJECT \
    --enable NETFILTER_XTABLES --enable NETFILTER_XTABLES_LEGACY \
    --enable IP_NF_IPTABLES --enable IP_NF_IPTABLES_LEGACY --enable IP6_NF_IPTABLES_LEGACY \
    --enable NETFILTER_ADVANCED --enable IP_NF_FILTER --enable IP_NF_NAT --enable IP_NF_MANGLE \
    --enable IP_NF_TARGET_MASQUERADE --enable IP_NF_TARGET_REDIRECT --enable IP_NF_TARGET_REJECT \
    --enable IP6_NF_FILTER --enable IP6_NF_NAT --enable IP6_NF_TARGET_MASQUERADE \
    --enable NETFILTER_XT_NAT --enable NETFILTER_XT_MATCH_CONNTRACK --enable NETFILTER_XT_MARK \
    --enable NETFILTER_XT_MATCH_MULTIPORT --enable NETFILTER_XT_MATCH_STATE \
    --enable NETFILTER_XT_MATCH_COMMENT --enable NETFILTER_XT_MATCH_ADDRTYPE \
    --enable NETFILTER_XT_MATCH_LIMIT --enable NETFILTER_XT_MATCH_TCPMSS \
    --enable NETFILTER_XT_TARGET_CHECKSUM --enable NETFILTER_XT_TARGET_REDIRECT \
    --enable NETFILTER_XT_TARGET_DNAT --enable NETFILTER_XT_TARGET_SNAT \
    --enable NETFILTER_XT_TARGET_TCPMSS --enable NETFILTER_XT_TARGET_LOG --enable NETFILTER_XT_TARGET_REJECT \
    >/dev/null

make -s olddefconfig

log "关键配置校验"
FAIL=0
for k in CONFIG_OVERLAY_FS CONFIG_EROFS_FS CONFIG_USER_NS CONFIG_CGROUPS CONFIG_VETH \
         CONFIG_NF_TABLES CONFIG_IP_NF_NAT CONFIG_NETFILTER_ADVANCED CONFIG_BPF_SYSCALL \
         CONFIG_DRM_SIMPLEDRM CONFIG_SYSFB_SIMPLEFB CONFIG_EFI_STUB CONFIG_VIRTIO_BLK CONFIG_F2FS_FS \
         CONFIG_BLK_DEV_SR CONFIG_CDROM CONFIG_SCSI_VIRTIO CONFIG_DRM_VIRTIO_GPU CONFIG_ISO9660_FS; do
    if grep -q "^$k=y" .config; then
        printf '  %-34s y\n' "$k"
    else
        printf '  %-34s MISSING\n' "$k"; FAIL=1
    fi
done
# efifb 是 x86 的 legacy 驱动。arm64 上它和 simpledrm 抢同一块 EFI 帧缓冲，
# 抢不到就打印 "efifb: cannot acquire aperture / probe failed with error -16"。
# 固件的 GOP 帧缓冲交给 simpledrm 接管即可（会作为 card0/fb0 提供控制台，
# 真正的显示驱动如 virtio-gpu 起来后会自动顶替它）。
if grep -q "^CONFIG_FB_EFI=y" .config; then
    printf '  %-34s y（应为 n，会与 simpledrm 抢 aperture）\n' "CONFIG_FB_EFI"; FAIL=1
else
    printf '  %-34s n\n' "CONFIG_FB_EFI"
fi
[ "$FAIL" -eq 0 ] || die "内核配置缺项，终止构建"

log "编译 Image（-j$JOBS）"
time make -s -j"$JOBS" Image
ls -lh arch/arm64/boot/Image

install -Dm644 arch/arm64/boot/Image "$DIST/kernel/Image-properos-25.0.0"
install -Dm644 .config "$DIST/kernel/config-25.0.0-properos-arm64"
install -Dm644 .config "$REPO/kernel/properos_25.0.0_arm64_defconfig"
log "ARM64 内核完成：$DIST/kernel/Image-properos-25.0.0"
