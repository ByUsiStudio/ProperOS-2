/* ProperOS 25.0.0 Mobile · 卷组元数据（v2.1）
 * 设计依据：design-proposal/proloader-and-stboot.md §13–§16
 */
#define _GNU_SOURCE
#include "volume.h"
#include <strings.h>

int volume_uuid_ok(const char *s)
{
    if (!s || !*s) return 0;
    size_t n = strlen(s);
    if (n >= 72) return 0;
    if (strstr(s, "..")) return 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.'))
            return 0;
    }
    return 1;
}

int volume_role_valid(const char *s)
{
    return s && (!strcmp(s, "system") || !strcmp(s, "data") || !strcmp(s, "recovery"));
}

int volume_is_system_role(const char *role)
{
    return role && (!strcmp(role, "system") || !strcmp(role, "recovery"));
}

void volume_short_uuid(const char *uuid, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!uuid || !*uuid) { snprintf(out, cap, "legacy"); return; }
    snprintf(out, cap, "%.8s", uuid);
}

void volume_state_relpath(const char *volume_uuid, char *out, size_t cap)
{
    if (out == NULL || cap == 0) return;
    if (volume_uuid_ok(volume_uuid))
        snprintf(out, cap, "proloader/volumes/%s/slotstate", volume_uuid);
    else
        snprintf(out, cap, "proloader/slotstate");
}

int volume_state_path(const char *esp_mnt, const char *volume_uuid,
                      char *out, size_t cap)
{
    if (!esp_mnt || !out || cap == 0) return -1;
    char rel[PATH_MAX_LEN];
    volume_state_relpath(volume_uuid, rel, sizeof(rel));
    if (snprintf(out, cap, "%s/%s", esp_mnt, rel) >= (int)cap) return -1;
    return 0;
}

int volume_read_conf(const char *mounted_root, volume_t *v)
{
    if (!v) return -1;
    memset(v, 0, sizeof(*v));
    if (!mounted_root || !*mounted_root) mounted_root = "/";
    char path[PATH_MAX_LEN];
    if (!strcmp(mounted_root, "/"))
        snprintf(path, sizeof(path), "/etc/properos/volume.conf");
    else
        snprintf(path, sizeof(path), "%s/etc/properos/volume.conf", mounted_root);

    kvlist_t c;
    if (kv_load(&c, path) < 0) {
        snprintf(v->role, sizeof(v->role), "unknown");
        return -1;
    }
    v->has_conf = 1;
    const char *s;
    s = kv_get(&c, "role", "");
    snprintf(v->role, sizeof(v->role), "%s", volume_role_valid(s) ? s : "unknown");
    s = kv_get(&c, "volume_uuid", "");
    snprintf(v->volume_uuid, sizeof(v->volume_uuid), "%s", volume_uuid_ok(s) ? s : "");
    snprintf(v->pair_data_uuid, sizeof(v->pair_data_uuid), "%s",
             kv_get(&c, "pair_data_uuid", ""));
    snprintf(v->pair_system_uuid, sizeof(v->pair_system_uuid), "%s",
             kv_get(&c, "pair_system_uuid", ""));
    snprintf(v->version, sizeof(v->version), "%s", kv_get(&c, "version", ""));
    snprintf(v->arch, sizeof(v->arch), "%s", kv_get(&c, "arch", ""));
    snprintf(v->slot, sizeof(v->slot), "%s", kv_get(&c, "slot", ""));
    snprintf(v->kernel, sizeof(v->kernel), "%s", kv_get(&c, "kernel", ""));
    snprintf(v->initrd, sizeof(v->initrd), "%s", kv_get(&c, "initrd", ""));
    snprintf(v->bootloader, sizeof(v->bootloader), "%s", kv_get(&c, "bootloader", ""));
    snprintf(v->schema, sizeof(v->schema), "%s", kv_get(&c, "schema", ""));
    kv_free(&c);
    return 0;
}

static int uevent_value(const char *ue, const char *key, char *out, size_t cap)
{
    if (!ue || !key || !out || cap == 0) return -1;
    size_t kl = strlen(key);
    const char *p = ue;
    while (p && *p) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t i = 0;
            while (v[i] && v[i] != '\n' && v[i] != '\r' && i + 1 < cap) {
                out[i] = v[i];
                i++;
            }
            out[i] = '\0';
            return 0;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return -1;
}

int volume_dev_by_partuuid(const char *uuid, char *out, size_t outlen)
{
    if (!uuid || !*uuid || !out || outlen == 0) return -1;
    DIR *d = opendir("/sys/class/block");
    if (!d) return -1;
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char path[PATH_MAX_LEN];
        snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", de->d_name);
        char *ue = read_file(path, NULL);
        if (!ue) continue;
        char pu[72] = "";
        if (uevent_value(ue, "PARTUUID", pu, sizeof(pu)) == 0 &&
            !strcasecmp(pu, uuid)) {
            snprintf(out, outlen, "/dev/%s", de->d_name);
            found = 0;
            free(ue);
            break;
        }
        free(ue);
    }
    closedir(d);
    return found;
}

