/* ProperOS 25.0.0 Mobile · prosd 主服务
 *
 * M1：帧协议 + epoll 单线程事件循环 + SYS_PING / SYS_GET / SYS_SET /
 *     SYS_GET_MANY + 逐消息凭据与主体判定 + 默认 deny 的权限校验 + REGISTER。
 * M2：CFG_GET / CFG_SET / CFG_DEL + config.db（原子写、.bak、CRC、schema 只读）
 *     + 旧 system.conf 一次性迁移；EV_* / LOG_WRITE / PERM_REQUEST / PHONE_DIAL
 *     在后续里程碑补齐，当前一律返回 E_NOSUPPORT（不假装成功）。
 *
 * 安全要点：
 *   - socket 0666，但每条消息取 SCM_CREDENTIALS，主体按沙箱根 inode 判定
 *   - REGISTER 已随自研应用运行时 papp 移除，调用回 E_NOSUPPORT
 *   - 协议层不存在「执行命令」opcode；外部命令固定 argv，不经过 shell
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
#include <signal.h>
#include <time.h>
#include <ctype.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/epoll.h>
#include <sys/stat.h>

#define MAX_CONNS        64
#define PS_OUT_INIT      16384
#define PS_OUT_MAX       (256 * 1024)
#define PS_IDLE_MS       30000
#define PS_IDENT_TTL_MS  5000
#define PS_MAX_REG       64
#define PS_MAX_IDENT     128
#define PS_MAX_BUCKETS   64
#define PS_RATE_PER_SEC  100
#define PS_RATE_BURST    200

#define PS_DEFER         (-100)

/* ---------------- 连接 ---------------- */

typedef struct {
    int      used;
    int      fd;
    uint32_t gen;
    uint8_t  in[PS_HDR_LEN + PS_MAX_PAYLOAD];
    size_t   in_len;
    uint8_t *out;
    size_t   out_len;
    size_t   out_off;
    size_t   out_cap;
    int      epoll_out;
    int      pending;              /* 有异步任务占用，期间不再处理新请求 */
    int64_t  last_active;
} conn_t;

static conn_t g_conns[MAX_CONNS];
static int    g_epfd = -1;
static int    g_lfd = -1;
static int    g_self_bound;
static uint32_t g_gen_counter;
static volatile sig_atomic_t g_stop;

typedef struct {
    pid_t pid;
    uid_t uid;
    gid_t gid;
} ps_cred;

/* ---------------- 主体识别 ---------------- */

typedef struct {
    int      used;
    pid_t    pid;
    uid_t    uid;
    unsigned long long start;
    int64_t  expire;
    char     subject[96];
} ident_t;

typedef struct {
    int      used;
    char     app_id[96];
    uint64_t dev;
    uint64_t ino;
    pid_t    pid;
    unsigned long long start;
} appreg_t;

static ident_t  g_ident[PS_MAX_IDENT];
/* 沙箱应用注册表：自研应用运行时 papp 移除后没有进程再往里注册，表永远为空，
 * 于是 resolve_subject() 一律按 uid/exe 解析主体。保留结构与 PS_OP_REGISTER
 * 的 opcode 只为兼容旧客户端的二进制协议（调用会回 PS_ENOSUPPORT）。 */
static appreg_t g_reg[PS_MAX_REG];

/* ---------------- 令牌桶 ---------------- */

typedef struct {
    int      used;
    char     subject[96];
    int64_t  last;
    int64_t  milli[256];   /* 每 opcode 低 8 位一个桶，单位千分之一令牌 */
} bucket_t;

static bucket_t g_buckets[PS_MAX_BUCKETS];
static int      g_bucket_n;

/* ---------------- 音量缓存 ---------------- */

static int      g_vol_valid;
static int64_t  g_vol_val;
static int64_t  g_vol_ts;

/* ---------------- 前置声明 ---------------- */

static void conn_close(conn_t *c);
static void conn_reply(conn_t *c, uint32_t seq, ps_wr *w);
static conn_t *conn_by_slot(int slot, uint32_t gen);

