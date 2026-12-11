/* ProperOS · prosign（引导产物签名工具，构建机/维护机使用）
 *
 * 用法：
 *   prosign keygen <sk-hex-file>                  生成密钥对，输出公钥 hex
 *   prosign pubkey <sk-hex-file>                  输出私钥文件对应的公钥 hex
 *   prosign sign   <sk-hex-file> <in> <sig-file>  生成 64 字节分离签名
 *   prosign verify <pk-hex> <in> <sig-file>       验签（成功退出码 0）
 *
 * 私钥只在构建/维护环境使用，不进设备；设备侧只有编译进 ProLoader 的公钥。
 */
#include "../common/ed25519.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ctype.h>

static int hex_to_bytes(const char *hex, uint8_t *out, size_t outlen)
{
    if (!hex || strlen(hex) != outlen * 2) return -1;
    for (size_t i = 0; i < outlen; i++) {
        unsigned v = 0;
        for (int j = 0; j < 2; j++) {
            char c = hex[i * 2 + j];
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return -1;
            v = (v << 4) | (unsigned)d;
        }
        out[i] = (uint8_t)v;
    }
    return 0;
}

static void bytes_to_hex(const uint8_t *p, size_t n, char *out)
{
    static const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2]     = h[p[i] >> 4];
        out[i * 2 + 1] = h[p[i] & 0x0f];
    }
    out[n * 2] = '\0';
}

static char *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);

    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    if (len) *len = n;
    return buf;
}

static int write_all(const char *path, const void *data, size_t len, mode_t mode)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int rc = (fwrite(data, 1, len, f) == len) ? 0 : -1;
    fclose(f);
    if (rc == 0) chmod(path, mode);
    return rc;
}

/* 私钥文件是 hex 文本，允许结尾换行 */
static int load_sk(const char *path, uint8_t sk[ED25519_SEC_LEN])
{
    size_t n = 0;
    char *s = read_all(path, &n);
    if (!s) { fprintf(stderr, "prosign: cannot read %s\n", path); return -1; }
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    int rc = hex_to_bytes(s, sk, ED25519_SEC_LEN);
    free(s);
    if (rc < 0) fprintf(stderr, "prosign: %s is not a %d-byte hex key\n",
                        path, ED25519_SEC_LEN);
    return rc;
}

static int cmd_keygen(const char *skfile)
{
    uint8_t pk[ED25519_PUB_LEN], sk[ED25519_SEC_LEN];
    if (ed25519_keypair(pk, sk) != 0) {
        fprintf(stderr, "prosign: keygen failed\n");
        return 1;
    }
    char hex[ED25519_SEC_LEN * 2 + 2];
    bytes_to_hex(sk, ED25519_SEC_LEN, hex);
    strcat(hex, "\n");
    if (write_all(skfile, hex, strlen(hex), 0600) < 0) {
        fprintf(stderr, "prosign: cannot write %s\n", skfile);
        return 1;
    }
    char pub[ED25519_PUB_LEN * 2 + 1];
    bytes_to_hex(pk, ED25519_PUB_LEN, pub);
    printf("%s\n", pub);
    return 0;
}

static int cmd_pubkey(const char *skfile)
{
    uint8_t sk[ED25519_SEC_LEN];
    if (load_sk(skfile, sk) < 0) return 1;
    char pub[ED25519_PUB_LEN * 2 + 1];
    bytes_to_hex(sk + ED25519_PUB_LEN, ED25519_PUB_LEN, pub);
    printf("%s\n", pub);
    return 0;
}

static int cmd_sign(const char *skfile, const char *infile, const char *sigfile)
{
    uint8_t sk[ED25519_SEC_LEN], sig[ED25519_SIG_LEN];
    if (load_sk(skfile, sk) < 0) return 1;

    size_t len = 0;
    char *data = read_all(infile, &len);
    if (!data) { fprintf(stderr, "prosign: cannot read %s\n", infile); return 1; }

    int rc = ed25519_sign(sk, data, len, sig);
    free(data);
    if (rc != 0) { fprintf(stderr, "prosign: sign failed\n"); return 1; }

    if (write_all(sigfile, sig, sizeof(sig), 0644) < 0) {
        fprintf(stderr, "prosign: cannot write %s\n", sigfile);
        return 1;
    }
    printf("signed %s (%zu bytes) -> %s\n", infile, len, sigfile);
    return 0;
}

static int cmd_verify(const char *pkhex, const char *infile, const char *sigfile)
{
    uint8_t pk[ED25519_PUB_LEN], sig[ED25519_SIG_LEN];
    if (hex_to_bytes(pkhex, pk, ED25519_PUB_LEN) < 0) {
        fprintf(stderr, "prosign: invalid public key hex\n");
        return 1;
    }

    size_t len = 0, slen = 0;
    char *data = read_all(infile, &len);
    char *s = read_all(sigfile, &slen);
    if (!data || !s || slen != ED25519_SIG_LEN) {
        fprintf(stderr, "prosign: cannot read input or signature\n");
        free(data); free(s);
        return 1;
    }
    memcpy(sig, s, ED25519_SIG_LEN);
    free(s);

    int rc = ed25519_verify(pk, data, len, sig);
    free(data);
    printf("%s: %s\n", infile, rc == 0 ? "OK" : "FAILED");
    return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr,
                "usage: prosign keygen <sk-file>\n"
                "       prosign pubkey <sk-file>\n"
                "       prosign sign   <sk-file> <in> <sig-file>\n"
                "       prosign verify <pk-hex> <in> <sig-file>\n");
        return 2;
    }
    if (!strcmp(argv[1], "keygen") && argc == 3) return cmd_keygen(argv[2]);
    if (!strcmp(argv[1], "pubkey") && argc == 3) return cmd_pubkey(argv[2]);
    if (!strcmp(argv[1], "sign") && argc == 5) return cmd_sign(argv[2], argv[3], argv[4]);
    if (!strcmp(argv[1], "verify") && argc == 5) return cmd_verify(argv[2], argv[3], argv[4]);
    fprintf(stderr, "prosign: bad arguments\n");
    return 2;
}
