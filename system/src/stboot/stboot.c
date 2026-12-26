/* ProperOS 25.0.0 Mobile · StBoot
 *
 * 角色：引导阶段 2，接管 ProLoader 挂载好的只读系统分区，完成：
 *   1. 挂载 /data 数据分区（读写），协商 /data/schema 布局版本
 *   2. /etc 用 overlayfs（upper 按槽隔离），身份文件跨槽共享，
 *      dpkg/apt 状态按槽隔离
 *   3. 以 bind mount 叠加为可写层（系统本体保持只读，可 A/B 回滚）
 *   4. 迁移 /proc /sys /dev /run 并 switch_root 到真正的 init
 *
 * 开发者：ByUsi Studio · 北啊呢
 */
#define _GNU_SOURCE
#include <strings.h>
#include "../common/properos.h"
#include "../common/sha256.h"
#include "../common/volume.h"
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <linux/reboot.h>

#define DATA_MNT "data"

static const char *g_root = "/sysroot";
static const char *g_slot = "a";

static int resolve_data(char *out, size_t outlen)
{
    const char *env = getenv("PROPEROS_DATA");
    if (env && *env) { snprintf(out, outlen, "%s", env); return 0; }

    /* 通过 sysfs uevent 找 properos-data 分区 */
    DIR *d = opendir("/sys/class/block");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char p[PATH_MAX_LEN];
            snprintf(p, sizeof(p), "/sys/class/block/%s/uevent", de->d_name);
            char *ue = read_file(p, NULL);
            if (!ue) continue;
            char *line = strstr(ue, "PARTNAME=");
            if (line) {
                line += 9;
                char *e = strchr(line, '\n');
                if (e) *e = '\0';
                if (!strcmp(line, "properos-data")) {
                    snprintf(out, outlen, "/dev/%s", de->d_name);
                    free(ue);
                    closedir(d);
                    return 0;
                }
            }
            free(ue);
        }
        closedir(d);
    }

    /* 只认 PARTNAME=properos-data 与 /dev/disk/by-label/properos-data。
     * 旧实现按 /dev/vda3 之类固定顺序兜底，多盘设备会把 U 盘当 /data，
     * 用户数据落到错误介质（M8）。找不到就让调用方降级为 tmpfs。 */
    if (path_exists("/dev/disk/by-label/properos-data")) {
        snprintf(out, outlen, "%s", "/dev/disk/by-label/properos-data");
        return 0;
    }
    return -1;
}

static int mount_data(const char *dev, const char *target)
{
    static const char *types[] = { "ext4", "f2fs", "btrfs" };
    /* M5：ext4 遇到元数据错误自动转只读，避免带病继续写把数据越写越坏。
     * 完整的离线 fsck 需要 initramfs 带 e2fsprogs，本轮先落这个最低保障。 */
    static const char *opts[]  = { "rw,errors=remount-ro", "rw", "rw" };
    for (size_t i = 0; i < ARRAY_LEN(types); i++) {
        if (mount(dev, target, types[i], MS_NOSUID | MS_NODEV, opts[i]) == 0) {
            info("data partition %s mounted (%s)", dev, types[i]);
            return 0;
        }
    }
    return -1;
}

/* 把 src 整棵树复制到 dst（仅首次或缺失时）。
 * 先解到临时目录，成功后再 rename 就位：这样中途失败不会留下一个
 * 「目录已存在」的半成品，让下次启动误以为播种完成。
 * 返回 1 表示 dst 可用，0 表示失败。 */
static int seed_tree(const char *src, const char *dst, const char *label)
{
    char tmp[PATH_MAX_LEN];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", dst, (int)getpid());

    if (!dir_exists(src)) return 1;         /* 系统本来没有这个目录 */
    if (dir_exists(dst)) {
        dbg("%s exists, skipping seed", dst);
        return 1;
    }

    info("first boot: seeding %s", label);
    run_shell(xasprintf("rm -rf '%s'", tmp));
    if (mkdir_p(tmp, 0755) < 0) {
        err("failed to create %s: %s", tmp, strerror(errno));
        return 0;
    }

    /* 用系统 tar 保留权限与符号链接；initramfs 内为 busybox tar */
    char *argv[] = { "tar", "-C", (char *)src, "-cf", "-", ".", NULL };
    int pipefd[2];
    if (pipe(pipefd) < 0) { run_shell(xasprintf("rm -rf '%s'", tmp)); return 0; }
    pid_t pid = fork();
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        execvp("tar", argv);
        _exit(127);
    }
    close(pipefd[1]);

    pid_t pid2 = fork();
    if (pid2 == 0) {
        dup2(pipefd[0], STDIN_FILENO);
        close(pipefd[0]);
        char *targv[] = { "tar", "-C", tmp, "-xpf", "-", NULL };
        execvp("tar", targv);
        _exit(127);
    }
    close(pipefd[0]);
    int st1 = 0, st2 = 0;
    if (pid > 0) waitpid(pid, &st1, 0);
    if (pid2 > 0) waitpid(pid2, &st2, 0);

    int ok = (pid > 0 && pid2 > 0 && WIFEXITED(st1) && WEXITSTATUS(st1) == 0 &&
              WIFEXITED(st2) && WEXITSTATUS(st2) == 0);
    if (!ok) {
        warn("%s seed failed, keeping read-only system copy", label);
        run_shell(xasprintf("rm -rf '%s'", tmp));
        return 0;
    }
    if (rename(tmp, dst) < 0) {
        err("failed to activate %s: %s", dst, strerror(errno));
        run_shell(xasprintf("rm -rf '%s'", tmp));
        return 0;
    }
    return 1;
}

