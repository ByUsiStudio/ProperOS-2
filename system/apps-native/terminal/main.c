/* ProperOS 25.0.0 · 原生终端（.ppkg / runtime=native，无 JSON UI）
 * 复用 src/jspk/term.c 的真实 PTY + VT100/xterm 解析。
 */
#define _GNU_SOURCE
#include "napp.h"
#include "term.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static volatile sig_atomic_t g_quit;
static void on_signal(int s) { (void)s; g_quit = 1; }

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "终端") != 0) return 1;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    term_t *t = term_new();
    if (!t) return 1;

    int W = a.W, H = a.H;
    int top = napp_dp(&a, 52);
    int kb_h = term_kb_height(H);
    int term_h = H - top - kb_h;
    term_set_font(t, napp_dp(&a, 12));

    if (a.offscreen) {
        /* 离屏只验证布局；不启动 shell，避免在 CI 里留子进程 */
        napp_bg(&a);
        napp_title(&a, "终端");
        gfx_fill(&a.g, 0, top, W, term_h, 0x0B0D11);
        gfx_text_px(&a.g, napp_dp(&a, 12), top + napp_dp(&a, 12),
                    "ProperOS native terminal", 0xE6E8EC, napp_dp(&a, 12));
        napp_close(&a);
        term_free(t);
        return 0;
    }

    int running = 1;
    while (running && !g_quit && !a.closed) {
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 16);
        for (int i = 0; i < n; i++) {
            ui_feed(&a.u, &ev[i]);
            if (ev[i].kind == IN_KEY) term_key(t, ev[i].key);
            if (ev[i].kind == IN_TAP && ev[i].x < napp_dp(&a, 52) &&
                ev[i].y < napp_dp(&a, 52)) {
                running = 0;
            }
        }
        term_poll(t);

        napp_bg(&a);
        napp_title(&a, "终端");
        term_draw(t, &a.g, 0, top, W, term_h);
        term_keyboard(&a.u, t, 0, H - kb_h, W, kb_h);

        napp_flush(&a);
        ui_end(&a.u);
    }

    term_free(t);
    napp_close(&a);
    return 0;
}
