/* ProperOS 25.0.0 Mobile · papp
 *
 * 角色：应用包管理与沙箱运行器。
 *   包格式 .papp = tar.gz，内含
 *     manifest.conf   应用清单（id/name/version/entry/icon/permissions）
 *     root/           应用文件树
 *     icon.png        可选图标
 *   运行：独立 mount/pid/uts/ipc 命名空间 + 只读系统目录 + 私有可写目录
 *
 * 开发者：ByUsi Studio · 北啊呢
 */
#define _GNU_SOURCE
#include "../common/properos.h"
#include "../common/sha256.h"
#include "../common/libpro/libpro.h"
#include <sched.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <pwd.h>
#include <grp.h>
#include <ctype.h>
#include <linux/capability.h>

#define APP_DIR "/data/apps"

static void usage(void)
{
    printf("ProperOS papp %s — 应用包管理器\n\n", PROPEROS_VERSION);
    printf("用法:\n");
    printf("  papp install <包.papp>     安装应用\n");
    printf("  papp remove <应用ID>       卸载应用\n");
    printf("  papp list                  列出已安装应用\n");
    printf("  papp info <应用ID>         查看应用信息\n");
    printf("  papp run <应用ID> [参数]   在沙箱中运行\n");
    printf("  papp verify <包.papp>      校验包完整性\n");
    printf("  papp pack <目录> <输出>    打包应用（开发用）\n");
}

/* 应用 ID 会被拼进 shell 命令与文件路径，必须是白名单字符：
 * 只允许字母、数字、点、下划线、连字符，且不能以点开头、不能含 ".."。
 * 这样既挡住路径穿越（../../etc），也挡住单引号注入（rm -rf '...'）。 */
