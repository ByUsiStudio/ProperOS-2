/* Ed25519 验签（TweetNaCl）· ProperOS 引导产物签名
 *
 * 用途：构建期为 SHA256SUMS 生成 SHA256SUMS.sig，ProLoader 内置公钥验签。
 * 只暴露分离签名接口；私钥永不进设备。
 */
#ifndef PROPEROS_ED25519_H
#define PROPEROS_ED25519_H

#include <stdint.h>
#include <stddef.h>

#define ED25519_PUB_LEN 32
#define ED25519_SEC_LEN 64   /* seed(32) || pubkey(32)，TweetNaCl 的 sk 格式 */
#define ED25519_SIG_LEN 64

/* 生成密钥对（需要 /dev/urandom）。成功返回 0。 */
int ed25519_keypair(uint8_t pk[ED25519_PUB_LEN], uint8_t sk[ED25519_SEC_LEN]);

/* 对任意字节串生成 64 字节分离签名。成功返回 0。 */
int ed25519_sign(const uint8_t sk[ED25519_SEC_LEN], const void *msg, size_t len,
                 uint8_t sig[ED25519_SIG_LEN]);

/* 校验分离签名。通过返回 0，失败（含长度不符）返回 -1。 */
int ed25519_verify(const uint8_t pk[ED25519_PUB_LEN], const void *msg, size_t len,
                   const uint8_t sig[ED25519_SIG_LEN]);

#endif /* PROPEROS_ED25519_H */
