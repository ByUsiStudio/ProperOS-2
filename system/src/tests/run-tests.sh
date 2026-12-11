#!/usr/bin/env bash
# 宿主机（Linux / WSL）单元测试：gcc + ASan/UBSan
# 用法：bash run-tests.sh            默认带 ASan/UBSan
#       SAN=0 bash run-tests.sh       关闭 sanitizer
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
CC="${CC:-cc}"
OUT="$HERE/build"
mkdir -p "$OUT"

FLAGS=(-std=gnu11 -O1 -g -Wall -Wextra -fno-omit-frame-pointer)
if [ "${SAN:-1}" = 1 ]; then
    FLAGS+=(-fsanitize=address,undefined)
fi

build_run() {
    local name="$1"; shift
    echo "== $name"
    "$CC" "${FLAGS[@]}" "-I$ROOT/common" "-I$ROOT/jspk" \
        -o "$OUT/$name" "$HERE/test_$name.c" "$@"
    "$OUT/$name"
}

build_run sha256  "$ROOT/common/sha256.c"
build_run json    "$ROOT/jspk/json.c"
build_run inflate "$ROOT/jspk/inflate.c"
build_run zip     "$ROOT/jspk/zip.c" "$ROOT/jspk/inflate.c"

# 解析器冒烟 fuzz：默认关闭（耗时约数秒），FUZZ=1 打开
if [ "${FUZZ:-0}" = 1 ]; then
    echo "== fuzz-smoke"
    "$CC" "${FLAGS[@]}" "-I$ROOT/common" "-I$ROOT/jspk" \
        -o "$OUT/fuzz-smoke" "$HERE/fuzz-smoke.c" \
        "$ROOT/jspk/json.c" "$ROOT/jspk/inflate.c" "$ROOT/jspk/zip.c"
    "$OUT/fuzz-smoke"
fi

# 会话脚本回归（纯 shell，不需要编译器）：pkill 截断坑、扫描输出判定、
# 安装器空密码 root 三件套。见 issue #3。
if command -v sh >/dev/null 2>&1; then
    echo "== session-script"
    bash "$HERE/test-session-script.sh"
fi

echo "All tests passed."
