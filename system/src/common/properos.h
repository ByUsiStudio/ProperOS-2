/* ProperOS 25.0.0 Mobile · 公共运行时工具
 * 开发者：ByUsi Studio · 北啊呢
 */
#ifndef PROPEROS_COMMON_H
#define PROPEROS_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <time.h>
#include <dirent.h>
#include <signal.h>

#define PROPEROS_VERSION "25.0.0"
#define PROPEROS_CODENAME "Mobile"
#define PROPEROS_VENDOR "ByUsi Studio"
#define PROPEROS_AUTHOR "北啊呢"
#define PROPEROS_GF_EMAIL "support@byusistudio.fun"
#define PROPEROS_EMAIL "properos@byusistudio.fun"

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define PATH_MAX_LEN 512

/* /data 布局版本（H8）：写入 /data/schema，回滚到旧系统时用于协商。
 * 旧系统读到更高版本不会去解析新格式，而是进入安全模式。
 *
 * 1 → 2：新增 /data/overlay/<slot>/usr（apt 安装文件的可写层）。
 *        旧系统不认识它，会看到「dpkg 数据库说装了、/usr 里却没有」，
 *        所以靠版本号把它们拦到安全模式，而不是让它们带病启动。 */
#define PROPEROS_DATA_SCHEMA 2

/* ---------- 日志 ---------- */
void plog_open(const char *ident);
void plog(int level, const char *fmt, ...);
/* 第二输出目标（M2：ProLoader 把引导日志转存 ESP）。
 * 回调收到完整一行（含换行），实现方不得阻塞或再次打日志。 */
typedef void (*plog_line_fn)(const char *line);
void plog_set_line_sink(plog_line_fn fn);
#define LOG_ERR  0
#define LOG_WARN 1
#define LOG_INFO 2
#define LOG_DBG  3
extern int plog_level;
#define err(...)  plog(LOG_ERR,  __VA_ARGS__)
#define warn(...) plog(LOG_WARN, __VA_ARGS__)
#define info(...) plog(LOG_INFO, __VA_ARGS__)
#define dbg(...)  do { if (plog_level >= LOG_DBG) plog(LOG_DBG, __VA_ARGS__); } while (0)

/* ---------- 内存 ---------- */
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xasprintf(const char *fmt, ...);

/* ---------- 文件 ---------- */
char *read_file(const char *path, size_t *len_out);   /* 失败返回 NULL */
int   write_file(const char *path, const char *data, size_t len);
/* 显式 mode：调用方需要 0600 的密钥/哈希文件时不能用固定 0644 的 write_file */
int   write_file_mode(const char *path, const char *data, size_t len, mode_t mode);
int   write_file_atomic(const char *path, const char *data, size_t len);
int   write_file_atomic_mode(const char *path, const char *data, size_t len, mode_t mode);
int   file_exists(const char *path);
int   dir_exists(const char *path);
int   path_exists(const char *path);   /* 任意类型，含块设备节点 */
int   mkdir_p(const char *path, mode_t mode);
char *trim(char *s);
int   copy_file(const char *src, const char *dst, mode_t mode);
int   copy_tree(const char *src, const char *dst);

/* ---------- 配置（key=value） ---------- */
typedef struct {
    char *key;
    char *val;
} kv_t;

typedef struct {
    kv_t  *items;
    size_t n;
} kvlist_t;

int         kv_load(kvlist_t *l, const char *path);
const char *kv_get(const kvlist_t *l, const char *key, const char *def);
int         kv_get_int(const kvlist_t *l, const char *key, int def);
void        kv_free(kvlist_t *l);
int         kv_save(const kvlist_t *l, const char *path);
int         kv_set(kvlist_t *l, const char *key, const char *val);

/* ---------- 命令执行 ---------- */
int run_cmd(char *const argv[]);                  /* 返回退出码，-1 表示启动失败 */
int run_cmd_quiet(char *const argv[]);
int run_shell(const char *cmd);

/* ---------- 挂载辅助 ---------- */
int mount_ensure(const char *src, const char *target, const char *fstype,
                 unsigned long flags, const char *data);
/* 重新挂载已挂载点（用于 ESP 的 ro <-> rw 切换）；flags 不含 MS_REMOUNT */
int mount_remount(const char *target, unsigned long flags, const char *data);
int umount_all(const char *target);
int is_mountpoint(const char *path);
/* 以 /proc/self/mountinfo 为准判断挂载状态：
 * 目录存在不代表已挂载（H6），st_dev 比较对 bind mount 也会误判。 */
int mountinfo_mounted(const char *target);
int wait_for_path(const char *path, int timeout_ms);

/* ---------- 设备标识 ---------- */
/* 读取稳定的硬件唯一标识：SoC/设备树序列号 > DMI UUID > eMMC CID > machine-id。
 * 成功返回 0 并把标识写入 out；全部缺失返回 -1。
 * 注意：不要用随机数或临时 /run 内容，否则设备码每次重启都会变。 */
int   properos_hwid(char *out, size_t cap);

/* ---------- 杂项 ---------- */
const char *human_size(uint64_t bytes, char *buf, size_t buflen);
int   parse_bool(const char *s, int def);
void  sleep_ms(int ms);

#endif /* PROPEROS_COMMON_H */
