#!/bin/bash
# ProperOS 25.0.0 Mobile · 安装程序
#
# 界面风格参考 Debian Installer（whiptail，蓝底灰框，分步向导）。
# 默认账户为 root，root 密码允许留空：留空时不设密码并在 tty1 自动登录。
# 支持无人值守：properos-install --disk /dev/vda --yes [--password X]
# 也支持内核参数：properos.autoinstall=/dev/vda [properos.blankpass=1]
#
# 开发者：ByUsi Studio · 北啊呢

set -Euo pipefail

VERSION="25.0.0"
LOG=/var/log/properos-install.log
MNT=/target
ESP_MNT=/target/boot/efi
LIVE_ROOT="${LIVE_ROOT:-/}"
ARCH="${ARCH:-$(uname -m)}"
case "$ARCH" in
    aarch64|arm64) ARCH=arm64 ;;
    x86_64|amd64)  ARCH=amd64 ;;
esac

DISK=""
HOSTNAME_T="properos"
ROOT_PASS=""
# 强制创建一个普通账户（管理员组用户），不允许空
USER_NAME=""
USER_PASS=""
AUTO=0
FORCE=0
TTY_UI=0
PROGRESS=0
MODE=install
TARGET_VOLUME=""
TARGET_DATA=""
ERASE_ALL=0
ALLOW_UNKNOWN_ROLE=0
VOLUME_SCHEMA=3
DATA_SCHEMA=2
REINSTALL_VOL_UUID=""
REINSTALL_PAIR_DATA=""
REINSTALL_SCHEMA=""
[ -t 0 ] && [ -t 1 ] && TTY_UI=1

export DEBIAN_FRONTEND=noninteractive
# 界面必须是纯 ASCII，并且强制 C 语言环境：whiptail 在 UTF-8 locale 下会用
# UTF-8 制表符画边框，而控制台字体只有 CP437 字位，边框会变成 âöé 之类乱码。
# 用 LC_ALL=C 后 ncurses 改走 ACS 线条字符，配合 16x32 的 VGA 布局字体，
# 边框是连续实线，屏幕栅格 80x25，与 Debian Installer 一致。
export LANG=C LC_ALL=C TERM=linux

# 串口双写：无屏设备/自动化测试可在串口看到完整过程。
# 按架构挑一个真实存在的串口，避免在不存在的设备上留一个失败的 tee 进程。
if [ "$ARCH" = "arm64" ]; then SERIAL_TTY=/dev/ttyAMA0; else SERIAL_TTY=/dev/ttyS0; fi
if [ -w "$SERIAL_TTY" ] && [ -c "$SERIAL_TTY" ]; then
    exec > >(tee -a "$SERIAL_TTY" 2>/dev/null) 2>&1
fi

trap 'rc=$?; [ $rc -ne 0 ] && { printf "\n[error] installation failed: line %s, exit code %s\n" "$LINENO" "$rc"; \
      case "$(cat /proc/cmdline 2>/dev/null)" in *properos.debug*) exec /bin/bash ;; esac; }' ERR

# ---------------- 输出 ----------------

c_ok()   { printf '\033[1;32m  [ok]\033[0m %s\n' "$*"; }
c_info() { printf '\033[1;36m  [..] %s\033[0m\n' "$*"; }
c_warn() { printf '\033[1;33m  [!!] %s\033[0m\n' "$*"; }
c_err()  { printf '\033[1;31m  [xx] %s\033[0m\n' "$*" >&2; }
log()    { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*" >>"$LOG"; }

die() {
    if [ "$PROGRESS" = 1 ]; then
        printf '##E %s\n' "$*" >&3 2>/dev/null || true
    fi
    c_err "$*"
    log "FATAL: $*"
    if [ "$TTY_UI" = 1 ] && command -v whiptail >/dev/null; then
        exec 3>&- 2>/dev/null || true
        whiptail --title "Installation failed" --backtitle "$BACKTITLE" \
                 --msgbox "$*\n\nSee $LOG for details." 14 70 1>&9 2>&9 9>&-
    fi
    exit 1
}

BACKTITLE="ProperOS $VERSION Mobile Installer   |   ByUsi Studio"

# ---------------- 交互封装 ----------------

# whiptail 把界面画在 stdout 上。若调用方用 $(...) 取返回值，stdout 就变成管道，
# 界面会整块画不出来（表现为上一个对话框卡住不动）。所以凡是需要取返回值的，
# 必须做 fd 交换：3>&1 1>&2 2>&3 —— 界面走 tty，返回值走原来的管道。
ui_msg()     { whiptail --backtitle "$BACKTITLE" --title "$1" --msgbox "$2" "${3:-16}" "${4:-72}"; }
ui_yesno()   { whiptail --backtitle "$BACKTITLE" --title "$1" --yesno "$2" "${3:-14}" "${4:-72}"; }
ui_input()   { whiptail --backtitle "$BACKTITLE" --title "$1" --inputbox "$2" "${3:-12}" "${4:-72}" "${5:-}" 3>&1 1>&2 2>&3; }
ui_password(){ whiptail --backtitle "$BACKTITLE" --title "$1" --passwordbox "$2" "${3:-12}" "${4:-72}" 3>&1 1>&2 2>&3; }

# ---------------- 进度 ----------------

# GUI 模式：进度行写到原始 stdout（管道），其余输出进日志
gauge_open() {
    if [ "$PROGRESS" = 1 ]; then
        exec 3>&1
        exec >>"$LOG" 2>&1
        return 0
    fi
    # 保存终端（fd 9）：进度条阶段要把普通输出全部改道到日志，
    # 否则 c_info 之类的文字会直接画在 whiptail 的进度框上，把界面糊掉。
    exec 9>&1
    if [ "$TTY_UI" = 1 ] && command -v whiptail >/dev/null; then
        exec 3> >(whiptail --backtitle "$BACKTITLE" --title "Installing the system" \
                           --gauge "Copying the system, please wait..." 10 74 0)
        exec >>"$LOG" 2>&1
    else
        exec 3>&1
    fi
}
gauge() {
    local pct="$1"; shift
    if [ "$PROGRESS" = 1 ]; then
        printf '##P %s|%s\n' "$pct" "$*" >&3
        log "$pct% $*"
        return 0
    fi
    if [ "$TTY_UI" = 1 ] && command -v whiptail >/dev/null; then
        # whiptail --gauge 只吃百分比行（文本行会被当成百分比解析失败而丢弃），
        # 所以说明文字用固定的 --gauge 文案，进度只发数字最稳。
        printf '%s\n' "$pct" >&3
    else
        printf '  [%3d%%] %s\n' "$pct" "$*"
    fi
    log "$pct% $*"
}
gauge_close() {
    [ "$PROGRESS" = 1 ] && return 0
    exec 3>&- 2>/dev/null || true
    # 恢复终端输出，后面的提示（含失败对话框）才能显示
    [ -e /dev/fd/9 ] && exec 1>&9 2>&9 9>&-
    return 0
}

# ---------------- 工具 ----------------

part_dev() {
    local disk="$1" idx="$2"
    case "$disk" in
        *[0-9]) echo "${disk}p${idx}" ;;
        *)      echo "${disk}${idx}" ;;
    esac
}

