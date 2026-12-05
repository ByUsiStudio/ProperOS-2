/* ProperOS 25.0.0 Mobile · ProLoader 解锁工具
 *
 * 作用：在已安装的 ProperOS 上向官方注册服务器申请/校验 ProLoader 解锁
 * 密钥，校验通过后把解锁状态写进 ESP 的 /proloader/unlock。
 *
 * 两种交互：
 *   - 图形模式：复用 gfx/ui/input 的软件渲染与软键盘，Wayland 会话里是
 *     一个窗口，没有桌面时直接驱动 framebuffer。
 *   - 终端模式：图形栈不可用或显式 --no-gui 时从 stdin 读密钥。
 *
 * HTTPS 交给 curl 子进程完成，本程序只负责组表单、读管道与解析少量
 * JSON 字段，不自己实现 TLS。
 *
 * 开发者：ByUsi Studio · 北啊呢
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "../common/properos.h"
#include "../common/sha256.h"
#include "../gfx/gfx.h"
#include "../gfx/input.h"
#include "../gfx/ui.h"

#if defined(PROPEROS_WAYLAND) && PROPEROS_WAYLAND
#include "../gfx/wl.h"
#define PROLOADER_HAVE_WAYLAND 1
#else
#define PROLOADER_HAVE_WAYLAND 0
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* 信号处理：GUI 主循环与终端 fgets 都靠它尽快收尾 */
static volatile sig_atomic_t g_sig;
static int g_echo_off;
static struct termios g_tty_old;

#define ESP_DIR         "/boot/efi"
#define ESP_UNLOCK      ESP_DIR "/proloader/unlock"
#define UNLOCK_CONF     "/etc/properos/unlock.conf"
#define DEFAULT_SERVER  "https://yunserverapi.520world.top"
#define VERIFY_PATH     "/api/v1/unlock/verify"

/* 与系统绿色主题一致（Material Green 700/50/200） */
#define GC_PRIMARY   0x2E7D32u
#define GC_PRIMARY_D 0x1B5E20u
#define GC_BG        0xE8F5E9u
#define GC_LINE      0xA5D6A7u
#define GC_LIGHT     0xF3FAF4u
#define GC_FIELD     0xF6FBF7u
#define GC_MUTED     0x81C784u

#define GUI_NO_DISPLAY (-100)

enum {
    PAGE_READY = 0,     /* 已解锁 */
    PAGE_INPUT,         /* 输入密钥 + 设置回锁密码 */
    PAGE_VERIFY,        /* 等待服务器 */
    PAGE_SUCCESS,       /* 成功，2 秒后退出 */
    PAGE_RELOCK,        /* 输入回锁密码 */
};

typedef struct {
    int unlocked;
    int tampered;               /* 记录存在但签名/设备码不匹配 */
    char epoch[48];
    char device[32];
    char key_id[128];
    char user[128];
    char relock_salt[24];
    char relock_hash[80];
} unlock_state_t;

typedef struct {
    int ok;
    char key_id[128];
    char user[128];
    char error[512];
    char code[64];
} verify_result_t;

/* ---------------- 小型工具 ---------------- */

static void setstr(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void fmt_epoch(const char *epoch, char *out, size_t cap)
{
    if (!epoch || !*epoch) { setstr(out, cap, "-"); return; }
    errno = 0;
    char *end = NULL;
    long long v = strtoll(epoch, &end, 10);
    if (errno != 0 || end == epoch || v <= 0) { setstr(out, cap, "-"); return; }
    time_t t = (time_t)v;
    struct tm tm;
    if (!localtime_r(&t, &tm)) { setstr(out, cap, "-"); return; }
    if (strftime(out, cap, "%Y-%m-%d %H:%M:%S", &tm) == 0) setstr(out, cap, "-");
}

/* 把服务器返回值压成一行可显示的文本（去掉控制字符、折叠空白）。 */
static void sanitize_snippet(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    size_t n = 0;
    int last_space = 0;
    if (!in) in = "";
    while (*in) {
        unsigned char c = (unsigned char)*in++;
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!last_space && n > 0 && n + 1 < cap) {
                out[n++] = ' ';
                last_space = 1;
            }
            continue;
        }
        if (c < 0x20 || c == 0x7f) continue;
        if (n + 1 >= cap) break;
        out[n++] = (char)c;
        last_space = 0;
    }
    out[n] = '\0';
    char *t = trim(out);
    if (t != out) memmove(out, t, strlen(t) + 1);
}

/* 写进 key=value 文件的值：不允许换行，避免破坏行格式。 */
static void sanitize_value(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    size_t n = 0;
    if (!in) in = "";
    while (*in) {
        unsigned char c = (unsigned char)*in++;
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (c < 0x20 || c == 0x7f) continue;
        if (n + 1 >= cap) break;
        out[n++] = (char)c;
    }
    out[n] = '\0';
    char *t = trim(out);
    if (t != out) memmove(out, t, strlen(t) + 1);
}

/* ---------------- 设备码 ---------------- */

/* 固件里编译进 ProLoader 解锁记录的校验盐。它只用于防止「手工 touch
 * 一个 unlock 文件」这类伪造，不是硬件信任根；真正不可伪造需要
 * RPMB / eFuse 里的密钥，见更新清单第 5 条。 */
#define UNLOCK_PEPPER "properos-unlock-record-v1:9f2c7a41d8b6e053"

static void hwid_string(char *out, size_t cap)
{
    if (properos_hwid(out, cap) < 0) setstr(out, cap, "properos-unknown-hwid");
}

/* 设备码 = SHA-256(硬件唯一标识) 前 16 位十六进制。
 * 硬件标识优先 SoC/DT 序列号，machine-id 只作兜底——后者位于 /data，
 * 数据分区被重建时就会变，正是「设备码每次重启都变」的根因。 */
static void device_id(char out[32])
{
    char hw[256];
    hwid_string(hw, sizeof(hw));

    sha256_ctx ctx;
    uint8_t digest[32];
    char hex[65];
    char raw16[17];

    sha256_init(&ctx);
    sha256_update(&ctx, hw, strlen(hw));
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);

    for (int i = 0; i < 16; i++) raw16[i] = (char)toupper((unsigned char)hex[i]);
    raw16[16] = '\0';
    snprintf(out, 32, "%.4s-%.4s-%.4s-%.4s", raw16, raw16 + 4, raw16 + 8, raw16 + 12);
}

/* HMAC-SHA256：解锁记录用设备码绑定的密钥签名，手动复制的文件在别的
 * 设备上过不了校验，也不会因为 ESP 可写就等价于「已解锁」。 */
static void hmac_sha256(const uint8_t *key, size_t klen,
                        const char *msg, size_t mlen, char out[65])
{
    uint8_t k[64];
    memset(k, 0, sizeof(k));
    if (klen > 64) {
        sha256_ctx c;
        sha256_init(&c);
        sha256_update(&c, key, klen);
        sha256_final(&c, k);
    } else if (klen) {
        memcpy(k, key, klen);
    }

    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = (uint8_t)(k[i] ^ 0x36);
        opad[i] = (uint8_t)(k[i] ^ 0x5c);
    }

    uint8_t inner[32];
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, ipad, sizeof(ipad));
    sha256_update(&c, msg, mlen);
    sha256_final(&c, inner);

    uint8_t outer[32];
    sha256_init(&c);
    sha256_update(&c, opad, sizeof(opad));
    sha256_update(&c, inner, sizeof(inner));
    sha256_final(&c, outer);
    sha256_hex(outer, out);
}

static void unlock_mac_key(const char *device, uint8_t key[32])
{
    char seed[256];
    snprintf(seed, sizeof(seed), "%s|%s", UNLOCK_PEPPER, device);
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, seed, strlen(seed));
    sha256_final(&c, key);
}

/* 解锁记录的规范化正文：写与校验必须逐字节一致。
 * 版本串变化即让旧记录失效（升级时会被要求重新解锁）。 */
static void unlock_record_body(const char *epoch, const char *device,
                               const char *key_id, const char *user,
                               const char *salt, const char *hash,
                               char *out, size_t cap)
{
    snprintf(out, cap,
             "unlocked=1\nepoch=%s\ndevice=%s\nkey_id=%s\nuser=%s\n"
             "relock_salt=%s\nrelock_hash=%s\n",
             epoch ? epoch : "", device ? device : "", key_id ? key_id : "",
             user ? user : "", salt ? salt : "", hash ? hash : "");
}

static int relock_pwd_valid(const char *pwd)
{
    if (!pwd || strlen(pwd) != 6) return 0;
    for (const char *p = pwd; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

static void relock_hash(const char *salt, const char *pwd, char out[65])
{
    char buf[128];
    snprintf(buf, sizeof(buf), "%s|%s", salt ? salt : "", pwd ? pwd : "");
    sha256_ctx c;
    uint8_t d[32];
    sha256_init(&c);
    sha256_update(&c, buf, strlen(buf));
    sha256_final(&c, d);
    sha256_hex(d, out);
}

static void random_hex(char *out, size_t nbytes)
{
    unsigned char raw[32];
    if (nbytes > sizeof(raw)) nbytes = sizeof(raw);
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    if (fd >= 0) {
        while (got < nbytes) {
            ssize_t r = read(fd, raw + got, nbytes - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        close(fd);
    }
    if (got < nbytes) {
        /* 极端情况下退化到时间，只影响盐的唯一性，不影响校验逻辑 */
        for (size_t i = got; i < nbytes; i++) raw[i] = (unsigned char)(time(NULL) ^ (i * 131u));
    }
    for (size_t i = 0; i < nbytes; i++) sprintf(out + i * 2, "%02x", raw[i]);
    out[nbytes * 2] = '\0';
}

/* ---------------- 服务器地址 ---------------- */

static void resolve_server(const char *cli, char *out, size_t cap)
{
    out[0] = '\0';
    /* 安全要求：解锁服务器不能被进程环境变量改写（否则任意用户都能把
     * 校验引导到自己的服务器）。只接受显式 --server（root 命令）与
     * /etc/properos/unlock.conf 中的固定配置。 */
    if (cli && *cli) {
        setstr(out, cap, cli);
    } else {
        kvlist_t l;
        if (kv_load(&l, UNLOCK_CONF) == 0) {
            const char *v = kv_get(&l, "server", NULL);
            if (v && *v) setstr(out, cap, v);
            kv_free(&l);
        }
        if (!out[0]) setstr(out, cap, DEFAULT_SERVER);
    }

    char *t = trim(out);
    if (t != out) memmove(out, t, strlen(t) + 1);
    size_t n = strlen(out);
    while (n > 0 && out[n - 1] == '/') out[--n] = '\0';
}

static int build_verify_url(const char *server, char *out, size_t cap)
{
    size_t n = strlen(server);
    size_t p = strlen(VERIFY_PATH);
    if (n + p + 1 > cap) return -1;
    memcpy(out, server, n);
    memcpy(out + n, VERIFY_PATH, p + 1);
    return 0;
}

static int url_encode(const char *s, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    if (!s) s = "";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        int keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (keep) {
            if (n + 1 >= cap) return -1;
            out[n++] = (char)c;
        } else {
            if (n + 3 >= cap) return -1;
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 0x0f];
        }
    }
    out[n] = '\0';
    return 0;
}

static int json_escape(const char *s, char *out, size_t cap)
{
    static const char hex[] = "0123456789abcdef";
    size_t n = 0;
    if (!s) s = "";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            if (n + 2 >= cap) return -1;
            out[n++] = '\\';
            out[n++] = (char)c;
        } else if (c == '\n') {
            if (n + 2 >= cap) return -1;
            out[n++] = '\\'; out[n++] = 'n';
        } else if (c == '\r') {
            if (n + 2 >= cap) return -1;
            out[n++] = '\\'; out[n++] = 'r';
        } else if (c == '\t') {
            if (n + 2 >= cap) return -1;
            out[n++] = '\\'; out[n++] = 't';
        } else if (c < 0x20) {
            if (n + 6 >= cap) return -1;
            out[n++] = '\\'; out[n++] = 'u'; out[n++] = '0'; out[n++] = '0';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 0x0f];
        } else {
            if (n + 1 >= cap) return -1;
            out[n++] = (char)c;
        }
    }
    out[n] = '\0';
    return 0;
}

