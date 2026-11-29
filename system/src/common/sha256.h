/* SHA-256（FIPS 180-4），用于镜像与软件包完整性校验 */
#ifndef PROPEROS_SHA256_H
#define PROPEROS_SHA256_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    size_t   buflen;
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t len);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
void sha256_hex(const uint8_t d[32], char out[65]);
int  sha256_file(const char *path, char hex[65]);

/* 解析 sha256sum 输出行："<64 位十六进制><空白><文件名>"。
 * 文件名允许包含空格；coreutils 对含反斜杠/换行的文件名会加转义前缀，
 * 这类行返回 -1（校验会失败，不会误判为通过）。成功返回 0。 */
int  parse_sha256_line(const char *line, char *hex, size_t hexlen,
                       char *path, size_t pathlen);

#endif
