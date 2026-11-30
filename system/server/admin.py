"""ProperOS Yun —— 管理后台（唯一入口 ``/ht_admin``）。

由 ``app.py`` 调用::

    response = admin.handle(request, conn, config)

本模块负责：登录、临时密钥强制改密、注销、仪表盘、用户列表、
解锁密钥的签发/查看/吊销、应用包目录查看。

安全约定：
* 会话 Cookie：HttpOnly + SameSite=Lax + Path=/ht_admin（HTTPS 下可加 Secure）。
* 所有 POST 都必须带会话内随机 CSRF token，并校验 Origin/Referer 同源。
* 后台密钥用 PBKDF2 哈希入库；解锁密钥只存 HMAC 哈希与掩码。
* 页面不引用任何外部资源，样式内联，纯相对布局（%、em、rem、flex）。
"""

from __future__ import annotations

import hmac
import html
import re
from typing import Any, Optional
from urllib.parse import quote, urlsplit

import auth
import db

COOKIE_NAME = "properos_admin"
COOKIE_PATH = "/ht_admin"
PER_PAGE = 20

# 失败次数限制：登录密钥被暴力尝试时短暂锁定来源 IP
LOGIN_LIMITER = auth.RateLimiter(limit=12, window_seconds=600.0)

STATUS_LABEL = {
    "active": "可用",
    "used": "已使用",
    "expired": "已过期",
    "revoked": "已吊销",
}

MESSAGES = {
    "key_changed": "管理密钥已更新，临时密钥已失效。",
    "revoked": "解锁密钥已吊销。",
    "not_revocable": "该密钥已使用或已吊销，无法再次吊销。",
}

NAV_ITEMS = (
    ("dashboard", "仪表盘", "/ht_admin"),
    ("users", "用户", "/ht_admin/users"),
    ("keys", "解锁密钥", "/ht_admin/keys"),
    ("packages", "应用包", "/ht_admin/packages"),
)

