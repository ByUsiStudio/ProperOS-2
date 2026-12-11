/* ProperOS 25.0.0 Mobile · StBoot
 *
 * 角色：引导阶段 2，接管 ProLoader 挂载好的只读系统分区，完成：
 *   1. 挂载 /data 数据分区（读写）
 *   2. 首次启动时从系统种子初始化 /data 下的 etc、var、home、root
 *   3. 以 bind mount 叠加为可写层（系统本体保持只读，可 A/B 回滚）
 *   4. 迁移 /proc /sys /dev /run 并 switch_root 到真正的 init
 *
 * 开发者：ByUsi Studio · 北啊呢
 */
#define _GNU_SOURCE
#include "../common/properos.h"
#include "../common/sha256.h"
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
    for (size_t i = 0; i < ARRAY_LEN(types); i++) {
        if (mount(dev, target, types[i], MS_NOSUID | MS_NODEV, "rw") == 0) {
            info("data partition %s mounted (%s)", dev, types[i]);
            return 0;
        }
    }
    return -1;
}

/* 把系统种子复制到数据分区（仅首次或缺失时）。
 * 先解到临时目录，成功后再 rename 就位：这样中途失败不会留下一个
 * 「目录已存在」的半成品，让下次启动误以为播种完成。
 * 返回 1 表示 dst 可用，0 表示失败。 */
static int seed_dir(const char *name)
{
    char src[PATH_MAX_LEN], dst[PATH_MAX_LEN], tmp[PATH_MAX_LEN];
    snprintf(src, sizeof(src), "%s/%s", g_root, name);
    snprintf(dst, sizeof(dst), "%s/%s/%s", g_root, DATA_MNT, name);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", dst, (int)getpid());

    if (!dir_exists(src)) return 1;         /* 系统本来没有这个目录 */
    if (dir_exists(dst)) {
        dbg("/data/%s exists, skipping seed", name);
        return 1;
    }

    info("first boot: seeding /data/%s", name);
    run_shell(xasprintf("rm -rf '%s'", tmp));
    if (mkdir_p(tmp, 0755) < 0) {
        err("failed to create %s: %s", tmp, strerror(errno));
        return 0;
    }

    /* 用系统 tar 保留权限与符号链接；initramfs 内为 busybox tar */
    char *argv[] = { "tar", "-C", src, "-cf", "-", ".", NULL };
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
        warn("/data/%s seed failed, keeping read-only system copy", name);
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
    kv_save(&st, "/run/properos/boot.status");
    kv_free(&st);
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

    char state[PATH_MAX_LEN], key[32], epoch[32];
    snprintf(state, sizeof(state), "%s/proloader/slotstate", mnt);
    kvlist_t st;
    if (kv_load(&st, state) == 0) {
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
        /* 首次启动种子；只有播种成功才 bind 覆盖，失败时保留只读系统副本。
         * 旧实现不管 tar 失败都 bind，半成品 /data/etc 会永久生效。 */
        int ok_etc  = seed_dir("etc");
        int ok_var  = seed_dir("var");
        int ok_home = seed_dir("home");
        int ok_root = seed_dir("root");
        /* 设备标识：由硬件唯一标识确定性生成，重装/换数据分区后仍然一致。
         * 旧实现用 /dev/urandom，导致 machine-id 每次重建 /data 都变，
         * 依赖它的设备码与各类本地绑定一起失效。 */
        char mid[PATH_MAX_LEN];
        snprintf(mid, sizeof(mid), "%s/%s/etc/machine-id", g_root, DATA_MNT);
        if (!file_exists(mid)) {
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
                write_file(mid, hex, 32);
            } else {
                FILE *f = fopen("/dev/urandom", "rb");
                char id[33] = {0};
                if (f) {
                    unsigned char raw[16];
                    if (fread(raw, 1, sizeof(raw), f) == sizeof(raw))
                        for (int i = 0; i < 16; i++) sprintf(id + i * 2, "%02x", raw[i]);
                    fclose(f);
                }
                if (id[0]) write_file(mid, id, 32);
            }
        }
        /* 补写上次未落盘的启动确认（必须在 bind_over 之前，路径仍是真实 /data） */
        settle_pending_confirm();

        if (ok_etc)  bind_over("etc");
        if (ok_var)  bind_over("var");
        if (ok_home) bind_over("home");
        if (ok_root) bind_over("root");
    } else {
        /* 无数据分区：把原始 /etc /var 先绑定到临时点，再用 tmpfs 覆盖并回填，
         * 保证系统仍能启动且配置完整（仅在内存中，掉电丢失） */
        char seed[PATH_MAX_LEN], p[PATH_MAX_LEN];
        snprintf(seed, sizeof(seed), "%s/.etc-seed", g_root);
        mkdir_p(seed, 0755);
        if (mount("/sysroot/etc", seed, NULL, MS_BIND, NULL) == 0) {
            snprintf(p, sizeof(p), "%s/etc", g_root);
            if (mount("tmpfs", p, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") == 0) {
                run_shell("cp -a /sysroot/.etc-seed/. /sysroot/etc/ 2>/dev/null");
            }
            umount2(seed, MNT_DETACH);
        }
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
