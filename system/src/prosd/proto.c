/* ProperOS 25.0.0 Mobile · prosd 协议编解码
 *
 * 帧头与 TLV 全部按字节手工编码：不依赖结构体对齐与主机字节序，
 * 便于逐字节穷举测试（验收用例要求把 len 改成 0xFFFFFFFF 等）。
 */
#define _GNU_SOURCE
#include "prosd.h"

#include <string.h>
#include <time.h>

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

/* ---------------- 解析 ---------------- */

int ps_req_parse(const uint8_t *p, size_t len, uint16_t *opcode, ps_args *out)
{
    out->n = 0;
    if (!p || len < 3) return PS_EINVAL;

    *opcode = rd16(p);
    uint8_t n = p[2];
    if (n > PS_MAX_ARGS) return PS_EINVAL;

    size_t off = 3;
    for (uint8_t i = 0; i < n; i++) {
        if (off + 3 > len) return PS_EINVAL;
        uint8_t tag = p[off];
        uint16_t vlen = rd16(p + off + 1);
        off += 3;
        /* 0 长度合法（表示空串）；上限防内存放大 */
        if (vlen > PS_MAX_STRVAL) return PS_EINVAL;
        if (off + vlen > len) return PS_EINVAL;
        if (tag < PS_T_KEY || tag > PS_T_RAW) return PS_EINVAL;

        ps_arg *a = &out->a[out->n];
        a->tag = tag;
        a->len = vlen;
        if (vlen) memcpy(a->val, p + off, vlen);
        off += vlen;
        out->n++;
    }
    /* 尾部多余字节一律视为非法，避免「多塞一段被忽略」的隐式行为 */
    if (off != len) return PS_EINVAL;
    return PS_OK;
}

static const ps_arg *arg_at(const ps_args *a, int idx)
{
    if (!a || idx < 0 || idx >= a->n) return NULL;
    return &a->a[idx];
}

static int64_t rd_i64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return (int64_t)v;
}

int ps_arg_i64(const ps_args *a, int idx, int64_t *out)
{
    const ps_arg *p = arg_at(a, idx);
    if (!p || p->tag != PS_T_IVAL || p->len != 8) return PS_EINVAL;
    *out = rd_i64(p->val);
    return PS_OK;
}

int ps_arg_u64(const ps_args *a, int idx, uint64_t *out)
{
    const ps_arg *p = arg_at(a, idx);
    if (!p || (p->tag != PS_T_MASK && p->tag != PS_T_IVAL) || p->len != 8) return PS_EINVAL;
    *out = (uint64_t)rd_i64(p->val);
    return PS_OK;
}

int ps_arg_str(const ps_args *a, int idx, char *buf, size_t cap)
{
    const ps_arg *p = arg_at(a, idx);
    if (!p || p->tag != PS_T_STR) return PS_EINVAL;
    if (!buf || cap == 0) return PS_EINVAL;
    /* 不保证 NUL 结尾的数据按非法处理：字符串必须在 vlen 内结束 */
    if (p->len >= cap) return PS_EINVAL;
    if (p->len && p->val[p->len - 1] == '\0') return PS_EINVAL;
    if (memchr(p->val, '\0', p->len)) return PS_EINVAL;
    memcpy(buf, p->val, p->len);
    buf[p->len] = '\0';
    return PS_OK;
}

/* ---------------- 构造 ---------------- */

void ps_wr_init(ps_wr *w, uint16_t status)
{
    w->status = status;
    w->nargs = 0;
    w->overflow = 0;
    w->len = 0;
}

static int wr_arg(ps_wr *w, uint8_t tag, const void *val, size_t len)
{
    if (w->overflow) return -1;
    if (w->nargs >= PS_MAX_ARGS) { w->overflow = 1; return -1; }
    if (w->len + 3 + len > sizeof(w->buf)) { w->overflow = 1; return -1; }
    if (len > PS_MAX_STRVAL) { w->overflow = 1; return -1; }

    uint8_t *p = w->buf + w->len;
    p[0] = tag;
    wr16(p + 1, (uint16_t)len);
    if (len) memcpy(p + 3, val, len);
    w->len += 3 + len;
    w->nargs++;
    return 0;
}

static int wr_i64_tag(ps_wr *w, uint8_t tag, int64_t v)
{
    uint8_t b[8];
    uint64_t u = (uint64_t)v;
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)((u >> (8 * i)) & 0xff);
    return wr_arg(w, tag, b, 8);
}

int ps_wr_i64(ps_wr *w, int64_t v)
{
    return wr_i64_tag(w, PS_T_IVAL, v);
}

int ps_wr_mask(ps_wr *w, uint64_t m)
{
    return wr_i64_tag(w, PS_T_MASK, (int64_t)m);
}

int ps_wr_str(ps_wr *w, const char *s)
{
    if (!s) s = "";
    return wr_arg(w, PS_T_STR, s, strlen(s));
}

int ps_wr_key(ps_wr *w, uint8_t key, int64_t v)
{
    if (wr_arg(w, PS_T_KEY, &key, 1) < 0) return -1;
    return ps_wr_i64(w, v);
}

size_t ps_wr_serialize(ps_wr *w, uint8_t *dst, size_t cap)
{
    if (w->overflow) return 0;
    size_t need = 3 + w->len;
    if (need > cap || need > PS_MAX_PAYLOAD) return 0;

    wr16(dst, w->status);
    dst[2] = (uint8_t)w->nargs;
    if (w->len) memcpy(dst + 3, w->buf, w->len);
    return need;
}

size_t ps_frame_build(uint8_t *dst, size_t cap, uint8_t type, uint32_t seq,
                      const uint8_t *payload, size_t len)
{
    if (cap < PS_HDR_LEN + len || len > PS_MAX_PAYLOAD) return 0;

    wr16(dst, PS_MAGIC);
    dst[2] = PS_VER;
    dst[3] = type;
    wr16(dst + 4, 0);
    wr32(dst + 6, (uint32_t)len);
    wr32(dst + 10, seq);
    if (len) memcpy(dst + PS_HDR_LEN, payload, len);
    return PS_HDR_LEN + len;
}

int64_t ps_now_ms(void)
{
    struct timespec ts;
    /* CLOCK_BOOTTIME：包含挂起时间，NTP 跳变不影响超时判定 */
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) {
        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
