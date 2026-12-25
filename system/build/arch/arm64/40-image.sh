#!/usr/bin/env bash
# ProperOS 25.0.0 Mobile · ARM64 磁盘镜像（GPT + ESP + system + data）
# 无需 loop 挂载：mke2fs -d / mtools 直接填充文件系统
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/00-env.sh"

ROOT="$ROOTFS_ARM64"
OUT="$DIST/ProperOS-25.0.0-arm64.img"
STAGE="$WORK/img-stage-arm64"
ESP_IMG="$STAGE/esp.img"
SYS_IMG="$STAGE/system.img"
DATA_IMG="$STAGE/data.img"

ESP_MIB=256
SYS_MIB=6144
DATA_MIB=4096
TOTAL_MIB=$((1 + ESP_MIB + SYS_MIB + DATA_MIB))

SYS_PARTUUID="1A2B3C4D-0002-4A2B-9C3D-000000000002"
ESP_PARTUUID="1A2B3C4D-0001-4A2B-9C3D-000000000001"
DATA_PARTUUID="1A2B3C4D-0003-4A2B-9C3D-000000000003"
SYS_FS_UUID="2a2b3c4d-0002-4a2b-9c3d-000000000002"
DATA_FS_UUID="2a2b3c4d-0003-4a2b-9c3d-000000000003"
VOLUME_SCHEMA=3
DATA_SCHEMA=2

rm -rf "$STAGE"; mkdir -p "$STAGE/esp"

log "准备 ESP 内容"
mkdir -p "$STAGE/esp"/{EFI/BOOT,boot/grub,slots/a,slots/b,proloader}
cp -f "$REPO/overlay/usr/lib/properos/boot/BOOTAA64.EFI" "$STAGE/esp/EFI/BOOT/BOOTAA64.EFI"
# 两个槽都要填满：只填 A 槽时，A 一旦校验失败或超过 tries 备槽就是空的（H9）
# 清单与签名由 20-rootfs.sh 生成（proloader-SHA256SUMS[.sig]），这里只负责搬运，
# 保证镜像里的校验和与被签名的那一份逐字节一致。
SUMS_SRC="$ROOT/boot/proloader-SHA256SUMS"
REQUIRE_SIG=0
[ -f "$SUMS_SRC.sig" ] && REQUIRE_SIG=1
for slot in a b; do
    cp -f "$DIST/kernel/Image-properos-25.0.0" "$STAGE/esp/slots/$slot/Image"
    cp -f "$ROOT/boot/initramfs-properos.img" "$STAGE/esp/slots/$slot/initramfs.img"
    if [ -f "$SUMS_SRC" ]; then
        cp -f "$SUMS_SRC" "$STAGE/esp/slots/$slot/SHA256SUMS"
        if [ "$REQUIRE_SIG" = 1 ]; then
            cp -f "$SUMS_SRC.sig" "$STAGE/esp/slots/$slot/SHA256SUMS.sig"
        fi
    else
        warn "缺少 $SUMS_SRC：槽 $slot 只生成未签名清单（ProLoader 只做 SHA-256）"
        ( cd "$STAGE/esp/slots/$slot" && sha256sum Image initramfs.img > SHA256SUMS )
    fi
done

# 可选设备树：真机（U-Boot / 无 UEFI 内建 DTB 的板子）用 PROPEROS_DTB 指定
DTB_ARG=""
if [[ -n "${PROPEROS_DTB:-}" ]]; then
    [[ -f "$PROPEROS_DTB" ]] || { echo "PROPEROS_DTB 不存在：$PROPEROS_DTB" >&2; exit 1; }
    mkdir -p "$STAGE/esp/dtb"
    cp -f "$PROPEROS_DTB" "$STAGE/esp/dtb/board.dtb"
    DTB_ARG="devicetree /dtb/board.dtb"
    log "设备树：$PROPEROS_DTB → /dtb/board.dtb"
fi

cat > "$STAGE/esp/boot/grub/grub.cfg" <<EOF
# ProperOS 25.0.0 Mobile · ARM64（镜像内置）
set timeout=3
set default=0
set gfxpayload=keep

menuentry "ProperOS 25.0.0 Mobile  ·  槽 A" --class properos {
    search --no-floppy --label --set=root PROPEROS
    linux /slots/a/Image root=PARTUUID=$SYS_PARTUUID rootfstype=ext4 rw rootwait quiet loglevel=4 console=ttyAMA0,115200 console=tty0 properos.slot=a
$DTB_ARG
    initrd /slots/a/initramfs.img
}

menuentry "ProperOS 25.0.0 Mobile  ·  槽 A（详细日志）" {
    search --no-floppy --label --set=root PROPEROS
    linux /slots/a/Image root=PARTUUID=$SYS_PARTUUID rootfstype=ext4 rw rootwait loglevel=7 console=ttyAMA0,115200 console=tty0 properos.slot=a
$DTB_ARG
    initrd /slots/a/initramfs.img
}

