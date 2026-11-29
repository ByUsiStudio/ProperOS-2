#!/usr/bin/env bash
# 构建原生 .ppkg 应用示例（welcome），并打包为 .ppkg。
# 这些应用不包含 JSON UI：界面由 C 直接调用 gfx 绘制。
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$HERE/../00-env.sh"

ARCH="${ARCH:-arm64}"
SRC="$PROJECT/src"
OUT="$WORK/apps-native"
mkdir -p "$OUT" "$SRC/../apps-native/welcome/bin"

log "编译原生应用（$ARCH）"
make -C "$SRC" ARCH="$ARCH" -s "$SRC/build/$ARCH/welcome-native"
cp -f "$SRC/build/$ARCH/welcome-native" "$SRC/../apps-native/welcome/bin/welcome"

log "打包 .ppkg（未签名；正式发布由商店私钥签名）"
python3 "$PROJECT/tools/ppkg-app.py" build \
    "$SRC/../apps-native/welcome" "$OUT/properos-app-welcome-native-25.0.0.ppkg"

log "产物: $OUT/properos-app-welcome-native-25.0.0.ppkg"
