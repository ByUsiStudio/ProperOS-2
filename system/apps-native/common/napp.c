#define _GNU_SOURCE
#include "napp.h"
#include "wl.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit;

static void on_signal(int s) { (void)s; g_quit = 1; }

int napp_open(napp_t *a, int argc, char **argv, const char *title)
{
    memset(a, 0, sizeof(*a));
    a->render_path = NULL;
    int rw = 0, rh = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--render") && i + 2 < argc) {
            if (sscanf(argv[i + 1], "%dx%d", &rw, &rh) != 2) { rw = 720; rh = 1280; }
            a->render_path = argv[i + 2];
            a->offscreen = 1;
            break;
        }
    }

    if (a->offscreen) {
        if (gfx_offscreen(&a->g, rw, rh) < 0) return -1;
    } else {
        if (title) setenv("PROPEROS_TITLE", title, 1);
        if (gfx_open(&a->g, NULL) != 0) return -1;
        if (!a->g.wl) {
            gfx_console_grab(7);
            input_open(&a->in, a->g.w, a->g.h);
        } else {
            a->in.w = a->g.w;
            a->in.h = a->g.h;
        }
        signal(SIGINT, on_signal);
        signal(SIGTERM, on_signal);
    }

    ui_init(&a->u, &a->g);
    a->W = a->g.w;
    a->H = a->g.h;
    int base = a->W < a->H ? a->W : a->H;
    a->dn = (float)base / 360.0f;
    if (a->dn < 1.5f) a->dn = 1.5f;
    if (a->dn > 3.2f) a->dn = 3.2f;
    return 0;
}

void napp_close(napp_t *a)
{
    if (!a) return;
    if (a->offscreen) {
        if (a->render_path) gfx_save_bmp(&a->g, a->render_path);
    } else {
        input_close(&a->in);
        if (!a->g.wl) gfx_console_release();
    }
    gfx_close(&a->g);
}

static void napp_refresh(napp_t *a)
{
    if (a->g.w <= 0 || a->g.h <= 0) return;
    a->W = a->g.w;
    a->H = a->g.h;
    int base = a->W < a->H ? a->W : a->H;
    a->dn = (float)base / 360.0f;
    if (a->dn < 1.5f) a->dn = 1.5f;
    if (a->dn > 3.2f) a->dn = 3.2f;
    a->in.w = a->W;
    a->in.h = a->H;
}

int napp_events(napp_t *a, in_event_t *ev, int max, int timeout_ms)
{
    if (a->offscreen) return 0;

    /* 合成器可能随时改变窗口尺寸（旋转、分屏、返回桌面再进入），
     * 每帧同步一次，应用读 a->W/a->H 就能重新布局。 */
    napp_refresh(a);

    if (gfx_close_requested(&a->g)) a->closed = 1;

    /* 在 KWin/Wayland 会话里必须从合成器取输入：Maliit 的键盘事件、
     * 触摸和窗口本地坐标都由 KWin 转发。直接读 evdev 会和合成器抢设备，
     * 也收不到系统输入法提交的按键。 */
    int n = a->g.wl ? wl_poll_events(&a->in, ev, max, timeout_ms)
                    : input_poll(&a->in, ev, max, timeout_ms);

    /* 标题栏返回键或合成器关闭请求都表达成 ESC：应用原本就用
     * ESC 实现「返回上一级 / 首页退出」，无需逐个改状态机。 */
    if ((a->esc_once || a->closed) && n < max) {
        memset(&ev[n], 0, sizeof(ev[n]));
        ev[n].kind = IN_KEY;
        ev[n].key = 1;      /* KEY_ESC */
        n++;
        a->esc_once = 0;
    }
    return n;
}

void napp_flush(napp_t *a) { gfx_flush(&a->g); }

int napp_dp(const napp_t *a, int v) { return (int)(v * a->dn); }

int napp_hit(napp_t *a, int x, int y, int w, int h)
{
    return ui_hit(&a->u, x, y, w, h);
}

void napp_bg(napp_t *a)
{
    int half = a->H / 2;
    for (int y = 0; y < half; y++)
        gfx_fill(&a->g, 0, y, a->W, 1, gfx_mix(0xE8F5E9, 0xE3F2FD, y * 255 / half));
    for (int y = half; y < a->H; y++)
        gfx_fill(&a->g, 0, y, a->W, 1,
                 gfx_mix(0xE3F2FD, 0xD7EFDD, (y - half) * 255 / (a->H - half)));
}

void napp_card(napp_t *a, int x, int y, int w, int h, uint32_t color)
{
    gfx_round(&a->g, x, y, w, h, napp_dp(a, 14), color);
}

void napp_button(napp_t *a, int x, int y, int w, int h, const char *label,
                 uint32_t bg, uint32_t fg, int px)
{
    int down = a->u.down && a->u.px >= x && a->u.px < x + w &&
               a->u.py >= y && a->u.py < y + h;
    gfx_round(&a->g, x, y, w, h, napp_dp(a, 10), down ? gfx_darken(bg, 18) : bg);
    gfx_text_center_px(&a->g, x + w / 2, y + (h - px) / 2, label, fg, px);
}

void napp_tile(napp_t *a, int x, int y, int w, int h, const char *label,
               const char *sub, const char *icon, uint32_t bg, uint32_t fg, int px)
{
    napp_card(a, x, y, w, h, bg);
    int isz = napp_dp(a, 22);
    int tx = x + napp_dp(a, 10);
    if (icon) gfx_icon(&a->g, icon, tx, y + napp_dp(a, 10), isz, fg);
    if (sub && sub[0]) {
        gfx_text_fit_px(&a->g, tx, y + h - napp_dp(a, 30), w - napp_dp(a, 20),
                        label, fg, px);
        gfx_text_fit_px(&a->g, tx, y + h - napp_dp(a, 15), w - napp_dp(a, 20),
                        sub, fg, napp_dp(a, 11));
    } else {
        gfx_text_center_px(&a->g, x + w / 2, y + h / 2 - px / 2, label, fg, px);
    }
}

void napp_shell_escape(const char *in, char *out, size_t n)
{
    size_t o = 0;
    if (!in || n == 0) return;
    for (const char *p = in; *p && o + 1 < n; p++) {
        if (*p == '\'' ) {
            if (o + 4 >= n) break;
            out[o++] = '\''; out[o++] = '\\'; out[o++] = '\''; out[o++] = '\'';
        } else {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
}

void napp_title(napp_t *a, const char *title)
{
    int bh = napp_dp(a, 48);
    gfx_fill(&a->g, 0, 0, a->W, bh, 0xFFFFFF);

    /* 左上角返回键：KDE 移动桌面没有物理返回键，触屏用户必须有可见入口。
     * 点击后合成一次 ESC，交给应用自己的页面状态机处理。 */
    int bw = napp_dp(a, 52);
    gfx_text_center_px(&a->g, bw / 2, (bh - napp_dp(a, 18)) / 2, "←",
                       0x17301F, napp_dp(a, 18));
    if (!a->offscreen && ui_hit(&a->u, 0, 0, bw, bh)) a->esc_once = 1;

    gfx_text_px(&a->g, napp_dp(a, 54), napp_dp(a, 12), title, 0x17301F, napp_dp(a, 18));
    gfx_fill(&a->g, 0, bh, a->W, 1, 0xDDEFE4);
}
