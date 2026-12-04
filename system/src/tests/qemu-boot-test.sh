#!/usr/bin/env bash
# ProLoader + StBoot 集成测试镜像生成器
#
# 用三块独立 virtio 盘避开 loop 设备（容器里通常没有 CAP_SYS_ADMIN）：
#   vda = ESP（FAT32，含 slots/a/Image、initramfs、SHA256SUMS、slotstate）
#   vdb = 系统分区（ext4，含 stboot 与一个最小 /sbin/init）
#   vdc = 数据分区（ext4）
#
# 用法：
#   KERNEL=/path/to/Image QEMU=qemu-system-aarch64 bash qemu-boot-test.sh
#   （KERNEL 必填；QEMU 可选，留空只生成镜像）
#
# 设备名可覆盖：某些 QEMU/固件组合下 virtio-mmio 的枚举顺序是反的
# （实测 Windows QEMU 11.1：d0→vdc、d2→vda）。若启动日志里
# “ESP: /dev/vda” 后报 FAT 无效，把 ESP_DEV/DATA_DEV 对调即可。
#
# 成功标志：串口输出 PROPEROS_INTEGRATION_OK
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
SRC="${SRC:-$REPO/system/src}"
KERNEL="${KERNEL:?请设置 KERNEL=/path/to/arm64/Image}"
BUSYBOX="${BUSYBOX:-$REPO/build-artifacts/initramfs-arm64/bin/busybox}"
WORK="${WORK:-/tmp/po-qemu}"

die() { echo "error: $*" >&2; exit 1; }
[ -f "$KERNEL" ] || die "KERNEL 不存在: $KERNEL"
[ -x "$BUSYBOX" ] || die "busybox 不可执行: $BUSYBOX"
for b in proloader stboot; do
    [ -x "$SRC/build/arm64/$b" ] || die "缺少 arm64/$b，请先 make ARCH=arm64"
done

rm -rf "$WORK"
mkdir -p "$WORK"

# ---------- initramfs ----------
IR="$WORK/initramfs"
mkdir -p "$IR"/{bin,dev,proc,sys,run,tmp}
install -m 0755 "$SRC/build/arm64/proloader" "$IR/init"
install -m 0755 "$BUSYBOX" "$IR/bin/busybox"
for a in sh mount umount mkdir cat sleep tar rm ls poweroff reboot switch_root ln chmod echo grep cut awk stat; do
    ln -sf busybox "$IR/bin/$a"
done
( cd "$IR" && find . -print0 | cpio --null -o -H newc 2>/dev/null | gzip -9 ) \
    > "$WORK/initramfs.cpio.gz"

# ---------- ESP ----------
truncate -s 64M "$WORK/esp.img"
mkfs.vfat -F 32 -n PROPEROS "$WORK/esp.img" >/dev/null
mmd -i "$WORK/esp.img" ::/EFI ::/slots ::/slots/a ::/proloader
mcopy -i "$WORK/esp.img" "$KERNEL" ::/slots/a/Image
mcopy -i "$WORK/esp.img" "$WORK/initramfs.cpio.gz" ::/slots/a/initramfs.img
{
    printf '%s  Image\n' "$(sha256sum "$KERNEL" | cut -d' ' -f1)"
    printf '%s  initramfs.img\n' "$(sha256sum "$WORK/initramfs.cpio.gz" | cut -d' ' -f1)"
} > "$WORK/SHA256SUMS"
mcopy -i "$WORK/esp.img" "$WORK/SHA256SUMS" ::/slots/a/SHA256SUMS
cat > "$WORK/proloader.conf" <<'EOF'
slots=a,b
default_slot=a
max_tries=3
verify=1
EOF
cat > "$WORK/slotstate" <<'EOF'
active=a
a_tries=0
b_tries=0
a_good=1
b_good=0
last_slot=a
EOF
mcopy -i "$WORK/esp.img" "$WORK/proloader.conf" ::/proloader/proloader.conf
mcopy -i "$WORK/esp.img" "$WORK/slotstate" ::/proloader/slotstate
if [ "${UNLOCK:-0}" = 1 ]; then
    # ProLoader 只认通过「设备码 + HMAC」校验的解锁记录，这里按同样的
    # 算法生成一份合法记录（QEMU virt 没有硬件序列号，走固定兜底标识）。
    command -v openssl >/dev/null 2>&1 || die "UNLOCK=1 需要 openssl 计算 HMAC"
    DEV_HEX=$(printf '%s' 'properos-unknown-hwid' | sha256sum | cut -c1-16 | tr 'a-f' 'A-F')
    DEV="${DEV_HEX:0:4}-${DEV_HEX:4:4}-${DEV_HEX:8:4}-${DEV_HEX:12:4}"
    KEY=$(printf '%s|%s' 'properos-unlock-record-v1:9f2c7a41d8b6e053' "$DEV" \
          | sha256sum | cut -d' ' -f1)
    {
        printf 'unlocked=1\n'
        printf 'epoch=%s\n' "$(date +%s)"
        printf 'device=%s\n' "$DEV"
        printf 'key_id=TEST-KEY\n'
        printf 'user=tester\n'
        printf 'relock_salt=0011223344556677\n'
        printf 'relock_hash=%s\n' "$(printf '%s|%s' '0011223344556677' '123456' | sha256sum | cut -d' ' -f1)"
    } > "$WORK/unlock-body"
    MAC=$(openssl dgst -sha256 -mac HMAC -macopt "hexkey:$KEY" "$WORK/unlock-body" \
          | awk -F'= ' '{print $2}')
    cp "$WORK/unlock-body" "$WORK/unlock"
    printf 'mac=%s\n' "$MAC" >> "$WORK/unlock"
    mcopy -i "$WORK/esp.img" "$WORK/unlock" ::/proloader/unlock
