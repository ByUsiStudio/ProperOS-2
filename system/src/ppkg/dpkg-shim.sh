#!/bin/sh
# ProperOS dpkg-shim —— dpkg 安装入口的默认劫持层
#
# 安装为 /usr/bin/dpkg（真实 dpkg 通过 dpkg-divert 改名为 /usr/bin/dpkg.real），
# 同时 apt 的 Dir::Bin::dpkg 也指向本脚本。因此无论是
#     apt install ./pkg.deb
#     apt-get install <包名>          （apt 展开后仍调用 dpkg）
#     dpkg -i pkg.deb / dpkg --unpack pkg.deb
# 都会先经过这里：
#   1. 拦截内核与引导链相关包（apt 的 pin 是第一道，这里是第二道）
#   2. 把每个 .deb 转成 .ppkg 存进 /var/cache/properos/ppkg
#   3. 交给 ppkg 安装（ppkg 内部再调真正的 dpkg.real）
# 其余子命令（--configure/--status/--print-avail/--remove …）原样转发。
#
# 开发者：ByUsi Studio · 北啊呢
set -u

REAL=/usr/bin/dpkg.real
PPKG=/usr/bin/ppkg
DEB2PPKG=/usr/lib/properos/deb2ppkg
SPOOL=/var/cache/properos/ppkg
LOG=/var/log/properos/apt-guard.log

log() {
    mkdir -p "$(dirname "$LOG")" 2>/dev/null
    printf '%s %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*" >> "$LOG" 2>/dev/null
}

# 旧系统上没有 dpkg.real 时不能回退到 /usr/bin/dpkg（那就是本脚本，会自递归）
if [ ! -x "$REAL" ]; then
    if [ "$(readlink -f /usr/bin/dpkg 2>/dev/null)" = "$(readlink -f "$0" 2>/dev/null)" ]; then
        echo "dpkg-shim: 缺少 /usr/bin/dpkg.real，dpkg 劫持未正确安装" >&2
        exit 127
    fi
    REAL=/usr/bin/dpkg
fi

# 不能只看 $1：apt 调用 dpkg 时会把 DPkg::Options 和 --status-fd 放在动作前面，
# 例如
#   dpkg --force-confdef --force-confold --status-fd 12 --unpack /var/cache/apt/archives/foo.deb
# 旧实现只匹配第一个参数，结果整条 apt 事务都被原样转给真实 dpkg，
# .deb 从来没有进过 deb2ppkg/ppkg。这里扫描完整参数表。
MODE=""
DEBS=""
PASSTHRU=""
WANT_VALUE=0
WANT_RDIR=0
RECURSIVE_DIR=""
for a in "$@"; do
    if [ "$WANT_VALUE" = 1 ]; then
        PASSTHRU="$PASSTHRU
$a"
        WANT_VALUE=0
        continue
    fi
    if [ "$WANT_RDIR" = 1 ]; then
        RECURSIVE_DIR="$a"
        WANT_RDIR=0
        continue
    fi
    case "$a" in
        --unpack)       MODE=unpack ;;
        -i|--install)   MODE=install ;;
        --recursive)    WANT_RDIR=1 ;;
        --status-fd|--admindir|--instdir|--root|--log|--status-logger)
                        PASSTHRU="$PASSTHRU
$a"
                        WANT_VALUE=1 ;;
        *.deb)          DEBS="$DEBS $a" ;;
        --*)            PASSTHRU="$PASSTHRU
$a" ;;
        -*)             PASSTHRU="$PASSTHRU
$a" ;;
        *)              : ;;
    esac
done

# 超大事务 apt 会把 deb 软链到临时目录，用 --recursive 交给 dpkg；
# 这里展开成具体文件，逐个走 ppkg，避免绕过转换。
if [ -n "$RECURSIVE_DIR" ]; then
    for f in "$RECURSIVE_DIR"/*.deb; do
        [ -e "$f" ] && DEBS="$DEBS $f"
    done
fi

# 非安装/解包动作（--configure/--remove/--status/--triggers …）原样转发
[ -n "$MODE" ] || exec "$REAL" "$@"
[ -n "$DEBS" ] || exec "$REAL" "$@"

# ---- 第一道闸：内核与引导链 ----
BLOCKED=0
for d in $DEBS; do
    [ -f "$d" ] || { echo "dpkg-shim: 文件不存在: $d" >&2; exit 1; }
    p=$(dpkg-deb -f "$d" Package 2>/dev/null)
    case "$p" in
        linux-image*|linux-headers*|linux-modules*|linux-kbuild*|linux-source*|\
        linux-support*|linux-perf*|linux-config*|grub-efi*|grub-common|\
        grub2-common|grub-pc*|shim-signed|systemd-boot*)
            echo "properos: 拒绝安装 $p" >&2
            echo "properos: 内核与引导链由 ProperOS 管理（A/B 槽 + properos-bootctl），" >&2
            echo "          不接受 Debian 的 linux-image / grub / shim 包，否则系统将无法启动。" >&2
            log "BLOCK $p $d"
            BLOCKED=1
            ;;
    esac
done
[ "$BLOCKED" -eq 0 ] || exit 1

# ---- 第二道：转换 + 安装 ----
mkdir -p "$SPOOL"
# --status-fd 与 --force-* 等必须原样转交给 ppkg → dpkg.real：
# apt 靠 status-fd 跟踪每个包的状态，少传会卡住或误判成功。
# PASSTHRU 每条一行，ppkg 按行拆成独立参数。
PROPEROS_DPKG_FLAGS="$PASSTHRU"
export PROPEROS_DPKG_FLAGS

RC=0
for d in $DEBS; do
    pkg=$(dpkg-deb -f "$d" Package 2>/dev/null)
    ver=$(dpkg-deb -f "$d" Version 2>/dev/null)
    arch=$(dpkg-deb -f "$d" Architecture 2>/dev/null)
    [ -n "$pkg" ] || { echo "dpkg-shim: 读不出包名: $d" >&2; RC=1; continue; }
    ver=$(printf '%s' "$ver" | tr '/ ' '__')
    target="$SPOOL/${pkg}_${ver}_${arch}.ppkg"

    if ! "$DEB2PPKG" "$d" "$target" >/dev/null; then
        echo "dpkg-shim: 转换失败: $d" >&2
        RC=1
        continue
    fi

    if [ "$MODE" = unpack ]; then
        "$PPKG" --unpack-only install "$target" || RC=1
    else
        "$PPKG" install "$target" || RC=1
    fi
    log "CONVERT $pkg $ver $arch -> $target"
done

exit $RC
