/* ProperOS 25.0.0 · 原生文件管理器（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define MAX_ENTS 256
#define PATH_LEN 512

typedef struct {
    char name[256];
    char path[PATH_LEN];
    int is_dir;
    long long size;
} ent_t;

typedef struct {
    const char *name;
    const char *path;
    const char *icon;
} place_t;

static const place_t PLACES[] = {
    { "主目录", "/data/home", "files" },
    { "文档", "/data/home/Documents", "files" },
    { "下载", "/data/home/Downloads", "files" },
    { "图片", "/data/home/Pictures", "files" },
    { "音乐", "/data/home/Music", "files" },
    { "数据分区", "/data", "files" },
    { "根目录", "/", "files" },
};

static ent_t g_ents[MAX_ENTS];
static int g_nents;
static char g_cwd[PATH_LEN] = "/data/home";
static char g_new[128] = "";
static char g_preview[8192];
static char g_preview_name[256];

static void human(long long bytes, char *out, size_t n)
{
    const char *u[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    snprintf(out, n, i == 0 ? "%.0f %s" : "%.1f %s", v, u[i]);
}

static int ent_cmp(const void *a, const void *b)
{
    const ent_t *x = a, *y = b;
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir;
    return strcasecmp(x->name, y->name);
}

static void scan_dir(const char *dir)
{
    g_nents = 0;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && g_nents < MAX_ENTS) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        ent_t *e = &g_ents[g_nents];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        snprintf(e->path, sizeof(e->path), "%s/%s",
                 strcmp(dir, "/") ? dir : "", de->d_name);
        struct stat st;
        if (stat(e->path, &st) != 0) continue;
        e->is_dir = S_ISDIR(st.st_mode);
        e->size = (long long)st.st_size;
        g_nents++;
    }
    closedir(d);
    qsort(g_ents, (size_t)g_nents, sizeof(ent_t), ent_cmp);
}

static void capacity_line(const char *path, const char *label, char *out, size_t n)
{
    struct statvfs vfs;
    if (statvfs(path, &vfs) != 0) { snprintf(out, n, "不可用"); return; }
    char used[32], total[32];
    human((long long)(vfs.f_blocks - vfs.f_bfree) * vfs.f_frsize, used, sizeof(used));
    human((long long)vfs.f_blocks * vfs.f_frsize, total, sizeof(total));
    snprintf(out, n, "%s · 已用 %s / %s", label, used, total);
}

static void open_path(const char *path, int is_dir, int *page)
{
    if (is_dir) {
        snprintf(g_cwd, sizeof(g_cwd), "%s", path);
        scan_dir(g_cwd);
        *page = 1;
        return;
    }
    FILE *f = fopen(path, "rb");
    g_preview[0] = '\0';
    snprintf(g_preview_name, sizeof(g_preview_name), "%s", strrchr(path, '/') + 1);
    if (!f) { snprintf(g_preview, sizeof(g_preview), "无法读取文件"); *page = 3; return; }
    size_t n = fread(g_preview, 1, sizeof(g_preview) - 1, f);
    fclose(f);
    g_preview[n] = '\0';
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)g_preview[i] < 9) g_preview[i] = '.';
    *page = 3;
}

static void draw_home(napp_t *a, int *page)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "文件");
    int y = napp_dp(a, 60);
    int rh = napp_dp(a, 58);
    for (size_t i = 0; i < sizeof(PLACES) / sizeof(PLACES[0]); i++) {
        napp_card(a, pad, y, a->W - pad * 2, rh, 0xFFFFFF);
        gfx_icon(&a->g, "files", pad + napp_dp(a, 12), y + rh / 2 - napp_dp(a, 11),
                 napp_dp(a, 22), 0x2E9E6B);
        gfx_text_px(&a->g, pad + napp_dp(a, 46), y + rh / 2 - napp_dp(a, 9),
                    PLACES[i].name, 0x17301F, napp_dp(a, 16));
        if (napp_hit(a, pad, y, a->W - pad * 2, rh))
            open_path(PLACES[i].path, 1, page);
        y += rh + napp_dp(a, 6);
    }

    int cy = a->H - napp_dp(a, 128);
    gfx_text_px(&a->g, pad, cy, "容量", 0x55705F, napp_dp(a, 13));
    char line[160];
    capacity_line("/", "系统", line, sizeof(line));
    gfx_text_fit_px(&a->g, pad, cy + napp_dp(a, 20), a->W - pad * 2, line,
                    0x17301F, napp_dp(a, 13));
    capacity_line("/data", "数据", line, sizeof(line));
    gfx_text_fit_px(&a->g, pad, cy + napp_dp(a, 40), a->W - pad * 2, line,
                    0x17301F, napp_dp(a, 13));
}

static void draw_browse(napp_t *a, int *page)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "目录");
    gfx_text_fit_px(&a->g, pad, napp_dp(a, 52), a->W - pad * 2, g_cwd,
                    0x55705F, napp_dp(a, 12));
    int y = napp_dp(a, 74);
    int rh = napp_dp(a, 54);
    int max_rows = (a->H - y - napp_dp(a, 70)) / (rh + napp_dp(a, 4));
    for (int i = 0; i < g_nents && i < max_rows; i++) {
        ent_t *e = &g_ents[i];
        int ry = y + i * (rh + napp_dp(a, 4));
        napp_card(a, pad, ry, a->W - pad * 2, rh, e->is_dir ? 0xE8F5E9 : 0xFFFFFF);
        gfx_text_fit_px(&a->g, pad + napp_dp(a, 12), ry + napp_dp(a, 8),
                        a->W - pad * 2 - napp_dp(a, 90),
                        e->name, 0x17301F, napp_dp(a, 15));
        char sub[48];
        if (e->is_dir) snprintf(sub, sizeof(sub), "文件夹");
        else { human(e->size, sub, sizeof(sub)); }
        gfx_text_right_px(&a->g, a->W - pad - napp_dp(a, 12),
                          ry + napp_dp(a, 10), sub, 0x8AA79A, napp_dp(a, 11));
        if (napp_hit(a, pad, ry, a->W - pad * 2, rh))
            open_path(e->path, e->is_dir, page);
    }
    if (g_nents == 0)
        gfx_text_center_px(&a->g, a->W / 2, y + napp_dp(a, 30), "空目录",
                           0x8AA79A, napp_dp(a, 14));

    int bw = (a->W - pad * 2 - napp_dp(a, 10)) / 2;
    int by = a->H - napp_dp(a, 64);
    napp_button(a, pad, by, bw, napp_dp(a, 44), "上一级", 0xE3F2FD, 0x17301F, napp_dp(a, 14));
    if (napp_hit(a, pad, by, bw, napp_dp(a, 44))) {
        char *slash = strrchr(g_cwd, '/');
        if (slash && slash != g_cwd) *slash = '\0';
        else snprintf(g_cwd, sizeof(g_cwd), "/");
        scan_dir(g_cwd);
    }
    napp_button(a, pad + bw + napp_dp(a, 10), by, bw, napp_dp(a, 44), "新建文件夹",
                0x4CAF50, 0xFFFFFF, napp_dp(a, 14));
    if (napp_hit(a, pad + bw + napp_dp(a, 10), by, bw, napp_dp(a, 44))) *page = 2;
}

static void draw_mkdir(napp_t *a, int *page, int *focus)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "新建文件夹");
    gfx_text_fit_px(&a->g, pad, napp_dp(a, 64), a->W - pad * 2, g_cwd,
                    0x55705F, napp_dp(a, 13));
    int y = napp_dp(a, 110);
    if (ui_input(&a->u, 1, pad, y, a->W - pad * 2, napp_dp(a, 46), g_new,
                 sizeof(g_new), "文件夹名称", 0, "files")) {
        *focus = 1;
    }
    int by = y + napp_dp(a, 62);
    napp_button(a, pad, by, a->W - pad * 2, napp_dp(a, 46), "创建",
                0x4CAF50, 0xFFFFFF, napp_dp(a, 16));
    if (napp_hit(a, pad, by, a->W - pad * 2, napp_dp(a, 46)) && g_new[0] &&
        !strchr(g_new, '/') && strcmp(g_new, "..") && strcmp(g_new, ".")) {
        char path[PATH_LEN];
        snprintf(path, sizeof(path), "%s/%s", strcmp(g_cwd, "/") ? g_cwd : "", g_new);
        mkdir(path, 0755);
        g_new[0] = '\0';
        scan_dir(g_cwd);
        *page = 1;
    }
    if (*focus) {
        int kh = a->H / 3;
        if (!ui_ime_available()) {
            gfx_fill_a(&a->g, 0, 0, a->W, a->H, 0x000000, 60);
            gfx_round(&a->g, 0, a->H - kh, a->W, kh + 20, 20, 0xF2F2F2);
        }
        if (ui_keyboard(&a->u, 8, a->H - kh + 16, a->W - 16, kh - 24,
                        g_new, sizeof(g_new))) *focus = 0;
    }
}

static void draw_preview(napp_t *a)
{
    int pad = napp_dp(a, 16);
    napp_title(a, g_preview_name);
    int y = napp_dp(a, 64);
    gfx_text_wrap_px(&a->g, pad, y, a->W - pad * 2, g_preview,
                     0x17301F, napp_dp(a, 12), 4);
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "文件") != 0) return 1;

    int page = 0;
    int focus = 0;
    scan_dir(g_cwd);
    int running = 1;
    while (running) {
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
        if (page == 0) draw_home(&a, &page);
        else {
            if (napp_hit(&a, 0, 0, napp_dp(&a, 52), napp_dp(&a, 52))) {
                if (page == 1) page = 0;
                else page = 1;
            }
            if (page == 1) draw_browse(&a, &page);
            else if (page == 2) draw_mkdir(&a, &page, &focus);
            else draw_preview(&a);
        }
        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }
    napp_close(&a);
    return 0;
}
