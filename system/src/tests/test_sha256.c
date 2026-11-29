/* SHA-256 与 sha256sum 行解析回归测试 */
#include <stdio.h>
#include <string.h>

#include "../common/sha256.h"

static int fails;

static void check(int ok, const char *what, const char *got)
{
    if (ok) return;
    printf("FAIL: %s (got %s)\n", what, got ? got : "(null)");
    fails++;
}

static void hash_str(const char *s, char out[65])
{
    sha256_ctx c;
    uint8_t d[32];
    sha256_init(&c);
    sha256_update(&c, s, strlen(s));
    sha256_final(&c, d);
    sha256_hex(d, out);
}

int main(void)
{
    char h[65];

    hash_str("", h);
    check(!strcmp(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
          "sha256 empty", h);

    hash_str("abc", h);
    check(!strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
          "sha256 abc", h);

    const char *longmsg =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    hash_str(longmsg, h);
    check(!strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
          "sha256 long", h);

    /* 逐字节 update 必须与大块 update 等价（分块边界） */
    sha256_ctx c;
    uint8_t d[32];
    sha256_init(&c);
    for (size_t i = 0; i < strlen(longmsg); i++)
        sha256_update(&c, longmsg + i, 1);
    sha256_final(&c, d);
    sha256_hex(d, h);
    check(!strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
          "sha256 streaming", h);

    char hex[65], path[256];
    const char *line = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"
                       "  dir/file name.bin\r\n";
    check(parse_sha256_line(line, hex, sizeof(hex), path, sizeof(path)) == 0 &&
              !strcmp(hex, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD") &&
              !strcmp(path, "dir/file name.bin"),
          "parse line with spaces", path);

    check(parse_sha256_line("abc  x", hex, sizeof(hex), path, sizeof(path)) < 0,
          "reject short hex", "");
    check(parse_sha256_line(line, hex, sizeof(hex), path, 4) < 0,
          "reject short path buffer", "");
    check(parse_sha256_line("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD",
                            hex, sizeof(hex), path, sizeof(path)) < 0,
          "reject missing name", "");
    check(parse_sha256_line("\\BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD  x",
                            hex, sizeof(hex), path, sizeof(path)) < 0,
          "reject escaped name", "");
    check(parse_sha256_line(NULL, hex, sizeof(hex), path, sizeof(path)) < 0,
          "reject null", "");

    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("OK sha256\n");
    return 0;
}