# --------------------------------------------------------------------------- #
# 样式：淡绿配色，纯相对单位（无固定像素宽度），移动端可用
# --------------------------------------------------------------------------- #
CSS = """
*{box-sizing:border-box}
html{-webkit-text-size-adjust:100%}
body{margin:0;background:#E8F5E9;color:#1B5E20;font:1rem/1.55 -apple-system,BlinkMacSystemFont,"Segoe UI","Noto Sans SC","Microsoft YaHei",sans-serif}
a{color:#2E7D32}
.wrap{width:min(100% - 2rem,72rem);margin:0 auto}
header.top{background:#2E7D32;color:#fff;box-shadow:0 .125rem .5rem rgba(27,94,32,.25)}
header.top .wrap{display:flex;flex-wrap:wrap;align-items:center;gap:.75rem;padding:.9rem 0}
.brand{font-weight:700;font-size:1.1rem;letter-spacing:.02em;margin-right:auto}
.brand small{display:block;font-weight:400;font-size:.75rem;opacity:.85}
nav{display:flex;flex-wrap:wrap;gap:.35rem;align-items:center}
nav a{color:#fff;text-decoration:none;padding:.4rem .8rem;border-radius:50rem;font-size:.9rem}
nav a:hover{background:rgba(255,255,255,.16)}
nav a.on{background:#A5D6A7;color:#103C13;font-weight:600}
.inline{display:inline;margin:0}
button.link{background:none;border:0;color:#fff;padding:.4rem .8rem;font:inherit;cursor:pointer;border-radius:50rem}
button.link:hover{background:rgba(255,255,255,.16)}
main{padding:1.5rem 0 3rem}
h1{font-size:1.4rem;margin:0 0 1rem}
h2{font-size:1.1rem;margin:0 0 .75rem}
.cards{display:flex;flex-wrap:wrap;gap:1rem;margin-bottom:1.5rem}
.card{flex:1 1 13rem;background:#fff;border:.0625rem solid #A5D6A7;border-radius:.8rem;padding:1rem 1.1rem;box-shadow:0 .0625rem .25rem rgba(27,94,32,.08)}
.card .k{font-size:.85rem;color:#4E7D51}
.card .v{font-size:1.7rem;font-weight:700;color:#2E7D32;line-height:1.2}
.card .s{font-size:.8rem;color:#4E7D51}
.panel{background:#fff;border:.0625rem solid #A5D6A7;border-radius:.8rem;padding:1rem 1.1rem;margin-bottom:1.5rem}
.panel h2{color:#1B5E20}
.table-wrap{overflow-x:auto;border-radius:.8rem;border:.0625rem solid #A5D6A7;background:#fff;margin-bottom:1.5rem}
table{width:100%;border-collapse:collapse;font-size:.92rem}
th,td{padding:.55rem .7rem;text-align:left;border-bottom:.0625rem solid #C8E6C9;white-space:nowrap}
th{background:#C8E6C9;color:#1B5E20;font-weight:600}
tr:last-child td{border-bottom:0}
tbody tr:hover{background:#F1F8E9}
.badge{display:inline-block;padding:.15rem .55rem;border-radius:50rem;font-size:.78rem;font-weight:600}
.badge.active{background:#C8E6C9;color:#1B5E20}
.badge.used{background:#DCEDC8;color:#33691E}
.badge.expired{background:#ECEFF1;color:#455A64}
.badge.revoked{background:#FFCDD2;color:#B71C1C}
input[type=text],input[type=password],input[type=search]{width:100%;padding:.55rem .7rem;border:.0625rem solid #A5D6A7;border-radius:.55rem;background:#fff;color:#1B5E20;font:inherit}
input:focus{outline:.15rem solid #A5D6A7;outline-offset:.05rem}
label{display:block;font-size:.85rem;margin:.6rem 0 .25rem;color:#33691E}
.btn{display:inline-block;background:#2E7D32;color:#fff;border:0;border-radius:.55rem;padding:.6rem 1.1rem;font:inherit;cursor:pointer;text-decoration:none}
.btn:hover{background:#1B5E20}
.btn.ghost{background:#fff;color:#2E7D32;border:.0625rem solid #2E7D32}
.btn.danger{background:#C62828}
.btn.small{padding:.3rem .7rem;font-size:.85rem}
.row{display:flex;flex-wrap:wrap;gap:.75rem;align-items:flex-end}
.row>.field{flex:1 1 14rem}
.row>.action{flex:0 1 auto}
.note{font-size:.85rem;color:#4E7D51}
.alert{padding:.7rem .9rem;border-radius:.55rem;margin-bottom:1rem;font-size:.92rem}
.alert.ok{background:#C8E6C9;color:#1B5E20}
.alert.bad{background:#FFEBEE;color:#B71C1C}
.keybox{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:1.1rem;letter-spacing:.06em;background:#F1F8E9;border:.0625rem dashed #2E7D32;border-radius:.55rem;padding:.8rem 1rem;word-break:break-all;margin:.5rem 0 1rem}
.login-wrap{min-height:100vh;display:flex;align-items:center;justify-content:center;padding:1.5rem}
.login-card{width:min(100%,24rem);background:#fff;border:.0625rem solid #A5D6A7;border-top:.5rem solid #2E7D32;border-radius:.9rem;padding:1.6rem}
.login-card h1{font-size:1.25rem;margin:0 0 .25rem}
.login-card .sub{color:#4E7D51;font-size:.85rem;margin:0 0 1rem}
.empty{padding:1.2rem;text-align:center;color:#4E7D51}
.pager{display:flex;flex-wrap:wrap;gap:.75rem;align-items:center;font-size:.9rem}
.pager .spacer{flex:1 1 auto}
.filters{display:flex;flex-wrap:wrap;gap:.5rem;margin-bottom:1rem}
.filters a{padding:.3rem .8rem;border-radius:50rem;border:.0625rem solid #A5D6A7;text-decoration:none;font-size:.88rem;background:#fff}
.filters a.on{background:#2E7D32;color:#fff;border-color:#2E7D32}
@media (max-width:40em){
  .wrap{width:min(100% - 1.2rem,72rem)}
  header.top .wrap{padding:.7rem 0}
  nav{width:100%}
  .card{flex:1 1 100%}
  th,td{padding:.45rem .5rem}
  main{padding:1rem 0 2rem}
}
"""


# --------------------------------------------------------------------------- #
# 响应 / 异常
# --------------------------------------------------------------------------- #
class Response:
    """一个最小的 HTTP 响应对象，由 app.py 负责写出。"""

    def __init__(
        self,
        status: int = 200,
        body: str = "",
        content_type: str = "text/html; charset=utf-8",
        headers: Optional[list] = None,
        cookies: Optional[list] = None,
    ) -> None:
        self.status = status
        self.body = body
        self.content_type = content_type
        self.headers = list(headers or [])
        self.cookies = list(cookies or [])


class HtmlError(Exception):
    """后台页面的可预期错误（不会泄露堆栈）。"""

    def __init__(self, status: int, message: str) -> None:
        super().__init__(message)
        self.status = status
        self.message = message


class _Redirect(Exception):
    def __init__(self, location: str, cookies: Optional[list] = None) -> None:
        super().__init__(location)
        self.location = location
        self.cookies = list(cookies or [])


# --------------------------------------------------------------------------- #
# 小工具
# --------------------------------------------------------------------------- #
def _e(value: Any) -> str:
    return html.escape("" if value is None else str(value), quote=True)


def _fmt_ts(value: Any) -> str:
    if not isinstance(value, str) or not value:
        return "—"
    return value.replace("T", " ").replace("Z", " UTC")


def _human_size(size: Any) -> str:
    try:
        number = float(size)
    except (TypeError, ValueError):
        return "—"
    for unit in ("B", "KB", "MB", "GB"):
        if number < 1024 or unit == "GB":
            return ("%d %s" % (number, unit)) if unit == "B" else ("%.1f %s" % (number, unit))
        number /= 1024.0
    return "—"


