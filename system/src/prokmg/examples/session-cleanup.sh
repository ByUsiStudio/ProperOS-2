#!/bin/sh
# 会话清理片段：可直接 source，或把函数体抄进 /usr/bin/properos-session。
#
# 字段选择（关键，见 design-proposal/ProKmg.md §五、§九）：
#   startplasmamobile / startplasma-wayland 是 #!/bin/sh 脚本 → cmdline + --unanchored
#     （exe 指向解释器，comm 被内核截断到 15 字节，两者都不可靠）
#   kwin_wayland 是 ELF → exe + 完整路径锚定；兜底用 comm 短名 pkill -x
# 退出码：0 成功 / 1 有残留 / 2 参数错误 / 3 零匹配（本就没起）
#
# 可覆盖的环境变量（便于测试与不同镜像）：
#   PROKMG             prokmg 可执行文件名/路径，默认 prokmg
#   SESSION_LAUNCHERS  脚本启动器路径列表，空格分隔
#   KWIN_EXE           KWin ELF 的绝对路径

PROKMG=${PROKMG:-prokmg}
SESSION_LAUNCHERS=${SESSION_LAUNCHERS:-"/usr/bin/startplasmamobile /usr/bin/startplasma-wayland"}
KWIN_EXE=${KWIN_EXE:-/usr/bin/kwin_wayland}

log() {
    printf '%s\n' "$*" >&2
}

have_prokmg() {
    command -v "$PROKMG" >/dev/null 2>&1
}

cleanup_session() {
    if ! have_prokmg; then
        # 兜底：没有 prokmg 时按类型写 pkill -f
        # 脚本启动器：cmdline 形如 "/bin/sh /usr/bin/xxx"，绝不能锚定开头
        for p in $SESSION_LAUNCHERS; do
            pkill -f "$p" 2>/dev/null || true
        done
        # ELF：comm 短名不会被 15 字节截断，-x 比 -f 全路径更稳
        pkill -x "$(basename "$KWIN_EXE")" 2>/dev/null || true
        pkill -x plasmashell 2>/dev/null || true
        pkill -x plasma_session 2>/dev/null || true
        return 0
    fi

    for p in $SESSION_LAUNCHERS; do
        "$PROKMG" kill --unanchored --match-field cmdline --match "$p" --tree --timeout 5
        rc=$?
        case "$rc" in
            0) ;;
            3) log "info: $p 本就没起（零匹配 rc=3）" ;;
            *) log "warn: $p 清理失败 rc=$rc" ;;
        esac
    done

    "$PROKMG" kill --match-field exe --match "^${KWIN_EXE}\$" --tree --timeout 5 --signal KILL
    rc=$?
    case "$rc" in
        0) ;;
        3) log "info: $KWIN_EXE 本就没起（零匹配 rc=3）" ;;
        *) log "warn: kwin 清理失败 rc=$rc" ;;
    esac

    for name in plasmashell plasma_session; do
        "$PROKMG" kill --match-field comm --match "^${name}\$" --timeout 5
        rc=$?
        case "$rc" in
            0) ;;
            3) ;;
            *) log "warn: $name 清理失败 rc=$rc" ;;
        esac
    done
}

# 等 KWin 真正退出，DRM master 释放后再 exec framebuffer 桌面
wait_kwin_gone() {
    have_prokmg || return 0
    "$PROKMG" wait --match-field exe --match "^${KWIN_EXE}\$" --timeout 10
    rc=$?
    case "$rc" in
        0) log "info: kwin 已退出" ;;
        3) log "info: kwin 本就没起（零匹配 rc=3）" ;;
        *) log "warn: kwin 未在 10s 内退出 rc=$rc" ;;
    esac
}

# 仅当被直接执行时演示
if [ "${0##*/}" = "session-cleanup.sh" ]; then
    cleanup_session
    wait_kwin_gone
fi
