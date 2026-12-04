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

MODE=""
case "${1:-}" in
    --unpack)       MODE=unpack;   shift ;;
    -i|--install)   MODE=install;  shift ;;
    --*-triggers*)  exec "$REAL" "$@" ;;
    *)              exec "$REAL" "$@" ;;
esac

DEBS=""
FLAGS=""
for a in "$@"; do
    case "$a" in
        *.deb)      DEBS="$DEBS $a" ;;
        --force-*|--no-force-*|--triggers|--no-triggers) FLAGS="$FLAGS $a" ;;
        --*)        : ;;
        -*)         : ;;
        *)          : ;;
    esac
done

[ -n "$DEBS" ] || exec "$REAL" $FLAGS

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
# 把 apt 传下来的 --force-* 原样交给 ppkg → 真实 dpkg，保证 conffile 策略不变
PROPEROS_DPKG_FLAGS=$(printf '%s\n' $FLAGS)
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
