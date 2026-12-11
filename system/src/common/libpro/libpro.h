/* libpro.h — ProperOS 应用访问系统属性的唯一入口
 *
 * 应用只调 libpro：不读写 sysfs、不拼 shell 命令、不直接连 socket。
 * 内部按方法前缀路由：sys.* / cfg.* / perm.* → ProSD，svc.* → properd（后续）。
 *
 * 并发模型：ctl 连接由互斥保护，可多线程调用；事件订阅（sub 连接）在 M2 提供。
 * 返回约定：0 成功，负数 = -pro_err；pro_init 例外（0 可写 / 1 只读降级 / <0 错误）。
 *
 * 开发者：ByUsi Studio · 北啊呢
 */
#ifndef LIBPRO_H
#define LIBPRO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PRO_OK = 0,
    PRO_EPERM = 1,
    PRO_EINVAL = 2,
    PRO_ENOSUPPORT = 3,
    PRO_ETIMEOUT = 4,
    PRO_EBUSY = 5,
    PRO_ENOTFOUND = 6,
    PRO_EINTERNAL = 7,
    PRO_EDENIED = 8,
    PRO_ECOOLDOWN = 9
} pro_err;

/* 与 prosd.h 共用同一套键值；先定义保护宏，避免 libpro.c 里重复定义 */
#define PRO_KEY_VALUES_DEFINED 1

typedef enum {
    PRO_BRIGHTNESS = 1,
    PRO_VOLUME,
    PRO_BATTERY_CAP,
    PRO_BATTERY_STATUS,
    PRO_NET_LINK,
    PRO_TEMP,
    PRO_STORAGE_FREE,
    PRO_SCREEN_ON,
    PRO_UPTIME,
    PRO_MEM_AVAIL,
    PRO_MODEL_ID
} pro_key;

/* 连接生命周期 */
int  pro_init(const char *app_id_hint);   /* 0=可写模式，1=只读降级，<0=错误 */
void pro_fini(void);
int  pro_ping(uint32_t *caps);            /* 顺带探测重连 */
int  pro_available(void);                 /* 1=ctl 可用 */

/* 属性：pro_get_int 命中 500ms 缓存；pro_set_int 成功后立即失效 */
int  pro_get_int(pro_key k, int *out);
int  pro_set_int(pro_key k, int v);
int  pro_get_many(uint64_t mask, int *vals);   /* vals[key] 为 -1 表示该键不可用 */

/* 配置（M2 落地；当前返回 -PRO_ENOSUPPORT） */
int  pro_cfg_get_str(const char *key, char *buf, size_t n);
int  pro_cfg_set_str(const char *key, const char *val);

/* 事件（M2）：回调在 pro_poll() 内执行，不可重入、不可调用 pro_poll */
typedef void (*pro_ev_cb)(pro_key k, int v, void *ud);
int  pro_subscribe(uint64_t mask, pro_ev_cb cb, void *ud);
int  pro_poll(int timeout_ms);

/* 权限：pro_perm_request 可能阻塞 ≤15s（M3），仅允许主线程调用 */
int  pro_perm_check(const char *perm);                 /* 1/0/-1（未决或错误） */
int  pro_perm_request(const char *perm, int *granted);

/* 电话：号码字符集 ^[0-9+*#]{1,32}$，服务端校验后固定 argv 调 mmcli */
int  pro_phone_dial(const char *number);

/* 日志：永不阻塞、永不失败；连不上时退化为 stderr */
void pro_log(int level, const char *fmt, ...);

/* 仅供 papp 使用：在 pivot_root 之后、setuid 之前注册沙箱根。
 * 其他进程调用会被 ProSD 以 E_PERM 拒绝。 */
int  pro_register(const char *app_id, uint64_t root_dev, uint64_t root_ino);

#ifdef __cplusplus
}
#endif

#endif /* LIBPRO_H */
