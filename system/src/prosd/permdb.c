/* ProperOS 25.0.0 Mobile · prosd 权限库
 *
 * perm.db 记录 (pkg_id, signer_fp, perm) -> decision/scope/ts。
 * 默认 deny：没有记录就是没有权限。绑 signer_fp 而不是文件哈希，
 * 应用升级后授权不失效，换签名者必须重新授权。
 */
#define _GNU_SOURCE
#include "prosd.h"
#include "../common/properos.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>

#define PERM_MAGIC     "PPDB"
#define PERM_VER       1
#define PERM_RECSZ     170          /* 64+64+32+1+1+8 */
#define PERM_MAX_RECS  4096
#define PERM_HDR_LEN   16

enum { DECISION_DENY = 0, DECISION_ALLOW = 1, DECISION_PENDING = 2 };

typedef struct {
    char     pkg[64];
    char     signer[64];
    char     perm[32];
    uint8_t  decision;
    uint8_t  scope;
    int64_t  ts;
} permrec_t;

static permrec_t *g_recs;
static size_t     g_n;
static size_t     g_cap;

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

static void rec_encode(const permrec_t *r, uint8_t *out)
{
    memset(out, 0, PERM_RECSZ);
    snprintf((char *)out, 64, "%s", r->pkg);
    snprintf((char *)out + 64, 64, "%s", r->signer);
    snprintf((char *)out + 128, 32, "%s", r->perm);
    out[160] = r->decision;
    out[161] = r->scope;
    uint64_t ts = (uint64_t)r->ts;
    for (int i = 0; i < 8; i++) out[162 + i] = (uint8_t)((ts >> (8 * i)) & 0xff);
}

static int rec_decode(const uint8_t *in, permrec_t *r)
{
    memset(r, 0, sizeof(*r));
    memcpy(r->pkg, in, 63);
    memcpy(r->signer, in + 64, 63);
    memcpy(r->perm, in + 128, 31);
    r->decision = in[160];
    r->scope = in[161];
    uint64_t ts = 0;
    for (int i = 7; i >= 0; i--) ts = (ts << 8) | in[162 + i];
    r->ts = (int64_t)ts;

    if (!r->pkg[0] || !r->perm[0]) return -1;
    if (r->decision > DECISION_PENDING) return -1;
    return 0;
}

static void recs_clear(void)
{
    free(g_recs);
    g_recs = NULL;
    g_n = 0;
    g_cap = 0;
}

static int rec_append(const permrec_t *r)
{
    if (g_n == g_cap) {
        size_t cap = g_cap ? g_cap * 2 : 32;
        permrec_t *p = realloc(g_recs, cap * sizeof(*p));
        if (!p) return -1;
        g_recs = p;
        g_cap = cap;
    }
    g_recs[g_n++] = *r;
    return 0;
}

static int load_file(const char *path)
{
    size_t len = 0;
    char *data = read_file(path, &len);
    if (!data) return -1;

    int rc = -1;
    if (len < PERM_HDR_LEN || memcmp(data, PERM_MAGIC, 4) != 0) goto out;
    if (rd16((uint8_t *)data + 4) != PERM_VER) goto out;
    if (rd16((uint8_t *)data + 6) != PERM_RECSZ) goto out;

    uint32_t count = rd32((uint8_t *)data + 8);
    uint32_t crc = rd32((uint8_t *)data + 12);
    if (count > PERM_MAX_RECS) goto out;
    if ((size_t)count * PERM_RECSZ + PERM_HDR_LEN != len) goto out;
    if (crc32_buf((uint8_t *)data + PERM_HDR_LEN, (size_t)count * PERM_RECSZ) != crc) goto out;

    recs_clear();
    for (uint32_t i = 0; i < count; i++) {
        permrec_t r;
        if (rec_decode((uint8_t *)data + PERM_HDR_LEN + i * PERM_RECSZ, &r) < 0) continue;
        if (rec_append(&r) < 0) goto out;
    }
    rc = 0;

out:
    free(data);
    return rc;
}

int permdb_init(void)
{
    if (mkdir_p(PROSD_STATE_DIR, 0755) < 0 && errno != EEXIST) {
        warn("创建 %s 失败: %s", PROSD_STATE_DIR, strerror(errno));
    }
    if (load_file(PROSD_PERM_DB) == 0) return 0;

    char bak[256];
    snprintf(bak, sizeof(bak), "%s.bak", PROSD_PERM_DB);
    if (load_file(bak) == 0) {
        warn("perm.db 校验失败，已从 %s 恢复", bak);
        return 0;
    }
    if (file_exists(PROSD_PERM_DB)) warn("perm.db 不可用，权限库按空处理（全部 deny）");
    recs_clear();
    return 0;
}

