/* ProperOS 25.0.0 · 原生设置（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>

#define CONF "/data/home/.config/properos/system.conf"

typedef enum { PG_HOME, PG_DISPLAY, PG_SOUND, PG_STORAGE, PG_ABOUT } page_t;

static int g_brightness = 70;
static int g_volume = 65;
static int g_wifi = 1;

static void conf_load(void)
{
    FILE *f = fopen(CONF, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        if (sscanf(line, "brightness=%d", &v) == 1) g_brightness = v;
        else if (sscanf(line, "volume=%d", &v) == 1) g_volume = v;
        else if (sscanf(line, "wifi=%d", &v) == 1) g_wifi = v;
    }
    fclose(f);
}

static void conf_save(void)
{
    system("mkdir -p /data/home/.config/properos");
    FILE *f = fopen(CONF, "w");
    if (!f) return;
    fprintf(f, "brightness=%d\nvolume=%d\nwifi=%d\n", g_brightness, g_volume, g_wifi);
    fclose(f);
}

static void apply_brightness(void)
{
    DIR *d = opendir("/sys/class/backlight");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[256];
        snprintf(p, sizeof(p), "/sys/class/backlight/%s/max_brightness", de->d_name);
        FILE *f = fopen(p, "r");
        int max = 0;
        if (f) { if (fscanf(f, "%d", &max) != 1) max = 0; fclose(f); }
        if (max <= 0) continue;
        snprintf(p, sizeof(p), "/sys/class/backlight/%s/brightness", de->d_name);
        f = fopen(p, "w");
        if (f) { fprintf(f, "%d\n", max * g_brightness / 100); fclose(f); }
        break;
    }
    closedir(d);
}

static void apply_volume(void)
{
    char cmd[160];
    snprintf(cmd, sizeof(cmd),
             "pactl set-sink-volume @DEFAULT_SINK@ %d%% 2>/dev/null || true",
             g_volume);
    if (system(cmd) != 0) { /* 没有音频服务时静默 */ }
}

static void apply_wifi(void)
{
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "nmcli radio wifi %s 2>/dev/null || true",
             g_wifi ? "on" : "off");
    if (system(cmd) != 0) { /* 没有 NetworkManager 时静默 */ }
}

static void human(long long b, char *out, size_t n)
{
    const char *u[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)b;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    snprintf(out, n, i ? "%.1f %s" : "%.0f %s", v, u[i]);
}

static int battery_pct(void)
{
    const char *ps[] = { "/sys/class/power_supply/BAT0/capacity",
                         "/sys/class/power_supply/BAT1/capacity" };
    for (size_t i = 0; i < sizeof(ps) / sizeof(ps[0]); i++) {
        FILE *f = fopen(ps[i], "r");
        if (!f) continue;
        int v = -1;
        if (fscanf(f, "%d", &v) != 1) v = -1;
        fclose(f);
        if (v >= 0) return v;
    }
    return -1;
}

static long long mem_available(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[160];
    long long kb = 0;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemAvailable: %lld kB", &kb) == 1) break;
    }
    fclose(f);
    return kb * 1024;
}

static void row(napp_t *a, int y, int h, const char *icon, const char *title,
                const char *value, int *hit)
{
    int pad = napp_dp(a, 16);
    napp_card(a, pad, y, a->W - pad * 2, h, 0xFFFFFF);
    if (icon) gfx_icon(&a->g, icon, pad + napp_dp(a, 14), y + h / 2 - napp_dp(a, 11),
                       napp_dp(a, 22), 0x2E9E6B);
    gfx_text_fit_px(&a->g, pad + napp_dp(a, 50), y + h / 2 - napp_dp(a, 9),
                    a->W - pad * 2 - napp_dp(a, 140), title, 0x17301F, napp_dp(a, 16));
    if (value && value[0])
        gfx_text_right_px(&a->g, a->W - pad - napp_dp(a, 14), y + h / 2 - napp_dp(a, 8),
                          value, 0x8AA79A, napp_dp(a, 13));
    if (hit) *hit = napp_hit(a, pad, y, a->W - pad * 2, h);
}

static void header(napp_t *a, const char *title, int *back)
{
    napp_title(a, title);
    if (back) *back = napp_hit(a, 0, 0, napp_dp(a, 52), napp_dp(a, 52));
}

static void draw_home(napp_t *a, page_t *pg)
{
    int pad = napp_dp(a, 16);
    header(a, "设置", NULL);
    int y = napp_dp(a, 62);

    int stats_h = napp_dp(a, 86);
    napp_card(a, pad, y, a->W - pad * 2, stats_h, 0xE8F5E9);
    int bp = battery_pct();
    char bbuf[16];
    snprintf(bbuf, sizeof(bbuf), bp >= 0 ? "%d%%" : "--", bp);
    char mbuf[32], mb[32];
    human(mem_available(), mb, sizeof(mb));
    snprintf(mbuf, sizeof(mbuf), "%s", mb);
    int colw = (a->W - pad * 2) / 3;
    const char *labels[] = { "电池", "可用内存", "WLAN" };
    const char *vals[] = { bbuf, mbuf, g_wifi ? "开" : "关" };
    for (int i = 0; i < 3; i++) {
        gfx_text_center_px(&a->g, pad + colw * i + colw / 2, y + napp_dp(a, 18),
                           vals[i], 0x17301F, napp_dp(a, 20));
        gfx_text_center_px(&a->g, pad + colw * i + colw / 2, y + napp_dp(a, 52),
                           labels[i], 0x55705F, napp_dp(a, 12));
    }
    y += stats_h + napp_dp(a, 14);

    int rh = napp_dp(a, 58);
    int hit = 0;
    char wv[16];
    snprintf(wv, sizeof(wv), "%s", g_wifi ? "已开启" : "已关闭");
    row(a, y, rh, "wifi", "Wi-Fi", wv, &hit);
    if (hit) { g_wifi = !g_wifi; apply_wifi(); conf_save(); }
    y += rh + napp_dp(a, 8);

    char bv[16], vv[16];
    snprintf(bv, sizeof(bv), "%d%%", g_brightness);
    snprintf(vv, sizeof(vv), "%d%%", g_volume);
    row(a, y, rh, "brightness", "显示与亮度", bv, &hit);
    if (hit) *pg = PG_DISPLAY;
    y += rh + napp_dp(a, 8);
    row(a, y, rh, "volume", "声音", vv, &hit);
    if (hit) *pg = PG_SOUND;
    y += rh + napp_dp(a, 8);
    row(a, y, rh, "files", "存储", "查看容量", &hit);
    if (hit) *pg = PG_STORAGE;
    y += rh + napp_dp(a, 8);
    row(a, y, rh, "chip", "关于本机", "ProperOS 25.0.0", &hit);
    if (hit) *pg = PG_ABOUT;
}

