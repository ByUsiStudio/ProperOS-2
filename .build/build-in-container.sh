#!/usr/bin/env bash
# ProperOS 25.0.0 Mobile · 容器内构建 wrapper
# 用法（在 Docker 容器内，root 用户）：
#   bash /workspace/properos-2.5/.build/build-in-container.sh
set -euo pipefail

REPO_MOUNT=/workspace/properos-2.5
export WORK=/root/build
export CACHE="$WORK/cache"
mkdir -p "$WORK" "$CACHE"

# 内核源码包：README 提到 kernel/source-tarball/linux-7.3.6.tar.xz，但仓库里缺失。
# 由于 dist/kernel/Image-properos-25.0.0 已存在，跳过内核编译，直接复用。
# 10-kernel.sh 需要时再从缓存解压；这里不触发内核编译。

cd "$REPO_MOUNT"

echo "===== 检查关键产物 ====="
ls -lh system/dist/kernel/Image-properos-25.0.0 || { echo "缺少内核 Image，需先构建内核"; exit 1; }

echo "===== 20 rootfs ====="
bash system/build/arch/arm64/20-rootfs.sh

echo "===== 30 initramfs ====="
bash system/build/arch/arm64/30-initramfs.sh

echo "===== 40 image ====="
bash system/build/arch/arm64/40-image.sh

echo "===== 50 iso ====="
bash system/build/arch/arm64/50-iso.sh

echo "===== DONE ====="
ls -lh system/dist/*.iso system/dist/*.img 2>/dev/null || true
