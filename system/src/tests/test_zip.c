/* ZIP 读取回归测试：正常 stored 条目、恶意 csize/usize、EOCD 注释越界 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jspk/zip.h"

static int fails;

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("FAIL: %s\n", what);
    fails++;
}

static void w16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void w32(uint8_t *p, unsigned long v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

/* 构造单条目 "a.txt" + "hi" 的 ZIP；csize/usize 由调用方指定 */
static size_t build_zip(uint8_t *buf, unsigned long csize, unsigned long usize)
{
    const char *name = "a.txt";
    const unsigned nlen = 5;
    size_t p = 0;

    /* local file header */
    w32(buf + p, 0x04034b50UL);
    w16(buf + p + 4, 20); w16(buf + p + 6, 0); w16(buf + p + 8, 0);
    w16(buf + p + 10, 0); w16(buf + p + 12, 0);
    w32(buf + p + 14, 0); w32(buf + p + 18, csize); w32(buf + p + 22, usize);
    w16(buf + p + 26, nlen); w16(buf + p + 28, 0);
    memcpy(buf + p + 30, name, nlen);
    p += 30 + nlen;
    memcpy(buf + p, "hi", 2);
    p += 2;

    size_t cd = p;
    /* central directory header */
    w32(buf + p, 0x02014b50UL);
    w16(buf + p + 4, 20); w16(buf + p + 6, 20); w16(buf + p + 8, 0);
    w16(buf + p + 10, 0); w16(buf + p + 12, 0); w16(buf + p + 14, 0);
    w32(buf + p + 16, 0); w32(buf + p + 20, csize); w32(buf + p + 24, usize);
    w16(buf + p + 28, nlen); w16(buf + p + 30, 0); w16(buf + p + 32, 0);
    w16(buf + p + 34, 0); w16(buf + p + 36, 0);
    w32(buf + p + 38, 0); w32(buf + p + 42, 0);
    memcpy(buf + p + 46, name, nlen);
    p += 46 + nlen;
    size_t cdsize = p - cd;

    /* EOCD */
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
    uint8_t buf[512];
    size_t len = build_zip(buf, 2, 2);

    zip_t z;
    check(zip_open_mem(&z, buf, len) == 0, "open valid zip");
    const zip_ent_t *e = zip_find(&z, "a.txt");
    check(e != NULL, "find entry");
    if (e) {
        uint8_t *out = NULL;
        size_t n = 0;
        check(zip_read(&z, e, &out, &n) == 0, "read stored entry");
        check(out && n == 2 && !memcmp(out, "hi", 2), "stored content");
        free(out);
    }
    zip_close(&z);   /* 内存版不应释放调用方缓冲区 */

    /* 恶意包：csize=0 而 usize=1MB，旧实现会按 usize memcpy 越界读 */
    len = build_zip(buf, 0, 1000000);
    check(zip_open_mem(&z, buf, len) == 0, "open malicious zip");
    e = zip_find(&z, "a.txt");
    if (e) {
        uint8_t *out = NULL;
        size_t n = 0;
        check(zip_read(&z, e, &out, &n) != 0, "reject csize/usize mismatch");
    }
    zip_close(&z);

    /* EOCD 注释长度越界：不能在文件内“找到”一个假 EOCD */
    len = build_zip(buf, 2, 2);
    w16(buf + len - 2, 100);
    check(zip_open_mem(&z, buf, len) != 0, "reject bogus EOCD comment length");

    check(zip_open_mem(&z, buf, 10) != 0, "reject short file");

    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("OK zip\n");
    return 0;
}
