#define _GNU_SOURCE
#include "unlock_record.h"
#include "properos.h"
#include "sha256.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

/* 固定盐：只用于阻止「手工 touch 一个 unlock 文件」式伪造。
 * 真正不可伪造需要 RPMB/eFuse 中的密钥，属于硬件信任根的工作。 */
#define UNLOCK_PEPPER "properos-unlock-record-v1:9f2c7a41d8b6e053"

void proloader_device_id(char out[32])
{
    char hw[256];
    if (properos_hwid(hw, sizeof(hw)) < 0)
        snprintf(hw, sizeof(hw), "properos-unknown-hwid");

    sha256_ctx ctx;
    uint8_t digest[32];
    char hex[65];
    char raw16[17];

    sha256_init(&ctx);
    sha256_update(&ctx, hw, strlen(hw));
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);

    for (int i = 0; i < 16; i++) raw16[i] = (char)toupper((unsigned char)hex[i]);
    raw16[16] = '\0';
    snprintf(out, 32, "%.4s-%.4s-%.4s-%.4s", raw16, raw16 + 4, raw16 + 8, raw16 + 12);
}

static void hmac_sha256(const uint8_t *key, size_t klen,
                        const char *msg, size_t mlen, char out[65])
{
    uint8_t k[64];
    memset(k, 0, sizeof(k));
    if (klen > 64) {
        sha256_ctx c;
        sha256_init(&c);
        sha256_update(&c, key, klen);
        sha256_final(&c, k);
    } else if (klen) {
        memcpy(k, key, klen);
    }

    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = (uint8_t)(k[i] ^ 0x36);
        opad[i] = (uint8_t)(k[i] ^ 0x5c);
    }

    uint8_t inner[32], outer[32];
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, ipad, sizeof(ipad));
    sha256_update(&c, msg, mlen);
    sha256_final(&c, inner);

    sha256_init(&c);
    sha256_update(&c, opad, sizeof(opad));
    sha256_update(&c, inner, sizeof(inner));
    sha256_final(&c, outer);
    sha256_hex(outer, out);
}

void proloader_unlock_mac(const char *device, const char *body, char out[65])
{
    char seed[256];
    snprintf(seed, sizeof(seed), "%s|%s", UNLOCK_PEPPER, device ? device : "");

    uint8_t key[32];
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, seed, strlen(seed));
    sha256_final(&c, key);

    hmac_sha256(key, sizeof(key), body ? body : "",
                body ? strlen(body) : 0, out);
}

void proloader_unlock_body(const char *epoch, const char *device,
                           const char *key_id, const char *user,
                           const char *salt, const char *hash,
                           char *out, size_t cap)
{
    snprintf(out, cap,
             "unlocked=1\nepoch=%s\ndevice=%s\nkey_id=%s\nuser=%s\n"
             "relock_salt=%s\nrelock_hash=%s\n",
             epoch ? epoch : "", device ? device : "", key_id ? key_id : "",
             user ? user : "", salt ? salt : "", hash ? hash : "");
}

int proloader_relock_pwd_valid(const char *pwd)
{
    if (!pwd || strlen(pwd) != 6) return 0;
    for (const char *p = pwd; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

void proloader_relock_hash(const char *salt, const char *pwd, char out[65])
{
    char buf[128];
    snprintf(buf, sizeof(buf), "%s|%s", salt ? salt : "", pwd ? pwd : "");
    sha256_ctx c;
    uint8_t d[32];
    sha256_init(&c);
    sha256_update(&c, buf, strlen(buf));
    sha256_final(&c, d);
    sha256_hex(d, out);
}

void proloader_random_hex(char *out, size_t nbytes)
{
    unsigned char raw[32];
    if (nbytes > sizeof(raw)) nbytes = sizeof(raw);
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    if (fd >= 0) {
        while (got < nbytes) {
            ssize_t r = read(fd, raw + got, nbytes - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        close(fd);
    }
    if (got < nbytes) {
        for (size_t i = got; i < nbytes; i++)
            raw[i] = (unsigned char)(time(NULL) ^ (i * 131u));
    }
    for (size_t i = 0; i < nbytes; i++) sprintf(out + i * 2, "%02x", raw[i]);
    out[nbytes * 2] = '\0';
}
