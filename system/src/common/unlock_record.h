/* ProLoader 解锁记录的共享实现
 *
 * 写（proloader unlock）与读（ProLoader 首阶段）必须用完全一致的设备码、
 * 规范化正文和 MAC 算法，否则会出现「解锁工具说成功、引导器仍判定未解锁」。
 */
#ifndef PROPEROS_UNLOCK_RECORD_H
#define PROPEROS_UNLOCK_RECORD_H

#include <stddef.h>

#define PROPEROS_ESP_DIR "/boot/efi"
#define PROPEROS_UNLOCK_FILE PROPEROS_ESP_DIR "/proloader/unlock"

/* 设备码：XXXX-XXXX-XXXX-XXXX，由硬件唯一标识哈希得到，重启不变。 */
void proloader_device_id(char out[32]);

/* 解锁记录的规范化正文（不含 mac= 行）。 */
void proloader_unlock_body(const char *epoch, const char *device,
                           const char *key_id, const char *user,
                           const char *salt, const char *hash,
                           char *out, size_t cap);

/* MAC = HMAC-SHA256(key(device), body)。 */
void proloader_unlock_mac(const char *device, const char *body, char out[65]);

/* 6 位数字回锁密码。 */
int  proloader_relock_pwd_valid(const char *pwd);
void proloader_relock_hash(const char *salt, const char *pwd, char out[65]);
void proloader_random_hex(char *out, size_t nbytes);

#endif