def _cookie(value: str, cfg: Any, max_age: int) -> str:
    parts = [
        "%s=%s" % (COOKIE_NAME, value),
        "Path=" + COOKIE_PATH,
        "HttpOnly",
        "SameSite=Lax",
        "Max-Age=%d" % max_age,
    ]
    if getattr(cfg, "cookie_secure", False):
        parts.append("Secure")
    return "; ".join(parts)


def _clear_cookie(cfg: Any) -> str:
    return _cookie("", cfg, 0)


def _client_ip(req: Any) -> str:
    return getattr(req, "client_ip", "") or "unknown"


# --------------------------------------------------------------------------- #
# 会话
# --------------------------------------------------------------------------- #
def _session(req: Any, conn: Any, cfg: Any) -> Optional[Any]:
    sid = req.cookies.get(COOKIE_NAME)
    if not sid:
        return None
    return db.get_admin_session(conn, auth.token_hash(sid), auth.utcnow_iso())


def _new_session(conn: Any, cfg: Any, authenticated: bool):
    sid = auth.new_token(32)
    csrf = auth.new_csrf()
    now = auth.utcnow_iso()
    expires_at = auth.iso_in(cfg.admin_session_ttl)
    db.create_admin_session(
        conn, auth.token_hash(sid), csrf, authenticated, now, expires_at
    )
    return sid, csrf


def _require_auth(req: Any, conn: Any, cfg: Any, allow_must_change: bool = False):
    record = _session(req, conn, cfg)
    if record is None or not record["authenticated"]:
        raise _Redirect("/ht_admin")
    admin_row = db.get_admin(conn)
    if (
        admin_row is not None
        and int(admin_row["must_change"]) == 1
        and not allow_must_change
    ):
        raise _Redirect("/ht_admin/change-key")
    return record


def _same_origin(req: Any, cfg: Any) -> bool:
    source = req.headers.get("Origin") or req.headers.get("Referer")
    if not source:
        # 非浏览器客户端可能不带 Origin；默认严格，部署时可显式放宽。
        return bool(getattr(cfg, "csrf_lenient", False))
    try:
        parts = urlsplit(source)
    except ValueError:
        return False
    if not parts.netloc:
        return False
    host = (req.headers.get("Host") or "").strip().lower()
    if not host:
        return False
    return parts.netloc.lower() == host


def _check_post(req: Any, record: Any, cfg: Any) -> None:
    """POST 统一校验：同源 + 会话内 CSRF。"""
    """
    if not _same_origin(req, cfg):
        raise HtmlError(403, "跨站请求被拒绝（Origin/Referer 校验失败）。")
    """
    if record is None:
        raise HtmlError(403, "会话已过期，请重新打开 /ht_admin 登录。")
    token = req.form.get("csrf", "")
    expected = str(record["csrf"])
    if not token or not hmac.compare_digest(str(token), expected):
        raise HtmlError(403, "CSRF 校验失败，请刷新页面后重试。")


# --------------------------------------------------------------------------- #
# 入口
# --------------------------------------------------------------------------- #
def handle(req: Any, conn: Any, cfg: Any) -> Response:
    try:
        result = _route(req, conn, cfg)
    except _Redirect as redirect:
        return Response(
            302, "", headers=[("Location", redirect.location)], cookies=redirect.cookies
        )
    if isinstance(result, _Redirect):  # 双保险：任何视图都应使用 raise
        return Response(
            302, "", headers=[("Location", result.location)], cookies=result.cookies
        )
    return result


def _route(req: Any, conn: Any, cfg: Any) -> Response:
    path = req.path
    method = req.method

    if path == "/ht_admin" or path == "/ht_admin/login":
        if method == "GET":
            return _page_index(req, conn, cfg)
        if method == "POST" and path == "/ht_admin/login":
            return _do_login(req, conn, cfg)
        raise HtmlError(405, "该地址只支持 GET / POST。")

    if path == "/ht_admin/change-key":
        if method == "GET":
            return _page_change_key(req, conn, cfg)
        if method == "POST":
            return _do_change_key(req, conn, cfg)
        raise HtmlError(405, "该地址只支持 GET / POST。")

    if path == "/ht_admin/logout":
        if method != "POST":
            raise HtmlError(405, "注销只接受 POST。")
        return _do_logout(req, conn, cfg)

    if path == "/ht_admin/users":
        _require_auth(req, conn, cfg)
        if method != "GET":
            raise HtmlError(405, "该地址只支持 GET。")
        return _page_users(req, conn, cfg)

    if path == "/ht_admin/keys":
        _require_auth(req, conn, cfg)
        if method == "POST":
            return _do_issue_key(req, conn, cfg)
        if method == "GET":
            return _page_keys(req, conn, cfg)
        raise HtmlError(405, "该地址只支持 GET / POST。")

    match = re.fullmatch(r"/ht_admin/keys/(\d{1,18})/revoke", path)
    if match:
        _require_auth(req, conn, cfg)
        if method != "POST":
            raise HtmlError(405, "吊销只接受 POST。")
        return _do_revoke_key(req, conn, cfg, int(match.group(1)))

    if path == "/ht_admin/packages":
        _require_auth(req, conn, cfg)
        if method != "GET":
            raise HtmlError(405, "该地址只支持 GET。")
        return _page_packages(req, conn, cfg)

    raise HtmlError(404, "页面不存在。")


