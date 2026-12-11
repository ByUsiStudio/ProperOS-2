/* ProperOS 25.0.0 Mobile · prosd 外部后端
 *
 * 外部命令一律 fork + execv（固定 argv、不经过 shell），输入输出走
 * O_NONBLOCK 管道，由 epoll 唤醒；800ms 未结束直接 SIGKILL。
 * 主循环里不存在 waitpid 阻塞：EOF 之后的回收也只做有界轮询。
 */
#define _GNU_SOURCE
#include "prosd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/epoll.h>
#include <sys/wait.h>

#define PS_JOB_MAX      16
#define PS_JOB_OUT_MAX  4096
#define JOB_TIMEOUT_MS  800

typedef struct {
    int       used;
    pid_t     pid;
    int       fd;
    int64_t   deadline;
    ps_job_cb cb;
    void     *ud;
    size_t    len;
    char      out[PS_JOB_OUT_MAX];
} job_t;

static job_t g_jobs[PS_JOB_MAX];
static int   g_epfd = -1;

void job_init(int epfd)
{
    g_epfd = epfd;
    memset(g_jobs, 0, sizeof(g_jobs));
    for (int i = 0; i < PS_JOB_MAX; i++) { g_jobs[i].fd = -1; g_jobs[i].pid = -1; }
}

int job_count(void)
{
    int n = 0;
    for (int i = 0; i < PS_JOB_MAX; i++) if (g_jobs[i].used) n++;
    return n;
}

/* 有界回收：EOF 已到意味着子进程极可能已退出，最多等 50ms，
 * 仍不退出就 SIGKILL，绝不让主循环无限等一个僵死子进程。
 * 返回 0 表示成功退出，其它为退出码或 128+信号。 */
static int reap_status(pid_t pid)
{
    int st = 0;
    for (int i = 0; i < 50; i++) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            if (WIFEXITED(st)) return WEXITSTATUS(st);
            if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
            return 0;
        }
        if (r < 0) return -1;
        struct timespec ts = { 0, 1000000L };
        nanosleep(&ts, NULL);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    return -1;
}

static void job_cleanup(job_t *j)
{
    if (j->fd >= 0) {
        epoll_ctl(g_epfd, EPOLL_CTL_DEL, j->fd, NULL);
        close(j->fd);
        j->fd = -1;
    }
}

static void job_release(job_t *j)
{
    job_cleanup(j);
    if (j->pid > 0) reap_status(j->pid);
    j->used = 0;
    j->pid = -1;
    j->len = 0;
    j->cb = NULL;
    j->ud = NULL;
}

int job_spawn(char *const argv[], int timeout_ms, ps_job_cb cb, void *ud)
{
    if (!argv || !argv[0] || g_epfd < 0) return -1;

    int slot = -1;
    for (int i = 0; i < PS_JOB_MAX; i++) {
        if (!g_jobs[i].used) { slot = i; break; }
    }
    if (slot < 0) return -1;

    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) < 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        /* 子进程：只保留写端，stdout/stderr 都进管道。
         * 不经过 /bin/sh，参数里的元字符不会被执行。 */
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
        if (dup2(fds[1], STDERR_FILENO) < 0) _exit(127);
        if (fds[1] > STDERR_FILENO) close(fds[1]);
        execv(argv[0], argv);
        _exit(127);
    }

    close(fds[1]);
    job_t *j = &g_jobs[slot];
    memset(j, 0, sizeof(*j));
    j->used = 1;
    j->pid = pid;
    j->fd = fds[0];
    j->deadline = ps_now_ms() + (timeout_ms > 0 ? timeout_ms : JOB_TIMEOUT_MS);
    j->cb = cb;
    j->ud = ud;

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.fd = fds[0];
    if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, fds[0], &ev) < 0) {
        job_release(j);
        return -1;
    }
    return 0;
}

static void job_finish(job_t *j)
{
    ps_job_cb cb = j->cb;
    void *ud = j->ud;
    char out[PS_JOB_OUT_MAX];
    size_t len = j->len;
    if (len) memcpy(out, j->out, len);
    out[len] = '\0';

    job_cleanup(j);
    int rc = j->pid > 0 ? reap_status(j->pid) : -1;
    j->used = 0;
    j->pid = -1;
    j->len = 0;
    j->cb = NULL;
    j->ud = NULL;

    if (cb) cb(rc, out, len, ud);
}

void job_on_event(int fd, uint32_t events)
{
    for (int i = 0; i < PS_JOB_MAX; i++) {
        job_t *j = &g_jobs[i];
        if (!j->used || j->fd != fd) continue;

        for (;;) {
            if (j->len + 1 >= PS_JOB_OUT_MAX) {
                /* 输出超限：不再保存，但继续读空管道以拿到 EOF */
                char sink[512];
                ssize_t r = read(j->fd, sink, sizeof(sink));
                if (r > 0) continue;
                if (r == 0) { job_finish(j); return; }
                if (errno == EINTR) continue;
                if (errno == EAGAIN) return;
                job_finish(j);
                return;
            }

            ssize_t r = read(j->fd, j->out + j->len, PS_JOB_OUT_MAX - 1 - j->len);
            if (r > 0) { j->len += (size_t)r; continue; }
            if (r == 0) { job_finish(j); return; }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            job_finish(j);
            return;
        }
    }
}

void job_tick(int64_t now_ms)
{
    for (int i = 0; i < PS_JOB_MAX; i++) {
        job_t *j = &g_jobs[i];
        if (!j->used) continue;
        if (now_ms < j->deadline) continue;

        ps_job_cb cb = j->cb;
        void *ud = j->ud;
        if (j->pid > 0) kill(j->pid, SIGKILL);
        job_release(j);
        if (cb) cb(PS_JOB_TIMEOUT, "", 0, ud);
    }
}

/* ---------------- 音量（wpctl） ---------------- */

static const char *wpctl_path(void)
{
    static const char *paths[] = { "/usr/bin/wpctl", "/bin/wpctl", "/usr/local/bin/wpctl" };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
        if (access(paths[i], X_OK) == 0) return paths[i];
    return NULL;
}

int backend_has_wpctl(void)
{
    return wpctl_path() != NULL;
}

int backend_volume_get(ps_job_cb cb, void *ud)
{
    const char *exe = wpctl_path();
    if (!exe) return -1;
    char *argv[] = { (char *)exe, (char *)"get-volume",
                     (char *)"@DEFAULT_AUDIO_SINK@", NULL };
    return job_spawn(argv, JOB_TIMEOUT_MS, cb, ud);
}

int backend_volume_set(int pct, ps_job_cb cb, void *ud)
{
    const char *exe = wpctl_path();
    if (!exe) return -1;
    if (pct < 0 || pct > 100) return -1;

    char vol[16];
    snprintf(vol, sizeof(vol), "%.2f", (double)pct / 100.0);
    char *argv[] = { (char *)exe, (char *)"set-volume",
                     (char *)"@DEFAULT_AUDIO_SINK@", vol, NULL };
    return job_spawn(argv, JOB_TIMEOUT_MS, cb, ud);
}

int backend_parse_volume(const char *out, size_t len, int64_t *pct)
{
    if (!out || !pct) return -1;
    (void)len;

    /* 输出形如 "Volume: 0.65" 或 "Volume: 1.00 [MUTED]" */
    const char *p = strstr(out, "Volume:");
    if (!p) return -1;
    p += 7;
    while (*p == ' ' || *p == '\t') p++;

    errno = 0;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p || errno != 0) return -1;
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    *pct = (int64_t)(v * 100.0 + 0.5);
    return 0;
}
