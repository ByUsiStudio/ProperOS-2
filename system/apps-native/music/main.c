/* ProperOS 25.0.0 · 原生音乐（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TRACKS 128
#define PATH_LEN 512

typedef struct {
    char name[128];
    char path[PATH_LEN];
} track_t;

static track_t g_tracks[MAX_TRACKS];
static int g_ntracks;
static char g_current[128];

static int is_audio(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    return !strcasecmp(dot, ".wav") || !strcasecmp(dot, ".mp3") ||
           !strcasecmp(dot, ".ogg") || !strcasecmp(dot, ".flac") ||
           !strcasecmp(dot, ".m4a");
}

static void scan_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && g_ntracks < MAX_TRACKS) {
        if (de->d_name[0] == '.' || !is_audio(de->d_name)) continue;
        track_t *t = &g_tracks[g_ntracks];
        snprintf(t->name, sizeof(t->name), "%s", de->d_name);
        snprintf(t->path, sizeof(t->path), "%s/%s", dir, de->d_name);
        g_ntracks++;
    }
    closedir(d);
}

static void scan_all(void)
{
    g_ntracks = 0;
    scan_dir("/data/home/Music");
    scan_dir("/data/home/Downloads");
    scan_dir("/usr/share/sounds");
}

static void play(const char *path)
{
    char safe[PATH_LEN * 2];
    char cmd[PATH_LEN * 2 + 160];
    napp_shell_escape(path, safe, sizeof(safe));
    snprintf(cmd, sizeof(cmd),
             "if command -v paplay >/dev/null 2>&1; then paplay '%s' >/dev/null 2>&1 & "
             "elif command -v pacat >/dev/null 2>&1; then pacat --file='%s' >/dev/null 2>&1 & "
             "fi", safe, safe);
    if (system(cmd) != 0) { /* 无音频服务 */ }
}

static void stop(void)
{
    if (system("pkill -f 'paplay|pacat' >/dev/null 2>&1 || true") != 0) { /* ignore */ }
}

static void draw(napp_t *a)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "音乐");
    gfx_text_center_px(&a->g, a->W / 2, napp_dp(a, 62),
                       g_current[0] ? g_current : "未在播放", 0x17301F,
                       napp_dp(a, 16));

    int y = napp_dp(a, 96);
    int rh = napp_dp(a, 56);
    int max_rows = (a->H - y - napp_dp(a, 100)) / (rh + napp_dp(a, 4));
    for (int i = 0; i < g_ntracks && i < max_rows; i++) {
        int ry = y + i * (rh + napp_dp(a, 4));
        napp_card(a, pad, ry, a->W - pad * 2, rh, 0xFFFFFF);
        gfx_text_fit_px(&a->g, pad + napp_dp(a, 12), ry + rh / 2 - napp_dp(a, 8),
                        a->W - pad * 2 - napp_dp(a, 24), g_tracks[i].name,
                        0x17301F, napp_dp(a, 14));
        if (napp_hit(a, pad, ry, a->W - pad * 2, rh)) {
            snprintf(g_current, sizeof(g_current), "%s", g_tracks[i].name);
            play(g_tracks[i].path);
        }
    }
    if (g_ntracks == 0)
        gfx_text_center_px(&a->g, a->W / 2, y + napp_dp(a, 24),
                           "没有找到音频文件", 0x8AA79A, napp_dp(a, 14));

    int by = a->H - napp_dp(a, 64);
    napp_button(a, pad, by, a->W - pad * 2, napp_dp(a, 44), "停止播放",
                0xE3F2FD, 0x17301F, napp_dp(a, 15));
    if (napp_hit(a, pad, by, a->W - pad * 2, napp_dp(a, 44))) {
        stop();
        g_current[0] = '\0';
    }
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "音乐") != 0) return 1;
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