/* ---------------- 小工具 ---------------- */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static unsigned long long proc_starttime(pid_t pid)
{
    char path[64], buf[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';

    /* comm 字段里可能有空格与括号，必须从最后一个 ')' 之后开始数 */
    char *p = strrchr(buf, ')');
    if (!p) return 0;
    p++;
    for (int i = 0; i < 20; i++) {
        while (*p == ' ') p++;
        if (!*p) return 0;
        char *tok = p;
        while (*p && *p != ' ') p++;
        if (i == 19) return strtoull(tok, NULL, 10);
    }
    return 0;
}

static int valid_app_id(const char *id)
{
    if (!id || !*id) return 0;
    size_t n = strlen(id);
    if (n > 96 || id[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-')) return 0;
    }
    return strstr(id, "..") == NULL;
}

/* ---------------- 连接收发 ---------------- */

static int out_reserve(conn_t *c, size_t need)
{
    if (c->out_off > 0) {
        memmove(c->out, c->out + c->out_off, c->out_len - c->out_off);
        c->out_len -= c->out_off;
        c->out_off = 0;
    }
    if (c->out_len + need <= c->out_cap) return 0;

    size_t cap = c->out_cap ? c->out_cap : PS_OUT_INIT;
    while (cap < c->out_len + need) cap *= 2;
    if (cap > PS_OUT_MAX) {
        /* 慢客户端：输出缓冲超限直接断开，避免拖死事件循环 */
        return -1;
    }
    uint8_t *p = realloc(c->out, cap);
    if (!p) return -1;
    c->out = p;
    c->out_cap = cap;
    return 0;
}

static void set_epoll_out(conn_t *c, int want)
{
    if (c->epoll_out == want) return;
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | (want ? EPOLLOUT : 0);
    ev.data.fd = c->fd;
    if (epoll_ctl(g_epfd, EPOLL_CTL_MOD, c->fd, &ev) == 0) c->epoll_out = want;
}

static void conn_flush(conn_t *c)
{
    while (c->out_off < c->out_len) {
        ssize_t n = send(c->fd, c->out + c->out_off, c->out_len - c->out_off,
                         MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) { c->out_off += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            set_epoll_out(c, 1);
            return;
        }
        conn_close(c);
        return;
    }
    /* 全部写完：回收缓冲并撤掉 EPOLLOUT */
    c->out_off = 0;
    c->out_len = 0;
    set_epoll_out(c, 0);
}

static void conn_send(conn_t *c, uint8_t type, uint32_t seq, const uint8_t *payload, size_t len)
{
    size_t need = PS_HDR_LEN + len;
    if (out_reserve(c, need) < 0) {
        warn("连接 %d 输出缓冲超限，断开", c->fd);
        conn_close(c);
        return;
    }

    uint8_t *p = c->out + c->out_len;
    p[0] = PS_MAGIC & 0xff;
    p[1] = (uint8_t)(PS_MAGIC >> 8);
    p[2] = PS_VER;
    p[3] = type;
    p[4] = 0; p[5] = 0;
    size_t vlen = len;
    p[6] = (uint8_t)(vlen & 0xff);
    p[7] = (uint8_t)((vlen >> 8) & 0xff);
    p[8] = (uint8_t)((vlen >> 16) & 0xff);
    p[9] = (uint8_t)((vlen >> 24) & 0xff);
    p[10] = (uint8_t)(seq & 0xff);
    p[11] = (uint8_t)((seq >> 8) & 0xff);
    p[12] = (uint8_t)((seq >> 16) & 0xff);
    p[13] = (uint8_t)((seq >> 24) & 0xff);
    if (len) memcpy(p + PS_HDR_LEN, payload, len);
    c->out_len += need;

    conn_flush(c);
}

static void conn_reply(conn_t *c, uint32_t seq, ps_wr *w)
{
    if (!c || !c->used) return;
    uint8_t payload[PS_MAX_PAYLOAD];
    size_t n = ps_wr_serialize(w, payload, sizeof(payload));
    if (n == 0) {
        /* 响应构造溢出：回一个空 E_INTERNAL，绝不下发半截 payload */
        ps_wr bad;
        ps_wr_init(&bad, PS_EINTERNAL);
        n = ps_wr_serialize(&bad, payload, sizeof(payload));
        if (n == 0) return;
    }
    conn_send(c, PS_RESP, seq, payload, n);
}

static void conn_close(conn_t *c)
{
    if (!c || !c->used) return;
    epoll_ctl(g_epfd, EPOLL_CTL_DEL, c->fd, NULL);
    close(c->fd);
    free(c->out);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static conn_t *conn_by_slot(int slot, uint32_t gen)
{
    if (slot < 0 || slot >= MAX_CONNS) return NULL;
    conn_t *c = &g_conns[slot];
    if (!c->used || c->gen != gen) return NULL;
    return c;
}

static int conn_slot(const conn_t *c)
{
    return (int)(c - g_conns);
}

/* ---------------- 权限 ---------------- */

static int subject_allowed(const char *subject, const char *perm)
{
    if (!subject || !perm) return 0;
    if (!strcmp(subject, "system") || !strcmp(subject, "owner")) return 1;
    if (!strncmp(subject, "app:", 4)) return permdb_check(subject + 4, perm);
    return 0;
}

/* ---------------- 令牌桶限流 ---------------- */

static int rate_allow(const char *subject, uint16_t opcode)
{
    int64_t now = ps_now_ms();
    bucket_t *b = NULL;

    for (int i = 0; i < g_bucket_n; i++) {
        if (g_buckets[i].used && !strcmp(g_buckets[i].subject, subject)) { b = &g_buckets[i]; break; }
    }
    if (!b) {
        if (g_bucket_n < PS_MAX_BUCKETS) {
            b = &g_buckets[g_bucket_n++];
            memset(b, 0, sizeof(*b));
            b->used = 1;
            snprintf(b->subject, sizeof(b->subject), "%s", subject);
            b->last = now;
            int idx_all = (int)(opcode & 0xff);
            b->milli[idx_all] = (int64_t)PS_RATE_BURST * 1000;
        } else {
            /* 桶满：复用最旧的一个；宁可误伤也不能让限流表无限增长 */
            b = &g_buckets[0];
            memset(b, 0, sizeof(*b));
            b->used = 1;
            snprintf(b->subject, sizeof(b->subject), "%s", subject);
            b->last = now;
            int idx_all = (int)(opcode & 0xff);
            b->milli[idx_all] = (int64_t)PS_RATE_BURST * 1000;
        }
    }

    int idx = (int)(opcode & 0xff);
    int64_t dt = now - b->last;
    if (dt < 0) dt = 0;
    if (dt > 0) {
        int64_t add = dt * PS_RATE_PER_SEC;         /* 每毫秒 100 个千分之一令牌 */
        int64_t cap = (int64_t)PS_RATE_BURST * 1000;
        for (int i = 0; i < 256; i++) {
            if (b->milli[i] < cap) {
                b->milli[i] += add;
                if (b->milli[i] > cap) b->milli[i] = cap;
            }
        }
        b->last = now;
    }
    if (b->milli[idx] < 1000) return 0;
    b->milli[idx] -= 1000;
    return 1;
}

/* ---------------- 主体解析 ---------------- */

static void reg_prune(void)
{
    for (int i = 0; i < PS_MAX_REG; i++) {
        appreg_t *r = &g_reg[i];
        if (!r->used) continue;
        if (r->pid <= 0) { r->used = 0; continue; }
        unsigned long long st = proc_starttime(r->pid);
        if (st == 0 || st != r->start) {
            /* papp 退出或 pid 被复用：注册表必须同步失效 */
            r->used = 0;
        }
    }
}

static int reg_match(pid_t pid, uint64_t dev, uint64_t ino, char *app_id, size_t cap)
{
    for (int i = 0; i < PS_MAX_REG; i++) {
        appreg_t *r = &g_reg[i];
        if (!r->used || r->pid != pid) continue;
        if (r->dev != dev || r->ino != ino) continue;
        snprintf(app_id, cap, "%s", r->app_id);
        return 0;
    }
    return -1;
}

static void ident_store(pid_t pid, uid_t uid, unsigned long long start, const char *subject)
{
    ident_t *slot = NULL;
    for (int i = 0; i < PS_MAX_IDENT; i++) {
        if (g_ident[i].used && g_ident[i].pid == pid) { slot = &g_ident[i]; break; }
    }
    if (!slot) {
        for (int i = 0; i < PS_MAX_IDENT; i++) {
            if (!g_ident[i].used) { slot = &g_ident[i]; break; }
        }
    }
    if (!slot) {
        int64_t oldest = INT64_MAX;
        for (int i = 0; i < PS_MAX_IDENT; i++) {
            if (g_ident[i].expire < oldest) { oldest = g_ident[i].expire; slot = &g_ident[i]; }
        }
    }
    if (!slot) return;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    slot->pid = pid;
    slot->uid = uid;
    slot->start = start;
    slot->expire = ps_now_ms() + PS_IDENT_TTL_MS;
    snprintf(slot->subject, sizeof(slot->subject), "%s", subject);
}

static void resolve_subject(const ps_cred *cred, char *out, size_t cap)
{
    int64_t now = ps_now_ms();
    unsigned long long start = proc_starttime(cred->pid);

    for (int i = 0; i < PS_MAX_IDENT; i++) {
        ident_t *it = &g_ident[i];
        if (!it->used || it->pid != cred->pid) continue;
        if (it->uid != cred->uid || it->start != start) continue;
        if (it->expire < now) continue;
        snprintf(out, cap, "%s", it->subject);
        return;
    }

    if (cred->uid == 0) {
        snprintf(out, cap, "system");
    } else if (cred->uid == 1000) {
        snprintf(out, cap, "owner");
    } else if (cred->uid == 10000) {
        reg_prune();
        char rootpath[64], app_id[96];
        struct stat st;
        snprintf(rootpath, sizeof(rootpath), "/proc/%d/root", (int)cred->pid);
        if (stat(rootpath, &st) == 0 &&
            reg_match(cred->pid, (uint64_t)st.st_dev, (uint64_t)st.st_ino, app_id, sizeof(app_id)) == 0) {
            snprintf(out, cap, "app:%s", app_id);
        } else {
            /* 共享 uid 10000 但根 inode 不在注册表里：不给任何权限 */
            snprintf(out, cap, "uid:%u", (unsigned)cred->uid);
        }
    } else {
        snprintf(out, cap, "uid:%u", (unsigned)cred->uid);
    }

    ident_store(cred->pid, cred->uid, start, out);
}

/* ---------------- 异步任务回调 ---------------- */

enum { JOB_VOL_GET = 1, JOB_VOL_SET = 2 };

typedef struct {
    int      slot;
    uint32_t gen;
    uint32_t seq;
    int      kind;
    int64_t  value;          /* SET 的目标值，用于写后立即更新缓存 */
    char     subject[96];
} job_ctx_t;

static void on_volume_get(int rc, const char *out, size_t len, void *ud)
{
    job_ctx_t *ctx = (job_ctx_t *)ud;
    conn_t *c = conn_by_slot(ctx->slot, ctx->gen);
    if (c) {
        ps_wr w;
        int64_t pct = 0;
        if (rc == 0 && backend_parse_volume(out, len, &pct) == 0) {
            g_vol_valid = 1;
            g_vol_val = pct;
            g_vol_ts = ps_now_ms();
            ps_wr_init(&w, PS_OK);
            ps_wr_key(&w, PRO_VOLUME, pct);
        } else if (rc == PS_JOB_TIMEOUT) {
            ps_wr_init(&w, PS_ETIMEOUT);
        } else {
            ps_wr_init(&w, PS_ENOSUPPORT);
        }
        conn_reply(c, ctx->seq, &w);
        c->pending = 0;
    }
    free(ctx);
}

static void on_volume_set(int rc, const char *out, size_t len, void *ud)
{
    (void)out; (void)len;
    job_ctx_t *ctx = (job_ctx_t *)ud;
    conn_t *c = conn_by_slot(ctx->slot, ctx->gen);
    if (c) {
        ps_wr w;
        if (rc == 0) {
            /* SYS_SET 后读缓存必须立刻更新，否则 UI 会看到旧值回弹 */
            g_vol_valid = 1;
            g_vol_val = ctx->value;
            g_vol_ts = ps_now_ms();
            ps_wr_init(&w, PS_OK);
        } else if (rc == PS_JOB_TIMEOUT) {
            ps_wr_init(&w, PS_ETIMEOUT);
        } else {
            ps_wr_init(&w, PS_EINTERNAL);
        }
        conn_reply(c, ctx->seq, &w);
        c->pending = 0;
    }
    audit_write(ctx->subject, "SYS_SET", "volume",
                rc == 0 ? PS_OK : (rc == PS_JOB_TIMEOUT ? PS_ETIMEOUT : PS_EINTERNAL));
    free(ctx);
}

/* ---------------- 方法实现 ---------------- */

static int op_ping(conn_t *c, uint32_t seq, const char *subject)
{
    ps_wr w;
    ps_wr_init(&w, PS_OK);
    ps_wr_i64(&w, PS_VER);
    ps_wr_mask(&w, sys_caps());
    char health[96] = "ok";
    if (!audit_healthy()) snprintf(health, sizeof(health), "degraded:audit");
    if (!cfgdb_healthy()) {
        size_t l = strlen(health);
        if (!strcmp(health, "ok")) snprintf(health, sizeof(health), "degraded:config");
        else snprintf(health + l, sizeof(health) - l, ":config");
    }
    ps_wr_str(&w, health);
    ps_wr_str(&w, subject);
    conn_reply(c, seq, &w);
    return PS_OK;
}

static int op_sys_get(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    int64_t key = 0;
    if (ps_arg_i64(args, 0, &key) != PS_OK || key < PRO_BRIGHTNESS || key > PRO_MODEL_ID)
        return PS_EINVAL;
    if (!subject_allowed(subject, PERM_SYS_READ)) return PS_EPERM;

    if (key == PRO_VOLUME) {
        if (!backend_has_wpctl()) return PS_ENOSUPPORT;

        int64_t now = ps_now_ms();
        if (g_vol_valid && now - g_vol_ts <= 500) {
            ps_wr w;
            ps_wr_init(&w, PS_OK);
            ps_wr_key(&w, PRO_VOLUME, g_vol_val);
            conn_reply(c, seq, &w);
            return PS_OK;
        }

        job_ctx_t *ctx = xcalloc(1, sizeof(*ctx));
        ctx->slot = conn_slot(c);
        ctx->gen = c->gen;
        ctx->seq = seq;
        ctx->kind = JOB_VOL_GET;
        snprintf(ctx->subject, sizeof(ctx->subject), "%s", subject);
        if (backend_volume_get(on_volume_get, ctx) < 0) {
            free(ctx);
            return PS_EBUSY;
        }
        c->pending = 1;
        return PS_DEFER;
    }

    int64_t val = 0;
    int rc = sys_read_local(key, &val);
    if (rc != PS_OK) return rc;

    ps_wr w;
    ps_wr_init(&w, PS_OK);
    ps_wr_key(&w, (uint8_t)key, val);
    conn_reply(c, seq, &w);
    return PS_OK;
}

static int op_sys_set(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    int64_t key = 0, val = 0;
    if (ps_arg_i64(args, 0, &key) != PS_OK || ps_arg_i64(args, 1, &val) != PS_OK)
        return PS_EINVAL;
    if (key != PRO_BRIGHTNESS && key != PRO_VOLUME) return PS_ENOSUPPORT;

    const char *perm = (key == PRO_BRIGHTNESS) ? PERM_SYS_BRIGHTNESS : PERM_SYS_VOLUME;
    if (!subject_allowed(subject, perm)) {
        audit_write(subject, "SYS_SET", key == PRO_BRIGHTNESS ? "brightness" : "volume", PS_EPERM);
        return PS_EPERM;
    }
    if (val < 0 || val > 100) return PS_EINVAL;

    if (key == PRO_BRIGHTNESS) {
        int rc = sys_write_local(key, val);
        audit_write(subject, "SYS_SET", "brightness", rc);
        if (rc != PS_OK) return rc;
        ps_wr w;
        ps_wr_init(&w, PS_OK);
        conn_reply(c, seq, &w);
        return PS_OK;
    }

    if (!backend_has_wpctl()) return PS_ENOSUPPORT;
    job_ctx_t *ctx = xcalloc(1, sizeof(*ctx));
    ctx->slot = conn_slot(c);
    ctx->gen = c->gen;
    ctx->seq = seq;
    ctx->kind = JOB_VOL_SET;
    ctx->value = val;
    snprintf(ctx->subject, sizeof(ctx->subject), "%s", subject);
    if (backend_volume_set((int)val, on_volume_set, ctx) < 0) {
        free(ctx);
        return PS_EBUSY;
    }
    c->pending = 1;
    return PS_DEFER;
}

static int op_sys_get_many(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    uint64_t mask = 0;
    if (ps_arg_u64(args, 0, &mask) != PS_OK) return PS_EINVAL;
    if (!subject_allowed(subject, PERM_SYS_READ)) return PS_EPERM;

    ps_wr w;
    ps_wr_init(&w, PS_OK);
    for (int key = PRO_BRIGHTNESS; key <= PRO_MODEL_ID; key++) {
        if (!(mask & (1ull << (key - 1)))) continue;
        int64_t val = 0;
        int rc;
        if (key == PRO_VOLUME) {
            /* 批量读不等待外部命令：音量用缓存值，过期由 SYS_GET 刷新 */
            if (!backend_has_wpctl() || !g_vol_valid) continue;
            val = g_vol_val;
            rc = PS_OK;
        } else {
            rc = sys_read_local(key, &val);
        }
        if (rc != PS_OK) continue;
        if (ps_wr_key(&w, (uint8_t)key, val) < 0) break;
    }
    if (w.overflow) ps_wr_init(&w, PS_EINTERNAL);
    conn_reply(c, seq, &w);
    return PS_OK;
}

static int op_perm_check(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    char perm[64];
    if (ps_arg_str(args, 0, perm, sizeof(perm)) != PS_OK) return PS_EINVAL;

    int granted;
    if (!strcmp(subject, "system") || !strcmp(subject, "owner")) granted = 1;
    else if (!strncmp(subject, "app:", 4)) granted = permdb_check(subject + 4, perm) ? 1 : 0;
    else granted = 0;

    ps_wr w;
    ps_wr_init(&w, PS_OK);
    ps_wr_i64(&w, granted);
    conn_reply(c, seq, &w);
    return PS_OK;
}

static int op_perm_list(conn_t *c, uint32_t seq, const char *subject)
{
    if (!subject) return PS_EINVAL;
    if (strncmp(subject, "app:", 4)) {
        ps_wr w;
        ps_wr_init(&w, PS_OK);
        ps_wr_str(&w, "*");
        conn_reply(c, seq, &w);
        return PS_OK;
    }

    char list[512];
    if (permdb_list(subject + 4, list, sizeof(list)) < 0) return PS_EINTERNAL;
    ps_wr w;
    ps_wr_init(&w, PS_OK);
    ps_wr_str(&w, list);
    conn_reply(c, seq, &w);
    return PS_OK;
}

static int op_perm_revoke(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    char pkg[96];
    if (strcmp(subject, "system") != 0) return PS_EPERM;
    if (ps_arg_str(args, 0, pkg, sizeof(pkg)) != PS_OK) return PS_EINVAL;
    if (!valid_app_id(pkg)) return PS_EINVAL;

    int rc = permdb_revoke_all(pkg);
    audit_write(subject, "PERM_REVOKE", pkg, rc == 0 ? PS_OK : PS_EINTERNAL);
    if (rc < 0) return PS_EINTERNAL;

    ps_wr w;
    ps_wr_init(&w, PS_OK);
    conn_reply(c, seq, &w);
    return PS_OK;
}

/* ---------------- 配置（M2） ---------------- */

/* 键归属（§4.2）：
 *   app:<id> 只能访问 app.<id>.*（隐式授权，不需要 cfg.write）；
 *   system/owner 只能访问 system.* / ui.* / device.*（需 cfg.read/write）。
 * libpro 会给 app 主题自动补 app.<id>. 前缀；服务端仍然强制校验，
 * 不能靠客户端自觉。 */
static int cfg_resolve_key(const char *subject, const char *key,
                           char *out, size_t cap)
{
    if (!subject || !key || !*key || !out || cap == 0) return PS_EINVAL;

    if (!strncmp(subject, "app:", 4)) {
        const char *id = subject + 4;
        if (!*id) return PS_EPERM;
        char prefix[CFG_KEY_MAX + 16];
        snprintf(prefix, sizeof(prefix), "app.%s.", id);
        size_t pl = strlen(prefix);
        if (strncmp(key, prefix, pl) != 0) return PS_EPERM;
        if (key[pl] == '\0') return PS_EINVAL;
        if (!cfgdb_key_valid(key) || strlen(key) >= cap) return PS_EINVAL;
        snprintf(out, cap, "%s", key);
        return PS_OK;
    }

    if (strcmp(subject, "system") && strcmp(subject, "owner")) return PS_EPERM;
    if (!cfgdb_key_valid(key) || strlen(key) >= cap) return PS_EINVAL;
    if (strncmp(key, "system.", 7) && strncmp(key, "ui.", 3) &&
        strncmp(key, "device.", 7))
        return PS_EPERM;
    snprintf(out, cap, "%s", key);
    return PS_OK;
}

static int op_cfg_get(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    char key[CFG_KEY_MAX], full[CFG_KEY_MAX];
    if (ps_arg_str(args, 0, key, sizeof(key)) != PS_OK) return PS_EINVAL;
    int rc = cfg_resolve_key(subject, key, full, sizeof(full));
    if (rc != PS_OK) return rc;
    if (strncmp(subject, "app:", 4) && !subject_allowed(subject, PERM_CFG_READ))
        return PS_EPERM;

    char val[CFG_VAL_MAX];
    rc = cfgdb_get(full, val, sizeof(val));
    if (rc != PS_OK) return rc;

    ps_wr w;
    ps_wr_init(&w, PS_OK);
    ps_wr_str(&w, val);
    conn_reply(c, seq, &w);
    return PS_OK;
}

static int op_cfg_set(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    char key[CFG_KEY_MAX], val[CFG_VAL_MAX], full[CFG_KEY_MAX], old[CFG_VAL_MAX] = "";
    if (ps_arg_str(args, 0, key, sizeof(key)) != PS_OK) return PS_EINVAL;
    if (ps_arg_str(args, 1, val, sizeof(val)) != PS_OK) return PS_EINVAL;
    int rc = cfg_resolve_key(subject, key, full, sizeof(full));
    if (rc != PS_OK) {
        audit_write(subject, "CFG_SET", key, rc);
        return rc;
    }
    if (strncmp(subject, "app:", 4) && !subject_allowed(subject, PERM_CFG_WRITE)) {
        audit_write(subject, "CFG_SET", full, PS_EPERM);
        return PS_EPERM;
    }

    int existed = cfgdb_get(full, old, sizeof(old)) == PS_OK;
    rc = cfgdb_set(full, val);
    char detail[512];
    snprintf(detail, sizeof(detail), "%s old=%s new=%s", full,
             existed ? old : "-", val);
    audit_write(subject, "CFG_SET", detail, rc);
    if (rc != PS_OK) return rc;

    ps_wr w;
    ps_wr_init(&w, PS_OK);
    conn_reply(c, seq, &w);
    return PS_OK;
}

static int op_cfg_del(conn_t *c, uint32_t seq, const ps_args *args, const char *subject)
{
    char key[CFG_KEY_MAX], full[CFG_KEY_MAX], old[CFG_VAL_MAX] = "";
    if (ps_arg_str(args, 0, key, sizeof(key)) != PS_OK) return PS_EINVAL;
    int rc = cfg_resolve_key(subject, key, full, sizeof(full));
    if (rc != PS_OK) {
        audit_write(subject, "CFG_DEL", key, rc);
        return rc;
    }
    if (strncmp(subject, "app:", 4) && !subject_allowed(subject, PERM_CFG_WRITE)) {
        audit_write(subject, "CFG_DEL", full, PS_EPERM);
        return PS_EPERM;
    }

    int existed = cfgdb_get(full, old, sizeof(old)) == PS_OK;
    rc = cfgdb_del(full);
    char detail[512];
    snprintf(detail, sizeof(detail), "%s old=%s", full, existed ? old : "-");
    audit_write(subject, "CFG_DEL", detail, rc);
    if (rc != PS_OK) return rc;

    ps_wr w;
    ps_wr_init(&w, PS_OK);
    conn_reply(c, seq, &w);
    return PS_OK;
}

/* ---------------- 分发 ---------------- */

static void dispatch(conn_t *c, const ps_cred *cred, uint32_t seq, const uint8_t *payload, size_t len)
{
    uint16_t opcode = 0;
    ps_args *args = xcalloc(1, sizeof(*args));
    int rc = ps_req_parse(payload, len, &opcode, args);
    if (rc != PS_OK) {
        ps_wr w;
        ps_wr_init(&w, PS_EINVAL);
        conn_reply(c, seq, &w);
        free(args);
        return;
    }

    char subject[96];
    resolve_subject(cred, subject, sizeof(subject));

    if (!rate_allow(subject, opcode)) {
        audit_write(subject, "RATE", "exceeded", PS_EBUSY);
        ps_wr w;
        ps_wr_init(&w, PS_EBUSY);
        conn_reply(c, seq, &w);
        free(args);
        return;
    }

    rc = PS_ENOSUPPORT;
    switch (opcode) {
    case PS_OP_PING:
        rc = op_ping(c, seq, subject);
        break;
    case PS_OP_SYS_GET:
        rc = op_sys_get(c, seq, args, subject);
        break;
    case PS_OP_SYS_SET:
        rc = op_sys_set(c, seq, args, subject);
        break;
    case PS_OP_SYS_GET_MANY:
        rc = op_sys_get_many(c, seq, args, subject);
        break;
    case PS_OP_PERM_CHECK:
        rc = op_perm_check(c, seq, args, subject);
        break;
    case PS_OP_PERM_LIST:
        rc = op_perm_list(c, seq, subject);
        break;
    case PS_OP_PERM_REVOKE:
        rc = op_perm_revoke(c, seq, args, subject);
        break;
    case PS_OP_CFG_GET:
        rc = op_cfg_get(c, seq, args, subject);
        break;
    case PS_OP_CFG_SET:
        rc = op_cfg_set(c, seq, args, subject);
        break;
    case PS_OP_CFG_DEL:
        rc = op_cfg_del(c, seq, args, subject);
        break;
    /* PS_OP_REGISTER 随自研应用运行时 papp 一起移除：没有沙箱进程需要注册。
     * 保留 opcode 定义以兼容旧客户端，落到 default 回 PS_ENOSUPPORT。 */
    case PS_OP_PERM_REQUEST:
    case PS_OP_EV_SUBSCRIBE:
    case PS_OP_EV_UNSUB:
    case PS_OP_LOG_WRITE:
    case PS_OP_PHONE_DIAL:
        /* 后续里程碑实现；现在明确回 E_NOSUPPORT，避免「调用成功但什么也没发生」 */
        rc = PS_ENOSUPPORT;
        break;
    default:
        audit_write(subject, "UNKNOWN_OP", "rejected", PS_ENOSUPPORT);
        rc = PS_ENOSUPPORT;
        break;
    }

    if (rc != PS_DEFER && rc != PS_OK) {
        ps_wr w;
        ps_wr_init(&w, (uint16_t)rc);
        conn_reply(c, seq, &w);
    }
    free(args);
}

/* ---------------- 读事件 ---------------- */

static void conn_read(conn_t *c)
{
    for (;;) {
        if (c->in_len >= sizeof(c->in)) {
            /* 缓冲区里攒不出完整帧：非法客户端 */
            audit_write("uid:?", "bad_frame", "in buffer full", PS_EINVAL);
            conn_close(c);
            return;
        }

        char cbuf[CMSG_SPACE(sizeof(struct ucred))];
        struct iovec iov = { c->in + c->in_len, sizeof(c->in) - c->in_len };
        struct msghdr mh;
        memset(&mh, 0, sizeof(mh));
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = cbuf;
        mh.msg_controllen = sizeof(cbuf);

        ssize_t n = recvmsg(c->fd, &mh, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            conn_close(c);
            return;
        }
        if (n == 0) { conn_close(c); return; }

        /* 每条消息都取凭据：socket fd 可能被同 uid 进程传递，
         * 只在 accept() 看 SO_PEERCRED 会被绕过。 */
        ps_cred cred;
        memset(&cred, 0, sizeof(cred));
        int have_cred = 0;
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_CREDENTIALS &&
                cm->cmsg_len == CMSG_LEN(sizeof(struct ucred))) {
                struct ucred uc;
                memcpy(&uc, CMSG_DATA(cm), sizeof(uc));
                cred.pid = uc.pid;
                cred.uid = uc.uid;
                cred.gid = uc.gid;
                have_cred = 1;
                break;
            }
        }

        c->in_len += (size_t)n;
        c->last_active = ps_now_ms();

        size_t off = 0;
        while (c->in_len - off >= PS_HDR_LEN) {
            const uint8_t *p = c->in + off;
            uint16_t magic = rd16(p);
            uint8_t ver = p[2];
            uint8_t type = p[3];
            uint32_t plen = rd32(p + 6);
            uint32_t seq = rd32(p + 10);

            if (magic != PS_MAGIC || type != PS_REQ) {
                audit_write("uid:?", "bad_frame", "magic/type", PS_EINVAL);
                conn_close(c);
                return;
            }
            /* 长度非法立刻断连：不分配、不等待，防内存放大 */
            if (plen == 0 || plen > PS_MAX_PAYLOAD) {
                audit_write("uid:?", "bad_frame", "length", PS_EINVAL);
                conn_close(c);
                return;
            }
            if (c->in_len - off < PS_HDR_LEN + plen) break;

            if (!have_cred) {
                ps_wr w;
                ps_wr_init(&w, PS_EPERM);
                conn_reply(c, seq, &w);
                off += PS_HDR_LEN + plen;
                continue;
            }
            if (ver != PS_VER) {
                ps_wr w;
                ps_wr_init(&w, PS_ENOSUPPORT);
                ps_wr_i64(&w, PS_VER);
                conn_reply(c, seq, &w);
                off += PS_HDR_LEN + plen;
                continue;
            }
            if (c->pending) {
                ps_wr w;
                ps_wr_init(&w, PS_EBUSY);
                conn_reply(c, seq, &w);
                off += PS_HDR_LEN + plen;
                continue;
            }

            dispatch(c, &cred, seq, p + PS_HDR_LEN, plen);
            off += PS_HDR_LEN + plen;
            if (!c->used) return;
        }

        if (off > 0) {
            memmove(c->in, c->in + off, c->in_len - off);
            c->in_len -= off;
        }
        if (c->in_len < sizeof(c->in)) return;
    }
}

/* ---------------- 接入 ---------------- */

static void accept_new(void)
{
    for (;;) {
        int fd = accept4(g_lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            warn("accept 失败: %s", strerror(errno));
            return;
        }

        int slot = -1;
        for (int i = 0; i < MAX_CONNS; i++) {
            if (!g_conns[i].used) { slot = i; break; }
        }
        if (slot < 0) {
            /* 主动拒绝而不是等到 EMFILE：已有连接不受影响 */
            close(fd);
            warn("连接数已满，拒绝新连接");
            continue;
        }

        conn_t *c = &g_conns[slot];
        memset(c, 0, sizeof(*c));
        c->used = 1;
        c->fd = fd;
        c->gen = ++g_gen_counter;
        c->last_active = ps_now_ms();

        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN;
        ev.data.fd = fd;
        if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
            warn("epoll_ctl(ADD) 失败: %s", strerror(errno));
            close(fd);
            memset(c, 0, sizeof(*c));
            c->fd = -1;
        }
    }
}

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* ---------------- 启动 ---------------- */