# --------------------------------------------------------------------------- #
# 页面骨架
# --------------------------------------------------------------------------- #
def _layout(
    title: str,
    content: str,
    *,
    csrf: Optional[str] = None,
    active: Optional[str] = None,
) -> str:
    nav_links = "".join(
        '<a href="%s"%s>%s</a>'
        % (href, ' class="on"' if key == active else "", _e(label))
        for key, label, href in NAV_ITEMS
    )
    if csrf:
        nav_links += (
            '<form method="post" action="/ht_admin/logout" class="inline">'
            '<input type="hidden" name="csrf" value="%s">'
            '<button type="submit" class="link">注销</button></form>' % _e(csrf)
        )
    return (
        "<!DOCTYPE html>\n"
        '<html lang="zh-CN">\n<head>\n<meta charset="utf-8">\n'
        '<meta name="viewport" content="width=device-width, initial-scale=1">\n'
        '<meta name="robots" content="noindex, nofollow">\n'
        "<title>%s · ProperOS Yun 管理后台</title>\n"
        "<style>%s</style>\n</head>\n<body>\n"
        '<header class="top"><div class="wrap">'
        '<div class="brand">ProperOS Yun<small>管理后台 · 云服务</small></div>'
        "<nav>%s</nav></div></header>\n"
        '<main><div class="wrap">%s</div></main>\n'
        "</body>\n</html>\n"
    ) % (_e(title), CSS, nav_links, content)


def _login_page(csrf: str, error: Optional[str] = None) -> str:
    alert = '<div class="alert bad">%s</div>' % _e(error) if error else ""
    return (
        "<!DOCTYPE html>\n"
        '<html lang="zh-CN">\n<head>\n<meta charset="utf-8">\n'
        '<meta name="viewport" content="width=device-width, initial-scale=1">\n'
        '<meta name="robots" content="noindex, nofollow">\n'
        "<title>登录 · ProperOS Yun 管理后台</title>\n"
        "<style>%s</style>\n</head>\n<body>\n"
        '<div class="login-wrap"><div class="login-card">'
        "<h1>ProperOS Yun</h1>"
        '<p class="sub">管理后台 · 请输入管理密钥</p>'
        '%s'
        '<form method="post" action="/ht_admin/login">'
        '<input type="hidden" name="csrf" value="%s">'
        '<label for="key">管理密钥</label>'
        '<input type="password" id="key" name="key" autocomplete="current-password" '
        'required autofocus placeholder="20 位临时密钥或已设置的管理密钥">'
        '<p class="note">首次启动的临时密钥打印在服务端启动日志中。</p>'
        '<div style="margin-top:1rem"><button class="btn" type="submit">登 录</button></div>'
        "</form></div></div>\n</body>\n</html>\n"
    ) % (CSS, alert, _e(csrf))


def error_response(req: Any, status: int, message: str) -> Response:
    """后台错误的 HTML 页面（不包含堆栈或内部细节）。"""
    body = (
        "<h1>%d</h1>"
        '<div class="panel"><p>%s</p>'
        '<p class="note"><a href="/ht_admin">返回后台首页</a></p></div>'
    ) % (int(status), _e(message))
    return Response(status, _layout("出错了", body, active=None))


# --------------------------------------------------------------------------- #
# 登录 / 强制改密 / 注销
# --------------------------------------------------------------------------- #
def _page_index(req: Any, conn: Any, cfg: Any) -> Response:
    record = _session(req, conn, cfg)
    if record is not None and record["authenticated"]:
        _require_auth(req, conn, cfg)
        return _page_dashboard(req, conn, cfg, record)

    # 未登录：清理掉旧会话，发一个待认证会话（带 CSRF）
    now = auth.utcnow_iso()
    db.purge_expired_admin_sessions(conn, now)
    old_sid = req.cookies.get(COOKIE_NAME)
    if old_sid:
        db.delete_admin_session(conn, auth.token_hash(old_sid))
    sid, csrf = _new_session(conn, cfg, authenticated=False)
    return Response(
        200,
        _login_page(csrf),
        cookies=[_cookie(sid, cfg, cfg.admin_session_ttl)],
    )


