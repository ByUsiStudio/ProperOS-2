/* ProperOS 25.0.0 Mobile · ProLoader
 *
 * 角色：initramfs 中的第一阶段引导器（PID 1）。
 *   1. 建立 /proc /sys /dev /run
 *   2. 解析内核参数与 ESP 上的 proloader.conf
 *   3. A/B 槽选择：失败计数、校验失败自动回滚到另一槽
 *   4. 校验 boot 产物 SHA-256
 *   5. 只读挂载系统分区，移交 StBoot
 *
 * 开发者：ByUsi Studio · 北啊呢
 */
#define _GNU_SOURCE
#include <strings.h>
#include "../common/properos.h"
#include "../common/sha256.h"
#include "../common/unlock_record.h"
#include "../common/ed25519.h"
#include "../common/volume.h"
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/statvfs.h>
#include <sys/select.h>
#include <termios.h>

#define ESP_MNT      "/esp"
#define SYSROOT      "/sysroot"
#define STBOOT_PATH  "/usr/lib/properos/stboot"
#define CONF_PATH    ESP_MNT "/proloader/proloader.conf"
#define STATE_PATH_LEGACY ESP_MNT "/proloader/slotstate"
#define BOOTORDER_PATH    ESP_MNT "/proloader/bootorder.conf"

static kvlist_t g_cfg, g_state;
static char g_cmdline[4096];
static char g_state_path[PATH_MAX_LEN];
static char g_volume_uuid[72];
static char g_volume_dev[64];
static int  g_selected_volume = -1;
static volume_t g_volumes[VOLUME_MAX];
static int  g_volume_count;
static long long g_boot_t0_ms;

/* M4/L4：引导耗时以真实时间毫秒记录，写进 boot.log 与 boot.status。 */
static long long epoch_ms_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void boot_stage(const char *name)
{
    info("boot stage: %s elapsed_ms=%lld", name, epoch_ms_now() - g_boot_t0_ms);
}

static void banner(void)
{
    printf("\n");
    printf("  ProperOS %s %s  -  %s\n", PROPEROS_VERSION, PROPEROS_CODENAME, PROPEROS_VENDOR);
    printf("  ProLoader stage 1/2\n");
    printf("  ------------------------------------------------------------\n");
    fflush(stdout);
}

static void read_cmdline(void)
{
    size_t n = 0;
    char *s = read_file("/proc/cmdline", &n);
    if (s) {
        snprintf(g_cmdline, sizeof(g_cmdline), "%s", s);
        free(s);
        /* /proc/cmdline 以换行结尾；不修剪会让最后一个 key 的值带上 '\n' */
        size_t l = strlen(g_cmdline);
        while (l > 0 && (g_cmdline[l - 1] == '\n' || g_cmdline[l - 1] == '\r' ||
                         g_cmdline[l - 1] == ' ' || g_cmdline[l - 1] == '\t'))
            g_cmdline[--l] = '\0';
    } else {
        g_cmdline[0] = '\0';
    }
}

/* 从 /proc/cmdline 取 key 的值；支持 key=value 与裸 key */
static const char *cmdline_get(const char *key, char *out, size_t outlen)
{
    size_t klen = strlen(key);
    const char *p = g_cmdline;
    while (p && *p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (!strncmp(p, key, klen) && (p[klen] == '=' || p[klen] == ' ' || p[klen] == '\t' ||
                                       p[klen] == '\n' || p[klen] == '\r' || p[klen] == '\0')) {
            if (p[klen] == '=') {
                const char *v = p + klen + 1;
                size_t i = 0;
                while (v[i] && v[i] != ' ' && v[i] != '\t' && v[i] != '\n' &&
                       v[i] != '\r' && i + 1 < outlen) { out[i] = v[i]; i++; }
                out[i] = '\0';
            } else {
                snprintf(out, outlen, "1");
            }
            return out;
        }
        while (*p && *p != ' ') p++;
    }
    return NULL;
}

/* 无 udev 环境下通过 sysfs uevent 解析分区设备节点 */
static int dev_by_partname(const char *name, char *out, size_t outlen)
{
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
        char *line = strstr(ue, "PARTNAME=");
        if (line) {
            line += 9;
            char *e = strchr(line, '\n');
            if (e) *e = '\0';
            if (!strcmp(line, name)) {
                snprintf(out, outlen, "/dev/%s", de->d_name);
                found = 0;
                free(ue);
                break;
            }
        }
        free(ue);
    }
    closedir(d);
    return found;
}

static int dev_by_partuuid(const char *uuid, char *out, size_t outlen)
{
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
        char *line = strstr(ue, "PARTUUID=");
        if (line) {
            line += 9;
            char *e = strchr(line, '\n');
            if (e) *e = '\0';
            if (!strcasecmp(line, uuid)) {
                snprintf(out, outlen, "/dev/%s", de->d_name);
                found = 0;
                free(ue);
                break;
            }
        }
        free(ue);
    }
    closedir(d);
    return found;
}