static int build_form_body(const char *device, const char *key, char *out, size_t cap)
{
    char ed[256];
    char ek[1200];
    if (url_encode(device, ed, sizeof(ed)) < 0) return -1;
    if (url_encode(key, ek, sizeof(ek)) < 0) return -1;
    size_t n = strlen(ed);
    size_t k = strlen(ek);
    size_t need = 10 + n + 5 + k + 1;
    if (need > cap) return -1;
    char *p = out;
    memcpy(p, "device_id=", 10); p += 10;
    memcpy(p, ed, n); p += n;
    memcpy(p, "&key=", 5); p += 5;
    memcpy(p, ek, k); p += k;
    *p = '\0';
    return 0;
}

static int build_json_body(const char *device, const char *key, char *out, size_t cap)
{
    char ed[256];
    char ek[1200];
    if (json_escape(device, ed, sizeof(ed)) < 0) return -1;
    if (json_escape(key, ek, sizeof(ek)) < 0) return -1;
    size_t n = strlen(ed);
    size_t k = strlen(ek);
    size_t need = 14 + n + 9 + k + 3;
    if (need > cap) return -1;
    char *p = out;
    memcpy(p, "{\"device_id\":\"", 14); p += 14;
    memcpy(p, ed, n); p += n;
    memcpy(p, "\",\"key\":\"", 9); p += 9;
    memcpy(p, ek, k); p += k;
    memcpy(p, "\"}", 3);
    return 0;
}

/* ---------------- 极简 JSON 字段读取 ----------------
 * 不引入 jspk/json.c：只需要顶层（或嵌套对象里）的 ok / error /
 * message / key_id / user / username / unlock_id 几个标量。
 */

static int json_skip_ws_c(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static const char *json_skip_ws(const char *p)
{
    while (p && *p && json_skip_ws_c(*p)) p++;
    return p;
}

static int json_hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

static const char *json_parse_string(const char *p, char *out, size_t cap, size_t *full_out)
{
    size_t n = 0;
    size_t full = 0;
    if (*p == '"') p++;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\' && *p) {
            c = (unsigned char)*p++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                uint32_t cp = 0;
                int ok = 1;
                for (int i = 0; i < 4; i++) {
                    int h = json_hexval((unsigned char)*p);
                    if (h < 0) { ok = 0; break; }
                    cp = (cp << 4) | (uint32_t)h;
                    p++;
                }
                if (!ok) cp = '?';
                if (cp >= 0xd800 && cp <= 0xdfff) cp = '?';   /* 不做代理对 */
                char tmp[4];
                size_t k = utf8_encode(cp, tmp);
                for (size_t i = 0; i < k; i++) {
                    if (n + 1 < cap) out[n++] = tmp[i];
                    full++;
                }
                continue;
            }
            default:
                break;
            }
        }
        if (n + 1 < cap) out[n++] = (char)c;
        full++;
    }
    if (*p == '"') p++;
    if (cap) out[n] = '\0';
    if (full_out) *full_out = full;
    return p;
}

/* 找到 "key" 后面的值起点；会跳过字符串内容，避免把值里的文字当键。 */
static const char *json_find_key(const char *json, const char *key)
{
    if (!json) return NULL;
    const char *p = json;
    while (*p) {
        if (*p == '"') {
            char name[128];
            size_t full = 0;
            const char *after = json_parse_string(p, name, sizeof(name), &full);
            const char *q = json_skip_ws(after);
            if (*q == ':') {
                if (full == strlen(key) && strlen(name) == full && !strcmp(name, key))
                    return json_skip_ws(q + 1);
                p = q + 1;
            } else {
                p = after;
            }
        } else {
            p++;
        }
    }
    return NULL;
}

static int json_field_string(const char *json, const char *key, char *out, size_t cap)
{
    const char *v = json_find_key(json, key);
    if (!v) return 0;
    v = json_skip_ws(v);
    if (*v != '"') return 0;
    json_parse_string(v, out, cap, NULL);
    return 1;
}

/* 数字或字符串都收：兼容仓库服务端返回的 "unlock_id": 7。 */
static int json_field_scalar(const char *json, const char *key, char *out, size_t cap)
{
    const char *v = json_find_key(json, key);
    if (!v) return 0;
    v = json_skip_ws(v);
    if (*v == '"') { json_parse_string(v, out, cap, NULL); return 1; }
    size_t n = 0;
    while (*v && *v != ',' && *v != '}' && *v != ']' && *v != '\n' && *v != '\r') {
        if (!json_skip_ws_c(*v)) {
            if (n + 1 < cap) out[n++] = *v;
        }
        v++;
    }
    out[n] = '\0';
    return n > 0;
}

static int json_ok(const char *json)
{
    const char *v = json_find_key(json, "ok");
    if (!v) return 0;
    v = json_skip_ws(v);
    if (!strncmp(v, "true", 4)) {
        unsigned char c = (unsigned char)v[4];
        return c == '\0' || c == ',' || c == '}' || c == ']' || json_skip_ws_c((char)c);
    }
    if (*v == '1') return 1;
    return 0;
}

static const char *map_error_code(const char *code)
{
    static const struct { const char *code; const char *msg; } map[] = {
        { "invalid_device_id",  "设备码不合法" },
        { "invalid_key_format", "密钥格式不正确，应为 PR-XXXX-XXXX-XXXX-XXXX" },
        { "key_not_found",      "解锁密钥不存在" },
        { "key_revoked",        "解锁密钥已被吊销" },
        { "key_already_used",   "解锁密钥已被使用" },
        { "key_expired",        "解锁密钥已过期" },
        { "device_mismatch",    "密钥与本机设备码不匹配" },
        { "too_many_attempts",  "尝试次数过多，请稍后再试" },
        { "empty_body",         "服务器没有收到请求内容" },
        { "invalid_json",       "服务器不接受当前请求格式" },
    };
    for (size_t i = 0; i < ARRAY_LEN(map); i++)
        if (!strcmp(code, map[i].code)) return map[i].msg;
    return NULL;
}

static void verify_interpret(const char *resp, int curl_code, verify_result_t *r)
{
    memset(r, 0, sizeof(*r));
    r->ok = resp && json_ok(resp);
    if (r->ok) {
        if (!json_field_string(resp, "key_id", r->key_id, sizeof(r->key_id)))
            json_field_scalar(resp, "unlock_id", r->key_id, sizeof(r->key_id));
        if (!json_field_string(resp, "user", r->user, sizeof(r->user)))
            json_field_string(resp, "username", r->user, sizeof(r->user));
        return;
    }

    char msg[512] = {0};
    char err[512] = {0};
    json_field_string(resp, "message", msg, sizeof(msg));
    if (json_field_string(resp, "error", err, sizeof(err)))
        setstr(r->code, sizeof(r->code), err);

    if (msg[0]) {
        setstr(r->error, sizeof(r->error), msg);
    } else if (err[0]) {
        const char *mapped = map_error_code(err);
        setstr(r->error, sizeof(r->error), mapped ? mapped : err);
    }

    if (!r->error[0]) {
        if (curl_code != 0) {
            snprintf(r->error, sizeof(r->error),
                     "无法连接解锁服务器（网络错误 %d），请检查网络后重试。", curl_code);
        } else if (resp && resp[0] && resp[0] != '<') {
            char snip[180];
            sanitize_snippet(resp, snip, sizeof(snip));
            snprintf(r->error, sizeof(r->error), "服务器未返回成功结果：%s", snip);
        } else if (resp && resp[0] == '<') {
            setstr(r->error, sizeof(r->error),
                   "服务器返回了网页而不是接口响应，请检查 --server 地址。");
        } else {
            setstr(r->error, sizeof(r->error), "解锁密钥无效或已过期，请重试。");
        }
    }
}

/* 仓库里的 system/server/app.py 读取 JSON，而任务要求的客户端协议是表单。
 * 表单永远是首选；只有服务端明确抱怨请求体格式时才用 JSON 重试一次。 */
static int is_body_format_error(const verify_result_t *r)
{
    return !strcmp(r->code, "invalid_json") ||
           !strcmp(r->code, "empty_body") ||
           !strcmp(r->code, "unsupported_media_type") ||
           !strcmp(r->code, "invalid_form");
}

/* ---------------- curl 子进程 ---------------- */

typedef struct {
    pid_t pid;
    int fd;
    int active;
    int exit_code;
    int64_t start_ms;
    int truncated;
    char *buf;
    size_t len;
    size_t cap;
} vjob_t;

static void vjob_cancel(vjob_t *j);

static void vjob_init(vjob_t *j)
{
    memset(j, 0, sizeof(*j));
    j->fd = -1;
    j->cap = 16384;
    j->buf = xmalloc(j->cap);
    j->buf[0] = '\0';
}

static void vjob_free(vjob_t *j)
{
    if (j->active) {
        kill(j->pid, SIGKILL);
        waitpid(j->pid, NULL, 0);
        j->active = 0;
    }
    if (j->fd >= 0) { close(j->fd); j->fd = -1; }
    free(j->buf);
    j->buf = NULL;
    j->cap = 0;
    j->len = 0;
}