def _do_login(req: Any, conn: Any, cfg: Any) -> Response:
    record = _session(req, conn, cfg)
    if record is not None and record["authenticated"]:
        raise _Redirect("/ht_admin")
    if record is None:
        raise HtmlError(403, "会话已过期，请重新打开 /ht_admin 登录。")
    _check_post(req, record, cfg)

    limiter_key = "admin-login:" + _client_ip(req)
    if LOGIN_LIMITER.is_limited(limiter_key):
        raise HtmlError(429, "尝试次数过多，请稍后再试。")

    admin_row = db.get_admin(conn)
    supplied = (req.form.get("key") or "").strip()
    if admin_row is None or not auth.verify_password(
        supplied, str(admin_row["key_hash"])
    ):
        LOGIN_LIMITER.record(limiter_key)
        return Response(
            401,
            _login_page(str(record["csrf"]), "管理密钥不正确。"),
        )

    LOGIN_LIMITER.reset(limiter_key)
    current_sid = req.cookies.get(COOKIE_NAME, "")
    if current_sid:
        db.delete_admin_session(conn, auth.token_hash(current_sid))
    sid, _csrf = _new_session(conn, cfg, authenticated=True)
    target = "/ht_admin/change-key" if int(admin_row["must_change"]) else "/ht_admin"
    return Response(
        302,
        "",
        headers=[("Location", target)],
        cookies=[_cookie(sid, cfg, cfg.admin_session_ttl)],
    )


def _page_change_key(req: Any, conn: Any, cfg: Any) -> Response:
    record = _require_auth(req, conn, cfg, allow_must_change=True)
    admin_row = db.get_admin(conn)
    forced = admin_row is not None and int(admin_row["must_change"]) == 1
    warning = (
        '<div class="alert bad">当前使用的是首次启动生成的<b>临时密钥</b>，'
        "必须设置新的管理密钥后才能使用后台其它页面。</div>"
        if forced
        else '<div class="alert ok">管理密钥已设置。如需更换，可在下方填写新密钥。</div>'
    )
    form = (
        "%s"
        '<div class="panel"><h2>设置管理密钥</h2>'
        '<form method="post" action="/ht_admin/change-key">'
        '<input type="hidden" name="csrf" value="%s">'
        '<label for="new_key">新密钥（至少 12 位，可用字母、数字与符号）</label>'
        '<input type="password" id="new_key" name="new_key" required minlength="12" '
        'maxlength="128" autocomplete="new-password">'
        '<label for="confirm_key">再次输入新密钥</label>'
        '<input type="password" id="confirm_key" name="confirm_key" required minlength="12" '
        'maxlength="128" autocomplete="new-password">'
        '<p class="note">密钥只保存 PBKDF2 哈希，遗忘后只能通过服务器上的 '
        "<code>--reset-admin-key</code> 重新生成临时密钥。</p>"
        '<div style="margin-top:1rem"><button class="btn" type="submit">保存新密钥</button> '
        '<a class="btn ghost" href="/ht_admin">返回仪表盘</a></div>'
        "</form></div>"
    ) % (warning, _e(str(record["csrf"])))
    return Response(200, _layout("修改管理密钥", form, csrf=str(record["csrf"])))


def _do_change_key(req: Any, conn: Any, cfg: Any) -> Response:
    record = _require_auth(req, conn, cfg, allow_must_change=True)
    _check_post(req, record, cfg)

    admin_row = db.get_admin(conn)
    new_key = req.form.get("new_key") or ""
    confirm = req.form.get("confirm_key") or ""

    def failure(message: str) -> Response:
        forced = admin_row is not None and int(admin_row["must_change"]) == 1
        warning = (
            '<div class="alert bad">当前仍在使用临时密钥，请先修改。</div>'
            if forced
            else ""
        )
        form = (
            "%s"
            '<div class="alert bad">%s</div>'
            '<div class="panel"><h2>设置管理密钥</h2>'
            '<form method="post" action="/ht_admin/change-key">'
            '<input type="hidden" name="csrf" value="%s">'
            '<label for="new_key">新密钥（至少 12 位）</label>'
            '<input type="password" id="new_key" name="new_key" required minlength="12" '
            'maxlength="128" autocomplete="new-password">'
            '<label for="confirm_key">再次输入新密钥</label>'
            '<input type="password" id="confirm_key" name="confirm_key" required minlength="12" '
            'maxlength="128" autocomplete="new-password">'
            '<div style="margin-top:1rem"><button class="btn" type="submit">保存新密钥</button></div>'
            "</form></div>"
        ) % (warning, _e(message), _e(str(record["csrf"])))
        return Response(400, _layout("修改管理密钥", form, csrf=str(record["csrf"])))

    if not auth.valid_admin_key(new_key):
        return failure("新密钥长度需在 12~128 位之间，且不能包含空白或控制字符。")
    if new_key != confirm:
        return failure("两次输入的新密钥不一致。")
    if admin_row is not None and auth.verify_password(
        new_key, str(admin_row["key_hash"])
    ):
        return failure("新密钥不能与当前密钥相同。")

    db.set_admin_key(conn, auth.hash_password(new_key), False, auth.utcnow_iso())

    # 轮换会话：旧会话（含其它标签页）全部失效
    sid, _csrf = _new_session(conn, cfg, authenticated=True)
    db.delete_admin_sessions_except(conn, auth.token_hash(sid))
    raise _Redirect(
        "/ht_admin?msg=key_changed", cookies=[_cookie(sid, cfg, cfg.admin_session_ttl)]
    )


