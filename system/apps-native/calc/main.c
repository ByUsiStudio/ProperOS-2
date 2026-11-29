/* ProperOS 25.0.0 · 原生计算器（.ppkg / runtime=native，无 JSON UI） */
#define _GNU_SOURCE
#include "napp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { ACT_APPEND, ACT_CLEAR, ACT_BACK, ACT_CALC } act_t;

typedef struct {
    const char *label;
    act_t act;
    const char *text;
    uint32_t bg;
    uint32_t fg;
    int span;
} calc_key_t;

static const calc_key_t KEYS[] = {
    { "C",   ACT_CLEAR,  NULL, 0xDDE7E1, 0x17301F, 1 },
    { "退格",  ACT_BACK,   NULL, 0xDDE7E1, 0x17301F, 1 },
    { "00",  ACT_APPEND, "00", 0xFFFFFF, 0x17301F, 1 },
    { "÷",   ACT_APPEND, "/",  0x6FCF97, 0xFFFFFF, 1 },
    { "7",   ACT_APPEND, "7",  0xFFFFFF, 0x17301F, 1 },
    { "8",   ACT_APPEND, "8",  0xFFFFFF, 0x17301F, 1 },
    { "9",   ACT_APPEND, "9",  0xFFFFFF, 0x17301F, 1 },
    { "×",   ACT_APPEND, "*",  0x6FCF97, 0xFFFFFF, 1 },
    { "4",   ACT_APPEND, "4",  0xFFFFFF, 0x17301F, 1 },
    { "5",   ACT_APPEND, "5",  0xFFFFFF, 0x17301F, 1 },
    { "6",   ACT_APPEND, "6",  0xFFFFFF, 0x17301F, 1 },
    { "-",   ACT_APPEND, "-",  0x6FCF97, 0xFFFFFF, 1 },
    { "1",   ACT_APPEND, "1",  0xFFFFFF, 0x17301F, 1 },
    { "2",   ACT_APPEND, "2",  0xFFFFFF, 0x17301F, 1 },
    { "3",   ACT_APPEND, "3",  0xFFFFFF, 0x17301F, 1 },
    { "+",   ACT_APPEND, "+",  0x6FCF97, 0xFFFFFF, 1 },
    { "0",   ACT_APPEND, "0",  0xFFFFFF, 0x17301F, 1 },
    { ".",   ACT_APPEND, ".",  0xFFFFFF, 0x17301F, 1 },
    { "=",   ACT_CALC,   NULL, 0x4CAF50, 0xFFFFFF, 2 },
};

static char g_expr[128] = "";
static char g_result[64] = "";

/* 支持 + - * / 与括号的简单表达式求值 */
static double eval_expr(const char *s, int *ok)
{
    double stack[32];
    char ops[32];
    int sp = 0, op = 0, expect = 1;
    *ok = 1;
    while (*s) {
        if (*s == ' ') { s++; continue; }
        if (expect) {
            if (*s == '-' || *s == '+') {
                int neg = (*s == '-');
                s++;
                double v = strtod(s, (char **)&s);
                if (sp < 32) stack[sp++] = neg ? -v : v;
            } else if (*s == '(') {
                s++;
                continue;
            } else if ((*s >= '0' && *s <= '9') || *s == '.') {
                double v = strtod(s, (char **)&s);
                if (sp < 32) stack[sp++] = v;
            } else {
                *ok = 0;
                return 0;
            }
            expect = 0;
            continue;
        }
        if (*s == ')') { s++; continue; }
        if (*s == '+' || *s == '-' || *s == '*' || *s == '/') {
            while (op > 0 && ((ops[op - 1] == '*' || ops[op - 1] == '/') ||
                              (*s != '*' && *s != '/'))) {
                if (sp < 2) { *ok = 0; return 0; }
                double b = stack[--sp], a = stack[--sp];
                char o = ops[--op];
                stack[sp++] = o == '+' ? a + b : o == '-' ? a - b : o == '*' ? a * b
                              : (b == 0 ? 0 : a / b);
            }
            if (op < 32) ops[op++] = *s;
            s++;
            expect = 1;
            continue;
        }
        *ok = 0;
        return 0;
    }
    while (op > 0) {
        if (sp < 2) { *ok = 0; return 0; }
        double b = stack[--sp], a = stack[--sp];
        char o = ops[--op];
        stack[sp++] = o == '+' ? a + b : o == '-' ? a - b : o == '*' ? a * b
                      : (b == 0 ? 0 : a / b);
    }
    if (sp != 1) { *ok = 0; return 0; }
    return stack[0];
}

