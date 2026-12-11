/* ProperOS 25.0.0 Mobile · properd
 *
 * 角色：移动端会话与服务管理器（Android init/zygote 的对应层）。
 *   - 扫描 /etc/properos/services 下的 .service 文件，拉起并守护系统服务
 *   - 崩溃自动重启，带退避与重启上限
 *   - 通过 /run/properd.sock 提供 list/status/start/stop/restart/launch
 *   - 输出 /run/properos/services.json 供界面层读取
 *
 * 开发者：ByUsi Studio · 北啊呢
 */
#define _GNU_SOURCE
#include "../common/properos.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/select.h>
#include <pwd.h>
#include <grp.h>

#define SOCK_PATH   "/run/properd.sock"
#define SERVICE_DIR "/etc/properos/services"
#define STATE_DIR   "/run/properos"
#define MAX_SERVICES 64
/* 连续失败达到上限后不再自动重启，避免坏服务把 CPU 打满；
 * 服务稳定运行超过 RESET_AFTER 秒后计数清零。 */
#define MAX_RESTARTS 5
#define RESET_AFTER  300

typedef struct {
    char  name[64];
    char  exec[512];
    char  user[32];
    int   restart;          /* 当前生效策略：0=never 1=on-failure 2=always */
    int   restart_cfg;      /* 配置文件里的原始策略，start/restart 后恢复 */
    int   pid;
    int   restarts;
    int   running;
    time_t last_start;
    time_t next_restart;
    int   exit_code;
} service_t;

static service_t g_svc[MAX_SERVICES];
static int g_nsvc;
static volatile sig_atomic_t g_reload;
static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    if (sig == SIGHUP) g_reload = 1;
    else g_stop = 1;
}

static void load_services(void)
{
    g_nsvc = 0;
    DIR *d = opendir(SERVICE_DIR);
    if (!d) { warn("服务目录不存在: %s", SERVICE_DIR); return; }

    struct dirent *de;
    while ((de = readdir(d)) && g_nsvc < MAX_SERVICES) {
        size_t n = strlen(de->d_name);
        if (n < 9 || strcmp(de->d_name + n - 8, ".service")) continue;

        char path[PATH_MAX_LEN];
        snprintf(path, sizeof(path), "%s/%s", SERVICE_DIR, de->d_name);
        kvlist_t kv;
        if (kv_load(&kv, path) < 0) continue;

        service_t *s = &g_svc[g_nsvc];
        memset(s, 0, sizeof(*s));
        snprintf(s->name, sizeof(s->name), "%s", kv_get(&kv, "Name", de->d_name));
        char *dot = strstr(s->name, ".service");
        if (dot) *dot = '\0';
        snprintf(s->exec, sizeof(s->exec), "%s", kv_get(&kv, "Exec", ""));
        snprintf(s->user, sizeof(s->user), "%s", kv_get(&kv, "User", "root"));
        const char *r = kv_get(&kv, "Restart", "on-failure");
        s->restart = !strcmp(r, "always") ? 2 : (!strcmp(r, "never") ? 0 : 1);
        s->restart_cfg = s->restart;
        s->pid = -1;
        kv_free(&kv);

        if (s->exec[0]) {
            info("注册服务 %s", s->name);
            g_nsvc++;
        }
    }
    closedir(d);
}

static service_t *find_service(const char *name)
{
    for (int i = 0; i < g_nsvc; i++)
        if (!strcmp(g_svc[i].name, name)) return &g_svc[i];
    return NULL;
}

static int spawn_service(service_t *s)
{
    pid_t pid = fork();
    if (pid < 0) { err("fork 失败: %s", strerror(errno)); return -1; }
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > 2) close(devnull);
        }
        /* 服务日志进入 journal */
        if (!strcmp(s->user, "root")) {
            /* 已是 root */
        } else {
            struct passwd *pw = getpwnam(s->user);
            if (pw) {
                setgid(pw->pw_gid);
                initgroups(pw->pw_name, pw->pw_gid);
                setuid(pw->pw_uid);
            }
        }
        setenv("PROPEROS_SERVICE", s->name, 1);
        char *argv[] = { "/bin/sh", "-c", s->exec, NULL };
        execv("/bin/sh", argv);
        _exit(127);
    }
    s->pid = pid;
    s->running = 1;
    s->last_start = time(NULL);
    info("启动服务 %s (pid %d)", s->name, pid);
    return 0;
}

static void stop_service(service_t *s)
{
    if (s->pid > 0) {
        kill(-s->pid, SIGTERM);
        kill(s->pid, SIGTERM);
        for (int i = 0; i < 20; i++) {
            if (kill(s->pid, 0) < 0) break;
            sleep_ms(100);
        }
        if (kill(s->pid, 0) == 0) { kill(-s->pid, SIGKILL); kill(s->pid, SIGKILL); }
        info("停止服务 %s", s->name);
    }
    s->pid = -1;
    s->running = 0;
}

