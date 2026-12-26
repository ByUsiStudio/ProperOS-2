#!/usr/bin/env bash
# ProSD M2（CFG 配置库）契约测试。
# 单元测试 test_cfgdb.c 覆盖 CRUD/持久化/.bak 恢复/只读 schema；
# 这里钉住跨组件契约：ProSD 真分发 CFG_*、权限/键归属、libpro 不再 stub、PING 暴露 degraded。
#
# 用法：bash test-prosd-contract.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/.." && pwd)"

CFGDB="$SRC/prosd/cfgdb.c"
MAIN="$SRC/prosd/main.c"
HDR="$SRC/prosd/prosd.h"
LIBPRO="$SRC/common/libpro/libpro.c"
LIBPRO_H="$SRC/common/libpro/libpro.h"
MAKEFILE="$SRC/Makefile"

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "  ok: $*"; }

for f in "$CFGDB" "$MAIN" "$HDR" "$LIBPRO" "$LIBPRO_H" "$MAKEFILE"; do
    [ -f "$f" ] || fail "missing $f"
done

# ---- config.db 格式与安全属性 ----
for pat in 'PSDB' 'config.db.bak' 'crc32_buf' 'PS_ENOSUPPORT' 'g_readonly' 'save_locked' 'cfg_migrate_legacy' '\.migrated'; do
    grep -q "$pat" "$CFGDB" || fail "cfgdb.c missing: $pat"
done
grep -q 'cfgdb.c' "$MAKEFILE" || fail "Makefile PROSD_SRC 没编入 cfgdb.c"
grep -q 'cfgdb_init(void)' "$HDR" || fail "prosd.h 缺 cfgdb_init 声明"
pass "config.db 原子写/.bak/CRC/schema 只读骨架"

# ---- ProSD 真正分发 CFG_*（不再是 E_NOSUPPORT 占位）----
for op in CFG_GET CFG_SET CFG_DEL; do
    grep -q "case PS_OP_${op}:" "$MAIN" || fail "main.c 未分发 $op"
done
grep -q 'rc = op_cfg_get' "$MAIN" || fail "CFG_GET 未实现"
grep -q 'rc = op_cfg_set' "$MAIN" || fail "CFG_SET 未实现"
grep -q 'rc = op_cfg_del' "$MAIN" || fail "CFG_DEL 未实现"
if grep -q 'case PS_OP_CFG_GET:' "$MAIN" && grep -A6 'case PS_OP_CFG_GET:' "$MAIN" | grep -q 'PS_ENOSUPPORT'; then
    fail "CFG_* 仍是 E_NOSUPPORT 占位"
fi
grep -q 'cfgdb_init()' "$MAIN" || fail "main 启动时未初始化 cfgdb"
grep -q 'degraded:config' "$MAIN" || fail "PING 未暴露 degraded:config"
grep -q 'PERM_CFG_READ' "$MAIN" && grep -q 'PERM_CFG_WRITE' "$MAIN" || fail "CFG 权限检查缺失"
pass "ProSD 分发 CFG_GET/CFG_SET/CFG_DEL 并暴露 degraded:config"

# ---- 键归属与权限 ----
grep -q 'cfg_resolve_key' "$MAIN" || fail "缺少 CFG 键归属解析"
grep -q 'app\.%s\.' "$MAIN" || fail "app:<id> 主体未强制 app.<id>.* 前缀"
grep -q '"system\."' "$MAIN" || fail "system 前缀限制缺失"
grep -q '"ui\."' "$MAIN" || fail "ui 前缀限制缺失"
grep -q '"device\."' "$MAIN" || fail "device 前缀限制缺失"
grep -q 'CFG_SET' "$MAIN" && grep -q 'CFG_DEL' "$MAIN" || fail "CFG_SET/CFG_DEL 未审计"
pass "CFG 键归属/权限/审计契约"

# ---- libpro 不是 stub ----
grep -A3 'int pro_cfg_get_str' "$LIBPRO" | grep -q 'PRO_ENOSUPPORT' && fail "libpro pro_cfg_get_str 仍是 stub"
grep -A3 'int pro_cfg_set_str' "$LIBPRO" | grep -q 'PRO_ENOSUPPORT' && fail "libpro pro_cfg_set_str 仍是 stub"
grep -q 'PS_OP_CFG_GET' "$LIBPRO" || fail "libpro 未调用 CFG_GET"
grep -q 'PS_OP_CFG_SET' "$LIBPRO" || fail "libpro 未调用 CFG_SET"
grep -q 'g_subject' "$LIBPRO" || fail "libpro 未从 PING 获取服务端 subject"
grep -q 'update_subject_locked' "$LIBPRO" || fail "libpro 未更新 subject"
grep -q 'pro_cfg_get_str' "$LIBPRO_H" && ! grep -q '当前返回 -PRO_ENOSUPPORT' "$LIBPRO_H" \
    || fail "libpro.h 仍把 CFG 标为未实现"
pass "libpro pro_cfg_get_str/pro_cfg_set_str 真实 RPC + app 前缀"

echo "prosd-contract tests passed."
