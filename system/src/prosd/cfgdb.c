/* ProperOS 25.0.0 Mobile · prosd 配置库（design-proposal/prosd-libpro.md §5.1）
 *
 * config.db 布局（小端，按字节手工编解码）：
 *   header: "PSDB" | u16 ver | u16 recsz | u32 count | u32 crc32
 *   record: key[64] | u8 type | u8 flags | u16 pad | i64 ival | char sval[192]
 *
 * 约束：
 *   - 单一写者（ProSD）；写前把旧文件改名 .bak，主文件 tmp + fsync + rename；
 *   - 启动时 CRC 失败先读 .bak，再失败才用空配置并标记 degraded=config；
 *   - 读到更高 schema 版本进入只读模式，绝不降级写坏新格式（D20）；
 *   - 键名只允许逻辑键，不接受路径（D16）。
 */
#define _GNU_SOURCE
#include "prosd.h"
#include "../common/properos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>

#define CFG_MAGIC     "PSDB"
#define CFG_HDR_LEN   16
/* 64 + 1 + 1 + 2 + 8 + 192 */
#define CFG_RECSZ     268
#define CFG_MAX_RECS  512
#define CFG_TYPE_STR  1

typedef struct {
    char     key[CFG_KEY_MAX];
    char     val[CFG_VAL_MAX];
    uint8_t  type;
    uint8_t  flags;
} cfgrec_t;

static cfgrec_t g_recs[CFG_MAX_RECS];
static size_t   g_n;
static int      g_healthy = 1;
static int      g_readonly;
static char     g_dir[PATH_MAX_LEN];
static char     g_db[PATH_MAX_LEN];
static char     g_bak[PATH_MAX_LEN];

static uint32_t crc32_buf(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1)));
    }
    return c ^ 0xFFFFFFFFu;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

int cfgdb_key_valid(const char *key)
{
    if (!key || !*key) return 0;
    size_t n = strlen(key);
    if (n >= CFG_KEY_MAX) return 0;
    if (!(key[0] >= 'a' && key[0] <= 'z')) return 0;
    for (const char *p = key; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '.'))
            return 0;
    }
    return 1;
}

static void cfg_paths(void)
{
    if (g_db[0]) return;
    const char *env = getenv("PROSD_STATE_DIR");
    snprintf(g_dir, sizeof(g_dir), "%.*s", (int)sizeof(g_dir) - 32,
             (env && *env) ? env : PROSD_STATE_DIR);
    snprintf(g_db, sizeof(g_db), "%.*s/config.db",
             (int)sizeof(g_db) - 11, g_dir);
    snprintf(g_bak, sizeof(g_bak), "%.*s/config.db.bak",
             (int)sizeof(g_bak) - 15, g_dir);
}

static void rec_encode(const cfgrec_t *r, uint8_t *out)
{
    memset(out, 0, CFG_RECSZ);
    snprintf((char *)out, CFG_KEY_MAX, "%s", r->key);
    out[64] = r->type ? r->type : CFG_TYPE_STR;
    out[65] = r->flags;
    snprintf((char *)out + 76, CFG_VAL_MAX, "%s", r->val);
}

static int rec_decode(const uint8_t *in, cfgrec_t *r)
{
    memset(r, 0, sizeof(*r));
    memcpy(r->key, in, CFG_KEY_MAX - 1);
    r->key[CFG_KEY_MAX - 1] = '\0';
    r->type = in[64];
    r->flags = in[65];
    memcpy(r->val, in + 76, CFG_VAL_MAX - 1);
    r->val[CFG_VAL_MAX - 1] = '\0';
    if (r->type != CFG_TYPE_STR) return -1;
    if (!cfgdb_key_valid(r->key)) return -1;
    return 0;
}

static int rec_find(const char *key)
{
    for (size_t i = 0; i < g_n; i++)
        if (!strcmp(g_recs[i].key, key)) return (int)i;
    return -1;
}

/* 返回 PS_OK / PS_ENOTFOUND（文件不存在）/ PS_ENOSUPPORT（更高 schema）/
 *      PS_EINTERNAL（格式或 CRC 错误）。 */