static int setup_pseudo_fs(void)
{
    mkdir_p("/proc", 0555); mkdir_p("/sys", 0555);
    mkdir_p("/dev", 0755);  mkdir_p("/run", 0755);
    mkdir_p("/tmp", 01777);

    mount_ensure("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    mount_ensure("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    mount_ensure("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755");
    mount_ensure("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755");
    mount_ensure("tmpfs", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777");

    /* 无 udev 时的基础设备节点 */
    const struct { const char *p; int maj, min; mode_t m; } nodes[] = {
        { "/dev/console", 5, 1, 0600 }, { "/dev/null", 1, 3, 0666 },
        { "/dev/zero", 1, 5, 0666 },    { "/dev/tty", 5, 0, 0666 },
        { "/dev/random", 1, 8, 0666 },  { "/dev/urandom", 1, 9, 0666 },
    };
    for (size_t i = 0; i < ARRAY_LEN(nodes); i++) {
        if (access(nodes[i].p, F_OK) == 0) continue;
        mknod(nodes[i].p, S_IFCHR | nodes[i].m, makedev(nodes[i].maj, nodes[i].min));
    }
    return 0;
}

static const char *slot_other(const char *slot)
{
    return strcmp(slot, "a") ? "a" : "b";
}

/* 槽名白名单：cmdline 与 slotstate 里的槽名只能是 a/b。
 * 放任任意字符串会污染 slotstate 键名（<slot>_tries 等）。 */
static int slot_valid(const char *s)
{
    return s && (!strcmp(s, "a") || !strcmp(s, "b"));
}

static int is_hex64(const char *s)
{
    if (strlen(s) != 64) return 0;
    for (const char *p = s; *p; p++) {
        char c = *p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return 0;
    }
    return 1;
}

/* 清单里的文件名白名单：只允许 [A-Za-z0-9._/-]，且不能以 / 开头、
 * 不能含 ".."、不能出现空段。否则 name=../../etc/passwd 会让校验
 * 读取 ESP 之外的文件。 */
static int sums_path_ok(const char *name)
{
    if (!name || !*name || name[0] == '/') return 0;
    if (strstr(name, "..")) return 0;
    const char *seg = name;
    for (const char *p = name; ; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\0' || c == '/') {
            if (p == seg) return 0;          /* 空段（"a//b" 或结尾 "/"） */
            if (c == '\0') break;
            seg = p + 1;
            continue;
        }
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

#ifdef PROPEROS_BOOT_PUBKEY
/* 64 位十六进制公钥 -> 32 字节 */
static int hex32_decode(const char *hex, uint8_t out[32])
{
    if (!hex || strlen(hex) != 64) return -1;
    for (int i = 0; i < 32; i++) {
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
#endif /* PROPEROS_BOOT_PUBKEY */

/* SHA256SUMS 的 Ed25519 分离签名（M3/L1）。
 * 规则：存在 .sig 就必须验签通过；require_sig=1 时缺 .sig 也算失败。
 * 信任根是编译进 ProLoader 的公钥，私钥不在设备上。 */
static int verify_sums_signature(const char *slot, const char *raw, size_t len,
                                 char *reason, size_t reasonlen)
{
    char sigpath[PATH_MAX_LEN];
    snprintf(sigpath, sizeof(sigpath), ESP_MNT "/slots/%s/SHA256SUMS.sig", slot);

    int need = parse_bool(kv_get(&g_cfg, "require_sig", "0"), 0) ||
               parse_bool(kv_get(&g_state, "require_sig", "0"), 0);

    if (!file_exists(sigpath)) {
        if (need) {
            snprintf(reason, reasonlen, "missing SHA256SUMS.sig");
            return -1;
        }
        dbg("slot %s has no signature (require_sig=0), skipping", slot);
        return 0;
    }

#ifdef PROPEROS_BOOT_PUBKEY
    uint8_t pk[32], sig[64];
    if (hex32_decode(PROPEROS_BOOT_PUBKEY, pk) < 0) {
        snprintf(reason, reasonlen, "invalid embedded boot public key");
        return -1;
    }

    size_t slen = 0;
    char *s = read_file(sigpath, &slen);
    if (!s || slen != 64) {
        free(s);
        snprintf(reason, reasonlen, "invalid SHA256SUMS.sig");
        return -1;
    }
    memcpy(sig, s, 64);
    free(s);

    if (ed25519_verify(pk, raw, len, sig) != 0) {
        snprintf(reason, reasonlen, "SHA256SUMS signature mismatch");
        return -1;
    }
    info("slot %s signature verified", slot);
    return 0;
#else
    /* 构建时没生成密钥：签名文件来路不明，绝不能当成通过 */
    snprintf(reason, reasonlen, "signed manifest but no embedded public key");
    return -1;
#endif
}

/* 校验 /esp/slots/<slot>/SHA256SUMS 中列出的全部文件。
 * 收紧规则（C5/M1）：
 *   - 清单必须包含 Image 与 initramfs.img；
 *   - 文件名走白名单，拒绝路径穿越；
 *   - 行数上限 64、单行上限 512 字节、哈希必须是 64 位十六进制。 */
static int verify_slot(const char *slot, char *reason, size_t reasonlen)
{
    if (!parse_bool(kv_get(&g_cfg, "verify", "1"), 1)) {
        dbg("verify disabled, skipping slot %s", slot);
        return 0;
    }

    char sums[PATH_MAX_LEN];
    snprintf(sums, sizeof(sums), ESP_MNT "/slots/%s/SHA256SUMS", slot);
    size_t len = 0;
    char *data = read_file(sums, &len);
    if (!data) {
        snprintf(reason, reasonlen, "missing SHA256SUMS");
        return -1;
    }
    /* 验签要覆盖清单原始字节，而下面的逐行解析会写入 NUL；先留一份副本 */
    char *raw = xmalloc(len + 1);
    memcpy(raw, data, len);
    raw[len] = '\0';

    int rc = 0, checked = 0, lineno = 0;
    int have_image = 0, have_initrd = 0;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *s = trim(line);
        if (!*s || *s == '#') continue;
        if (++lineno > 64) {
            snprintf(reason, reasonlen, "SHA256SUMS has too many lines");
            rc = -1;
            break;
        }
        if (strlen(s) > 512) {
            snprintf(reason, reasonlen, "SHA256SUMS line too long");
            rc = -1;
            break;
        }
        char expect[65], name[256];
        if (sscanf(s, "%64s %255s", expect, name) != 2) continue;
        if (name[0] == '*') memmove(name, name + 1, strlen(name));

        if (!is_hex64(expect)) {
            snprintf(reason, reasonlen, "invalid checksum for %s", name);
            rc = -1;
            break;
        }
        if (!sums_path_ok(name)) {
            snprintf(reason, reasonlen, "illegal path in SHA256SUMS: %s", name);
            rc = -1;
            break;
        }

        char file[PATH_MAX_LEN];
        snprintf(file, sizeof(file), ESP_MNT "/slots/%s/%s", slot, name);
        char actual[65];
        if (sha256_file(file, actual) < 0) {
            snprintf(reason, reasonlen, "missing file %s", name);
            rc = -1;
            break;
        }
        if (strcasecmp(expect, actual)) {
            snprintf(reason, reasonlen, "%s checksum mismatch", name);
            rc = -1;
            break;
        }
        if (!strcmp(name, "Image")) have_image = 1;
        else if (!strcmp(name, "initramfs.img")) have_initrd = 1;
        checked++;
    }
    free(data);
    if (rc == 0 && checked == 0) {
        snprintf(reason, reasonlen, "SHA256SUMS is empty");
        rc = -1;
    }
    if (rc == 0 && (!have_image || !have_initrd)) {
        snprintf(reason, reasonlen, "SHA256SUMS missing %s",
                 have_image ? "initramfs.img" : "Image");
        rc = -1;
    }
    if (rc == 0) rc = verify_sums_signature(slot, raw, len, reason, reasonlen);
    free(raw);
    if (rc == 0) info("slot %s verified (%d files)", slot, checked);
    return rc;
}

static int slot_usable(const char *slot, char *reason, size_t reasonlen)
{
    char kernel[PATH_MAX_LEN];
    snprintf(kernel, sizeof(kernel), ESP_MNT "/slots/%s/Image", slot);
    if (!file_exists(kernel)) {
        snprintf(reason, reasonlen, "kernel image missing");
        return 0;
    }
    if (verify_slot(slot, reason, reasonlen) < 0) return 0;
    return 1;
}

static void boot_splash(const char *slot)
{
    const char *msg = kv_get(&g_cfg, "splash_message", NULL);
    printf("  boot slot   : %s\n", slot);
    if (msg) printf("  %s\n", msg);
    printf("  mounting system image...\n");
    fflush(stdout);
}

static int load_config(void)
{
    if (kv_load(&g_cfg, CONF_PATH) < 0) {
        warn("%s not found, using built-in defaults", CONF_PATH);
        memset(&g_cfg, 0, sizeof(g_cfg));
        kv_set(&g_cfg, "slots", "a,b");
        kv_set(&g_cfg, "default_slot", "a");
        kv_set(&g_cfg, "max_tries", "3");
        kv_set(&g_cfg, "verify", "1");
    }
    return 0;
}

/* ---------------- 多卷组与启动菜单（v2.1 §13–§14） ----------------
 * 每个卷组 = 系统卷 + 配对数据卷 + 自己的槽状态。
 * 只有 role=system / recovery 的卷能进启动菜单，role=data 永不引导。 */
static int boot_candidates(int *out, int max)
{
    int n = 0;
    /* 系统卷在前，恢复卷单独成组放在后面 */
    for (int pass = 0; pass < 2; pass++) {
        const char *want = pass == 0 ? "system" : "recovery";
        for (int i = 0; i < g_volume_count && n < max; i++) {
            volume_t *v = &g_volumes[i];
            if (!v->has_conf || strcmp(v->role, want)) continue;
            if (!volume_uuid_ok(v->volume_uuid)) {
                warn("volume %s has role=%s but invalid volume_uuid, ignoring",
                     v->device, v->role);
                continue;
            }
            out[n++] = i;
        }
    }
    return n;
}

/* 默认卷：bootorder.conf 的 default_volume；未设置/失效则取第一个系统卷。 */
static int default_candidate_pos(const int *cand, int n)
{
    kvlist_t bo;
    if (kv_load(&bo, BOOTORDER_PATH) == 0) {
        const char *def = kv_get(&bo, "default_volume", "");
        if (def && *def) {
            for (int i = 0; i < n; i++) {
                if (!strcasecmp(g_volumes[cand[i]].volume_uuid, def)) {
                    kv_free(&bo);
                    return i;
                }
            }
            warn("bootorder default_volume=%s not found among bootable volumes", def);
        }
        kv_free(&bo);
    }
    for (int i = 0; i < n; i++)
        if (!strcmp(g_volumes[cand[i]].role, "system")) return i;
    return 0;
}

/* 读取一个菜单按键：等待 timeout_sec 后无输入则返回默认项；
 * timeout_sec < 0 表示无限等待（恢复 TUI 用）。
 * 返回菜单序号（0 起），-1 表示读取失败/超时/无效键。 */
static int read_menu_key(int n, int defpos, int timeout_sec)
{
    int fd = open("/dev/console", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return defpos;

    struct termios oldt, newt;
    int have_t = tcgetattr(fd, &oldt) == 0;
    if (have_t) {
        newt = oldt;
        newt.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        newt.c_cc[VMIN] = 0;
        newt.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &newt);
    }

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    int r;
    if (timeout_sec < 0) {
        r = select(fd + 1, &rfds, NULL, NULL, NULL);
    } else {
        struct timeval tv = { timeout_sec, 0 };
        r = select(fd + 1, &rfds, NULL, NULL, &tv);
    }

    int sel = defpos;
    if (r > 0) {
        char c = 0;
        if (read(fd, &c, 1) == 1) {
            if (c >= '1' && c <= '9') {
                int v = c - '1';
                if (v < n) sel = v;
            } else if (c == '\r' || c == '\n') {
                sel = defpos;
            } else {
                warn("boot menu: unsupported key %d, using default", (int)(unsigned char)c);
            }
        }
    }

    if (have_t) tcsetattr(fd, TCSANOW, &oldt);
    close(fd);
    return sel;
}

static int volume_boot_menu(const int *cand, int n, int defpos)
{
    int timeout = kv_get_int(&g_cfg, "menu_timeout", 5);
    printf("\n  ------------------------------------------------------------\n");
    printf("  ProperOS boot menu (%d 个可启动卷组)\n", n);
    int in_recovery = 0;
    for (int i = 0; i < n; i++) {
        const volume_t *v = &g_volumes[cand[i]];
        int is_rec = !strcmp(v->role, "recovery");
        if (is_rec && !in_recovery) {
            printf("  --- 恢复卷 ---\n");
            in_recovery = 1;
        }
        char shortid[16];
        volume_short_uuid(v->volume_uuid, shortid, sizeof(shortid));
        printf("  %2d) [%-8s] %-8s %-8s %s  %s%s\n", i + 1, v->role,
               v->version[0] ? v->version : "?", v->arch[0] ? v->arch : "?",
               shortid, v->device,
               i == defpos ? "  (默认)" : "");
    }
    printf("  默认项 %d；按数字键选择，Enter/%.0fs 超时启动默认卷\n",
           defpos + 1, (double)timeout);
    fflush(stdout);
    int sel = read_menu_key(n, defpos, timeout);
    if (sel < 0 || sel >= n) sel = defpos;
    return sel;
}

/* 返回 1 表示选中了 volume.conf 卷组，0 表示走旧版单卷兜底。 */
static int volume_choose(int interactive)
{
    g_selected_volume = -1;
    g_volume_uuid[0] = '\0';
    g_volume_dev[0] = '\0';
    g_volume_count = volume_scan(g_volumes, VOLUME_MAX);
    if (g_volume_count > 0)
        info("volume scan: %d partition(s) with ProperOS volume metadata", g_volume_count);

    int cand[VOLUME_MAX];
    int cn = boot_candidates(cand, VOLUME_MAX);
    if (cn == 0) return 0;

    int def = default_candidate_pos(cand, cn);
    int pos = def;
    if (cn > 1 && interactive) pos = volume_boot_menu(cand, cn, def);

    volume_t *v = &g_volumes[cand[pos]];
    g_selected_volume = cand[pos];
    snprintf(g_volume_uuid, sizeof(g_volume_uuid), "%s", v->volume_uuid);
    snprintf(g_volume_dev, sizeof(g_volume_dev), "%s", v->device);
    info("selected volume %s: role=%s device=%s version=%s arch=%s",
         g_volume_uuid, v->role, v->device,
         v->version[0] ? v->version : "?", v->arch[0] ? v->arch : "?");
    return 1;
}

/* 槽状态按卷隔离（/proloader/volumes/<uuid>/slotstate）；没有 volume.conf 的
 * 旧设备继续用 /proloader/slotstate。单卷首次升级时把旧状态迁移过来。 */
static int state_load(void)
{
    memset(&g_state, 0, sizeof(g_state));
    if (g_volume_uuid[0])
        volume_state_path(ESP_MNT, g_volume_uuid, g_state_path, sizeof(g_state_path));
    else
        snprintf(g_state_path, sizeof(g_state_path), "%s", STATE_PATH_LEGACY);

    int rc = kv_load(&g_state, g_state_path);
    if (rc < 0 && strcmp(g_state_path, STATE_PATH_LEGACY) != 0) {
        int bootn = 0;
        for (int i = 0; i < g_volume_count; i++)
            if (g_volumes[i].has_conf && volume_is_system_role(g_volumes[i].role))
                bootn++;
        if (bootn <= 1 && file_exists(STATE_PATH_LEGACY)) {
            if (kv_load(&g_state, STATE_PATH_LEGACY) == 0) {
                info("migrating legacy slotstate to %s", g_state_path);
                rc = 0;
            }
        }
    }
    if (rc < 0) {
        memset(&g_state, 0, sizeof(g_state));
        kv_set(&g_state, "active", kv_get(&g_cfg, "default_slot", "a"));
        kv_set(&g_state, "a_tries", "0");
        kv_set(&g_state, "b_tries", "0");
        kv_set(&g_state, "a_good", "1");
        kv_set(&g_state, "b_good", "0");
    }
    /* 旧版 slotstate 没有这些字段：补齐默认值，确认逻辑才不会读到 NULL */
    if (!kv_get(&g_state, "rescue_count", NULL)) kv_set(&g_state, "rescue_count", "0");
    if (!kv_get(&g_state, "pending_slot", NULL))
        kv_set(&g_state, "pending_slot", kv_get(&g_state, "active", "a"));
    if (g_volume_uuid[0]) kv_set(&g_state, "volume_uuid", g_volume_uuid);
    return 0;
}

/* ESP 默认只读挂载（H7）：只在写 slotstate 时短暂 remount rw，
 * 写完立即回到 ro。失败不阻塞启动，只把状态标记为未持久化。 */
static int esp_remount(int readonly)
{
    unsigned long base = MS_NOSUID | MS_NODEV;
    return mount_remount(ESP_MNT, base | (readonly ? MS_RDONLY : 0), NULL);
}

/* ---------------- 引导日志落 ESP（M2） ----------------
 * plog 双写：控制台照常输出，同时把每一行追加到内存缓冲；
 * 只在 ESP 处于 rw 窗口（写 slotstate、移交前）时落盘。
 * 64 KiB 轮转为 boot.log.1；ESP 剩余空间 < 2 MiB 时停止写日志，
 * 否则日志会把 ESP 写满，slotstate 反而写不进去。 */
#define BOOTLOG_MAX  (64 * 1024)
#define BOOTLOG_PATH ESP_MNT "/proloader/boot.log"

static char   g_bootlog[BOOTLOG_MAX];
static size_t g_bootlog_len;
static int    g_bootlog_full;

static void bootlog_sink(const char *line)
{
    size_t n = strlen(line);
    if (g_bootlog_full) return;
    if (g_bootlog_len + n > sizeof(g_bootlog)) {
        g_bootlog_full = 1;
        return;
    }
    memcpy(g_bootlog + g_bootlog_len, line, n);
    g_bootlog_len += n;
}

/* 调用方必须已把 ESP 挂成 rw（见 state_save / 移交前 flush）。 */
static void bootlog_flush_locked(void)
{
    if (g_bootlog_len == 0) return;
    if (!mountinfo_mounted(ESP_MNT)) return;

    struct statvfs vfs;
    if (statvfs(ESP_MNT, &vfs) == 0) {
        uint64_t avail = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
        if (avail < (2u << 20)) {
            warn("ESP free space below 2MiB, boot log truncated");
            kv_set(&g_state, "log", "truncated");
            g_bootlog_len = 0;
            g_bootlog_full = 1;
            return;
        }
    }

    struct stat sb;
    if (stat(BOOTLOG_PATH, &sb) == 0 &&
        (uint64_t)sb.st_size + g_bootlog_len > BOOTLOG_MAX) {
        char rot[PATH_MAX_LEN];
        snprintf(rot, sizeof(rot), "%s.1", BOOTLOG_PATH);
        unlink(rot);                        /* vfat 的 rename 不覆盖已有文件 */
        if (rename(BOOTLOG_PATH, rot) < 0)
            warn("cannot rotate boot log: %s", strerror(errno));
    }

    int fd = open(BOOTLOG_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) {
        dbg("cannot open %s: %s", BOOTLOG_PATH, strerror(errno));
        return;
    }
    size_t off = 0;
    int ok = 1;
    while (off < g_bootlog_len) {
        ssize_t w = write(fd, g_bootlog + off, g_bootlog_len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        off += (size_t)w;
    }
    close(fd);

    if (ok) {
        g_bootlog_len = 0;
    } else {
        warn("cannot write boot log: %s", strerror(errno));
        kv_set(&g_state, "log", "truncated");
        g_bootlog_len = 0;
        g_bootlog_full = 1;
    }
}

/* 把内存中的 slotstate 写回 ESP。返回 0 表示已落盘。
 * 失败时本次启动的 tries 不会累加，下次启动也不会因此误回滚。 */
static int state_save(void)
{
    if (!mountinfo_mounted(ESP_MNT)) return -1;
    if (esp_remount(0) < 0) {
        warn("cannot remount ESP rw; slot state not persisted (degraded=slotstate)");
        return -1;
    }
    /* 正在 rw 窗口：先把积攒的引导日志落盘（可能更新 log=truncated） */
    bootlog_flush_locked();
    if (!g_state_path[0])
        snprintf(g_state_path, sizeof(g_state_path), "%s", STATE_PATH_LEGACY);
    char dir[PATH_MAX_LEN];
    snprintf(dir, sizeof(dir), "%s", g_state_path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        mkdir_p(dir, 0755);
    }
    int rc = kv_save(&g_state, g_state_path);
    sync();
    if (esp_remount(1) < 0) warn("cannot remount ESP back to read-only");
    if (rc != 0) err("failed to write slot state: %s", strerror(errno));
    return rc;
}

/* 是否有可交互控制台：用 isatty 判断输入源，而不是空等 select。
 * 移动设备通常没有任何输入源，空等只会让救援入口永远进不去。 */
static int console_interactive(void)
{
    int fd = open("/dev/console", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return isatty(STDIN_FILENO);
    int ok = isatty(fd);
    close(fd);
    return ok;
}

static int resolve_esp(char *out, size_t outlen);

/* 按 PARTNAME / cmdline / PARTUUID 等待 ESP 出现，最长 30 s。
 * 旧实现「任意块设备出现即返回」会把先枚举到的 U 盘当成目标盘（M2）。 */
static int wait_esp(char *out, size_t outlen)
{
    int waited = 0;
    for (int i = 0; i < 300; i++) {
        if (resolve_esp(out, outlen) == 0) return 0;
        if (!waited && i >= 20) {           /* 2 s 后提示一次，避免看起来卡死 */
            info("waiting for ESP partition (properos-esp)...");
            waited = 1;
        }
        sleep_ms(100);
    }
    return -1;
}

static int resolve_esp(char *out, size_t outlen)
{
    char buf[256];
    if (cmdline_get("properos.esp", buf, sizeof(buf))) {
        snprintf(out, outlen, "%s", buf);
        return 0;
    }
    if (dev_by_partname("properos-esp", out, outlen) == 0) return 0;
    if (dev_by_partuuid(kv_get(&g_cfg, "esp_partuuid", ""), out, outlen) == 0) return 0;

    /* 兜底：镜像/虚拟机常见布局 */
    const char *cand[] = { "/dev/vda1", "/dev/sda1", "/dev/mmcblk0p1", "/dev/nvme0n1p1",
                           "/dev/vdb1", "/dev/sdb1", "/dev/mmcblk1p1", "/dev/nvme1n1p1" };
    for (size_t i = 0; i < ARRAY_LEN(cand); i++)
        if (path_exists(cand[i])) { snprintf(out, outlen, "%s", cand[i]); return 0; }
    return -1;
}

static int resolve_system(char *out, size_t outlen)
{
    char buf[256];
    if (cmdline_get("properos.system", buf, sizeof(buf))) {
        snprintf(out, outlen, "%s", buf);
        return 0;
    }
    /* M10：GRUB 的 root=PARTUUID=... 与 ProLoader 的探测口径对齐。
     * 只在旧式无 volume.conf 的单卷兜底路径里使用；有卷组元数据时系统卷
     * 由启动菜单/选中卷决定，不能被某条 GRUB 条目的 root= 写死。 */
    if (cmdline_get("root", buf, sizeof(buf)) && !strncmp(buf, "PARTUUID=", 9) &&
        dev_by_partuuid(buf + 9, out, outlen) == 0)
        return 0;
    if (dev_by_partname("properos-system", out, outlen) == 0) return 0;
    if (dev_by_partuuid(kv_get(&g_cfg, "system_partuuid", ""), out, outlen) == 0) return 0;

    const char *cand[] = { "/dev/vda2", "/dev/sda2", "/dev/mmcblk0p2", "/dev/nvme0n1p2",
                           "/dev/vdb2", "/dev/sdb2", "/dev/mmcblk1p2", "/dev/nvme1n1p2" };
    for (size_t i = 0; i < ARRAY_LEN(cand); i++)
        if (path_exists(cand[i])) { snprintf(out, outlen, "%s", cand[i]); return 0; }
    return -1;
}

/* 恢复入口：停在 initramfs 的 shell，不再自动重启。
 * 可用 properos.recovery=1（GRUB 恢复菜单）直接进入恢复菜单。 */
static int recovery_mount_esp(void)
{
    if (mountinfo_mounted(ESP_MNT)) return 0;
    char esp[PATH_MAX_LEN];
    if (resolve_esp(esp, sizeof(esp)) < 0) return -1;
    if (mount_ensure(esp, ESP_MNT, "vfat",
                     MS_RDONLY | MS_NOSUID | MS_NODEV, "utf8") < 0)
        return -1;
    return 0;
}

static void recovery_flush_logs(void)
{
    if (mountinfo_mounted(ESP_MNT)) state_save();
}

static void recovery_shell(const char *why)
{
    printf("\n  ------------------------------------------------------------\n");
    printf("  ProperOS %s recovery shell\n", PROPEROS_VERSION);
    if (why) printf("  reason: %s\n", why);
    printf("  - repair storage, then type exit to return\n");
    printf("  - ESP (if mounted) is /esp; remount rw only when you need it\n");
    printf("  ------------------------------------------------------------\n");
    fflush(stdout);

    /* 进 shell 前尽力落盘：恢复现场最需要的就是这份日志 */
    recovery_flush_logs();

    char *argv[] = { "/bin/sh", NULL };
    execv("/bin/sh", argv);

    warn("no /bin/sh in initramfs, staying in recovery");
    for (;;) pause();
}

/* 恢复菜单里的 shell 是子进程：shell 退出后回到恢复菜单，PID 1 不能直接
 * exec 掉自己（否则用户 type exit 后内核 panic）。 */
static void recovery_shell_child(const char *why)
{
    pid_t pid = fork();
    if (pid == 0) {
        printf("\n  ------------------------------------------------------------\n");
        printf("  ProperOS %s recovery shell\n", PROPEROS_VERSION);
        if (why) printf("  reason: %s\n", why);
        printf("  - repair storage, then type exit to return to recovery menu\n");
        printf("  ------------------------------------------------------------\n");
        fflush(stdout);
        char *argv[] = { "/bin/sh", NULL };
        execv("/bin/sh", argv);
        _exit(127);
    }
    if (pid > 0) {
        int st = 0;
        waitpid(pid, &st, 0);
        printf("\n  recovery shell exited (status %d)\n", st);
        fflush(stdout);
    }
}

static void recovery_reboot(int how)
{
    sync();
    sleep(1);
    reboot(how);
    for (;;) pause();
}

/* M4 Recovery TUI：重试 / 回滚到另一槽 / 恢复 shell / 导出日志 / 关机。
 * 只在交互控制台上调用；所有修改槽状态的操作都先确保 ESP 已挂载并落盘。 */
static void recovery_menu(const char *why, int count)
{
    recovery_mount_esp();
    for (;;) {
        const char *cur = kv_get(&g_state, "active", "a");
        if (!slot_valid(cur)) cur = "a";
        const char *alt = slot_other(cur);

        printf("\n  ------------------------------------------------------------\n");
        printf("  ProperOS %s recovery menu\n", PROPEROS_VERSION);
        printf("  reason: %s\n", why ? why : "unknown");
        printf("  rescue attempt: %d\n", count);
        printf("  1) Retry boot (reset tries/rescue_count, reboot)\n");
        printf("  2) Roll back to slot %s and reboot\n", alt);
        printf("  3) Recovery shell\n");
        printf("  4) Export boot log to ESP\n");
        printf("  5) Power off\n");
        printf("  Press 1-5: ");
        fflush(stdout);

        int sel = read_menu_key(5, -1, -1);
        switch (sel) {
        case 0: {
            /* 重试必须同时清 tries：否则「两个槽都超过 max_tries」时
             * 只清 rescue_count 会立刻再次进入 emergency。 */
            kv_set(&g_state, "a_tries", "0");
            kv_set(&g_state, "b_tries", "0");
            kv_set(&g_state, "rescue_count", "0");
            kv_set(&g_state, "active", cur);
            state_save();
            printf("\n  Retrying boot...\n");
            fflush(stdout);
            recovery_reboot(RB_AUTOBOOT);
            break;
        }
        case 1: {
            char reason[256] = "";
            if (slot_usable(alt, reason, sizeof(reason))) {
                char key[32];
                kv_set(&g_state, "active", alt);
                kv_set(&g_state, "pending_slot", alt);
                kv_set(&g_state, "last_slot", alt);
                snprintf(key, sizeof(key), "%s_tries", alt);
                kv_set(&g_state, key, "0");
                snprintf(key, sizeof(key), "%s_good", alt);
                kv_set(&g_state, key, "1");
                kv_set(&g_state, "rescue_count", "0");
                kv_set(&g_state, "last_rollback_from", cur);
                kv_set(&g_state, "last_rollback_to", alt);
                kv_set(&g_state, "last_rollback_why", "recovery_menu");
                state_save();
                printf("\n  Rolling back to slot %s and rebooting...\n", alt);
                fflush(stdout);
                recovery_reboot(RB_AUTOBOOT);
            } else {
                printf("\n  slot %s is not usable: %s\n", alt,
                       reason[0] ? reason : "unknown");
                fflush(stdout);
            }
            break;
        }
        case 2:
            recovery_flush_logs();
            recovery_shell_child(why);
            break;
        case 3:
            if (state_save() == 0)
                printf("\n  boot log exported to %s\n", BOOTLOG_PATH);
            else
                printf("\n  cannot export boot log: ESP is not writable\n");
            fflush(stdout);
            break;
        case 4:
            sync();
            reboot(RB_POWER_OFF);
            printf("\n  power off failed\n");
            fflush(stdout);
            break;
        default:
            printf("\n  invalid choice\n");
            fflush(stdout);
            sleep_ms(200);
            break;
        }
    }
}

/* rescue 状态机（C2）：连续失败 <= 2 次快速重启；第 3 次起停住，
 * 进恢复入口，绝不进入「重启 -> 再失败」的死循环。 */
static void emergency(const char *why)
{
    int count = kv_get_int(&g_state, "rescue_count", 0) + 1;
    char nbuf[32];
    snprintf(nbuf, sizeof(nbuf), "%d", count);
    kv_set(&g_state, "rescue_count", nbuf);
    snprintf(nbuf, sizeof(nbuf), "%ld", (long)time(NULL));
    kv_set(&g_state, "last_rescue_epoch", nbuf);
    state_save();   /* 尽力而为：ESP 没挂载时会在内部直接返回 */

    err("entering emergency mode: %s (rescue attempt %d)", why, count);
    printf("\n  ProperOS cannot continue booting: %s\n", why);
    printf("  rescue attempt %d\n", count);
    fflush(stdout);

    if (count <= 2) {
        printf("  Rebooting in 3s to retry...\n\n");
        fflush(stdout);
        sync();
        sleep(3);
        reboot(RB_AUTOBOOT);
        for (;;) pause();
    }

    printf("  Recovery mode: automatic reboot disabled.\n");
    fflush(stdout);
    if (console_interactive()) {
        recovery_mount_esp();
        recovery_menu(why, count);
    }

    warn("no interactive console; holding in recovery (power cycle after repair)");
    for (;;) pause();
}

static int cmd_verify(const char *slot)
{
    if (!slot_valid(slot)) { err("slot must be a or b"); return 1; }
    setup_pseudo_fs();
    read_cmdline();
    load_config();
    char esp[PATH_MAX_LEN];
    if (resolve_esp(esp, sizeof(esp)) < 0) { err("ESP not found"); return 1; }
    if (mount_ensure(esp, ESP_MNT, "vfat", MS_RDONLY, NULL) < 0) return 1;
    char reason[256] = "";
    int ok = slot_usable(slot, reason, sizeof(reason));
    printf("%s: %s\n", slot, ok ? "OK" : reason);
    return ok ? 0 : 1;
}

static int cmd_status(int show_log)
{
    setup_pseudo_fs();
    char esp[PATH_MAX_LEN];
    if (resolve_esp(esp, sizeof(esp)) < 0) { err("ESP not found"); return 1; }
    if (mount_ensure(esp, ESP_MNT, "vfat", MS_RDONLY, NULL) < 0) return 1;
    /* 必须先挂载 ESP 再读配置/状态，否则读到的是空默认值 */
    load_config();
    volume_choose(0);
    state_load();

    printf("ProperOS ProLoader %s\n", PROPEROS_VERSION);
    printf("  ESP            : %s\n", esp);
    printf("  volume         : %s\n", g_volume_uuid[0] ? g_volume_uuid : "(legacy)");
    printf("  state file     : %s\n", g_state_path);
    printf("  active slot    : %s\n", kv_get(&g_state, "active", "?"));
    printf("  pending slot   : %s (epoch %s)\n",
           kv_get(&g_state, "pending_slot", "-"), kv_get(&g_state, "pending_epoch", "-"));
    printf("  rescue count   : %s\n", kv_get(&g_state, "rescue_count", "0"));
    printf("  last boot ms   : %s\n", kv_get(&g_state, "last_boot_elapsed_ms", "-"));
    for (const char *s = "ab"; *s; s++) {
        char key[32], gkey[32], reason[256] = "";
        snprintf(key, sizeof(key), "%c_tries", *s);
        snprintf(gkey, sizeof(gkey), "%c_good", *s);
        char slotname[2] = { *s, 0 };
        int usable = slot_usable(slotname, reason, sizeof(reason));
        printf("  slot %s         : %s  tries=%d good=%s%s%s\n", slotname,
               usable ? "usable" : "unusable", kv_get_int(&g_state, key, 0),
               kv_get(&g_state, gkey, "0"),
               usable ? "" : "  reason: ", usable ? "" : reason);
    }
    for (int i = 0; i < g_volume_count; i++) {
        const volume_t *v = &g_volumes[i];
        char shortid[16];
        volume_short_uuid(v->volume_uuid, shortid, sizeof(shortid));
        printf("  volume %-8s : %s  device=%s version=%s arch=%s pair_data=%s%s\n",
               v->role, v->volume_uuid[0] ? shortid : "(none)", v->device,
               v->version[0] ? v->version : "?", v->arch[0] ? v->arch : "?",
               v->pair_data_uuid[0] ? v->pair_data_uuid : "-",
               v->has_conf ? "" : "  (no volume.conf)");
    }

    /* 售后只要拿到 ESP 就能定位：--log 直接输出引导日志 */
    if (show_log) {
        char *log = read_file(ESP_MNT "/proloader/boot.log", NULL);
        printf("\n--- /proloader/boot.log ---\n%s\n", log ? log : "(empty)");
        free(log);
    }
    return 0;
}

/* ESP 上的解锁记录必须通过「本机设备码 + HMAC」校验才算数。
 * 只判断文件存在会让任何能挂载 ESP 的人手写一个文件就解锁 sudo。 */
static int unlock_record_valid(void)
{
    const char *path = ESP_MNT "/proloader/unlock";
    if (!file_exists(path)) return 0;

    kvlist_t l;
    if (kv_load(&l, path) < 0) return 0;

    int ok = 0;
    if (parse_bool(kv_get(&l, "unlocked", "1"), 1)) {
        char dev[32];
        proloader_device_id(dev);
        const char *rd = kv_get(&l, "device", "");
        if (rd && !strcmp(rd, dev)) {
            char body[1024];
            proloader_unlock_body(kv_get(&l, "epoch", ""), rd,
                                  kv_get(&l, "key_id", ""), kv_get(&l, "user", ""),
                                  kv_get(&l, "relock_salt", ""),
                                  kv_get(&l, "relock_hash", ""),
                                  body, sizeof(body));
            char mac[65];
            proloader_unlock_mac(dev, body, mac);
            const char *rm = kv_get(&l, "mac", "");
            ok = rm && !strcasecmp(rm, mac);
        }
    }
    kv_free(&l);
    return ok;
}

static int boot_main(void)
{
    /* 先挂接日志第二输出：pseudo fs/ESP 阶段的错误也要进 boot.log */
    plog_set_line_sink(bootlog_sink);
    g_boot_t0_ms = epoch_ms_now();
    banner();
    boot_stage("start");
    setup_pseudo_fs();
    boot_stage("pseudo-fs");
    read_cmdline();
    struct timeval t0;
    gettimeofday(&t0, NULL);
    info("boot start: epoch=%ld", (long)t0.tv_sec);
    info("kernel cmdline: %s", g_cmdline);

    char esp[PATH_MAX_LEN];
    if (wait_esp(esp, sizeof(esp)) < 0)
        emergency("ESP partition (properos-esp) not found within 30s");
    info("ESP: %s", esp);
    boot_stage("esp-found");
    /* 校验阶段只读挂载（H7）；写 slotstate 时由 state_save() 临时切 rw */
    if (mount_ensure(esp, ESP_MNT, "vfat", MS_RDONLY | MS_NOSUID | MS_NODEV, "utf8") < 0)
        emergency("failed to mount ESP");
    boot_stage("esp-mounted");

    load_config();
    /* 多卷组：扫描卷元数据、按 bootorder 选默认卷，交互控制台可进菜单。
     * 没有 volume.conf 的旧设备返回 0，后面仍按旧的 PARTNAME 单卷兜底。 */
    volume_choose(console_interactive());
    state_load();
    boot_stage("volume-selected");

    /* properos.recovery=1：GRUB 恢复菜单直接进入恢复 TUI（M4），不再走完整
     * 引导（旧菜单传 init=/bin/bash 是无效的，见 M9）。放在挂载 ESP、加载
     * 状态之后，恢复菜单里的重试/回滚才能读写本卷自己的 slotstate。 */
    char rec[8];
    if (cmdline_get("properos.recovery", rec, sizeof(rec)) && parse_bool(rec, 1)) {
        info("recovery requested by kernel cmdline");
        if (console_interactive()) {
            recovery_mount_esp();
            recovery_menu("requested by kernel cmdline",
                          kv_get_int(&g_state, "rescue_count", 0));
        }
        recovery_shell("requested by kernel cmdline");
    }

    /* ProLoader 解锁状态：解锁后必须用红色醒目提示系统不再安全 */
    int unlocked = unlock_record_valid();
    if (!unlocked && file_exists(ESP_MNT "/proloader/unlock")) {
        warn("解锁记录存在但校验失败（设备码不匹配或已被篡改），按未解锁处理");
    }
    if (unlocked) {
        printf("\033[1;31m");
        printf("  ############################################################\n");
        printf("  #  WARNING: ProLoader is UNLOCKED                          #\n");
        printf("  #  System security can no longer be guaranteed.            #\n");
        printf("  #  ProLoader 已解锁，系统可能不再安全。                    #\n");
        printf("  ############################################################\n");
        printf("\033[0m");
        fflush(stdout);
        setenv("PROPEROS_UNLOCKED", "1", 1);
    }

    /* 槽选择：命令行 > 活动槽；失败则回滚。
     * 槽名只接受 a/b（M1）：无效值忽略并告警，避免污染 slotstate 键名。 */
    char requested[16] = "";
    cmdline_get("properos.slot", requested, sizeof(requested));
    if (requested[0] && !slot_valid(requested)) {
        warn("ignoring invalid properos.slot='%s' (only a|b allowed)", requested);
        requested[0] = '\0';
    }

    const char *state_active = kv_get(&g_state, "active", "a");
    if (!slot_valid(state_active)) {
        warn("invalid active slot '%s' in slotstate, using a", state_active);
        state_active = "a";
    }

    char active[8];
    snprintf(active, sizeof(active), "%s", requested[0] ? requested : state_active);
    char reason[256] = "";
    int max_tries = kv_get_int(&g_cfg, "max_tries", 3);

    char tries_key[32];
    snprintf(tries_key, sizeof(tries_key), "%s_tries", active);
    int tries = kv_get_int(&g_state, tries_key, 0);

    int use = 0;
    if (tries >= max_tries) {
        warn("slot %s failed %d times (max %d), rolling back", active, tries, max_tries);
    } else if (slot_usable(active, reason, sizeof(reason))) {
        use = 1;
    } else {
        warn("slot %s unusable: %s", active, reason);
    }

    if (!use) {
        char old_active[8];
        snprintf(old_active, sizeof(old_active), "%s", active);
        const char *alt = slot_other(active);
        char alt_key[32], alt_reason[256] = "";
        snprintf(alt_key, sizeof(alt_key), "%s_tries", alt);
        int alt_tries = kv_get_int(&g_state, alt_key, 0);
        /* 备槽同样受 max_tries 约束：两个槽都起不来时必须停在救援模式，
         * 否则会在 a/b 之间无限互踢。 */
        if (alt_tries < max_tries && slot_usable(alt, alt_reason, sizeof(alt_reason))) {
            info("rolled back to slot %s", alt);
            /* 校验失败说明该槽数据已坏：立即回滚，不消耗 tries（§3.5） */
            kv_set(&g_state, "last_rollback_from", old_active);
            kv_set(&g_state, "last_rollback_to", alt);
            kv_set(&g_state, "last_rollback_why",
                   tries >= max_tries ? "max_tries" : (reason[0] ? reason : "unusable"));
            char rb_epoch[32];
            snprintf(rb_epoch, sizeof(rb_epoch), "%ld", (long)time(NULL));
            kv_set(&g_state, "last_rollback_epoch", rb_epoch);

            snprintf(active, sizeof(active), "%s", alt);
            kv_set(&g_state, "active", active);
            snprintf(tries_key, sizeof(tries_key), "%s", alt_key);
        } else {
            if (alt_tries >= max_tries)
                emergency("both slots exceeded max tries");
            else
                emergency(alt_reason[0] ? alt_reason : "both slots are unusable");
        }
    }

    boot_splash(active);

    /* 记录本次尝试：tries 的语义是「尚未被用户态确认的启动次数」，
     * 由 bootconfirm 清零；pending_slot 告诉用户态该确认哪个槽。 */
    char nbuf[32];
    snprintf(nbuf, sizeof(nbuf), "%d", kv_get_int(&g_state, tries_key, 0) + 1);
    kv_set(&g_state, tries_key, nbuf);
    kv_set(&g_state, "active", active);
    kv_set(&g_state, "pending_slot", active);
    snprintf(nbuf, sizeof(nbuf), "%ld", (long)time(NULL));
    kv_set(&g_state, "pending_epoch", nbuf);
    kv_set(&g_state, "last_slot", active);
    kv_set(&g_state, "last_boot_epoch", nbuf);
    /* 已成功选槽并继续引导：连续救援计数归零 */
    kv_set(&g_state, "rescue_count", "0");
    state_save();
    boot_stage("slot-state-saved");

    char sysdev[PATH_MAX_LEN];
    if (g_volume_dev[0])
        snprintf(sysdev, sizeof(sysdev), "%s", g_volume_dev);
    else if (resolve_system(sysdev, sizeof(sysdev)) < 0)
        emergency("system partition (properos-system) not found");
    info("system partition: %s", sysdev);

    if (mount_ensure(sysdev, SYSROOT, "ext4", MS_RDONLY, NULL) < 0) {
        /* 兼容 btrfs/f2fs 安装 */
        if (mount_ensure(sysdev, SYSROOT, "btrfs", MS_RDONLY, NULL) < 0 &&
            mount_ensure(sysdev, SYSROOT, "f2fs", MS_RDONLY, NULL) < 0)
            emergency("failed to mount system partition");
    }
    boot_stage("system-mounted");

    char stboot[PATH_MAX_LEN];
    snprintf(stboot, sizeof(stboot), "%s%s", SYSROOT, STBOOT_PATH);
    if (!file_exists(stboot)) emergency("StBoot missing from system");

    /* 移交 StBoot；把槽信息与日志级别通过环境变量传递 */
    setenv("PROPEROS_SLOT", active, 1);
    setenv("PROPEROS_ESP", esp, 1);
    setenv("PROPEROS_SYSDEV", sysdev, 1);
    setenv("PROPEROS_RO", "1", 1);

    /* 数据分区来源优先级：cmdline > 选中卷组的 volume.conf 配对 >
     * proloader.conf 的旧 data_partuuid > StBoot 按 PARTNAME / by-label 查找。 */
    if (g_volume_uuid[0]) {
        setenv("PROPEROS_VOLUME", g_volume_uuid, 1);
        setenv("PROPEROS_VOLUME_STATE", g_state_path, 1);
        if (g_selected_volume >= 0) {
            char vddev[PATH_MAX_LEN];
            if (volume_resolve_data(g_volumes, g_volume_count,
                                    &g_volumes[g_selected_volume],
                                    vddev, sizeof(vddev)) == 0)
                setenv("PROPEROS_DATA", vddev, 1);
            else
                warn("volume %s has no usable paired data volume", g_volume_uuid);
        }
    }
    const char *dpu = kv_get(&g_cfg, "data_partuuid", "");
    char ddev[PATH_MAX_LEN];
    if ((!getenv("PROPEROS_DATA") || !*getenv("PROPEROS_DATA")) &&
        dpu && *dpu && dev_by_partuuid(dpu, ddev, sizeof(ddev)) == 0)
        setenv("PROPEROS_DATA", ddev, 1);

    /* 允许用 properos.data= 显式指定数据分区（真机多盘 / 集成测试用）；
     * 未指定时 StBoot 仍按 PARTNAME 自己找。 */
    char datadev[256];
    if (cmdline_get("properos.data", datadev, sizeof(datadev)) && datadev[0])
        setenv("PROPEROS_DATA", datadev, 1);

    /* 把引导起点交给 StBoot，写 boot.status 时计算从 ProLoader 开始到
     * switch_root 前的总耗时（M4/L4）。 */
    char t0buf[32];
    snprintf(t0buf, sizeof(t0buf), "%lld", g_boot_t0_ms);
    setenv("PROPEROS_BOOT_T0_MS", t0buf, 1);

    /* exec 前记录移交耗时、把剩余日志落盘，再卸载 ESP（H7）：用户态需要时
     * 由 bootctl 自己挂载，避免整条引导期间 ESP 一直可写。 */
    if (mountinfo_mounted(ESP_MNT)) {
        long long elapsed = epoch_ms_now() - g_boot_t0_ms;
        if (elapsed < 0) elapsed = 0;
        char ebuf[32];
        snprintf(ebuf, sizeof(ebuf), "%lld", elapsed);
        kv_set(&g_state, "last_boot_elapsed_ms", ebuf);
        boot_stage("handover");
        state_save();      /* 内部 remount rw → flush boot.log → 写 slotstate → remount ro */
        if (umount2(ESP_MNT, MNT_DETACH) < 0)
            warn("cannot unmount ESP before handover: %s", strerror(errno));
    }

    char *argv[] = { stboot, "--root", SYSROOT, "--slot", (char *)active, NULL };
    info("handing over to StBoot (slot %s)", active);
    execv(stboot, argv);

    err("failed to start StBoot: %s", strerror(errno));
    emergency("cannot execute StBoot");
    return 1;
}

int main(int argc, char **argv)
{
    plog_open("proloader");

    if (argc > 1 && !strcmp(argv[1], "verify")) return cmd_verify(argc > 2 ? argv[2] : "a");
    if (argc > 1 && !strcmp(argv[1], "status"))
        return cmd_status(argc > 2 && !strcmp(argv[2], "--log"));
    if (argc > 1 && !strcmp(argv[1], "--version")) {
        printf("ProLoader %s (%s / %s)\n", PROPEROS_VERSION, PROPEROS_VENDOR, PROPEROS_AUTHOR);
        return 0;
    }
    return boot_main();
}