static int vjob_start(vjob_t *j, const char *url, const char *body, int as_json,
                      char *emsg, size_t ecap)
{
    if (!j || !j->buf) { setstr(emsg, ecap, "内部错误：校验任务未初始化"); return -1; }

    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) {
        snprintf(emsg, ecap, "创建管道失败：%s", strerror(errno));
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        snprintf(emsg, ecap, "启动校验进程失败：%s", strerror(errno));
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }

    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0 || dup2(pfd[1], STDERR_FILENO) < 0)
            _exit(127);
        if (pfd[1] > STDERR_FILENO) close(pfd[1]);

        char *argv[24];
        int n = 0;
        argv[n++] = (char *)"curl";
        argv[n++] = (char *)"-sS";
        argv[n++] = (char *)"--connect-timeout";
        argv[n++] = (char *)"8";
        argv[n++] = (char *)"-m";
        argv[n++] = (char *)"20";
        /* 内置 CA 包优先：设备上若 /etc/ssl/certs 未生成（首启/精简镜像），
         * 仍能用发行版自带的证书包完成 HTTPS 校验。 */
        static const char *const ca_candidates[] = {
            "/etc/ssl/certs/ca-certificates.crt",
            "/usr/lib/properos/ssl/ca-certificates.crt",
        };
        for (size_t i = 0; i < ARRAY_LEN(ca_candidates); i++) {
            if (file_exists(ca_candidates[i])) {
                argv[n++] = (char *)"--cacert";
                argv[n++] = (char *)ca_candidates[i];
                break;
            }
        }
        argv[n++] = (char *)"-X";
        argv[n++] = (char *)"POST";
        argv[n++] = (char *)"-H";
        argv[n++] = as_json ? (char *)"Content-Type: application/json"
                            : (char *)"Content-Type: application/x-www-form-urlencoded";
        argv[n++] = (char *)"--data-raw";
        argv[n++] = (char *)body;
        argv[n++] = (char *)url;
        argv[n] = NULL;

        execvp("curl", argv);
        _exit(127);
    }

    close(pfd[1]);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    if (j->active) vjob_cancel(j);
    j->pid = pid;
    j->fd = pfd[0];
    j->active = 1;
    j->exit_code = 0;
    j->start_ms = mono_ms();
    j->len = 0;
    j->truncated = 0;
    if (j->buf) j->buf[0] = '\0';
    return 0;
}

static void vjob_drain(vjob_t *j)
{
    char scratch[1024];
    for (;;) {
        char *dst;
        size_t want;
        if (j->len + 1 < j->cap) {
            dst = j->buf + j->len;
            want = j->cap - j->len - 1;
        } else {
            dst = scratch;
            want = sizeof(scratch);
            j->truncated = 1;
        }
        ssize_t r = read(j->fd, dst, want);
        if (r > 0) {
            if (dst != scratch) {
                j->len += (size_t)r;
                j->buf[j->len] = '\0';
            }
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        break;
    }
}

/* 返回 1 表示进程已结束（code 带回退出码），0 表示仍在跑。 */
static int vjob_poll(vjob_t *j, int *code)
{
    if (!j || !j->active) return 1;

    vjob_drain(j);

    int st = 0;
    pid_t r = waitpid(j->pid, &st, WNOHANG);
    if (r == j->pid) {
        vjob_drain(j);
        if (j->fd >= 0) { close(j->fd); j->fd = -1; }
        j->active = 0;
        if (WIFEXITED(st)) j->exit_code = WEXITSTATUS(st);
        else if (WIFSIGNALED(st)) j->exit_code = -WTERMSIG(st);
        else j->exit_code = -1;
        if (code) *code = j->exit_code;
        return 1;
    }
    if (r < 0 && errno == ECHILD) {
        if (j->fd >= 0) { close(j->fd); j->fd = -1; }
        j->active = 0;
        j->exit_code = -1;
        if (code) *code = j->exit_code;
        return 1;
    }

    /* curl -m 20 只是兜底，父进程再加一道墙，防止子进程僵死 */
    if (mono_ms() - j->start_ms > 30000) {
        kill(j->pid, SIGKILL);
        waitpid(j->pid, NULL, 0);
        vjob_drain(j);
        if (j->fd >= 0) { close(j->fd); j->fd = -1; }
        j->active = 0;
        j->exit_code = -2;
        if (code) *code = -2;
        return 1;
    }
    return 0;
}

static void vjob_cancel(vjob_t *j)
{
    if (!j || !j->active) return;
    kill(j->pid, SIGKILL);
    waitpid(j->pid, NULL, 0);
    vjob_drain(j);
    if (j->fd >= 0) { close(j->fd); j->fd = -1; }
    j->active = 0;
}

/* 终端模式用：阻塞直到完成（内部仍会检查 Ctrl-C）。 */
static int vjob_wait(vjob_t *j, int *code, char *emsg, size_t ecap)
{
    while (!vjob_poll(j, code)) {
        if (g_sig) {
            vjob_cancel(j);
            setstr(emsg, ecap, "已取消");
            return -1;
        }
        sleep_ms(30);
    }
    return 0;
}

static int verify_sync(const char *url, const char *device, const char *key, int as_json,
                       char *resp, size_t rcap, int *curl_code, char *emsg, size_t ecap)
{
    char body[2048];
    int rc = as_json ? build_json_body(device, key, body, sizeof(body))
                     : build_form_body(device, key, body, sizeof(body));
    if (rc < 0) { setstr(emsg, ecap, "请求参数过长"); return -1; }

    vjob_t j;
    vjob_init(&j);
    if (vjob_start(&j, url, body, as_json, emsg, ecap) < 0) {
        vjob_free(&j);
        return -1;
    }
    rc = vjob_wait(&j, curl_code, emsg, ecap);
    if (rc == 0) setstr(resp, rcap, j.buf);
    vjob_free(&j);
    return rc;
}

/* ---------------- ESP 挂载与解锁状态 ---------------- */

static int g_esp_by_us;
static int g_esp_atexit;

static void on_signal(int sig)
{
    g_sig = sig;
    if (g_echo_off) {
        tcsetattr(STDIN_FILENO, TCSANOW, &g_tty_old);
        g_echo_off = 0;
    }
}

static void esp_cleanup(void)
{
    if (g_esp_by_us) {
        umount2(ESP_DIR, MNT_DETACH);
        g_esp_by_us = 0;
    }
}

static int esp_is_mounted(void)
{
    return is_mountpoint(ESP_DIR);
}

static int esp_mount(int readonly, char *emsg, size_t ecap)
{
    if (esp_is_mounted()) return 0;

    if (mkdir_p(ESP_DIR, 0755) < 0 && errno != EEXIST) {
        snprintf(emsg, ecap, "创建 %s 失败：%s", ESP_DIR, strerror(errno));
        return -1;
    }

    /* 与 properos-bootctl 的候选盘顺序保持一致，额外保留 BY-PARTLABEL 优先。 */
    static const char *cand[] = {
        "/dev/disk/by-partlabel/properos-esp",
        "/dev/vda1", "/dev/sda1", "/dev/mmcblk0p1",
        "/dev/nvme0n1p1", "/dev/vdb1",
        "/dev/sdb1", "/dev/mmcblk1p1", "/dev/nvme1n1p1",
    };

    int tried = 0;
    int last_errno = 0;
    const char *last_dev = NULL;

    for (size_t i = 0; i < ARRAY_LEN(cand); i++) {
        if (access(cand[i], F_OK) != 0) continue;   /* 避免 mount 打内核日志 */
        tried++;
        if (mount(cand[i], ESP_DIR, "vfat", readonly ? MS_RDONLY : 0, "utf8") == 0) {
            g_esp_by_us = 1;
            if (!g_esp_atexit) {
                atexit(esp_cleanup);
                g_esp_atexit = 1;
            }
            return 0;
        }
        last_errno = errno;
        last_dev = cand[i];
    }

    if (tried == 0)
        snprintf(emsg, ecap, "未找到 ESP 分区（/dev/disk/by-partlabel/properos-esp 或常见盘符）");
    else
        snprintf(emsg, ecap, "挂载 ESP 失败：%s（设备 %s）",
                 strerror(last_errno), last_dev ? last_dev : "?");
    return -1;
}

static int esp_remount_rw(void)
{
    if (!esp_is_mounted()) return -1;
    if (mount(NULL, ESP_DIR, NULL, MS_REMOUNT, NULL) == 0) return 0;
    if (mount("none", ESP_DIR, "vfat", MS_REMOUNT, "utf8") == 0) return 0;
    return -1;
}

static int esp_ensure_dir(const char *dir, char *emsg, size_t ecap)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        if (mkdir_p(dir, 0755) == 0) return 0;
        int e = errno;
        if (e == EEXIST) return 0;
        if (attempt == 0 && e == EROFS && esp_remount_rw() == 0) continue;
        snprintf(emsg, ecap, "创建目录 %s 失败：%s", dir, strerror(e));
        return -1;
    }
    setstr(emsg, ecap, "创建 ESP 目录失败");
    return -1;
}

/* 0600、fsync、rename；失败时保留真实 errno。 */
static int path_write_secure(const char *path, const char *data, size_t len)
{
    char tmp[PATH_MAX_LEN];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) { errno = ENAMETOOLONG; return -1; }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;

    int saved = 0;
    /* vfat 对 chmod 的支持因内核挂载选项而异，失败不算写失败；
     * open(..., 0600) 已经给出了目标权限。 */
    (void)fchmod(fd, 0600);

    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            saved = errno;
            goto fail;
        }
        off += (size_t)w;
    }
    if (fsync(fd) < 0) { saved = errno; goto fail; }
    if (close(fd) < 0) { saved = errno; fd = -1; goto fail; }
    fd = -1;

    if (rename(tmp, path) < 0) { saved = errno; goto fail; }
    chmod(path, 0600);

    char dir[PATH_MAX_LEN];
    setstr(dir, sizeof(dir), path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        if (slash == dir) slash[1] = '\0';
        else *slash = '\0';
        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) { fsync(dfd); close(dfd); }
    }
    return 0;

fail:
    if (fd >= 0) close(fd);
    unlink(tmp);
    if (saved) errno = saved;
    return -1;
}

/* 只读查看解锁记录；记录必须通过 MAC + 本机设备码校验才算已解锁。
 * ESP 是可写分区，手工放一个 unlock 文件不能冒充解锁。 */