static int valid_app_id(const char *id)
{
    if (!id || !*id) return 0;
    size_t n = strlen(id);
    if (n > 96 || id[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-')) return 0;
    }
    return strstr(id, "..") == NULL;
}

static int app_path(const char *id, const char *suffix, char *out, size_t outlen)
{
    if (!valid_app_id(id)) return -1;
    snprintf(out, outlen, APP_DIR "/%s%s", id, suffix ? suffix : "");
    return 0;
}

static int load_manifest(const char *id, kvlist_t *kv)
{
    char p[PATH_MAX_LEN];
    if (app_path(id, "/manifest.conf", p, sizeof(p)) < 0) return -1;
    return kv_load(kv, p);
}

static int do_verify(const char *pkg)
{
    char hex[65];
    if (sha256_file(pkg, hex) < 0) { err("无法读取 %s", pkg); return 1; }
    printf("包: %s\nSHA-256: %s\n", pkg, hex);

    char sums[PATH_MAX_LEN];
    snprintf(sums, sizeof(sums), "%s.sha256", pkg);
    if (file_exists(sums)) {
        size_t n = 0;
        char *data = read_file(sums, &n);
        if (data) {
            char expect[65] = {0};
            sscanf(data, "%64s", expect);
            free(data);
            if (strcasecmp(expect, hex)) { printf("结果: 校验失败\n"); return 1; }
            printf("结果: 校验通过\n");
            return 0;
        }
    }
    printf("结果: 无 .sha256 旁文件，仅显示摘要\n");
    return 0;
}

static int do_install(const char *pkg)
{
    if (geteuid() != 0) { err("安装应用需要 root"); return 1; }
    if (!file_exists(pkg)) { err("包不存在: %s", pkg); return 1; }

    char tmp[] = "/tmp/papp.XXXXXX";
    char *dir = mkdtemp(tmp);
    if (!dir) { err("创建临时目录失败: %s", strerror(errno)); return 1; }

    int rc = 1, have_kv = 0, have_new = 0;
    kvlist_t kv;
    char dest[PATH_MAX_LEN] = {0};
    char newdir[PATH_MAX_LEN] = {0};

    char *tar_argv[] = { "tar", "-xzf", (char *)pkg, "-C", dir, NULL };
    if (run_cmd(tar_argv) != 0) { err("解包失败（不是有效的 .papp）"); goto out; }

    char mpath[PATH_MAX_LEN];
    snprintf(mpath, sizeof(mpath), "%s/manifest.conf", dir);
    if (kv_load(&kv, mpath) < 0) { err("包内缺少 manifest.conf"); goto out; }
    have_kv = 1;

    /* 商店策略：只安装应用商店签名过的 .papp（旁文件 .sig，SHA-256 签名） */
    char sigpath[PATH_MAX_LEN];
    snprintf(sigpath, sizeof(sigpath), "%s.sig", pkg);
    int dev_unsigned = parse_bool(getenv("PROPEROS_DEV_ALLOW_UNSIGNED"), 0);
    if (!file_exists(sigpath)) {
        if (!dev_unsigned) {
            err("应用包未签名：只允许安装应用商店提供的软件");
            goto out;
        }
        warn("开发模式：允许未签名应用包");
    } else if (!file_exists("/etc/properos/keys/store.pub")) {
        err("系统未配置应用商店公钥，拒绝安装");
        goto out;
    } else if (!file_exists("/usr/bin/openssl")) {
        err("缺少 openssl，无法校验应用商店签名");
        goto out;
    } else {
        char *vargv[] = { "openssl", "dgst", "-sha256", "-verify",
                          "/etc/properos/keys/store.pub", "-signature", sigpath,
                          (char *)pkg, NULL };
        if (run_cmd_quiet(vargv) != 0) {
            err("应用包签名校验失败");
            goto out;
        }
    }

    const char *id = kv_get(&kv, "id", NULL);
    const char *name = kv_get(&kv, "name", id);
    const char *version = kv_get(&kv, "version", "0");
    if (!id || !*id) { err("manifest 缺少 id"); goto out; }
    if (app_path(id, NULL, dest, sizeof(dest)) < 0) { err("非法应用 ID: %s", id); goto out; }

    /* 包内文件校验；清单里的路径必须是包内相对路径（拒绝 .. 与绝对路径） */
    char vpath[PATH_MAX_LEN];
    snprintf(vpath, sizeof(vpath), "%s/SHA256SUMS", dir);
    if (file_exists(vpath)) {
        char *data = read_file(vpath, NULL);
        if (data) {
            char *save = NULL;
            int bad = 0;
            for (char *l = strtok_r(data, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
                char expect[65], fn[PATH_MAX_LEN], act[65], fp[PATH_MAX_LEN + 256];
                if (parse_sha256_line(l, expect, sizeof(expect), fn, sizeof(fn)) < 0) continue;
                if (fn[0] == '/' || strstr(fn, "..")) {
                    err("清单包含非法路径: %s", fn);
                    bad = 1;
                    break;
                }
                snprintf(fp, sizeof(fp), "%s/%s", dir, fn);
                if (sha256_file(fp, act) < 0 || strcasecmp(act, expect)) {
                    err("文件校验失败: %s", fn);
                    bad = 1;
                    break;
                }
            }
            free(data);
            if (bad) goto out;
            info("包内容校验通过");
        }
    }

    /* 版本比较：允许覆盖升级 */
    char oldver[64] = "0";
    kvlist_t old;
    char oldpath[PATH_MAX_LEN];
    snprintf(oldpath, sizeof(oldpath), "%s/manifest.conf", dest);
    if (kv_load(&old, oldpath) == 0) {
        snprintf(oldver, sizeof(oldver), "%s", kv_get(&old, "version", "0"));
        kv_free(&old);
    }

    info("安装 %s %s → %s（原版本 %s）", name, version, dest, oldver);

    snprintf(newdir, sizeof(newdir), "%s.new", dest);
    run_shell(xasprintf("rm -rf '%s'", newdir));
    if (mkdir_p(newdir, 0755) < 0) { err("创建目录失败"); goto out; }
    have_new = 1;

    char srcmanifest[PATH_MAX_LEN], dstmanifest[PATH_MAX_LEN];
    snprintf(srcmanifest, sizeof(srcmanifest), "%s/manifest.conf", dir);
    snprintf(dstmanifest, sizeof(dstmanifest), "%s/manifest.conf", newdir);
    if (copy_file(srcmanifest, dstmanifest, 0644) < 0) { err("写入 manifest 失败"); goto out; }

    char srcroot[PATH_MAX_LEN], dstroot[PATH_MAX_LEN];
    snprintf(srcroot, sizeof(srcroot), "%s/root", dir);
    snprintf(dstroot, sizeof(dstroot), "%s/root", newdir);
    if (dir_exists(srcroot)) {
        mkdir_p(dstroot, 0755);
        run_shell(xasprintf("cp -a '%s/.' '%s/'", srcroot, dstroot));
    }

    char icon[PATH_MAX_LEN], dsticon[PATH_MAX_LEN];
    snprintf(icon, sizeof(icon), "%s/icon.png", dir);
    if (file_exists(icon)) {
        snprintf(dsticon, sizeof(dsticon), "%s/icon.png", newdir);
        copy_file(icon, dsticon, 0644);
    }

    /* 原子切换：旧版本改名备份 → 新版本就位 → 删备份。
     * 用 rename(2) 而不是 shell mv，避免路径里的特殊字符与半途失败。 */
    char olddir[PATH_MAX_LEN];
    snprintf(olddir, sizeof(olddir), "%s.old", dest);
    run_shell(xasprintf("rm -rf '%s'", olddir));
    int had_old = dir_exists(dest);

    /* 升级时把用户数据 /data、/home 先挪进新目录，否则换完删旧目录
     * 会把应用私有数据一起删掉（旧实现就是这样）。 */
    if (had_old) {
        static const char *keep[] = { "data", "home" };
        for (size_t ki = 0; ki < ARRAY_LEN(keep); ki++) {
            char from[PATH_MAX_LEN], to[PATH_MAX_LEN];
            snprintf(from, sizeof(from), "%s/%s", dest, keep[ki]);
            snprintf(to, sizeof(to), "%s/%s", newdir, keep[ki]);
            if (!dir_exists(from)) continue;
            if (dir_exists(to)) run_shell(xasprintf("rm -rf '%s'", to));
            if (rename(from, to) < 0)
                warn("保留 %s 失败: %s", from, strerror(errno));
        }
    }

    if (had_old && rename(dest, olddir) < 0) {
        err("备份旧版本失败: %s", strerror(errno));
        goto out;
    }
    if (rename(newdir, dest) < 0) {
        err("切换新版本失败: %s", strerror(errno));
        if (had_old) rename(olddir, dest);
        goto out;
    }
    have_new = 0;
    if (had_old) run_shell(xasprintf("rm -rf '%s'", olddir));
    /* 应用私有数据 */
    run_shell(xasprintf("mkdir -p '%s/data' '%s/home' && chown -R 10000:10000 '%s/data' '%s/home'",
                        dest, dest, dest, dest));

    printf("已安装 %s（%s %s）\n", name, id, version);
    rc = 0;

out:
    if (have_kv) kv_free(&kv);
    if (have_new && newdir[0]) run_shell(xasprintf("rm -rf '%s'", newdir));
    run_shell(xasprintf("rm -rf %s", dir));
    return rc;
}

static int do_remove(const char *id)
{
    char dest[PATH_MAX_LEN];
    if (app_path(id, NULL, dest, sizeof(dest)) < 0) { err("非法应用 ID"); return 1; }
    if (!dir_exists(dest)) { err("应用未安装: %s", id); return 1; }

    if (parse_bool(getenv("PAPP_FORCE"), 0)) {
        run_shell(xasprintf("rm -rf '%s'", dest));
        printf("已卸载 %s\n", id);
        return 0;
    }
    /* 保留用户数据至回收站 */
    char trash[PATH_MAX_LEN];
    snprintf(trash, sizeof(trash), "/data/.trash/%s.%ld", id, (long)time(NULL));
    mkdir_p("/data/.trash", 0755);
    run_shell(xasprintf("mv '%s' '%s'", dest, trash));
    printf("已卸载 %s（用户数据保留在 %s）\n", id, trash);
    return 0;
}

static int do_list(void)
{
    DIR *d = opendir(APP_DIR);
    if (!d) { printf("尚无已安装应用\n"); return 0; }
    printf("%-34s %-22s %-10s %s\n", "应用 ID", "名称", "版本", "入口");
    printf("%-34s %-22s %-10s %s\n", "----------------------------------",
           "----------------------", "----------", "----------------");
    struct dirent *de;
    int n = 0;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        kvlist_t kv;
        if (load_manifest(de->d_name, &kv) < 0) continue;
        printf("%-34s %-22s %-10s %s\n", de->d_name,
               kv_get(&kv, "name", "?"), kv_get(&kv, "version", "?"),
               kv_get(&kv, "entry", "?"));
        kv_free(&kv);
        n++;
    }
    closedir(d);
    if (!n) printf("（空）\n");
    return 0;
}

static int do_info(const char *id)
{
    kvlist_t kv;
    if (load_manifest(id, &kv) < 0) { err("应用未安装: %s", id); return 1; }
    printf("应用 ID   : %s\n", id);
    for (size_t i = 0; i < kv.n; i++)
        printf("%-10s: %s\n", kv.items[i].key, kv.items[i].val);
    kv_free(&kv);
    return 0;
}

static char g_base[PATH_MAX_LEN];

/* 在命名空间中构建根并执行入口 */
static int sandbox_exec(const char *id, const char *approot, const char *entry, int net, char **args)
{
    if (unshare(CLONE_NEWNS | CLONE_NEWUTS | CLONE_NEWIPC | (net ? 0 : CLONE_NEWNET)) < 0) {
        err("创建命名空间失败: %s（需要 root）", strerror(errno));
        return 1;
    }
    mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);

    char root[PATH_MAX_LEN];
    snprintf(root, sizeof(root), "%s/root", g_base);
    mkdir_p(root, 0755);

    if (mount(approot, root, NULL, MS_BIND | MS_REC, NULL) < 0) {
        err("挂载应用根失败: %s", strerror(errno));
        return 1;
    }

    static const char *sysdirs[] = { "/usr", "/lib", "/lib64", "/bin", "/sbin", "/etc", "/var" };
    for (size_t i = 0; i < ARRAY_LEN(sysdirs); i++) {
        if (!dir_exists(sysdirs[i])) continue;
        char dst[PATH_MAX_LEN];
        snprintf(dst, sizeof(dst), "%s%s", root, sysdirs[i]);
        mkdir_p(dst, 0755);
        if (mount(sysdirs[i], dst, NULL, MS_BIND | MS_REC, NULL) < 0)
            warn("绑定 %s 失败: %s", sysdirs[i], strerror(errno));
        else
            mount(NULL, dst, NULL, MS_BIND | MS_REMOUNT | MS_RDONLY | MS_REC, NULL);
    }

    /* ProSD 的 socket 必须进沙箱，否则应用拿不到任何系统属性（连不上即只读降级）。
     * 只挂 /run/prosd 这一个子目录：/run/properos/unlocked 是 sudo-gate 的判据，
     * 把整个 /run 挂进来没有必要，也扩大未来误挂的风险。 */
    if (dir_exists("/run/prosd")) {
        char rp[PATH_MAX_LEN];
        snprintf(rp, sizeof(rp), "%s/run/prosd", root);
        mkdir_p(rp, 0755);
        if (mount("/run/prosd", rp, NULL, MS_BIND, NULL) < 0) {
            warn("绑定 /run/prosd 失败: %s", strerror(errno));
        } else {
            mount(NULL, rp, NULL, MS_BIND | MS_REMOUNT | MS_RDONLY, NULL);
        }
    }

    char proc[PATH_MAX_LEN], dev[PATH_MAX_LEN], tmp[PATH_MAX_LEN];
    snprintf(proc, sizeof(proc), "%s/proc", root);
    snprintf(dev, sizeof(dev), "%s/dev", root);
    snprintf(tmp, sizeof(tmp), "%s/tmp", root);
    mkdir_p(proc, 0555); mkdir_p(dev, 0755); mkdir_p(tmp, 01777);
    mount("proc", proc, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    mount("/dev", dev, NULL, MS_BIND | MS_REC, NULL);
    mount("tmpfs", tmp, "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777,size=64m");

    /* 应用私有可写目录：/data 与 /home */
    char appdir[PATH_MAX_LEN], appdata[PATH_MAX_LEN], apphome[PATH_MAX_LEN];
    snprintf(appdir, sizeof(appdir), APP_DIR "/%s", id);
    snprintf(appdata, sizeof(appdata), "%s/data", appdir);
    snprintf(apphome, sizeof(apphome), "%s/home", appdir);
    mkdir_p(appdata, 0700);
    mkdir_p(apphome, 0700);

    char dst[PATH_MAX_LEN];
    snprintf(dst, sizeof(dst), "%s/data", root);
    mkdir_p(dst, 0700);
    mount(appdata, dst, NULL, MS_BIND, NULL);
    snprintf(dst, sizeof(dst), "%s/home", root);
    mkdir_p(dst, 0700);
    mount(apphome, dst, NULL, MS_BIND, NULL);

    /* pivot_root 的 put_old 必须在新根「之下」，旧代码传的是 root 的兄弟目录
     * g_base/.old，内核只会返回 EINVAL，于是每次都退化到 chroot。
     * 这里用 pivot_root(".", ".") 的惯用法：切到新根后把旧根叠在 "." 上，
     * 再 MNT_DETACH 摘掉旧根，不用额外目录。 */
    if (chdir(root) < 0) { err("切换目录失败: %s", strerror(errno)); return 1; }
    if (syscall(SYS_pivot_root, ".", ".") == 0) {
        umount2(".", MNT_DETACH);
        chdir("/");
    } else {
        /* 某些受限环境（容器内、rootfs 不是挂载点）不允许 pivot_root，
         * 退化为 chroot；随后丢弃全部 capability 并切换到非特权 uid。 */
        if (chroot(".") < 0) {
            err("pivot_root 与 chroot 均失败: %s", strerror(errno));
            return 1;
        }
        chdir("/");
    }

    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);

    /* 注册沙箱根：ProSD 只认 root inode 判定主体，不信任 app_id 字符串。
     * 必须在 setuid(10000) 之前完成，否则 ProSD 会以「发送者不是 root」拒绝。 */
    struct stat rst;
    if (stat("/", &rst) == 0) {
        if (pro_register(id, (uint64_t)rst.st_dev, (uint64_t)rst.st_ino) < 0)
            warn("向 ProSD 注册应用沙箱失败: %s（应用将拿不到任何权限）", id);
    }
    pro_fini();

    /* 应用以非特权 uid 运行（必须在清空 capability 之前完成，否则 EPERM） */
    if (geteuid() == 0) {
        if (setgroups(0, NULL) < 0) warn("setgroups: %s", strerror(errno));
        if (setgid(10000) < 0) warn("setgid: %s", strerror(errno));
        if (setuid(10000) < 0) warn("setuid: %s", strerror(errno));
    }

    /* 降权后清空 capability（非 root 已无 capability，此处为双保险） */
    struct __user_cap_header_struct hdr = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct cap[2] = { {0}, {0} };
    if (syscall(SYS_capset, &hdr, cap) < 0) dbg("capset: %s", strerror(errno));
    setenv("HOME", "/home", 1);
    setenv("TMPDIR", "/tmp", 1);
    setenv("PROPEROS_APP_ID", id, 1);
    setenv("PATH", "/usr/bin:/bin:/usr/sbin:/sbin", 1);

    /* 参数拼装：入口 + 用户参数 */
    char **av = xcalloc(64, sizeof(char *));
    int n = 0;
    av[n++] = (char *)entry;
    for (int i = 0; args && args[i] && n < 62; i++) av[n++] = args[i];
    av[n] = NULL;

    execv(entry, av);
    /* 入口若是脚本，交给 sh */
    execv("/bin/sh", (char *[]){ "/bin/sh", (char *)entry, NULL });
    err("无法执行入口 %s: %s", entry, strerror(errno));
    return 127;
}

