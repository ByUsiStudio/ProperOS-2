/* ProperOS 25.0.0 Mobile · prosd
 *
 * ProSD = ProperOS System Daemon：系统属性、配置、运行时权限、事件的唯一写者与裁决者。
 * 本头文件是服务端与 libpro 共用的协议定义（帧、TLV、错误码、方法表）。
 *
 * 设计约束（见 design-proposal/prosd-libpro.md）：
 *   - 单线程 epoll 事件循环，任何阻塞操作必须有超时
 *   - 协议层不存在「执行命令」opcode，外部命令固定 argv、不经过 shell
 *   - 每条消息取 SCM_CREDENTIALS，主体按沙箱根 inode 判定，默认 deny
 */
#ifndef PROSD_H
#define PROSD_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

/* ---------- 运行时路径 ---------- */
#define PROSD_RUN_DIR    "/run/prosd"
#define PROSD_CTL_SOCK   PROSD_RUN_DIR "/ctl.sock"
#define PROSD_SUB_SOCK   PROSD_RUN_DIR "/sub.sock"
#define PROSD_LOG_SOCK   PROSD_RUN_DIR "/log.sock"

#ifndef PROSD_STATE_DIR
#define PROSD_STATE_DIR  "/data/etc/properos"
#endif
#define PROSD_PERM_DB    PROSD_STATE_DIR "/perm.db"
#define PROSD_RATE_DB    PROSD_STATE_DIR "/rate.db"
#define PROSD_CFG_DB     PROSD_STATE_DIR "/config.db"
#define PROSD_CFG_BAK    PROSD_CFG_DB ".bak"
#define PROSD_CFG_SCHEMA 1
#define PROSD_AUDIT_LOG  "/data/log/audit.log"
#define PROSD_APP_DIR    "/data/apps"

/* 配置键/值上限（与 config.db record 布局一致） */
#define CFG_KEY_MAX      64
#define CFG_VAL_MAX      192

/* ---------- 帧协议 ---------- */
#define PS_MAGIC        0x5053
#define PS_VER          1
#define PS_HDR_LEN      14          /* 2+1+1+2+4+4，按字节编码，不依赖结构体对齐 */
#define PS_MAX_PAYLOAD  65536
#define PS_MAX_ARGS     8
#define PS_MAX_STRVAL   4096

enum { PS_REQ = 1, PS_RESP = 2, PS_EVENT = 3 };

/* ---------- 状态码 ---------- */
enum {
    PS_OK = 0,
    PS_EPERM = 1,
    PS_EINVAL = 2,
    PS_ENOSUPPORT = 3,
    PS_ETIMEOUT = 4,
    PS_EBUSY = 5,
    PS_ENOTFOUND = 6,
    PS_EINTERNAL = 7,
    PS_EDENIED = 8,
    PS_ECOOLDOWN = 9
};

/* ---------- 方法表（白名单） ---------- */
enum {
    PS_OP_PING         = 0x0001,
    PS_OP_SYS_GET      = 0x0101,
    PS_OP_SYS_SET      = 0x0102,
    PS_OP_SYS_GET_MANY = 0x0103,
    PS_OP_CFG_GET      = 0x0201,
    PS_OP_CFG_SET      = 0x0202,
    PS_OP_CFG_DEL      = 0x0203,
    PS_OP_PERM_CHECK   = 0x0301,
    PS_OP_PERM_REQUEST = 0x0302,
    PS_OP_PERM_LIST    = 0x0303,
    PS_OP_PERM_REVOKE  = 0x0304,   /* 仅 root 可发（管理后台/安装器） */
    PS_OP_EV_SUBSCRIBE = 0x0401,
    PS_OP_EV_UNSUB     = 0x0402,
    PS_OP_LOG_WRITE    = 0x0501,
    PS_OP_PHONE_DIAL   = 0x0601,
    PS_OP_REGISTER     = 0x0701,   /* 已废弃：沙箱随 papp 移除，保留 opcode 回 E_NOSUPPORT */
    PS_OP_ERR          = 0x0900
};

/* ---------- TLV 标签 ---------- */
enum { PS_T_KEY = 1, PS_T_IVAL = 2, PS_T_STR = 3, PS_T_MASK = 4, PS_T_RAW = 5 };

/* ---------- 属性键（与 pro_key 保持一致） ---------- */
/* libpro.c 会先包含 libpro.h（其中定义了同名的 pro_key 枚举），
 * 这里用宏保护，保证同一编译单元内只定义一次。 */
#ifndef PRO_KEY_VALUES_DEFINED
#define PRO_KEY_VALUES_DEFINED
enum {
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
};

/* 电池状态取值（PRO_BATTERY_STATUS） */
enum { PRO_BATT_UNKNOWN = 0, PRO_BATT_CHARGING = 1, PRO_BATT_DISCHARGING = 2,
       PRO_BATT_FULL = 3, PRO_BATT_NOT_CHARGING = 4 };
