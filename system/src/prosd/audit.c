/* ProperOS 25.0.0 Mobile · prosd 审计日志
 *
 * 追加写 /data/log/audit.log（0640 root:adm），8 MiB 轮转保留 3 份。
 * 审计写失败不影响业务，但会把 healthy 置 0，由 PING.caps 暴露为 degraded。
 */
#define _GNU_SOURCE
#include "prosd.h"
#include "../common/properos.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <grp.h>

#define AUDIT_ROTATE_BYTES (8 * 1024 * 1024)
#define AUDIT_KEEP         3

static int        g_audit_ok = 1;
static char       g_boot_id[40] = "unknown";
static gid_t      g_adm_gid;

static void read_boot_id(void)
{
    int fd = open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, g_boot_id, sizeof(g_boot_id) - 1);
    close(fd);
    if (n <= 0) { snprintf(g_boot_id, sizeof(g_boot_id), "unknown"); return; }
    g_boot_id[n] = '\0';
    char *nl = strpbrk(g_boot_id, "\r\n");
    if (nl) *nl = '\0';
}

void audit_init(void)
{
    if (mkdir_p("/data/log", 0755) < 0 && errno != EEXIST)
        warn("创建 /data/log 失败: %s", strerror(errno));

    struct group *gr = getgrnam("adm");
    g_adm_gid = gr ? gr->gr_gid : (gid_t)-1;

    read_boot_id();

    int fd = open(PROSD_AUDIT_LOG, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0640);
    if (fd < 0) {
        g_audit_ok = 0;
        warn("审计日志不可写: %s", strerror(errno));
        return;
    }
    if (g_adm_gid != (gid_t)-1) {
        if (fchown(fd, 0, g_adm_gid) < 0) dbg("fchown(adm): %s", strerror(errno));
        if (fchmod(fd, 0640) < 0) dbg("fchmod(0640): %s", strerror(errno));
    }
    close(fd);
    g_audit_ok = 1;
}

int audit_healthy(void)
{
    return g_audit_ok;
}

static void rotate_if_needed(void)
{
    struct stat st;
    if (stat(PROSD_AUDIT_LOG, &st) < 0) return;
    if (st.st_size < AUDIT_ROTATE_BYTES) return;

    char from[256], to[256];
    for (int i = AUDIT_KEEP - 1; i >= 1; i--) {
        snprintf(from, sizeof(from), "%s.%d", PROSD_AUDIT_LOG, i);
        snprintf(to, sizeof(to), "%s.%d", PROSD_AUDIT_LOG, i + 1);
        rename(from, to);
    }
    snprintf(to, sizeof(to), "%s.1", PROSD_AUDIT_LOG);
    rename(PROSD_AUDIT_LOG, to);
}

static void sanitize(char *s)
{
    for (; s && *s; s++) {
        if (*s == '\n' || *s == '\r' || *s == '\t') *s = ' ';
    }
}

void audit_write(const char *subject, const char *op, const char *detail, int status)
{
    rotate_if_needed();

    char line[1024];
    char subj[128], detail_buf[512];

    snprintf(subj, sizeof(subj), "%s", subject ? subject : "-");
    snprintf(detail_buf, sizeof(detail_buf), "%s", detail ? detail : "-");
    sanitize(subj);
    sanitize(detail_buf);

    int n = snprintf(line, sizeof(line),
                     "ts=%ld boot=%s subj=%s op=%s detail=%s rc=%d\n",
                     (long)time(NULL), g_boot_id, subj,
                     op ? op : "-", detail_buf, status);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(line)) n = (int)sizeof(line) - 1;

    int fd = open(PROSD_AUDIT_LOG, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0640);
    if (fd < 0) {
        g_audit_ok = 0;
        return;
    }
    ssize_t w = write(fd, line, (size_t)n);
    if (w != n) g_audit_ok = 0;
    close(fd);
}
