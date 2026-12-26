#!/usr/bin/env bash
# 多卷组（design-proposal/proloader-and-stboot.md v2.1 §13–§16）契约测试。
#
# 单元测试 test_volume.c 覆盖元数据解析/角色过滤/配对解析；
# 这里钉住跨组件的行为契约：哪些组件必须走 volume.conf + bootctl、
# 安装器绝不能直接猜 role / 重装必须保留数据卷。
#
# 用法：bash test-volume-contract.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/.." && pwd)"             # system/src
REPO="$(cd "$SRC/.." && pwd)"              # system
ROOT="$(cd "$REPO/.." && pwd)"             # repo root

INSTALLER="$REPO/installer/install.sh"
PROLOADER="$SRC/proloader/proloader.c"
STBOOT="$SRC/stboot/stboot.c"
BOOTCTL="$SRC/bootctl/bootctl.c"
VOLUME_C="$SRC/common/volume.c"
IMAGE="$REPO/build/arch/arm64/40-image.sh"

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "  ok: $*"; }

for f in "$INSTALLER" "$PROLOADER" "$STBOOT" "$BOOTCTL" "$VOLUME_C" "$IMAGE"; do
    [ -f "$f" ] || fail "missing $f"
done

# ---- 语法 ----
bash -n "$INSTALLER" || fail "install.sh syntax error"
bash -n "$IMAGE" || fail "40-image.sh syntax error"
pass "installer / image script syntax"

# ---- 共享元数据模块 ----
grep -q 'volume_state_relpath' "$VOLUME_C" || fail "volume.c missing per-volume state path"
grep -q 'volume_resolve_data' "$VOLUME_C" || fail "volume.c missing paired-data resolution"
grep -q 'role.*data' "$VOLUME_C" || fail "volume.c missing data-role filtering"
pass "shared volume metadata module present"

# ---- ProLoader：枚举/菜单/角色过滤/默认卷/配对数据 ----
grep -q 'volume_scan' "$PROLOADER" || fail "ProLoader does not enumerate volumes"
grep -q 'volume_boot_menu' "$PROLOADER" || fail "ProLoader has no boot menu"
grep -q 'bootorder.conf' "$PROLOADER" || fail "ProLoader does not read bootorder.conf"
grep -q 'default_volume' "$PROLOADER" || fail "ProLoader does not honour default_volume"
grep -q 'role=system / recovery' "$PROLOADER" || grep -q 'volume_is_system_role' "$PROLOADER" \
    || fail "ProLoader does not filter bootable roles"
grep -q 'volume_resolve_data' "$PROLOADER" || fail "ProLoader does not pass paired data volume to StBoot"
grep -q 'PROPEROS_VOLUME' "$PROLOADER" || fail "ProLoader does not pass selected volume to StBoot"
grep -q 'proloader/volumes' "$VOLUME_C" || fail "slot state is not isolated per volume"
pass "ProLoader enumerates volumes, menu/default/role filtering/pairing"

# ---- StBoot：按卷写 pending confirm；不把数据卷元数据迁进 /etc ----
grep -q 'volume_uuid' "$STBOOT" || fail "StBoot pending confirm does not carry volume_uuid"
grep -q 'legacy_etc_seed_ok' "$STBOOT" || fail "StBoot does not guard legacy /data/etc migration"
grep -q 'PROPEROS_VOLUME' "$STBOOT" || fail "StBoot does not publish selected volume uuid"
grep -q 'PROPEROS_DATA' "$STBOOT" || fail "StBoot does not prefer PROPEROS_DATA from paired volume"
pass "StBoot per-volume confirm and metadata-safe /etc handling"

# ---- bootctl：list / info / role / set-default / bless ----
for cmd in 'list' 'info' 'role' 'set-default' 'bless'; do
    grep -q "strcmp(argv\[1\], \"$cmd\")" "$BOOTCTL" || fail "bootctl is missing subcommand: $cmd"
    grep -q "  $cmd " "$BOOTCTL" || fail "bootctl usage does not document: $cmd"
done
grep -q 'only role=system' "$BOOTCTL" || fail "bootctl set-default/bless does not reject non-system roles"
grep -q 'default_volume' "$BOOTCTL" || fail "bootctl does not write bootorder.conf default_volume"
grep -q 'self_volume_uuid' "$BOOTCTL" || fail "bootctl does not resolve its own volume for isolated state"
pass "bootctl list/info/role/set-default/bless + role validation"