static int unlock_state_read(unlock_state_t *st, int *access_ok,
                             char *emsg, size_t ecap)
{
    memset(st, 0, sizeof(*st));
    if (access_ok) *access_ok = 0;

    if (esp_mount(1, emsg, ecap) < 0) return -1;
    if (access_ok) *access_ok = 1;

    if (!file_exists(ESP_UNLOCK)) return 0;

    kvlist_t l;
    if (kv_load(&l, ESP_UNLOCK) < 0) {
        st->tampered = 1;
        return 0;
    }

    st->unlocked = parse_bool(kv_get(&l, "unlocked", "1"), 1);
    setstr(st->epoch, sizeof(st->epoch), kv_get(&l, "epoch", ""));
    setstr(st->device, sizeof(st->device), kv_get(&l, "device", ""));
    setstr(st->key_id, sizeof(st->key_id), kv_get(&l, "key_id", ""));
    setstr(st->user, sizeof(st->user), kv_get(&l, "user", ""));
    setstr(st->relock_salt, sizeof(st->relock_salt), kv_get(&l, "relock_salt", ""));
    setstr(st->relock_hash, sizeof(st->relock_hash), kv_get(&l, "relock_hash", ""));

    char rec_mac[80];
    setstr(rec_mac, sizeof(rec_mac), kv_get(&l, "mac", ""));
    kv_free(&l);

    if (!st->unlocked) return 0;

    char dev[32];
    device_id(dev);
    if (strcmp(st->device, dev)) {
        st->unlocked = 0;
        st->tampered = 1;
        return 0;
    }

    char body[1024];
    unlock_record_body(st->epoch, st->device, st->key_id, st->user,
                       st->relock_salt, st->relock_hash, body, sizeof(body));
    uint8_t key[32];
    char mac[65];
    unlock_mac_key(dev, key);
    hmac_sha256(key, sizeof(key), body, strlen(body), mac);

    if (!rec_mac[0] || strcasecmp(rec_mac, mac)) {
        st->unlocked = 0;
        st->tampered = 1;
    }
    return 0;
}

static int unlock_save(const char *device, const char *key_id, const char *user,
                       const char *relock_pwd, char *emsg, size_t ecap)
{
    if (!relock_pwd_valid(relock_pwd)) {
        setstr(emsg, ecap, "回锁密码必须是 6 位数字");
        return -1;
    }
    if (esp_mount(0, emsg, ecap) < 0) return -1;

    char dir[PATH_MAX_LEN];
    snprintf(dir, sizeof(dir), "%s/proloader", ESP_DIR);
    if (esp_ensure_dir(dir, emsg, ecap) < 0) return -1;

    char kid[160];
    char usr[160];
    sanitize_value(key_id, kid, sizeof(kid));
    sanitize_value(user, usr, sizeof(usr));

    char salt[24];
    char rh[65];
    random_hex(salt, 8);
    relock_hash(salt, relock_pwd, rh);

    char epoch[32];
    snprintf(epoch, sizeof(epoch), "%lld", (long long)time(NULL));

    char body[1024];
    unlock_record_body(epoch, device, kid, usr, salt, rh, body, sizeof(body));

    uint8_t key[32];
    char mac[65];
    unlock_mac_key(device, key);
    hmac_sha256(key, sizeof(key), body, strlen(body), mac);

    char content[1200];
    int n = snprintf(content, sizeof(content), "%smac=%s\n", body, mac);
    if (n < 0 || (size_t)n >= sizeof(content)) {
        setstr(emsg, ecap, "解锁状态内容过长");
        return -1;
    }

    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s", ESP_UNLOCK);

    for (int attempt = 0; attempt < 2; attempt++) {
        if (path_write_secure(path, content, (size_t)n) == 0) return 0;
        int e = errno;
        if (attempt == 0 && (e == EROFS || e == EACCES) && esp_remount_rw() == 0)
            continue;
        snprintf(emsg, ecap, "写入解锁状态失败：%s（%s）", path, strerror(e));
        return -1;
    }
    setstr(emsg, ecap, "写入解锁状态失败");
    return -1;
}

/* 回锁：删除 ESP 上的解锁记录，下次启动 ProLoader 即恢复锁定态。 */
static int unlock_clear(char *emsg, size_t ecap)
{
    if (esp_mount(0, emsg, ecap) < 0) return -1;

    for (int attempt = 0; attempt < 2; attempt++) {
        if (unlink(ESP_UNLOCK) == 0) {
            int dfd = open(ESP_DIR "/proloader", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (dfd >= 0) { fsync(dfd); close(dfd); }
            return 0;
        }
        if (errno == ENOENT) return 0;
        int e = errno;
        if (attempt == 0 && (e == EROFS || e == EACCES) && esp_remount_rw() == 0)
            continue;
        snprintf(emsg, ecap, "删除解锁状态失败：%s", strerror(e));
        return -1;
    }
    setstr(emsg, ecap, "删除解锁状态失败");
    return -1;
}

static int relock_verify(const unlock_state_t *st, const char *pwd)
{
    if (!st->unlocked || !st->relock_salt[0] || !st->relock_hash[0]) return 0;
    if (!relock_pwd_valid(pwd)) return 0;
    char h[65];
    relock_hash(st->relock_salt, pwd, h);
    return strcasecmp(h, st->relock_hash) == 0;
}

static void print_state_block(const unlock_state_t *st, const char *device)
{
    char tbuf[64];
    const char *dev = (st->device[0] ? st->device : device);
    fmt_epoch(st->epoch, tbuf, sizeof(tbuf));
    printf("  unlocked : %d\n", st->unlocked ? 1 : 0);
    printf("  device   : %s\n", dev && dev[0] ? dev : "-");
    if (st->tampered)
        printf("  warning  : 解锁记录未通过校验（设备码不匹配或已被手工篡改）\n");
    if (st->unlocked) {
        printf("  time     : %s\n", tbuf);
        printf("  user     : %s\n", st->user[0] ? st->user : "-");
        if (st->key_id[0]) printf("  key_id   : %s\n", st->key_id);
    }
}

/* ---------------- 终端交互 ---------------- */

static int read_secret(const char *prompt, char *buf, size_t cap)
{
    if (!buf || cap < 2) return 0;
    printf("%s", prompt);
    fflush(stdout);

    int tty = isatty(STDIN_FILENO);
    if (tty && tcgetattr(STDIN_FILENO, &g_tty_old) == 0) {
        struct termios no = g_tty_old;
        no.c_lflag &= ~(tcflag_t)ECHO;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &no) == 0) g_echo_off = 1;
    }

    char *got = fgets(buf, (int)cap, stdin);

    if (g_echo_off) {
        tcsetattr(STDIN_FILENO, TCSANOW, &g_tty_old);
        g_echo_off = 0;
    }
    if (tty) printf("\n");
    if (!got) return 0;

    /* 行太长时丢掉剩余部分，避免下一次读成第二把密钥 */
    if (!strchr(buf, '\n')) {
        int c;
        while ((c = getchar()) != '\n' && c != EOF) { /* drain */ }
    }

    char *t = trim(buf);
    if (t != buf) memmove(buf, t, strlen(t) + 1);
    return 1;
}

static int ask_yes_no(const char *prompt)
{
    printf("%s", prompt);
    fflush(stdout);
    char line[32];
    if (!fgets(line, sizeof(line), stdin)) return 0;
    char *t = trim(line);
    if (t != line) memmove(line, t, strlen(t) + 1);
    return line[0] == 'y' || line[0] == 'Y';
}

static int terminal_unlock(const char *url, const char *server,
                           const unlock_state_t *st, int was_unlocked)
{
    char device[32];
    device_id(device);

    if (was_unlocked) {
        printf("ProLoader 已解锁\n");
        print_state_block(st, device);
        printf("  服务器   : %s\n", server);
        if (isatty(STDIN_FILENO)) {
            if (!ask_yes_no("是否重新解锁？[y/N] ")) {
                printf("已退出。\n");
                return 0;
            }
        }
    } else {
        printf("ProLoader 解锁\n");
        printf("  设备码   : %s\n", device);
        printf("  服务器   : %s\n", server);
    }

    for (;;) {
        if (g_sig) return 128 + (int)g_sig;

        char key[256];
        if (!read_secret("请输入解锁密钥（回车确认，Ctrl-D 取消）：", key, sizeof(key))) {
            if (g_sig) return 128 + (int)g_sig;
            printf("\n已取消解锁。\n");
            return was_unlocked ? 0 : 1;
        }
        if (!key[0]) {
            printf("密钥不能为空，请重新输入。\n");
            continue;
        }

        /* 回锁密码：解锁时由用户设置，之后 `proloader relock` 必须输入
         * 同一密码才能回锁，避免设备被他人随意锁回。 */
        char relock[8] = {0};
        for (;;) {
            if (!read_secret("设置 6 位数字回锁密码（回锁时需要）：", relock, sizeof(relock))) {
                if (g_sig) return 128 + (int)g_sig;
                printf("\n已取消解锁。\n");
                return was_unlocked ? 0 : 1;
            }
            if (!relock_pwd_valid(relock)) {
                printf("回锁密码必须是 6 位数字，请重新输入。\n");
                continue;
            }
            char again[8] = {0};
            if (!read_secret("再次输入回锁密码：", again, sizeof(again))) {
                if (g_sig) return 128 + (int)g_sig;
                printf("\n已取消解锁。\n");
                return was_unlocked ? 0 : 1;
            }
            if (strcmp(relock, again)) {
                printf("两次输入不一致，请重新设置。\n");
                continue;
            }
            break;
        }

        printf("正在连接服务器校验…\n");
        fflush(stdout);

        char resp[8192] = {0};
        char emsg[512] = {0};
        int curl_code = 0;
        int as_json = 0;
        int rc = verify_sync(url, device, key, as_json, resp, sizeof(resp),
                             &curl_code, emsg, sizeof(emsg));
        if (rc < 0) {
            fprintf(stderr, "proloader: %s\n", emsg[0] ? emsg : "无法发起校验请求");
            return 1;
        }

        verify_result_t r;
        verify_interpret(resp, curl_code, &r);

        if (!r.ok && is_body_format_error(&r)) {
            as_json = 1;
            memset(resp, 0, sizeof(resp));
            memset(emsg, 0, sizeof(emsg));
            rc = verify_sync(url, device, key, as_json, resp, sizeof(resp),
                             &curl_code, emsg, sizeof(emsg));
            if (rc < 0) {
                fprintf(stderr, "proloader: %s\n", emsg[0] ? emsg : "无法发起校验请求");
                return 1;
            }
            verify_interpret(resp, curl_code, &r);
        }

        if (!r.ok) {
            fprintf(stderr, "解锁失败：%s\n", r.error[0] ? r.error : "未知错误");
            if (g_sig) return 128 + (int)g_sig;
            continue;
        }

        if (unlock_save(device, r.key_id, r.user, relock, emsg, sizeof(emsg)) < 0) {
            fprintf(stderr, "proloader: 解锁成功，但写入解锁状态失败：%s\n", emsg);
            return 1;
        }

        printf("解锁成功。\n");
        printf("  设备码   : %s\n", device);
        if (r.user[0]) printf("  用户     : %s\n", r.user);
        if (r.key_id[0]) printf("  密钥 ID  : %s\n", r.key_id);
        printf("  状态文件 : %s\n", ESP_UNLOCK);
        printf("  回锁     : 运行 `proloader relock` 并输入刚才设置的 6 位密码即可回锁。\n");
        printf("  提示     : 下次启动 ProLoader 会显示解锁警告，系统安全性由用户自行承担。\n");
        return 0;
    }
}

