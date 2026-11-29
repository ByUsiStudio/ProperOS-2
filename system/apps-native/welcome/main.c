/* ProperOS 25.0.0 · 原生欢迎页（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <string.h>

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "欢迎使用") != 0) return 1;

    int W = a.W, H = a.H;
    int dn = a.dn;
    int card_w = W * 86 / 100;
    int card_h = H * 46 / 100;
    int cx = (W - card_w) / 2;
    int cy = (H - card_h) / 2;
    int fs_h1 = napp_dp(&a, 26);
    int fs_body = napp_dp(&a, 15);
    int fs_small = napp_dp(&a, 12);

    int running = 1;
    while (running) {
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&a.u, &ev[i]);
        for (int i = 0; i < n; i++) {
            if (ev[i].kind == IN_TAP || ev[i].kind == IN_SWIPE) running = 0;
            if (ev[i].kind == IN_KEY && (ev[i].key == 1 || ev[i].key == 16)) running = 0;
        }

        napp_bg(&a);
        gfx_shadow(&a.g, cx, cy + napp_dp(&a, 6), card_w, card_h,
                   napp_dp(&a, 20), 18, 40);
        napp_card(&a, cx, cy, card_w, card_h, 0xFFFFFF);

        int logo = napp_dp(&a, 76);
        gfx_round(&a.g, W / 2 - logo / 2, cy + napp_dp(&a, 28), logo, logo,
                  logo / 4, 0x7BCFA6);
        gfx_icon(&a.g, "welcome", W / 2 - logo / 3, cy + napp_dp(&a, 28) + logo / 6,
                 logo * 2 / 3, 0xFFFFFF);

        int ty = cy + napp_dp(&a, 28) + logo + napp_dp(&a, 18);
        gfx_text_center_px(&a.g, W / 2, ty, "欢迎使用 ProperOS", 0x17301F, fs_h1);
        gfx_text_center_px(&a.g, W / 2, ty + fs_h1 + napp_dp(&a, 10),
                           "原生应用 · .ppkg · 无 JSON UI", 0x55705F, fs_body);

        int bw = card_w * 62 / 100;
        int bh = napp_dp(&a, 46);
        int bx = (W - bw) / 2;
        int by = cy + card_h - bh - napp_dp(&a, 28);
        napp_button(&a, bx, by, bw, bh, "开始使用", 0x4CAF50, 0xFFFFFF, fs_body);
        if (napp_hit(&a, bx, by, bw, bh)) running = 0;

        gfx_text_center_px(&a.g, W / 2, H - napp_dp(&a, 26),
                           "点击任意处继续", 0x8AA79A, fs_small);
        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }
    (void)dn;
    napp_close(&a);
    return 0;
}
