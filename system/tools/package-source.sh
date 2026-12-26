#!/usr/bin/env bash
# 打包 ProperOS 25.0.0 源码（不含内核源码树、rootfs、镜像等构建产物）
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/dist/ProperOS-25.0.0-source.zip"
STAGE="$(mktemp -d)"
NAME="ProperOS-25.0.0"

mkdir -p "$ROOT/dist"
rm -f "$OUT"

cleanup() { rm -rf "$STAGE"; }
trap cleanup EXIT

mkdir -p "$STAGE/$NAME"
cd "$ROOT"
cp -a README.md NOTICE .gitignore src build installer overlay tools docs kernel site \
      "$STAGE/$NAME/"
# CHANGELOG 放在仓库根目录，与 GitHub Release 的发布标识一起维护
cp -a ../CHANGELOG.md "$STAGE/$NAME/"

# 清掉编译中间产物，只保留源码
find "$STAGE/$NAME/src" -name '*.o' -o -name '*.a' -o -name '*.d' | xargs -r rm -f
rm -rf "$STAGE/$NAME"/src/build
# 打包产物（.ppkg / 旧 .jspk）不进源码包，避免校验和不一致
rm -rf "$STAGE/$NAME"/build/apps
find "$STAGE/$NAME/docs" -name '*.pdf' -delete 2>/dev/null || true

# 清单与校验
{
    echo "ProperOS 25.0.0 Mobile · source package"
    echo "Vendor      : ByUsi Studio"
    echo "Developer   : 北啊呢"
    echo "App ID prefix: miao.byusistudio"
    echo "Package date: $(date -u '+%Y-%m-%d %H:%M:%S UTC')"
    echo
    echo "Contents:"
    echo "  src/        ProLoader / StBoot / bootctl / properd / prosd / libpro / prokmg / sudo-gate"
    echo "  build/      ARM64 构建脚本"
    echo "  installer/  安装脚本与 live init（whiptail 向导 + initramfs /init）"
    echo "  overlay/    系统根文件系统叠加层（systemd 单元、配置、EFI 引导器）"
    echo "  tools/      MOK 登记、商店签名密钥、源码打包"
    echo "  docs/       架构、构建、验证、移植文档与截图"
    echo "  site/       官网源码（index.html + assets）"
    echo "  kernel/     内核 defconfig"
    echo
    echo "Build:"
    echo "  bash build/arch/arm64/10-kernel.sh   # 需要 aarch64 交叉工具链 + qemu-user-static"
    echo "  bash build/arch/arm64/20-rootfs.sh   # 内部会 make 组件并安装系统包"
    echo "  bash build/arch/arm64/30-initramfs.sh"
    echo "  bash build/arch/arm64/40-image.sh    # 生成预装磁盘镜像"
    echo "  bash build/arch/arm64/50-iso.sh      # 生成安装 ISO"
    echo
    echo "Install layout:"
    echo "  系统分区只读 + /data overlay；/etc 与 /usr 按槽隔离，应用来自 Debian/KDE apt"
    echo "  应用运行在 KWin/Wayland 会话里，作为普通 Wayland 客户端开窗口"
} > "$STAGE/$NAME/BUILD-INFO.txt"

( cd "$STAGE/$NAME" && find . -type f ! -name SHA256SUMS -print0 \
    | sort -z | xargs -0 sha256sum > SHA256SUMS )

cd "$STAGE"
zip -rq9 "$OUT" "$NAME" -x "*/src/build/*" "*/build/apps/*"
cd "$ROOT"

SIZE=$(du -h "$OUT" | cut -f1)
echo "已生成 $OUT（$SIZE，$(( $(unzip -l "$OUT" | tail -1 | awk '{print $2}') )) 个文件）"
unzip -l "$OUT" | tail -3
