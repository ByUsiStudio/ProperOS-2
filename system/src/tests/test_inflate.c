/* DEFLATE 解压回归测试：固定 Huffman、stored 块、截断与输出上限 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jspk/inflate.h"

static int fails;

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("FAIL: %s\n", what);
    fails++;
}

int main(void)
{
    /* zlib.compressobj(9, DEFLATED, -15) 压缩 "hello hello hello hello hello" */
    static const uint8_t comp[] = {
        0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0xc0, 0x4e, 0x02, 0x00
    };
    static const char expect[] = "hello hello hello hello hello";

    size_t n = 0;
    uint8_t *out = inflate_alloc(comp, sizeof(comp), 128, &n);
    check(out != NULL, "inflate fixed-huffman");
    if (out) {
        check(n == strlen(expect), "deflate length");
        check(!memcmp(out, expect, strlen(expect)), "deflate content");
        free(out);
    }

    /* stored 块：BFINAL=1, BTYPE=00, LEN=5, NLEN=~5, "hello" */
    static const uint8_t stored[] = {
        0x01, 0x05, 0x00, 0xfa, 0xff, 'h', 'e', 'l', 'l', 'o'
    };
    out = inflate_alloc(stored, sizeof(stored), 16, &n);
    check(out != NULL && n == 5 && !memcmp(out, "hello", 5), "inflate stored block");
    free(out);

    /* 截断必须失败而不是读越界 */
    check(inflate_alloc(comp, 5, 128, &n) == NULL, "reject truncated deflate");
    check(inflate_alloc(stored, 6, 16, &n) == NULL, "reject truncated stored block");

    /* 输出缓冲区不够时返回错误（不能写出 outcap） */
    uint8_t small[4];
    check(inflate_raw(comp, sizeof(comp), small, sizeof(small), &n) != 0,
          "reject output overflow");
    check(n <= sizeof(small), "output length clamped");

    /* 非法块类型 3 */
    static const uint8_t bad[] = { 0x07 };
    check(inflate_alloc(bad, sizeof(bad), 16, &n) == NULL, "reject bad block type");

    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("OK inflate\n");
    return 0;
}