static int do_run(const char *id, char **args)
{
    kvlist_t kv;
    if (load_manifest(id, &kv) < 0) { err("应用未安装: %s", id); return 1; }

    const char *entry = kv_get(&kv, "entry", "/app/run");
    int net = parse_bool(kv_get(&kv, "network", "0"), 0);

    char approot[PATH_MAX_LEN];
    snprintf(approot, sizeof(approot), APP_DIR "/%s/root", id);

    /* 入口必须落在应用根内 */
    char fullentry[PATH_MAX_LEN];
    if (entry[0] == '/') snprintf(fullentry, sizeof(fullentry), "%s", entry);
    else snprintf(fullentry, sizeof(fullentry), "/%s", entry);

    info("运行 %s（网络=%s）", id, net ? "允许" : "隔离");

    /* 需要 pid 命名空间时必须在 unshare 后 fork */
    snprintf(g_base, sizeof(g_base), "/run/papp.%d", (int)getpid());
    mkdir_p(g_base, 0755);
    pid_t pid = fork();
    if (pid == 0) {
        if (unshare(CLONE_NEWPID) < 0) warn("PID 命名空间不可用");
        pid_t inner = fork();
        if (inner == 0) _exit(sandbox_exec(id, approot, fullentry, net, args));
        int st = 0;
        waitpid(inner, &st, 0);
        _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    run_shell(xasprintf("rm -rf %s", g_base));
    int rc = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
    kv_free(&kv);
    return rc;
}

static int do_pack(const char *srcdir, const char *out)
{
    if (!dir_exists(srcdir)) { err("目录不存在: %s", srcdir); return 1; }
    char m[PATH_MAX_LEN];
    snprintf(m, sizeof(m), "%s/manifest.conf", srcdir);
    if (!file_exists(m)) { err("缺少 manifest.conf"); return 1; }

    /* 生成内容清单 */
    char sums[PATH_MAX_LEN];
    snprintf(sums, sizeof(sums), "%s/SHA256SUMS", srcdir);
    run_shell(xasprintf("cd '%s' && find root -type f -exec sha256sum {} + > SHA256SUMS", srcdir));
    run_shell(xasprintf("tar -czf '%s' -C '%s' manifest.conf root SHA256SUMS icon.png 2>/dev/null || "
                        "tar -czf '%s' -C '%s' manifest.conf root SHA256SUMS", out, srcdir, out, srcdir));
    char hex[65];
    if (sha256_file(out, hex) == 0) {
        char side[PATH_MAX_LEN];
        snprintf(side, sizeof(side), "%s.sha256", out);
        char line[96];
        snprintf(line, sizeof(line), "%s  %s\n", hex, strrchr(out, '/') ? strrchr(out, '/') + 1 : out);
        write_file(side, line, strlen(line));
        printf("已打包 %s\nSHA-256: %s\n", out, hex);
    }
    return 0;
}

int main(int argc, char **argv)
{
    plog_open("papp");
    if (argc < 2) { usage(); return 1; }

    const char *cmd = argv[1];
    if (!strcmp(cmd, "--version")) {
        printf("papp %s (%s · %s)\n", PROPEROS_VERSION, PROPEROS_VENDOR, PROPEROS_AUTHOR);
        return 0;
    }
    if (!strcmp(cmd, "install") && argc >= 3) return do_install(argv[2]);
    if (!strcmp(cmd, "remove") && argc >= 3) return do_remove(argv[2]);
    if (!strcmp(cmd, "list")) return do_list();
    if (!strcmp(cmd, "info") && argc >= 3) return do_info(argv[2]);
    if (!strcmp(cmd, "run") && argc >= 3) return do_run(argv[2], &argv[3]);
    if (!strcmp(cmd, "verify") && argc >= 3) return do_verify(argv[2]);
    if (!strcmp(cmd, "pack") && argc >= 4) return do_pack(argv[2], argv[3]);

    usage();
    return 1;
}