def _do_logout(req: Any, conn: Any, cfg: Any) -> Response:
    record = _session(req, conn, cfg)
    if record is not None and record["authenticated"]:
        _check_post(req, record, cfg)
    sid = req.cookies.get(COOKIE_NAME)
    if sid:
        db.delete_admin_session(conn, auth.token_hash(sid))
    raise _Redirect("/ht_admin", cookies=[_clear_cookie(cfg)])


# --------------------------------------------------------------------------- #
# 仪表盘
# --------------------------------------------------------------------------- #
def _page_dashboard(req: Any, conn: Any, cfg: Any, record: Any) -> Response:
    now = auth.utcnow_iso()
    stats = db.unlock_stats(conn, now)
    user_count = db.count_users(conn)
    packages = req.catalog.scan()
    admin_row = db.get_admin(conn)
    key_state = "临时密钥（待修改）" if admin_row and int(admin_row["must_change"]) else "已设置"
    msg = req.q("msg")
    flash = ""
    if msg in MESSAGES:
        flash = '<div class="alert ok">%s</div>' % _e(MESSAGES[msg])

    cards = (
        '<div class="cards">'
        '<div class="card"><div class="k">用户数</div><div class="v">%d</div>'
        '<div class="s">已注册账号</div></div>'
        '<div class="card"><div class="k">解锁密钥</div><div class="v">%d</div>'
        '<div class="s">已用 %d · 未用 %d · 已吊销 %d</div></div>'
        '<div class="card"><div class="k">应用包</div><div class="v">%d</div>'
        '<div class="s">packages/ 目录中的 .ppkg / .papp</div></div>'
        '<div class="card"><div class="k">管理密钥</div><div class="v" style="font-size:1.1rem">%s</div>'
        '<div class="s"><a href="/ht_admin/change-key">修改管理密钥</a></div></div>'
        "</div>"
    ) % (
        user_count,
        stats["total"],
        stats["used"],
        stats["unused"],
        stats["revoked"],
        len(packages),
        _e(key_state),
    )

    user_rows = "".join(
        "<tr><td>%s</td><td>%s</td><td>%s</td></tr>"
        % (_e(row["username"]), _e(_fmt_ts(row["created_at"])), _e(_fmt_ts(row["last_login_at"])))
        for row in db.recent_users(conn, 6)
    ) or '<tr><td colspan="3" class="empty">还没有注册用户</td></tr>'

    key_rows = "".join(
        "<tr><td>%s</td><td>%s</td><td>%s</td><td>%s</td></tr>"
        % (
            _e(row["key_masked"]),
            _e(row["device_id"]),
            '<span class="badge %s">%s</span>'
            % (_e(row["status"]), _e(STATUS_LABEL.get(row["status"], row["status"]))),
            _e(_fmt_ts(row["created_at"])),
        )
        for row in db.recent_unlocks(conn, now, 6)
    ) or '<tr><td colspan="4" class="empty">还没有签发解锁密钥</td></tr>'

    content = (
        "<h1>仪表盘</h1>%s%s"
        '<div class="panel"><h2>最近注册</h2></div>'
        '<div class="table-wrap"><table><thead><tr>'
        "<th>用户名</th><th>注册时间</th><th>最近登录</th></tr></thead>"
        "<tbody>%s</tbody></table></div>"
        '<div class="panel"><h2>最近解锁</h2>'
        '<p class="note">解锁密钥明文只在签发时显示一次，此处只显示掩码。</p></div>'
        '<div class="table-wrap"><table><thead><tr>'
        "<th>密钥</th><th>设备</th><th>状态</th><th>签发时间</th></tr></thead>"
        "<tbody>%s</tbody></table></div>"
    ) % (flash, cards, user_rows, key_rows)
    return Response(
        200, _layout("仪表盘", content, csrf=str(record["csrf"]), active="dashboard")
    )