static int permdb_save(void)
{
    size_t body = g_n * PERM_RECSZ;
    size_t total = PERM_HDR_LEN + body;
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return -1;

    memcpy(buf, PERM_MAGIC, 4);
    buf[4] = PERM_VER & 0xff;
    buf[5] = (uint8_t)(PERM_VER >> 8);
    buf[6] = PERM_RECSZ & 0xff;
    buf[7] = (uint8_t)(PERM_RECSZ >> 8);
    uint32_t count = (uint32_t)g_n;
    for (int i = 0; i < 4; i++) buf[8 + i] = (uint8_t)((count >> (8 * i)) & 0xff);

    for (size_t i = 0; i < g_n; i++) rec_encode(&g_recs[i], buf + PERM_HDR_LEN + i * PERM_RECSZ);
    uint32_t crc = crc32_buf(buf + PERM_HDR_LEN, body);
    for (int i = 0; i < 4; i++) buf[12 + i] = (uint8_t)((crc >> (8 * i)) & 0xff);

    /* 双副本：先留 .bak，再原子替换主文件 */
    char bak[256];
    snprintf(bak, sizeof(bak), "%s.bak", PROSD_PERM_DB);
    if (file_exists(PROSD_PERM_DB)) {
        unlink(bak);
        if (rename(PROSD_PERM_DB, bak) < 0) dbg("备份 perm.db 失败: %s", strerror(errno));
    }

    int rc = write_file_atomic(PROSD_PERM_DB, (const char *)buf, total);
    free(buf);
    if (rc == 0) chmod(PROSD_PERM_DB, 0600);
    return rc;
}

static permrec_t *find_rec(const char *pkg, const char *perm)
{
    for (size_t i = 0; i < g_n; i++) {
        if (!strcmp(g_recs[i].pkg, pkg) && !strcmp(g_recs[i].perm, perm))
            return &g_recs[i];
    }
    return NULL;
}

int permdb_check(const char *pkg, const char *perm)
{
    if (!pkg || !perm) return 0;
    permrec_t *r = find_rec(pkg, perm);
    return (r && r->decision == DECISION_ALLOW) ? 1 : 0;
}

int permdb_set(const char *pkg, const char *signer, const char *perm,
               int decision, int scope)
{
    if (!pkg || !*pkg || !perm || !*perm) return -1;
    if (strlen(pkg) >= 64 || strlen(perm) >= 32) return -1;
    if (decision < 0 || decision > DECISION_PENDING) return -1;
    if (scope < 0 || scope > 2) return -1;

    permrec_t *r = find_rec(pkg, perm);
    if (!r) {
        permrec_t nr;
        memset(&nr, 0, sizeof(nr));
        snprintf(nr.pkg, sizeof(nr.pkg), "%s", pkg);
        snprintf(nr.signer, sizeof(nr.signer), "%s", signer ? signer : "");
        snprintf(nr.perm, sizeof(nr.perm), "%s", perm);
        if (rec_append(&nr) < 0) return -1;
        r = &g_recs[g_n - 1];
    } else if (signer && *signer) {
        snprintf(r->signer, sizeof(r->signer), "%s", signer);
    }
    r->decision = (uint8_t)decision;
    r->scope = (uint8_t)scope;
    r->ts = (int64_t)time(NULL);
    return permdb_save();
}

int permdb_revoke_all(const char *pkg)
{
    if (!pkg || !*pkg) return -1;
    size_t w = 0;
    for (size_t i = 0; i < g_n; i++) {
        if (!strcmp(g_recs[i].pkg, pkg)) continue;
        g_recs[w++] = g_recs[i];
    }
    if (w == g_n) return 0;      /* 没有记录，不写盘 */
    g_n = w;
    return permdb_save();
}

int permdb_list(const char *pkg, char *out, size_t cap)
{
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (!pkg) return 0;

    size_t used = 0;
    for (size_t i = 0; i < g_n; i++) {
        if (strcmp(g_recs[i].pkg, pkg) || g_recs[i].decision != DECISION_ALLOW) continue;
        int n = snprintf(out + used, cap - used, "%s%s", used ? "," : "", g_recs[i].perm);
        if (n < 0 || (size_t)n >= cap - used) break;
        used += (size_t)n;
    }
    return 0;
}

const char *permdb_signer(const char *pkg)
{
    if (!pkg) return "";
    for (size_t i = 0; i < g_n; i++)
        if (!strcmp(g_recs[i].pkg, pkg)) return g_recs[i].signer;
    return "";
}
