#!/bin/sh
# 构建 ARM64 静态二进制。用法: ./build.sh [--download-musl]
set -eu

OUT_DIR=${OUT_DIR:-dist}
TARGET=aarch64-unknown-linux-musl
BIN=prokmg

need_musl=0
for arg in "$@"; do
    case "$arg" in
        --download-musl) need_musl=1 ;;
        *) echo "未知参数: $arg" >&2; exit 2 ;;
    esac
done

if ! command -v aarch64-linux-musl-gcc >/dev/null 2>&1; then
    if [ "$need_musl" -eq 1 ]; then
        echo "==> 下载 musl 交叉工具链 (musl.cc)"
        curl -fL -o /tmp/aarch64-linux-musl-cross.tgz \
            https://musl.cc/aarch64-linux-musl-cross.tgz
        mkdir -p /opt
        tar xzf /tmp/aarch64-linux-musl-cross.tgz -C /opt
        PATH=/opt/aarch64-linux-musl-cross/bin:$PATH
        export PATH
    else
        echo "缺少 aarch64-linux-musl-gcc。" >&2
        echo "  方案一: 把 musl 交叉编译器加进 PATH" >&2
        echo "  方案二: ./build.sh --download-musl  (联网下载到 /opt)" >&2
        echo "  方案三: 改用 gnu-static: cargo build --release --target aarch64-unknown-linux-gnu" >&2
        exit 2
    fi
fi

if ! rustup target list --installed | grep -qx "$TARGET"; then
    echo "==> rustup target add $TARGET"
    rustup target add "$TARGET"
fi

echo "==> cargo build --release --target $TARGET"
cargo build --release --target "$TARGET"

mkdir -p "$OUT_DIR"
cp "target/$TARGET/release/$BIN" "$OUT_DIR/$BIN-aarch64"
chmod +x "$OUT_DIR/$BIN-aarch64"

echo "==> 产物自检"
file "$OUT_DIR/$BIN-aarch64"
if readelf -d "$OUT_DIR/$BIN-aarch64" 2>/dev/null | grep -q NEEDED; then
    echo "警告: 产物仍有动态依赖" >&2
else
    echo "静态链接: 无 dynamic section"
fi
readelf -h "$OUT_DIR/$BIN-aarch64" | grep -E "Machine|Type"
echo "OK -> $OUT_DIR/$BIN-aarch64"