static int open_listener(void)
{
    mkdir_p(PROSD_RUN_DIR, 0755);

    /* systemd socket activation：ProSD 重启不改变 socket inode，
     * 否则沙箱里 bind mount 的旧 inode 会让应用永久 ECONNREFUSED。 */
    const char *fds_env = getenv("LISTEN_FDS");
    const char *pid_env = getenv("LISTEN_PID");
    if (fds_env && pid_env && atoi(pid_env) == (int)getpid() && atoi(fds_env) >= 1) {
        int fd = 3;   /* SD_LISTEN_FDS_START */
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        info("使用 systemd 传递的监听 socket (fd=%d)", fd);
        return fd;
    }

    warn("未通过 socket activation 启动，自行 bind %s（沙箱内 bind mount 可能失效）",
         PROSD_CTL_SOCK);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { err("创建 socket 失败: %s", strerror(errno)); return -1; }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", PROSD_CTL_SOCK);

    unlink(PROSD_CTL_SOCK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        err("bind %s 失败: %s", PROSD_CTL_SOCK, strerror(errno));
        close(fd);
        return -1;
    }
    /* socket 权限只防误连；真正的门是逐消息凭据 + 默认 deny 的权限表 */
    chmod(PROSD_CTL_SOCK, 0666);
    if (listen(fd, 64) < 0) {
        err("listen 失败: %s", strerror(errno));
        close(fd);
        unlink(PROSD_CTL_SOCK);
        return -1;
    }
    g_self_bound = 1;
    return fd;
}

