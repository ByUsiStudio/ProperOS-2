#!/usr/bin/env bash
# ProperOS 25.0.0 Mobile · ARM64 一键构建
# 内核 → rootfs → initramfs → 镜像 → ISO（每步都可单独执行）
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
START=$(date +%s)

bash "$HERE/10-kernel.sh"
bash "$HERE/20-rootfs.sh"
bash "$HERE/30-initramfs.sh"
bash "$HERE/40-image.sh"
bash "$HERE/50-iso.sh"

echo
echo "构建耗时: $(( ($(date +%s)-START)/60 )) 分 $(( ($(date +%s)-START)%60 )) 秒"
ls -lh "$HERE/../../../dist" 2>/dev/null || true