static void draw_display(napp_t *a, page_t *pg)
{
    int pad = napp_dp(a, 16);
    int back = 0;
    header(a, "显示与亮度", &back);
    if (back) { *pg = PG_HOME; return; }
    int y = napp_dp(a, 90);
    char v[16];
    snprintf(v, sizeof(v), "%d%%", g_brightness);
    gfx_text_px(&a->g, pad, y, "亮度", 0x17301F, napp_dp(a, 16));
    gfx_text_right_px(&a->g, a->W - pad, y, v, 0x55705F, napp_dp(a, 14));
    int nv = g_brightness;
    if (ui_slider(&a->u, pad, y + napp_dp(a, 30), a->W - pad * 2, g_brightness, &nv)) {
        g_brightness = nv < 5 ? 5 : nv;
        apply_brightness();
        conf_save();
    }
}

static void draw_sound(napp_t *a, page_t *pg)
{
    int pad = napp_dp(a, 16);
    int back = 0;
    header(a, "声音", &back);
    if (back) { *pg = PG_HOME; return; }
    int y = napp_dp(a, 90);
    char v[16];
    snprintf(v, sizeof(v), "%d%%", g_volume);
    gfx_text_px(&a->g, pad, y, "媒体音量", 0x17301F, napp_dp(a, 16));
    gfx_text_right_px(&a->g, a->W - pad, y, v, 0x55705F, napp_dp(a, 14));
    int nv = g_volume;
    if (ui_slider(&a->u, pad, y + napp_dp(a, 30), a->W - pad * 2, g_volume, &nv)) {
        g_volume = nv;
        apply_volume();
        conf_save();
    }
}

static void draw_storage(napp_t *a, page_t *pg)
{
    int back = 0;
    header(a, "存储", &back);
    if (back) { *pg = PG_HOME; return; }
    int y = napp_dp(a, 80);
    const char *labels[] = { "系统分区", "数据分区" };
    const char *paths[] = { "/", "/data" };
    for (int i = 0; i < 2; i++) {
        struct statvfs v;
        char used[32], total[32], line[128];
        if (statvfs(paths[i], &v) == 0) {
            human((long long)(v.f_blocks - v.f_bfree) * v.f_frsize, used, sizeof(used));
            human((long long)v.f_blocks * v.f_frsize, total, sizeof(total));
            snprintf(line, sizeof(line), "%s / %s", used, total);
        } else {
            snprintf(line, sizeof(line), "不可用");
        }
        row(a, y, napp_dp(a, 58), "files", labels[i], line, NULL);
        y += napp_dp(a, 66);
    }
}

static void draw_about(napp_t *a, page_t *pg)
{
    int pad = napp_dp(a, 16);
    int back = 0;
    header(a, "关于本机", &back);
    if (back) { *pg = PG_HOME; return; }
    struct utsname un;
    char model[64] = "ProperOS Device";
    FILE *f = fopen("/sys/class/dmi/id/product_name", "r");
    if (f) {
        if (fgets(model, sizeof(model), f)) {
            size_t n = strlen(model);
            while (n && (model[n - 1] == '\n' || model[n - 1] == ' ')) model[--n] = '\0';
        }
        fclose(f);
    }
    int y = napp_dp(a, 80);
    char line[160];
    snprintf(line, sizeof(line), "型号: %s", model);
    gfx_text_px(&a->g, pad, y, line, 0x17301F, napp_dp(a, 15));
    y += napp_dp(a, 28);
    if (uname(&un) == 0) {
        snprintf(line, sizeof(line), "内核: %s %s", un.sysname, un.release);
        gfx_text_fit_px(&a->g, pad, y, a->W - pad * 2, line, 0x17301F, napp_dp(a, 15));
    }
    y += napp_dp(a, 28);
    gfx_text_px(&a->g, pad, y, "ProperOS 25.0.0 · ByUsi Studio", 0x55705F, napp_dp(a, 14));
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "设置") != 0) return 1;
    conf_load();

    page_t page = PG_HOME;
    int running = 1;
    while (running) {
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&a.u, &ev[i]);
        for (int i = 0; i < n; i++) {
            if (ev[i].kind == IN_KEY && ev[i].key == 1) {
                if (page == PG_HOME) running = 0;
                else page = PG_HOME;
            }
        }

        napp_bg(&a);
        switch (page) {
        case PG_HOME: draw_home(&a, &page); break;
        case PG_DISPLAY: draw_display(&a, &page); break;
        case PG_SOUND: draw_sound(&a, &page); break;
        case PG_STORAGE: draw_storage(&a, &page); break;
        case PG_ABOUT: draw_about(&a, &page); break;
        }
        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }
    napp_close(&a);
    return 0;
}