menuentry "Recovery shell（initramfs）" {
    search --no-floppy --label --set=root PROPEROS
    linux /slots/a/Image root=PARTUUID=$SYS_PARTUUID rootfstype=ext4 rw rootwait loglevel=7 console=ttyAMA0,115200 console=tty0 properos.slot=a properos.recovery=1
$DTB_ARG
    initrd /slots/a/initramfs.img
}
EOF

cat > "$STAGE/esp/proloader/proloader.conf" <<EOF
# ProLoader 配置 · ProperOS 25.0.0 Mobile
slots=a,b
default_slot=a
max_tries=3
verify=1
require_sig=$REQUIRE_SIG
menu_timeout=5
splash_message=ProperOS 25.0.0 Mobile · ByUsi Studio
EOF

mkdir -p "$STAGE/esp/proloader/volumes/$SYS_FS_UUID"
cat > "$STAGE/esp/proloader/volumes/$SYS_FS_UUID/slotstate" <<EOF
volume_uuid=$SYS_FS_UUID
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
cp -f "$STAGE/esp/proloader/volumes/$SYS_FS_UUID/slotstate" "$STAGE/esp/proloader/slotstate"
cat > "$STAGE/esp/proloader/bootorder.conf" <<EOF
default_volume=$SYS_FS_UUID
EOF

# v2.1 卷组元数据：系统卷与数据卷各一份（§13.2）。UUID 与文件系统 UUID 一致，
# 重装/抹除数据时保留 volume_uuid 才能让配对关系与 bootorder 继续有效。
log "写入卷组元数据 volume.conf"
mkdir -p "$ROOT/etc/properos"
cat > "$ROOT/etc/properos/volume.conf" <<EOF
# ProperOS 25.0.0 volume group metadata (system volume)
volume_uuid=$SYS_FS_UUID
role=system
pair_data_uuid=$DATA_PARTUUID
esp_uuid=$ESP_PARTUUID
slot=a
kernel=/slots/a/Image
initrd=/slots/a/initramfs.img
bootloader=/EFI/BOOT/BOOTAA64.EFI
version=25.0.0
arch=arm64
schema=$VOLUME_SCHEMA
EOF

log "生成文件系统镜像"
dd if=/dev/zero of="$ESP_IMG" bs=1M count=$ESP_MIB status=none
mkfs.vfat -F32 -n PROPEROS -i 50524f50 "$ESP_IMG" >/dev/null
mcopy -s -i "$ESP_IMG" "$STAGE/esp"/* ::

dd if=/dev/zero of="$SYS_IMG" bs=1M count=$SYS_MIB status=none
mke2fs -q -t ext4 -L properos-system -U "$SYS_FS_UUID" -d "$ROOT" "$SYS_IMG"

mkdir -p "$STAGE/data-seed/etc/properos"
: > "$STAGE/data-seed/.first-boot"
cat > "$STAGE/data-seed/etc/properos/volume.conf" <<EOF
# ProperOS 25.0.0 volume group metadata (data volume)
volume_uuid=$DATA_FS_UUID
role=data
pair_system_uuid=$SYS_FS_UUID
schema=$VOLUME_SCHEMA
EOF
printf 'data_schema=%s\n' "$DATA_SCHEMA" > "$STAGE/data-seed/schema"
dd if=/dev/zero of="$DATA_IMG" bs=1M count=$((DATA_MIB - 2)) status=none
mke2fs -q -t ext4 -L properos-data -U "$DATA_FS_UUID" -d "$STAGE/data-seed" "$DATA_IMG"

log "组装 GPT 磁盘（${TOTAL_MIB} MiB）"
rm -f "$OUT"
truncate -s "${TOTAL_MIB}M" "$OUT"
sgdisk -a 2048 \
    -n "1:1M:+${ESP_MIB}M" -t 1:ef00 -c 1:properos-esp -u "1:$ESP_PARTUUID" \
    -n "2:$((1 + ESP_MIB))M:+${SYS_MIB}M" -t 2:8300 -c 2:properos-system -u "2:$SYS_PARTUUID" \
    -n "3:$((1 + ESP_MIB + SYS_MIB))M:0" -t 3:8300 -c 3:properos-data -u "3:$DATA_PARTUUID" \
    "$OUT" >/dev/null

dd if="$ESP_IMG"  of="$OUT" bs=1M seek=1 conv=notrunc status=none
dd if="$SYS_IMG"  of="$OUT" bs=1M seek=$((1 + ESP_MIB)) conv=notrunc status=none
dd if="$DATA_IMG" of="$OUT" bs=1M seek=$((1 + ESP_MIB + SYS_MIB)) conv=notrunc status=none

log "校验分区表"
sgdisk -p "$OUT" | sed -n '1,12p'

sha256sum "$OUT" > "$OUT.sha256"
ls -lh "$OUT"
log "ARM64 镜像完成：$OUT"