/* 终端回锁：校验 6 位回锁密码后删除 ESP 解锁记录。 */
static int terminal_relock(const unlock_state_t *st)
{
    if (!st->unlocked) {
        printf("当前未解锁，无需回锁。\n");
        return 0;
    }
    if (!st->relock_hash[0]) {
        fprintf(stderr, "该解锁记录没有回锁密码（旧格式），请重新解锁后再试。\n");
        return 1;
    }

    for (;;) {
        if (g_sig) return 128 + (int)g_sig;
        char pwd[16] = {0};
        if (!read_secret("请输入 6 位回锁密码（Ctrl-D 取消）：", pwd, sizeof(pwd))) {
            if (g_sig) return 128 + (int)g_sig;
            printf("\n已取消回锁。\n");
            return 0;
        }
        if (!relock_pwd_valid(pwd)) {
            printf("回锁密码必须是 6 位数字。\n");
            continue;
        }
        if (!relock_verify(st, pwd)) {
            printf("回锁密码错误。\n");
            continue;
        }

        char emsg[512] = {0};
        if (unlock_clear(emsg, sizeof(emsg)) < 0) {
            fprintf(stderr, "proloader: %s\n", emsg[0] ? emsg : "回锁失败");
            return 1;
        }
        printf("已回锁。重启后 ProLoader 将恢复锁定状态。\n");
        return 0;
    }
}

/* ---------------- 图形界面 ---------------- */

typedef struct {
    gfx_t g;
    ui_t u;
    input_t in;
    int is_wl;
    int input_opened;
    int quit;
    int exit_code;
    int page;
    float scale;
    int kb_h;
    char device[32];
    const char *url;
    const char *server;
    char key[256];
    char relock[16];            /* 解锁时设置 / 回锁时输入的 6 位密码 */
    char error[512];
    unlock_state_t st;
    int was_unlocked;
    vjob_t job;
    int verify_tried_json;
    int verify_json;
    int relock_done;            /* 本次成功页是回锁结果而不是解锁结果 */
    int64_t verify_start;
    int64_t success_ms;
    int64_t now;
} app_t;

static int sp(const app_t *a, int v)
{
    int r = (int)((float)v * a->scale + 0.5f);
    return r > 0 ? r : 1;
}

static void text_center_fit(gfx_t *g, int cx, int y, int maxw,
                            const char *s, uint32_t c, int px)
{
    int tw = gfx_text_w_px(s, px);
    if (tw > maxw) tw = maxw;
    if (tw < 0) tw = 0;
    gfx_text_fit_px(g, cx - tw / 2, y, tw, s, c, px);
}

static void card_frame(app_t *a, int x, int y, int w, int h)
{
    int r = sp(a, 14);
    ui_card(&a->u, x, y, w, h, r);
    gfx_round_outline(&a->g, x, y, w, h, r, 1, GC_LINE);
}

/* 绿色主按钮 / 描边次按钮；返回 1 表示本次点击命中。 */
static int green_button(app_t *a, int x, int y, int w, int h,
                        const char *label, int primary)
{
    ui_t *u = &a->u;
    int hov = ui_hover(u, x, y, w, h);
    int hit = ui_hit(u, x, y, w, h);
    int r = h / 2;
    int px = sp(a, 12);

    if (primary) {
        gfx_shadow(&a->g, x, y, w, h, r, sp(a, 5), hov ? 34 : 22);
        gfx_round(&a->g, x, y, w, h, r, GC_PRIMARY);
        if (u->down && hov) gfx_round_a(&a->g, x, y, w, h, r, 0x000000, 18);
        else if (hov) gfx_round_a(&a->g, x, y, w, h, r, 0xffffff, 12);
        gfx_text_center_px(&a->g, x + w / 2, y + (h - px) / 2, label, C_WHITE, px);
    } else {
        gfx_round(&a->g, x, y, w, h, r, GC_BG);
        gfx_round_outline(&a->g, x, y, w, h, r, 1, GC_LINE);
        if (u->down && hov) gfx_round_a(&a->g, x, y, w, h, r, 0x000000, 12);
        gfx_text_center_px(&a->g, x + w / 2, y + (h - px) / 2, label, GC_PRIMARY, px);
    }
    return hit;
}

static void draw_background(app_t *a)
{
    gfx_t *g = &a->g;
    gfx_vgrad(g, 0, 0, g->w, g->h, 0xf5fbf5, GC_BG);
    gfx_glow(g, g->w - g->w / 6, g->h / 7, g->h / 6, GC_LINE, 26);
    gfx_glow(g, g->w / 8, g->h - g->h / 8, g->h / 7, 0xffffff, 40);
}

static void draw_badge(app_t *a, int cx, int cy, int radius, const char *icon)
{
    gfx_circle(&a->g, cx, cy, radius, GC_BG);
    gfx_ring(&a->g, cx, cy, radius, sp(a, 2), GC_LINE, 255);
    int isz = (int)((float)radius * 0.92f);
    gfx_icon(&a->g, icon, cx - isz / 2, cy - isz / 2, isz, GC_PRIMARY);
}

/* ---------- 输入页布局 ---------- */

typedef struct {
    int x0, y0, cw, ch, pad;
    int title_y, sub_y, dlbl_y, dbox_y, dbox_h;
    int klbl_y, input_y, input_h;
    int plbl_y, pinput_y, pinput_h;
    int msg_y, msg_h, btn_y, btn_h, btn_w, btn_gap, cancel_x, unlock_x;
} input_layout_t;

static void layout_input(app_t *a, input_layout_t *L)
{
    int pad = sp(a, 12);
    int title = sp(a, 16);
    int sub = sp(a, 10);
    int label = sp(a, 9);
    int box = sp(a, 22);
    int input = sp(a, 26);
    int btn = sp(a, 26);
    int hint = sp(a, 9) * 2 + sp(a, 2);

    int ch = pad * 2 + title + sp(a, 4) + sub + sp(a, 8) + label + sp(a, 3) + box +
             sp(a, 8) + label + sp(a, 3) + input +
             sp(a, 8) + label + sp(a, 3) + input + sp(a, 4) + hint + sp(a, 10) + btn;
    int maxw = a->g.w - sp(a, 32);
    if (maxw < sp(a, 180)) maxw = a->g.w - sp(a, 8);
    int cw = sp(a, 320);
    if (cw > maxw) cw = maxw;
    if (cw < sp(a, 180)) cw = sp(a, 180);
    if (cw > maxw) cw = maxw;

    int avail = a->g.h - a->kb_h;
    int y0 = (avail - ch) / 2;
    int top = sp(a, 10);
    if (y0 < top) y0 = top;

    L->x0 = (a->g.w - cw) / 2;
    L->y0 = y0;
    L->cw = cw;
    L->ch = ch;
    L->pad = pad;

    int y = y0 + pad;
    L->title_y = y; y += title + sp(a, 4);
    L->sub_y = y; y += sub + sp(a, 8);
    L->dlbl_y = y; y += label + sp(a, 3);
    L->dbox_y = y; L->dbox_h = box; y += box + sp(a, 8);
    L->klbl_y = y; y += label + sp(a, 3);
    L->input_y = y; L->input_h = input; y += input + sp(a, 8);
    L->plbl_y = y; y += label + sp(a, 3);
    L->pinput_y = y; L->pinput_h = input; y += input + sp(a, 4);
    L->msg_y = y; L->msg_h = hint; y += hint + sp(a, 10);
    L->btn_y = y;
    L->btn_h = btn;
    L->btn_gap = sp(a, 10);
    L->btn_w = (cw - pad * 2 - L->btn_gap) / 2;
    L->cancel_x = L->x0 + pad;
    L->unlock_x = L->cancel_x + L->btn_w + L->btn_gap;
}

static void start_verify(app_t *a);
static void start_relock(app_t *a);
static void enter_input_page(app_t *a);

/* 回锁密码只接受数字；软键盘/物理键盘输入后统一清洗并截到 6 位。 */
static void digits_only(char *buf, size_t maxlen)
{
    size_t o = 0;
    for (size_t i = 0; buf[i] && o < maxlen; i++)
        if (buf[i] >= '0' && buf[i] <= '9') buf[o++] = buf[i];
    buf[o] = '\0';
}

static void draw_input_page(app_t *a)
{
    input_layout_t L;
    layout_input(a, &L);
    card_frame(a, L.x0, L.y0, L.cw, L.ch);

    int x = L.x0 + L.pad;
    int inner = L.cw - L.pad * 2;
    int cx = L.x0 + L.cw / 2;

    gfx_text_center_px(&a->g, cx, L.title_y, "ProLoader 解锁", GC_PRIMARY, sp(a, 16));
    text_center_fit(&a->g, cx, L.sub_y, inner,
                    "请输入官方注册服务器提供的解锁密钥", C_TEXT_2, sp(a, 10));

    gfx_text_px(&a->g, x, L.dlbl_y, "本机设备码", C_TEXT_2, sp(a, 9));
    gfx_round(&a->g, x, L.dbox_y, inner, L.dbox_h, sp(a, 10), GC_BG);
    gfx_round_outline(&a->g, x, L.dbox_y, inner, L.dbox_h, sp(a, 10), 1, GC_LINE);
    gfx_text_center_px(&a->g, cx, L.dbox_y + (L.dbox_h - sp(a, 13)) / 2,
                       a->device, GC_PRIMARY, sp(a, 13));

    gfx_text_px(&a->g, x, L.klbl_y, "解锁密钥", C_TEXT_2, sp(a, 9));
    ui_input(&a->u, 1, x, L.input_y, inner, L.input_h,
             a->key, (int)sizeof(a->key), "请输入解锁密钥", 1, "lock");

    gfx_text_px(&a->g, x, L.plbl_y, "六位数回锁密码（回锁时使用）", C_TEXT_2, sp(a, 9));
    ui_input(&a->u, 2, x, L.pinput_y, inner, L.pinput_h,
             a->relock, (int)sizeof(a->relock), "000000", 1, "lock");

    const char *msg = a->error[0] ? a->error
                                  : "校验通过后写入本机 ESP；回锁密码用于日后解除解锁。";
    uint32_t mc = a->error[0] ? C_DANGER : C_TEXT_2;
    gfx_set_clip(&a->g, x, L.msg_y, inner, L.msg_h);
    gfx_text_wrap_px(&a->g, x, L.msg_y, inner, msg, mc, sp(a, 9), sp(a, 2));
    gfx_reset_clip(&a->g);

    if (green_button(a, L.cancel_x, L.btn_y, L.btn_w, L.btn_h, "取消", 0)) {
        a->quit = 1;
        a->exit_code = 1;
        return;
    }
    if (green_button(a, L.unlock_x, L.btn_y, L.btn_w, L.btn_h, "解锁", 1)) {
        start_verify(a);
        if (a->page != PAGE_INPUT) return;
    }

    /* 软键盘贴在窗口底部；回锁密码字段强制数字布局，完成键等同回车 */
    int ky = a->g.h - a->kb_h;
    gfx_fill(&a->g, 0, ky, a->g.w, a->kb_h, 0xf7fbf7);
    gfx_fill(&a->g, 0, ky, a->g.w, sp(a, 1), GC_LINE);
    int pwd_field = (a->u.focus == 2);
    if (pwd_field) a->u.kb_layout = 1;
    char *target = pwd_field ? a->relock : a->key;
    int tcap = pwd_field ? (int)sizeof(a->relock) : (int)sizeof(a->key);
    if (ui_keyboard(&a->u, sp(a, 2), ky + sp(a, 2), a->g.w - sp(a, 4),
                    a->kb_h - sp(a, 4), target, tcap)) {
        start_verify(a);
    }
    digits_only(a->relock, 6);
}

