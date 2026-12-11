#!/usr/bin/env bash
# 会话脚本回归测试（issue #3）
#
# 覆盖三件在镜像里没法靠人眼看出来的事：
#   1. 不再出现 `pkill -x startplasmamobile / startplasma-wayland`——
#      comm 被内核截断到 15 字节，这类写法永远杀不掉，会话回落时
#      KWin 会残留并抢走 DRM master。
#   2. 扫描输出判定：dpms=On 但 primary plane 没点亮时不能算「画面是亮的」，
#      同时驱动不给 plane 名字时必须给「判定不了」，不能误判真机黑屏。
#   3. install.sh 的空密码 root 三件套（清空 shadow / PAM nullok /
#      securetty 放行串口）不能被静默跳过。
#
# 用法：bash test-session-script.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/.." && pwd)"          # system/src
REPO="$(cd "$SRC/.." && pwd)"          # system
SESSION="$REPO/overlay/usr/bin/properos-session"
UNIT="$REPO/overlay/usr/lib/systemd/system/properos-session.service"
INSTALLER="$REPO/installer/install.sh"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK" 2>/dev/null || true' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "  ok: $*"; }

[ -f "$SESSION" ] || fail "找不到 $SESSION"

# ---- 1. 语法 ----
sh -n "$SESSION" || fail "properos-session 语法错误"
pass "properos-session 语法"

# ---- 2. 15 字符截断的残留写法（注释里提到不算）----
strip_comments() { sed -E 's/#.*$//' "$1"; }
if strip_comments "$SESSION" | grep -nE 'pkill[[:space:]]+(-[A-Za-z]+[[:space:]]+)*-x[[:space:]]+startplasma' >/dev/null; then
    fail "properos-session 仍在用 pkill -x startplasma*（comm 截断，永远零匹配）"
fi
if strip_comments "$UNIT" | grep -nE 'pkill[[:space:]]+(-[A-Za-z]+[[:space:]]+)*-x[[:space:]]+startplasma' >/dev/null; then
    fail "properos-session.service 的 ExecStop 仍在用 pkill -x startplasma*"
fi
grep -q 'properos-session --cleanup' "$UNIT" || fail "单元 ExecStop 没走 --cleanup 清理路径"
pass "会话清理不再依赖 pkill -x startplasma*"

# ---- 3. scanout 判定 ----
# 只 source 函数，不跑主流程
export PROPEROS_SESSION_SOURCE_ONLY=1

fixture() {
    local name="$1" body="$2" dir="$WORK/$1"
    mkdir -p "$dir/0"
    printf '%s\n' "$body" > "$dir/0/state"
    echo "$dir"
}

case_rc() {
    PROPEROS_DRM_STATE_DIR="$1" sh -c \
        '. "$1"
         scanout_has_plane
         printf "%s" "$?"' _ "$SESSION"
}

LIT=$(fixture lit "$(cat <<'EOF'
crtc[41]: virtio_gpu_crtc
	enable=1
	active=1
	plane_mask=5

connector[42]: Virtual-1
	connector id=42
	crtc=virtio_gpu_crtc
	status=connected

plane[43]: virtio_gpu_primary
	crtc=virtio_gpu_crtc
	fb=41
	crtc-pos=720x1280+0+0

plane[51]: virtio_gpu_cursor
	crtc=virtio_gpu_crtc
	fb=45
EOF
)")

BLACK=$(fixture black "$(cat <<'EOF'
crtc[41]: virtio_gpu_crtc
	enable=1
	active=1
	plane_mask=2

connector[42]: Virtual-1
	connector id=42
	crtc=virtio_gpu_crtc
	status=connected

plane[43]: virtio_gpu_primary
	crtc=(null)
	fb=0

plane[51]: virtio_gpu_cursor
	crtc=virtio_gpu_crtc
	fb=45
EOF
)")

INACTIVE=$(fixture inactive "$(cat <<'EOF'
crtc[41]: virtio_gpu_crtc
	enable=0
	active=0

plane[43]: virtio_gpu_primary
	crtc=virtio_gpu_crtc
	fb=41
EOF
)")

NONAME=$(fixture noname "$(cat <<'EOF'
crtc[41]: foo_crtc
	enable=1
	active=1

plane[43]:
	crtc=foo_crtc
	fb=41
EOF
)")

[ "$(case_rc "$LIT")" = 0 ] || fail "primary 已点亮时应判 0"
pass "primary 点亮 → 0（画面在）"

[ "$(case_rc "$BLACK")" = 1 ] || fail "只有 cursor plane 时应判 1（dpms=On 也是黑的）"
pass "只有 cursor plane → 1（不算点亮）"

[ "$(case_rc "$INACTIVE")" = 1 ] || fail "CRTC 未激活时应判 1"
pass "CRTC 未激活 → 1"

[ "$(case_rc "$NONAME")" = 2 ] || fail "plane 无名字时应判 2（无法判定）"
pass "plane 无名字 → 2（不误判真机）"

mkdir -p "$WORK/empty"
[ "$(case_rc "$WORK/empty")" = 2 ] || fail "没有 state 文件时应判 2"
pass "没有 state → 2"

# ---- 4. prokmg 缺失时的 --cleanup 兜底 ----
PROKMG=/nonexistent/prokmg sh "$SESSION" --cleanup >/dev/null 2>&1 \
    || fail "--cleanup 在缺 prokmg 时应返回 0"
pass "--cleanup 缺 prokmg 也不报错"

# ---- 5. 安装器空密码 root 三件套 ----
for pat in 'passwd -d root' 'nullok' 'securetty' 'autologin root'; do
    grep -q -- "$pat" "$INSTALLER" || fail "install.sh 缺少空密码 root 的 $pat 处理"
done
grep -q 'awk -F: .*root.*\$2==""' "$INSTALLER" || fail "install.sh 没有校验 shadow 口令字段是否真的为空"
pass "安装器空密码 root 三件套齐全并自检"

echo "session-script tests passed."