static int load_file(const char *path)
{
    size_t len = 0;
    char *data = read_file(path, &len);
    if (!data) return PS_ENOTFOUND;

    int rc = PS_EINTERNAL;
    if (len < CFG_HDR_LEN || memcmp(data, CFG_MAGIC, 4) != 0) goto out;
    uint16_t ver = rd16((uint8_t *)data + 4);
    uint16_t recsz = rd16((uint8_t *)data + 6);
    if (recsz != CFG_RECSZ) goto out;
    if (ver > PROSD_CFG_SCHEMA) { rc = PS_ENOSUPPORT; goto out; }
    if (ver != PROSD_CFG_SCHEMA) goto out;

    uint32_t count = rd32((uint8_t *)data + 8);
    uint32_t crc = rd32((uint8_t *)data + 12);
    if (count > CFG_MAX_RECS) goto out;
    if (len != CFG_HDR_LEN + (size_t)count * CFG_RECSZ) goto out;
    const uint8_t *recs = (const uint8_t *)data + CFG_HDR_LEN;
    if (crc32_buf(recs, (size_t)count * CFG_RECSZ) != crc) goto out;

    g_n = 0;
    for (uint32_t i = 0; i < count; i++) {
        cfgrec_t r;
        if (rec_decode(recs + (size_t)i * CFG_RECSZ, &r) < 0) goto out;
        if (rec_find(r.key) >= 0) goto out;         /* 重复键视为损坏 */
        g_recs[g_n++] = r;
    }
    rc = PS_OK;
out:
    free(data);
    return rc;
}

/* 返回堆缓冲（调用方 free）与长度；不改变磁盘。 */
static char *cfg_build(size_t *outlen)
{
    size_t len = CFG_HDR_LEN + g_n * CFG_RECSZ;
    char *buf = xcalloc(1, len);
    memcpy(buf, CFG_MAGIC, 4);
    wr16((uint8_t *)buf + 4, PROSD_CFG_SCHEMA);
    wr16((uint8_t *)buf + 6, CFG_RECSZ);
    wr32((uint8_t *)buf + 8, (uint32_t)g_n);
    uint8_t *recs = (uint8_t *)buf + CFG_HDR_LEN;
    for (size_t i = 0; i < g_n; i++)
        rec_encode(&g_recs[i], recs + i * CFG_RECSZ);
    wr32((uint8_t *)buf + 12, crc32_buf(recs, g_n * CFG_RECSZ));
    if (outlen) *outlen = len;
    return buf;
}

/* backup_old=1：写前把当前主文件改名为 .bak（正常写入路径）。
 * backup_old=0：从 .bak 恢复时直接重写主文件，保住唯一的好备份。 */
static int save_locked(int backup_old)
{
    if (g_readonly) return PS_EBUSY;
    size_t len = 0;
    char *buf = cfg_build(&len);
    int rc = PS_OK;

    if (backup_old && file_exists(g_db)) {
        if (rename(g_db, g_bak) < 0)
            warn("配置库旧版本备份失败: %s", strerror(errno));
    }
    if (write_file_atomic(g_db, buf, len) < 0) {
        err("写入 %s 失败: %s", g_db, strerror(errno));
        if (backup_old && !file_exists(g_db) && file_exists(g_bak))
            rename(g_bak, g_db);
        rc = PS_EINTERNAL;
    } else {
        g_healthy = 1;
    }
    free(buf);
    return rc;
}

/* 一次性迁移旧 /data/home/.config/properos/system.conf（§5.1）。 */
static void cfg_migrate_legacy(void)
{
    static const char *oldpath = "/data/home/.config/properos/system.conf";
    if (!file_exists(oldpath)) return;
    size_t len = 0;
    char *data = read_file(oldpath, &len);
    if (!data) return;

    int changed = 0;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(s);
        char *v = trim(eq + 1);
        /* brightness / volume 已是 SYS_* 真值，不导入 CFG（D25） */
        if (!strcmp(k, "brightness") || !strcmp(k, "volume")) continue;

        char key[CFG_KEY_MAX + 8];
        if (!strncmp(k, "ui.", 3) || !strncmp(k, "system.", 7) ||
            !strncmp(k, "device.", 7) || !strncmp(k, "app.", 4))
            snprintf(key, sizeof(key), "%.*s", CFG_KEY_MAX - 1, k);
        else
            snprintf(key, sizeof(key), "ui.%.*s", CFG_KEY_MAX - 4, k);
        if (!cfgdb_key_valid(key)) continue;
        if (rec_find(key) >= 0) continue;
        if (strlen(v) >= CFG_VAL_MAX) continue;
        if (g_n >= CFG_MAX_RECS) break;

        memset(&g_recs[g_n], 0, sizeof(g_recs[g_n]));
        snprintf(g_recs[g_n].key, sizeof(g_recs[g_n].key), "%.*s",
                 (int)sizeof(g_recs[g_n].key) - 1, key);
        snprintf(g_recs[g_n].val, sizeof(g_recs[g_n].val), "%s", v);
        g_recs[g_n].type = CFG_TYPE_STR;
        g_n++;
        changed = 1;
    }
    free(data);

    if (changed) {
        if (save_locked(file_exists(g_db) ? 1 : 0) != PS_OK)
            warn("旧 system.conf 迁移保存失败");
        else
            info("已从旧 system.conf 迁移 %zu 项配置到 config.db", g_n);
    }
    char migrated[PATH_MAX_LEN];
    snprintf(migrated, sizeof(migrated), "%s.migrated", oldpath);
    if (rename(oldpath, migrated) < 0)
        warn("无法标记旧 system.conf 已迁移: %s", strerror(errno));
}