static void eval_current(void)
{
    int ok = 0;
    double v = eval_expr(g_expr, &ok);
    if (ok) snprintf(g_result, sizeof(g_result), "%.10g", v);
    else snprintf(g_result, sizeof(g_result), "错误");
}

static void apply(const calc_key_t *k)
{
    switch (k->act) {
    case ACT_CLEAR:
        g_expr[0] = '\0';
        g_result[0] = '\0';
        break;
    case ACT_BACK:
        if (g_expr[0]) g_expr[strlen(g_expr) - 1] = '\0';
        break;
    case ACT_APPEND:
        if (strlen(g_expr) + strlen(k->text) < sizeof(g_expr) - 1)
            strcat(g_expr, k->text);
        eval_current();
        break;
    case ACT_CALC:
        eval_current();
        break;
    }
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "计算器") != 0) return 1;

    int W = a.W, H = a.H;
    int pad = napp_dp(&a, 16);
    int top = napp_dp(&a, 56);
    int disp_h = napp_dp(&a, 112);
    int grid_y = top + disp_h + napp_dp(&a, 14);
    int cols = 4, rows = 5;
    int gap = napp_dp(&a, 8);
    int cell_w = (W - pad * 2 - gap * (cols - 1)) / cols;
    int cell_h = (H - grid_y - pad - gap * (rows - 1)) / rows;
    if (cell_h > napp_dp(&a, 82)) cell_h = napp_dp(&a, 82);

    int running = 1;
    while (running) {
        in_event_t ev[16];
        int n = napp_events(&a, ev, 16, 32);
        for (int i = 0; i < n; i++) ui_feed(&a.u, &ev[i]);

        napp_bg(&a);
        napp_title(&a, "计算器");

        napp_card(&a, pad, top, W - pad * 2, disp_h, 0xFFFFFF);
        gfx_text_right_px(&a.g, W - pad * 2, top + napp_dp(&a, 12),
                          g_expr[0] ? g_expr : "0", 0x17301F, napp_dp(&a, 22));
        if (g_result[0])
            gfx_text_right_px(&a.g, W - pad * 2, top + disp_h - napp_dp(&a, 34),
                              g_result, 0x2E9E6B, napp_dp(&a, 20));
        else
            gfx_text_right_px(&a.g, W - pad * 2, top + disp_h - napp_dp(&a, 34),
                              "= 0", 0x8AA79A, napp_dp(&a, 16));

        int idx = 0;
        for (int r = 0; r < rows; r++) {
            int used = 0;
            for (int c = 0; c < cols && idx < (int)(sizeof(KEYS) / sizeof(KEYS[0]));) {
                const calc_key_t *k = &KEYS[idx++];
                int span = k->span;
                if (used + span > cols) { c = cols; break; }
                int x = pad + c * (cell_w + gap);
                int y = grid_y + r * (cell_h + gap);
                int w = cell_w * span + gap * (span - 1);
                napp_button(&a, x, y, w, cell_h, k->label, k->bg, k->fg, napp_dp(&a, 20));
                if (napp_hit(&a, x, y, w, cell_h)) apply(k);
                c += span;
                used += span;
            }
        }

        napp_flush(&a);
        ui_end(&a.u);
        if (a.offscreen) break;
    }

    napp_close(&a);
    return 0;
}