# 找到"纯净"的只读系统来源。
# 绝不能从 "/"（live 的 overlay 运行根）拷贝：那里带着 live 专用改动
# （被 mask 的单元、空的 /etc/fstab、/ro 与 /overlay 挂载点），装到设备上会直接坏掉。
find_live_source() {
    local d img
    for d in /media/live-root /run/live/rootfs /run/properos/rootfs; do
        [ -d "$d/etc" ] && [ -d "$d/usr" ] && { echo "$d"; return; }
    done
    # 兜底：自己把安装介质上的 squashfs 挂起来，取最干净的原始系统
    for img in /media/cdrom/live/rootfs.squashfs /media/cdrom/live/*.squashfs; do
        [ -f "$img" ] || continue
        mkdir -p /run/properos/live-ro
        if mount -t squashfs -o ro,loop "$img" /run/properos/live-ro 2>/dev/null; then
            [ -d /run/properos/live-ro/etc ] && { echo /run/properos/live-ro; return; }
            umount /run/properos/live-ro 2>/dev/null || true
        fi
    done
    echo "$LIVE_ROOT"
}

require_tools() {
    for t in parted mkfs.ext4 mkfs.fat tar blkid lsblk findmnt mountpoint sgdisk wipefs partprobe; do
        command -v "$t" >/dev/null || die "Required tool missing: $t"
    done
}

# ---------------- 卷组查询与元数据（v2.1 §13–§15） ----------------
# 安装器不按分区号猜 role：一律通过 properos-bootctl 查询 volume.conf。
BOOTCTL_BIN=""
bootctl_bin() {
    if [ -n "$BOOTCTL_BIN" ] && [ -x "$BOOTCTL_BIN" ]; then printf '%s\n' "$BOOTCTL_BIN"; return 0; fi
    local b=""
    if command -v properos-bootctl >/dev/null 2>&1; then
        b=$(command -v properos-bootctl)
    elif [ -x /usr/sbin/properos-bootctl ]; then
        b=/usr/sbin/properos-bootctl
    elif [ -x "${LIVE_ROOT%/}/usr/sbin/properos-bootctl" ]; then
        b="${LIVE_ROOT%/}/usr/sbin/properos-bootctl"
    fi
    [ -n "$b" ] || return 1
    BOOTCTL_BIN="$b"
    printf '%s\n' "$b"
}

volume_info() {
    local bc
    bc=$(bootctl_bin) || return 1
    "$bc" info "$1" 2>/dev/null || return 1
}

volume_role() {
    local bc
    bc=$(bootctl_bin) || return 1
    "$bc" role "$1" 2>/dev/null || return 1
}

volume_field() {
    # usage: volume_field <selector> <key>
    local info
    info=$(volume_info "$1") || return 1
    printf '%s\n' "$info" | sed -n "s/^$2=//p" | head -1
}

require_volume_role() {
    local sel="$1" want="$2" role="" info=""
    info=$(volume_info "$sel" 2>/dev/null || true)
    if [ -z "$info" ]; then
        die "无法通过 bootctl 读取卷 $sel 的卷元数据；拒绝自动格式化（可能不是 ProperOS 卷）"
    fi
    role=$(printf '%s\n' "$info" | sed -n 's/^role=//p' | head -1)
    if [ "$role" = "unknown" ] || [ -z "$role" ]; then
        if [ "$ALLOW_UNKNOWN_ROLE" = "1" ]; then
            c_warn "卷 $sel 缺少 volume.conf / role 未知，已由用户显式确认继续"
            return 0
        fi
        die "卷 $sel 缺少 volume.conf 或 role 未知；拒绝自动操作，需要手动确认（--allow-unknown-role 或交互向导）"
    fi
    if [ "$role" != "$want" ]; then
        die "卷 $sel 的 role=$role，与期望的 role=$want 不符；拒绝自动操作"
    fi
}

valid_uuid() {
    printf '%s' "$1" | grep -Eq '^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$'
}

dev_by_partuuid() {
    local pu="$1" d=""
    [ -n "$pu" ] || return 1
    if [ -e "/dev/disk/by-partuuid/$pu" ]; then
        readlink -f "/dev/disk/by-partuuid/$pu"
        return 0
    fi
    d=$(blkid -t "PARTUUID=$pu" -o device 2>/dev/null | head -1 || true)
    [ -n "$d" ] && { printf '%s\n' "$d"; return 0; }
    d=$(lsblk -nrpo NAME,PARTUUID 2>/dev/null | awk -v u="$pu" 'tolower($2)==tolower(u){print $1; exit}')
    [ -n "$d" ] && { printf '%s\n' "$d"; return 0; }
    return 1
}

find_esp_device() {
    local esp_uuid="${1:-}" c d=""
    if [ -n "$esp_uuid" ]; then
        for d in "/dev/disk/by-partuuid/$esp_uuid" "/dev/disk/by-uuid/$esp_uuid"; do
            [ -e "$d" ] && { readlink -f "$d"; return 0; }
        done
        d=$(blkid -t "PARTUUID=$esp_uuid" -o device 2>/dev/null | head -1 || true)
        [ -n "$d" ] && { printf '%s\n' "$d"; return 0; }
    fi
    for c in /dev/disk/by-partlabel/properos-esp /dev/disk/by-label/PROPEROS; do
        [ -e "$c" ] && { readlink -f "$c"; return 0; }
    done
    return 1
}

write_system_volume_conf() {
    local root="$1" vol_uuid="$2" pair_data="$3" schema="$4" esp_uuid="$5" slot="${6:-a}"
    local kernel="/slots/$slot/Image" initrd="/slots/$slot/initramfs.img"
    local bootloader="/EFI/BOOT/BOOTAA64.EFI"
    [ "$ARCH" = "amd64" ] && bootloader="/EFI/BOOT/BOOTX64.EFI"
    mkdir -p "$root/etc/properos"
    cat > "$root/etc/properos/volume.conf" <<EOF
# ProperOS 25.0.0 volume group metadata (system volume)
volume_uuid=$vol_uuid
role=system
pair_data_uuid=$pair_data
esp_uuid=$esp_uuid
slot=$slot
kernel=$kernel
initrd=$initrd
bootloader=$bootloader
version=$VERSION
arch=$ARCH
schema=$schema
EOF
    chmod 0644 "$root/etc/properos/volume.conf" 2>/dev/null || true
}

write_data_volume_conf() {
    local root="$1" vol_uuid="$2" pair_system="$3" schema="$4"
    mkdir -p "$root/etc/properos"
    cat > "$root/etc/properos/volume.conf" <<EOF
# ProperOS 25.0.0 volume group metadata (data volume)
volume_uuid=$vol_uuid
role=data
pair_system_uuid=$pair_system
schema=$schema
EOF
    chmod 0644 "$root/etc/properos/volume.conf" 2>/dev/null || true
}

write_volume_slotstate() {
    local uuid="$1" dir file
    [ -n "$uuid" ] || return 0
    dir="$ESP_MNT/proloader/volumes/$uuid"
    file="$dir/slotstate"
    mkdir -p "$dir"
    cat > "$file" <<EOF
volume_uuid=$uuid
active=a
pending_slot=a
pending_epoch=0
a_tries=0
b_tries=0
a_good=1
b_good=1
rescue_count=0
last_slot=a
EOF
    # 兼容旧 ProLoader：同一份状态再写一份旧的全局 slotstate
    cp -f "$file" "$ESP_MNT/proloader/slotstate"
}

write_bootorder() {
    local uuid="$1"
    mkdir -p "$ESP_MNT/proloader"
    printf 'default_volume=%s\n' "$uuid" > "$ESP_MNT/proloader/bootorder.conf"
}

list_disks() {
    # 只列真正的整盘：排除 loop / rom / sr / nbd / ram / zram，
    # 并丢掉容量为 0 的占位设备（内核编译进去但没接后端的 nbd、ram 等）。
    lsblk -dpno NAME,SIZE,TYPE,MODEL 2>/dev/null |
        awk '$3 == "disk" && $2 != "0B" {
                 name = $1; sub(/^\/dev\//, "", name)
                 if (name ~ /^(loop|ram|zram|nbd|sr|fd)/) next
                 model = ""
                 if (NF > 3) { model = $4; for (i = 5; i <= NF; i++) model = model " " $i }
                 printf "%s|%s %s\n", $1, $2, model
             }'
}

# ---------------- 分区 ----------------

partition_disk() {
    local disk="$1" total_mib
    total_mib=$(blockdev --getsize64 "$disk" 2>/dev/null || echo 0)
    total_mib=$((total_mib / 1024 / 1024))
    [ "$total_mib" -ge 6000 ] || die "Disk too small (${total_mib} MiB), need at least 6 GiB"

    local sys_mib=4096
    [ "$total_mib" -lt 12000 ] && sys_mib=3072
    [ "$total_mib" -lt 8000 ]  && sys_mib=2048

    log "partition: disk=$disk total=${total_mib}MiB system=${sys_mib}MiB arch=$ARCH"

    # 破坏性操作失败必须停下：继续分区只会在半毁的盘上装出坏系统
    wipefs -a "$disk" >/dev/null 2>&1 || die "wipefs failed on $disk"
    sgdisk --zap-all "$disk" >/dev/null 2>&1 || die "sgdisk --zap-all failed on $disk"
    parted -s "$disk" mklabel gpt || die "parted mklabel failed on $disk"

    local idx=1 esp_start=1
    if [ "$ARCH" = "amd64" ]; then
        # GPT + Legacy BIOS 需要 bios_grub 分区嵌入 core.img
        parted -s "$disk" mkpart bios-boot 1MiB 2MiB
        parted -s "$disk" set 1 bios_grub on
        idx=2; esp_start=2
    fi

    local esp_end=$((esp_start + 256))
    local sys_start=$esp_end
    local sys_end=$((sys_start + sys_mib))

    parted -s "$disk" mkpart properos-esp fat32 "${esp_start}MiB" "${esp_end}MiB"
    parted -s "$disk" set "$idx" esp on
    local esp_idx=$idx; idx=$((idx + 1))

    parted -s "$disk" mkpart properos-system ext4 "${sys_start}MiB" "${sys_end}MiB"
    local sys_idx=$idx; idx=$((idx + 1))

    parted -s "$disk" mkpart properos-data ext4 "${sys_end}MiB" 100%
    local data_idx=$idx

    partprobe "$disk" 2>/dev/null || true
    udevadm settle 2>/dev/null || sleep 2

    ESP=$(part_dev "$disk" "$esp_idx")
    SYSTEM=$(part_dev "$disk" "$sys_idx")
    DATA=$(part_dev "$disk" "$data_idx")

    for p in "$ESP" "$SYSTEM" "$DATA"; do
        [ -b "$p" ] || die "Partition not created: $p"
    done
    sync
    log "partitions: ESP=$ESP SYSTEM=$SYSTEM DATA=$DATA"
}

format_partitions() {
    c_info "Formatting ESP ($ESP)"
    mkfs.fat -F32 -n PROPEROS "$ESP" >/dev/null || die "mkfs.fat failed"

    c_info "Formatting system ($SYSTEM)"
    mkfs.ext4 -q -L properos-system -F "$SYSTEM" || die "mkfs.ext4 failed"

    c_info "Formatting data ($DATA)"
    mkfs.ext4 -q -L properos-data -F "$DATA" || die "mkfs.ext4 failed"
}

mount_target() {
    mkdir -p "$MNT"
    mount "$SYSTEM" "$MNT" || die "Cannot mount system partition"
    mkdir -p "$MNT/data"
    mount "$DATA" "$MNT/data" || die "Cannot mount data partition"
    mkdir -p "$ESP_MNT"
    mount "$ESP" "$ESP_MNT" || die "Cannot mount ESP"
    # chroot 里的 grub-install / passwd 需要 /dev /proc /sys
    for d in dev proc sys; do
        mkdir -p "$MNT/$d"
        mount --bind "/$d" "$MNT/$d" || die "Cannot bind /$d into target"
    done
}

# ---------------- 复制 ----------------

copy_system() {
    local src
    src=$(find_live_source)
    c_info "Copying system from $src"
    log "copy source: $src"
    case "$src" in
        /run/properos/live-ro*|/media/live-root*|/run/live/rootfs*) : ;;
        *) c_warn "copying from the live overlay root; masked units may leak into the target" ;;
    esac

    ( cd "$src" && tar -cf - \
        --exclude=./proc --exclude=./sys --exclude=./dev --exclude=./run \
        --exclude=./tmp --exclude=./target --exclude=./media --exclude=./mnt \
        --exclude=./ro --exclude=./overlay --exclude=./newroot \
        --exclude=./var/cache/apt/archives --exclude=./var/lib/apt/lists \
        --exclude=./data --exclude=./boot/efi \
        . ) | ( cd "$MNT" && tar -xpf - --warning=no-timestamp ) || die "System copy failed"

    for d in proc sys dev dev/pts run tmp media mnt root home var/tmp var/log boot/efi; do
        mkdir -p "$MNT/$d"
    done
    chmod 1777 "$MNT/tmp" "$MNT/var/tmp"
    chmod 0700 "$MNT/root"
}

# ---------------- 配置 ----------------

valid_username() {
    case "$1" in
        [a-z]*) ;;
        *) return 1 ;;
    esac
    case "$1" in
        *[!a-z0-9_-]*) return 1 ;;
    esac
    [ ${#1} -ge 3 ] && [ ${#1} -le 32 ]
}

setup_user() {
    if ! valid_username "$USER_NAME"; then
        die "用户名不合法：$USER_NAME（3-32 位，小写字母开头，仅 a-z0-9_-）"
    fi
    [ ${#USER_PASS} -ge 8 ] || die "普通账户密码至少 8 位"

    if ! chroot "$MNT" getent group properapps >/dev/null 2>&1; then
        chroot "$MNT" groupadd -g 10000 properapps >/dev/null 2>&1 || true
    fi
    if chroot "$MNT" id -u "$USER_NAME" >/dev/null 2>&1; then
        die "目标系统已存在用户 $USER_NAME"
    fi
    chroot "$MNT" useradd -m -s /bin/bash -G sudo,properapps "$USER_NAME" \
        || die "创建普通账户失败"
    printf '%s:%s\n' "$USER_NAME" "$USER_PASS" | chroot "$MNT" chpasswd \
        || die "设置普通账户密码失败"
    chroot "$MNT" passwd -u "$USER_NAME" >/dev/null 2>&1 || true
    log "created normal user: $USER_NAME"
}

setup_identity() {
    echo "$HOSTNAME_T" > "$MNT/etc/hostname"
    cat > "$MNT/etc/hosts" <<EOF
127.0.0.1   localhost
127.0.1.1   $HOSTNAME_T
::1         localhost ip6-localhost ip6-loopback
EOF

    : > "$MNT/etc/machine-id"
    rm -f "$MNT/var/lib/dbus/machine-id" 2>/dev/null || true

    cat > "$MNT/etc/locale.gen" <<EOF
en_US.UTF-8 UTF-8
zh_CN.UTF-8 UTF-8
EOF
    echo "LANG=zh_CN.UTF-8" > "$MNT/etc/default/locale"
    echo "zh_CN.UTF-8" > "$MNT/etc/locale.conf" 2>/dev/null || true

    cat > "$MNT/etc/resolv.conf" <<EOF
nameserver 223.5.5.5
nameserver 1.1.1.1
EOF
}

setup_root() {
    if [ -z "$ROOT_PASS" ]; then
        # 「root 不设密码」在 Debian 上的真实条件是三件事同时成立：
        #   1. /etc/shadow 里 root 的口令字段是空的（不是 * 或 !）
        #   2. PAM 的 pam_unix 带 nullok（否则空密码一律拒绝）
        #   3. pam_securetty 允许当前 tty（它只管空密码能不能在这个终端上用，
        #      串口 ttyAMA0 默认不在 /etc/securetty 里）
        # 25.0.0v5 只做了 1 的一半（passwd -d 的退出码被 || true 吞掉）和 2，
        # 结果串口上 `root` + 空密码仍然 "Login incorrect"。下面逐条落地并自检。
        chroot "$MNT" passwd -d root >/dev/null 2>&1 || true

        # 1) 口令字段必须真的为空。passwd -d 失败（影子文件只读、账户被锁等）
        #    时直接改 shadow，避免静默失效。
        if [ -f "$MNT/etc/shadow" ]; then
            if awk -F: '$1=="root"{exit ($2=="")?0:1}' "$MNT/etc/shadow"; then
                log "root password already empty"
            else
                sed -i 's/^root:[^:]*:/root::/' "$MNT/etc/shadow"
                chmod 0640 "$MNT/etc/shadow" 2>/dev/null || true
                chown root:shadow "$MNT/etc/shadow" 2>/dev/null || chown root:root "$MNT/etc/shadow" 2>/dev/null || true
                if awk -F: '$1=="root"{exit ($2=="")?0:1}' "$MNT/etc/shadow"; then
                    log "root password cleared in /etc/shadow"
                else
                    c_warn "无法清空 root 口令字段：空密码登录不会生效"
                fi
            fi
        else
            c_warn "$MNT/etc/shadow 不存在：无法配置空密码 root"
        fi

        # 2) PAM 允许空密码（Debian 默认带 nullok，缺失时补上）
        if [ -f "$MNT/etc/pam.d/common-auth" ]; then
            if ! grep -qsE '^[^#]*pam_unix\.so[^#]*nullok' "$MNT/etc/pam.d/common-auth"; then
                sed -i -E '/^[[:space:]]*#/!s/(pam_unix\.so)/\1 nullok/' "$MNT/etc/pam.d/common-auth"
            fi
            if grep -qsE '^[^#]*pam_unix\.so[^#]*nullok' "$MNT/etc/pam.d/common-auth"; then
                log "PAM common-auth allows empty passwords (nullok)"
            else
                c_warn "PAM common-auth 缺少 nullok：空密码 root 无法登录"
            fi
        else
            c_warn "$MNT/etc/pam.d/common-auth 不存在：无法配置 PAM nullok"
        fi

        # 3) 空密码只在 /etc/securetty 列出的终端上被 pam_securetty 接受。
        #    串口（ARM64 的 ttyAMA0）与虚拟控制台都要列进去。
        SECURETTY="$MNT/etc/securetty"
        if [ ! -f "$SECURETTY" ]; then
            printf '%s\n' console > "$SECURETTY"
        fi
        for t in tty1 tty2 tty3 tty4 tty5 tty6 ttyS0 ttyS1 ttyAMA0 ttyAMA1; do
            grep -qx "$t" "$SECURETTY" 2>/dev/null || printf '%s\n' "$t" >> "$SECURETTY"
        done
        log "securetty allows console/serial empty-password root login"

        mkdir -p "$MNT/etc/systemd/system/getty@tty1.service.d"
        cat > "$MNT/etc/systemd/system/getty@tty1.service.d/autologin.conf" <<'EOF'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --noclear %I $TERM
EOF
        cat > "$MNT/etc/issue" <<'EOF'
ProperOS 25.0.0 Mobile  \n \l
root password is empty: login without password (set at install time)
EOF
    else
        printf 'root:%s\n' "$ROOT_PASS" | chroot "$MNT" chpasswd || die "Cannot set root password"
        rm -rf "$MNT/etc/systemd/system/getty@tty1.service.d" 2>/dev/null || true
    fi
    chroot "$MNT" usermod -s /bin/bash root >/dev/null 2>&1 || true
}

setup_fstab() {
    local sys_uuid data_uuid esp_uuid
    sys_uuid=$(blkid -s UUID -o value "$SYSTEM")
    data_uuid=$(blkid -s UUID -o value "$DATA")
    esp_uuid=$(blkid -s UUID -o value "$ESP")

    cat > "$MNT/etc/fstab" <<EOF
# ProperOS 25.0.0 Mobile - generated by installer
UUID=$sys_uuid   /          ext4   defaults,noatime              0 1
UUID=$data_uuid  /data      ext4   defaults,noatime,nosuid,nodev 0 2
UUID=$esp_uuid   /boot/efi  vfat   rw,umask=0077                  0 2
tmpfs            /tmp       tmpfs  defaults,nosuid,nodev,mode=1777 0 0
EOF
}

setup_boot_files() {
    mkdir -p "$ESP_MNT/proloader" "$ESP_MNT/boot/grub" "$ESP_MNT/EFI/BOOT"

    local kimg initrd
    if [ "$ARCH" = "arm64" ]; then kimg="/boot/Image-properos-25.0.0"; else kimg="/boot/vmlinuz-properos-25.0.0"; fi
    initrd="/boot/initramfs-properos.img"
    [ -f "$kimg" ] || die "Kernel not found: $kimg"
    [ -f "$initrd" ] || die "Initramfs not found: $initrd"

    # 两个槽都必须在安装时填满。旧实现只填 A 槽，A 一旦校验失败或超过
    # tries，备槽没有内核 -> 只能进救援模式（H9）。
    # 清单/签名优先复用 live 系统 /boot 里的已签名版本（M3）：内容与内核
    # 一致，还能让 ProLoader 验签；缺失时退回现场重算并关闭 require_sig。
    local sums_src="/boot/proloader-SHA256SUMS"
    local require_sig=0
    [ -f "$sums_src.sig" ] && require_sig=1
    local slot slot_dir
    for slot in a b; do
        slot_dir="$ESP_MNT/slots/$slot"
        mkdir -p "$slot_dir"
        cp -f "$kimg" "$slot_dir/Image"
        cp -f "$initrd" "$slot_dir/initramfs.img"
        if [ -f "$sums_src" ]; then
            cp -f "$sums_src" "$slot_dir/SHA256SUMS"
            if [ "$require_sig" = 1 ]; then
                cp -f "$sums_src.sig" "$slot_dir/SHA256SUMS.sig"
            else
                rm -f "$slot_dir/SHA256SUMS.sig"
            fi
        else
            c_warn "未找到 $sums_src：槽 $slot 只生成未签名清单"
            ( cd "$slot_dir" && sha256sum Image initramfs.img > SHA256SUMS )
            rm -f "$slot_dir/SHA256SUMS.sig"
        fi
    done

    # 系统内保留一份，便于 bootctl repair / 下次安装复用
    mkdir -p "$MNT/boot"
    if [ -f "$sums_src" ]; then
        cp -f "$sums_src" "$MNT/boot/proloader-SHA256SUMS"
        if [ "$require_sig" = 1 ]; then
            cp -f "$sums_src.sig" "$MNT/boot/proloader-SHA256SUMS.sig"
        fi
    fi

    # 系统内保留一份，便于 bootctl 升级/救援
    mkdir -p "$MNT/boot"
    cp -f "$kimg" "$MNT/boot/"
    cp -f "$initrd" "$MNT/boot/"
    mkdir -p "$MNT/usr/lib/properos/boot"
    if [ -f /usr/lib/properos/boot/BOOTAA64.EFI ] || [ -f /usr/lib/properos/boot/BOOTX64.EFI ]; then
        cp -f /usr/lib/properos/boot/*.EFI "$MNT/usr/lib/properos/boot/" 2>/dev/null || true
    fi

    local sys_partuuid data_partuuid sys_uuid data_uuid esp_uuid
    sys_partuuid=$(blkid -s PARTUUID -o value "$SYSTEM")
    data_partuuid=$(blkid -s PARTUUID -o value "$DATA")
    sys_uuid=$(blkid -s UUID -o value "$SYSTEM")
    data_uuid=$(blkid -s UUID -o value "$DATA")
    esp_uuid=$(blkid -s PARTUUID -o value "$ESP")

    local sys_vol_uuid pair_data schema
    sys_vol_uuid="$sys_uuid"
    pair_data="$data_partuuid"
    schema="$VOLUME_SCHEMA"
    if [ "$MODE" = "reinstall" ]; then
        # 重装：保留原卷组 UUID / 配对数据卷 / schema（§15.1、§15.4）
        [ -n "$REINSTALL_VOL_UUID" ] && sys_vol_uuid="$REINSTALL_VOL_UUID"
        [ -n "$REINSTALL_PAIR_DATA" ] && pair_data="$REINSTALL_PAIR_DATA"
        [ -n "$REINSTALL_SCHEMA" ] && schema="$REINSTALL_SCHEMA"
    fi

    # 卷组级配置已移到 volume.conf；proloader.conf 只保留全局项（§13.6）。
    # 重装时保留已有全局配置（max_tries / require_sig 等用户设定）。
    if [ "$MODE" != "reinstall" ] || [ ! -f "$ESP_MNT/proloader/proloader.conf" ]; then
        cat > "$ESP_MNT/proloader/proloader.conf" <<EOF
# ProLoader configuration - ProperOS 25.0.0 Mobile
slots=a,b
default_slot=a
max_tries=3
verify=1
require_sig=$require_sig
menu_timeout=5
splash_message=ProperOS 25.0.0 Mobile - ByUsi Studio
EOF
    fi

    # 卷组元数据：系统卷与数据卷各一份（§13.2 / §15）
    write_system_volume_conf "$MNT" "$sys_vol_uuid" "$pair_data" "$schema" "$esp_uuid" "a"
    if [ "$MODE" != "reinstall" ] || [ ! -f "$MNT/data/etc/properos/volume.conf" ]; then
        write_data_volume_conf "$MNT/data" "$data_uuid" "$sys_vol_uuid" "$schema"
        printf 'data_schema=%s\n' "$DATA_SCHEMA" > "$MNT/data/schema"
        chmod 0644 "$MNT/data/schema" 2>/dev/null || true
    else
        # 重装保留数据卷既有元数据；只有系统卷 UUID 变化时才修正配对字段
        local dconf d_pair d_uuid d_schema
        dconf="$MNT/data/etc/properos/volume.conf"
        d_pair=$(sed -n 's/^pair_system_uuid=//p' "$dconf" | head -1)
        if [ -n "$d_pair" ] && [ "$d_pair" != "$sys_vol_uuid" ]; then
            d_uuid=$(sed -n 's/^volume_uuid=//p' "$dconf" | head -1)
            d_schema=$(sed -n 's/^schema=//p' "$dconf" | head -1)
            [ -n "$d_uuid" ] || d_uuid="$data_uuid"
            [ -n "$d_schema" ] || d_schema="$schema"
            write_data_volume_conf "$MNT/data" "$d_uuid" "$sys_vol_uuid" "$d_schema"
        fi
    fi

    write_volume_slotstate "$sys_vol_uuid"

    if [ "$MODE" = "install" ] || [ ! -f "$ESP_MNT/proloader/bootorder.conf" ]; then
        write_bootorder "$sys_vol_uuid"
    fi
}

write_grub_cfg() {
    local sys_partuuid
    sys_partuuid=$(blkid -s PARTUUID -o value "$SYSTEM")

    local console="console=ttyAMA0,115200 console=tty0"
    [ "$ARCH" = "amd64" ] && console="console=tty0 console=ttyS0,115200"

    cat > "$ESP_MNT/boot/grub/grub.cfg" <<EOF
# ProperOS 25.0.0 Mobile - GRUB configuration (generated by installer)
set timeout=3
set default=0
set gfxpayload=keep

menuentry "ProperOS 25.0.0 Mobile   Slot A" --class properos {
    search --no-floppy --label --set=root PROPEROS
    linux /slots/a/Image root=PARTUUID=$sys_partuuid rootfstype=ext4 rw rootwait quiet loglevel=4 $console properos.slot=a
    initrd /slots/a/initramfs.img
}

menuentry "ProperOS 25.0.0 Mobile   Slot A (verbose)" {
    search --no-floppy --label --set=root PROPEROS
    linux /slots/a/Image root=PARTUUID=$sys_partuuid rootfstype=ext4 rw rootwait loglevel=7 $console properos.slot=a
    initrd /slots/a/initramfs.img
}

menuentry "ProperOS 25.0.0 Mobile   Slot B" {
    search --no-floppy --label --set=root PROPEROS
    linux /slots/b/Image root=PARTUUID=$sys_partuuid rootfstype=ext4 rw rootwait quiet $console properos.slot=b
    initrd /slots/b/initramfs.img
}

menuentry "Recovery shell (initramfs)" {
    search --no-floppy --label --set=root PROPEROS
    linux /slots/a/Image root=PARTUUID=$sys_partuuid rootfstype=ext4 rw rootwait loglevel=7 $console properos.slot=a properos.recovery=1
    initrd /slots/a/initramfs.img
}
EOF
}

install_bootloader() {
    # 引导器是唯一启动通道：失败不能降级成警告，否则装完是一块不可启动的盘
    if [ "$ARCH" = "arm64" ]; then
        if [ -f /usr/lib/properos/boot/BOOTAA64.EFI ]; then
            cp -f /usr/lib/properos/boot/BOOTAA64.EFI "$ESP_MNT/EFI/BOOT/BOOTAA64.EFI" \
                || die "Cannot copy BOOTAA64.EFI"
            c_ok "ARM64 UEFI boot loader installed"
        else
            chroot "$MNT" grub-install --target=arm64-efi --efi-directory=/boot/efi \
                --boot-directory=/boot/efi/boot --removable --no-nvram 2>&1 | sed 's/^/    /' | log \
                || die "grub-install arm64-efi failed"
        fi
        [ -f "$ESP_MNT/EFI/BOOT/BOOTAA64.EFI" ] || die "ARM64 boot loader missing from ESP"
    else
        if [ -f /usr/lib/properos/boot/BOOTX64.EFI ]; then
            cp -f /usr/lib/properos/boot/BOOTX64.EFI "$ESP_MNT/EFI/BOOT/BOOTX64.EFI" \
                || die "Cannot copy BOOTX64.EFI"
        fi
        chroot "$MNT" grub-install --target=i386-pc --recheck \
            --boot-directory=/boot/efi/boot "$DISK" 2>&1 | sed 's/^/    /' | log \
            || { [ -f "$ESP_MNT/EFI/BOOT/BOOTX64.EFI" ] || die "BIOS grub-install failed"; }
    fi
    [ -f "$ESP_MNT/boot/grub/grub.cfg" ] || die "grub.cfg missing from ESP"
}

setup_services() {
    rm -f "$MNT/etc/systemd/system/multi-user.target.wants/properos-live-installer.service"
    rm -f "$MNT/etc/systemd/system/properos-live-installer.service"

    # live 镜像里的 mask 会随 squashfs 复制到目标机：必须显式解除，
    # 否则 tty1 自动登录与串口 getty 永远不启动。
    rm -f "$MNT/etc/systemd/system/getty@tty1.service"
    rm -f "$MNT/etc/systemd/system/serial-getty@ttyS0.service"
    rm -f "$MNT/etc/systemd/system/serial-getty@ttyAMA0.service"

    local wants="$MNT/etc/systemd/system/multi-user.target.wants"
    mkdir -p "$wants" "$MNT/etc/systemd/system/sockets.target.wants" \
             "$MNT/etc/systemd/system/timers.target.wants"
    chmod 0755 "$MNT/usr/lib/properos/firstboot" "$MNT/usr/lib/properos/bootconfirm" 2>/dev/null || true

    # 系统级服务（不含桌面）
    for unit in properd.service properos-firstboot.service properos-console.service prosd.service; do
        [ -f "$MNT/usr/lib/systemd/system/$unit" ] && ln -sf "/usr/lib/systemd/system/$unit" "$wants/"
    done
    # ProSD 的监听 socket：ProSD 重启时 inode 不变，沙箱里的 bind mount 才不会失效
    [ -f "$MNT/usr/lib/systemd/system/prosd.socket" ] && \
        ln -sf /usr/lib/systemd/system/prosd.socket "$MNT/etc/systemd/system/sockets.target.wants/"
    # 启动确认：每次启动 90 s 后由 properd 的 health 报告门控清零 tries
    [ -f "$MNT/usr/lib/systemd/system/properos-bootconfirm.timer" ] && \
        ln -sf /usr/lib/systemd/system/properos-bootconfirm.timer \
               "$MNT/etc/systemd/system/timers.target.wants/"

    # 桌面：安装完成就进 Plasma Mobile。properos-session 负责起
    # startplasmamobile（KWin + mobileshell）；25.x 起不再提供 framebuffer 兜底。
    #
    # 防御：live 环境为了独占 tty1，会把会话单元与 getty mask 成 /dev/null。
    # 若拷贝源取错（回落到 "/"）把这两个 mask 带进目标系统，开机会是没有
    # 任何会话的黑屏——tty1 既没有 getty 也没有桌面，且没有任何提示。
    local mask
    for mask in properos-session.service getty@tty1.service; do
        local mf="$MNT/etc/systemd/system/$mask"
        if [ -L "$mf" ] && [ "$(readlink "$mf")" = "/dev/null" ]; then
            rm -f "$mf"
            c_warn "Removed /dev/null mask on $mask (live-only)"
        fi
    done
    local gwants="$MNT/etc/systemd/system/graphical.target.wants"
    mkdir -p "$gwants"
    if [ -f "$MNT/usr/lib/systemd/system/properos-session.service" ]; then
        ln -sf /usr/lib/systemd/system/properos-session.service "$gwants/"
        c_ok "Default desktop: Plasma Mobile (properos-session)"
    else
        c_warn "properos-session.service missing — desktop will not start"
    fi
    # 开机默认目标是图形界面，否则 graphical.target.wants 永远不会被拉起来
    ln -sf /usr/lib/systemd/system/graphical.target "$MNT/etc/systemd/system/default.target"

    ln -sf /usr/lib/systemd/system/systemd-networkd.service "$wants/" 2>/dev/null || true
    ln -sf /usr/lib/systemd/system/systemd-networkd.socket "$MNT/etc/systemd/system/sockets.target.wants/" 2>/dev/null || true
    ln -sf /usr/lib/systemd/system/systemd-resolved.service "$wants/" 2>/dev/null || true

    # 串口 getty 按架构分开：ARM64 设备是 ttyAMA0，x86 是 ttyS0。
    # 两个都开会留下一个永远超时的失败单元（dev-ttyS0.device not found）。
    mkdir -p "$MNT/etc/systemd/system/getty.target.wants"
    local serial_tty="ttyS0"
    [ "$ARCH" = "arm64" ] && serial_tty="ttyAMA0"
    ln -sf /usr/lib/systemd/system/serial-getty@.service \
           "$MNT/etc/systemd/system/getty.target.wants/serial-getty@$serial_tty.service" 2>/dev/null || true
}

cleanup_target() {
    local m failed=0
    # 先解 bind，再按 ESP → data → 根的逆序卸载
    for m in "$MNT/dev" "$MNT/proc" "$MNT/sys"; do
        if mountpoint -q "$m"; then umount -R "$m" || failed=1; fi
    done
    for m in "$ESP_MNT" "$MNT/data" "$MNT"; do
        if mountpoint -q "$m"; then umount -R "$m" || failed=1; fi
    done
    sync
    [ "$failed" -eq 0 ] || die "目标分区仍有挂载点无法卸载，拒绝报告安装成功"
}

# ---------------- 多卷组操作（v2.1 §15） ----------------

# 整盘新装前检查：磁盘上已有 ProperOS 卷组时，不能悄悄连配对数据卷一起抹掉。
disk_existing_volumes() {
    local disk="$1" part info role found=0
    while IFS= read -r part; do
        [ -n "$part" ] || continue
        info=$(volume_info "$part" 2>/dev/null || true)
        [ -n "$info" ] || continue
        role=$(printf '%s\n' "$info" | sed -n 's/^role=//p' | head -1)
        c_warn "Disk $disk: $part is an existing ProperOS volume (role=${role:-unknown})"
        found=1
    done < <(lsblk -nrpo NAME,TYPE "$disk" 2>/dev/null | awk '$2=="part"{print $1}')
    [ "$found" = "1" ]
}

preflight_disk_volumes() {
    local disk="$1"
    disk_existing_volumes "$disk" || return 0
    [ "$ERASE_ALL" = "1" ] && return 0
    if [ "$TTY_UI" = 1 ] && [ "$AUTO" -ne 1 ] && command -v whiptail >/dev/null; then
        ui_yesno "Existing ProperOS volumes" \
            "Disk $disk already contains ProperOS volume groups.\n\nA fresh install erases ALL of them, including the paired data volume.\nTo preserve data use 'Reinstall system (keep data)' or 'Erase data volume' from the main menu.\n\nErase the whole disk anyway?" \
            20 76 || die "Installation cancelled: existing volumes preserved"
        ERASE_ALL=1
        return 0
    fi
    die "Disk $disk contains existing ProperOS volume groups. Refusing whole-disk install: use --reinstall <system-volume> to preserve the paired data volume, --erase-data <data-volume> to erase data only, or --erase-all to explicitly erase the whole disk."
}

do_reinstall_system() {
    [ "$(id -u)" -eq 0 ] || die "Installer must run as root"
    require_tools
    bootctl_bin >/dev/null || die "properos-bootctl not found; cannot validate volume role"
    [ -n "$TARGET_VOLUME" ] || die "--reinstall requires a target system volume (uuid or device)"

    require_volume_role "$TARGET_VOLUME" system
    local info sys_dev vol_uuid pair_data schema esp_uuid
    info=$(volume_info "$TARGET_VOLUME") || die "Cannot query volume $TARGET_VOLUME"
    sys_dev=$(printf '%s\n' "$info" | sed -n 's/^device=//p' | head -1)
    vol_uuid=$(printf '%s\n' "$info" | sed -n 's/^volume_uuid=//p' | head -1)
    pair_data=$(printf '%s\n' "$info" | sed -n 's/^pair_data_uuid=//p' | head -1)
    schema=$(printf '%s\n' "$info" | sed -n 's/^schema=//p' | head -1)
    esp_uuid=$(printf '%s\n' "$info" | sed -n 's/^esp_uuid=//p' | head -1)
    [ -b "$sys_dev" ] || die "System volume device not found: ${sys_dev:-?}"
    [ -n "$pair_data" ] || die "System volume $sys_dev has no pair_data_uuid; refusing reinstall without a known data volume"

    local data_dev
    data_dev=$(dev_by_partuuid "$pair_data") || die "Paired data volume (PARTUUID $pair_data) not found"
    require_volume_role "$data_dev" data
    [ "$data_dev" != "$sys_dev" ] || die "Paired data volume resolves to the system device"

    local esp_dev
    esp_dev=$(find_esp_device "$esp_uuid") || die "ESP device for volume $vol_uuid not found"
    if [ -n "$(lsblk -nlo MOUNTPOINT "$sys_dev" 2>/dev/null | tr -d '[:space:]')" ]; then
        die "System volume $sys_dev is mounted"
    fi
    if [ -n "$(lsblk -nlo MOUNTPOINT "$data_dev" 2>/dev/null | tr -d '[:space:]')" ]; then
        die "Data volume $data_dev is mounted"
    fi

    SYSTEM="$sys_dev"; DATA="$data_dev"; ESP="$esp_dev"
    REINSTALL_VOL_UUID=""
    [ -n "$vol_uuid" ] && valid_uuid "$vol_uuid" && REINSTALL_VOL_UUID="$vol_uuid"
    REINSTALL_PAIR_DATA="$pair_data"
    REINSTALL_SCHEMA="${schema:-$VOLUME_SCHEMA}"
    MODE=reinstall

    : >"$LOG"
    gauge_open
    gauge 15 "正在格式化系统卷（保留数据卷 $data_dev）"
    if [ -n "$REINSTALL_VOL_UUID" ]; then
        mkfs.ext4 -q -L properos-system -F -U "$REINSTALL_VOL_UUID" "$SYSTEM" \
            || die "mkfs.ext4 failed on $SYSTEM"
    else
        c_warn "旧系统卷没有合法 UUID，系统卷将使用新的 volume UUID"
        mkfs.ext4 -q -L properos-system -F "$SYSTEM" || die "mkfs.ext4 failed on $SYSTEM"
    fi
    mkdir -p "$MNT"

    gauge 25 "正在挂载目标系统卷与保留的数据卷"
    mount_target

    gauge 35 "正在复制系统文件"
    copy_system

    gauge 65 "正在配置系统（账户与身份由保留的数据卷提供）"
    setup_identity
    setup_fstab
    setup_services

    gauge 78 "正在更新引导与卷组元数据"
    setup_boot_files
    write_grub_cfg
    install_bootloader || c_warn "Boot loader reported warnings (see $LOG)"

    gauge 92 "正在完成收尾工作"
    mkdir -p "$MNT/data/apps" "$MNT/data/.trash"
    sync
    cleanup_target

    gauge 100 "系统卷重装完成（数据卷已保留）"
    gauge_close
    c_ok "ProperOS $VERSION reinstalled on $SYSTEM (data volume $DATA preserved)"
    log "reinstall complete: system=$SYSTEM data=$DATA volume_uuid=$vol_uuid"
}

do_erase_data() {
    [ "$(id -u)" -eq 0 ] || die "Installer must run as root"
    require_tools
    bootctl_bin >/dev/null || die "properos-bootctl not found; cannot validate volume role"
    [ -n "$TARGET_DATA" ] || die "--erase-data requires a target data volume (uuid or device)"

    require_volume_role "$TARGET_DATA" data
    local info data_dev vol_uuid pair_system schema
    info=$(volume_info "$TARGET_DATA") || die "Cannot query volume $TARGET_DATA"
    data_dev=$(printf '%s\n' "$info" | sed -n 's/^device=//p' | head -1)
    vol_uuid=$(printf '%s\n' "$info" | sed -n 's/^volume_uuid=//p' | head -1)
    pair_system=$(printf '%s\n' "$info" | sed -n 's/^pair_system_uuid=//p' | head -1)
    schema=$(printf '%s\n' "$info" | sed -n 's/^schema=//p' | head -1)
    [ -b "$data_dev" ] || die "Data volume device not found: ${data_dev:-?}"
    [ -n "$pair_system" ] || die "Data volume $data_dev has no pair_system_uuid; refusing automatic erase"

    # pair_system_uuid 必须指向一个现有的 system 卷；数据卷不能是系统卷
    local sys_info sys_role
    sys_info=$(volume_info "$pair_system" 2>/dev/null || true)
    if [ -n "$sys_info" ]; then
        sys_role=$(printf '%s\n' "$sys_info" | sed -n 's/^role=//p' | head -1)
        [ "$sys_role" = "system" ] || die "pair_system_uuid=$pair_system is role=$sys_role, not system"
    else
        c_warn "Paired system volume $pair_system not found; keeping pairing metadata as-is"
    fi

    if [ -n "$(lsblk -nlo MOUNTPOINT "$data_dev" 2>/dev/null | tr -d '[:space:]')" ]; then
        die "Data volume $data_dev is mounted"
    fi

    MODE=erase-data
    : >"$LOG"
    gauge_open
    gauge 20 "正在格式化数据卷 $data_dev"
    if valid_uuid "$vol_uuid"; then
        mkfs.ext4 -q -L properos-data -F -U "$vol_uuid" "$data_dev" || die "mkfs.ext4 failed on $data_dev"
    else
        mkfs.ext4 -q -L properos-data -F "$data_dev" || die "mkfs.ext4 failed on $data_dev"
    fi

    gauge 60 "正在写入空数据卷元数据"
    local tmp="/run/properos-erase-mnt"
    mkdir -p "$tmp"
    mount "$data_dev" "$tmp" || die "Cannot mount formatted data volume"
    local keep_uuid="$vol_uuid"
    [ -n "$keep_uuid" ] || keep_uuid=$(blkid -s UUID -o value "$data_dev")
    write_data_volume_conf "$tmp" "$keep_uuid" "$pair_system" "${schema:-$VOLUME_SCHEMA}"
    printf 'data_schema=%s\n' "$DATA_SCHEMA" > "$tmp/schema"
    chmod 0644 "$tmp/schema"
    mkdir -p "$tmp/apps" "$tmp/home" "$tmp/.trash"
    : > "$tmp/.first-boot"
    sync
    umount "$tmp" || die "Cannot unmount data volume after erase"

    gauge 90 "正在同步磁盘"
    sync
    gauge 100 "数据卷已抹除（系统卷与引导链未改动）"
    gauge_close
    c_ok "Data volume $data_dev erased; system volume and boot chain untouched"
    log "erase-data complete: data=$data_dev volume_uuid=$keep_uuid"
}

# ---------------- 安装 ----------------

do_install() {
    [ "$(id -u)" -eq 0 ] || die "Installer must run as root"
    require_tools
    bootctl_bin >/dev/null || die "properos-bootctl not found; cannot query volume roles (needed to protect paired data volumes)"
    [ -n "$DISK" ] || die "No target disk"
    [ -b "$DISK" ] || die "Not a block device: $DISK"
    # 普通账户是强制项：无人值守也必须提供
    valid_username "$USER_NAME" || die "必须提供普通账户 --user（3-32 位，小写字母开头）"
    [ ${#USER_PASS} -ge 8 ] || die "必须提供普通账户密码 --user-password（至少 8 位）"
    # 必须是整盘，不能是分区：sgdisk/parted 会把分区表写到分区里
    local dtype
    dtype=$(lsblk -dno TYPE "$DISK" 2>/dev/null || true)
    [ "$dtype" = "disk" ] || die "Not a whole disk: $DISK (type=${dtype:-unknown})"
    # 任意分区已挂载都拒绝（不能只看整盘节点）
    if [ -n "$(lsblk -nlo MOUNTPOINT "$DISK" 2>/dev/null | tr -d '[:space:]')" ]; then
        die "Target disk has mounted partitions: $DISK"
    fi
    local rootsrc
    rootsrc=$(findmnt -no SOURCE / 2>/dev/null | sed 's/\[.*//')
    case "$rootsrc" in
        "$DISK"|"$DISK"*) die "Refusing to install onto the running root device: $DISK" ;;
    esac
    # v2.1 §15.3：整盘新装会连配对数据卷一起抹掉；发现已有 ProperOS 卷组时
    # 必须改用 --reinstall（保留数据）或显式 --erase-all 确认。
    preflight_disk_volumes "$DISK"

    if [ "$FORCE" -ne 1 ] && [ "$AUTO" -ne 1 ] && [ "$PROGRESS" -ne 1 ]; then
        ui_yesno "Confirm" "All data on $DISK will be destroyed.\n\nContinue?" || exit 1
    fi

    : >"$LOG"
    gauge_open

    gauge 5  "正在分区 $DISK"
    partition_disk "$DISK"

    gauge 15 "正在格式化分区"
    format_partitions

    gauge 25 "正在挂载目标系统"
    mount_target

    gauge 35 "正在复制系统文件"
    copy_system

    gauge 65 "正在配置系统"
    setup_identity
    setup_root
    setup_user
    setup_fstab
    setup_services

    gauge 78 "正在安装引导程序"
    setup_boot_files
    write_grub_cfg
    install_bootloader || c_warn "Boot loader reported warnings (see $LOG)"

    gauge 92 "正在完成收尾工作"
    mkdir -p "$MNT/data/apps" "$MNT/data/.trash"
    rm -f "$MNT/data/.first-boot"
    : > "$MNT/data/.first-boot"

    gauge 97 "正在同步磁盘"
    sync
    cleanup_target

    gauge 100 "安装完成"
    gauge_close

    c_ok "ProperOS $VERSION installed on $DISK"
    log "install complete: disk=$DISK arch=$ARCH hostname=$HOSTNAME_T blank_password=$([ -z "$ROOT_PASS" ] && echo yes || echo no)"
}

