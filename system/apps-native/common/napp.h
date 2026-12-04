/* ProperOS 25.0.0 · 原生应用公共入口
 *
 * 所有 apps-native/ 下的应用 共用：打开显示（Wayland 或 framebuffer）、可选离屏渲染
 * 到 BMP（用于 CI/无显示器验证）、输入轮询与轻量布局辅助。
 */
#ifndef PROPEROS_NAPP_H
#define PROPEROS_NAPP_H

#include "gfx.h"
#include "input.h"
#include "ui.h"

typedef struct {
    gfx_t g;
    ui_t u;
    input_t in;
    int W, H;
    float dn;          /* 密度：短边 / 360 */
    int offscreen;
    const char *render_path;
    int closed;          /* 合成器请求关闭窗口（KDE 关闭按钮 / 上滑关闭） */
    int esc_once;        /* 标题栏返回键：下一轮合成一次 ESC */
} napp_t;

/* 支持 --render WxH out.bmp；返回 0 成功。title 用于 Wayland 窗口标题 */
int  napp_open(napp_t *a, int argc, char **argv, const char *title);
void napp_close(napp_t *a);
int  napp_events(napp_t *a, in_event_t *ev, int max, int timeout_ms);
void napp_flush(napp_t *a);
int  napp_dp(const napp_t *a, int v);
int  napp_hit(napp_t *a, int x, int y, int w, int h);

/* 常用绘制 */
void napp_bg(napp_t *a);
void napp_card(napp_t *a, int x, int y, int w, int h, uint32_t color);
void napp_button(napp_t *a, int x, int y, int w, int h, const char *label,
                 uint32_t bg, uint32_t fg, int px);
void napp_tile(napp_t *a, int x, int y, int w, int h, const char *label,
               const char *sub, const char *icon, uint32_t bg, uint32_t fg, int px);
void napp_title(napp_t *a, const char *title);

/* 把字符串转义进单引号 shell 参数（把 ' 变成 '\''），用于 system() 调用 */
void napp_shell_escape(const char *in, char *out, size_t n);

#endif
