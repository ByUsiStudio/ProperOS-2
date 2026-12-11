/* ProperOS 25.0.0 Mobile · prosd 属性后端
 *
 * 只读 /sys 与 /proc、只写 sysfs 中已被明确允许的少数节点。
 * 这一层没有阻塞调用、不 fork、不拼命令；需要外部命令的键（音量）
 * 走 backends.c 的异步任务，避免卡住事件循环。
 */
#define _GNU_SOURCE
#include "prosd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <sys/statvfs.h>

static int read_i64_file(const char *path, int64_t *out)
{
    char buf[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';

    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (end == buf) return -1;
    *out = (int64_t)v;
    return 0;
}

static int write_i64_file(const char *path, int64_t v)
{
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%lld\n", (long long)v);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t w = write(fd, buf, (size_t)n);
    close(fd);
    return (w == n) ? 0 : -1;
}

/* 读取文件首个单词（用于 "Charging" / "up" 这类枚举） */
static int read_word(const char *path, char *out, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';

    size_t i = 0;
    while (i < (size_t)n && buf[i] != '\n' && buf[i] != ' ' && buf[i] != '\r' && i + 1 < cap) {
        out[i] = buf[i];
        i++;
    }
    out[i] = '\0';
    return i ? 0 : -1;
}

static int dir_has_entry(const char *path, const char *skip)
{
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *de;
    int found = 0;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        if (skip && !strcmp(de->d_name, skip)) continue;
        found = 1;
        break;
    }
    closedir(d);
    return found;
}

/* ---------------- 背光 ---------------- */

static int backlight_paths(char *bp, size_t bcap, char *mp, size_t mcap, int64_t *max_out)
{
    DIR *d = opendir("/sys/class/backlight");
    if (!d) return -1;

    int rc = -1;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        snprintf(bp, bcap, "/sys/class/backlight/%s/brightness", de->d_name);
        snprintf(mp, mcap, "/sys/class/backlight/%s/max_brightness", de->d_name);
        if (read_i64_file(mp, max_out) == 0 && *max_out > 0) { rc = 0; break; }
    }
    closedir(d);
    return rc;
}

static int brightness_get(int64_t *out)
{
    char bp[256], mp[256];
    int64_t max = 0, raw = 0;
    if (backlight_paths(bp, sizeof(bp), mp, sizeof(mp), &max) < 0) return PS_ENOSUPPORT;
    if (read_i64_file(bp, &raw) < 0) return PS_ENOSUPPORT;
    if (raw < 0) raw = 0;
    if (raw > max) raw = max;
    *out = (raw * 100 + max / 2) / max;
    return PS_OK;
}

static int brightness_set(int64_t pct, int64_t *stored)
{
    char bp[256], mp[256];
    int64_t max = 0;
    if (backlight_paths(bp, sizeof(bp), mp, sizeof(mp), &max) < 0) return PS_ENOSUPPORT;
    /* 越界一律 E_INVAL，不静默截断：调用方传错了要能看见 */
    if (pct < 0 || pct > 100) return PS_EINVAL;

    int64_t raw = max * pct / 100;
    if (raw < 1) raw = 1;              /* 0 会让部分面板黑屏且难以恢复 */
    if (raw > max) raw = max;
    if (write_i64_file(bp, raw) < 0) return PS_EINTERNAL;

    if (stored) *stored = (raw * 100 + max / 2) / max;
    return PS_OK;
}

/* ---------------- 电池 ---------------- */

static int battery_read(int64_t *cap, int64_t *status)
{
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return PS_ENOSUPPORT;

    int rc = PS_ENOSUPPORT;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;

        char type[64], path[256], word[64];
        snprintf(path, sizeof(path), "/sys/class/power_supply/%s/type", de->d_name);
        if (read_word(path, type, sizeof(type)) < 0 || strcasecmp(type, "Battery")) continue;

        int64_t c = 0;
        snprintf(path, sizeof(path), "/sys/class/power_supply/%s/capacity", de->d_name);
        if (read_i64_file(path, &c) < 0) continue;
        if (c < 0) c = 0;
        if (c > 100) c = 100;
        *cap = c;

        int64_t s = PRO_BATT_UNKNOWN;
        snprintf(path, sizeof(path), "/sys/class/power_supply/%s/status", de->d_name);
        if (read_word(path, word, sizeof(word)) == 0) {
            if (!strcasecmp(word, "Charging")) s = PRO_BATT_CHARGING;
            else if (!strcasecmp(word, "Discharging")) s = PRO_BATT_DISCHARGING;
            else if (!strcasecmp(word, "Full")) s = PRO_BATT_FULL;
            else if (!strcasecmp(word, "Not")) s = PRO_BATT_NOT_CHARGING;
        }
        *status = s;
        rc = PS_OK;
        break;
    }
    closedir(d);
    return rc;
}

/* ---------------- 网络 / 温度 / 存储 ---------------- */

static int net_link(int64_t *out)
{
    DIR *d = opendir("/sys/class/net");
    if (!d) return PS_ENOSUPPORT;

    int64_t up = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || !strcmp(de->d_name, "lo")) continue;
        char path[256], state[32];
        snprintf(path, sizeof(path), "/sys/class/net/%s/operstate", de->d_name);
        if (read_word(path, state, sizeof(state)) == 0 && !strcasecmp(state, "up")) {
            up = 1;
            break;
        }
    }
    closedir(d);
    *out = up;
    return PS_OK;
}

