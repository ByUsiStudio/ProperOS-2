#!/usr/bin/env bash
# Temporary v8 release-candidate build driver (not committed).
set -euo pipefail
export WORK=/root/build
export JOBS=4
export CARGO_NET_OFFLINE=true
export DEBIAN_MIRROR_ARM64="${DEBIAN_MIRROR_ARM64:-http://mirrors.tuna.tsinghua.edu.cn/debian}"
cd /mnt/e/ByUsi/Projects/ProperOS_2.5/system
mkdir -p "$WORK/logs"

echo "== 20-rootfs $(date -Is)"
bash build/arch/arm64/20-rootfs.sh > "$WORK/logs/v8-20-rootfs.log" 2>&1
echo "== 30-initramfs $(date -Is)"
bash build/arch/arm64/30-initramfs.sh > "$WORK/logs/v8-30-initramfs.log" 2>&1
echo "== 40-image $(date -Is)"
bash build/arch/arm64/40-image.sh > "$WORK/logs/v8-40-image.log" 2>&1
echo "== 50-iso $(date -Is)"
bash build/arch/arm64/50-iso.sh > "$WORK/logs/v8-50-iso.log" 2>&1

echo "== sha256 / source zip $(date -Is)"
cd dist
sha256sum ProperOS-25.0.0-arm64.iso > ProperOS-25.0.0-arm64.iso.sha256
bash ../tools/package-source.sh > "$WORK/logs/v8-package-source.log" 2>&1 || true
ls -lh ProperOS-25.0.0-arm64.iso ProperOS-25.0.0-arm64.iso.sha256
cat ProperOS-25.0.0-arm64.iso.sha256
echo "== done $(date -Is)"
