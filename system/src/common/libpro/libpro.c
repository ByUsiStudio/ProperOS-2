/* libpro.c — ProSD 客户端库
 *
 * 单一 ctl 连接 + 互斥保护，供多线程调用；500ms 读缓存，写后立即失效。
 * 连不上 ProSD 时进入只读降级：读返回 -PRO_ENOSUPPORT，
 * 写一律 -PRO_ENOSUPPORT（绝不假装成功），由应用切只读界面。
 */
#define _GNU_SOURCE
#include "libpro.h"
#include "../../prosd/prosd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>

#define PRO_CACHE_MS 500
#define PRO_IO_TIMEOUT_S 3

static int      g_fd = -1;
static int      g_degraded = 1;
static uint32_t g_seq;
static char     g_hint[96];
static char     g_subject[96];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static struct {
    int     valid;
    int     val;
    int64_t ts;
} g_cache[PRO_MODEL_ID + 1];

static int64_t mono_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void cache_clear(void)
{
    memset(g_cache, 0, sizeof(g_cache));
}

static void io_fail(void)
{
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    g_degraded = 1;
    cache_clear();
}

static int connect_locked(void)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", PROSD_CTL_SOCK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    struct timeval tv = { PRO_IO_TIMEOUT_S, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    g_fd = fd;
    return 0;
}

static int write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

static int read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n > 0) { off += (size_t)n; continue; }
        if (n == 0) return -1;
        if (errno == EINTR) continue;
        return -1;
    }
    return 0;
}

/* 调用方必须持有 g_lock。返回 0 表示拿到了响应（status 里是业务状态），
 * 负数表示通信层失败。 */
static int rpc_locked(uint16_t op, const ps_wr *args, ps_args *out, uint16_t *status)
{
    if (g_fd < 0 && connect_locked() < 0) return -PRO_ENOSUPPORT;

    uint32_t seq = ++g_seq;
    size_t alen = args ? args->len : 0;
    size_t plen = 3 + alen;
    if (plen > PS_MAX_PAYLOAD) return -PRO_EINVAL;

    uint8_t *payload = (uint8_t *)malloc(plen);
    if (!payload) return -PRO_EINTERNAL;
    payload[0] = (uint8_t)(op & 0xff);
    payload[1] = (uint8_t)(op >> 8);
    payload[2] = args ? (uint8_t)args->nargs : 0;
    if (alen) memcpy(payload + 3, args->buf, alen);

    /* 头与 payload 分两次写：避免为了拼整帧再复制一份 64 KiB */
    uint8_t hdr[PS_HDR_LEN];
    hdr[0] = (uint8_t)(PS_MAGIC & 0xff);
    hdr[1] = (uint8_t)(PS_MAGIC >> 8);
    hdr[2] = PS_VER;
    hdr[3] = PS_REQ;
    hdr[4] = 0; hdr[5] = 0;
    hdr[6] = (uint8_t)(plen & 0xff);
    hdr[7] = (uint8_t)((plen >> 8) & 0xff);
    hdr[8] = (uint8_t)((plen >> 16) & 0xff);
    hdr[9] = (uint8_t)((plen >> 24) & 0xff);
    hdr[10] = (uint8_t)(seq & 0xff);
    hdr[11] = (uint8_t)((seq >> 8) & 0xff);
    hdr[12] = (uint8_t)((seq >> 16) & 0xff);
    hdr[13] = (uint8_t)((seq >> 24) & 0xff);

    if (write_full(g_fd, hdr, sizeof(hdr)) < 0 || write_full(g_fd, payload, plen) < 0) {
        free(payload);
        io_fail();
        return -PRO_ENOSUPPORT;
    }
    free(payload);

    if (read_full(g_fd, hdr, sizeof(hdr)) < 0) { io_fail(); return -PRO_ENOSUPPORT; }

    if (rd16(hdr) != PS_MAGIC || hdr[2] != PS_VER || hdr[3] != PS_RESP) {
        io_fail();
        return -PRO_EINTERNAL;
    }
    uint32_t rlen = rd32(hdr + 6);
    uint32_t rseq = rd32(hdr + 10);
    if (rlen == 0 || rlen > PS_MAX_PAYLOAD || rseq != seq) {
        io_fail();
        return -PRO_EINTERNAL;
    }

    uint8_t *rbuf = (uint8_t *)malloc(rlen);
    if (!rbuf) { io_fail(); return -PRO_EINTERNAL; }
    if (read_full(g_fd, rbuf, rlen) < 0) {
        free(rbuf);
        io_fail();
        return -PRO_ENOSUPPORT;
    }

    uint16_t st = 0;
    int rc = ps_req_parse(rbuf, rlen, &st, out);
    free(rbuf);
    if (rc != PS_OK) { io_fail(); return -PRO_EINTERNAL; }

    if (status) *status = st;
    return 0;
}

