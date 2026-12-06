/* ProperOS 25.0.0 · 原生时钟（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ALARM_FILE "/data/home/.config/properos/alarms.conf"
#define MAX_ALARMS 32

typedef struct {
    char hm[8];
    int on;
    char label[40];
} alarm_t;

typedef struct {
    const char *name;
    const char *tz;
} world_t;

static const world_t WORLD[] = {
    { "北京", "Asia/Shanghai" },
    { "东京", "Asia/Tokyo" },
    { "伦敦", "Europe/London" },
    { "纽约", "America/New_York" },
};

static alarm_t g_alarms[MAX_ALARMS];
static int g_nalarms;
static int64_t g_sw_start, g_sw_accum;
static int g_sw_run;
static char g_newalarm[16];
static int64_t g_now_ms;

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void load_alarms(void)
{
    g_nalarms = 0;
    FILE *f = fopen(ALARM_FILE, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f) && g_nalarms < MAX_ALARMS) {
        alarm_t *a = &g_alarms[g_nalarms];
        int on = 0;
        if (sscanf(line, "%7[^|]|%d|%39[^\n]", a->hm, &on, a->label) >= 2) {
            a->on = on;
            if (!a->label[0]) snprintf(a->label, sizeof(a->label), "闹钟");
            g_nalarms++;
        }
    }
    fclose(f);
}

static void save_alarms(void)
{
    char dir[128] = "/data/home/.config/properos";
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", dir);
    if (system(cmd) != 0) return;
    FILE *f = fopen(ALARM_FILE, "w");
    if (!f) return;
    for (int i = 0; i < g_nalarms; i++)
        fprintf(f, "%s|%d|%s\n", g_alarms[i].hm, g_alarms[i].on, g_alarms[i].label);
    fclose(f);
}

static void local_time(const char *tz, struct tm *out)
{
    if (tz) { setenv("TZ", tz, 1); tzset(); }
    time_t t = time(NULL);
    localtime_r(&t, out);
}

static void fmt_sw(char *buf, size_t n)
{
    int64_t ms = g_sw_accum + (g_sw_run ? g_now_ms - g_sw_start : 0);
    int cs = (int)(ms % 1000) / 10;
    int s = (int)(ms / 1000 % 60);
    int m = (int)(ms / 60000 % 60);
    int h = (int)(ms / 3600000);
    snprintf(buf, n, "%02d:%02d:%02d.%02d", h, m, s, cs);
}

static void draw_home(napp_t *a)
{
    int pad = napp_dp(a, 16);
    int y = napp_dp(a, 64);
    char big[32], date[64], wd[8];
    struct tm tm;
    local_time(NULL, &tm);
    strftime(big, sizeof(big), "%H:%M", &tm);
    static const char *WEEK[] = { "周日", "周一", "周二", "周三", "周四", "周五", "周六" };
    snprintf(wd, sizeof(wd), "%s", WEEK[tm.tm_wday]);
    snprintf(date, sizeof(date), "%04d年%02d月%02d日 %s", tm.tm_year + 1900,
             tm.tm_mon + 1, tm.tm_mday, wd);

    gfx_text_center_px(&a->g, a->W / 2, y, big, 0x17301F, napp_dp(a, 68));
    gfx_text_center_px(&a->g, a->W / 2, y + napp_dp(a, 78), date, 0x55705F, napp_dp(a, 15));

    int wy = y + napp_dp(a, 122);
    gfx_text_px(&a->g, pad, wy, "世界时钟", 0x55705F, napp_dp(a, 13));
    wy += napp_dp(a, 24);
    int row_h = napp_dp(a, 54);
    for (size_t i = 0; i < sizeof(WORLD) / sizeof(WORLD[0]); i++) {
        local_time(WORLD[i].tz, &tm);
        char hm[16];
        strftime(hm, sizeof(hm), "%H:%M", &tm);
        int ry = wy + (int)i * (row_h + napp_dp(a, 6));
        napp_card(a, pad, ry, a->W - pad * 2, row_h, 0xFFFFFF);
        gfx_text_px(&a->g, pad + napp_dp(a, 14), ry + row_h / 2 - napp_dp(a, 9),
                    WORLD[i].name, 0x17301F, napp_dp(a, 16));
        gfx_text_right_px(&a->g, a->W - pad - napp_dp(a, 14),
                          ry + row_h / 2 - napp_dp(a, 9), hm, 0x2E9E6B, napp_dp(a, 16));
    }

    int tiles_y = a->H - napp_dp(a, 120);
    int gap = napp_dp(a, 10);
    int tw = (a->W - pad * 2 - gap) / 2;
    napp_tile(a, pad, tiles_y, tw, napp_dp(a, 96), "闹钟", "本地闹钟表",
              "clock", 0xE8F5E9, 0x17301F, napp_dp(a, 18));
    if (napp_hit(a, pad, tiles_y, tw, napp_dp(a, 96))) {
        /* 由调用方切页 */
    }
    napp_tile(a, pad + tw + gap, tiles_y, tw, napp_dp(a, 96), "秒表",
              g_sw_run ? "计时中" : "00:00:00.00", "play", 0xE3F2FD, 0x17301F,
              napp_dp(a, 18));
}

