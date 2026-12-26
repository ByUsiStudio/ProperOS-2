/* ProperOS 25.0.0 Mobile · ProSD config.db 单元测试（M2）
 * 覆盖键校验、CRUD、持久化、.bak 恢复、损坏降级与更高 schema 只读。
 */
#define _GNU_SOURCE
#include "../common/properos.h"
#include "../prosd/prosd.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_dir[PATH_MAX_LEN];
static char g_db[PATH_MAX_LEN];
static char g_bak[PATH_MAX_LEN];

static void path_join(char *out, size_t cap, const char *name)
{
    snprintf(out, cap, "%s/%s", g_dir, name);
}

static void write_bytes(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(data, 1, n, f) == n);
    fclose(f);
}

static void test_key_valid(void)
{
    assert(cfgdb_key_valid("ui.theme"));
    assert(cfgdb_key_valid("system.locale"));
    assert(cfgdb_key_valid("device.wifi.mac"));
    assert(cfgdb_key_valid("app.com.evil.theme"));
    assert(!cfgdb_key_valid(NULL));
    assert(!cfgdb_key_valid(""));
    assert(!cfgdb_key_valid("A"));
    assert(!cfgdb_key_valid("1a"));
    assert(!cfgdb_key_valid("a b"));
    assert(!cfgdb_key_valid("a/b"));
    assert(!cfgdb_key_valid("../x"));
    assert(cfgdb_key_valid("ui..theme"));   /* 设计正则允许连续点；只拒绝非法字符/开头 */
    char longkey[80];
    memset(longkey, 'a', sizeof(longkey) - 1);
    longkey[63] = '\0';
    assert(cfgdb_key_valid(longkey));
    longkey[63] = 'a';
    longkey[64] = '\0';
    assert(!cfgdb_key_valid(longkey));
}

static void test_crud_persist(void)
{
    unlink(g_db); unlink(g_bak);
    assert(cfgdb_init() == 0);
    assert(cfgdb_healthy());

    char out[CFG_VAL_MAX];
    assert(cfgdb_get("ui.theme", out, sizeof(out)) == PS_ENOTFOUND);
    assert(cfgdb_set("ui.theme", "dark") == PS_OK);
    assert(cfgdb_set("system.locale", "zh_CN.UTF-8") == PS_OK);
    assert(cfgdb_set("ui.theme", "light") == PS_OK);       /* 覆盖写，旧版进 .bak */
    assert(cfgdb_get("ui.theme", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "light"));
    assert(cfgdb_get("system.locale", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "zh_CN.UTF-8"));
    assert(file_exists(g_bak));

    /* 非法键/过长值/过小输出缓冲 */
    assert(cfgdb_set("../evil", "x") == PS_EINVAL);
    char big[CFG_VAL_MAX + 2];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    assert(cfgdb_set("ui.big", big) == PS_EINVAL);
    assert(cfgdb_set("ui.theme", big) == PS_EINVAL);
    assert(cfgdb_get("ui.theme", out, 3) == PS_EINVAL);
    assert(cfgdb_get("../evil", out, sizeof(out)) == PS_EINVAL);

    /* 重新加载：必须从磁盘读回 */
    assert(cfgdb_init() == 0);
    assert(cfgdb_healthy());
    assert(cfgdb_get("ui.theme", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "light"));
    assert(cfgdb_get("system.locale", out, sizeof(out)) == PS_OK);

    assert(cfgdb_del("ui.theme") == PS_OK);
    assert(cfgdb_get("ui.theme", out, sizeof(out)) == PS_ENOTFOUND);
    assert(cfgdb_del("ui.theme") == PS_ENOTFOUND);
    assert(cfgdb_init() == 0);
    assert(cfgdb_get("ui.theme", out, sizeof(out)) == PS_ENOTFOUND);
    assert(cfgdb_get("system.locale", out, sizeof(out)) == PS_OK);
}