# ---------------- 向导 ----------------

wizard() {
    command -v whiptail >/dev/null || die "whiptail not installed"

    ui_msg "Welcome" "Welcome to the ProperOS $VERSION Mobile installer.\n\nThis installer copies the live system to internal storage, sets up the boot loader and configures the root account.\n\nDeveloped by Bei A Ni, ByUsi Studio." 16 74

    # v2.1：卷组感知的操作入口（保留数据重装 / 仅抹数据 / 整盘新装）
    local action
    action=$(whiptail --backtitle "$BACKTITLE" --title "ProperOS installer" \
        --menu "Choose an action:" 20 78 12 \
        "install" "Fresh install (erase the selected disk)" \
        "reinstall" "Reinstall a system volume (keep its paired data volume)" \
        "erase-data" "Erase a data volume (keep system volume and boot chain)" \
        3>&1 1>&2 2>&3) || exit 1
    case "$action" in
        reinstall)
            local bc line role vol dev ver arch rmenu=()
            bc=$(bootctl_bin) || die "properos-bootctl not found"
            while IFS= read -r line; do
                role=$(printf '%s\n' "$line" | sed -n 's/.*role=\([^ ]*\).*/\1/p')
                [ "$role" = "system" ] || continue
                vol=$(printf '%s\n' "$line" | sed -n 's/.*volume_uuid=\([^ ]*\).*/\1/p')
                dev=$(printf '%s\n' "$line" | sed -n 's/.*device=\([^ ]*\).*/\1/p')
                ver=$(printf '%s\n' "$line" | sed -n 's/.*version=\([^ ]*\).*/\1/p')
                arch=$(printf '%s\n' "$line" | sed -n 's/.*arch=\([^ ]*\).*/\1/p')
                rmenu+=("$vol" "$dev  $ver $arch")
            done < <("$bc" list 2>/dev/null || true)
            [ ${#rmenu[@]} -gt 0 ] || die "No role=system volume with volume.conf found"
            TARGET_VOLUME=$(whiptail --backtitle "$BACKTITLE" --title "Reinstall system volume" \
                --menu "Select the system volume to reinstall.\nIts paired data volume will be preserved." \
                20 78 12 "${rmenu[@]}" 3>&1 1>&2 2>&3) || exit 1
            MODE=reinstall
            do_reinstall_system
            ui_msg "Finished" "System volume reinstalled successfully.\nThe paired data volume was preserved." 12 70
            sync
            if [ "$TTY_UI" = 1 ]; then
                ui_yesno "Reboot" "Reboot now?" 10 60 && reboot -f
            fi
            return 0 ;;
        erase-data)
            local bc line role vol dev rmenu=()
            bc=$(bootctl_bin) || die "properos-bootctl not found"
            while IFS= read -r line; do
                role=$(printf '%s\n' "$line" | sed -n 's/.*role=\([^ ]*\).*/\1/p')
                [ "$role" = "data" ] || continue
                vol=$(printf '%s\n' "$line" | sed -n 's/.*volume_uuid=\([^ ]*\).*/\1/p')
                dev=$(printf '%s\n' "$line" | sed -n 's/.*device=\([^ ]*\).*/\1/p')
                rmenu+=("$vol" "$dev  data volume")
            done < <("$bc" list 2>/dev/null || true)
            [ ${#rmenu[@]} -gt 0 ] || die "No role=data volume with volume.conf found"
            TARGET_DATA=$(whiptail --backtitle "$BACKTITLE" --title "Erase data volume" \
                --menu "Select the data volume to ERASE.\nThe system volume and boot chain are not changed." \
                20 78 12 "${rmenu[@]}" 3>&1 1>&2 2>&3) || exit 1
            local erase_dev
            erase_dev=$(volume_field "$TARGET_DATA" device 2>/dev/null || true)
            ui_yesno "Erase data volume" \
                "All data on $erase_dev will be erased.\n\nThe system volume and boot chain will NOT be changed.\nThis cannot be undone. Continue?" \
                16 74 || exit 1
            MODE=erase-data
            do_erase_data
            ui_msg "Finished" "Data volume erased successfully.\nThe system volume and boot chain are untouched." 12 70
            sync
            if [ "$TTY_UI" = 1 ]; then
                ui_yesno "Reboot" "Reboot now?" 10 60 && reboot -f
            fi
            return 0 ;;
    esac

    local menu=() i=0 dev desc
    while IFS='|' read -r dev desc; do
        [ -n "$dev" ] || continue
        menu+=("$dev" "$desc"); i=$((i + 1))
    done < <(list_disks)
    [ "$i" -gt 0 ] || die "No installable disk found"

    DISK=$(whiptail --backtitle "$BACKTITLE" --title "Partition disks" \
        --menu "Select the disk to install ProperOS on.\nAll existing data will be erased." \
        20 76 10 "${menu[@]}" 3>&1 1>&2 2>&3) || exit 1

    HOSTNAME_T=$(ui_input "Hostname" "Enter a hostname for this device:" 12 70 "$HOSTNAME_T") || exit 1
    HOSTNAME_T=${HOSTNAME_T:-properos}

    # 强制创建普通账户（ProperOS 不再允许只有 root）
    local u1 u2 p1 p2
    while :; do
        u1=$(ui_input "User account" \
            "Create the administrator account for this device.\n\nUsername: 3-32 chars, lowercase letter first, a-z 0-9 _ -" \
            12 74 "$USER_NAME") || exit 1
        USER_NAME="${u1:-properos}"
        if valid_username "$USER_NAME"; then break; fi
        ui_msg "Invalid username" "Username must start with a lowercase letter and contain only a-z 0-9 _ - (3-32 chars)." 10 70
    done
    while :; do
        p1=$(ui_password "User password" "Set the password for $USER_NAME (at least 8 characters)." 12 74) || exit 1
        if [ ${#p1} -lt 8 ]; then
            ui_msg "Password too short" "The password must be at least 8 characters." 10 60
            continue
        fi
        p2=$(ui_password "Confirm password" "Re-enter the password for $USER_NAME:" 12 74) || exit 1
        [ "$p1" = "$p2" ] || { ui_msg "Mismatch" "Passwords do not match. Please try again." 10 60; continue; }
        USER_PASS="$p1"
        break
    done
    while :; do
        p1=$(ui_password "Root password" "Enter a password for the root account.\n\nLeave empty to install WITHOUT a password (auto-login on tty1)." 14 74) || exit 1
        if [ -z "$p1" ]; then
            ui_yesno "No root password" "You chose to leave the root password empty.\n\nThe system will boot straight to a root shell.\n\nAre you sure?" 14 74 || continue
            ROOT_PASS=""
            break
        fi
        p2=$(ui_password "Confirm password" "Re-enter the root password:" 12 74) || exit 1
        [ "$p1" = "$p2" ] || { ui_msg "Mismatch" "Passwords do not match. Please try again." 10 60; continue; }
        ROOT_PASS="$p1"
        break
    done

    local pwdesc="(empty, auto-login)"
    [ -n "$ROOT_PASS" ] && pwdesc="(set)"

    ui_yesno "Ready to install" \
        "Device       : $DISK\nArchitecture : $ARCH\nHostname     : $HOSTNAME_T\nUser account : $USER_NAME (sudo)\nRoot password: $pwdesc\n\nPartitions:\n  ESP      256 MiB (FAT32, /boot/efi)\n  System   4 GiB (ext4, /)\n  Data     remaining (ext4, /data)\n\nStart installation?" 20 74 || exit 1

    do_install
    ui_msg "Finished" "Installation finished successfully.\n\nYou can now remove the installation media and restart the device." 12 70
    sync
    if [ "$TTY_UI" = 1 ]; then
        ui_yesno "Reboot" "Reboot now?" 10 60 && reboot -f
    fi
}

# ---------------- 参数 ----------------

# 内核参数自动安装
for arg in $(cat /proc/cmdline 2>/dev/null); do
    case "$arg" in
        properos.autoinstall=*) DISK="${arg#*=}"; AUTO=1 ;;
        properos.hostname=*)    HOSTNAME_T="${arg#*=}" ;;
        properos.password=*)    ROOT_PASS="${arg#*=}" ;;
        properos.blankpass=1)   ROOT_PASS="" ;;
        properos.user=*)        USER_NAME="${arg#*=}" ;;
        properos.userpass=*)    USER_PASS="${arg#*=}" ;;
    esac