static int seed_dir(const char *name)
{
    char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
    snprintf(src, sizeof(src), "%s/%s", g_root, name);
    snprintf(dst, sizeof(dst), "%s/%s/%s", g_root, DATA_MNT, name);
    return seed_tree(src, dst, name);
}

/* 单文件播种：目标已存在时不覆盖，避免把用户改过的配置重置回系统默认。 */
static int seed_file(const char *src, const char *dst)
{
    if (!file_exists(src)) return 1;
    if (file_exists(dst)) return 1;
    if (copy_file(src, dst, 0644) < 0) {
        warn("cannot seed %s: %s", dst, strerror(errno));
        return 0;
    }
    return 1;
}

static int bind_over(const char *name)
{
    char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
    snprintf(src, sizeof(src), "%s/%s/%s", g_root, DATA_MNT, name);
    snprintf(dst, sizeof(dst), "%s/%s", g_root, name);
    if (!dir_exists(src)) return 0;
    if (mount(src, dst, NULL, MS_BIND, NULL) < 0) {
        err("bind %s -> %s failed: %s", src, dst, strerror(errno));
        return -1;
    }
    /* 把整棵子树设为 private：MS_BIND|MS_REC 是对自身再做一次 bind，
     * 并不会改变传播属性（M3）。 */
    if (mount(NULL, dst, NULL, MS_REC | MS_PRIVATE, NULL) < 0)
        warn("cannot mark %s private: %s", dst, strerror(errno));
    dbg("writable layer over /%s", name);
    return 0;
}

/* ---------------- /data 布局（M2） ----------------
 * 旧实现把 etc 整棵播种到 /data 再 bind：升级后新系统新增的 /etc 文件
 * 在旧系统里完全看不到，回滚后配置就「退回上一版」。现在改成：
 *   /etc        overlayfs，lower=系统只读 /etc，upper=/data/overlay/<slot>/etc
 *   identity    machine-id/hostname/passwd/shadow/group/localtime 跨槽共享
 *   dpkg/apt    /data/slots/<slot>/，与槽内系统文件强绑定，绝不跨槽共享
 */
static int bind_path(const char *src, const char *dst)
{
    if (mount(src, dst, NULL, MS_BIND, NULL) < 0) {
        warn("bind %s -> %s failed: %s", src, dst, strerror(errno));
        return -1;
    }
    if (mount(NULL, dst, NULL, MS_REC | MS_PRIVATE, NULL) < 0)
        warn("cannot mark %s private: %s", dst, strerror(errno));
    return 0;
}

/* /data/schema：布局版本。读失败视为旧数据（0），由本次启动补写当前版本。 */
static int data_schema_read(void)
{
    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s/%s/schema", g_root, DATA_MNT);
    char *s = read_file(path, NULL);
    if (!s) return 0;
    char *eq = strchr(s, '=');
    int v = atoi(eq ? eq + 1 : s);
    free(s);
    return v;
}

static void data_schema_write(int v)
{
    char path[PATH_MAX_LEN], buf[64];
    snprintf(path, sizeof(path), "%s/%s/schema", g_root, DATA_MNT);
    int n = snprintf(buf, sizeof(buf), "data_schema=%d\n", v);
    if (write_file_atomic(path, buf, (size_t)n) == 0) chmod(path, 0644);
    else warn("cannot write %s: %s", path, strerror(errno));
}

/* machine-id 必须跨槽一致：硬件码确定性生成，重装/换数据分区都不变。
 * 空文件（镜像里 20-rootfs.sh 会清空）也按缺失处理。 */
static void ensure_machine_id(const char *dst)
{
    if (file_exists(dst)) {
        size_t n = 0;
        char *d = read_file(dst, &n);
        if (d) {
            int nonempty = n > 0;
            free(d);
            if (nonempty) return;
        }
    }

    char hw[256];
    if (properos_hwid(hw, sizeof(hw)) == 0) {
        sha256_ctx c;
        uint8_t d[32];
        char hex[65];
        sha256_init(&c);
        sha256_update(&c, hw, strlen(hw));
        sha256_final(&c, d);
        sha256_hex(d, hex);
        hex[32] = '\0';
        if (write_file(dst, hex, 32) == 0) return;
    }

    FILE *f = fopen("/dev/urandom", "rb");
    char id[33] = {0};
    if (f) {
        unsigned char raw[16];
        if (fread(raw, 1, sizeof(raw), f) == sizeof(raw))
            for (int i = 0; i < 16; i++) sprintf(id + i * 2, "%02x", raw[i]);
        fclose(f);
    }
    if (id[0]) write_file(dst, id, 32);
}

static const char *const g_identity_files[] = {
    "machine-id", "hostname", "passwd", "shadow", "group", "localtime",
};

static mode_t identity_mode(const char *name)
{
    if (!strcmp(name, "shadow")) return 0600;
    if (!strcmp(name, "group"))  return 0640;
    if (!strcmp(name, "passwd")) return 0644;
    return 0644;
}

/* 首启初始化 /data/identity：从系统只读副本复制。任何一步失败都返回 0，
 * 调用方据此改用 tmpfs upper（配置不持久化），而不是让 /etc 半残。 */