/* PING 响应的第 4 个参数就是服务端判定的主体（subject）。绝不信任
 * app_id_hint；libpro 只拿它来决定 CFG 键是否自动补 app.<id>. 前缀。 */
static void update_subject_locked(const ps_args *resp)
{
    char s[96];
    if (ps_arg_str(resp, 3, s, sizeof(s)) == PS_OK)
        snprintf(g_subject, sizeof(g_subject), "%s", s);
}

int pro_init(const char *app_id_hint)
{
    pthread_mutex_lock(&g_lock);

    if (app_id_hint) snprintf(g_hint, sizeof(g_hint), "%s", app_id_hint);
    else {
        const char *env = getenv("PROPEROS_APP_ID");
        if (env) snprintf(g_hint, sizeof(g_hint), "%s", env);
    }

    if (g_fd >= 0) {
        int d = g_degraded;
        pthread_mutex_unlock(&g_lock);
        return d;
    }

    if (connect_locked() < 0) {
        g_degraded = 1;
        pthread_mutex_unlock(&g_lock);
        /* 只提示一次，不阻塞启动，也不循环重试 */
        fprintf(stderr, "libpro(%s): ProSD 不可用，进入只读降级\n",
                g_hint[0] ? g_hint : "-");
        return 1;
    }

    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_PING, NULL, &resp, &st);
    if (rc < 0 || st != PS_OK) {
        io_fail();
        pthread_mutex_unlock(&g_lock);
        return 1;
    }
    update_subject_locked(&resp);

    g_degraded = 0;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

void pro_fini(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    g_degraded = 1;
    cache_clear();
    pthread_mutex_unlock(&g_lock);
}

int pro_available(void)
{
    int ok;
    pthread_mutex_lock(&g_lock);
    ok = g_fd >= 0;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

int pro_ping(uint32_t *caps)
{
    pthread_mutex_lock(&g_lock);
    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_PING, NULL, &resp, &st);
    if (rc == 0 && st == PS_OK) {
        g_degraded = 0;
        update_subject_locked(&resp);
    }
    if (rc == 0 && st == PS_OK && caps) {
        int64_t v = 0;
        if (ps_arg_i64(&resp, 1, &v) == PS_OK) *caps = (uint32_t)v;
    }
    pthread_mutex_unlock(&g_lock);
    if (rc < 0) return rc;
    return st == PS_OK ? 0 : -(int)st;
}