done

while [ $# -gt 0 ]; do
    case "$1" in
        --disk) [ $# -ge 2 ] || die "--disk requires an argument"; DISK="$2"; AUTO=1; shift 2 ;;
        --hostname) [ $# -ge 2 ] || die "--hostname requires an argument"; HOSTNAME_T="$2"; shift 2 ;;
        --password) [ $# -ge 2 ] || die "--password requires an argument"; ROOT_PASS="$2"; shift 2 ;;
        --blank-password) ROOT_PASS=""; shift ;;
        --user) [ $# -ge 2 ] || die "--user requires an argument"; USER_NAME="$2"; shift 2 ;;
        --user-password) [ $# -ge 2 ] || die "--user-password requires an argument"; USER_PASS="$2"; shift 2 ;;
        --yes|-y) AUTO=1; shift ;;
        --force) FORCE=1; shift ;;
        --auto) AUTO=1; shift ;;
        --progress) PROGRESS=1; TTY_UI=0; shift ;;
        --reinstall)
            [ $# -ge 2 ] || die "--reinstall requires a system volume (uuid or device)"
            MODE=reinstall; TARGET_VOLUME="$2"; AUTO=1; shift 2 ;;
        --erase-data)
            [ $# -ge 2 ] || die "--erase-data requires a data volume (uuid or device)"
            MODE=erase-data; TARGET_DATA="$2"; AUTO=1; shift 2 ;;
        --erase-all) ERASE_ALL=1; shift ;;
        --allow-unknown-role) ALLOW_UNKNOWN_ROLE=1; shift ;;
        --version) echo "ProperOS installer $VERSION"; exit 0 ;;
        --help)
            cat <<EOF