/* ---------- 已解锁页 ---------- */

typedef struct {
    int x0, y0, cw, ch, pad;
    int badge_cy, title_y, rows_y, row_h;
    int btn_y, btn_h, btn_w, btn_gap, exit_x, relock_x, re_x;
} ready_layout_t;

static void layout_ready(app_t *a, ready_layout_t *L)
{
    int pad = sp(a, 12);
    int badge = sp(a, 20) * 2;
    int title = sp(a, 16);
    int row = sp(a, 13);
    int btn = sp(a, 26);

    int ch = pad * 2 + badge + sp(a, 8) + title + sp(a, 12) + row * 4 + sp(a, 14) + btn;
    int maxw = a->g.w - sp(a, 32);
    if (maxw < sp(a, 180)) maxw = a->g.w - sp(a, 8);
    int cw = sp(a, 320);
    if (cw > maxw) cw = maxw;
    if (cw < sp(a, 180)) cw = sp(a, 180);
    if (cw > maxw) cw = maxw;

    int y0 = (a->g.h - ch) / 2;
    int top = sp(a, 10);
    if (y0 < top) y0 = top;

    L->x0 = (a->g.w - cw) / 2;
    L->y0 = y0;
    L->cw = cw;
    L->ch = ch;
    L->pad = pad;

    int y = y0 + pad;
    L->badge_cy = y + sp(a, 20);
    y += badge + sp(a, 8);
    L->title_y = y;
    y += title + sp(a, 12);
    L->rows_y = y;
    L->row_h = row;
    y += row * 4 + sp(a, 14);
    L->btn_y = y;
    L->btn_h = btn;
    L->btn_gap = sp(a, 8);
    L->btn_w = (cw - pad * 2 - L->btn_gap * 2) / 3;
    L->exit_x = L->x0 + pad;
    L->relock_x = L->exit_x + L->btn_w + L->btn_gap;
    L->re_x = L->relock_x + L->btn_w + L->btn_gap;
}

static void draw_ready_page(app_t *a)
{
    ready_layout_t L;
    layout_ready(a, &L);
    card_frame(a, L.x0, L.y0, L.cw, L.ch);

    int cx = L.x0 + L.cw / 2;
    int x = L.x0 + L.pad;
    int inner = L.cw - L.pad * 2;

    draw_badge(a, cx, L.badge_cy, sp(a, 20), "check");

    gfx_text_center_px(&a->g, cx, L.title_y, "ProLoader 已解锁", GC_PRIMARY, sp(a, 16));

    char tbuf[64];
    fmt_epoch(a->st.epoch, tbuf, sizeof(tbuf));
    const char *dev = a->st.device[0] ? a->st.device : a->device;
    const struct {
        const char *label;
        const char *value;
    } rows[4] = {
        { "设备码", dev },
        { "解锁时间", tbuf },
        { "用户", a->st.user[0] ? a->st.user : "-" },
        { "密钥 ID", a->st.key_id[0] ? a->st.key_id : "-" },
    };

    int rpx = sp(a, 10);
    for (int i = 0; i < 4; i++) {
        int ry = L.rows_y + i * L.row_h;
        if (i > 0) gfx_fill_a(&a->g, x, ry - sp(a, 1), inner, 1, GC_LINE, 120);
        gfx_text_px(&a->g, x, ry + (L.row_h - rpx) / 2, rows[i].label, C_TEXT_2, rpx);
        int valw = inner / 2 + sp(a, 30);
        int tw = gfx_text_w_px(rows[i].value, rpx);
        if (tw <= valw) {
            gfx_text_right_px(&a->g, x + inner, ry + (L.row_h - rpx) / 2,
                              rows[i].value, C_TEXT, rpx);
        } else {
            gfx_text_fit_px(&a->g, x + inner - valw, ry + (L.row_h - rpx) / 2,
                            valw, rows[i].value, C_TEXT, rpx);
        }
    }

    if (green_button(a, L.exit_x, L.btn_y, L.btn_w, L.btn_h, "退出", 0)) {
        a->quit = 1;
        a->exit_code = 0;
        return;
    }
    if (green_button(a, L.relock_x, L.btn_y, L.btn_w, L.btn_h, "回锁", 0)) {
        if (a->st.relock_hash[0]) {
            a->page = PAGE_RELOCK;
            a->relock[0] = '\0';
            a->error[0] = '\0';
            a->u.focus = 2;
            a->u.kb_layout = 1;
            a->u.kb_shift = 0;
        } else {
            setstr(a->error, sizeof(a->error),
                   "该解锁记录没有回锁密码，请使用命令行 proloader relock。");
        }
    }
    if (green_button(a, L.re_x, L.btn_y, L.btn_w, L.btn_h, "重新解锁", 1)) {
        enter_input_page(a);
    }
}

/* ---------- 校验页 ---------- */

typedef struct {
    int x0, y0, cw, ch, pad;
    int title_y, msg_y, spinner_cy, btn_y, btn_h;
} verify_layout_t;

static void layout_verify(app_t *a, verify_layout_t *L)
{
    int pad = sp(a, 12);
    int title = sp(a, 16);
    int msg = sp(a, 10) * 2;
    int ring = sp(a, 52);
    int btn = sp(a, 26);

    int ch = pad * 2 + title + sp(a, 8) + msg + sp(a, 10) + ring + sp(a, 10) + btn;
    int maxw = a->g.w - sp(a, 32);
    if (maxw < sp(a, 180)) maxw = a->g.w - sp(a, 8);
    int cw = sp(a, 300);
    if (cw > maxw) cw = maxw;
    if (cw < sp(a, 180)) cw = sp(a, 180);
    if (cw > maxw) cw = maxw;

    int y0 = (a->g.h - ch) / 2;
    int top = sp(a, 10);
    if (y0 < top) y0 = top;

    L->x0 = (a->g.w - cw) / 2;
    L->y0 = y0;
    L->cw = cw;
    L->ch = ch;
    L->pad = pad;

    int y = y0 + pad;
    L->title_y = y; y += title + sp(a, 8);
    L->msg_y = y; y += msg + sp(a, 10);
    L->spinner_cy = y + sp(a, 26);
    y += ring + sp(a, 10);
    L->btn_y = y;
    L->btn_h = btn;
}

static void draw_verify_page(app_t *a)
{
    verify_layout_t L;
    layout_verify(a, &L);
    card_frame(a, L.x0, L.y0, L.cw, L.ch);

    int cx = L.x0 + L.cw / 2;
    int x = L.x0 + L.pad;
    int inner = L.cw - L.pad * 2;

    gfx_text_center_px(&a->g, cx, L.title_y,
                       a->verify_tried_json ? "正在重新校验…" : "正在校验解锁密钥",
                       GC_PRIMARY, sp(a, 16));

    char msg[256];
    int secs = (int)((a->now - a->verify_start) / 1000);
    if (secs < 0) secs = 0;
    snprintf(msg, sizeof(msg), "正在连接官方注册服务器…（已等待 %d 秒）", secs);
    text_center_fit(&a->g, cx, L.msg_y, inner, msg, C_TEXT_2, sp(a, 10));

    /* 转圈：底环 + 三个渐隐的点 */
    int r = sp(a, 22);
    int thick = sp(a, 3);
    gfx_ring(&a->g, cx, L.spinner_cy, r, thick, 0xc8e6c9, 255);
    float ang = (float)(a->now % 1400) / 1400.0f * 2.0f * (float)M_PI;
    for (int i = 0; i < 3; i++) {
        float aa = ang - (float)i * 0.28f;
        int dx = cx + (int)(cosf(aa) * (float)r);
        int dy = L.spinner_cy + (int)(sinf(aa) * (float)r);
        gfx_circle(&a->g, dx, dy, i == 0 ? thick : thick - 1,
                   i == 0 ? GC_PRIMARY : GC_MUTED);
    }

    int bw = inner;
    int bx = x;
    if (green_button(a, bx, L.btn_y, bw, L.btn_h, "取消校验", 0)) {
        vjob_cancel(&a->job);
        a->page = PAGE_INPUT;
        a->u.focus = 1;
    }
}

/* ---------- 成功页 ---------- */

typedef struct {
    int x0, y0, cw, ch, pad;
    int badge_cy, title_y, msg_y, small_y;
} success_layout_t;

static void layout_success(app_t *a, success_layout_t *L)
{
    int pad = sp(a, 12);
    int badge = sp(a, 24) * 2;
    int title = sp(a, 18);
    int msg = sp(a, 10) * 2 + sp(a, 2);
    int small = sp(a, 9);

    int ch = pad * 2 + badge + sp(a, 6) + title + sp(a, 8) + msg + sp(a, 8) + small;
    int maxw = a->g.w - sp(a, 32);
    if (maxw < sp(a, 180)) maxw = a->g.w - sp(a, 8);
    int cw = sp(a, 260);
    if (cw > maxw) cw = maxw;
    if (cw < sp(a, 180)) cw = sp(a, 180);
    if (cw > maxw) cw = maxw;

    int y0 = (a->g.h - ch) / 2;
    int top = sp(a, 10);
    if (y0 < top) y0 = top;

    L->x0 = (a->g.w - cw) / 2;
    L->y0 = y0;
    L->cw = cw;
    L->ch = ch;
    L->pad = pad;

    int y = y0 + pad;
    L->badge_cy = y + sp(a, 24);
    y += badge + sp(a, 6);
    L->title_y = y; y += title + sp(a, 8);
    L->msg_y = y; y += msg + sp(a, 8);
    L->small_y = y;
}

static void draw_success_page(app_t *a)
{
    success_layout_t L;
    layout_success(a, &L);
    card_frame(a, L.x0, L.y0, L.cw, L.ch);

    int cx = L.x0 + L.cw / 2;
    int inner = L.cw - L.pad * 2;

    draw_badge(a, cx, L.badge_cy, sp(a, 24), "check");
    gfx_text_center_px(&a->g, cx, L.title_y,
                       a->relock_done ? "已回锁" : "解锁成功", GC_PRIMARY, sp(a, 18));
    text_center_fit(&a->g, cx, L.msg_y, inner,
                    a->relock_done ? "解锁记录已删除，重启后恢复锁定状态。"
                                   : "ProLoader 已解锁，系统将保持解锁状态。",
                    C_TEXT_2, sp(a, 10));
    gfx_text_center_px(&a->g, cx, L.small_y, "2 秒后自动退出…", C_TEXT_3, sp(a, 9));
}

