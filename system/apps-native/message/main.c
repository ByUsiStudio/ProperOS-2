/* ProperOS 25.0.0 · 原生短信（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SMS_DIR "/data/phone/sms"
#define MAX_THREADS 64
#define MAX_LINES 200

typedef struct {
    char name[96];
    char path[512];
    long long ts;
    char last[96];
} thread_t;

typedef struct {
    long long ts;
    char dir[8];
    char text[256];
} msg_t;

static thread_t g_threads[MAX_THREADS];
static int g_nthreads;
static char g_thread[128];
static char g_draft[256];
static char g_newnum[64];
static msg_t g_msgs[MAX_LINES];
static int g_nmsgs;
static int g_focus;

static void scan_threads(void)
{
    g_nthreads = 0;
    DIR *d = opendir(SMS_DIR);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && g_nthreads < MAX_THREADS) {
        size_t n = strlen(de->d_name);
        if (de->d_name[0] == '.' || n < 5 || strcmp(de->d_name + n - 4, ".log")) continue;
        thread_t *t = &g_threads[g_nthreads];
        snprintf(t->name, sizeof(t->name), "%.*s", (int)(n - 4), de->d_name);
        snprintf(t->path, sizeof(t->path), SMS_DIR "/%s", de->d_name);
        t->ts = 0;
        t->last[0] = '\0';
        FILE *f = fopen(t->path, "r");
        if (f) {
            char line[512];
            while (fgets(line, sizeof(line), f)) {
                long long ts = 0;
                char dir[8] = "", text[256] = "";
                if (sscanf(line, "%lld|%7[^|]|%255[^\n]", &ts, dir, text) == 3) {
                    t->ts = ts;
                    snprintf(t->last, sizeof(t->last), "%s%s", strcmp(dir, "out") ? "" : "我: ", text);
                }
            }
            fclose(f);
        }
        g_nthreads++;
    }
    closedir(d);
}

static void load_messages(const char *number)
{
    g_nmsgs = 0;
    char path[512];
    snprintf(path, sizeof(path), SMS_DIR "/%s.log", number);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f) && g_nmsgs < MAX_LINES) {
        msg_t *m = &g_msgs[g_nmsgs];
        if (sscanf(line, "%lld|%7[^|]|%255[^\n]", &m->ts, m->dir, m->text) == 3)
            g_nmsgs++;
    }
    fclose(f);
}

static void send_sms(void)
{
    if (!g_thread[0] || !g_draft[0]) return;
    system("mkdir -p " SMS_DIR);
    char path[512];
    snprintf(path, sizeof(path), SMS_DIR "/%s.log", g_thread);
    FILE *f = fopen(path, "a");
    if (f) {
        fprintf(f, "%lld|out|%s\n", (long long)time(NULL), g_draft);
        fclose(f);
    }
    char safe_num[256], safe_text[1024], cmd[2048];
    napp_shell_escape(g_thread, safe_num, sizeof(safe_num));
    napp_shell_escape(g_draft, safe_text, sizeof(safe_text));
    snprintf(cmd, sizeof(cmd),
             "command -v mmcli >/dev/null 2>&1 && "
             "m=$(mmcli -L 2>/dev/null | sed -n 's#.*/Modem/\\([0-9]*\\).*#\\1#p' | head -1) && "
             "[ -n \"$m\" ] && mmcli -m \"$m\" --messaging-create-sms='number=%s,text=%s' >/dev/null 2>&1 || true",
             safe_num, safe_text);
    if (system(cmd) != 0) { /* 无 modem 时保留本地记录 */ }
    g_draft[0] = '\0';
    load_messages(g_thread);
}