static int identity_init(void)
{
    char idir[PATH_MAX_LEN];
    snprintf(idir, sizeof(idir), "%s/%s/identity", g_root, DATA_MNT);
    if (mkdir_p(idir, 0700) < 0 && !dir_exists(idir)) {
        err("cannot create %s: %s", idir, strerror(errno));
        return 0;
    }

    for (size_t i = 0; i < ARRAY_LEN(g_identity_files); i++) {
        const char *name = g_identity_files[i];
        char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
        snprintf(src, sizeof(src), "%s/etc/%s", g_root, name);
        snprintf(dst, sizeof(dst), "%s/%s", idir, name);

        if (!strcmp(name, "machine-id")) {
            ensure_machine_id(dst);
            if (!file_exists(dst)) {
                err("cannot initialize %s", dst);
                return 0;
            }
            continue;
        }
        if (!file_exists(src)) continue;
        if (file_exists(dst)) continue;
        if (copy_file(src, dst, identity_mode(name)) < 0) {
            err("cannot seed identity %s: %s", dst, strerror(errno));
            return 0;
        }
    }
    return 1;
}

/* identity 文件必须在 overlay 之后逐个 bind：它们跨槽共享，且不能进 upper
 * （否则回滚时白化/旧副本会把账户信息带回上一版）。 */
static void bind_identity_files(void)
{
    char idir[PATH_MAX_LEN];
    snprintf(idir, sizeof(idir), "%s/%s/identity", g_root, DATA_MNT);

    for (size_t i = 0; i < ARRAY_LEN(g_identity_files); i++) {
        const char *name = g_identity_files[i];
        char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
        snprintf(src, sizeof(src), "%s/%s", idir, name);
        snprintf(dst, sizeof(dst), "%s/etc/%s", g_root, name);
        if (!file_exists(src)) continue;

        /* 目标可能是符号链接（localtime）或 overlay 白化后的缺失项：
         * bind mount 的目标必须是真实文件，否则 EINVAL。 */
        struct stat st;
        if (lstat(dst, &st) == 0 && !S_ISREG(st.st_mode)) unlink(dst);
        if (!file_exists(dst) && write_file(dst, "", 0) < 0) {
            warn("cannot create bind target %s: %s", dst, strerror(errno));
            continue;
        }
        bind_path(src, dst);
    }
}

/* 通用可写层：lower 是系统只读的 /<name>，upper/work 在
 * /data/overlay/<slot>/<name>。用于 /etc（配置）与 /usr（apt 的落脚点）。
 *
 * persistent_ok  能否落 /data。false 时只有 volatile_ok 也 true 才退到 tmpfs：
 *                /etc 必须退（否则系统起不来），/usr 不退——几百 MB 装进内存
 *                没有意义，宁可让 apt 直接写系统分区并告警。
 * mflags        /usr 不能带 MS_NOSUID：sudo 门禁与 passwd 都是 setuid，
 *                加了 nosuid 会让它们直接失效。
 *
 * 返回 1 表示可写层已就位；0 表示没挂上，调用方按各自的旧行为兜底。 */
/* /data/etc 只有在旧版布局里才是「整棵 /etc 的种子」。v2.1 的数据卷自己也在
 * /etc/properos/volume.conf 放元数据（挂载后是 /data/etc/...），绝不能把它
 * 当成旧 seeds 迁进 overlay upper——否则数据卷的 role=data 会盖住系统卷的
 * volume.conf，运行时 bootctl 就会认错自己属于哪个卷组。 */
static int legacy_etc_seed_ok(const char *legacy)
{
    static const char *const marks[] = { "passwd", "shadow", "group", "os-release" };
    for (size_t i = 0; i < ARRAY_LEN(marks); i++) {
        char p[PATH_MAX_LEN];
        snprintf(p, sizeof(p), "%s/%s", legacy, marks[i]);
        if (file_exists(p)) return 1;
    }
    return 0;
}