/* ---------- 回锁页 ---------- */

typedef struct {
    int x0, y0, cw, ch, pad;
    int title_y, sub_y, plbl_y, input_y, input_h;
    int msg_y, msg_h, btn_y, btn_h, btn_w, btn_gap, cancel_x, ok_x;
} relock_layout_t;

static void layout_relock(app_t *a, relock_layout_t *L)
{
    int pad = sp(a, 12);
    int title = sp(a, 16);
    int sub = sp(a, 10);
    int label = sp(a, 9);
    int input = sp(a, 26);
    int btn = sp(a, 26);
    int hint = sp(a, 9) * 2 + sp(a, 2);

    int ch = pad * 2 + title + sp(a, 4) + sub + sp(a, 10) + label + sp(a, 3) +
             input + sp(a, 6) + hint + sp(a, 12) + btn;
    int maxw = a->g.w - sp(a, 32);
    if (maxw < sp(a, 180)) maxw = a->g.w - sp(a, 8);
    int cw = sp(a, 300);
    if (cw > maxw) cw = maxw;
    if (cw < sp(a, 180)) cw = sp(a, 180);
    if (cw > maxw) cw = maxw;

    int avail = a->g.h - a->kb_h;
    int y0 = (avail - ch) / 2;
    int top = sp(a, 10);
    if (y0 < top) y0 = top;

    L->x0 = (a->g.w - cw) / 2;
    L->y0 = y0;
    L->cw = cw;
    L->ch = ch;
    L->pad = pad;

    int y = y0 + pad;
    L->title_y = y; y += title + sp(a, 4);
    L->sub_y = y; y += sub + sp(a, 10);
    L->plbl_y = y; y += label + sp(a, 3);
    L->input_y = y; L->input_h = input; y += input + sp(a, 6);
    L->msg_y = y; L->msg_h = hint; y += hint + sp(a, 12);
    L->btn_y = y;
    L->btn_h = btn;
    L->btn_gap = sp(a, 10);
    L->btn_w = (cw - pad * 2 - L->btn_gap) / 2;
    L->cancel_x = L->x0 + pad;
    L->ok_x = L->cancel_x + L->btn_w + L->btn_gap;
}

static void draw_relock_page(app_t *a)
{
    relock_layout_t L;
    layout_relock(a, &L);
    card_frame(a, L.x0, L.y0, L.cw, L.ch);

    int x = L.x0 + L.pad;
    int inner = L.cw - L.pad * 2;
    int cx = L.x0 + L.cw / 2;

    gfx_text_center_px(&a->g, cx, L.title_y, "ProLoader 回锁", GC_PRIMARY, sp(a, 16));
    text_center_fit(&a->g, cx, L.sub_y, inner,
                    "输入解锁时设置的 6 位回锁密码", C_TEXT_2, sp(a, 10));

    gfx_text_px(&a->g, x, L.plbl_y, "回锁密码", C_TEXT_2, sp(a, 9));
    ui_input(&a->u, 2, x, L.input_y, inner, L.input_h,
             a->relock, (int)sizeof(a->relock), "000000", 1, "lock");

    const char *msg = a->error[0] ? a->error : "回锁后需重新输入官方密钥才能再次解锁。";
    uint32_t mc = a->error[0] ? C_DANGER : C_TEXT_2;
    gfx_set_clip(&a->g, x, L.msg_y, inner, L.msg_h);
    gfx_text_wrap_px(&a->g, x, L.msg_y, inner, msg, mc, sp(a, 9), sp(a, 2));
    gfx_reset_clip(&a->g);

    if (green_button(a, L.cancel_x, L.btn_y, L.btn_w, L.btn_h, "取消", 0)) {
        a->page = PAGE_READY;
        a->u.focus = -1;
        return;
    }
    if (green_button(a, L.ok_x, L.btn_y, L.btn_w, L.btn_h, "确认回锁", 1)) {
        start_relock(a);
        if (a->page != PAGE_RELOCK) return;
    }

    int ky = a->g.h - a->kb_h;
    gfx_fill(&a->g, 0, ky, a->g.w, a->kb_h, 0xf7fbf7);
    gfx_fill(&a->g, 0, ky, a->g.w, sp(a, 1), GC_LINE);
    a->u.kb_layout = 1;
    if (ui_keyboard(&a->u, sp(a, 2), ky + sp(a, 2), a->g.w - sp(a, 4),
                    a->kb_h - sp(a, 4), a->relock, (int)sizeof(a->relock))) {
        start_relock(a);
    }
    digits_only(a->relock, 6);
}

/* ---------- 页面/输入/主循环 ---------- */

static void enter_input_page(app_t *a)
{
    a->page = PAGE_INPUT;
    a->key[0] = '\0';
    a->relock[0] = '\0';
    a->error[0] = '\0';
    a->u.focus = 1;
    a->u.kb_layout = 0;
    a->u.kb_shift = 0;
}

static void start_relock(app_t *a)
{
    if (a->page != PAGE_RELOCK) return;
    digits_only(a->relock, 6);

    if (!relock_pwd_valid(a->relock)) {
        setstr(a->error, sizeof(a->error), "回锁密码必须是 6 位数字。");
        a->u.focus = 2;
        return;
    }
    if (!relock_verify(&a->st, a->relock)) {
        setstr(a->error, sizeof(a->error), "回锁密码错误。");
        a->relock[0] = '\0';
        a->u.focus = 2;
        return;
    }

    char emsg[512] = {0};
    if (unlock_clear(emsg, sizeof(emsg)) < 0) {
        setstr(a->error, sizeof(a->error), emsg[0] ? emsg : "回锁失败。");
        return;
    }

    a->st.unlocked = 0;
    a->relock_done = 1;
    a->error[0] = '\0';
    a->page = PAGE_SUCCESS;
    a->success_ms = a->now;
}

static void start_verify(app_t *a)
{
    if (a->page != PAGE_INPUT) return;
    if (!a->key[0]) {
        setstr(a->error, sizeof(a->error), "请输入解锁密钥。");
        a->u.focus = 1;
        return;
    }
    if (!relock_pwd_valid(a->relock)) {
        setstr(a->error, sizeof(a->error), "请设置 6 位数字回锁密码。");
        a->u.focus = 2;
        return;
    }

    char body[2048];
    if (build_form_body(a->device, a->key, body, sizeof(body)) < 0) {
        setstr(a->error, sizeof(a->error), "密钥过长，请检查后重试。");
        return;
    }

    char emsg[512] = {0};
    if (vjob_start(&a->job, a->url, body, 0, emsg, sizeof(emsg)) < 0) {
        setstr(a->error, sizeof(a->error), emsg[0] ? emsg : "无法发起校验请求。");
        return;
    }

    a->page = PAGE_VERIFY;
    a->error[0] = '\0';
    a->verify_tried_json = 0;
    a->verify_json = 0;
    a->verify_start = a->now;
}

static void gui_poll_job(app_t *a)
{
    if (a->page != PAGE_VERIFY || !a->job.active) return;

    int curl_code = 0;
    if (!vjob_poll(&a->job, &curl_code)) return;

    verify_result_t r;
    verify_interpret(a->job.buf, curl_code, &r);

    if (!r.ok && !a->verify_tried_json && is_body_format_error(&r)) {
        a->verify_tried_json = 1;
        a->verify_json = 1;
        char body[2048];
        char emsg[512] = {0};
        if (build_json_body(a->device, a->key, body, sizeof(body)) == 0 &&
            vjob_start(&a->job, a->url, body, 1, emsg, sizeof(emsg)) == 0) {
            return;   /* 继续留在校验页 */
        }
        setstr(a->error, sizeof(a->error), emsg[0] ? emsg : "无法发起校验请求。");
        a->page = PAGE_INPUT;
        a->u.focus = 1;
        return;
    }

    if (r.ok) {
        char emsg[512] = {0};
        if (unlock_save(a->device, r.key_id, r.user, a->relock, emsg, sizeof(emsg)) < 0) {
            setstr(a->error, sizeof(a->error), "解锁成功，但写入解锁状态失败：");
            size_t used = strlen(a->error);
            if (used < sizeof(a->error))
                setstr(a->error + used, sizeof(a->error) - used, emsg);
            a->page = PAGE_INPUT;
            a->u.focus = 1;
            return;
        }
        a->page = PAGE_SUCCESS;
        a->success_ms = a->now;
        a->was_unlocked = 1;
        a->relock_done = 0;
        setstr(a->st.device, sizeof(a->st.device), a->device);
        setstr(a->st.key_id, sizeof(a->st.key_id), r.key_id);
        setstr(a->st.user, sizeof(a->st.user), r.user);
        a->st.unlocked = 1;
        snprintf(a->st.epoch, sizeof(a->st.epoch), "%lld", (long long)time(NULL));
    } else {
        setstr(a->error, sizeof(a->error),
               r.error[0] ? r.error : "解锁失败，请重试。");
        a->page = PAGE_INPUT;
        a->u.focus = 1;
    }
}

static void handle_physical_key(app_t *a)
{
    /* 输入页的字符/退格交给 ui_input（它消费 u->key_pending），这里只
     * 处理 Esc / 回车 / Tab 这类页面级按键，避免把文本事件提前吞掉。 */
    if (a->page == PAGE_INPUT || a->page == PAGE_RELOCK) {
        if (!a->u.key_pending) return;
        int code = a->u.key_code;

        if (code == KEY_ESC) {
            a->u.key_pending = 0;
            if (a->page == PAGE_RELOCK) {
                a->page = PAGE_READY;
            } else {
                a->quit = 1;
                a->exit_code = 1;
            }
            return;
        }
        if (code == KEY_TAB) {
            a->u.key_pending = 0;
            a->u.focus = (a->u.focus == 2) ? 1 : 2;
            return;
        }
        if (a->page == PAGE_INPUT && (code == KEY_ENTER || code == KEY_KPENTER)) {
            a->u.key_pending = 0;
            digits_only(a->relock, 6);
            start_verify(a);
            return;
        }
        if (a->page == PAGE_RELOCK && (code == KEY_ENTER || code == KEY_KPENTER)) {
            a->u.key_pending = 0;
            digits_only(a->relock, 6);
            start_relock(a);
            return;
        }
        return;
    }

    int code = ui_take_key(&a->u);
    if (!code) return;

    switch (a->page) {
    case PAGE_READY:
        if (code == KEY_ESC) {
            a->quit = 1;
            a->exit_code = 0;
        } else if (code == KEY_ENTER || code == KEY_KPENTER) {
            enter_input_page(a);
        }
        break;

    case PAGE_VERIFY:
        if (code == KEY_ESC) {
            vjob_cancel(&a->job);
            a->page = PAGE_INPUT;
            a->u.focus = 1;
        }
        break;

    case PAGE_SUCCESS:
        if (code == KEY_ESC || code == KEY_ENTER || code == KEY_KPENTER) {
            a->quit = 1;
            a->exit_code = 0;
        }
        break;

    default:
        break;
    }
}

