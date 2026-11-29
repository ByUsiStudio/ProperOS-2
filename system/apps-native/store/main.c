/* ProperOS 25.0.0 · 原生应用商店（.ppkg / runtime=native，无 JSON UI）
 * 展示本机已安装应用与本地包；安装动作交给 ppkg（商店签名校验）。
 */
#define _GNU_SOURCE
#include "napp.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_ITEMS 96
#define PATH_LEN 512

typedef struct {
    char name[96];
    char path[PATH_LEN];
    char kind[16];
} item_t;

static item_t g_items[MAX_ITEMS];
static int g_nitems;

static void add(const char *name, const char *path, const char *kind)
{
    if (g_nitems >= MAX_ITEMS) return;
    item_t *it = &g_items[g_nitems++];
    snprintf(it->name, sizeof(it->name), "%s", name);
    snprintf(it->path, sizeof(it->path), "%s", path);
    snprintf(it->kind, sizeof(it->kind), "%s", kind);
}

static void scan_apps(const char *dir, const char *kind)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && g_nitems < MAX_ITEMS) {
        if (de->d_name[0] == '.') continue;
        char p[PATH_LEN];
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        add(de->d_name, p, kind);
    }
    closedir(d);
}

static void scan_files(const char *dir, const char *suffix, const char *kind)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && g_nitems < MAX_ITEMS) {
        size_t n = strlen(de->d_name);
        size_t s = strlen(suffix);
        if (de->d_name[0] == '.' || n <= s || strcasecmp(de->d_name + n - s, suffix))
            continue;
        char p[PATH_LEN];
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        add(de->d_name, p, kind);
    }
    closedir(d);
}

static void scan_all(void)
{
    g_nitems = 0;
    scan_apps("/opt/properos/apps", "应用");
    scan_apps("/data/apps", "侧载");
    scan_files("/data/home/Downloads", ".ppkg", "安装包");
    scan_files("/data/home/Downloads", ".deb", "Debian");
}

static void launch(const item_t *it)
{
    if (!strcmp(it->kind, "安装包") || !strcmp(it->kind, "Debian")) return;
    pid_t pid = fork();
    if (pid == 0) {
        execl("/usr/bin/properos-app", "properos-app", it->path, (char *)NULL);
        _exit(127);
    }
}

static void draw(napp_t *a)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "应用商店");
    gfx_text_fit_px(&a->g, pad, napp_dp(a, 56), a->W - pad * 2, "仅安装应用商店签名软件",
                    0x55705F, napp_dp(a, 12));

    int y = napp_dp(a, 84);
    int rh = napp_dp(a, 54);
    int max_rows = (a->H - y - napp_dp(a, 40)) / (rh + napp_dp(a, 4));
    for (int i = 0; i < g_nitems && i < max_rows; i++) {
        item_t *it = &g_items[i];
        int ry = y + i * (rh + napp_dp(a, 4));
        napp_card(a, pad, ry, a->W - pad * 2, rh, 0xFFFFFF);
        gfx_text_fit_px(&a->g, pad + napp_dp(a, 12), ry + rh / 2 - napp_dp(a, 8),
                        a->W - pad * 2 - napp_dp(a, 100), it->name, 0x17301F,
                        napp_dp(a, 14));
        gfx_text_right_px(&a->g, a->W - pad - napp_dp(a, 12),
                          ry + rh / 2 - napp_dp(a, 7), it->kind, 0x8AA79A,
                          napp_dp(a, 11));
        if (napp_hit(a, pad, ry, a->W - pad * 2, rh)) launch(it);
    }
    if (g_nitems == 0)
        gfx_text_center_px(&a->g, a->W / 2, y + napp_dp(a, 24), "没有可显示的应用",
                           0x8AA79A, napp_dp(a, 14));
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "应用商店") != 0) return 1;
    scan_all();
    int running = 1;
    while (running) {
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&a.u, &ev[i]);
        for (int i = 0; i < n; i++)
            if (ev[i].kind == IN_KEY && ev[i].key == 1) running = 0;
        napp_bg(&a);
        draw(&a);
        if (napp_hit(&a, 0, 0, napp_dp(&a, 52), napp_dp(&a, 52))) running = 0;
        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }
    napp_close(&a);
    return 0;
}