int main(int argc, char **argv)
{
    plog_open("prosd");

    if (argc > 1 && !strcmp(argv[1], "--version")) {
        printf("prosd %s (%s · %s)\n", PROPEROS_VERSION, PROPEROS_VENDOR, PROPEROS_AUTHOR);
        return 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    for (int i = 0; i < MAX_CONNS; i++) g_conns[i].fd = -1;

    g_epfd = epoll_create1(EPOLL_CLOEXEC);
    if (g_epfd < 0) { err("epoll_create1 失败: %s", strerror(errno)); return 1; }

    job_init(g_epfd);

    if (permdb_init() < 0) warn("权限库初始化失败，按空库运行（全部 deny）");
    audit_init();
    if (cfgdb_init() < 0)
        warn("配置库不可用/只读（degraded=config），CFG_* 写入将返回 E_BUSY");

    g_lfd = open_listener();
    if (g_lfd < 0) return 1;

    /* SO_PASSCRED 必须在监听 socket 上打开，accept 出来的连接会继承 */
    int one = 1;
    if (setsockopt(g_lfd, SOL_SOCKET, SO_PASSCRED, &one, sizeof(one)) < 0) {
        err("SO_PASSCRED 设置失败: %s", strerror(errno));
        return 1;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.fd = g_lfd;
    if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, g_lfd, &ev) < 0) {
        err("epoll_ctl 监听失败: %s", strerror(errno));
        return 1;
    }

    info("prosd 就绪：%s（ctl），caps=0x%08x", PROSD_CTL_SOCK, sys_caps());

    while (!g_stop) {
        struct epoll_event events[32];
        int n = epoll_wait(g_epfd, events, 32, 200);
        int64_t now = ps_now_ms();

        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            if (fd == g_lfd) {
                accept_new();
                continue;
            }

            int matched = 0;
            for (int k = 0; k < MAX_CONNS; k++) {
                conn_t *c = &g_conns[k];
                if (!c->used || c->fd != fd) continue;
                matched = 1;
                if (events[i].events & EPOLLOUT) conn_flush(c);
                if (c->used && (events[i].events & EPOLLIN)) conn_read(c);
                break;
            }
            if (!matched) job_on_event(fd, events[i].events);
        }

        job_tick(now);

        /* 空闲连接回收：订阅者（M2 的 sub.sock）届时单独放宽 */
        for (int i = 0; i < MAX_CONNS; i++) {
            conn_t *c = &g_conns[i];
            if (!c->used || c->pending) continue;
            if (now - c->last_active > PS_IDLE_MS) conn_close(c);
        }
    }

    info("prosd 退出");
    for (int i = 0; i < MAX_CONNS; i++) conn_close(&g_conns[i]);
    close(g_lfd);
    if (g_self_bound) unlink(PROSD_CTL_SOCK);
    close(g_epfd);
    return 0;
}