static void draw_app(app_t *a)
{
    draw_background(a);
    switch (a->page) {
    case PAGE_READY:   draw_ready_page(a);   break;
    case PAGE_INPUT:   draw_input_page(a);   break;
    case PAGE_VERIFY:  draw_verify_page(a);  break;
    case PAGE_SUCCESS: draw_success_page(a); break;
    case PAGE_RELOCK: draw_relock_page(a);  break;
    default: break;
    }
}

static int gui_init(app_t *a)
{
    memset(a, 0, sizeof(*a));
    a->g.fd = -1;
    a->job.fd = -1;
    a->u.focus = -1;

#if PROLOADER_HAVE_WAYLAND
    const char *wd = getenv("WAYLAND_DISPLAY");
    const char *xr = getenv("XDG_RUNTIME_DIR");
    if ((wd && *wd) || (xr && *xr)) {
        if (wl_open(&a->g, "ProLoader 解锁") == 0) a->is_wl = 1;
    }
    if (!a->is_wl) {
        const char *fb = getenv("PROPEROS_FB");
        if (!fb || !*fb) fb = "/dev/fb0";
        if (gfx_open(&a->g, fb) != 0) return -1;
    }
#else
    if (gfx_open(&a->g, NULL) != 0) return -1;
#endif

    if (!a->is_wl) {
        if (input_open(&a->in, a->g.w, a->g.h) < 0) {
            gfx_close(&a->g);
            return -1;
        }
        a->input_opened = 1;
        gfx_console_grab(7);
        atexit(gfx_console_release);
    } else if (a->g.fd >= 0) {
        /* curl 子进程 exec 时不要继承 Wayland socket */
        int fl = fcntl(a->g.fd, F_GETFD, 0);
        if (fl >= 0) fcntl(a->g.fd, F_SETFD, fl | FD_CLOEXEC);
    }

    int base = a->g.w < a->g.h ? a->g.w : a->g.h;
    float dn = (float)base / 360.0f;
    if (dn < 1.4f) dn = 1.4f;
    if (dn > 3.2f) dn = 3.2f;
    a->scale = dn;

    int kh = a->g.h * 30 / 100;
    int kmin = sp(a, 70);
    int kmax = sp(a, 170);
    if (kh < kmin) kh = kmin;
    if (kh > kmax) kh = kmax;
    a->kb_h = kh;

    vjob_init(&a->job);
    return 0;
}

static void gui_cleanup(app_t *a)
{
    if (a->job.buf) vjob_free(&a->job);
    if (a->input_opened) {
        input_close(&a->in);
        a->input_opened = 0;
    }
    if (!a->is_wl) gfx_console_release();
    gfx_close(&a->g);
}

static int gui_run(const char *url, const char *server,
                   const unlock_state_t *st, int was_unlocked)
{
    app_t *a = xcalloc(1, sizeof(*a));
    if (gui_init(a) < 0) {
        free(a);
        return GUI_NO_DISPLAY;
    }

    ui_init(&a->u, &a->g);
    a->u.dark = 0;
    a->u.focus = -1;

    device_id(a->device);
    a->url = url;
    a->server = server;
    a->st = *st;
    a->was_unlocked = was_unlocked;
    a->page = was_unlocked ? PAGE_READY : PAGE_INPUT;
    if (a->page == PAGE_INPUT) {
        a->key[0] = '\0';
        a->relock[0] = '\0';
        a->u.focus = 1;
    }

    a->now = mono_ms();
    a->exit_code = was_unlocked ? 0 : 1;

    while (!a->quit) {
        if (g_sig) {
            a->exit_code = 128 + (int)g_sig;
            a->quit = 1;
            break;
        }

        in_event_t ev[32];
        int n;
#if PROLOADER_HAVE_WAYLAND
        n = a->is_wl ? wl_poll_events(&a->in, ev, (int)ARRAY_LEN(ev), 16)
                     : input_poll(&a->in, ev, (int)ARRAY_LEN(ev), 16);
#else
        n = input_poll(&a->in, ev, (int)ARRAY_LEN(ev), 16);
#endif
        for (int i = 0; i < n; i++) ui_feed(&a->u, &ev[i]);

        ui_begin(&a->u);
        a->now = mono_ms();

        handle_physical_key(a);
        gui_poll_job(a);

        if (a->page == PAGE_SUCCESS && a->now - a->success_ms >= 2000) {
            a->exit_code = 0;
            a->quit = 1;
        }

        draw_app(a);
#if PROLOADER_HAVE_WAYLAND
        if (a->is_wl) wl_flush(&a->g);
        else gfx_flush(&a->g);
#else
        gfx_flush(&a->g);
#endif
        ui_end(&a->u);
    }

    int rc = a->exit_code;
    gui_cleanup(a);
    free(a);
    return rc;
}

/* ---------------- 命令行 ---------------- */

static void usage(void)
{
    printf("ProLoader 解锁工具\n\n");
    printf("用法：proloader [命令] [选项]\n\n");
    printf("命令：\n");
    printf("  (无) / unlock   打开图形解锁窗口；无图形环境时自动改用终端输入\n");
    printf("  relock          输入解锁时设置的 6 位回锁密码，删除解锁记录\n");
    printf("  status          显示解锁状态（退出码 0=已解锁，1=未解锁）\n");
    printf("  device-id       打印本机设备码\n\n");
    printf("选项：\n");
    printf("  --server <URL>  覆盖解锁服务器地址（仅限 root 调试，优先于配置文件）\n");
    printf("  --no-gui        强制终端交互，不尝试打开图形界面\n");
    printf("  --version, -V   显示版本\n");
    printf("  --help, -h      显示本帮助\n\n");
    printf("服务器优先级：--server > %s 的 server= > %s\n", UNLOCK_CONF, DEFAULT_SERVER);
    printf("环境变量不能改写解锁服务器（防止把校验引导到伪造服务器）。\n");
}

static void version(void)
{
    printf("ProLoader %s · proloader 解锁工具\n", PROPEROS_VERSION);
    printf("%s / %s\n", PROPEROS_VENDOR, PROPEROS_AUTHOR);
}

static int cmd_device_id(void)
{
    char dev[32];
    device_id(dev);
    printf("%s\n", dev);
    return 0;
}

static int cmd_status(void)
{
    unlock_state_t st;
    char emsg[512] = {0};
    int rc = unlock_state_read(&st, NULL, emsg, sizeof(emsg));

    char dev[32];
    device_id(dev);

    printf("ProLoader 解锁状态\n");
    if (rc < 0) {
        printf("  unlocked : 未知\n");
        printf("  device   : %s\n", dev);
        printf("  error    : %s\n", emsg);
        return 1;
    }

    print_state_block(&st, dev);
    return st.unlocked ? 0 : 1;
}

static int cmd_unlock(const char *server_arg, int no_gui)
{
    char server[512];
    resolve_server(server_arg, server, sizeof(server));

    if (strncmp(server, "https://", 8) != 0 && strncmp(server, "http://", 7) != 0) {
        fprintf(stderr, "proloader: 服务器地址必须以 http:// 或 https:// 开头：%s\n",
                server[0] ? server : "(空)");
        return 2;
    }

    char url[640];
    if (build_verify_url(server, url, sizeof(url)) < 0) {
        fprintf(stderr, "proloader: 服务器地址过长\n");
        return 2;
    }

    char emsg[512] = {0};
    unlock_state_t st;
    memset(&st, 0, sizeof(st));
    int rc = unlock_state_read(&st, NULL, emsg, sizeof(emsg));
    int was_unlocked = (rc == 0 && st.unlocked);
    if (rc < 0)
        fprintf(stderr, "proloader: 无法读取当前解锁状态：%s\n", emsg);

    if (!no_gui) {
        int gr = gui_run(url, server, &st, was_unlocked);
        if (gr != GUI_NO_DISPLAY) return gr;
        fprintf(stderr, "proloader: 图形界面不可用，改用终端交互。\n");
    }

    return terminal_unlock(url, server, &st, was_unlocked);
}

static int cmd_relock(int no_gui)
{
    char emsg[512] = {0};
    unlock_state_t st;
    memset(&st, 0, sizeof(st));
    int rc = unlock_state_read(&st, NULL, emsg, sizeof(emsg));
    if (rc < 0) {
        fprintf(stderr, "proloader: 无法读取解锁状态：%s\n", emsg);
        return 1;
    }
    if (!st.unlocked) {
        printf("当前未解锁，无需回锁。\n");
        return 0;
    }
    if (!no_gui) {
        char server[512];
        char url[640];
        resolve_server(NULL, server, sizeof(server));
        if (build_verify_url(server, url, sizeof(url)) < 0)
            url[0] = '\0';
        int gr = gui_run(url[0] ? url : NULL, server, &st, 1);
        if (gr != GUI_NO_DISPLAY) return gr;
        fprintf(stderr, "proloader: 图形界面不可用，改用终端交互。\n");
    }
    return terminal_relock(&st);
}

int main(int argc, char **argv)
{
    plog_open("proloader");

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;          /* 不重启 fgets/poll，信号后尽快退出 */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    const char *cmd = NULL;
    const char *server_arg = NULL;
    int no_gui = 0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
            usage();
            return 0;
        }
        if (!strcmp(arg, "--version") || !strcmp(arg, "-V")) {
            version();
            return 0;
        }
        if (!strcmp(arg, "--no-gui")) {
            no_gui = 1;
            continue;
        }
        if (!strcmp(arg, "--server")) {
            if (i + 1 >= argc) {
                fprintf(stderr, "proloader: --server 需要一个地址\n");
                return 2;
            }
            server_arg = argv[++i];
            continue;
        }
        if (!strncmp(arg, "--server=", 9)) {
            server_arg = arg + 9;
            continue;
        }
        if (arg[0] == '-') {
            fprintf(stderr, "proloader: 未知选项 %s（用 --help 查看用法）\n", arg);
            return 2;
        }
        if (cmd) {
            fprintf(stderr, "proloader: 多余参数 %s\n", arg);
            return 2;
        }
        cmd = arg;
    }

    if (!cmd || !strcmp(cmd, "unlock")) return cmd_unlock(server_arg, no_gui);
    if (!strcmp(cmd, "relock")) return cmd_relock(no_gui);
    if (!strcmp(cmd, "status")) return cmd_status();
    if (!strcmp(cmd, "device-id") || !strcmp(cmd, "device_id")) return cmd_device_id();

    fprintf(stderr, "proloader: 未知命令 %s（用 --help 查看用法）\n", cmd);
    return 2;
}
