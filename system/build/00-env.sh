#!/bin/bash
# 公共环境变量
set -euo pipefail

export KVER="${KVER:-7.3.6}"
export KERNEL_VERSION="$KVER"
export KMAJOR="${KMAJOR:-7.3}"
export DEBIAN_SUITE="${DEBIAN_SUITE:-bookworm}"
export DEBIAN_MIRROR="${DEBIAN_MIRROR:-http://mirrors.tuna.tsinghua.edu.cn/debian}"
export KERNEL_MIRROR="${KERNEL_MIRROR:-https://mirrors.tuna.tsinghua.edu.cn/kernel}"
export JOBS="${JOBS:-$(nproc)}"

export PROJECT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export REPO="$PROJECT"
# WSL / 普通用户没有 /root 写权限：默认工作目录按身份选，可用 WORK 覆盖
if [ -z "${WORK:-}" ]; then
    if [ "$(id -u)" = 0 ]; then
        WORK=/root/build
    else
        WORK="${HOME:-/tmp}/properos-build"
    fi
fi
export WORK
export CACHE="$WORK/cache"
export DIST="$PROJECT/dist"
export ISO_NAME="ProperOS-25.0.0-amd64.iso"
export VOLID="PROPEROS2500"

export KERNEL_SRC="$WORK/linux-$KVER"
export KERNEL_SRC_ARM64="$WORK/linux-arm64"
export ROOTFS="$WORK/rootfs"
export ROOTFS_ARM64="$WORK/rootfs-arm64"
export INITRAMFS="$WORK/initramfs"
export ISODIR="$WORK/iso"
export ISODIR_ARM64="$WORK/iso-arm64"

mkdir -p "$WORK" "$DIST" || {
    printf '\033[1;31m[error]\033[0m 无法创建工作目录 %s / %s（权限不足？设置 WORK=可写路径）\n' "$WORK" "$DIST" >&2
    exit 1
}

log()  { printf '\033[1;36m[build]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[warn]\033[0m %s\n' "$*"; }
die()  { printf '\033[1;31m[error]\033[0m %s\n' "$*" >&2; exit 1; }

require() {
    for t in "$@"; do
        command -v "$t" >/dev/null 2>&1 || die "缺少工具: $t"
    done
}

# 把目录下所有脚本/配置的 CRLF 换行改成 LF。
# 在 Windows 工作区构建时（core.autocrlf=true）源文件是 CRLF，直接装进镜像会：
#   - 让 #!/bin/busybox sh 变成 "sh\r" → live init 报 applet not found → 内核 panic
#   - 让 #!/bin/sh 脚本首行解析失败 → 图形会话/服务起不来（黑屏）
#   - 让 systemd 单元、fstab、os-release 带尾 \r，解析异常
# 所以拷贝进 rootfs/initramfs 之后统一清洗一遍，与宿主机换行设置解耦。
lf_fix() {
    [ $# -gt 0 ] || return 0
    local f
    # 一次性找出含 CR 的文本文件再批量清洗：grep -I 跳过二进制，
    # 避免把 busybox / ELF 里的 0x0d 字节当成换行改坏。
    while IFS= read -r f; do
        [ -f "$f" ] || continue
        case "$f" in
            *.png|*.jpg|*.jpeg|*.gif|*.ico|*.gz|*.xz|*.zst|*.zip|*.iso|*.img|\
            *.qcow2|*.ppkg|*.jspk|*.deb|*.efi|*.fd|*.o|*.a|*.so|*.bin) continue ;;
        esac
        sed -i 's/\r$//' "$f" 2>/dev/null || true
    done < <(LC_ALL=C grep -rlI $'\r' "$@" 2>/dev/null || true)
}