int pro_get_int(pro_key k, int *out)
{
    if (!out || (int)k < PRO_BRIGHTNESS || (int)k > PRO_MODEL_ID) return -PRO_EINVAL;

    pthread_mutex_lock(&g_lock);

    int64_t now = mono_ms();
    if (g_cache[k].valid && now - g_cache[k].ts <= PRO_CACHE_MS) {
        *out = g_cache[k].val;
        pthread_mutex_unlock(&g_lock);
        return 0;
    }

    ps_wr args;
    ps_wr_init(&args, 0);
    ps_wr_i64(&args, (int64_t)k);

    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_SYS_GET, &args, &resp, &st);
    if (rc < 0) { pthread_mutex_unlock(&g_lock); return rc; }
    if (st != PS_OK) { pthread_mutex_unlock(&g_lock); return -(int)st; }

    int64_t val = 0;
    if (ps_arg_i64(&resp, 1, &val) != PS_OK) {
        pthread_mutex_unlock(&g_lock);
        return -PRO_EINTERNAL;
    }

    g_cache[k].valid = 1;
    g_cache[k].val = (int)val;
    g_cache[k].ts = now;
    *out = (int)val;

    pthread_mutex_unlock(&g_lock);
    return 0;
}

int pro_set_int(pro_key k, int v)
{
    if ((int)k < PRO_BRIGHTNESS || (int)k > PRO_MODEL_ID) return -PRO_EINVAL;

    pthread_mutex_lock(&g_lock);

    ps_wr args;
    ps_wr_init(&args, 0);
    ps_wr_i64(&args, (int64_t)k);
    ps_wr_i64(&args, (int64_t)v);

    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_SYS_SET, &args, &resp, &st);
    if (rc < 0) { pthread_mutex_unlock(&g_lock); return rc; }
    if (st != PS_OK) { pthread_mutex_unlock(&g_lock); return -(int)st; }

    /* 写后立即失效：下一次 pro_get_int 必须拿到新值 */
    g_cache[k].valid = 1;
    g_cache[k].val = v;
    g_cache[k].ts = mono_ms();

    pthread_mutex_unlock(&g_lock);
    return 0;
}

int pro_get_many(uint64_t mask, int *vals)
{
    if (!vals || !mask) return -PRO_EINVAL;

    for (int i = 0; i <= PRO_MODEL_ID; i++) vals[i] = -1;

    pthread_mutex_lock(&g_lock);

    ps_wr args;
    ps_wr_init(&args, 0);
    ps_wr_mask(&args, mask);

    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_SYS_GET_MANY, &args, &resp, &st);
    if (rc < 0) { pthread_mutex_unlock(&g_lock); return rc; }
    if (st != PS_OK) { pthread_mutex_unlock(&g_lock); return -(int)st; }

    for (int i = 0; i + 1 < resp.n; i += 2) {
        int64_t key = 0, val = 0;
        if (ps_arg_i64(&resp, i, &key) != PS_OK) continue;
        if (ps_arg_i64(&resp, i + 1, &val) != PS_OK) continue;
        if (key < PRO_BRIGHTNESS || key > PRO_MODEL_ID) continue;
        vals[key] = (int)val;
        g_cache[key].valid = 1;
        g_cache[key].val = (int)val;
        g_cache[key].ts = mono_ms();
    }

    pthread_mutex_unlock(&g_lock);
    return 0;
}

/* ---------------- 配置（M2） ---------------- */

/* caller 必须持有 g_lock。app:<id> 主体自动补 app.<id>. 前缀（§4.2）；
 * system/owner 不加前缀。 */
static int cfg_full_key_locked(const char *key, char *out, size_t cap)
{
    if (!key || !*key || !out || cap == 0) return -PRO_EINVAL;
    if (!strncmp(g_subject, "app:", 4)) {
        char prefix[96];
        snprintf(prefix, sizeof(prefix), "app.%s.", g_subject + 4);
        if (!strncmp(key, prefix, strlen(prefix)))
            snprintf(out, cap, "%s", key);
        else
            snprintf(out, cap, "%s%s", prefix, key);
    } else {
        snprintf(out, cap, "%s", key);
    }
    return 0;
}

