/* ProperOS 25.0.0 Mobile · sudo 门禁
 *
 * 安装为 /usr/bin/sudo（setuid root），原 sudo 由 dpkg-divert 改名为
 * /usr/bin/sudo.real。只有引导链确认「ProLoader 已解锁」时才放行：
 * 标记由 ProLoader -> StBoot 写入 /run/properos/unlocked（root:root 0644），
 * 普通用户无法伪造。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define REAL_SUDO "/usr/bin/sudo.real"
#define FLAG      "/run/properos/unlocked"

static int unlocked(void)
{
    FILE *f = fopen(FLAG, "r");
    if (!f) return 0;
    char b[8] = {0};
    size_t n = fread(b, 1, sizeof(b) - 1, f);
    fclose(f);
    if (n == 0) return 0;
    return b[0] == '1';
}

int main(int argc, char **argv)
{
    (void)argc;
    if (!unlocked()) {
        fprintf(stderr,
                "sudo: ProLoader is locked.\n"
                "sudo: 系统未解锁，禁止提权。请先运行 'proloader unlock' 并输入官方解锁密钥。\n");
        return 1;
    }
    execv(REAL_SUDO, argv);
    fprintf(stderr, "sudo: cannot execute %s: %s\n", REAL_SUDO, strerror(errno));
    return 127;
}