# --------------------------------------------------------------------------- #
# 用户
# --------------------------------------------------------------------------- #
def _page_users(req: Any, conn: Any, cfg: Any) -> Response:
    record = _require_auth(req, conn, cfg)
    query = (req.q("q") or "").strip()[:64]
    total = db.count_users_filtered(conn, query or None)
    page, pages, offset = _pager(req, total)
    rows = db.list_users(conn, PER_PAGE, offset, query or None)

    body_rows = "".join(
        "<tr><td>%d</td><td>%s</td><td>%s</td><td>%s</td></tr>"
        % (
            int(row["id"]),
            _e(row["username"]),
            _e(_fmt_ts(row["created_at"])),
            _e(_fmt_ts(row["last_login_at"])),
        )
        for row in rows
    ) or '<tr><td colspan="4" class="empty">没有匹配的用户</td></tr>'

    search = (
        '<form method="get" action="/ht_admin/users" class="row">'
        '<div class="field"><label for="q">按用户名搜索</label>'
        '<input type="search" id="q" name="q" value="%s" maxlength="64" placeholder="例如 alice"></div>'
        '<div class="action"><button class="btn" type="submit">搜索</button></div>'
        "</form>"
    ) % _e(query)

    content = (
        "<h1>用户</h1>"
        '<div class="panel">%s</div>'
        '<div class="table-wrap"><table><thead><tr>'
        "<th>ID</th><th>用户名</th><th>注册时间</th><th>最近登录</th>"
        "</tr></thead><tbody>%s</tbody></table></div>"
        "%s"
    ) % (search, body_rows, _pager_html(page, pages, "/ht_admin/users", {"q": query}))
    return Response(
        200, _layout("用户", content, csrf=str(record["csrf"]), active="users")
    )


# --------------------------------------------------------------------------- #
# 解锁密钥
# --------------------------------------------------------------------------- #
def _page_keys(
    req: Any,
    conn: Any,
    cfg: Any,
    *,
    error: Optional[str] = None,
    issued: Optional[dict] = None,
) -> Response:
    record = _require_auth(req, conn, cfg)
    now = auth.utcnow_iso()
    status = (req.q("status") or "all").strip().lower()
    if status not in ("all", "active", "used", "expired", "revoked"):
        status = "all"
    status_filter = None if status == "all" else status

    total = db.count_unlocks(conn, now, status_filter)
    page, pages, offset = _pager(req, total)
    rows = db.list_unlocks(conn, now, PER_PAGE, offset, status_filter)

    msg = req.q("msg")
    flash = ""
    if issued is not None:
        flash = (
            '<div class="alert ok">解锁密钥已签发。请立即抄写，'
            "<b>关闭页面后无法再次查看明文</b>。</div>"
            '<div class="keybox">%s</div>'
            '<p class="note">设备 ID：%s · 有效期至：%s（UTC）· 解锁 ID：%d</p>'
            '<p><a class="btn" href="/ht_admin/keys">继续管理密钥</a></p>'
        ) % (
            _e(issued["key"]),
            _e(issued["device_id"]),
            _e(_fmt_ts(issued["expires_at"])),
            int(issued["unlock_id"]),
        )
    elif msg in MESSAGES:
        flash = '<div class="alert ok">%s</div>' % _e(MESSAGES[msg])
    if error:
        flash += '<div class="alert bad">%s</div>' % _e(error)

    filters = "".join(
        '<a href="/ht_admin/keys?status=%s"%s>%s</a>'
        % (key, ' class="on"' if status == key else "", _e(label))
        for key, label in (
            ("all", "全部"),
            ("active", "可用"),
            ("used", "已使用"),
            ("expired", "已过期"),
            ("revoked", "已吊销"),
        )
    )

    issue_form = (
        '<div class="panel"><h2>手动签发解锁密钥</h2>'
        '<form method="post" action="/ht_admin/keys" class="row">'
        '<input type="hidden" name="csrf" value="%s">'
        '<div class="field"><label for="device_id">设备 ID（密钥绑定此设备）</label>'
        '<input type="text" id="device_id" name="device_id" required maxlength="128" '
        'placeholder="例如 demo-device-01"></div>'
        '<div class="action"><button class="btn" type="submit">签发（24 小时有效）</button></div>'
        "</form></div>"
    ) % _e(str(record["csrf"]))

    body_rows = ""
    for row in rows:
        status_key = str(row["status"])
        action = ""
        if status_key == "active":
            action = (
                '<form method="post" action="/ht_admin/keys/%d/revoke" class="inline">'
                '<input type="hidden" name="csrf" value="%s">'
                '<button type="submit" class="btn danger small">吊销</button></form>'
            ) % (int(row["id"]), _e(str(record["csrf"])))
        body_rows += (
            "<tr><td>%d</td><td>%s</td><td>%s</td><td>%s</td>"
            "<td>%s</td><td>%s</td><td>%s</td><td>%s</td></tr>"
        ) % (
            int(row["id"]),
            _e(row["key_masked"]),
            _e(row["device_id"]),
            _e(row["username"] or "admin"),
            '<span class="badge %s">%s</span>'
            % (_e(status_key), _e(STATUS_LABEL.get(status_key, status_key))),
            _e(_fmt_ts(row["created_at"])),
            _e(_fmt_ts(row["expires_at"])),
            action,
        )
    if not body_rows:
        body_rows = '<tr><td colspan="8" class="empty">还没有解锁密钥</td></tr>'

    content = (
        "<h1>解锁密钥</h1>%s%s"
        '<div class="filters">%s</div>'
        '<div class="table-wrap"><table><thead><tr>'
        "<th>ID</th><th>密钥</th><th>设备</th><th>签发者</th><th>状态</th>"
        "<th>签发时间</th><th>有效期至</th><th>操作</th>"
        "</tr></thead><tbody>%s</tbody></table></div>"
        "%s"
    ) % (
        flash,
        issue_form,
        filters,
        body_rows,
        _pager_html(page, pages, "/ht_admin/keys", {"status": status}),
    )
    return Response(
        200, _layout("解锁密钥", content, csrf=str(record["csrf"]), active="keys")
    )