int volume_scan(volume_t *out, int max)
{
    if (!out || max <= 0) return 0;
    DIR *d = opendir("/sys/class/block");
    if (!d) return 0;

    mkdir_p("/run/properos-volumes", 0755);
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) && n < max) {
        if (de->d_name[0] == '.') continue;

        char upath[PATH_MAX_LEN];
        snprintf(upath, sizeof(upath), "/sys/class/block/%s/uevent", de->d_name);
        char *ue = read_file(upath, NULL);
        if (!ue) continue;

        char partname[48] = "", partuuid[48] = "";
        uevent_value(ue, "PARTNAME", partname, sizeof(partname));
        uevent_value(ue, "PARTUUID", partuuid, sizeof(partuuid));
        free(ue);

        /* 只关心 ProperOS 的卷分区；不是 properos-system/-data/-recovery 的
         * 分区一律忽略，避免误把用户任意分区挂起来读配置。 */
        if (strcmp(partname, "properos-system") &&
            strcmp(partname, "properos-data") &&
            strcmp(partname, "properos-recovery"))
            continue;

        volume_t v;
        memset(&v, 0, sizeof(v));
        snprintf(v.device, sizeof(v.device), "/dev/%.*s",
                 (int)sizeof(v.device) - 6, de->d_name);
        snprintf(v.partname, sizeof(v.partname), "%s", partname);
        snprintf(v.partuuid, sizeof(v.partuuid), "%s", partuuid);
        snprintf(v.role, sizeof(v.role), "unknown");

        char mnt[PATH_MAX_LEN];
        snprintf(mnt, sizeof(mnt), "/run/properos-volumes/v%d", n);
        if (mkdir_p(mnt, 0755) < 0) continue;

        int mounted = 0;
        static const char *const fss[] = { "ext4", "btrfs", "f2fs" };
        for (size_t i = 0; i < ARRAY_LEN(fss); i++) {
            if (mount(v.device, mnt, fss[i],
                      MS_RDONLY | MS_NOSUID | MS_NODEV, NULL) == 0) {
                mounted = 1;
                break;
            }
        }
        if (mounted) {
            volume_t rv;
            if (volume_read_conf(mnt, &rv) == 0) {
                /* uevent 的身份字段（device/partname/partuuid）以扫描结果为准 */
                snprintf(rv.device, sizeof(rv.device), "%s", v.device);
                snprintf(rv.partname, sizeof(rv.partname), "%s", v.partname);
                snprintf(rv.partuuid, sizeof(rv.partuuid), "%s", v.partuuid);
                v = rv;
            }
            umount2(mnt, MNT_DETACH);
        }

        out[n++] = v;
    }
    closedir(d);

    /* /sys/class/block 的枚举顺序不稳定：按设备名排序，保证默认卷与菜单稳定 */
    for (int i = 1; i < n; i++) {
        volume_t key = out[i];
        int j = i - 1;
        while (j >= 0 && strcmp(out[j].device, key.device) > 0) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = key;
    }
    return n;
}

int volume_find_uuid(const volume_t *v, int n, const char *uuid)
{
    if (!v || !uuid || !*uuid) return -1;
    for (int i = 0; i < n; i++) {
        if (v[i].volume_uuid[0] && !strcasecmp(v[i].volume_uuid, uuid)) return i;
    }
    return -1;
}

int volume_find_selector(const volume_t *v, int n, const char *selector)
{
    if (!v || !selector || !*selector) return -1;

    int i = volume_find_uuid(v, n, selector);
    if (i >= 0) return i;

    char *resolved = realpath(selector, NULL);
    const char *real = resolved ? resolved : selector;
    for (i = 0; i < n; i++) {
        if (!strcmp(real, v[i].device)) {
            free(resolved);
            return i;
        }
    }
    free(resolved);
    for (i = 0; i < n; i++) {
        if (v[i].partuuid[0] && !strcasecmp(selector, v[i].partuuid)) return i;
    }
    return -1;
}

int volume_resolve_data(const volume_t *v, int n, const volume_t *sys,
                        char *out, size_t cap)
{
    if (!v || !sys || !out || cap == 0) return -1;
    out[0] = '\0';

    if (sys->pair_data_uuid[0]) {
        /* 1) 配对数据卷就在扫描结果里：必须是 role=data */
        for (int i = 0; i < n; i++) {
            if (v[i].partuuid[0] && !strcasecmp(v[i].partuuid, sys->pair_data_uuid)) {
                if (strcmp(v[i].role, "data")) return -1;
                snprintf(out, cap, "%s", v[i].device);
                return 0;
            }
        }
        /* 2) 按 PARTUUID 解析设备；并确认它不是另一个系统/恢复卷 */
        if (volume_dev_by_partuuid(sys->pair_data_uuid, out, cap) == 0) {
            for (int i = 0; i < n; i++) {
                if (!strcmp(v[i].device, out) && strcmp(v[i].role, "data")) {
                    out[0] = '\0';
                    return -1;
                }
            }
            return 0;
        }
        /* 3) 兼容把设备路径直接写进 pair_data_uuid 的旧配置 */
        if (sys->pair_data_uuid[0] == '/' && path_exists(sys->pair_data_uuid)) {
            for (int i = 0; i < n; i++) {
                if (!strcmp(v[i].device, sys->pair_data_uuid) &&
                    strcmp(v[i].role, "data"))
                    return -1;
            }
            snprintf(out, cap, "%s", sys->pair_data_uuid);
            return 0;
        }
        return -1;
    }

    /* 系统卷没写 pair_data_uuid：用数据卷的 pair_system_uuid 反查配对 */
    for (int i = 0; i < n; i++) {
        if (strcmp(v[i].role, "data")) continue;
        if (!v[i].pair_system_uuid[0]) continue;
        if ((sys->volume_uuid[0] &&
             !strcasecmp(v[i].pair_system_uuid, sys->volume_uuid)) ||
            (sys->partuuid[0] &&
             !strcasecmp(v[i].pair_system_uuid, sys->partuuid))) {
            snprintf(out, cap, "%s", v[i].device);
            return 0;
        }
    }
    return -1;
}
