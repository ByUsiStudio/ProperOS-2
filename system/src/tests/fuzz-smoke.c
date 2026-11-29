/* 解析器冒烟 fuzz：json / inflate / zip 在随机与变异输入下不应崩溃或泄漏。
 * 用法：配合 -fsanitize=address,undefined 编译运行（run-tests.sh FUZZ=1）。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jspk/json.h"
#include "../jspk/inflate.h"
#include "../jspk/zip.h"

static unsigned long rng_state = 0x12345678UL;
static unsigned long rnd(void)
{
    rng_state = rng_state * 6364136223846793005UL + 1442695040888963407UL;
    return (rng_state >> 33);
}

static void w16(unsigned char *p, unsigned v) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; }
static void w32(unsigned char *p, unsigned long v)
{
    p[0] = v & 0xff; p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
}

/* 单条目 stored ZIP（与 test_zip.c 相同布局） */
static size_t build_zip(unsigned char *buf, unsigned long csize, unsigned long usize)
{
    const char *name = "a.txt";
    const unsigned nlen = 5;
    size_t p = 0;
    w32(buf + p, 0x04034b50UL);
    w16(buf + p + 4, 20); w16(buf + p + 6, 0); w16(buf + p + 8, 0);
    w16(buf + p + 10, 0); w16(buf + p + 12, 0);
    w32(buf + p + 14, 0); w32(buf + p + 18, csize); w32(buf + p + 22, usize);
    w16(buf + p + 26, nlen); w16(buf + p + 28, 0);
    memcpy(buf + p + 30, name, nlen);
    p += 35;
    memcpy(buf + p, "hi", 2);
    p += 2;
    size_t cd = p;
    w32(buf + p, 0x02014b50UL);
    w16(buf + p + 4, 20); w16(buf + p + 6, 20); w16(buf + p + 8, 0);
    w16(buf + p + 10, 0); w16(buf + p + 12, 0); w16(buf + p + 14, 0);
    w32(buf + p + 16, 0); w32(buf + p + 20, csize); w32(buf + p + 24, usize);
    w16(buf + p + 28, nlen); w16(buf + p + 30, 0); w16(buf + p + 32, 0);
    w16(buf + p + 34, 0); w16(buf + p + 36, 0);
    w32(buf + p + 38, 0); w32(buf + p + 42, 0);
    memcpy(buf + p + 46, name, nlen);
    p += 51;
    size_t cdsize = p - cd;
    w32(buf + p, 0x06054b50UL);
    w16(buf + p + 4, 0); w16(buf + p + 6, 0);
    w16(buf + p + 8, 1); w16(buf + p + 10, 1);
    w32(buf + p + 12, (unsigned long)cdsize);
    w32(buf + p + 16, (unsigned long)cd);
    w16(buf + p + 20, 0);
    return p + 22;
}

int main(void)
{
    unsigned char raw[1024];
    unsigned char out[4096];
    int ok = 1;

    for (int it = 0; it < 120000; it++) {
        size_t len = (size_t)(rnd() % (sizeof(raw) - 1));
        for (size_t i = 0; i < len; i++) raw[i] = (unsigned char)rnd();
        raw[len] = '\0';

        /* JSON：随机字节与"看起来像 JSON"的前缀 */
        if (it & 1) {
            const char *pre[] = { "{\"a\":", "[", "\"", "{\"k\":\"v\",\"n\":[" };
            size_t pl = strlen(pre[it % 4]);
            if (pl + len < sizeof(raw)) {
                memmove(raw + pl, raw, len);
                memcpy(raw, pre[it % 4], pl);
                len += pl;
            }
        }
        jval_t *v = json_parse((char *)raw);
        if (v) json_free(v);

        /* DEFLATE：随机流与截断 */
        size_t got = 0;
        inflate_raw(raw, len, out, sizeof(out), &got);

        /* ZIP：随机数据 + 有效包的位翻转 */
        zip_t z;
        if (len >= 22) {
            if (zip_open_mem(&z, raw, len) == 0) {
                for (int i = 0; i < z.n && i < 4; i++) {
                    uint8_t *data = NULL;
                    size_t n = 0;
                    const zip_ent_t *e = &z.ents[i];
                    if (zip_read(&z, e, &data, &n) == 0) free(data);
                }
                zip_close(&z);
            }
        }

        unsigned char zmut[256];
        size_t zlen = build_zip(zmut, 2, 2);
        for (int k = 0; k < 3; k++) {
            size_t pos = (size_t)(rnd() % zlen);
            zmut[pos] ^= (unsigned char)(1u << (rnd() % 8));
        }
        if (zip_open_mem(&z, zmut, zlen) == 0) {
            for (int i = 0; i < z.n && i < 4; i++) {
                uint8_t *data = NULL;
                size_t n = 0;
                if (zip_read(&z, &z.ents[i], &data, &n) == 0) free(data);
            }
            zip_close(&z);
        }
    }

    /* json_parse 返回的树在失败路径也必须完整释放 */
    for (int it = 0; it < 2000; it++) {
        size_t len = (size_t)(rnd() % 200);
        for (size_t i = 0; i < len; i++) raw[i] = (unsigned char)(' ' + (rnd() % 90));
        raw[len] = '\0';
        jval_t *v = json_parse((char *)raw);
        if (v) json_free(v);
    }

    printf(ok ? "OK fuzz-smoke\n" : "FAIL fuzz-smoke\n");
    return ok ? 0 : 1;
}