ProperOS $VERSION installer
usage: properos-install [options]
  --disk <device>      target disk (implies unattended mode)
  --password <pass>    root password; omit to leave it empty
  --blank-password     explicitly install without a root password
  --user <name>        required: normal account name (3-32, a-z0-9_-)
  --user-password <p>  required: normal account password (>=8 chars)
  --hostname <name>    hostname (default: properos)
  --yes                skip confirmation
  --force              skip the confirmation dialog even in auto mode
  --progress           emit "##P percent|message" lines on stdout for the GUI
  --reinstall <vol>    reinstall a role=system volume, preserving its paired data volume
  --erase-data <vol>   erase a role=data volume, keeping system volume and boot chain
  --erase-all          allow whole-disk install to erase existing ProperOS volume groups
  --allow-unknown-role allow operating on a volume with missing/unknown role (manual confirmation)
EOF
            exit 0 ;;
        *) die "Unknown option: $1" ;;
    esac
done

if [ "$MODE" = "reinstall" ]; then
    do_reinstall_system
elif [ "$MODE" = "erase-data" ]; then
    do_erase_data
elif [ "$PROGRESS" = 1 ]; then
    [ -n "$DISK" ] || die "GUI 模式必须提供 --disk"
    do_install
    printf '##D done\n' >&3 2>/dev/null || true
elif [ -n "$DISK" ] && [ "$AUTO" = 1 ]; then
    do_install
else
    wizard
fi
