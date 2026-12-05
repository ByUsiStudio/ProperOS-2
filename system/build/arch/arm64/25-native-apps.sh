#!/usr/bin/env bash
# 构建全部原生 .ppkg 应用并打包（无 JSON UI）。
# 每个 apps-native/<名字>/manifest.json 声明 runtime=native + binary=bin/<名字>。
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$HERE/../../00-env.sh"

ARCH="${ARCH:-arm64}"
SRC="$PROJECT/src"
APPS="$PROJECT/apps-native"
OUT="$WORK/apps-native"
mkdir -p "$OUT"

log "编译原生应用（$ARCH）"
make -C "$SRC" ARCH="$ARCH" -s native-apps

for dir in "$APPS"/*/; do
    name="$(basename "$dir")"
    [ -f "$dir/manifest.json" ] || continue
    [ "$name" = "common" ] && continue
    bin="$SRC/build/$ARCH/${name}-native"
    [ -x "$bin" ] || { warn "跳过 $name：未生成 $bin"; continue; }
    mkdir -p "$dir/bin"
    cp -f "$bin" "$dir/bin/$name"
    python3 "$PROJECT/tools/ppkg-app.py" build "$dir" \
        "$OUT/properos-app-$name-native-25.0.0.ppkg"
done

log "产物目录: $OUT"
