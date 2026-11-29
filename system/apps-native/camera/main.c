/* ProperOS 25.0.0 · 原生相机（.ppkg / runtime=native，无 JSON UI）
 * 真实 V4L2 YUYV 抓帧，转 RGB 写 PPM；无摄像头时如实提示。
 */
#define _GNU_SOURCE
#include "napp.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVS 8

static char g_devs[MAX_DEVS][24];
static char g_names[MAX_DEVS][64];
static int g_ndevs;
static int g_sel;
static char g_status[160] = "点击拍照";
static char g_last[160];

static void scan_devices(void)
{
    g_ndevs = 0;
    for (int i = 0; i < 8 && g_ndevs < MAX_DEVS; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/video%d", i);
        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;
        struct v4l2_capability cap;
        memset(&cap, 0, sizeof(cap));
        int ok = ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0;
        close(fd);
        if (!ok) continue;
        if (!(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE)) continue;
        snprintf(g_devs[g_ndevs], sizeof(g_devs[0]), "%s", path);
        snprintf(g_names[g_ndevs], sizeof(g_names[0]), "%s", (const char *)cap.card);
        g_ndevs++;
    }
}

static size_t write_ppm(const unsigned char *yuyv, int w, int h, size_t bpl,
                        const char *path)
{
    if (w & 1) w--;
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    size_t px = 0;
    for (int y = 0; y < h; y++) {
        const unsigned char *row = yuyv + (size_t)y * bpl;
        for (int x = 0; x < w; x += 2) {
            int y0 = row[x * 2], u = row[x * 2 + 1];
            int y1 = row[x * 2 + 2], v = row[x * 2 + 3];
            for (int k = 0; k < 2; k++) {
                int yy = k ? y1 : y0;
                int c = yy - 16, d = u - 128, e = v - 128;
                int r = (298 * c + 409 * e + 128) >> 8;
                int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
                int b = (298 * c + 516 * d + 128) >> 8;
                unsigned char rgb[3] = {
                    (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : r),
                    (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : g),
                    (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : b)
                };
                fwrite(rgb, 1, 3, f);
                px++;
            }
        }
    }
    fclose(f);
    return px;
}

static int snap(void)
{
    if (g_ndevs == 0) { snprintf(g_status, sizeof(g_status), "没有可用摄像头"); return -1; }
    int fd = open(g_devs[g_sel], O_RDWR | O_NONBLOCK);
    if (fd < 0) { snprintf(g_status, sizeof(g_status), "打不开 %s", g_devs[g_sel]); return -1; }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = 640;
    fmt.fmt.pix.height = 480;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(fd, VIDIOC_S_FMT, &fmt) != 0) {
        snprintf(g_status, sizeof(g_status), "设备不支持 YUYV 640x480");
        close(fd);
        return -1;
    }
    if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV ||
        fmt.fmt.pix.width < 2 || fmt.fmt.pix.height < 1) {
        snprintf(g_status, sizeof(g_status), "设备返回了不支持的像素格式");
        close(fd);
        return -1;
    }
    int w = (int)fmt.fmt.pix.width & ~1;
    int h = (int)fmt.fmt.pix.height;
    size_t bpl = fmt.fmt.pix.bytesperline ? fmt.fmt.pix.bytesperline : (size_t)w * 2;
    if (bpl < (size_t)w * 2) bpl = (size_t)w * 2;

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 2;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &req) != 0 || req.count < 1) {
        snprintf(g_status, sizeof(g_status), "无法申请采集缓冲");
        close(fd);
        return -1;
    }

    void *buf[4] = { 0 };
    size_t blen[4] = { 0 };
    unsigned mapped = req.count > 4 ? 4 : req.count;
    for (unsigned i = 0; i < mapped; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &b) != 0) continue;
        buf[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
        if (buf[i] == MAP_FAILED) { buf[i] = NULL; continue; }
        blen[i] = b.length;
        ioctl(fd, VIDIOC_QBUF, &b);
    }
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) {
        snprintf(g_status, sizeof(g_status), "无法开始采集");
        for (unsigned i = 0; i < mapped; i++) if (buf[i]) munmap(buf[i], blen[i]);
        close(fd);
        return -1;
    }

    struct v4l2_buffer b;
    memset(&b, 0, sizeof(b));
    b.type = type;
    b.memory = V4L2_MEMORY_MMAP;
    int got = -1;
    for (int tries = 0; tries < 60; tries++) {
        if (ioctl(fd, VIDIOC_DQBUF, &b) == 0) { got = (int)b.index; break; }
        usleep(50000);
    }
    ioctl(fd, VIDIOC_STREAMOFF, &type);

    int rc = -1;
    if (got >= 0 && got < (int)mapped && buf[got] && blen[got] >= bpl * (size_t)h) {
        system("mkdir -p /data/home/Pictures");
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        char path[256];
        snprintf(path, sizeof(path),
                 "/data/home/Pictures/IMG_%04d%02d%02d_%02d%02d%02d.ppm",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec);
        size_t px = write_ppm(buf[got], w, h, bpl, path);
        if (px) {
            snprintf(g_status, sizeof(g_status), "已保存 %dx%d", w, h);
            snprintf(g_last, sizeof(g_last), "%s", path);
            rc = 0;
        } else {
            snprintf(g_status, sizeof(g_status), "写入照片失败");
        }
    } else {
        snprintf(g_status, sizeof(g_status), "没有取到画面");
    }

    for (unsigned i = 0; i < mapped; i++) if (buf[i]) munmap(buf[i], blen[i]);
    close(fd);
    return rc;
}

static void draw(napp_t *a)
{
    int pad = napp_dp(a, 16);
    napp_title(a, "相机");
    int y = napp_dp(a, 56);
    if (g_ndevs == 0) {
        gfx_text_center_px(&a->g, a->W / 2, y + napp_dp(a, 30), "未检测到摄像头",
                           0x8AA79A, napp_dp(a, 15));
    }
    int rh = napp_dp(a, 52);
    for (int i = 0; i < g_ndevs; i++) {
        int ry = y + i * (rh + napp_dp(a, 4));
        napp_card(a, pad, ry, a->W - pad * 2, rh,
                  i == g_sel ? 0xE8F5E9 : 0xFFFFFF);
        gfx_text_fit_px(&a->g, pad + napp_dp(a, 12), ry + rh / 2 - napp_dp(a, 8),
                        a->W - pad * 2 - napp_dp(a, 24),
                        g_names[i][0] ? g_names[i] : g_devs[i],
                        0x17301F, napp_dp(a, 14));
        if (napp_hit(a, pad, ry, a->W - pad * 2, rh)) g_sel = i;
    }
    int cy = a->H - napp_dp(a, 150);
    gfx_text_center_px(&a->g, a->W / 2, cy, g_status, 0x55705F, napp_dp(a, 14));
    if (g_last[0])
        gfx_text_fit_px(&a->g, pad, cy + napp_dp(a, 24), a->W - pad * 2,
                        g_last, 0x8AA79A, napp_dp(a, 11));
    int bw = a->W / 2;
    napp_button(a, a->W / 2 - bw / 2, a->H - napp_dp(a, 100), bw,
                napp_dp(a, 52), "拍照", 0x4CAF50, 0xFFFFFF, napp_dp(a, 18));
    if (napp_hit(a, a->W / 2 - bw / 2, a->H - napp_dp(a, 100), bw, napp_dp(a, 52)))
        snap();
}

int main(int argc, char **argv)
{
    napp_t a;
    if (napp_open(&a, argc, argv, "相机") != 0) return 1;
    scan_devices();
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
