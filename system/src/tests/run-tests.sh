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
    "$CC" "${FLAGS[@]}" "-I$ROOT/common" \
        -o "$OUT/$name" "$HERE/test_$name.c" "$@"
    "$OUT/$name"
}

build_run sha256  "$ROOT/common/sha256.c"
build_run volume  "$ROOT/common/volume.c" "$ROOT/common/util.c"
build_run cfgdb   "$ROOT/prosd/cfgdb.c" "$ROOT/prosd/audit.c" "$ROOT/common/util.c"

# 会话脚本回归（纯 shell，不需要编译器）：pkill 截断坑、扫描输出判定、
# 安装器空密码 root 三件套。见 issue #3。
if command -v sh >/dev/null 2>&1; then
    echo "== session-script"
    bash "$HERE/test-session-script.sh"
    echo "== volume-contract"
    bash "$HERE/test-volume-contract.sh"
    echo "== prosd-contract"
    bash "$HERE/test-prosd-contract.sh"
fi

echo "All tests passed."