static void reap_children(void)
{
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
        for (int i = 0; i < g_nsvc; i++) {
            service_t *s = &g_svc[i];
            if (s->pid != pid) continue;
            s->running = 0;
            s->pid = -1;
            s->exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            int failed = !(WIFEXITED(st) && WEXITSTATUS(st) == 0);
            warn("服务 %s 退出（code=%d）", s->name, s->exit_code);

            /* 长时间稳定运行后再崩溃，不算「连续失败」 */
            if (s->last_start && time(NULL) - s->last_start >= RESET_AFTER)
                s->restarts = 0;

            int should = (s->restart == 2) || (s->restart == 1 && failed);
            if (should && !g_stop) {
                if (s->restarts >= MAX_RESTARTS) {
                    err("服务 %s 连续失败 %d 次，停止自动重启", s->name, s->restarts);
                } else {
                    int backoff = 1 << (s->restarts > 4 ? 4 : s->restarts);
                    if (backoff > 30) backoff = 30;
                    s->next_restart = time(NULL) + backoff;
                    s->restarts++;
                    warn("%d 秒后重启 %s（第 %d 次）", backoff, s->name, s->restarts);
                }
            }
        }
    }
}

/* 追加到动态字符串；旧的固定 8 KiB 缓冲在服务名较多时会越界 */
static void sb_append(char **buf, size_t *len, size_t *cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) { va_end(ap2); return; }
    size_t need_sz = (size_t)need;
    if (*len + need_sz + 1 > *cap) {
        while (*len + need_sz + 1 > *cap) *cap *= 2;
        *buf = xrealloc(*buf, *cap);
    }
    vsnprintf(*buf + *len, *cap - *len, fmt, ap2);
    va_end(ap2);
    *len += need_sz;
}

static void write_state(void)
{
    mkdir_p(STATE_DIR, 0755);
    size_t cap = 1024, len = 0;
    char *buf = xmalloc(cap);
    buf[0] = '\0';
    sb_append(&buf, &len, &cap, "{\"generated\":%ld,\"services\":[", (long)time(NULL));
    for (int i = 0; i < g_nsvc; i++) {
        service_t *s = &g_svc[i];
        sb_append(&buf, &len, &cap,
            "%s{\"name\":\"%s\",\"state\":\"%s\",\"pid\":%d,\"restarts\":%d,\"exit\":%d}",
            i ? "," : "", s->name, s->running ? "running" : "stopped",
            s->pid, s->restarts, s->exit_code);
    }
    sb_append(&buf, &len, &cap, "]}");
    write_file_atomic(STATE_DIR "/services.json", buf, len);
    free(buf);

    /* 健康报告：bootconfirm 只在读到 ok 时才确认本次启动。
     * 判据是「没有服务连续失败到上限后停住」，只看 PID 1 活着会让
     * 「systemd 正常但桌面反复崩溃」的坏系统被误标成 good（M6）。 */
    int degraded = 0;
    for (int i = 0; i < g_nsvc; i++) {
        service_t *s = &g_svc[i];
        if (!s->running && s->restart != 0 && s->restarts >= MAX_RESTARTS) degraded = 1;
    }
    write_file_atomic(STATE_DIR "/health", degraded ? "degraded" : "ok", degraded ? 8 : 2);
}

static void reply(int fd, const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    /* vsnprintf 返回的是「理想长度」，内容超长时大于缓冲区，
     * 直接按它 write 会把栈上的越界数据发给客户端 */
    if (n > 0) {
        size_t len = (size_t)n;
        if (len >= sizeof(buf)) len = sizeof(buf) - 1;
        ssize_t w = write(fd, buf, len); (void)w;
    }
    const char *end = "\n.\n";
    ssize_t w = write(fd, end, 3); (void)w;
}

/* 异步启动应用：不能在守护进程里同步等待应用退出，否则整个
 * 服务管理器（包括 socket 响应）会被一个长驻应用卡住。
 * 用 execl 传参而不是 /bin/sh -c，避免应用 ID 里的元字符被解释。 */
static int launch_app(const char *id)
{
    pid_t pid = fork();
    if (pid < 0) { err("fork 失败: %s", strerror(errno)); return -1; }
    if (pid == 0) {
        setsid();
        execl("/usr/bin/papp", "papp", "run", id, (char *)NULL);
        _exit(127);
    }
    info("启动应用 %s (pid %d)", id, pid);
    return 0;
}