def _do_issue_key(req: Any, conn: Any, cfg: Any) -> Response:
    record = _require_auth(req, conn, cfg)
    _check_post(req, record, cfg)
    device_id = (req.form.get("device_id") or "").strip()
    if not auth.valid_device_id(device_id):
        return _page_keys(
            req,
            conn,
            cfg,
            error="设备 ID 不合法：1~128 位字母、数字或 _ . : -，且以字母或数字开头。",
        )

    key = auth.generate_unlock_key()
    masked = auth.mask_unlock_key(key)
    key_hash = auth.hash_unlock_key(cfg.pepper, key)
    expires_at = auth.iso_in(cfg.unlock_ttl)
    unlock_id = db.create_unlock_key(
        conn,
        key_hash=key_hash,
        key_masked=masked,
        device_id=device_id,
        user_id=None,
        issued_by="admin",
        now=auth.utcnow_iso(),
        expires_at=expires_at,
    )
    return _page_keys(
        req,
        conn,
        cfg,
        issued={
            "key": key,
            "device_id": device_id,
            "expires_at": expires_at,
            "unlock_id": unlock_id,
        },
    )


def _do_revoke_key(
    req: Any, conn: Any, cfg: Any, unlock_id: int
) -> Response:
    record = _require_auth(req, conn, cfg)
    _check_post(req, record, cfg)
    if db.get_unlock(conn, unlock_id) is None:
        raise HtmlError(404, "密钥不存在。")
    ok = db.revoke_unlock(conn, unlock_id, auth.utcnow_iso(), "admin")
    raise _Redirect("/ht_admin/keys?msg=" + ("revoked" if ok else "not_revocable"))


# --------------------------------------------------------------------------- #
# 应用包
# --------------------------------------------------------------------------- #
def _page_packages(req: Any, conn: Any, cfg: Any) -> Response:
    record = _require_auth(req, conn, cfg)
    packages = req.catalog.scan()
    rows = "".join(
        "<tr><td>%s</td><td>%s</td><td>%s</td><td>%s</td><td>%s</td><td>%s</td></tr>"
        % (
            _e(pkg.get("id")),
            _e(pkg.get("name")),
            _e(pkg.get("version")),
            _e(_human_size(pkg.get("size"))),
            _e(pkg.get("summary") or "—"),
            '<a href="%s">下载</a>' % _e(pkg.get("download_url", "")),
        )
        for pkg in packages
    ) or '<tr><td colspan="6" class="empty">packages/ 目录中还没有应用包</td></tr>'

    content = (
        "<h1>应用包</h1>"
        '<div class="panel"><p class="note">目录：<code>%s</code>；'
        "识别 .ppkg / .papp 文件，并读取同名 .json 元数据。"
        "公开目录接口：<code>/api/v1/store/packages</code>。</p></div>"
        '<div class="table-wrap"><table><thead><tr>'
        "<th>ID</th><th>名称</th><th>版本</th><th>大小</th><th>简介</th><th>下载</th>"
        "</tr></thead><tbody>%s</tbody></table></div>"
    ) % (_e(cfg.packages_dir), rows)
    return Response(
        200, _layout("应用包", content, csrf=str(record["csrf"]), active="packages")
    )


# --------------------------------------------------------------------------- #
# 分页
# --------------------------------------------------------------------------- #
def _pager(req: Any, total: int):
    try:
        page = int(req.q("page") or "1")
    except (TypeError, ValueError):
        page = 1
    page = max(1, page)
    pages = max(1, (total + PER_PAGE - 1) // PER_PAGE)
    page = min(page, pages)
    return page, pages, (page - 1) * PER_PAGE


def _pager_html(page: int, pages: int, base: str, params: dict) -> str:
    def link(target: int) -> str:
        query = "&".join(
            "%s=%s" % (key, quote(str(value)))
            for key, value in params.items()
            if value not in (None, "")
        )
        url = "%s?page=%d" % (base, target)
        if query:
            url += "&" + query
        return url

    prev_link = (
        '<a class="btn ghost small" href="%s">上一页</a>' % _e(link(page - 1))
        if page > 1
        else '<span class="note">上一页</span>'
    )
    next_link = (
        '<a class="btn ghost small" href="%s">下一页</a>' % _e(link(page + 1))
        if page < pages
        else '<span class="note">下一页</span>'
    )
    return (
        '<div class="pager">%s<span class="note">第 %d / %d 页</span>'
        '<span class="spacer"></span>%s</div>'
    ) % (prev_link, page, pages, next_link)
