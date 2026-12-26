/* ProperOS 25.0.0 Mobile · 卷组元数据（v2.1）
 *
 * volume.conf 的读取、卷组枚举、角色过滤、配对解析与槽状态路径。
 * ProLoader / StBoot / bootctl 共用；不依赖 udev，initramfs 中也能工作。
 */
#ifndef PROPEROS_VOLUME_H
#define PROPEROS_VOLUME_H

#include "properos.h"

#define VOLUME_MAX        32
/* volume.conf 自身的元数据格式版本（设计稿 §13.2 示例为 3）。
 * 与 /data/schema（PROPEROS_DATA_SCHEMA，数据布局版本）是两回事。 */
#define PROPEROS_VOLUME_SCHEMA 3

typedef struct {
    char device[64];          /* /dev/vda2 */
    char partname[48];        /* PARTNAME=properos-system / -data / -recovery */
    char partuuid[48];        /* PARTUUID，供 PARTUUID 解析与配对 */
    char role[16];            /* system / data / recovery / unknown */
    char volume_uuid[72];     /* 卷组 UUID（system 卷为系统文件系统 UUID） */
    char pair_data_uuid[72];  /* system 卷配对的数据卷 PARTUUID */
    char pair_system_uuid[72];/* data 卷配对的系统卷 volume_uuid */
    char version[32];
    char arch[16];
    char slot[8];
    char kernel[128];
    char initrd[128];
    char bootloader[128];
    char schema[16];
    int  has_conf;            /* 是否读到 volume.conf */
} volume_t;

int  volume_uuid_ok(const char *s);
int  volume_role_valid(const char *s);
int  volume_is_system_role(const char *role);   /* system 或 recovery */
void volume_short_uuid(const char *uuid, char *out, size_t cap);

/* 槽状态路径：有卷组 UUID 时按卷隔离，旧式无元数据卷回退到全局 slotstate。
 * relpath 相对于 ESP 挂载点；state_path 返回含 ESP 前缀的绝对路径。 */
void volume_state_relpath(const char *volume_uuid, char *out, size_t cap);
int  volume_state_path(const char *esp_mnt, const char *volume_uuid,
                       char *out, size_t cap);

/* 解析 PARTNAME=properos-system/-data/-recovery 的块设备并按只读方式挂载，
 * 读取 <mnt>/etc/properos/volume.conf。扫描失败/挂载失败不会阻断启动。 */
int  volume_scan(volume_t *out, int max);
int  volume_read_conf(const char *mounted_root, volume_t *v);
int  volume_dev_by_partuuid(const char *uuid, char *out, size_t outlen);

int  volume_find_uuid(const volume_t *v, int n, const char *uuid);
int  volume_find_selector(const volume_t *v, int n, const char *selector);
/* 选中 system 卷对应的数据卷设备：优先 pair_data_uuid，再按 data 卷的
 * pair_system_uuid 反查；只接受 role=data 的卷，避免把系统卷当数据卷挂载。 */
int  volume_resolve_data(const volume_t *v, int n, const volume_t *sys,
                         char *out, size_t cap);

#endif /* PROPEROS_VOLUME_H */
