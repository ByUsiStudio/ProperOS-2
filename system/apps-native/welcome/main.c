/* ProperOS 25.0.0 · 原生 .ppkg 应用示例
 *
 * 这个应用不包含任何 JSON UI：整个界面由 C 直接调用 gfx 绘制，
 * 通过 properos-app 的 runtime=native 分支启动。系统内置应用将按此模式逐步迁移。
 */
#define _GNU_SOURCE
#include "gfx.h"
#include "ui.h"
#include "input.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit;

static void on_signal(int s) { (void)s; g_quit = 1; }

int main(void)
{
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    gfx_t g;
    if (gfx_open(&g, NULL) != 0) {
        fprintf(stderr, "welcome: 无法打开显示\n");
        return 1;
    }
    if (!g.wl) gfx_console_grab(7);
    int W = g.w, H = g.h;
    int base = W < H ? W : H;
    float dn = (float)base / 360.0f;
    if (dn < 1.5f) dn = 1.5f;
    if (dn > 3.0f) dn = 3.0f;
    int fs_h1 = (int)(26 * dn);
    int fs_body = (int)(15 * dn);
    int fs_small = (int)(12 * dn);

    ui_t u;
    ui_init(&u, &g);

    input_t in;
    memset(&in, 0, sizeof(in));
    in.w = W;
    in.h = H;
    /* Wayland 会话里事件由合成器转发，不能同时读 evdev（会与 KWin 抢事件） */
    if (!g.wl) input_open(&in, W, H);

    while (!g_quit) {
        in_event_t ev[16];
        int n = input_poll(&in, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&u, &ev[i]);
        for (int i = 0; i < n; i++) {
            if (ev[i].kind == IN_TAP || ev[i].kind == IN_SWIPE) g_quit = 1;
            if (ev[i].kind == IN_KEY && (ev[i].key == 1 /* Esc */ || ev[i].key == 16 /* Q */))
                g_quit = 1;
        }

        ui_begin(&u);
        /* 淡绿到淡蓝的整屏渐变 */
        int half = H / 2;
        for (int y = 0; y < half; y++)
            gfx_fill(&g, 0, y, W, 1, gfx_mix(0xE8F5E9, 0xE3F2FD, y * 255 / half));
        for (int y = half; y < H; y++)
            gfx_fill(&g, 0, y, W, 1, gfx_mix(0xE3F2FD, 0xD7EFDD, (y - half) * 255 / (H - half)));

        int card_w = W * 86 / 100;
        int card_h = H * 46 / 100;
        int cx = (W - card_w) / 2;
        int cy = (H - card_h) / 2;
        gfx_shadow(&g, cx, cy + (int)(6 * dn), card_w, card_h, (int)(20 * dn), 18, 40);
        gfx_round(&g, cx, cy, card_w, card_h, (int)(20 * dn), 0xFFFFFF);

        int logo = (int)(76 * dn);
        gfx_round(&g, W / 2 - logo / 2, cy + (int)(28 * dn), logo, logo,
                  logo / 4, 0x7BCFA6);
        gfx_icon(&g, "welcome", W / 2 - logo / 3, cy + (int)(28 * dn) + logo / 6,
                 logo * 2 / 3, 0xFFFFFF);

        gfx_text_center_px(&g, W / 2, cy + (int)(28 * dn) + logo + (int)(18 * dn),
                           "欢迎使用 ProperOS", 0x17301F, fs_h1);
        gfx_text_center_px(&g, W / 2, cy + (int)(28 * dn) + logo + (int)(18 * dn) + fs_h1 + (int)(10 * dn),
                           "原生应用 · .ppkg · 无 JSON UI", 0x55705F, fs_body);

        int bw = card_w * 62 / 100;
        int bh = (int)(46 * dn);
        int bx = (W - bw) / 2;
        int by = cy + card_h - bh - (int)(28 * dn);
        gfx_round(&g, bx, by, bw, bh, bh / 2, 0x4CAF50);
        gfx_text_center_px(&g, W / 2, by + (bh - fs_body) / 2, "开始使用", 0xFFFFFF, fs_body);
        if (ui_hit(&u, bx, by, bw, bh)) g_quit = 1;

        gfx_text_center_px(&g, W / 2, H - (int)(26 * dn), "点击任意处继续", 0x8AA79A, fs_small);
        gfx_flush(&g);
        ui_end(&u);
    }

    input_close(&in);
    gfx_close(&g);
    return 0;
}