static int draw_alarm(napp_t *a, int *focus)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "闹钟");
    int y = napp_dp(a, 62);
    int row_h = napp_dp(a, 56);
    for (int i = 0; i < g_nalarms && i < 7; i++) {
        alarm_t *al = &g_alarms[i];
        napp_card(a, pad, y, a->W - pad * 2, row_h,
                  al->on ? 0xE8F5E9 : 0xFFFFFF);
        gfx_text_px(&a->g, pad + napp_dp(a, 14), y + napp_dp(a, 8), al->hm,
                    0x17301F, napp_dp(a, 22));
        gfx_text_px(&a->g, pad + napp_dp(a, 14), y + napp_dp(a, 34), al->label,
                    0x55705F, napp_dp(a, 12));
        gfx_text_right_px(&a->g, a->W - pad - napp_dp(a, 14), y + napp_dp(a, 18),
                          al->on ? "已开启" : "已关闭",
                          al->on ? 0x2E9E6B : 0x8AA79A, napp_dp(a, 13));
        if (napp_hit(a, pad, y, a->W - pad * 2, row_h)) {
            al->on = !al->on;
            save_alarms();
        }
        y += row_h + napp_dp(a, 6);
    }
    if (g_nalarms == 0)
        gfx_text_center_px(&a->g, a->W / 2, y + napp_dp(a, 20), "还没有闹钟",
                           0x8AA79A, napp_dp(a, 14));

    int form_y = a->H - napp_dp(a, 150);
    gfx_text_px(&a->g, pad, form_y - napp_dp(a, 24), "添加闹钟（HH:MM）",
                0x55705F, napp_dp(a, 12));
    if (ui_input(&a->u, 1, pad, form_y, a->W - pad * 2 - napp_dp(a, 88),
                 napp_dp(a, 44), g_newalarm, sizeof(g_newalarm), "07:30", 0, "clock")) {
        *focus = 1;
    }
    int bw = napp_dp(a, 80);
    napp_button(a, a->W - pad - bw, form_y, bw, napp_dp(a, 44), "添加",
                0x4CAF50, 0xFFFFFF, napp_dp(a, 15));
    if (napp_hit(a, a->W - pad - bw, form_y, bw, napp_dp(a, 44)) && g_nalarms < MAX_ALARMS) {
        int hh = 0, mm = 0;
        if (sscanf(g_newalarm, "%d:%d", &hh, &mm) == 2 &&
            hh >= 0 && hh < 24 && mm >= 0 && mm < 60) {
            alarm_t *al = &g_alarms[g_nalarms++];
            snprintf(al->hm, sizeof(al->hm), "%02d:%02d", hh, mm);
            snprintf(al->label, sizeof(al->label), "闹钟");
            al->on = 1;
            g_newalarm[0] = '\0';
            save_alarms();
        }
    }
    if (*focus) {
        int kh = a->H / 3;
        if (!ui_ime_available()) {
            gfx_fill_a(&a->g, 0, 0, a->W, a->H, 0x000000, 60);
            gfx_round(&a->g, 0, a->H - kh, a->W, kh + 20, 20, 0xF2F2F2);
        }
        if (ui_keyboard(&a->u, 8, a->H - kh + 16, a->W - 16, kh - 24,
                        g_newalarm, sizeof(g_newalarm))) {
            *focus = 0;
        }
    }
    return 0;
}

static void draw_sw(napp_t *a)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "秒表");
    char buf[32];
    fmt_sw(buf, sizeof(buf));
    gfx_text_center_px(&a->g, a->W / 2, a->H / 4, buf, 0x17301F, napp_dp(a, 46));

    int bw = (a->W - pad * 2 - napp_dp(a, 20)) / 3;
    int bh = napp_dp(a, 52);
    int y = a->H / 2;
    napp_button(a, pad, y, bw, bh, g_sw_run ? "暂停" : "开始",
                0x4CAF50, 0xFFFFFF, napp_dp(a, 16));
    if (napp_hit(a, pad, y, bw, bh)) {
        if (g_sw_run) {
            g_sw_accum += g_now_ms - g_sw_start;
            g_sw_run = 0;
        } else {
            g_sw_start = g_now_ms;
            g_sw_run = 1;
        }
    }
    napp_button(a, pad + bw + napp_dp(a, 10), y, bw, bh, "复位",
                0xE3F2FD, 0x17301F, napp_dp(a, 16));
    if (napp_hit(a, pad + bw + napp_dp(a, 10), y, bw, bh)) {
        g_sw_run = 0;
        g_sw_accum = 0;
    }
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "时钟") != 0) return 1;
    load_alarms();
    g_now_ms = mono_ms();

    int page = 0;
    int focus = 0;
    int running = 1;
    while (running) {
        g_now_ms = mono_ms();
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&a.u, &ev[i]);
        for (int i = 0; i < n; i++) {
            if (ev[i].kind == IN_KEY && ev[i].key == 1) {
                if (page == 0) running = 0;
                else page = 0;
            }
        }

        napp_bg(&a);
        if (page == 0) {
            draw_home(&a);
            int pad = napp_dp(&a, 16);
            int tiles_y = a.H - napp_dp(&a, 120);
            int gap = napp_dp(&a, 10);
            int tw = (a.W - pad * 2 - gap) / 2;
            if (napp_hit(&a, pad, tiles_y, tw, napp_dp(&a, 96))) page = 1;
            if (napp_hit(&a, pad + tw + gap, tiles_y, tw, napp_dp(&a, 96))) page = 2;
        } else {
            /* 顶部返回按钮 */
            if (napp_hit(&a, 0, 0, napp_dp(&a, 52), napp_dp(&a, 52))) page = 0;
            if (page == 1) draw_alarm(&a, &focus);
            else draw_sw(&a);
        }
        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }
    napp_close(&a);
    return 0;
}