int pro_cfg_get_str(const char *key, char *buf, size_t n)
{
    if (!key || !*key || !buf || n == 0) return -PRO_EINVAL;

    pthread_mutex_lock(&g_lock);
    char full[CFG_KEY_MAX + 96];
    if (cfg_full_key_locked(key, full, sizeof(full)) < 0) {
        pthread_mutex_unlock(&g_lock);
        return -PRO_EINVAL;
    }

    ps_wr args;
    ps_wr_init(&args, 0);
    ps_wr_str(&args, full);

    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_CFG_GET, &args, &resp, &st);
    if (rc < 0) { pthread_mutex_unlock(&g_lock); return rc; }
    if (st != PS_OK) { pthread_mutex_unlock(&g_lock); return -(int)st; }

    char tmp[CFG_VAL_MAX];
    if (ps_arg_str(&resp, 0, tmp, sizeof(tmp)) != PS_OK) {
        pthread_mutex_unlock(&g_lock);
        return -PRO_EINTERNAL;
    }
    if (strlen(tmp) >= n) {
        pthread_mutex_unlock(&g_lock);
        return -PRO_EINVAL;
    }
    strcpy(buf, tmp);
    pthread_mutex_unlock(&g_lock);
    return 0;
}

int pro_cfg_set_str(const char *key, const char *val)
{
    if (!key || !*key || !val) return -PRO_EINVAL;

    pthread_mutex_lock(&g_lock);
    char full[CFG_KEY_MAX + 96];
    if (cfg_full_key_locked(key, full, sizeof(full)) < 0) {
        pthread_mutex_unlock(&g_lock);
        return -PRO_EINVAL;
    }

    ps_wr args;
    ps_wr_init(&args, 0);
    ps_wr_str(&args, full);
    ps_wr_str(&args, val);

    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_CFG_SET, &args, &resp, &st);
    pthread_mutex_unlock(&g_lock);
    if (rc < 0) return rc;
    return st == PS_OK ? 0 : -(int)st;
}

/* ---------------- 后续里程碑 ---------------- */

int pro_subscribe(uint64_t mask, pro_ev_cb cb, void *ud)
{
    (void)mask; (void)cb; (void)ud;
    return -PRO_ENOSUPPORT;      /* M2 */
}

int pro_poll(int timeout_ms)
{
    (void)timeout_ms;
    return 0;                    /* M2 之前没有事件源，直接返回 */
}

int pro_perm_check(const char *perm)
{
    if (!perm || !*perm) return -1;

    pthread_mutex_lock(&g_lock);
    ps_wr args;
    ps_wr_init(&args, 0);
    ps_wr_str(&args, perm);

    ps_args resp;
    uint16_t st = 0;
    int rc = rpc_locked(PS_OP_PERM_CHECK, &args, &resp, &st);
    int result = -1;
    if (rc == 0 && st == PS_OK) {
        int64_t v = 0;
        if (ps_arg_i64(&resp, 0, &v) == PS_OK) result = (int)v;
    }
    pthread_mutex_unlock(&g_lock);
    return result;
}

int pro_perm_request(const char *perm, int *granted)
{
    (void)perm; (void)granted;
    return -PRO_ENOSUPPORT;      /* M3 */
}

int pro_phone_dial(const char *number)
{
    (void)number;
    return -PRO_ENOSUPPORT;      /* M3 */
}

void pro_log(int level, const char *fmt, ...)
{
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    /* trylock 失败即丢：日志永远不能阻塞调用方 */
    if (pthread_mutex_trylock(&g_lock) == 0) {
        ps_wr args;
        ps_wr_init(&args, 0);
        ps_wr_i64(&args, (int64_t)level);
        ps_wr_str(&args, msg);

        ps_args resp;
        uint16_t st = 0;
        int rc = rpc_locked(PS_OP_LOG_WRITE, &args, &resp, &st);
        if (rc < 0 || st != PS_OK) fprintf(stderr, "libpro: %s\n", msg);
        pthread_mutex_unlock(&g_lock);
    } else {
        fprintf(stderr, "libpro: %s\n", msg);
    }
}