static void draw_threads(napp_t *a, int *page)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "消息");
    int y = napp_dp(a, 60);
    int rh = napp_dp(a, 60);
    int max_rows = (a->H - y - napp_dp(a, 150)) / (rh + napp_dp(a, 6));
    for (int i = 0; i < g_nthreads && i < max_rows; i++) {
        thread_t *t = &g_threads[i];
        int ry = y + i * (rh + napp_dp(a, 6));
        napp_card(a, pad, ry, a->W - pad * 2, rh, 0xFFFFFF);
        gfx_text_fit_px(&a->g, pad + napp_dp(a, 12), ry + napp_dp(a, 8),
                        a->W - pad * 2 - napp_dp(a, 24), t->name, 0x17301F,
                        napp_dp(a, 15));
        gfx_text_fit_px(&a->g, pad + napp_dp(a, 12), ry + napp_dp(a, 32),
                        a->W - pad * 2 - napp_dp(a, 24), t->last, 0x8AA79A,
                        napp_dp(a, 11));
        if (napp_hit(a, pad, ry, a->W - pad * 2, rh)) {
            snprintf(g_thread, sizeof(g_thread), "%s", t->name);
            load_messages(g_thread);
            *page = 1;
        }
    }
    if (g_nthreads == 0)
        gfx_text_center_px(&a->g, a->W / 2, y + napp_dp(a, 20), "本机还没有短信会话",
                           0x8AA79A, napp_dp(a, 14));

    int fy = a->H - napp_dp(a, 120);
    if (ui_input(&a->u, 1, pad, fy, a->W - pad * 2 - napp_dp(a, 90),
                 napp_dp(a, 42), g_newnum, sizeof(g_newnum), "新会话号码", 0, "message")) {
        g_focus = 1;
    }
    int bw = napp_dp(a, 82);
    napp_button(a, a->W - pad - bw, fy, bw, napp_dp(a, 42), "打开", 0x4CAF50,
                0xFFFFFF, napp_dp(a, 14));
    if (napp_hit(a, a->W - pad - bw, fy, bw, napp_dp(a, 42)) && g_newnum[0]) {
        snprintf(g_thread, sizeof(g_thread), "%s", g_newnum);
        load_messages(g_thread);
        *page = 1;
    }
    if (g_focus) {
        int kh = a->H / 3;
        if (!ui_ime_available()) {
            gfx_fill_a(&a->g, 0, 0, a->W, a->H, 0x000000, 60);
            gfx_round(&a->g, 0, a->H - kh, a->W, kh + 20, 20, 0xF2F2F2);
        }
        if (ui_keyboard(&a->u, 8, a->H - kh + 16, a->W - 16, kh - 24,
                        g_newnum, sizeof(g_newnum))) g_focus = 0;
    }
}

static void draw_chat(napp_t *a, int *page)
{
    int pad = napp_dp(a, 16);
    napp_title(a, g_thread);
    int top = napp_dp(a, 60);
    int bottom = a->H - napp_dp(a, 120);
    int line_h = napp_dp(a, 44);
    int start = g_nmsgs > 10 ? g_nmsgs - 10 : 0;
    int y = top;
    for (int i = start; i < g_nmsgs && y + line_h < bottom; i++) {
        msg_t *m = &g_msgs[i];
        int out = !strcmp(m->dir, "out");
        int w = a->W - pad * 2 - napp_dp(a, 80);
        int bx = out ? a->W - pad - w : pad;
        napp_card(a, bx, y, w, line_h - napp_dp(a, 6),
                  out ? 0xD7EFDD : 0xFFFFFF);
        gfx_text_fit_px(&a->g, bx + napp_dp(a, 10), y + napp_dp(a, 8),
                        w - napp_dp(a, 20), m->text, 0x17301F, napp_dp(a, 13));
        y += line_h;
    }
    if (g_nmsgs == 0)
        gfx_text_center_px(&a->g, a->W / 2, top + napp_dp(a, 20), "还没有消息",
                           0x8AA79A, napp_dp(a, 14));

    int fy = a->H - napp_dp(a, 70);
    if (ui_input(&a->u, 2, pad, fy, a->W - pad * 2 - napp_dp(a, 90),
                 napp_dp(a, 42), g_draft, sizeof(g_draft), "输入短信内容", 0, "message")) {
        g_focus = 2;
    }
    int bw = napp_dp(a, 82);
    napp_button(a, a->W - pad - bw, fy, bw, napp_dp(a, 42), "发送", 0x4CAF50,
                0xFFFFFF, napp_dp(a, 14));
    if (napp_hit(a, a->W - pad - bw, fy, bw, napp_dp(a, 42))) send_sms();
    if (g_focus == 2) {
        int kh = a->H / 3;
        if (!ui_ime_available()) {
            gfx_fill_a(&a->g, 0, 0, a->W, a->H, 0x000000, 60);
            gfx_round(&a->g, 0, a->H - kh, a->W, kh + 20, 20, 0xF2F2F2);
        }
        if (ui_keyboard(&a->u, 8, a->H - kh + 16, a->W - 16, kh - 24,
                        g_draft, sizeof(g_draft))) g_focus = 0;
    }
    (void)page;
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "消息") != 0) return 1;
    scan_threads();

    int page = 0;
    int running = 1;
    while (running) {
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&a.u, &ev[i]);
        for (int i = 0; i < n; i++) {
            if (ev[i].kind == IN_KEY && ev[i].key == 1) {
                if (page == 0) running = 0;
                else { page = 0; scan_threads(); }
            }
        }

        napp_bg(&a);
        if (page == 0) draw_threads(&a, &page);
        else {
            if (napp_hit(&a, 0, 0, napp_dp(&a, 52), napp_dp(&a, 52))) {
                page = 0;
                scan_threads();
            }
            draw_chat(&a, &page);
        }
        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }
    napp_close(&a);
    return 0;
}
