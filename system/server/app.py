#!/usr/bin/env python3
"""ProperOS Yun —— 云端后端（API + 管理后台 /ht_admin）。

只使用 Python 3.11+ 标准库：http.server / sqlite3 / hashlib / hmac /
secrets / json / urllib / threading。

主要路由：
  GET  /health                                      健康检查（公开）
  *    /api/v1/...                                   JSON 公共 API
       ├ register / login / me / password / logout
       ├ unlock/request / unlock/verify
       ├ devices / unlocks
       └ store/packages（目录、版本、下载、上传、我的上传）
  *    /ht_admin...                                管理后台（唯一入口）
  其它任何路径                                      302 -> https://www.520world.top

运行：
  python3 app.py
环境变量：HOST / PORT / PROPEROS_DB / PROPEROS_PACKAGES_DIR 等，见 README.md。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import secrets
import signal
import socketserver
import sqlite3
import sys
import tempfile
import threading
import time
import traceback
from dataclasses import dataclass
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Optional
from urllib.parse import parse_qs, quote, unquote, urlsplit

import admin
import auth
import cdifit
import db

SERVICE = "properos-yun"
VERSION = "1.0.0"
PUBLIC_SITE = "https://www.520world.top"
ACCOUNT_URL = os.environ.get(
    "PROPEROS_ACCOUNT_URL", "https://www.520world.top/account.html"
)
OAUTH_STATES: dict = {}
OAUTH_STATE_TTL = 600


def _mirror_name(nickname: str, email: str) -> str:
    """把 Cdifit 邮箱映射成本地唯一用户名。

    不能只用昵称：两个 Cdifit 用户可能同名，会共用本地镜像账户。
    这里以邮箱为唯一键并附加哈希后缀；昵称只用于界面展示。
    """
    del nickname  # 展示名不参与唯一键
    digest = hashlib.sha256(email.strip().lower().encode("utf-8")).hexdigest()[:8]
    local = (email.split("@", 1)[0] or "cdifit").strip().lower()
    clean = "".join(ch if (ch.isalnum() or ch in "_.-") else "_" for ch in local)
    clean = clean.strip("._-")[:18] or "cdifit"
    name = "%s_%s" % (clean, digest)
    if not name[0].isalpha():
        name = "cdifit_" + name
    name = name[:32]
    if not auth.valid_username(name):
        name = "cdifit_" + hashlib.sha256(email.encode("utf-8")).hexdigest()[:16]
    return name


def _remember_state(state: str, redirect: str) -> None:
    now = time.time()
    for key in [k for k, (ts, _r) in OAUTH_STATES.items() if now - ts > OAUTH_STATE_TTL]:
        OAUTH_STATES.pop(key, None)
    OAUTH_STATES[state] = (now, redirect)


def _take_state(state: str):
    entry = OAUTH_STATES.pop(state, None)
    if not entry:
        return None
    ts, redirect = entry
    if time.time() - ts > OAUTH_STATE_TTL:
        return None
    return redirect


def _safe_account_redirect(raw: str) -> str:
    """只允许回跳官网账户页，避免被当成开放重定向。"""
    allowed = {ACCOUNT_URL, PUBLIC_SITE, PUBLIC_SITE + "/"}
    if raw in allowed or raw.startswith(PUBLIC_SITE + "/"):
        return raw
    return ACCOUNT_URL

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_DB = os.path.join(BASE_DIR, "properos.db")
DEFAULT_PACKAGES_DIR = os.path.join(BASE_DIR, "packages")
DEFAULT_UPLOADS_DIR = os.path.join(BASE_DIR, "uploads")

MAX_JSON_BODY = 256 * 1024
MAX_FORM_BODY = 64 * 1024
MAX_PATH_LENGTH = 2048
MAX_PENDING_UPLOADS = 20
MAX_PACKAGE_CATEGORIES = 10

DEFAULT_PORT = 9790
DEFAULT_TOKEN_TTL_HOURS = 24 * 7
DEFAULT_ADMIN_SESSION_HOURS = 8
DEFAULT_UNLOCK_HOURS = 24

# 失败限流（进程内）：普通登录 / 解锁校验 / 修改密码
LOGIN_LIMITER = auth.RateLimiter(limit=12, window_seconds=300.0)
VERIFY_LIMITER = auth.RateLimiter(limit=30, window_seconds=300.0)
PASSWORD_LIMITER = auth.RateLimiter(limit=10, window_seconds=600.0)


# --------------------------------------------------------------------------- #
# 配置
# --------------------------------------------------------------------------- #
def _env_int(name: str, default: int, minimum: int, maximum: int) -> int:
    raw = os.environ.get(name)
    if raw is None or not str(raw).strip():
        return default
    try:
        value = int(str(raw).strip())
    except ValueError:
        raise SystemExit("[properos-yun] 环境变量 %s 必须是整数" % name)
    if not (minimum <= value <= maximum):
        raise SystemExit(
            "[properos-yun] 环境变量 %s 必须在 %d~%d 之间" % (name, minimum, maximum)
        )
    return value


def _env_bool(name: str, default: bool = False) -> bool:
    raw = os.environ.get(name)
    if raw is None or not str(raw).strip():
        return default
    return str(raw).strip().lower() in ("1", "true", "yes", "on")


@dataclass
class Config:
    host: str = "0.0.0.0"
    port: int = DEFAULT_PORT
    db_path: str = DEFAULT_DB
    packages_dir: str = DEFAULT_PACKAGES_DIR
    uploads_dir: str = DEFAULT_UPLOADS_DIR
    upload_max_bytes: int = 128 * 1024 * 1024
    token_ttl: int = DEFAULT_TOKEN_TTL_HOURS * 3600
    admin_session_ttl: int = DEFAULT_ADMIN_SESSION_HOURS * 3600
    unlock_ttl: int = DEFAULT_UNLOCK_HOURS * 3600
    cookie_secure: bool = False
    trust_proxy: bool = False
    csrf_lenient: bool = False
    bootstrap_admin_key: Optional[str] = None
    pepper: str = ""

    @classmethod
    def from_env(cls) -> "Config":
        host = (os.environ.get("HOST") or "").strip() or "0.0.0.0"
        if any(char in host for char in ("/", " ")):
            raise SystemExit("[properos-yun] HOST 不是合法的监听地址")
        db_path = os.path.abspath(
            os.environ.get("PROPEROS_DB") or DEFAULT_DB
        )
        packages_dir = os.path.abspath(
            os.environ.get("PROPEROS_PACKAGES_DIR") or DEFAULT_PACKAGES_DIR
        )
        uploads_dir = os.path.abspath(
            os.environ.get("PROPEROS_UPLOADS_DIR") or DEFAULT_UPLOADS_DIR
        )
        bootstrap = (os.environ.get("PROPEROS_BOOTSTRAP_ADMIN_KEY") or "").strip()
        return cls(
            host=host,
            port=_env_int("PORT", DEFAULT_PORT, 0, 65535),
            db_path=db_path,
            packages_dir=packages_dir,
            uploads_dir=uploads_dir,
            upload_max_bytes=_env_int(
                "PROPEROS_UPLOAD_MAX_MB", 128, 1, 4096
            )
            * 1024
            * 1024,
            token_ttl=_env_int(
                "PROPEROS_TOKEN_TTL_HOURS", DEFAULT_TOKEN_TTL_HOURS, 0, 24 * 365
            )
            * 3600,
            admin_session_ttl=_env_int(
                "PROPEROS_ADMIN_SESSION_HOURS", DEFAULT_ADMIN_SESSION_HOURS, 0, 24 * 30
            )
            * 3600,
            unlock_ttl=_env_int("PROPEROS_UNLOCK_HOURS", DEFAULT_UNLOCK_HOURS, 0, 24 * 30)
            * 3600,
            cookie_secure=_env_bool("PROPEROS_COOKIE_SECURE", False),
            trust_proxy=_env_bool("PROPEROS_TRUST_PROXY", False),
            csrf_lenient=_env_bool("PROPEROS_CSRF_LENIENT", False),
            bootstrap_admin_key=bootstrap or None,
        )


# --------------------------------------------------------------------------- #
# 请求 / 错误
# --------------------------------------------------------------------------- #
class ApiError(Exception):
    """API 的可预期错误，最终统一序列化为 JSON。"""

    def __init__(
        self,
        status: int,
        code: str,
        message: str,
        headers: Optional[list] = None,
    ) -> None:
        super().__init__(message)
        self.status = status
        self.code = code
        self.message = message
        self.headers = list(headers or [])


class Request:
    """传给 admin.handle 的轻量请求视图（duck typing，便于测试）。"""

    def __init__(
        self,
        method: str,
        path: str,
        query: dict,
        headers: Any,
        client_ip: str,
    ) -> None:
        self.method = method
        self.path = path
        self.query = query
        self.headers = headers
        self.client_ip = client_ip
        self.form: dict = {}
        self.cookies: dict = {}
        self.catalog: Any = None

    def q(self, name: str, default: str = "") -> str:
        values = self.query.get(name)
        return values[0] if values else default


def _normalise_path(raw_path: str) -> str:
    if not raw_path:
        return "/"
    path = unquote(raw_path)
    if not path.startswith("/"):
        path = "/" + path
    if len(path) > MAX_PATH_LENGTH:
        raise ApiError(414, "uri_too_long", "请求路径过长")
    while len(path) > 1 and path.endswith("/"):
        path = path[:-1]
    return path


# --------------------------------------------------------------------------- #
# 应用包目录（扫描 packages/，严格按目录清单映射，不拼接用户输入）
# --------------------------------------------------------------------------- #
class PackageCatalog:
    ALLOWED_SUFFIXES = (".ppkg", ".papp")
    ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
    VERSION_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]{0,31}$")
    STEM_RE = re.compile(r"^(.+?)[-_]v?(\d+(?:\.\d+)*)$")
    MAX_META_BYTES = 64 * 1024

    def __init__(self, root: str) -> None:
        self.root = root

    def _read_meta(self, path: str) -> dict:
        try:
            if os.path.getsize(path) > self.MAX_META_BYTES:
                return {}
            with open(path, "r", encoding="utf-8") as handle:
                data = json.load(handle)
        except (OSError, ValueError, UnicodeDecodeError):
            return {}
        return data if isinstance(data, dict) else {}

    def _split_stem(self, stem: str) -> tuple:
        match = self.STEM_RE.match(stem)
        if match:
            return match.group(1), match.group(2)
        return stem, ""

    def scan(self) -> list:
        """返回按 id/version 排序的包清单；目录不存在或不可读时返回空列表。"""
        try:
            names = sorted(os.listdir(self.root))
        except OSError:
            return []

        packages: list = []
        seen: set = set()
        for name in names:
            if name.startswith("."):
                continue
            full_path = os.path.join(self.root, name)
            try:
                if not os.path.isfile(full_path):
                    continue
            except OSError:
                continue
            stem, extension = os.path.splitext(name)
            if extension.lower() not in self.ALLOWED_SUFFIXES:
                continue

            meta = self._read_meta(os.path.join(self.root, stem + ".json"))
            stem_id, stem_version = self._split_stem(stem)

            meta_id = meta.get("id")
            package_id = meta_id.strip() if isinstance(meta_id, str) and meta_id.strip() else stem_id
            meta_version = meta.get("version")
            version = (
                meta_version.strip()
                if isinstance(meta_version, str) and meta_version.strip()
                else (stem_version or "0.0.0")
            )

            if not self.ID_RE.fullmatch(package_id) or not self.VERSION_RE.fullmatch(version):
                sys.stderr.write(
                    "[properos-yun] 跳过非法应用包（id/version 不合法）：%s\n" % name
                )
                continue
            if (package_id, version) in seen:
                sys.stderr.write(
                    "[properos-yun] 跳过重复应用包：%s %s（%s）\n"
                    % (package_id, version, name)
                )
                continue
            seen.add((package_id, version))

            try:
                stat = os.stat(full_path)
            except OSError:
                continue

            entry = {
                "id": package_id,
                "name": str(meta.get("name") or package_id),
                "version": version,
                "summary": str(meta.get("summary") or ""),
                "description": str(meta.get("description") or ""),
                "author": str(meta.get("author") or ""),
                "icon": str(meta.get("icon") or ""),
                "categories": [
                    str(item)
                    for item in (meta.get("categories") or [])
                    if isinstance(item, (str, int, float))
                ]
                if isinstance(meta.get("categories"), list)
                else [],
                "filename": name,
                "size": int(stat.st_size),
                "updated_at": time.strftime(
                    "%Y-%m-%dT%H:%M:%SZ", time.gmtime(stat.st_mtime)
                ),
                "download_url": "/api/v1/store/packages/%s/%s/download"
                % (quote(package_id, safe=""), quote(version, safe="")),
                "path": full_path,
            }
            sha = meta.get("sha256")
            if isinstance(sha, str) and re.fullmatch(r"[0-9a-fA-F]{64}", sha):
                entry["sha256"] = sha.lower()
            packages.append(entry)

        packages.sort(key=lambda item: (item["id"].lower(), item["version"]))
        return packages

    def find(self, package_id: str, version: str) -> Optional[dict]:
        for package in self.scan():
            if package["id"] == package_id and package["version"] == version:
                return package
        return None

    def resolve_path(self, package: dict) -> Optional[str]:
        """把清单里的路径解析成真实文件；必须仍在 packages/ 目录内。"""
        path = package.get("path")
        if not isinstance(path, str) or not path:
            return None
        try:
            root = os.path.realpath(self.root)
            target = os.path.realpath(path)
            if os.path.commonpath((root, target)) != root:
                return None
        except (OSError, ValueError):
            return None
        if not os.path.isfile(target):
            return None
        return target


PUBLIC_PACKAGE_FIELDS = (
    "id",
    "name",
    "version",
    "summary",
    "description",
    "author",
    "icon",
    "categories",
    "filename",
    "size",
    "sha256",
    "updated_at",
    "download_url",
    "download_count",
    "last_downloaded_at",
)


def public_package(package: dict) -> dict:
    return {key: package[key] for key in PUBLIC_PACKAGE_FIELDS if key in package}


def enrich_packages(
    packages: list, stats: dict
) -> list:
    """合并下载统计；没有记录的包补 0，保证客户端字段稳定。"""
    enriched = []
    for package in packages:
        item = public_package(package)
        stat = stats.get((str(item.get("id")), str(item.get("version"))))
        item["download_count"] = int(stat["download_count"]) if stat else 0
        item["last_downloaded_at"] = stat["last_downloaded_at"] if stat else None
        enriched.append(item)
    return enriched


def filter_packages(
    packages: list,
    query: str = "",
    category: str = "",
) -> list:
    """按关键词（id/名称/简介/作者/文件名）与分类过滤，大小写不敏感。"""
    keyword = (query or "").strip().lower()
    wanted = (category or "").strip().lower()
    selected = []
    for package in packages:
        if wanted:
            categories = [
                str(value).strip().lower()
                for value in package.get("categories") or []
            ]
            if wanted not in categories:
                continue
        if keyword:
            haystack = " ".join(
                str(package.get(key) or "")
                for key in ("id", "name", "summary", "description", "author", "filename")
            ).lower()
            if keyword not in haystack:
                continue
        selected.append(package)
    return selected


def audit_safe(
    conn: Any,
    actor_type: str,
    actor: str,
    action: str,
    *,
    target: str = "",
    ip: str = "",
    detail: str = "",
) -> None:
    """写审计日志；失败只打日志，不影响主流程。"""
    try:
        db.add_audit(
            conn,
            auth.utcnow_iso(),
            actor_type,
            actor,
            action,
            target=target,
            ip=ip,
            detail=detail,
        )
    except Exception as exc:  # 审计不阻断业务
        sys.stderr.write("[properos-yun] 审计日志写入失败：%s\n" % exc)


# --------------------------------------------------------------------------- #
# HTTP 服务器
# --------------------------------------------------------------------------- #
class YunServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True
    request_queue_size = 64

    def __init__(
        self,
        address: tuple,
        handler_class: type,
        config: Config,
        catalog: PackageCatalog,
        pepper: str,
    ) -> None:
        self.config = config
        self.catalog = catalog
        self.pepper = pepper
        super().__init__(address, handler_class)

    def server_bind(self) -> None:
        """跳过 HTTPServer 默认的 getfqdn()。

        没有外网/DNS 的机器上反解主机名可能阻塞数十秒，这里直接用监听地址。
        """
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = str(host)
        self.server_port = int(port)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "properos-yun/" + VERSION
    sys_version = ""
    timeout = 30

    # -- 基础方法 ---------------------------------------------------------- #
    def do_GET(self) -> None:  # noqa: N802
        self._handle("GET")

    def do_HEAD(self) -> None:  # noqa: N802
        self._handle("HEAD")

    def do_POST(self) -> None:  # noqa: N802
        self._handle("POST")

    def do_PUT(self) -> None:  # noqa: N802
        self._handle("PUT")

    def do_PATCH(self) -> None:  # noqa: N802
        self._handle("PATCH")

    def do_DELETE(self) -> None:  # noqa: N802
        self._handle("DELETE")

    def do_OPTIONS(self) -> None:  # noqa: N802
        self._handle("OPTIONS")

    # -- 日志：不记录查询串，避免任何敏感信息进日志 -------------------------- #
    def log_message(self, fmt: str, *args: Any) -> None:
        try:
            sys.stderr.write("[properos-yun] " + (fmt % args) + "\n")
            sys.stderr.flush()
        except Exception:
            pass

    def log_request(self, code: Any = "-", size: Any = "-") -> None:
        try:
            path = (self.path or "").split("?", 1)[0]
            sys.stderr.write(
                "[properos-yun] %s %s %s -> %s\n"
                % (self._client_ip(), self.command, path, code)
            )
            sys.stderr.flush()
        except Exception:
            pass

    # -- 分发 -------------------------------------------------------------- #
    def _handle(self, method: str) -> None:
        self._responded = False
        try:
            self._dispatch(method)
        except admin.HtmlError as exc:
            self._safe_admin_error(exc.status, exc.message)
        except ApiError as exc:
            self._safe_json_error(
                exc.status, exc.code, exc.message, headers=exc.headers
            )
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True
        except Exception:  # 兜底：日志留堆栈，响应绝不泄露
            traceback.print_exc()
            self._safe_json_error(500, "internal_error", "服务器内部错误")

    def _dispatch(self, method: str) -> None:
        raw_path = self.path or "/"
        try:
            split = urlsplit(raw_path)
        except ValueError:
            raise ApiError(400, "bad_request", "无法解析请求路径")

        path = _normalise_path(split.path)
        if "\x00" in path:
            raise ApiError(400, "bad_request", "请求路径包含非法字符")
        try:
            query = parse_qs(split.query, keep_blank_values=True, max_num_fields=200)
        except ValueError:
            raise ApiError(400, "bad_request", "查询参数过多")

        request = Request(
            method=method,
            path=path,
            query=query,
            headers=self.headers,
            client_ip=self._client_ip(),
        )
        request.catalog = self.server.catalog

        if path == "/ht_admin" or path.startswith("/ht_admin/"):
            self._handle_admin(request)
            return
        if path == "/health":
            if method not in ("GET", "HEAD"):
                raise ApiError(
                    405,
                    "method_not_allowed",
                    "健康检查只支持 GET",
                    headers=[("Allow", "GET, HEAD")],
                )
            self._send_json(
                200,
                {"ok": True, "service": SERVICE, "version": VERSION},
                head_only=(method == "HEAD"),
            )
            return
        if path.startswith("/api/"):
            if method == "OPTIONS":
                # 官网（www.520world.top）跨域调用账户 API 的预检
                self.send_response(204)
                self.send_header("Access-Control-Allow-Origin",
                                 os.environ.get("PROPEROS_CORS_ORIGIN", "*"))
                self.send_header("Access-Control-Allow-Methods",
                                 "GET, POST, OPTIONS")
                self.send_header("Access-Control-Allow-Headers",
                                 "Content-Type, Authorization")
                self.send_header("Access-Control-Max-Age", "600")
                self.send_header("Vary", "Origin")
                self.send_header("Content-Length", "0")
                self.end_headers()
                self._responded = True
                return
            self._dispatch_api(request)
            return

        # 官网的公开上传页；API 域名上也给一个直达入口
        if path == "/upload":
            self._redirect(PUBLIC_SITE + "/upload")
            return

        # 除 /ht_admin*、/api/*、/health 之外一律回官网
        self._redirect(PUBLIC_SITE)

    # -- 管理后台 ---------------------------------------------------------- #
    def _handle_admin(self, request: Request) -> None:
        head_only = request.method == "HEAD"
        if head_only:
            request.method = "GET"
        if request.method == "POST":
            try:
                request.form = self._read_form()
            except ApiError as exc:
                response = admin.error_response(request, exc.status, exc.message)
                self._send_admin_response(response, False)
                return
        request.cookies = self._parse_cookies()
        config = self.server.config
        with db.session(config.db_path) as conn:
            try:
                response = admin.handle(request, conn, config)
            except admin.HtmlError as exc:
                response = admin.error_response(request, exc.status, exc.message)
        self._send_admin_response(response, head_only)

    # -- API -------------------------------------------------------------- #
    def _dispatch_api(self, request: Request) -> None:
        for pattern, methods, handler_name in API_ROUTES:
            match = pattern.match(request.path)
            if match is None:
                continue
            if request.method not in methods:
                raise ApiError(
                    405,
                    "method_not_allowed",
                    "该接口不支持此方法",
                    headers=[("Allow", ", ".join(sorted(methods)))],
                )
            head_only = request.method == "HEAD"
            getattr(self, handler_name)(request, match, head_only)
            return
        raise ApiError(404, "not_found", "接口不存在")

    # -- API 实现 --------------------------------------------------------- #
    def _api_register(self, request: Request, match: Any, head_only: bool) -> None:
        data = self._read_json()
        password = data.get("password")
        now = auth.utcnow_iso()

        # CDIFIT_MODE=proxy：直接调用 Cloudreve v4 的 POST /api/v4/user 注册，
        # 本地只保存镜像用户与随机密码，绝不保存第三方密码。
        if cdifit.enabled():
            email = data.get("email") or data.get("username")
            if not isinstance(email, str) or "@" not in email:
                raise ApiError(400, "invalid_email", "请输入 Cdifit 邮箱地址")
            email = email.strip().lower()
            if not isinstance(password, str) or not password:
                raise ApiError(400, "invalid_password", "请输入密码")
            try:
                upstream = cdifit.sign_up(
                    email,
                    password,
                    str(data.get("captcha") or ""),
                    str(data.get("ticket") or ""),
                )
            except cdifit.CdifitError as exc:
                if exc.code in cdifit.CAPTCHA_CODES:
                    raise ApiError(400, "captcha_required", exc.message)
                raise ApiError(exc.status, "cdifit_error", exc.message)
            username = _mirror_name(
                str(upstream.get("nickname") or ""),
                str(upstream.get("email") or email),
            )
            with db.session(self.server.config.db_path) as conn:
                user = db.find_user_by_username(conn, username)
                if user is None:
                    db.create_user(
                        conn, username, auth.hash_password(auth.new_token(24)), now
                    )
                    user = db.find_user_by_username(conn, username)
                    audit_safe(
                        conn,
                        "user",
                        username,
                        "user.register",
                        target=email,
                        ip=request.client_ip,
                        detail="cdifit",
                    )
            self._send_json(
                201,
                {
                    "user_id": int(user["id"]),
                    "username": username,
                    "email": email,
                    "activated": upstream.get("status") == "active",
                },
                head_only=head_only,
            )
            return

        username = data.get("username")
        if not auth.valid_username(username):
            raise ApiError(
                400,
                "invalid_username",
                "用户名必须是 3-32 位小写字母、数字或 _ . -",
            )
        if not auth.valid_password(password):
            raise ApiError(400, "invalid_password", "密码至少 8 位（最多 1024 位）")

        with db.session(self.server.config.db_path) as conn:
            try:
                user_id = db.create_user(
                    conn, username, auth.hash_password(password), now
                )
            except sqlite3.IntegrityError:
                raise ApiError(409, "username_taken", "用户名已被占用")
            audit_safe(
                conn,
                "user",
                username,
                "user.register",
                target=username,
                ip=request.client_ip,
            )
        self._send_json(
            201, {"user_id": user_id, "username": username}, head_only=head_only
        )

    def _api_login(self, request: Request, match: Any, head_only: bool) -> None:
        data = self._read_json()
        username = data.get("username") or data.get("email")
        password = data.get("password")
        if not isinstance(username, str) or not isinstance(password, str):
            raise ApiError(400, "invalid_request", "username/email 与 password 必须是字符串")
        limiter_key = "api-login:" + request.client_ip
        if LOGIN_LIMITER.is_limited(limiter_key):
            raise ApiError(429, "too_many_attempts", "尝试次数过多，请稍后再试")
        if not cdifit.enabled() and not auth.valid_password(password):
            raise ApiError(400, "invalid_password", "密码长度不合法")

        now = auth.utcnow_iso()
        config = self.server.config

        # CDIFIT_MODE=proxy：密码交给 www.cdifit.cn（Cloudreve v4）校验，
        # 本地只维护镜像用户与自己的 token，不保存第三方密码。
        if cdifit.enabled():
            account = data.get("email") or data.get("username") or username
            if not isinstance(account, str) or "@" not in account:
                raise ApiError(400, "invalid_email", "Cdifit 登录需要邮箱地址")
            try:
                upstream = cdifit.password_login(
                    account,
                    password,
                    str(data.get("captcha") or ""),
                    str(data.get("ticket") or ""),
                )
            except cdifit.CdifitError as exc:
                if exc.code in cdifit.CAPTCHA_CODES:
                    raise ApiError(400, "captcha_required", exc.message)
                if exc.code == 203 and isinstance(exc.data, str):
                    raise ApiError(
                        428,
                        "requires_2fa",
                        "该 Cdifit 账户启用了两步验证",
                        headers=[("X-2FA-Session", exc.data)],
                    )
                raise ApiError(exc.status, "cdifit_error", exc.message)
            mirror_name = _mirror_name(upstream.get("nickname", ""),
                                       upstream.get("email", account))
            with db.session(config.db_path) as conn:
                user = db.find_user_by_username(conn, mirror_name)
                if user is None:
                    db.create_user(conn, mirror_name,
                                   auth.hash_password(auth.new_token(24)), now)
                    user = db.find_user_by_username(conn, mirror_name)
                token = auth.new_token()
                expires_at = auth.iso_in(config.token_ttl)
                db.purge_expired_tokens(conn, now)
                db.create_api_token(conn, auth.token_hash(token),
                                    int(user["id"]), now, expires_at)
                db.touch_user_login(conn, int(user["id"]), now)
            self._send_json(
                200,
                {"token": token, "expires_at": expires_at, "username": mirror_name},
                head_only=head_only,
            )
            return

        with db.session(config.db_path) as conn:
            user = db.find_user_by_username(conn, username)
            if user is None:
                auth.verify_password(password, auth.dummy_password_hash())
                LOGIN_LIMITER.record(limiter_key)
                raise ApiError(401, "invalid_credentials", "用户名或密码错误")
            if not auth.verify_password(password, str(user["password_hash"])):
                LOGIN_LIMITER.record(limiter_key)
                raise ApiError(401, "invalid_credentials", "用户名或密码错误")
            LOGIN_LIMITER.reset(limiter_key)
            token = auth.new_token()
            expires_at = auth.iso_in(config.token_ttl)
            db.purge_expired_tokens(conn, now)
            db.create_api_token(
                conn, auth.token_hash(token), int(user["id"]), now, expires_at
            )
            db.touch_user_login(conn, int(user["id"]), now)
        self._send_json(
            200, {"token": token, "expires_at": expires_at}, head_only=head_only
        )

    def _api_config(self, request: Request, match: Any, head_only: bool) -> None:
        config = self.server.config
        self._send_json(
            200,
            {
                "cdifit": cdifit.enabled(),
                "register_url": "https://www.cdifit.cn",
                "account_url": ACCOUNT_URL,
                "service": SERVICE,
                "version": VERSION,
                "upload": {
                    "enabled": True,
                    "max_bytes": config.upload_max_bytes,
                    "extensions": list(self.server.catalog.ALLOWED_SUFFIXES),
                    "max_pending": MAX_PENDING_UPLOADS,
                    "review_required": True,
                    "page_url": PUBLIC_SITE + "/upload",
                },
            },
            head_only=head_only,
        )

    def _api_cdifit_captcha(self, request: Request, match: Any,
                            head_only: bool) -> None:
        if not cdifit.enabled():
            raise ApiError(503, "cdifit_disabled", "未启用 Cdifit 账户对接")
        try:
            data = cdifit.captcha()
        except cdifit.CdifitError as exc:
            raise ApiError(exc.status, "cdifit_error", exc.message)
        self._send_json(200, data, head_only=head_only)

    def _api_cdifit_start(self, request: Request, match: Any, head_only: bool) -> None:
        if not cdifit.enabled():
            raise ApiError(503, "cdifit_disabled", "未启用 Cdifit 账户对接")
        redirect = _safe_account_redirect(
            (request.query.get("redirect") or [ACCOUNT_URL])[0]
        )
        state = auth.new_token(24)
        try:
            url = cdifit.oauth_authorize_url(state)
        except cdifit.CdifitError as exc:
            raise ApiError(exc.status, "cdifit_error", exc.message)
        _remember_state(state, redirect)
        self._send_json(
            200, {"authorize_url": url, "state": state}, head_only=head_only
        )

    def _api_cdifit_callback(self, request: Request, match: Any,
                             head_only: bool) -> None:
        code = (request.query.get("code") or [""])[0]
        state = (request.query.get("state") or [""])[0]
        redirect = _take_state(state) if state else None
        if redirect is None:
            self._redirect(ACCOUNT_URL + "?cdifit_error=invalid_state")
            return
        if not code:
            self._redirect(redirect + "?cdifit_error=missing_code")
            return
        try:
            tokens = cdifit.oauth_exchange(code)
            info = cdifit.userinfo(tokens.get("access_token", ""))
        except cdifit.CdifitError as exc:
            self._redirect(redirect + "?cdifit_error=" + quote(exc.message, safe=""))
            return

        email = (info.get("email") or info.get("preferred_username")
                 or info.get("sub") or "cdifit@cdifit.cn")
        nickname = info.get("name") or info.get("preferred_username") or ""
        mirror = _mirror_name(str(nickname), str(email))
        now = auth.utcnow_iso()
        config = self.server.config
        with db.session(config.db_path) as conn:
            user = db.find_user_by_username(conn, mirror)
            if user is None:
                db.create_user(conn, mirror, auth.hash_password(auth.new_token(24)), now)
                user = db.find_user_by_username(conn, mirror)
            token = auth.new_token()
            expires_at = auth.iso_in(config.token_ttl)
            db.purge_expired_tokens(conn, now)
            db.create_api_token(conn, auth.token_hash(token),
                                int(user["id"]), now, expires_at)
            db.touch_user_login(conn, int(user["id"]), now)
        frag = "cdifit_token=%s&username=%s" % (
            quote(token, safe=""), quote(mirror, safe=""))
        self._redirect(redirect.split("#", 1)[0] + "#" + frag)

    def _api_cdifit_2fa(self, request: Request, match: Any,
                        head_only: bool) -> None:
        if not cdifit.enabled():
            raise ApiError(503, "cdifit_disabled", "未启用 Cdifit 账户对接")
        data = self._read_json()
        session_id = data.get("session_id") or data.get("session")
        code = data.get("code") or data.get("opt")
        if not isinstance(session_id, str) or not session_id:
            raise ApiError(400, "invalid_request", "session_id 必须是字符串")
        if not isinstance(code, str) or not code:
            raise ApiError(400, "invalid_request", "验证码必须是字符串")
        try:
            upstream = cdifit.finish_2fa(session_id, code)
        except cdifit.CdifitError as exc:
            raise ApiError(exc.status, "cdifit_error", exc.message)
        mirror = _mirror_name(upstream.get("nickname", ""),
                              upstream.get("email") or "cdifit@cdifit.cn")
        now = auth.utcnow_iso()
        config = self.server.config
        with db.session(config.db_path) as conn:
            user = db.find_user_by_username(conn, mirror)
            if user is None:
                db.create_user(conn, mirror, auth.hash_password(auth.new_token(24)), now)
                user = db.find_user_by_username(conn, mirror)
            token = auth.new_token()
            expires_at = auth.iso_in(config.token_ttl)
            db.purge_expired_tokens(conn, now)
            db.create_api_token(conn, auth.token_hash(token),
                                int(user["id"]), now, expires_at)
        self._send_json(
            200, {"token": token, "expires_at": expires_at, "username": mirror},
            head_only=head_only,
        )

    def _api_unlock_request(
        self, request: Request, match: Any, head_only: bool
    ) -> None:
        data = self._read_json()
        device_id = data.get("device_id")
        if not auth.valid_device_id(device_id):
            raise ApiError(
                400,
                "invalid_device_id",
                "device_id 必须是 1-128 位字母、数字或 _ . : -",
            )

        config = self.server.config
        now = auth.utcnow_iso()
        expires_at = auth.iso_in(config.unlock_ttl)
        with db.session(config.db_path) as conn:
            user = self._require_user(conn)
            current = db.get_device(conn, device_id)
            if (
                current is not None
                and current["user_id"] is not None
                and int(current["user_id"]) != int(user["user_id"])
            ):
                raise ApiError(403, "device_owned", "该设备已绑定其他账户")
            db.upsert_device(
                conn,
                device_id,
                int(user["user_id"]),
                now,
                ip=request.client_ip,
                platform=str(data.get("platform") or "")[:64],
                app_version=str(data.get("app_version") or "")[:64],
            )
            device = db.get_device(conn, device_id)
            if device is not None and device["revoked_at"]:
                raise ApiError(403, "device_revoked", "该设备已被管理员解绑")
            key = ""
            unlock_id = 0
            for _ in range(3):
                key = auth.generate_unlock_key()
                key_hash = auth.hash_unlock_key(config.pepper, key)
                try:
                    unlock_id = db.create_unlock_key(
                        conn,
                        key_hash=key_hash,
                        key_masked=auth.mask_unlock_key(key),
                        device_id=device_id,
                        user_id=int(user["user_id"]),
                        issued_by="user",
                        now=now,
                        expires_at=expires_at,
                    )
                    break
                except sqlite3.IntegrityError:
                    continue
            else:
                raise ApiError(500, "key_generation_failed", "解锁密钥生成失败，请重试")
            del unlock_id  # 响应只暴露 key / expires_at
        self._send_json(
            200, {"key": key, "expires_at": expires_at}, head_only=head_only
        )

    def _api_unlock_verify(
        self, request: Request, match: Any, head_only: bool
    ) -> None:
        data = self._read_json()
        device_id = data.get("device_id")
        if not auth.valid_device_id(device_id):
            raise ApiError(400, "invalid_device_id", "device_id 不合法")

        limiter_key = "unlock-verify:" + request.client_ip
        if VERIFY_LIMITER.is_limited(limiter_key):
            raise ApiError(429, "too_many_attempts", "尝试次数过多，请稍后再试")

        canonical = auth.normalize_unlock_key(data.get("key"))
        if canonical is None:
            VERIFY_LIMITER.record(limiter_key)
            raise ApiError(
                400, "invalid_key_format", "密钥格式应为 PR-XXXX-XXXX-XXXX-XXXX"
            )

        config = self.server.config
        now = auth.utcnow_iso()
        with db.session(config.db_path) as conn:
            row = db.find_unlock_by_hash(
                conn, auth.hash_unlock_key(config.pepper, canonical), now
            )
            if row is None:
                VERIFY_LIMITER.record(limiter_key)
                raise ApiError(404, "key_not_found", "解锁密钥不存在")
            if row["revoked_at"]:
                raise ApiError(403, "key_revoked", "解锁密钥已被吊销")
            if row["used_at"]:
                raise ApiError(403, "key_already_used", "解锁密钥已被使用")
            if str(row["expires_at"]) <= now:
                raise ApiError(403, "key_expired", "解锁密钥已过期")
            if str(row["device_id"]) != device_id:
                VERIFY_LIMITER.record(limiter_key)
                raise ApiError(403, "device_mismatch", "密钥与设备不匹配")
            device = db.get_device(conn, device_id)
            if device is not None and device["revoked_at"]:
                raise ApiError(403, "device_revoked", "该设备已被管理员解绑")
            if not db.mark_unlock_used(conn, int(row["id"]), now, request.client_ip):
                raise ApiError(403, "key_already_used", "解锁密钥已被使用")
            # 设备已绑定用户时保留原归属，避免验证密钥时静默改绑。
            owner_id = (
                None
                if device is not None and device["user_id"] is not None
                else (int(row["user_id"]) if row["user_id"] is not None else None)
            )
            db.upsert_device(
                conn,
                device_id,
                owner_id,
                now,
                ip=request.client_ip,
                platform=str(data.get("platform") or "")[:64],
                app_version=str(data.get("app_version") or "")[:64],
            )

            username = row["username"] or "admin"
            unlock_id = int(row["id"])
        self._send_json(
            200,
            {"ok": True, "unlock_id": unlock_id, "username": str(username)},
            head_only=head_only,
        )

    # -- 用户自助 ---------------------------------------------------------- #
    def _api_me(self, request: Request, match: Any, head_only: bool) -> None:
        config = self.server.config
        now = auth.utcnow_iso()
        with db.session(config.db_path) as conn:
            token_row = self._require_user(conn)
            user_id = int(token_row["user_id"])
            user = db.get_user(conn, user_id)
            if user is None:
                raise ApiError(401, "invalid_token", "用户不存在或已删除")
            stats = db.user_unlock_stats(conn, user_id, now)
            device_count = db.count_user_devices(conn, user_id)
        self._send_json(
            200,
            {
                "user": {
                    "id": user_id,
                    "username": str(user["username"]),
                    "created_at": user["created_at"],
                    "last_login_at": user["last_login_at"],
                },
                "devices": device_count,
                "unlocks": stats,
            },
            head_only=head_only,
        )

    def _api_password(self, request: Request, match: Any, head_only: bool) -> None:
        if cdifit.enabled():
            raise ApiError(
                409,
                "cdifit_managed",
                "Cdifit 账户密码请在 www.cdifit.cn 修改",
            )
        data = self._read_json()
        old_password = data.get("old_password")
        new_password = data.get("new_password")
        if not isinstance(old_password, str) or not old_password:
            raise ApiError(400, "invalid_password", "请输入旧密码")
        if not auth.valid_password(new_password):
            raise ApiError(400, "invalid_password", "新密码至少 8 位（最多 1024 位）")

        config = self.server.config
        now = auth.utcnow_iso()
        with db.session(config.db_path) as conn:
            token_row = self._require_user(conn)
            user_id = int(token_row["user_id"])
            limiter_key = "password:" + str(user_id)
            if PASSWORD_LIMITER.is_limited(limiter_key):
                raise ApiError(429, "too_many_attempts", "尝试次数过多，请稍后再试")
            user = db.get_user(conn, user_id)
            if user is None:
                raise ApiError(401, "invalid_token", "用户不存在或已删除")
            if not auth.verify_password(old_password, str(user["password_hash"])):
                PASSWORD_LIMITER.record(limiter_key)
                raise ApiError(403, "invalid_old_password", "旧密码不正确")
            PASSWORD_LIMITER.reset(limiter_key)

            db.update_user_password(conn, user_id, auth.hash_password(new_password))
            db.delete_user_tokens(conn, user_id)
            token = auth.new_token()
            expires_at = auth.iso_in(config.token_ttl)
            db.create_api_token(
                conn, auth.token_hash(token), user_id, now, expires_at
            )
            audit_safe(
                conn,
                "user",
                str(user["username"]),
                "user.password_change",
                target=str(user["username"]),
                ip=request.client_ip,
            )
        self._send_json(
            200,
            {"ok": True, "token": token, "expires_at": expires_at},
            head_only=head_only,
        )

    def _api_logout(self, request: Request, match: Any, head_only: bool) -> None:
        raw_token = self._bearer_token()
        with db.session(self.server.config.db_path) as conn:
            token_row = self._require_user(conn)
            if raw_token:
                db.delete_api_token(conn, auth.token_hash(raw_token))
            audit_safe(
                conn,
                "user",
                str(token_row["username"]),
                "user.logout",
                target=str(token_row["username"]),
                ip=request.client_ip,
            )
        self._send_json(200, {"ok": True}, head_only=head_only)

    def _api_unlocks(self, request: Request, match: Any, head_only: bool) -> None:
        config = self.server.config
        now = auth.utcnow_iso()
        status = (request.q("status") or "").strip().lower() or None
        if status not in (None, "active", "used", "expired", "revoked"):
            raise ApiError(400, "invalid_status", "status 不合法")
        try:
            limit = int(request.q("limit") or "20")
            offset = int(request.q("offset") or "0")
        except ValueError:
            raise ApiError(400, "invalid_pagination", "limit/offset 必须是整数")
        limit = max(1, min(limit, 100))
        offset = max(0, offset)

        with db.session(config.db_path) as conn:
            token_row = self._require_user(conn)
            user_id = int(token_row["user_id"])
            rows = db.list_user_unlocks(
                conn, user_id, now, limit, offset, status
            )
            total = db.count_user_unlocks(conn, user_id, now, status)
            items = [
                {
                    "id": int(row["id"]),
                    "key_masked": row["key_masked"],
                    "device_id": row["device_id"],
                    "status": row["status"],
                    "created_at": row["created_at"],
                    "expires_at": row["expires_at"],
                    "used_at": row["used_at"],
                    "revoked_at": row["revoked_at"],
                }
                for row in rows
            ]
        self._send_json(
            200,
            {"ok": True, "total": total, "limit": limit, "offset": offset, "items": items},
            head_only=head_only,
        )

    def _api_devices(self, request: Request, match: Any, head_only: bool) -> None:
        with db.session(self.server.config.db_path) as conn:
            token_row = self._require_user(conn)
            rows = db.list_user_devices(conn, int(token_row["user_id"]))
            items = [
                {
                    "device_id": row["device_id"],
                    "display_name": row["display_name"],
                    "platform": row["platform"],
                    "app_version": row["app_version"],
                    "first_seen_at": row["first_seen_at"],
                    "last_seen_at": row["last_seen_at"],
                    "last_ip": row["last_ip"],
                    "status": "revoked" if row["revoked_at"] else "active",
                }
                for row in rows
            ]
        self._send_json(200, {"ok": True, "items": items}, head_only=head_only)

    # -- 用户上传应用包（待审核） ------------------------------------------ #
    def _api_package_upload(
        self, request: Request, match: Any, head_only: bool
    ) -> None:
        config = self.server.config
        catalog = self.server.catalog
        package_id = (request.q("id") or "").strip()
        version = (request.q("version") or "").strip()
        raw_filename = (request.q("filename") or "").strip()
        filename = os.path.basename(raw_filename.replace("\\", "/"))
        if not catalog.ID_RE.fullmatch(package_id):
            raise ApiError(400, "invalid_package_id", "包 ID 不合法")
        if not catalog.VERSION_RE.fullmatch(version):
            raise ApiError(400, "invalid_version", "版本号不合法")
        if not filename or filename != raw_filename:
            raise ApiError(400, "invalid_filename", "文件名不合法")
        extension = os.path.splitext(filename)[1].lower()
        if extension not in catalog.ALLOWED_SUFFIXES:
            raise ApiError(400, "invalid_filename", "只接受 .ppkg / .papp 文件")

        categories = []
        for part in (request.q("categories") or "").replace("，", ",").split(","):
            value = part.strip()[:32]
            if value and value not in categories:
                categories.append(value)
            if len(categories) >= MAX_PACKAGE_CATEGORIES:
                break

        now = auth.utcnow_iso()
        with db.session(config.db_path) as conn:
            token_row = self._require_user(conn)
            user_id = int(token_row["user_id"])
            username = str(token_row["username"])
            if catalog.find(package_id, version) is not None:
                raise ApiError(409, "version_exists", "该版本已存在")
            if db.find_pending_upload(conn, package_id, version) is not None:
                raise ApiError(409, "upload_pending", "该版本已有待审核上传")
            if db.count_user_pending_uploads(conn, user_id) >= MAX_PENDING_UPLOADS:
                raise ApiError(
                    429,
                    "too_many_pending_uploads",
                    "待审核上传过多，请等待审核完成",
                )

            length = self._request_length(config.upload_max_bytes)
            os.makedirs(config.uploads_dir, exist_ok=True)
            digest = hashlib.sha256()
            fd, part_path = tempfile.mkstemp(
                prefix="upload-", suffix=".part", dir=config.uploads_dir
            )
            remaining = length
            try:
                with os.fdopen(fd, "wb") as handle:
                    while remaining > 0:
                        chunk = self.rfile.read(min(64 * 1024, remaining))
                        if not chunk:
                            self.close_connection = True
                            raise ApiError(400, "incomplete_body", "上传内容不完整")
                        handle.write(chunk)
                        digest.update(chunk)
                        remaining -= len(chunk)
                stored_name = "upload-%s%s" % (secrets.token_hex(16), extension)
                final_path = os.path.join(config.uploads_dir, stored_name)
                os.replace(part_path, final_path)
            except Exception:
                try:
                    os.unlink(part_path)
                except OSError:
                    pass
                raise

            sha256 = digest.hexdigest()
            try:
                upload_id = db.create_package_upload(
                    conn,
                    package_id=package_id,
                    version=version,
                    name=(request.q("name") or package_id).strip()[:128],
                    summary=(request.q("summary") or "").strip()[:256],
                    description=(request.q("description") or "").strip()[:4000],
                    author=(request.q("author") or "").strip()[:128],
                    categories=json.dumps(categories, ensure_ascii=False),
                    filename=filename,
                    stored_name=stored_name,
                    extension=extension,
                    size=length,
                    sha256=sha256,
                    uploader_user_id=user_id,
                    uploader_name=username,
                    now=now,
                )
            except sqlite3.IntegrityError:
                try:
                    os.unlink(final_path)
                except OSError:
                    pass
                raise ApiError(409, "upload_pending", "该版本已有待审核上传")
            except Exception:
                try:
                    os.unlink(final_path)
                except OSError:
                    pass
                raise
            audit_safe(
                conn,
                "user",
                username,
                "package.upload",
                target="%s %s" % (package_id, version),
                ip=request.client_ip,
                detail=filename,
            )
        self._send_json(
            201,
            {
                "ok": True,
                "upload_id": upload_id,
                "status": "pending",
                "sha256": sha256,
                "size": length,
            },
            head_only=head_only,
        )

    def _api_my_uploads(
        self, request: Request, match: Any, head_only: bool
    ) -> None:
        status = (request.q("status") or "").strip().lower() or None
        if status not in (None, "pending", "approved", "rejected"):
            raise ApiError(400, "invalid_status", "status 不合法")
        try:
            limit = int(request.q("limit") or "20")
            offset = int(request.q("offset") or "0")
        except ValueError:
            raise ApiError(400, "invalid_pagination", "limit/offset 必须是整数")
        limit = max(1, min(limit, 100))
        offset = max(0, offset)
        with db.session(self.server.config.db_path) as conn:
            token_row = self._require_user(conn)
            user_id = int(token_row["user_id"])
            rows = db.list_package_uploads(
                conn, limit, offset, status=status, user_id=user_id
            )
            total = db.count_package_uploads(conn, status=status, user_id=user_id)
            items = [
                {
                    "id": int(row["id"]),
                    "package_id": row["package_id"],
                    "version": row["version"],
                    "name": row["name"],
                    "size": int(row["size"]),
                    "sha256": row["sha256"],
                    "status": row["status"],
                    "review_note": row["review_note"],
                    "created_at": row["created_at"],
                    "reviewed_at": row["reviewed_at"],
                }
                for row in rows
            ]
        self._send_json(
            200,
            {"ok": True, "total": total, "limit": limit, "offset": offset, "items": items},
            head_only=head_only,
        )

    def _api_packages(self, request: Request, match: Any, head_only: bool) -> None:
        packages = filter_packages(
            self.server.catalog.scan(),
            request.q("q"),
            request.q("category"),
        )
        sort_key = (request.q("sort") or "id").strip().lower()
        with db.session(self.server.config.db_path) as conn:
            stats = db.package_stats_map(conn)
        items = enrich_packages(packages, stats)
        if sort_key == "updated":
            items.sort(key=lambda item: str(item.get("updated_at") or ""), reverse=True)
        elif sort_key == "name":
            items.sort(key=lambda item: str(item.get("name") or item["id"]).lower())
        elif sort_key == "downloads":
            items.sort(
                key=lambda item: (-int(item.get("download_count") or 0), item["id"])
            )
        else:
            items.sort(key=lambda item: (item["id"].lower(), item["version"]))
        try:
            limit = int(request.q("limit") or "200")
        except ValueError:
            limit = 200
        items = items[: max(1, min(limit, 500))]
        self._send_json(200, items, head_only=head_only)

    def _api_package_versions(
        self, request: Request, match: Any, head_only: bool
    ) -> None:
        package_id = match.group("package_id")
        packages = [
            item for item in self.server.catalog.scan() if item["id"] == package_id
        ]
        if not packages:
            raise ApiError(404, "package_not_found", "应用包不存在")
        with db.session(self.server.config.db_path) as conn:
            stats = db.package_stats_map(conn)
        items = enrich_packages(packages, stats)
        items.sort(key=lambda item: item["version"], reverse=True)
        self._send_json(
            200,
            {"id": package_id, "versions": items},
            head_only=head_only,
        )

    def _api_package_download(
        self, request: Request, match: Any, head_only: bool
    ) -> None:
        package = self.server.catalog.find(
            match.group("package_id"), match.group("version")
        )
        if package is None:
            raise ApiError(404, "package_not_found", "应用包不存在")
        target = self.server.catalog.resolve_path(package)
        if target is None:
            raise ApiError(404, "package_not_found", "应用包不存在")
        try:
            size = os.path.getsize(target)
        except OSError:
            raise ApiError(404, "package_not_found", "应用包不存在")

        if not head_only and self.command != "HEAD":
            try:
                with db.session(self.server.config.db_path) as conn:
                    db.increment_package_download(
                        conn,
                        str(package["id"]),
                        str(package["version"]),
                        auth.utcnow_iso(),
                    )
            except Exception as exc:  # 统计失败不应阻断下载
                sys.stderr.write("[properos-yun] 下载统计写入失败：%s\n" % exc)

        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(size))
        self.send_header(
            "Content-Disposition", _content_disposition(str(package.get("filename") or "package"))
        )
        self.send_header("Cache-Control", "public, max-age=300")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.end_headers()
        self._responded = True
        if head_only or self.command == "HEAD":
            return
        try:
            with open(target, "rb") as handle:
                while True:
                    chunk = handle.read(64 * 1024)
                    if not chunk:
                        break
                    self.wfile.write(chunk)
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True

    # -- 认证 -------------------------------------------------------------- #
    def _bearer_token(self) -> Optional[str]:
        header = self.headers.get("Authorization") or ""
        scheme, _, token = header.partition(" ")
        if scheme.lower() != "bearer":
            return None
        token = token.strip()
        return token or None

    def _require_user(self, conn: Any) -> Any:
        token = self._bearer_token()
        if token is None:
            raise ApiError(
                401,
                "missing_token",
                "缺少 Authorization: Bearer <token>",
                headers=[("WWW-Authenticate", 'Bearer realm="properos-yun"')],
            )
        row = db.find_api_token(conn, auth.token_hash(token), auth.utcnow_iso())
        if row is None:
            raise ApiError(
                401,
                "invalid_token",
                "令牌无效或已过期",
                headers=[("WWW-Authenticate", 'Bearer realm="properos-yun"')],
            )
        return row

    # -- 请求体 ------------------------------------------------------------ #
    def _request_length(self, max_bytes: int) -> int:
        """上传接口用：只读取 Content-Length，不把整个文件放进内存。"""
        raw_length = self.headers.get("Content-Length")
        if raw_length is None:
            self.close_connection = True
            raise ApiError(411, "length_required", "上传必须提供 Content-Length")
        try:
            length = int(raw_length)
        except (TypeError, ValueError):
            self.close_connection = True
            raise ApiError(400, "bad_content_length", "Content-Length 不合法")
        if length <= 0:
            raise ApiError(400, "empty_body", "上传内容为空")
        if length > max_bytes:
            self.close_connection = True
            raise ApiError(413, "body_too_large", "上传文件过大")
        return length

    def _read_body(self, max_bytes: int) -> bytes:
        raw_length = self.headers.get("Content-Length")
        if raw_length is None:
            return b""
        try:
            length = int(raw_length)
        except (TypeError, ValueError):
            self.close_connection = True
            raise ApiError(400, "bad_content_length", "Content-Length 不合法")
        if length < 0:
            self.close_connection = True
            raise ApiError(400, "bad_content_length", "Content-Length 不合法")
        if length > max_bytes:
            self.close_connection = True
            raise ApiError(413, "body_too_large", "请求体过大")
        if length == 0:
            return b""
        data = self.rfile.read(length)
        if len(data) != length:
            self.close_connection = True
            raise ApiError(400, "incomplete_body", "请求体不完整")
        return data

    def _read_json(self) -> dict:
        body = self._read_body(MAX_JSON_BODY)
        if not body:
            raise ApiError(400, "empty_body", "请求体必须是 JSON 对象")
        try:
            data = json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            raise ApiError(400, "invalid_json", "请求体不是合法 JSON")
        if not isinstance(data, dict):
            raise ApiError(400, "invalid_json", "请求体必须是 JSON 对象")
        return data

    def _read_form(self) -> dict:
        body = self._read_body(MAX_FORM_BODY)
        content_type = (self.headers.get("Content-Type") or "").split(";")[0].strip().lower()
        if content_type and content_type != "application/x-www-form-urlencoded":
            self.close_connection = True
            raise ApiError(415, "unsupported_media_type", "后台表单只接受 form-urlencoded")
        if not body:
            return {}
        try:
            parsed = parse_qs(
                body.decode("utf-8", "replace"),
                keep_blank_values=True,
                max_num_fields=100,
            )
        except ValueError:
            raise ApiError(400, "invalid_form", "表单数据不合法")
        return {key: values[0] for key, values in parsed.items() if values}

    # -- Cookie ------------------------------------------------------------ #
    def _parse_cookies(self) -> dict:
        header = self.headers.get("Cookie")
        if not header:
            return {}
        jar = SimpleCookie()
        try:
            jar.load(header)
        except Exception:
            return {}
        return {name: morsel.value for name, morsel in jar.items()}

    def _client_ip(self) -> str:
        try:
            config = self.server.config
        except AttributeError:
            config = None
        if config is not None and config.trust_proxy:
            forwarded = self.headers.get("X-Real-IP") or self.headers.get(
                "X-Forwarded-For"
            )
            if forwarded:
                return forwarded.split(",")[0].strip()[:64]
        try:
            return self.client_address[0]
        except (AttributeError, IndexError, TypeError):
            return "unknown"

    # -- 响应 -------------------------------------------------------------- #
    def _send_json(
        self,
        status: int,
        payload: Any,
        headers: Optional[list] = None,
        head_only: bool = False,
    ) -> None:
        body = json.dumps(
            payload, ensure_ascii=False, separators=(",", ":")
        ).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Access-Control-Allow-Origin",
                         os.environ.get("PROPEROS_CORS_ORIGIN", "*"))
        self.send_header("Vary", "Origin")
        for name, value in headers or []:
            self.send_header(str(name), str(value))
        self.end_headers()
        self._responded = True
        if not head_only and self.command != "HEAD":
            self.wfile.write(body)

    def _send_admin_response(self, response: admin.Response, head_only: bool) -> None:
        body: bytes
        if isinstance(response.body, bytes):
            body = response.body
        else:
            body = str(response.body).encode("utf-8")
        self.send_response(response.status)
        self.send_header("Content-Type", response.content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header(
            "Content-Security-Policy",
            "default-src 'none'; style-src 'unsafe-inline'; img-src 'self' data:; "
            "form-action 'self'; base-uri 'none'; frame-ancestors 'none'",
        )
        for name, value in response.headers:
            self.send_header(str(name), str(value))
        for cookie in response.cookies:
            self.send_header("Set-Cookie", cookie)
        self.end_headers()
        self._responded = True
        if not head_only and self.command != "HEAD" and body:
            self.wfile.write(body)

    def _redirect(self, location: str, cookies: Optional[list] = None) -> None:
        body = (
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
            "<title>ProperOS</title></head><body>"
            '<p>正在前往 <a href="%s">520world.top</a> …</p>'
            "</body></html>" % location
        ).encode("utf-8")
        self.send_response(302)
        self.send_header("Location", location)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        for cookie in cookies or []:
            self.send_header("Set-Cookie", cookie)
        self.end_headers()
        self._responded = True
        if self.command != "HEAD":
            self.wfile.write(body)

    def _safe_json_error(
        self,
        status: int,
        code: str,
        message: str,
        headers: Optional[list] = None,
    ) -> None:
        if self._responded:
            self.close_connection = True
            return
        try:
            self._send_json(
                status,
                {"ok": False, "error": code, "message": message},
                headers=headers,
            )
        except (BrokenPipeError, ConnectionResetError, OSError):
            self.close_connection = True

    def _safe_admin_error(self, status: int, message: str) -> None:
        if self._responded:
            self.close_connection = True
            return
        try:
            self._send_admin_response(admin.error_response(None, status, message), False)
        except (BrokenPipeError, ConnectionResetError, OSError):
            self.close_connection = True


def _content_disposition(filename: str) -> str:
    safe = re.sub(r"[^A-Za-z0-9._+-]", "_", filename)[:120] or "package"
    return 'attachment; filename="%s"; filename*=UTF-8\'\'%s' % (
        safe,
        quote(filename, safe=""),
    )


# 路由表：正则 -> 允许的方法 -> Handler 方法名
API_ROUTES = (
    (re.compile(r"^/api/v1/register$"), {"POST"}, "_api_register"),
    (re.compile(r"^/api/v1/login$"), {"POST"}, "_api_login"),
    (re.compile(r"^/api/v1/config$"), {"GET", "HEAD"}, "_api_config"),
    (re.compile(r"^/api/v1/cdifit/captcha$"), {"GET", "HEAD"}, "_api_cdifit_captcha"),
    (re.compile(r"^/api/v1/cdifit/oauth/start$"), {"GET"}, "_api_cdifit_start"),
    (re.compile(r"^/api/v1/cdifit/oauth/callback$"), {"GET"}, "_api_cdifit_callback"),
    (re.compile(r"^/api/v1/cdifit/2fa$"), {"POST"}, "_api_cdifit_2fa"),
    (re.compile(r"^/api/v1/unlock/request$"), {"POST"}, "_api_unlock_request"),
    (re.compile(r"^/api/v1/unlock/verify$"), {"POST"}, "_api_unlock_verify"),
    (re.compile(r"^/api/v1/me$"), {"GET", "HEAD"}, "_api_me"),
    (re.compile(r"^/api/v1/password$"), {"POST"}, "_api_password"),
    (re.compile(r"^/api/v1/logout$"), {"POST"}, "_api_logout"),
    (re.compile(r"^/api/v1/unlocks$"), {"GET", "HEAD"}, "_api_unlocks"),
    (re.compile(r"^/api/v1/devices$"), {"GET", "HEAD"}, "_api_devices"),
    (
        re.compile(r"^/api/v1/store/packages/upload$"),
        {"POST"},
        "_api_package_upload",
    ),
    (
        re.compile(r"^/api/v1/store/packages/uploads$"),
        {"GET", "HEAD"},
        "_api_my_uploads",
    ),
    (
        re.compile(r"^/api/v1/store/packages/(?P<package_id>[^/]+)/versions$"),
        {"GET", "HEAD"},
        "_api_package_versions",
    ),
    (re.compile(r"^/api/v1/store/packages$"), {"GET", "HEAD"}, "_api_packages"),
    (
        re.compile(
            r"^/api/v1/store/packages/(?P<package_id>[^/]+)/(?P<version>[^/]+)/download$"
        ),
        {"GET", "HEAD"},
        "_api_package_download",
    ),
)


# --------------------------------------------------------------------------- #
# 启动
# --------------------------------------------------------------------------- #
def _ensure_admin_key(conn: Any) -> Optional[str]:
    """首次启动生成临时管理员密钥；已有记录时绝不重新生成。"""
    existing = db.get_admin(conn)
    if existing is not None:
        if int(existing["must_change"]) == 1:
            print(
                "[properos-yun] 提示：后台仍在使用首次生成的临时密钥（must_change=1），"
                "请尽快登录 /ht_admin 修改。"
            )
        return None
    key = auth.generate_temp_admin_key()
    db.set_admin_key(conn, auth.hash_password(key), True, auth.utcnow_iso())
    return key


def _print_startup(
    config: Config, port: int, temp_key: Optional[str], reset: bool = False
) -> None:
    url = "http://%s:%d/ht_admin" % (config.host, port)
    print("", flush=True)
    print("=" * 78, flush=True)
    print("  ProperOS Yun %s —— 云服务后端" % VERSION, flush=True)
    print("-" * 78, flush=True)
    print("  监听地址 : %s:%d" % (config.host, port), flush=True)
    print("  后台入口 : %s" % url, flush=True)
    if config.host in ("0.0.0.0", "::", ""):
        print("  本机入口 : http://127.0.0.1:%d/ht_admin" % port, flush=True)
    print("  数据库   : %s" % config.db_path, flush=True)
    print("  数据库版本 : v%d" % db.SCHEMA_VERSION, flush=True)
    print("  应用包   : %s" % config.packages_dir, flush=True)
    print("  上传目录 : %s" % config.uploads_dir, flush=True)
    if temp_key:
        print("-" * 78, flush=True)
        if reset:
            print("  已按 --reset-admin-key 重置管理密钥（must_change=1）", flush=True)
        else:
            print("  !!! 首次启动：已生成临时管理密钥（must_change=1） !!!", flush=True)
        print("  临时密钥 : %s" % temp_key, flush=True)
        print("  该密钥登录后必须立即修改；数据库只保存其哈希，", flush=True)
        print("  进程重启不会重新生成。请勿让本横幅留在公开日志中。", flush=True)
    print("=" * 78, flush=True)
    print(
        "[properos-yun] listening on http://%s:%d (db=%s)"
        % (config.host, port, config.db_path),
        flush=True,
    )


def _install_signal_handlers(server: YunServer) -> None:
    def _shutdown(signum: int, frame: Any) -> None:
        threading.Thread(target=server.shutdown, daemon=True).start()

    for name in ("SIGTERM", "SIGINT"):
        signal_name = getattr(signal, name, None)
        if signal_name is not None:
            try:
                signal.signal(signal_name, _shutdown)
            except (OSError, ValueError):
                pass


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="ProperOS Yun 云端后端（API + /ht_admin 管理后台）"
    )
    parser.add_argument("--host", help="覆盖 HOST 环境变量")
    parser.add_argument("--port", type=int, help="覆盖 PORT 环境变量")
    parser.add_argument("--db", help="覆盖 PROPEROS_DB 环境变量")
    parser.add_argument(
        "--reset-admin-key",
        action="store_true",
        help="重新生成临时管理密钥（must_change=1），用于密钥遗失时恢复",
    )
    return parser


def main(argv: Optional[list] = None) -> int:
    args = build_parser().parse_args(argv)
    config = Config.from_env()
    if args.host:
        config.host = args.host
    if args.port is not None:
        config.port = args.port
    if args.db:
        config.db_path = os.path.abspath(args.db)

    migration = db.init_db(config.db_path)
    if migration.get("backup"):
        print(
            "[properos-yun] 数据库已从 v%s 迁移到 v%s，迁移前备份：%s"
            % (
                migration.get("from_version"),
                migration.get("to_version"),
                migration.get("backup"),
            ),
            flush=True,
        )

    with db.session(config.db_path) as conn:
        pepper_env = (os.environ.get("PROPEROS_PEPPER") or "").strip()
        if pepper_env:
            if len(pepper_env) < 16:
                print(
                    "[properos-yun] PROPEROS_PEPPER 至少需要 16 个字符", flush=True
                )
                return 2
            pepper = pepper_env
        else:
            pepper = db.get_or_create_secret(
                conn, "unlock_pepper", lambda: secrets.token_hex(32)
            )
        config.pepper = pepper

        temp_key: Optional[str] = None
        reset = False
        if args.reset_admin_key:
            temp_key = auth.generate_temp_admin_key()
            db.set_admin_key(
                conn, auth.hash_password(temp_key), True, auth.utcnow_iso()
            )
            reset = True
        elif config.bootstrap_admin_key:
            if not auth.valid_admin_key(config.bootstrap_admin_key):
                print(
                    "[properos-yun] PROPEROS_BOOTSTRAP_ADMIN_KEY 不合法"
                    "（12~128 位、无空白）",
                    flush=True,
                )
                return 2
            if db.get_admin(conn) is None:
                temp_key = config.bootstrap_admin_key
                db.set_admin_key(
                    conn, auth.hash_password(temp_key), True, auth.utcnow_iso()
                )
        else:
            temp_key = _ensure_admin_key(conn)

    catalog = PackageCatalog(config.packages_dir)
    try:
        server = YunServer(
            (config.host, config.port), Handler, config, catalog, pepper
        )
    except OSError as exc:
        print(
            "[properos-yun] 无法监听 %s:%d：%s"
            % (config.host, config.port, exc),
            flush=True,
        )
        return 1

    actual_port = int(server.server_address[1])
    _print_startup(config, actual_port, temp_key, reset=reset)
    _install_signal_handlers(server)
    try:
        server.serve_forever(poll_interval=0.5)
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        print("[properos-yun] 已停止。", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