#endif /* PRO_KEY_VALUES_DEFINED */

/* ---------- 权限名（与 opcode 一一对应，未实现的权限不出现） ---------- */
#define PERM_SYS_READ        "sys.read"
#define PERM_SYS_BRIGHTNESS  "sys.brightness.write"
#define PERM_SYS_VOLUME      "sys.volume.write"
#define PERM_CFG_READ        "cfg.read"
#define PERM_CFG_WRITE       "cfg.write"
#define PERM_EV_READ         "ev.read"
#define PERM_LOG_WRITE       "log.write"
#define PERM_PERM_REQUEST    "perm.request"
#define PERM_PHONE_CALL      "phone.call"

/* ---------- TLV 解析 ---------- */
typedef struct {
    uint8_t  tag;
    uint16_t len;
    uint8_t  val[PS_MAX_STRVAL];
} ps_arg;

typedef struct {
    int    n;
    ps_arg a[PS_MAX_ARGS];
} ps_args;

/* 解析请求 payload；opcode 单独返回。返回 PS_OK / PS_EINVAL */
int ps_req_parse(const uint8_t *p, size_t len, uint16_t *opcode, ps_args *out);
int ps_arg_i64(const ps_args *a, int idx, int64_t *out);
int ps_arg_u64(const ps_args *a, int idx, uint64_t *out);
int ps_arg_str(const ps_args *a, int idx, char *buf, size_t cap);

/* ---------- TLV 构造 ---------- */
typedef struct {
    uint16_t status;
    int      nargs;
    int      overflow;
    size_t   len;
    uint8_t  buf[PS_MAX_PAYLOAD];
} ps_wr;

void ps_wr_init(ps_wr *w, uint16_t status);
int  ps_wr_i64(ps_wr *w, int64_t v);
int  ps_wr_str(ps_wr *w, const char *s);
int  ps_wr_mask(ps_wr *w, uint64_t m);
/* key 与 ival 一起回填（SYS_GET 的典型响应） */
int  ps_wr_key(ps_wr *w, uint8_t key, int64_t v);
/* 输出完整 payload；溢出返回 0 */
size_t ps_wr_serialize(ps_wr *w, uint8_t *dst, size_t cap);

/* 构造完整帧；空间不足返回 0 */
size_t ps_frame_build(uint8_t *dst, size_t cap, uint8_t type, uint32_t seq,
                      const uint8_t *payload, size_t len);

/* 单调时钟（CLOCK_BOOTTIME，毫秒）；NTP 跳变不影响超时 */
int64_t ps_now_ms(void);

/* ---------- 外部命令任务（fork + pipe + EPOLLIN，禁止 waitpid 阻塞主循环） ---------- */
typedef void (*ps_job_cb)(int rc, const char *out, size_t outlen, void *ud);

#define PS_JOB_FAIL    (-1)     /* fork/exec 失败 */
#define PS_JOB_TIMEOUT (-2)     /* 超时被 SIGKILL */

void job_init(int epfd);
int  job_spawn(char *const argv[], int timeout_ms, ps_job_cb cb, void *ud);
void job_on_event(int fd, uint32_t events);
void job_tick(int64_t now_ms);
int  job_count(void);

/* ---------- 属性后端 ---------- */
/* 纯文件后端（sysfs/procfs/statvfs），同步、无阻塞 */
int sys_read_local(int key, int64_t *out);
int sys_write_local(int key, int64_t v);
/* 可用能力位图：bit(key-1) */
uint32_t sys_caps(void);

/* 需要外部命令的后端（异步任务） */
int backend_has_wpctl(void);
int backend_volume_get(ps_job_cb cb, void *ud);
int backend_volume_set(int pct, ps_job_cb cb, void *ud);
/* 解析 wpctl get-volume 的输出，得到 0..100；失败返回 -1 */
int backend_parse_volume(const char *out, size_t len, int64_t *pct);

/* ---------- 审计 ---------- */
void audit_init(void);
int  audit_healthy(void);
void audit_write(const char *subject, const char *op, const char *detail, int status);

/* ---------- 权限库 ---------- */
int permdb_init(void);
int permdb_check(const char *pkg, const char *perm);   /* 1=allow 0=deny */
int permdb_set(const char *pkg, const char *signer, const char *perm,
               int decision, int scope);
int permdb_list(const char *pkg, char *out, size_t cap);   /* 逗号分隔 */
int permdb_revoke_all(const char *pkg);
const char *permdb_signer(const char *pkg);

/* ---------- 配置库（M2） ---------- */
int  cfgdb_init(void);
int  cfgdb_healthy(void);
int  cfgdb_key_valid(const char *key);
int  cfgdb_get(const char *key, char *out, size_t cap);
int  cfgdb_set(const char *key, const char *val);
int  cfgdb_del(const char *key);

#endif /* PROSD_H */