static void test_bak_recovery(void)
{
    unlink(g_db); unlink(g_bak);
    assert(cfgdb_init() == 0);
    assert(cfgdb_set("ui.a", "v1") == PS_OK);
    assert(cfgdb_set("ui.a", "v2") == PS_OK);   /* .bak = v1 */
    assert(cfgdb_set("ui.b", "v3") == PS_OK);   /* .bak = 仅 ui.a=v2 */

    /* 破坏主文件 → 应从 .bak 恢复 */
    write_bytes(g_db, "CORRUPT!", 8);
    assert(cfgdb_init() == 0);
    assert(cfgdb_healthy());
    char out[CFG_VAL_MAX];
    assert(cfgdb_get("ui.a", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "v2"));
    assert(cfgdb_get("ui.b", out, sizeof(out)) == PS_ENOTFOUND);

    /* 恢复后写入必须继续可用 */
    assert(cfgdb_set("ui.b", "v3") == PS_OK);
    assert(cfgdb_init() == 0);
    assert(cfgdb_get("ui.a", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "v2"));
    assert(cfgdb_get("ui.b", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "v3"));
}

static void test_corrupt_both_degraded_then_recover(void)
{
    unlink(g_db); unlink(g_bak);
    assert(cfgdb_init() == 0);
    assert(cfgdb_set("ui.x", "1") == PS_OK);
    assert(cfgdb_set("ui.x", "2") == PS_OK);
    write_bytes(g_db, "BAD", 3);
    write_bytes(g_bak, "BAD!", 4);

    assert(cfgdb_init() < 0);
    assert(!cfgdb_healthy());
    char out[CFG_VAL_MAX];
    assert(cfgdb_get("ui.x", out, sizeof(out)) == PS_ENOTFOUND);

    /* 空配置仍可写：写成功重建 config.db 并清除 degraded */
    assert(cfgdb_set("ui.x", "fresh") == PS_OK);
    assert(cfgdb_healthy());
    assert(cfgdb_get("ui.x", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "fresh"));
    assert(cfgdb_init() == 0);
    assert(cfgdb_get("ui.x", out, sizeof(out)) == PS_OK);
    assert(!strcmp(out, "fresh"));
}

static void test_higher_schema_readonly(void)
{
    unlink(g_db); unlink(g_bak);
    unsigned char hdr[16] = { 'P', 'S', 'D', 'B' };
    uint16_t ver = PROSD_CFG_SCHEMA + 1;
    uint16_t recsz = 268;
    hdr[4] = (unsigned char)ver; hdr[5] = (unsigned char)(ver >> 8);
    hdr[6] = (unsigned char)recsz; hdr[7] = (unsigned char)(recsz >> 8);
    write_bytes(g_db, hdr, sizeof(hdr));

    assert(cfgdb_init() < 0);
    assert(!cfgdb_healthy());
    char out[CFG_VAL_MAX];
    assert(cfgdb_get("ui.x", out, sizeof(out)) != PS_OK);
    /* 只读：任何写/删都返回 EBUSY，且不能把新版本文件改坏 */
    assert(cfgdb_set("ui.x", "y") == PS_EBUSY);
    assert(cfgdb_del("ui.x") == PS_EBUSY);
    struct stat st;
    assert(stat(g_db, &st) == 0);
    assert(st.st_size == 16);
}

int main(void)
{
    char tmpl[] = "/tmp/properos-cfgdb-test-XXXXXX";
    char *d = mkdtemp(tmpl);
    assert(d != NULL);
    snprintf(g_dir, sizeof(g_dir), "%s", d);
    path_join(g_db, sizeof(g_db), "config.db");
    path_join(g_bak, sizeof(g_bak), "config.db.bak");
    setenv("PROSD_STATE_DIR", g_dir, 1);

    test_key_valid();
    test_crud_persist();
    test_bak_recovery();
    test_corrupt_both_degraded_then_recover();
    test_higher_schema_readonly();

    char cmd[PATH_MAX_LEN + 16];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_dir);
    assert(system(cmd) == 0);
    puts("OK cfgdb");
    return 0;
}