int cfgdb_init(void)
{
    cfg_paths();
    g_n = 0;
    g_healthy = 1;
    g_readonly = 0;

    if (mkdir_p(g_dir, 0755) < 0 && !dir_exists(g_dir)) {
        warn("无法创建配置目录 %s: %s", g_dir, strerror(errno));
        g_healthy = 0;
        return -1;
    }

    int rc = load_file(g_db);
    if (rc == PS_ENOSUPPORT) {
        g_readonly = 1;
        g_healthy = 0;
        g_n = 0;
        warn("config.db schema 高于本版本支持（%d），进入只读模式", PROSD_CFG_SCHEMA);
        return -1;
    }
    if (rc != PS_OK) {
        int main_rc = rc;
        rc = load_file(g_bak);
        if (rc == PS_ENOSUPPORT) {
            g_readonly = 1;
            g_healthy = 0;
            g_n = 0;
            warn("config.db.bak schema 更高，进入只读模式");
            return -1;
        }
        if (rc == PS_OK) {
            info("config.db 损坏，已从 config.db.bak 恢复");
            g_healthy = 1;
            if (save_locked(0) != PS_OK) g_healthy = 0;
        } else if (main_rc == PS_ENOTFOUND && rc == PS_ENOTFOUND) {
            g_n = 0;                 /* 首次运行：还没有配置库 */
            g_healthy = 1;
        } else {
            g_n = 0;
            g_healthy = 0;
            warn("config.db 与备份均损坏，使用空配置（degraded=config）");
            audit_write("system", "CFG_INIT", "corrupt", PS_EINTERNAL);
        }
    }

    if (!g_readonly) cfg_migrate_legacy();
    return g_healthy ? 0 : -1;
}

int cfgdb_healthy(void)
{
    return g_healthy;
}

int cfgdb_get(const char *key, char *out, size_t cap)
{
    if (!cfgdb_key_valid(key) || !out || cap == 0) return PS_EINVAL;
    int i = rec_find(key);
    if (i < 0) return PS_ENOTFOUND;
    size_t n = strlen(g_recs[i].val);
    if (n >= cap) return PS_EINVAL;
    memcpy(out, g_recs[i].val, n + 1);
    return PS_OK;
}

int cfgdb_set(const char *key, const char *val)
{
    if (!cfgdb_key_valid(key) || !val) return PS_EINVAL;
    if (strlen(val) >= CFG_VAL_MAX) return PS_EINVAL;
    if (g_readonly) return PS_EBUSY;

    int i = rec_find(key);
    int existed = i >= 0;
    char oldval[CFG_VAL_MAX] = "";
    size_t oldn = g_n;
    if (existed) snprintf(oldval, sizeof(oldval), "%s", g_recs[i].val);

    if (!existed) {
        if (g_n >= CFG_MAX_RECS) return PS_EBUSY;
        i = (int)g_n++;
        memset(&g_recs[i], 0, sizeof(g_recs[i]));
        snprintf(g_recs[i].key, sizeof(g_recs[i].key), "%s", key);
    }
    g_recs[i].type = CFG_TYPE_STR;
    snprintf(g_recs[i].val, sizeof(g_recs[i].val), "%s", val);

    int rc = save_locked(1);
    if (rc != PS_OK) {
        if (existed) snprintf(g_recs[i].val, sizeof(g_recs[i].val), "%s", oldval);
        else { memset(&g_recs[i], 0, sizeof(g_recs[i])); g_n = oldn; }
    }
    return rc;
}

int cfgdb_del(const char *key)
{
    if (!cfgdb_key_valid(key)) return PS_EINVAL;
    if (g_readonly) return PS_EBUSY;
    int i = rec_find(key);
    if (i < 0) return PS_ENOTFOUND;
    if ((size_t)i + 1 < g_n)
        memmove(&g_recs[i], &g_recs[i + 1], (g_n - (size_t)i - 1) * sizeof(g_recs[0]));
    g_n--;
    return save_locked(1);
}
