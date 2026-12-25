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
STRIPPED="$WORK/session.stripped"
strip_comments "$SESSION" > "$STRIPPED"
UNIT_STRIPPED="$WORK/unit.stripped"
strip_comments "$UNIT" > "$UNIT_STRIPPED"
if grep -nE 'pkill[[:space:]]+(-[A-Za-z]+[[:space:]]+)*-x[[:space:]]+startplasma' "$STRIPPED" >/dev/null; then
    fail "properos-session 仍在用 pkill -x startplasma*（comm 截断，永远零匹配）"
fi
if grep -nE 'pkill[[:space:]]+(-[A-Za-z]+[[:space:]]+)*-x[[:space:]]+startplasma' "$UNIT_STRIPPED" >/dev/null; then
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

# issue #3 的实测硬件就是这样：virtio-gpu 用 drm_universal_plane_init(..., NULL)
# 建 plane，内核命名成 plane-31，名字里没有 primary。按名字判会一路「无法判定」
# → 当成亮着 → 黑屏永远不被发现。这两个 fixture 就是钉住这一点。
GENERIC_LIT=$(fixture generic-lit "$(cat <<'EOF'
crtc[40]: plane-31
	enable=1
	active=1

connector[41]: Virtual-1
	crtc=plane-31
	status=connected

plane[42]: plane-31
	crtc=plane-31
	fb=38
	crtc-pos=720x1280+0+0

plane[43]: plane-32
	crtc=plane-31
	fb=39
	crtc-pos=64x64+328+608
EOF
)")

GENERIC_CURSOR=$(fixture generic-cursor "$(cat <<'EOF'
crtc[40]: plane-31
	enable=1
	active=1

connector[41]: Virtual-1
	crtc=plane-31
	status=connected

plane[42]: plane-31
	crtc=(null)
	fb=0
	crtc-pos=0x0+0+0

plane[43]: plane-32
	crtc=plane-31
	fb=39
	crtc-pos=64x64+328+608
EOF
)")

OLDKERN=$(fixture oldkern "$(cat <<'EOF'
crtc[40]: plane-31
	enable=1
	active=1

plane[42]: plane-31
	crtc=plane-31
	fb=38
EOF
)")

[ "$(case_rc "$GENERIC_LIT")" = 0 ] || fail "plane 名字是 plane-31、但目标区是整屏时应判 0"
pass "通用 plane 名 + 整屏目标区 → 0（不看名字）"

[ "$(case_rc "$GENERIC_CURSOR")" = 1 ] || fail "plane 名字是 plane-31、primary 无 fb 且只有 cursor 时应判 1"
pass "通用 plane 名 + 只有 cursor → 1（issue #3 的黑屏能被发现）"

[ "$(case_rc "$OLDKERN")" = 2 ] || fail "旧内核不打印 crtc-pos、名字也不含 primary 时应判 2"
pass "无几何信息 + 无 primary 名字 → 2（不误判）"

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

# ---- 4b. fbcon / vtconsole 必须让出扫描输出 ----
# 内核用 CONFIG_DRM_CLIENT_DEFAULT="fbdev" 构建，fbcon 以 DRM client 身份占着
# primary plane。不解绑的话 KWin 拿不到实际显示，屏幕全黑只剩鼠标指针。
n_unbind=$(grep -n 'bind_vtconsole 0' "$STRIPPED" | head -1 | cut -d: -f1)
n_launch=$(grep -n 'startplasmamobile &' "$STRIPPED" | head -1 | cut -d: -f1)
[ -n "$n_unbind" ] || fail "properos-session 启动合成器前没有解绑 vtconsole（fbcon 会占着 primary plane）"
[ -n "$n_launch" ] || fail "找不到 startplasmamobile 的启动点"
[ "$n_unbind" -lt "$n_launch" ] || fail "vtconsole 解绑必须发生在 startplasmamobile 之前"
grep -q 'bind_vtconsole 1' "$STRIPPED" \
    || fail "会话失败/退出时没有把 vtconsole 绑回来（会留下纯黑屏且看不到任何提示）"
pass "启动前解绑 fbcon、失败后绑回控制台"

# ---- 4c. 失败不能无限重试刷黑屏 ----
grep -q 'FAIL_LIMIT' "$STRIPPED" \
    || fail "会话失败缺少次数上限，systemd 会无限重启并反复刷黑屏"
pass "会话失败有次数上限，超出后停在可登录的 tty2"

# ---- 4c-2. 会话失败后的迟到进程看门狗（issue #3） ----
# startplasma-wayland 在前几秒还可能 fork 出新的 KWin，抢走 DRM master。
# 失败时必须等它真正退出，并在退出本单元前留 60 秒窗口反复收尸。
grep -q '^late_session_janitor()' "$STRIPPED" \
    || fail "会话失败缺少迟到进程看门狗 late_session_janitor"
if ! awk '/^session_fail\(\)/{f=1} f && /late_session_janitor/{found=1} f && /^}/{exit(found?0:1)} END{if(!f) exit 1}' "$STRIPPED"; then
    fail "session_fail 没有调用迟到进程看门狗"
fi
grep -q -- '-lt 12' "$STRIPPED" && grep -q 'sleep 5' "$STRIPPED" \
    || fail "迟到进程看门狗必须有界（12 × 5 秒 = 60 秒）"
grep -q 'SESSION_LAUNCHED' "$STRIPPED" \
    || fail "只有真正拉起过 Plasma 时才应等待迟到进程"
pass "会话失败后有 60 秒迟到进程看门狗"

# ---- 4d. 就绪超时不能再给虚拟 GPU 开短超时 ----
# issue #3 实测 QEMU/TCG 上 KWin 要 3 分钟才起来；原来虚拟 GPU 走 90 秒，
# KWin 还在初始化就被判失败、清掉，迟到的 startplasma 又拉起新的 KWin，
# 正好复现「进程并存 + 黑屏」。既然已经没有兜底桌面，多等只会更安全。
grep -q 'DEFAULT_READY=240' "$STRIPPED" \
    || fail "KWin 就绪超时不足 240 秒（TCG 上 KWin 可达 3 分钟）"
if grep -qE 'DEFAULT_READY=([0-9]{1,2}|1[0-9]{2})\b' "$STRIPPED"; then
    fail "properos-session 仍给虚拟 GPU 开短就绪超时"
fi
grep -q 'PROPEROS_PLASMA_SHELL_TIMEOUT' "$STRIPPED" \
    || fail "plasmashell 等待时间不可配置（TCG 上会误杀）"
pass "KWin/plasmashell 等待时间够 TCG 用，且可配置"

# ---- 5. 安装器空密码 root 三件套 ----
for pat in 'passwd -d root' 'nullok' 'securetty' 'autologin root'; do
    grep -q -- "$pat" "$INSTALLER" || fail "install.sh 缺少空密码 root 的 $pat 处理"
done
grep -q 'awk -F: .*root.*\$2==""' "$INSTALLER" || fail "install.sh 没有校验 shadow 口令字段是否真的为空"
pass "安装器空密码 root 三件套齐全并自检"

echo "session-script tests passed."