static int temp_celsius(int64_t *out)
{
    DIR *d = opendir("/sys/class/thermal");
    if (!d) return PS_ENOSUPPORT;

    int64_t best = 0;
    int found = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "thermal_zone", 12)) continue;
        char path[256];
        int64_t milli = 0;
        snprintf(path, sizeof(path), "/sys/class/thermal/%s/temp", de->d_name);
        if (read_i64_file(path, &milli) < 0) continue;
        if (!found || milli > best) best = milli;
        found = 1;
    }
    closedir(d);
    if (!found) return PS_ENOSUPPORT;
    *out = best / 1000;
    return PS_OK;
}

static int storage_free(int64_t *out)
{
    struct statvfs vfs;
    if (statvfs("/data", &vfs) < 0) return PS_ENOSUPPORT;
    uint64_t bytes = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
    *out = (int64_t)(bytes / (1024 * 1024));   /* MiB */
    return PS_OK;
}

/* ---------------- 对外 ---------------- */

int sys_read_local(int key, int64_t *out)
{
    if (!out) return PS_EINVAL;

    switch (key) {
    case PRO_BRIGHTNESS:
        return brightness_get(out);

    case PRO_BATTERY_CAP: {
        int64_t cap = 0, st = 0;
        int rc = battery_read(&cap, &st);
        if (rc == PS_OK) *out = cap;
        return rc;
    }
    case PRO_BATTERY_STATUS: {
        int64_t cap = 0, st = 0;
        int rc = battery_read(&cap, &st);
        if (rc == PS_OK) *out = st;
        return rc;
    }
    case PRO_NET_LINK:
        return net_link(out);
    case PRO_TEMP:
        return temp_celsius(out);
    case PRO_STORAGE_FREE:
        return storage_free(out);

    case PRO_SCREEN_ON: {
        int64_t pct = 0;
        int rc = brightness_get(&pct);
        if (rc != PS_OK) return rc;
        *out = pct > 0 ? 1 : 0;
        return PS_OK;
    }
    case PRO_UPTIME: {
        char buf[64];
        int fd = open("/proc/uptime", O_RDONLY | O_CLOEXEC);
        if (fd < 0) return PS_ENOSUPPORT;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) return PS_ENOSUPPORT;
        buf[n] = '\0';
        *out = (int64_t)strtod(buf, NULL);
        return PS_OK;
    }
    case PRO_MEM_AVAIL: {
        int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
        if (fd < 0) return PS_ENOSUPPORT;
        char *txt = (char *)malloc(8192);
        if (!txt) { close(fd); return PS_EINTERNAL; }
        ssize_t n = read(fd, txt, 8191);
        close(fd);
        if (n <= 0) { free(txt); return PS_ENOSUPPORT; }
        txt[n] = '\0';

        int64_t kb = -1;
        char *save = NULL;
        for (char *line = strtok_r(txt, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            if (strncmp(line, "MemAvailable:", 13)) continue;
            kb = strtoll(line + 13, NULL, 10);
            break;
        }
        free(txt);
        if (kb < 0) return PS_ENOSUPPORT;
        *out = kb / 1024;                      /* MiB */
        return PS_OK;
    }
    case PRO_MODEL_ID:
        /* 机型是字符串，SYS_GET 的返回值是 i64；留给 M2 的 STR 响应，
         * 现在明确回 E_NOSUPPORT，不返回伪造的 0。 */
        return PS_ENOSUPPORT;
    default:
        return PS_EINVAL;
    }
}

int sys_write_local(int key, int64_t v)
{
    switch (key) {
    case PRO_BRIGHTNESS:
        return brightness_set(v, NULL);
    default:
        /* 音量走外部后端；其余键不可写 */
        return PS_ENOSUPPORT;
    }
}

uint32_t sys_caps(void)
{
    uint32_t caps = 0;
    char bp[256], mp[256];
    int64_t max = 0;

    if (backlight_paths(bp, sizeof(bp), mp, sizeof(mp), &max) == 0) {
        caps |= 1u << (PRO_BRIGHTNESS - 1);
        caps |= 1u << (PRO_SCREEN_ON - 1);
    }
    if (backend_has_wpctl()) caps |= 1u << (PRO_VOLUME - 1);
    if (dir_has_entry("/sys/class/power_supply", NULL)) {
        caps |= 1u << (PRO_BATTERY_CAP - 1);
        caps |= 1u << (PRO_BATTERY_STATUS - 1);
    }
    if (dir_has_entry("/sys/class/net", "lo")) caps |= 1u << (PRO_NET_LINK - 1);
    if (dir_has_entry("/sys/class/thermal", "cooling_device")) caps |= 1u << (PRO_TEMP - 1);
    caps |= 1u << (PRO_STORAGE_FREE - 1);
    caps |= 1u << (PRO_UPTIME - 1);
    caps |= 1u << (PRO_MEM_AVAIL - 1);
    return caps;
}