static int setup_dir_overlay(const char *name, int persistent_ok, int volatile_ok,
                             unsigned long mflags)
{
    char lower[PATH_MAX_LEN], target[PATH_MAX_LEN];
    char upper[PATH_MAX_LEN], work[PATH_MAX_LEN];
    snprintf(lower, sizeof(lower), "%s/%s", g_root, name);
    snprintf(target, sizeof(target), "%s/%s", g_root, name);
    if (!dir_exists(lower)) return 0;

    int is_volatile = 0;
    if (!persistent_ok) {
        if (!volatile_ok) {
            warn("overlay /%s skipped: no persistent /data layer", name);
            return 0;
        }
        const char *tmpfs = "/run/overlay-upper";
        mkdir_p(tmpfs, 0755);
        if (mount("tmpfs", tmpfs, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755,size=64m") < 0 &&
            !mountinfo_mounted(tmpfs)) {
            err("cannot create volatile /%s upper: %s", name, strerror(errno));
            return 0;
        }
        snprintf(upper, sizeof(upper), "%s/%s", tmpfs, name);
        snprintf(work,  sizeof(work),  "%s/.%s-work", tmpfs, name);
        is_volatile = 1;
    } else {
        char base[PATH_MAX_LEN];
        snprintf(base, sizeof(base), "%s/%s/overlay/%s", g_root, DATA_MNT, g_slot);
        if (mkdir_p(base, 0755) < 0 && !dir_exists(base)) {
            err("cannot create %s: %s", base, strerror(errno));
            return 0;
        }

        snprintf(upper, sizeof(upper), "%s/%s", base, name);
        snprintf(work,  sizeof(work),  "%s/.%s-work", base, name);

        /* 旧版 /data/etc 是整棵副本：迁移成 upper，升级后至少保留用户改动。
         * 目标已存在（新布局已建过 upper）时不再覆盖。 */
        if (!strcmp(name, "etc")) {
            char legacy[PATH_MAX_LEN];
            snprintf(legacy, sizeof(legacy), "%s/%s/etc", g_root, DATA_MNT);
            if (!dir_exists(upper) && dir_exists(legacy)) {
                if (!legacy_etc_seed_ok(legacy)) {
                    dbg("ignoring %s: only volume metadata, not a legacy /etc seed", legacy);
                } else {
                    /* 旧布局的 /data/etc 里也可能带着数据卷自己的 volume.conf：
                     * 先读出来，迁移后再写回数据卷根目录，保住 role=data 元数据。 */
                    char lvc[PATH_MAX_LEN];
                    snprintf(lvc, sizeof(lvc), "%s/properos/volume.conf", legacy);
                    char *legacy_vc = read_file(lvc, NULL);
                    if (rename(legacy, upper) == 0) {
                        info("migrated legacy /data/etc into overlay upper");
                        /* 系统卷的 volume.conf 是唯一真值，不能被混进来的数据卷元数据覆盖 */
                        char vc[PATH_MAX_LEN];
                        snprintf(vc, sizeof(vc), "%s/properos/volume.conf", upper);
                        unlink(vc);
                        if (legacy_vc && strstr(legacy_vc, "role=data")) {
                            char dir[PATH_MAX_LEN];
                            snprintf(dir, sizeof(dir), "%s/properos", legacy);
                            mkdir_p(dir, 0755);
                            if (write_file(lvc, legacy_vc, strlen(legacy_vc)) == 0)
                                chmod(lvc, 0644);
                            else
                                warn("cannot restore data volume metadata %s", lvc);
                        }
                    } else {
                        warn("cannot migrate /data/etc into overlay upper: %s", strerror(errno));
                    }
                    free(legacy_vc);
                }
            }
        }
    }

    if (mkdir_p(upper, 0755) < 0 || mkdir_p(work, 0755) < 0) {
        err("cannot create /%s overlay upper/work: %s", name, strerror(errno));
        return 0;
    }

    char opts[3 * PATH_MAX_LEN];
    snprintf(opts, sizeof(opts), "lowerdir=%s,upperdir=%s,workdir=%s", lower, upper, work);
    if (mount("overlay", target, "overlay", mflags, opts) < 0) {
        warn("overlay /%s failed (%s)", name, strerror(errno));
        return 0;
    }
    info("overlay /%s ready (%s)", name, is_volatile ? "volatile" : "persistent");
    return 1;
}

static int slot_state_dir(char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s/slots/%s", g_root, DATA_MNT, g_slot);
    return mkdir_p(out, 0755) == 0 || dir_exists(out);
}

/* dpkg/apt 状态按槽隔离（H1）：它们的记录必须和本槽的系统文件一一对应，
 * 跨槽共享会在回滚后出现「数据库说已装、磁盘上是旧版本」。 */
static int seed_slot_state(void)
{
    char base[PATH_MAX_LEN];
    if (!slot_state_dir(base, sizeof(base))) return 0;

    char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
    snprintf(src, sizeof(src), "%s/var/lib/dpkg", g_root);
    snprintf(dst, sizeof(dst), "%s/dpkg", base);
    if (!seed_tree(src, dst, "slot dpkg database")) return 0;

    snprintf(src, sizeof(src), "%s/var/lib/apt/lists", g_root);
    snprintf(dst, sizeof(dst), "%s/apt-lists", base);
    if (!seed_tree(src, dst, "slot apt lists")) return 0;

    snprintf(src, sizeof(src), "%s/var/lib/apt/extended_states", g_root);
    snprintf(dst, sizeof(dst), "%s/apt-extended_states", base);
    if (!file_exists(src)) {
        if (!file_exists(dst)) write_file(dst, "", 0);
    } else if (!seed_file(src, dst) || !file_exists(dst)) {
        return 0;
    }
    return 1;
}

/* 必须在 bind_over("var") 之后调用：此时 /var 已指向 /data/var。 */
static void bind_slot_state(void)
{
    char base[PATH_MAX_LEN];
    if (!slot_state_dir(base, sizeof(base))) return;

    char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
    snprintf(src, sizeof(src), "%s/dpkg", base);
    snprintf(dst, sizeof(dst), "%s/var/lib/dpkg", g_root);
    if (dir_exists(src)) {
        mkdir_p(dst, 0755);
        bind_path(src, dst);
    }

    snprintf(src, sizeof(src), "%s/apt-lists", base);
    snprintf(dst, sizeof(dst), "%s/var/lib/apt/lists", g_root);
    if (dir_exists(src)) {
        mkdir_p(dst, 0755);
        bind_path(src, dst);
    }

    snprintf(src, sizeof(src), "%s/apt-extended_states", base);
    snprintf(dst, sizeof(dst), "%s/var/lib/apt/extended_states", g_root);
    if (file_exists(src)) {
        if (!file_exists(dst)) write_file(dst, "", 0);
        bind_path(src, dst);
    }
}

static void move_mnt(const char *name)
{
    /* 源必须写绝对路径：相对路径按当前工作目录解析，若 CWD 已切到 g_root，
     * "dev" 就会解析成 <root>/dev —— 那只是一个普通目录，MS_MOVE 直接 EINVAL。 */
    char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
    snprintf(src, sizeof(src), "/%s", name);
    snprintf(dst, sizeof(dst), "%s/%s", g_root, name);
    mkdir_p(dst, 0755);
    if (mount(src, dst, NULL, MS_MOVE, NULL) < 0)
        dbg("move %s skipped: %s", src, strerror(errno));
}

/* ---------------- 锁定态下的 root 控制台管控 ----------------
 * ProLoader 已解锁时维持现状；未解锁时必须在 switch_root 前就剥夺
 * 「边缘控制台直接拿到 root」的路径：
 *   1. tty1 的 agetty --autologin root
 *   2. root 的空密码 / 密码登录
 *   3. 串口控制台通过 securetty 登录 root
 * 普通管理员账户（installer 强制创建）不受影响。
 * 解锁启动时恢复 root 原始 shadow 行（首次锁定时已备份）。
 */
static void build_locked_root_line(const char *orig, char *out, size_t cap)
{
    const char *h = strchr(orig, ':');
    const char *e = h ? strchr(h + 1, ':') : NULL;
    if (!h || !e) { snprintf(out, cap, "root:!:"); return; }
    /* "root:<hash>:rest" -> "root:!:rest" */
    snprintf(out, cap, "root:!%s", e);
}

static char *shadow_rewrite_root(const char *data, const char *root_line)
{
    size_t n = strlen(data);
    char *out = xmalloc(n + strlen(root_line) + 64);
    size_t o = 0;
    char *copy = xstrdup(data);
    char *save = NULL;
    for (char *l = strtok_r(copy, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        const char *use = !strncmp(l, "root:", 5) ? root_line : l;
        size_t ln = strlen(use);
        memcpy(out + o, use, ln);
        o += ln;
        out[o++] = '\n';
    }
    out[o] = '\0';
    free(copy);
    return out;
}

/* 备份放 /data/identity（0600 root:root），不再放在 /etc（C4）：
 * /etc 下的 0644 备份等于把 root 哈希公开给本机任何用户。
 * /data 不可用时退回旧路径，至少还能恢复密码。 */
static void shadow_backup_path(char *out, size_t cap)
{
    char idir[PATH_MAX_LEN];
    snprintf(idir, sizeof(idir), "%s/%s/identity", g_root, DATA_MNT);
    if (mkdir_p(idir, 0700) == 0 && dir_exists(idir)) {
        snprintf(out, cap, "%s/.root-shadow.bak", idir);

        /* 迁移旧版 /etc/.properos-root-shadow（0644，C4）：不迁移的话，
         * 升级前锁定的设备解锁时找不到备份，root 会一直保持锁定。 */
        char legacy[PATH_MAX_LEN];
        snprintf(legacy, sizeof(legacy), "%s/etc/.properos-root-shadow", g_root);
        if (!file_exists(out) && file_exists(legacy)) {
            char *s = read_file(legacy, NULL);
            if (s) {
                if (write_file_mode(out, s, strlen(s), 0600) == 0) unlink(legacy);
                free(s);
            }
        }
        return;
    }
    snprintf(out, cap, "%s/etc/.properos-root-shadow", g_root);
}

static mode_t file_mode_or(const char *path, mode_t def)
{
    struct stat st;
    return stat(path, &st) == 0 ? (st.st_mode & 07777) : def;
}

static void apply_lock_policy(int unlocked, const char *root)
{
    char path[PATH_MAX_LEN];

    /* 1) tty1 自动登录 */
    snprintf(path, sizeof(path), "%s/etc/systemd/system/getty@tty1.service.d", root);
    mkdir_p(path, 0755);
    snprintf(path, sizeof(path),
             "%s/etc/systemd/system/getty@tty1.service.d/autologin.conf", root);
    const char *conf = unlocked
        ? "[Service]\nExecStart=\n"
          "ExecStart=-/sbin/agetty --autologin root --noclear %I $TERM\n"
        : "[Service]\nExecStart=\n"
          "ExecStart=-/sbin/agetty --noclear %I $TERM\n";
    write_file(path, conf, strlen(conf));

    /* 2) root 密码：锁定时替换为 !，解锁时恢复备份。
     * 只在状态真正变化时原子改写；写前检查原文件，避免把被掉电截断的
     * shadow 再写坏一次（H2）。备份权限 0600（C4）。 */
    char shadow[PATH_MAX_LEN], backup[PATH_MAX_LEN];
    snprintf(shadow, sizeof(shadow), "%s/etc/shadow", root);
    shadow_backup_path(backup, sizeof(backup));

    size_t n = 0;
    char *data = read_file(shadow, &n);
    if (data) {
        mode_t smode = file_mode_or(shadow, 0640);
        if (n == 0 || !strstr(data, "root:")) {
            warn("shadow looks truncated or malformed, refusing to rewrite it");
        } else if (!unlocked) {
            char *line = strstr(data, "root:");
            size_t len = strcspn(line, "\n");
            char orig[PATH_MAX_LEN];
            if (len >= sizeof(orig)) len = sizeof(orig) - 1;
            memcpy(orig, line, len);
            orig[len] = '\0';

            char locked[PATH_MAX_LEN];
            build_locked_root_line(orig, locked, sizeof(locked));

            if (!strcmp(orig, locked)) {
                dbg("root account already locked, skip shadow rewrite");
            } else {
                if (!file_exists(backup)) {
                    if (write_file_mode(backup, orig, len, 0600) < 0)
                        warn("cannot write shadow backup %s: %s", backup, strerror(errno));
                    else
                        chmod(backup, 0600);
                }
                char *out = shadow_rewrite_root(data, locked);
                if (write_file_atomic_mode(shadow, out, strlen(out), smode) < 0)
                    err("failed to rewrite shadow: %s", strerror(errno));
                else
                    info("锁定态：已禁用 root 密码登录");
                free(out);
            }
        } else if (file_exists(backup)) {
            char *bak = read_file(backup, NULL);
            if (bak) {
                char line[PATH_MAX_LEN];
                snprintf(line, sizeof(line), "%s", trim(bak));
                char *cur = strstr(data, "root:");
                size_t curlen = cur ? strcspn(cur, "\n") : 0;
                int same = cur && curlen == strlen(line) && !strncmp(cur, line, curlen);
                if (same) {
                    dbg("root account already restored, skip shadow rewrite");
                    unlink(backup);
                } else {
                    char *out = shadow_rewrite_root(data, line);
                    if (write_file_atomic_mode(shadow, out, strlen(out), smode) < 0) {
                        err("failed to restore shadow: %s", strerror(errno));
                    } else {
                        info("解锁态：已恢复 root 账户");
                        unlink(backup);
                    }
                    free(out);
                }
                free(bak);
            }
        }
        free(data);
    }

    /* 3) 串口/控制台 root 登录 */
    snprintf(path, sizeof(path), "%s/etc/securetty", root);
    if (unlocked) {
        static const char tty[] =
            "console\ntty1\ntty2\ntty3\ntty4\ntty5\ntty6\nttyAMA0\nttyS0\n";
        write_file(path, tty, sizeof(tty) - 1);
    } else {
        write_file(path, "", 0);
    }
}

static long long epoch_ms_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void write_boot_status(void)
{
    mkdir_p("/run/properos", 0755);
    kvlist_t st;
    memset(&st, 0, sizeof(st));
    char buf[32];
    snprintf(buf, sizeof(buf), "%ld", (long)time(NULL));
    kv_set(&st, "boot_epoch", buf);
    kv_set(&st, "slot", g_slot);
    kv_set(&st, "stage", "stboot");
    kv_set(&st, "version", PROPEROS_VERSION);
    /* M4/L4：从 ProLoader 起点算到 StBoot 写状态的总耗时（毫秒）。 */
    const char *t0 = getenv("PROPEROS_BOOT_T0_MS");
    if (t0 && *t0) {
        long long elapsed = epoch_ms_now() - atoll(t0);
        if (elapsed < 0) elapsed = 0;
        snprintf(buf, sizeof(buf), "%lld", elapsed);
        kv_set(&st, "elapsed_ms", buf);
    }
    const char *vol = getenv("PROPEROS_VOLUME");
    if (vol && *vol) kv_set(&st, "volume", vol);
    const char *data = getenv("PROPEROS_DATA");
    if (data && *data) kv_set(&st, "data", data);
    kv_save(&st, "/run/properos/boot.status");
    kv_free(&st);
}

/* overlayfs /etc 装不上时的最后兜底：把只读 /etc 绑到临时点，再用 tmpfs 覆盖并
 * 回填（只在内存里，掉电丢失）。v2.1 起不能再用 seed_dir("etc")+bind_over("etc")：
 * 数据卷的 /data/etc 只放 volume.conf 元数据，不是整棵 /etc，直接 bind 会得到
 * 一个只有 volume.conf 的 /etc。 */
static void etc_tmpfs_fallback(void)
{
    char seed[PATH_MAX_LEN], target[PATH_MAX_LEN], lower[PATH_MAX_LEN];
    snprintf(seed, sizeof(seed), "%s/.etc-seed", g_root);
    snprintf(target, sizeof(target), "%s/etc", g_root);
    snprintf(lower, sizeof(lower), "%s/etc", g_root);
    mkdir_p(seed, 0755);
    if (mount(lower, seed, NULL, MS_BIND, NULL) == 0) {
        if (mount("tmpfs", target, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") == 0) {
            char *cmd = xasprintf("cp -a '%s/.' '%s/' 2>/dev/null", seed, target);
            if (cmd) {
                run_shell(cmd);
                free(cmd);
            }
        } else {
            warn("cannot mount tmpfs over /etc: %s", strerror(errno));
        }
        umount2(seed, MNT_DETACH);
    } else {
        warn("cannot bind /etc for tmpfs fallback: %s", strerror(errno));
    }
}

static int switch_root(void)
{
    if (chdir(g_root) < 0) return -1;

    static const char *mnts[] = { "proc", "sys", "dev", "run" };
    /* 关键：若挂载树是 shared，MS_MOVE 会返回 EINVAL（switch_root 失败）。
     * busybox/util-linux 的 switch_root 同样先做这一次 MS_REC|MS_PRIVATE。 */
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
        warn("cannot make mounts private: %s", strerror(errno));

    for (size_t i = 0; i < ARRAY_LEN(mnts); i++) move_mnt(mnts[i]);

    /* switch_root 前把页缓存刷盘（M4）：ProLoader 写入的 tries 计数、
     * 以及这里的 shadow/boot.status 都必须落地，掉电后回滚计数才准确。 */
    sync();
    sync();

    if (mount(".", "/", NULL, MS_MOVE, NULL) < 0) {
        err("switch_root failed: %s", strerror(errno));
        return -1;
    }
    if (chroot(".") < 0) return -1;
    chdir("/");
    return 0;
}

/* 用户态 confirm 写不了 ESP 时会留下 /data/.pending-confirm；
 * 下次引导由 StBoot 用 PROPEROS_ESP 自行挂载 ESP 补写 tries=0。
 * 这是「bootconfirm 失败 -> tries 永不清零 -> 误回滚」的兜底（§3.3）。 */
static void settle_pending_confirm(void)
{
    char flag[PATH_MAX_LEN];
    snprintf(flag, sizeof(flag), "%s/%s/.pending-confirm", g_root, DATA_MNT);

    kvlist_t req;
    if (kv_load(&req, flag) < 0) return;

    const char *slot = kv_get(&req, "slot", "");
    if (strcmp(slot, "a") && strcmp(slot, "b")) {
        warn("ignoring malformed %s", flag);
        kv_free(&req);
        unlink(flag);
        return;
    }

    const char *esp = getenv("PROPEROS_ESP");
    if (!esp || !*esp) {
        warn("pending confirmation for slot %s, but ESP is unknown", slot);
        kv_free(&req);
        return;
    }

    const char *mnt = "/run/esp-confirm";
    mkdir_p(mnt, 0755);
    if (mount(esp, mnt, "vfat", 0, "utf8") < 0) {
        warn("cannot mount ESP to settle pending confirmation: %s", strerror(errno));
        kv_free(&req);
        return;
    }

    /* v2.1：槽状态按卷隔离；旧版没有 volume_uuid 的标记继续写全局 slotstate */
    const char *vuuid = kv_get(&req, "volume_uuid", "");
    char state[PATH_MAX_LEN], key[32], epoch[32];
    if (volume_uuid_ok(vuuid))
        snprintf(state, sizeof(state), "%s/proloader/volumes/%s/slotstate", mnt, vuuid);
    else
        snprintf(state, sizeof(state), "%s/proloader/slotstate", mnt);
    {
        char dir[PATH_MAX_LEN];
        snprintf(dir, sizeof(dir), "%s", state);
        char *slash = strrchr(dir, '/');
        if (slash) { *slash = '\0'; mkdir_p(dir, 0755); }
    }
    kvlist_t st;
    if (kv_load(&st, state) == 0) {
        if (volume_uuid_ok(vuuid)) kv_set(&st, "volume_uuid", vuuid);
        snprintf(key, sizeof(key), "%s_tries", slot);
        kv_set(&st, key, "0");
        snprintf(key, sizeof(key), "%s_good", slot);
        kv_set(&st, key, "1");
        snprintf(key, sizeof(key), "%s_confirmed_epoch", slot);
        snprintf(epoch, sizeof(epoch), "%ld", (long)time(NULL));
        kv_set(&st, key, epoch);
        kv_set(&st, "rescue_count", "0");
        if (kv_save(&st, state) == 0) {
            info("pending boot confirmation for slot %s applied", slot);
            unlink(flag);
        } else {
            warn("failed to write slotstate while settling pending confirmation");
        }
        kv_free(&st);
    }
    sync();
    umount2(mnt, MNT_DETACH);
    kv_free(&req);
}

int main(int argc, char **argv)
{
    plog_open("stboot");

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) g_root = argv[++i];
        else if (!strcmp(argv[i], "--slot") && i + 1 < argc) g_slot = argv[++i];
        else if (!strcmp(argv[i], "--help")) {
            printf("usage: stboot [--root /sysroot] [--slot a|b]\n");
            return 0;
        } else if (!strcmp(argv[i], "--version")) {
            printf("StBoot %s (%s / %s)\n", PROPEROS_VERSION, PROPEROS_VENDOR, PROPEROS_AUTHOR);
            return 0;
        }
    }

    info("StBoot start, root %s, slot %s", g_root, g_slot);

    /* 槽名会拼进 /data/overlay/<slot> 与 /data/slots/<slot> 的路径：
     * 只接受 a/b，避免 --slot ../../x 把可写层指到别处。 */
    if (strcmp(g_slot, "a") && strcmp(g_slot, "b")) {
        warn("invalid slot '%s', falling back to a", g_slot);
        g_slot = "a";
    }

    char datadev[PATH_MAX_LEN];
    char datamnt[PATH_MAX_LEN];
    snprintf(datamnt, sizeof(datamnt), "%s/%s", g_root, DATA_MNT);

    int have_data = 0, have_datamnt = 0, ephemeral = 0;
    if (resolve_data(datadev, sizeof(datadev)) == 0) {
        if (mkdir_p(datamnt, 0755) == 0 || dir_exists(datamnt)) {
            have_datamnt = 1;
            if (mount_data(datadev, datamnt) == 0)
                have_data = 1;
            else
                warn("data partition mount failed: %s", strerror(errno));
        } else {
            err("cannot create data mount point %s: %s", datamnt, strerror(errno));
        }
    } else {
        warn("no data partition found");
    }

    /* 数据分区不可用也不能让系统「看起来启动成功、实际每次都被回滚」：
     * 用 tmpfs 顶上 /data，让首启服务仍能执行，只是掉电丢失。
     * 此时设置 EPHEMERAL 标记，firstboot 只做最小初始化（M7）。 */
    if (!have_data && have_datamnt) {
        if (mount("tmpfs", datamnt, "tmpfs", MS_NOSUID | MS_NODEV,
                  "mode=0755,size=512m") == 0) {
            warn("using ephemeral /data (changes will be lost on reboot)");
            have_data = 1;
            ephemeral = 1;
        }
    }

    /* 标记临时 /data：firstboot 每次启动都会看到 .first-boot，
     * 必须跳过 chown -R / ssh-keygen 这类重操作（M7）。 */
    if (ephemeral) {
        setenv("PROPEROS_EPHEMERAL", "1", 1);
        mkdir_p("/run/properos", 0755);
        write_file("/run/properos/ephemeral", "1", 1);
        chmod("/run/properos/ephemeral", 0644);
    }

    if (have_data) {
        /* /data 布局版本协商（H8）：旧系统读到更高 schema 时不能去解析新
         * 格式，改用「只读 + 最小服务」的安全模式，由用户决定继续或恢复出厂。 */
        int schema = data_schema_read();
        int safe_mode = 0;
        if (schema > PROPEROS_DATA_SCHEMA) {
            safe_mode = 1;
            warn("/data schema %d is newer than supported %d, entering safe mode",
                 schema, PROPEROS_DATA_SCHEMA);
            setenv("PROPEROS_SAFE", "1", 1);
            mkdir_p("/run/properos", 0755);
            if (write_file("/run/properos/safe-mode", "1", 1) == 0)
                chmod("/run/properos/safe-mode", 0644);
        } else if (schema < PROPEROS_DATA_SCHEMA) {
            data_schema_write(PROPEROS_DATA_SCHEMA);
        }

        /* 跨槽共享的身份文件：machine-id / hostname / passwd / shadow / group / localtime */
        int identity_ok = identity_init();
        if (!identity_ok)
            warn("identity init failed: /etc will run on a volatile layer");

        /* 补写上次未落盘的启动确认（必须在挂可写层之前，路径仍是真实 /data） */
        settle_pending_confirm();

        /* /etc 用 overlayfs：lower 是系统只读副本，upper 按槽隔离。
         * 失败时退回旧行为（整棵播种 + bind），至少还能启动。 */
        int etc_overlay = setup_dir_overlay("etc", !safe_mode && identity_ok, 1,
                                            MS_NOSUID | MS_NODEV);

        /* /usr 同样挂一层 overlay：apt 是默认包管理器，装进来的文件必须落到
         * /data，系统分区保持干净、能按槽回滚，而路径仍是 /usr/bin/...
         * 必须在任何 /usr 下的二进制被执行前挂好，所以放在 seed_dir/bind_over
         * 与 switch_root 之前。safe mode（/data 版本比本系统新）下不挂，
         * 不去动未知布局的数据分区，交给用户决定继续或恢复出厂。 */
        setup_dir_overlay("usr", !safe_mode, 0, 0);

        int ok_var  = seed_dir("var");
        int ok_home = seed_dir("home");
        int ok_root = seed_dir("root");

        /* dpkg/apt 状态按槽隔离：必须在 bind_over("var") 之前播种，
         * 否则读到的是 /data/var 里跨槽共享的旧数据库（H1）。 */
        if (!seed_slot_state())
            warn("cannot seed per-slot dpkg state; apt/dpkg may share cross-slot data");

        if (!etc_overlay) {
            warn("overlay /etc unavailable: using volatile tmpfs /etc fallback");
            etc_tmpfs_fallback();
        }
        if (ok_var)  bind_over("var");
        if (ok_home) bind_over("home");
        if (ok_root) bind_over("root");

        if (ok_var) bind_slot_state();
        bind_identity_files();
    } else {
        /* 无数据分区：把原始 /etc /var 先绑定到临时点，再用 tmpfs 覆盖并回填，
         * 保证系统仍能启动且配置完整（仅在内存中，掉电丢失） */
        char p[PATH_MAX_LEN];
        etc_tmpfs_fallback();
        snprintf(p, sizeof(p), "%s/var", g_root);
        mount("tmpfs", p, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755");
    }

    /* ProLoader 只在校验过 ESP 解锁记录后才会设置该环境变量 */
    const char *unlock_env = getenv("PROPEROS_UNLOCKED");
    int is_unlocked = unlock_env && !strcmp(unlock_env, "1");

    /* 锁定态下先剥夺 root 控制台入口，再进入真正的系统 */
    apply_lock_policy(is_unlocked, g_root);

    write_boot_status();

    /* 把 ProLoader 解锁状态带到运行期（/run 会随 switch_root 进入新根）：
     * sudo 门禁只信任这个由引导链写入、root 拥有的标记。 */
    mkdir_p("/run/properos", 0755);
    /* 当前卷组 UUID 交给运行期 bootctl：它据此找到按卷隔离的 slotstate，
     * 不依赖可能被 overlay upper 遮蔽的 /etc/properos/volume.conf。 */
    const char *vol_env = getenv("PROPEROS_VOLUME");
    if (volume_uuid_ok(vol_env)) {
        if (write_file("/run/properos/volume_uuid", vol_env, strlen(vol_env)) == 0)
            chmod("/run/properos/volume_uuid", 0644);
    }
    if (is_unlocked) {
        if (write_file("/run/properos/unlocked", "1", 1) == 0)
            chmod("/run/properos/unlocked", 0644);
    } else {
        unlink("/run/properos/unlocked");
    }

    /* 首启标记：供 properd 做一次性初始化 */
    char flag[PATH_MAX_LEN];
    snprintf(flag, sizeof(flag), "%s/%s/.first-boot", g_root, DATA_MNT);
    if (have_data && access(flag, F_OK) < 0) write_file(flag, "", 0);

    if (switch_root() < 0) {
        err("cannot switch to system root");
        return 1;
    }

    info("system ready, starting init");
    setenv("PROPEROS_SLOT", g_slot, 1);
    char *init_argv[] = { "/sbin/init", NULL };
    execv("/sbin/init", init_argv);

    /* 兜底：systemd 缺失时用 shell */
    char *sh_argv[] = { "/bin/sh", NULL };
    execv("/bin/sh", sh_argv);
    return 1;
}