# ---- 安装器：必须经 bootctl 查询 role，不能按分区号猜 ----
grep -q 'bootctl_bin()' "$INSTALLER" || fail "installer has no bootctl bridge"
grep -q 'require_volume_role' "$INSTALLER" || fail "installer does not enforce volume roles"
grep -q 'volume_role()' "$INSTALLER" || fail "installer has no role query"
grep -q 'volume_info()' "$INSTALLER" || fail "installer has no volume metadata query"
grep -q 'pair_data_uuid' "$INSTALLER" || fail "installer does not read paired data uuid"
grep -q -- '--reinstall' "$INSTALLER" || fail "installer has no reinstall-preserving-data mode"
grep -q -- '--erase-data' "$INSTALLER" || fail "installer has no erase-data-only mode"
grep -q 'preflight_disk_volumes' "$INSTALLER" || fail "installer has no protection for paired data on whole-disk install"
pass "installer queries roles through bootctl and exposes safe reinstall/erase modes"

# ---- 安装器：写入卷组元数据；重装保留配对/UUID；抹数据保留系统 ----
grep -q 'write_system_volume_conf' "$INSTALLER" || fail "installer does not write system volume.conf"
grep -q 'write_data_volume_conf' "$INSTALLER" || fail "installer does not write data volume.conf"
grep -q 'write_bootorder' "$INSTALLER" || fail "installer does not write bootorder.conf"
grep -q 'REINSTALL_VOL_UUID' "$INSTALLER" || fail "reinstall does not preserve volume_uuid"
grep -q 'REINSTALL_PAIR_DATA' "$INSTALLER" || fail "reinstall does not preserve pair_data_uuid"
grep -q 'REINSTALL_SCHEMA' "$INSTALLER" || fail "reinstall does not preserve schema"
grep -q 'valid_uuid' "$INSTALLER" || fail "installer does not validate/preserve volume uuid"
grep -q 'data_schema' "$INSTALLER" || fail "installer does not reset /data schema on erase"
grep -q 'role=data' "$INSTALLER" || grep -q 'require_volume_role "$TARGET_DATA" data' "$INSTALLER" \
    || fail "erase-data does not require role=data"
pass "installer writes volume metadata; reinstall preserves pair/UUID/schema; erase keeps system"

# ---- 镜像构建：系统卷/数据卷 volume.conf + bootorder + 按卷 slotstate ----
grep -q 'volume.conf' "$IMAGE" || fail "40-image.sh does not emit volume.conf"
grep -q '^role=system' "$IMAGE" || fail "40-image.sh system volume.conf missing role=system"
grep -q '^role=data' "$IMAGE" || fail "40-image.sh data volume.conf missing role=data"
grep -q 'pair_data_uuid=' "$IMAGE" || fail "40-image.sh missing pair_data_uuid"
grep -q 'pair_system_uuid=' "$IMAGE" || fail "40-image.sh missing pair_system_uuid"
grep -q 'bootorder.conf' "$IMAGE" || fail "40-image.sh does not emit bootorder.conf"
grep -q 'proloader/volumes/' "$IMAGE" || fail "40-image.sh does not emit per-volume slotstate"
pass "image build emits volume.conf for system/data + bootorder + per-volume state"

# ---- M4 体验与可观测性：Recovery TUI + 引导耗时 ----
grep -q '^static void recovery_menu' "$PROLOADER" || fail "ProLoader has no recovery menu (M4)"
for opt in 'Retry boot' 'Roll back to slot' 'Recovery shell' 'Export boot log' 'Power off'; do
    grep -q "$opt" "$PROLOADER" || fail "recovery menu missing option: $opt"
done
grep -q 'recovery_menu(why, count)' "$PROLOADER" || fail "emergency() does not enter recovery menu"
grep -q 'recovery_menu("requested by kernel cmdline"' "$PROLOADER" \
    || fail "properos.recovery=1 does not enter recovery menu"
grep -q 'a_tries", "0"' "$PROLOADER" || fail "recovery retry does not reset tries"
grep -q 'last_rollback_why", "recovery_menu"' "$PROLOADER" \
    || fail "recovery rollback does not record last_rollback_why"
grep -q 'boot_stage(' "$PROLOADER" || fail "ProLoader has no boot stage timing"
grep -q 'PROPEROS_BOOT_T0_MS' "$PROLOADER" || fail "ProLoader does not pass boot start time to StBoot"
grep -q 'last_boot_elapsed_ms' "$PROLOADER" || fail "ProLoader does not record last_boot_elapsed_ms"
grep -q 'elapsed_ms' "$STBOOT" || fail "StBoot does not write elapsed_ms into boot.status"
grep -q 'PROPEROS_BOOT_T0_MS' "$STBOOT" || fail "StBoot does not consume boot start time"
pass "M4 recovery menu and boot elapsed timing"

echo "volume-contract tests passed."
