/* ProperOS 25.0.0 · 原生拨号器（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CALL_LOG "/data/phone/calls.log"

static char g_number[32];
static char g_status[96] = "";

static const char *DIGITS[] = {
    "1", "2", "3",
    "4", "5", "6",
    "7", "8", "9",
    "*", "0", "#",
};

static void call_log(const char *number, const char *result)
{
    system("mkdir -p /data/phone");
    FILE *f = fopen(CALL_LOG, "a");
    if (!f) return;
    fprintf(f, "%lld|%s|out|%s\n", (long long)time(NULL), number, result);
    fclose(f);
}

static void dial(void)
{
    if (!g_number[0]) { snprintf(g_status, sizeof(g_status), "号码为空"); return; }
    /* 有调制解调器时用 mmcli 真正拨号，否则如实记录未接通 */
    char safe[128], cmd[512];
    napp_shell_escape(g_number, safe, sizeof(safe));
    snprintf(cmd, sizeof(cmd),
             "command -v mmcli >/dev/null 2>&1 && "
             "m=$(mmcli -L 2>/dev/null | sed -n 's#.*/Modem/\\([0-9]*\\).*#\\1#p' | head -1) && "
             "[ -n \"$m\" ] && mmcli -m \"$m\" --voice-create-call='%s' >/dev/null 2>&1",
             safe);
    int rc = system(cmd);
    if (rc == 0) {
        snprintf(g_status, sizeof(g_status), "正在呼叫 %s", g_number);
        call_log(g_number, "已拨出");
    } else {
        snprintf(g_status, sizeof(g_status), "未拨出：没有可用调制解调器");
        call_log(g_number, "未拨出");
    }
}

static void draw_keypad(napp_t *a)
{
    int pad = napp_dp(a, 16);
    int cols = 3, rows = 4;
    int gap = napp_dp(a, 10);
    int top = napp_dp(a, 120);
    int cw = (a->W - pad * 2 - gap * (cols - 1)) / cols;
    int ch = napp_dp(a, 62);
    if (top + rows * (ch + gap) > a->H - napp_dp(a, 120))
        ch = (a->H - napp_dp(a, 120) - top - gap * (rows - 1)) / rows;

    for (int i = 0; i < 12; i++) {
        int r = i / cols, c = i % cols;
        int x = pad + c * (cw + gap);
        int y = top + r * (ch + gap);
        napp_button(a, x, y, cw, ch, DIGITS[i], 0xFFFFFF, 0x17301F, napp_dp(a, 22));
        if (napp_hit(a, x, y, cw, ch)) {
            size_t n = strlen(g_number);
            if (n + 1 < sizeof(g_number)) {
                g_number[n] = DIGITS[i][0];
                g_number[n + 1] = '\0';
            }
        }
    }

    int by = a->H - napp_dp(a, 108);
    int bw = (a->W - pad * 2 - gap * 2) / 3;
    napp_button(a, pad, by, bw, napp_dp(a, 48), "退格", 0xE3F2FD, 0x17301F, napp_dp(a, 15));
    if (napp_hit(a, pad, by, bw, napp_dp(a, 48)) && g_number[0])
        g_number[strlen(g_number) - 1] = '\0';

    napp_button(a, pad + bw + gap, by, bw, napp_dp(a, 48), "拨号", 0x4CAF50, 0xFFFFFF,
                napp_dp(a, 16));
    if (napp_hit(a, pad + bw + gap, by, bw, napp_dp(a, 48))) dial();

    napp_button(a, pad + (bw + gap) * 2, by, bw, napp_dp(a, 48), "挂断",
                0xE5484D, 0xFFFFFF, napp_dp(a, 15));
    if (napp_hit(a, pad + (bw + gap) * 2, by, bw, napp_dp(a, 48))) {
        g_status[0] = '\0';
        g_number[0] = '\0';
    }
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "电话") != 0) return 1;

    int running = 1;
    while (running) {
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&a.u, &ev[i]);
        for (int i = 0; i < n; i++) {
            if (ev[i].kind == IN_KEY && ev[i].key == 1) running = 0;
        }

        napp_bg(&a);
        napp_title(&a, "电话");
        int pad = napp_dp(&a, 16);
        gfx_text_center_px(&a.g, a.W / 2, napp_dp(&a, 62),
                           g_number[0] ? g_number : "输入号码", 0x17301F, napp_dp(&a, 26));
        if (g_status[0])
            gfx_text_center_px(&a.g, a.W / 2, napp_dp(&a, 96), g_status,
                               0x55705F, napp_dp(&a, 12));

        draw_keypad(&a);

        /* 顶部左侧退出 */
        if (napp_hit(&a, 0, 0, napp_dp(&a, 52), napp_dp(&a, 52))) running = 0;
        (void)pad;
        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }
    napp_close(&a);
    return 0;
}