static void handle_command(int fd)
{
    char line[512] = {0};
    ssize_t n = read(fd, line, sizeof(line) - 1);
    if (n <= 0) return;
    char *cmd = trim(line);

    if (!strcmp(cmd, "list")) {
        /* 直接逐行写：64 个服务约 5 KB，超过 reply() 的 4 KB 栈缓冲；
         * 旧代码还在 3 KB 数组上按 snprintf 理想长度累加，会越界。 */
        for (int i = 0; i < g_nsvc; i++) {
            service_t *s = &g_svc[i];
            char line[192];
            int n = snprintf(line, sizeof(line), "%s\t%s\t%d\t%d\n", s->name,
                             s->running ? "running" : "stopped", s->pid, s->restarts);
            if (n > 0) {
                size_t w = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
                ssize_t ignored = write(fd, line, w);
                (void)ignored;
            }
        }
        const char *end = "\n.\n";
        ssize_t ignored = write(fd, end, 3);
        (void)ignored;
        return;
    }

    char name[64] = {0}, action[32] = {0};
    if (sscanf(cmd, "%31s %63s", action, name) == 2) {
        /* launch 的目标是应用 ID，不要求先有同名服务 */
        if (!strcmp(action, "launch")) {
            reply(fd, launch_app(name) == 0 ? "OK 已启动" : "ERR 启动失败");
            return;
        }

        service_t *s = find_service(name);
        if (!s) { reply(fd, "ERR 未找到服务 %s", name); return; }

        if (!strcmp(action, "status")) {
            reply(fd, "OK %s state=%s pid=%d restarts=%d exit=%d",
                  s->name, s->running ? "running" : "stopped", s->pid, s->restarts, s->exit_code);
        } else if (!strcmp(action, "start")) {
            if (s->running) { reply(fd, "OK 已在运行"); return; }
            s->restarts = 0;
            /* stop 会把策略临时置 0（避免刚停就被拉起）；手动 start 要恢复 */
            s->restart = s->restart_cfg;
            reply(fd, spawn_service(s) == 0 ? "OK 已启动" : "ERR 启动失败");
        } else if (!strcmp(action, "stop")) {
            s->restart = 0;
            stop_service(s);
            reply(fd, "OK 已停止");
        } else if (!strcmp(action, "restart")) {
            stop_service(s);
            s->restart = s->restart_cfg;
            reply(fd, spawn_service(s) == 0 ? "OK 已重启" : "ERR 重启失败");
        } else {
            reply(fd, "ERR 未知命令");
        }
        return;
    }
    reply(fd, "ERR 用法: list | status|start|stop|restart|launch <name>");
}

int main(int argc, char **argv)
{
    plog_open("properd");
    if (argc > 1 && !strcmp(argv[1], "--version")) {
        printf("properd %s (%s · %s)\n", PROPEROS_VERSION, PROPEROS_VENDOR, PROPEROS_AUTHOR);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "--list")) {
        load_services();
        for (int i = 0; i < g_nsvc; i++) printf("%s\n", g_svc[i].name);
        return 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    load_services();
    for (int i = 0; i < g_nsvc; i++) spawn_service(&g_svc[i]);

    mkdir_p("/run", 0755);
    unlink(SOCK_PATH);
    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) { err("创建 socket 失败: %s", strerror(errno)); return 1; }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCK_PATH);

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        err("bind 失败: %s", strerror(errno));
        return 1;
    }
    chmod(SOCK_PATH, 0660);
    listen(lfd, 8);
    info("properd 就绪，%d 个服务", g_nsvc);

    time_t last_state = 0;
    while (!g_stop) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(lfd, &fds);
        struct timeval tv = { 1, 0 };
        int rc = select(lfd + 1, &fds, NULL, NULL, &tv);
        if (rc > 0 && FD_ISSET(lfd, &fds)) {
            int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
            if (cfd >= 0) { handle_command(cfd); close(cfd); }
        }
        reap_children();

        time_t now = time(NULL);
        for (int i = 0; i < g_nsvc; i++) {
            service_t *s = &g_svc[i];
            if (!s->running && s->next_restart && now >= s->next_restart) {
                s->next_restart = 0;
                spawn_service(s);
            }
        }
        if (now - last_state >= 5) { write_state(); last_state = now; }
        if (g_reload) {
            info("重新加载服务定义");
            for (int i = 0; i < g_nsvc; i++) stop_service(&g_svc[i]);
            load_services();
            for (int i = 0; i < g_nsvc; i++) spawn_service(&g_svc[i]);
            g_reload = 0;
        }
    }

    info("properd 退出，停止全部服务");
    for (int i = 0; i < g_nsvc; i++) stop_service(&g_svc[i]);
    close(lfd);
    unlink(SOCK_PATH);
    write_state();
    return 0;
}