fi

# ---------- 系统分区 ----------
SR="$WORK/sysroot"
mkdir -p "$SR"/{bin,sbin,etc,usr/lib/properos,data,proc,sys,dev,run,tmp,var,home,root}
install -m 0755 "$BUSYBOX" "$SR/bin/busybox"
for a in sh mount umount cat ls sleep tar rm mkdir chmod echo grep cut awk stat poweroff reboot; do
    ln -sf busybox "$SR/bin/$a"
done
install -D -m 0755 "$SRC/build/arm64/stboot" "$SR/usr/lib/properos/stboot"
cat > "$SR/sbin/init" <<'INIT'
#!/bin/busybox sh
mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sys /sys 2>/dev/null || true
echo "PROPEROS_INTEGRATION_OK"
echo "slot=${PROPEROS_SLOT:-?}"
echo "root=$(awk '$2=="/"{print $1}' /proc/mounts)"
echo "data=$(awk '$2=="/data"{print $1}' /proc/mounts)"
echo "unlocked=$(cat /run/properos/unlocked 2>/dev/null || echo 0)"
[ -f /data/.first-boot ] && echo "firstboot_flag=yes"
ls /data | head -5
sync
poweroff -f
INIT
chmod 0755 "$SR/sbin/init"

truncate -s 128M "$WORK/system.img"
mkfs.ext4 -q -F -L properos-system -d "$SR" "$WORK/system.img"

# ---------- 数据分区 ----------
mkdir -p "$WORK/dataempty"
truncate -s 64M "$WORK/data.img"
mkfs.ext4 -q -F -L properos-data -d "$WORK/dataempty" "$WORK/data.img"

echo "images: $WORK/{esp,system,data}.img + initramfs.cpio.gz"

# ---------- 可选：直接跑 QEMU（Linux 宿主） ----------
if [ -n "${QEMU:-}" ]; then
    ESP_DEV="${ESP_DEV:-/dev/vda}"
    SYSTEM_DEV="${SYSTEM_DEV:-/dev/vdb}"
    DATA_DEV="${DATA_DEV:-/dev/vdc}"
    rm -f "$WORK/serial.log"
    timeout "${TIMEOUT:-240}" "$QEMU" \
        -M virt -cpu cortex-a72 -m 1024 -smp 2 -nographic -no-reboot \
        -kernel "$KERNEL" -initrd "$WORK/initramfs.cpio.gz" \
        -append "console=ttyAMA0,115200 properos.esp=$ESP_DEV properos.system=$SYSTEM_DEV properos.data=$DATA_DEV properos.slot=a" \
        -drive if=none,id=d0,file="$WORK/esp.img",format=raw \
        -device virtio-blk-device,drive=d0 \
        -drive if=none,id=d1,file="$WORK/system.img",format=raw \
        -device virtio-blk-device,drive=d1 \
        -drive if=none,id=d2,file="$WORK/data.img",format=raw \
        -device virtio-blk-device,drive=d2 \
        >"$WORK/serial.log" 2>&1 || true
    if grep -q "PROPEROS_INTEGRATION_OK" "$WORK/serial.log"; then
        echo "PASS: ProLoader -> StBoot -> init"
    else
        echo "FAIL: 未看到集成测试标记，串口日志末尾：" >&2
        tail -40 "$WORK/serial.log" >&2
        exit 1
    fi
fi
