#!/usr/bin/env python3
"""ProperOS Yun 后端端到端测试。

运行：

    python3 test_server.py

特点：
* 真的启动 ``app.py`` 子进程（临时 SQLite 数据库、``PORT=0`` 随机端口、
  仅监听 127.0.0.1），不依赖外网、不依赖第三方库。
* 每个测试类独立数据库；临时目录结束后删除。
* 覆盖：/health、注册/登录、首次临时密钥、强制改密、非 /ht_admin 路径 302、
  解锁密钥签发/验证/重复使用、后台 CSRF/同源、包下载路径穿越等。
"""

from __future__ import annotations

import http.client
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from datetime import datetime, timezone
from http.cookies import SimpleCookie
from urllib.parse import urlencode

ROOT = os.path.dirname(os.path.abspath(__file__))
APP = os.path.join(ROOT, "app.py")
SITE = "https://www.520world.top"

sys.path.insert(0, ROOT)

import auth  # noqa: E402  （测试里复用同一套哈希/密钥规则）
import db  # noqa: E402


# --------------------------------------------------------------------------- #
# 子进程服务器
# --------------------------------------------------------------------------- #
class ServerProcess:
    """启动/停止一个 app.py 子进程，并收集它的 stdout/stderr（合并）。"""

    def __init__(
        self,
        db_path: str = None,
        packages_dir: str = None,
        extra_env: dict = None,
        cleanup: bool = True,
    ) -> None:
        self.tmp_dir = tempfile.mkdtemp(prefix="properos-yun-test-")
        self.cleanup = cleanup
        self.db_path = db_path or os.path.join(self.tmp_dir, "properos.db")
        self.packages_dir = packages_dir or os.path.join(self.tmp_dir, "packages")
        os.makedirs(self.packages_dir, exist_ok=True)

        self.lines = []
        self._lock = threading.Lock()
        self._ready = threading.Event()
        self.port = None
        self.proc = None

        env = os.environ.copy()
        env.update(
            {
                "HOST": "127.0.0.1",
                "PORT": "0",
                "PROPEROS_DB": self.db_path,
                "PROPEROS_PACKAGES_DIR": self.packages_dir,
                "PYTHONIOENCODING": "utf-8",
                "PYTHONUNBUFFERED": "1",
            }
        )
        # 不让外部环境干扰首次启动行为
        env.pop("PROPEROS_BOOTSTRAP_ADMIN_KEY", None)
        env.pop("PROPEROS_PEPPER", None)
        if extra_env:
            env.update(extra_env)

        self.proc = subprocess.Popen(
            [sys.executable, "-u", APP],
            cwd=ROOT,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )
        self._reader = threading.Thread(target=self._read_output, daemon=True)
        self._reader.start()
        self._await_ready()

    # -- 输出 -------------------------------------------------------------- #
    def _read_output(self) -> None:
        try:
            for line in self.proc.stdout:
                line = line.rstrip("\n")
                with self._lock:
                    self.lines.append(line)
                match = re.search(r"listening on http://[^:/\s]+:(\d+)", line)
                if match and self.port is None:
                    self.port = int(match.group(1))
                    self._ready.set()
        except (ValueError, OSError):
            pass
        finally:
            self._ready.set()

    def _await_ready(self, timeout: float = 40.0) -> None:
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError(
                    "服务进程提前退出（exit=%s）：\n%s"
                    % (self.proc.returncode, self.output())
                )
            if self.port is not None:
                try:
                    conn = http.client.HTTPConnection(
                        "127.0.0.1", self.port, timeout=2
                    )
                    conn.request("GET", "/health")
                    response = conn.getresponse()
                    response.read()
                    conn.close()
                    if response.status == 200:
                        return
                except OSError:
                    pass
            time.sleep(0.05)
        raise RuntimeError(
            "等待服务启动超时（port=%s）：\n%s" % (self.port, self.output())
        )

    @property
    def output(self) -> str:
        with self._lock:
            return "\n".join(self.lines)

    @property
    def temp_key(self):
        with self._lock:
            lines = list(self.lines)
        for line in lines:
            if "临时密钥" in line:
                match = re.search(r"([A-Z0-9]{20})", line)
                if match:
                    return match.group(1)
        return None

    def stop(self) -> None:
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=10)
        try:
            if self.proc.stdout is not None:
                self.proc.stdout.close()
        except OSError:
            pass
        self._reader.join(timeout=5)
        if self.cleanup:
            shutil.rmtree(self.tmp_dir, ignore_errors=True)

    def db_query(self, sql: str, params: tuple = ()) -> list:
        conn = sqlite3.connect(self.db_path, timeout=10)
        conn.row_factory = sqlite3.Row
        try:
            return conn.execute(sql, params).fetchall()
        finally:
            conn.close()

    def db_bytes(self) -> bytes:
        conn = sqlite3.connect(self.db_path, timeout=10)
        try:
            conn.execute("PRAGMA wal_checkpoint(TRUNCATE)")
        finally:
            conn.close()
        with open(self.db_path, "rb") as handle:
            return handle.read()


# --------------------------------------------------------------------------- #
# HTTP 客户端
# --------------------------------------------------------------------------- #
class Result:
    def __init__(self, status: int, headers: list, body: bytes) -> None:
        self.status = status
        self.headers = headers
        self.body = body

    @property
    def text(self) -> str:
        return self.body.decode("utf-8", "replace")

    def json(self):
        return json.loads(self.body.decode("utf-8"))

    def header(self, name: str):
        for key, value in self.headers:
            if key.lower() == name.lower():
                return value
        return None

    def cookies(self) -> list:
        return [value for key, value in self.headers if key.lower() == "set-cookie"]


class Client:
    def __init__(self, port: int) -> None:
        self.port = port
        self.cookies = {}
        self.origin = "http://127.0.0.1:%d" % port

    def request(
        self,
        method: str,
        path: str,
        *,
        json_body=None,
        form=None,
        token: str = None,
        headers: dict = None,
        origin: bool = True,
        origin_value: str = None,
        raw_body: bytes = None,
        content_type: str = None,
        keep_cookies: bool = True,
    ) -> Result:
        request_headers = dict(headers or {})
        body = None
        if json_body is not None:
            body = json.dumps(json_body).encode("utf-8")
            request_headers.setdefault("Content-Type", "application/json")
        elif form is not None:
            body = urlencode(form).encode("utf-8")
            request_headers.setdefault(
                "Content-Type", "application/x-www-form-urlencoded"
            )
        elif raw_body is not None:
            body = raw_body
        if content_type:
            request_headers["Content-Type"] = content_type
        if body is not None:
            request_headers["Content-Length"] = str(len(body))
        if token:
            request_headers["Authorization"] = "Bearer " + token
        if origin and body is not None:
            request_headers["Origin"] = origin_value or self.origin
        if keep_cookies and self.cookies:
            request_headers["Cookie"] = "; ".join(
                "%s=%s" % (key, value) for key, value in self.cookies.items()
            )

        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        try:
            conn.request(method, path, body=body, headers=request_headers)
            response = conn.getresponse()
            data = response.read()
            headers_list = response.getheaders()
        finally:
            conn.close()

        if keep_cookies:
            self._store_cookies(headers_list)
        return Result(response.status, headers_list, data)

    def _store_cookies(self, headers: list) -> None:
        for key, value in headers:
            if key.lower() != "set-cookie":
                continue
            jar = SimpleCookie()
            try:
                jar.load(value)
            except Exception:
                continue
            for name, morsel in jar.items():
                if not morsel.value or str(morsel["max-age"]).strip() == "0":
                    self.cookies.pop(name, None)
                else:
                    self.cookies[name] = morsel.value

    # 便捷方法
    def get(self, path: str, **kwargs) -> Result:
        return self.request("GET", path, **kwargs)

    def head(self, path: str, **kwargs) -> Result:
        return self.request("HEAD", path, **kwargs)

    def post_json(self, path: str, payload=None, **kwargs) -> Result:
        return self.request("POST", path, json_body=payload, **kwargs)

    def post_form(self, path: str, form: dict, **kwargs) -> Result:
        return self.request("POST", path, form=form, **kwargs)


# --------------------------------------------------------------------------- #
# 辅助
# --------------------------------------------------------------------------- #
def extract_csrf(html_text: str) -> str:
    match = re.search(r'name="csrf" value="([^"]+)"', html_text)
    if not match:
        raise AssertionError("页面中没有 CSRF token")
    return match.group(1)


def extract_unlock_key(html_text: str):
    for match in re.findall(r"PR(?:\s*-\s*[A-Z2-9]{4}){4}", html_text):
        key = re.sub(r"\s+", "", match)
        if "*" not in key:
            return key
    return None


def admin_login(client: Client, key: str) -> Result:
    page = client.get("/ht_admin")
    assert page.status == 200, page.text
    csrf = extract_csrf(page.text)
    return client.post_form("/ht_admin/login", {"csrf": csrf, "key": key})


def change_admin_key(client: Client, new_key: str) -> Result:
    page = client.get("/ht_admin/change-key")
    assert page.status == 200, page.text
    csrf = extract_csrf(page.text)
    return client.post_form(
        "/ht_admin/change-key",
        {"csrf": csrf, "new_key": new_key, "confirm_key": new_key},
    )


def register_and_login(client: Client, username: str, password: str = "SecretPass123") -> str:
    registered = client.post_json(
        "/api/v1/register", {"username": username, "password": password}
    )
    assert registered.status == 201, registered.text
    logged_in = client.post_json(
        "/api/v1/login", {"username": username, "password": password}
    )
    assert logged_in.status == 200, logged_in.text
    return logged_in.json()["token"]


def unique_name(prefix: str) -> str:
    return "%s%d" % (prefix, int(time.time() * 1000) % 1_000_000)


def parse_utc(text: str) -> datetime:
    return datetime.strptime(text, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)


def assert_no_stack(result: Result, testcase: unittest.TestCase) -> None:
    lowered = result.text.lower()
    testcase.assertNotIn("traceback", lowered)
    testcase.assertNotIn('file "', lowered)


# 共享的“基础”服务器（health / 注册登录 / 解锁密钥）
_CORE_SERVER = None


def core_server() -> ServerProcess:
    global _CORE_SERVER
    if _CORE_SERVER is None:
        _CORE_SERVER = ServerProcess()
    return _CORE_SERVER


def tearDownModule() -> None:
    global _CORE_SERVER
    if _CORE_SERVER is not None:
        _CORE_SERVER.stop()
        _CORE_SERVER = None


# --------------------------------------------------------------------------- #
# 1. 健康检查与路由
# --------------------------------------------------------------------------- #
class TestHealthAndRouting(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.server = core_server()
        cls.client = Client(cls.server.port)

    def test_health(self) -> None:
        result = self.client.get("/health")
        self.assertEqual(result.status, 200)
        self.assertEqual(
            result.json(),
            {"ok": True, "service": "properos-yun", "version": "1.0.0"},
        )
        self.assertEqual(
            result.header("Content-Type"), "application/json; charset=utf-8"
        )

    def test_health_head(self) -> None:
        result = self.client.head("/health")
        self.assertEqual(result.status, 200)
        self.assertEqual(result.body, b"")
        self.assertGreater(int(result.header("Content-Length")), 0)

    def test_everything_else_redirects_to_site(self) -> None:
        for path in (
            "/",
            "/index.html",
            "/apps/foo",
            "/favicon.ico",
            "/ht_adminx",
            "/login",
            "/store/packages",
            "/api",
            "/healthz",
        ):
            with self.subTest(path=path):
                result = self.client.get(path)
                self.assertEqual(result.status, 302, path)
                self.assertEqual(result.header("Location"), SITE)
                # 绝不能把后台内容或密钥泄露到官网重定向上
                self.assertNotIn("管理后台", result.text)
                self.assertNotIn("csrf", result.text.lower())

    def test_upload_entry_redirects_to_site_upload_page(self) -> None:
        result = self.client.get("/upload")
        self.assertEqual(result.status, 302)
        self.assertEqual(result.header("Location"), SITE + "/upload")

    def test_unknown_api_returns_json_404(self) -> None:
        result = self.client.get("/api/v1/unknown")
        self.assertEqual(result.status, 404)
        data = result.json()
        self.assertFalse(data["ok"])
        self.assertEqual(data["error"], "not_found")
        assert_no_stack(result, self)

    def test_unsupported_methods(self) -> None:
        result = self.client.get("/api/v1/register")
        self.assertEqual(result.status, 405)
        self.assertIn("POST", result.header("Allow") or "")

        result = self.client.post_json("/health", {})
        self.assertEqual(result.status, 405)
        self.assertIn("GET", result.header("Allow") or "")

        result = self.client.request("DELETE", "/api/v1/store/packages")
        self.assertEqual(result.status, 405)

    def test_broken_json_does_not_leak_stack(self) -> None:
        result = self.client.request(
            "POST",
            "/api/v1/register",
            raw_body=b"{not json",
            content_type="application/json",
        )
        self.assertEqual(result.status, 400)
        self.assertEqual(result.json()["error"], "invalid_json")
        assert_no_stack(result, self)

    def test_empty_package_catalog(self) -> None:
        result = self.client.get("/api/v1/store/packages")
        self.assertEqual(result.status, 200)
        self.assertEqual(result.json(), [])


# --------------------------------------------------------------------------- #
# 2. 注册 / 登录
# --------------------------------------------------------------------------- #
class TestAccounts(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.server = core_server()
        cls.client = Client(cls.server.port)

    def test_register_and_password_is_hashed(self) -> None:
        username = unique_name("alice")
        password = "SecretPass123"
        result = self.client.post_json(
            "/api/v1/register", {"username": username, "password": password}
        )
        self.assertEqual(result.status, 201, result.text)
        data = result.json()
        self.assertEqual(data["username"], username)
        self.assertIsInstance(data["user_id"], int)
        self.assertGreater(data["user_id"], 0)

        row = self.server.db_query(
            "SELECT password_hash FROM users WHERE username = ?", (username,)
        )[0]
        stored = row["password_hash"]
        self.assertTrue(stored.startswith("pbkdf2_sha256$"))
        self.assertNotIn(password, stored)
        self.assertNotIn(password.encode(), self.server.db_bytes())

    def test_register_validation(self) -> None:
        cases = [
            ("bad", "Alice", "SecretPass123"),          # 大写不允许
            ("bad", "ab", "SecretPass123"),             # 太短
            ("bad", "has space", "SecretPass123"),      # 非法字符
            ("bad", "a" * 33, "SecretPass123"),         # 太长
            ("bad", unique_name("bob"), "short"),       # 密码太短
            ("bad", unique_name("bob"), None),          # 类型错误
        ]
        for _, username, password in cases:
            with self.subTest(username=username):
                payload = {"username": username}
                if password is not None:
                    payload["password"] = password
                result = self.client.post_json("/api/v1/register", payload)
                self.assertEqual(result.status, 400, result.text)
                self.assertFalse(result.json()["ok"])

    def test_duplicate_username_returns_409(self) -> None:
        username = unique_name("dup")
        first = self.client.post_json(
            "/api/v1/register", {"username": username, "password": "SecretPass123"}
        )
        self.assertEqual(first.status, 201)
        second = self.client.post_json(
            "/api/v1/register", {"username": username, "password": "OtherPass123"}
        )
        self.assertEqual(second.status, 409)
        self.assertEqual(second.json()["error"], "username_taken")

    def test_login_and_token(self) -> None:
        username = unique_name("carol")
        password = "SecretPass123"
        self.client.post_json(
            "/api/v1/register", {"username": username, "password": password}
        )
        result = self.client.post_json(
            "/api/v1/login", {"username": username, "password": password}
        )
        self.assertEqual(result.status, 200, result.text)
        data = result.json()
        self.assertGreater(len(data["token"]), 20)
        expires_at = parse_utc(data["expires_at"])
        self.assertGreater(expires_at, datetime.now(timezone.utc))

        # token 真的可用
        unlock = self.client.post_json(
            "/api/v1/unlock/request",
            {"device_id": "device-login-test"},
            token=data["token"],
        )
        self.assertEqual(unlock.status, 200, unlock.text)

    def test_login_failures(self) -> None:
        username = unique_name("dave")
        self.client.post_json(
            "/api/v1/register", {"username": username, "password": "SecretPass123"}
        )
        wrong = self.client.post_json(
            "/api/v1/login", {"username": username, "password": "WrongPass123"}
        )
        self.assertEqual(wrong.status, 401)
        self.assertEqual(wrong.json()["error"], "invalid_credentials")

        unknown = self.client.post_json(
            "/api/v1/login", {"username": "user" + unique_name("x"), "password": "Whatever123"}
        )
        self.assertEqual(unknown.status, 401)

        missing = self.client.post_json("/api/v1/login", {"username": username})
        self.assertEqual(missing.status, 400)

    def test_unlock_requires_bearer_token(self) -> None:
        missing = self.client.post_json(
            "/api/v1/unlock/request", {"device_id": "dev-1"}
        )
        self.assertEqual(missing.status, 401)
        self.assertEqual(missing.json()["error"], "missing_token")
        self.assertIn("Bearer", missing.header("WWW-Authenticate") or "")

        garbage = self.client.post_json(
            "/api/v1/unlock/request", {"device_id": "dev-1"}, token="not-a-real-token"
        )
        self.assertEqual(garbage.status, 401)
        self.assertEqual(garbage.json()["error"], "invalid_token")


# --------------------------------------------------------------------------- #
# 3. 解锁密钥签发 / 验证
# --------------------------------------------------------------------------- #
class TestUnlockKeys(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.server = core_server()
        cls.client = Client(cls.server.port)
        cls.username = unique_name("unlocker")
        cls.token = register_and_login(cls.client, cls.username)

    def _issue(self, device_id: str):
        result = self.client.post_json(
            "/api/v1/unlock/request", {"device_id": device_id}, token=self.token
        )
        self.assertEqual(result.status, 200, result.text)
        return result.json()

    def test_issue_verify_and_single_use(self) -> None:
        issued = self._issue("test-device-1")
        key = issued["key"]
        self.assertRegex(key, r"^PR(-[A-Z2-9]{4}){4}$")
        delta = (
            parse_utc(issued["expires_at"]) - datetime.now(timezone.utc)
        ).total_seconds()
        self.assertGreater(delta, 23.9 * 3600)
        self.assertLessEqual(delta, 24 * 3600 + 120)

        # 数据库里不能有明文密钥
        self.assertNotIn(key.encode(), self.server.db_bytes())
        stored = self.server.db_query(
            "SELECT key_hash, key_masked FROM unlock_keys ORDER BY id DESC LIMIT 1"
        )[0]
        self.assertNotIn(key, stored["key_hash"])
        self.assertTrue(stored["key_masked"].startswith("PR-****-****-****-"))

        verified = self.client.post_json(
            "/api/v1/unlock/verify", {"device_id": "test-device-1", "key": key}
        )
        self.assertEqual(verified.status, 200, verified.text)
        body = verified.json()
        self.assertTrue(body["ok"])
        self.assertIsInstance(body["unlock_id"], int)
        self.assertEqual(body["username"], self.username)

        used = self.server.db_query(
            "SELECT used_at FROM unlock_keys WHERE id = ?", (body["unlock_id"],)
        )[0]
        self.assertIsNotNone(used["used_at"])

        again = self.client.post_json(
            "/api/v1/unlock/verify", {"device_id": "test-device-1", "key": key}
        )
        self.assertEqual(again.status, 403)
        self.assertEqual(again.json()["error"], "key_already_used")
        assert_no_stack(again, self)

    def test_device_binding(self) -> None:
        issued = self._issue("device-A")
        wrong = self.client.post_json(
            "/api/v1/unlock/verify",
            {"device_id": "device-B", "key": issued["key"]},
        )
        self.assertEqual(wrong.status, 403)
        self.assertEqual(wrong.json()["error"], "device_mismatch")

        # 不匹配的尝试不会消耗密钥
        right = self.client.post_json(
            "/api/v1/unlock/verify",
            {"device_id": "device-A", "key": issued["key"]},
        )
        self.assertEqual(right.status, 200, right.text)

    def test_unknown_and_malformed_key(self) -> None:
        unknown = self.client.post_json(
            "/api/v1/unlock/verify",
            {"device_id": "device-X", "key": "PR-AAAA-BBBB-CCCC-DDDD"},
        )
        self.assertEqual(unknown.status, 404)
        self.assertEqual(unknown.json()["error"], "key_not_found")

        malformed = self.client.post_json(
            "/api/v1/unlock/verify", {"device_id": "device-X", "key": "hello"}
        )
        self.assertEqual(malformed.status, 400)
        self.assertEqual(malformed.json()["error"], "invalid_key_format")

        bad_device = self.client.post_json(
            "/api/v1/unlock/verify",
            {"device_id": "bad device", "key": "PR-AAAA-BBBB-CCCC-DDDD"},
        )
        self.assertEqual(bad_device.status, 400)

    def test_expired_key_is_rejected(self) -> None:
        pepper = self.server.db_query(
            "SELECT value FROM meta WHERE key = 'unlock_pepper'"
        )[0]["value"]
        key = auth.generate_unlock_key()
        canonical = auth.normalize_unlock_key(key)
        conn = sqlite3.connect(self.server.db_path, timeout=10)
        try:
            conn.execute(
                "INSERT INTO unlock_keys(key_hash, key_masked, device_id, user_id, "
                "issued_by, created_at, expires_at) VALUES(?,?,?,?,?,?,?)",
                (
                    auth.hash_unlock_key(pepper, canonical),
                    auth.mask_unlock_key(canonical),
                    "expired-device",
                    None,
                    "admin",
                    "2020-01-01T00:00:00Z",
                    "2020-01-02T00:00:00Z",
                ),
            )
            conn.commit()
        finally:
            conn.close()
        result = self.client.post_json(
            "/api/v1/unlock/verify", {"device_id": "expired-device", "key": key}
        )
        self.assertEqual(result.status, 403)
        self.assertEqual(result.json()["error"], "key_expired")


# --------------------------------------------------------------------------- #
# 4. 后台首次启动 / 强制改密 / 登录
# --------------------------------------------------------------------------- #
class TestAdminFirstRun(unittest.TestCase):
    NEW_KEY = "Formal-Admin-Key-2026"

    @classmethod
    def setUpClass(cls) -> None:
        cls.server = ServerProcess(cleanup=False)
        cls.temp_dirs = [cls.server.tmp_dir]
        cls.client = Client(cls.server.port)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.server.stop()
        for path in cls.temp_dirs:
            shutil.rmtree(path, ignore_errors=True)

    def test_01_first_run_banner_and_database(self) -> None:
        output = self.server.output
        self.assertIn("首次启动", output)
        temp_key = self.server.temp_key
        self.assertIsNotNone(temp_key, "启动横幅里没有临时密钥:\n" + output)
        self.assertRegex(temp_key, r"^[A-Z0-9]{20}$")
        self.assertIn(
            "http://127.0.0.1:%d/ht_admin" % self.server.port, output
        )

        rows = self.server.db_query(
            "SELECT key_hash, must_change FROM admin_keys WHERE id = 1"
        )
        self.assertEqual(len(rows), 1)
        self.assertTrue(rows[0]["key_hash"].startswith("pbkdf2_sha256$"))
        self.assertEqual(rows[0]["must_change"], 1)
        self.assertNotIn(temp_key, rows[0]["key_hash"])
        # 整个数据库文件里都不应出现临时密钥明文
        self.assertNotIn(temp_key.encode(), self.server.db_bytes())

    def test_02_login_page_style_and_cookie_flags(self) -> None:
        result = self.client.get("/ht_admin")
        self.assertEqual(result.status, 200)
        html = result.text
        self.assertIn('name="csrf"', html)
        self.assertIn("管理密钥", html)
        self.assertIn("#E8F5E9", html)  # 淡绿背景
        self.assertIn("#2E7D32", html)  # 主色
        self.assertIn('name="viewport"', html)  # 移动端
        self.assertIn("Content-Security-Policy", dict(result.headers))
        self.assertEqual(result.header("X-Frame-Options"), "DENY")

        cookie = result.cookies()[0] if result.cookies() else ""
        self.assertIn("HttpOnly", cookie)
        self.assertIn("SameSite=Lax", cookie)
        self.assertIn("Path=/ht_admin", cookie)
        self.assertNotIn("Secure", cookie)

        # 页面样式里不能出现固定像素宽度
        style = re.search(r"<style>(.*?)</style>", html, re.S)
        self.assertIsNotNone(style)
        self.assertNotIn("px", style.group(1).lower())

    def test_03_wrong_key_does_not_log_in(self) -> None:
        page = self.client.get("/ht_admin")
        csrf = extract_csrf(page.text)
        result = self.client.post_form(
            "/ht_admin/login", {"csrf": csrf, "key": "WRONG-KEY-000000"}
        )
        self.assertEqual(result.status, 401)
        self.assertIn("不正确", result.text)
        still_login = self.client.get("/ht_admin")
        self.assertEqual(still_login.status, 200)
        self.assertIn("请输入管理密钥", still_login.text)

    def test_04_temp_key_forces_change(self) -> None:
        temp_key = self.server.temp_key
        result = admin_login(self.client, temp_key)
        self.assertEqual(result.status, 302, result.text)
        self.assertEqual(result.header("Location"), "/ht_admin/change-key")
        self.assertTrue(any("HttpOnly" in cookie for cookie in result.cookies()))

        for path in (
            "/ht_admin",
            "/ht_admin/users",
            "/ht_admin/keys",
            "/ht_admin/packages",
        ):
            with self.subTest(path=path):
                blocked = self.client.get(path)
                self.assertEqual(blocked.status, 302, path)
                self.assertEqual(blocked.header("Location"), "/ht_admin/change-key")

        page = self.client.get("/ht_admin/change-key")
        self.assertEqual(page.status, 200)
        self.assertIn("临时密钥", page.text)
        self.assertIn('name="csrf"', page.text)

    def test_05_change_key_requires_csrf_and_confirmation(self) -> None:
        page = self.client.get("/ht_admin/change-key")
        csrf = extract_csrf(page.text)

        no_csrf = self.client.post_form(
            "/ht_admin/change-key",
            {"new_key": self.NEW_KEY, "confirm_key": self.NEW_KEY},
        )
        self.assertEqual(no_csrf.status, 403)
        self.assertIn("CSRF", no_csrf.text)

        mismatch = self.client.post_form(
            "/ht_admin/change-key",
            {"csrf": csrf, "new_key": self.NEW_KEY, "confirm_key": self.NEW_KEY + "x"},
        )
        self.assertEqual(mismatch.status, 400)
        rows = self.server.db_query("SELECT must_change FROM admin_keys WHERE id = 1")
        self.assertEqual(rows[0]["must_change"], 1)

        too_short = self.client.post_form(
            "/ht_admin/change-key",
            {"csrf": csrf, "new_key": "short", "confirm_key": "short"},
        )
        self.assertEqual(too_short.status, 400)

        changed = change_admin_key(self.client, self.NEW_KEY)
        self.assertEqual(changed.status, 302, changed.text)
        self.assertEqual(changed.header("Location"), "/ht_admin?msg=key_changed")

        rows = self.server.db_query("SELECT key_hash, must_change FROM admin_keys WHERE id = 1")
        self.assertEqual(rows[0]["must_change"], 0)
        self.assertTrue(rows[0]["key_hash"].startswith("pbkdf2_sha256$"))
        self.assertNotIn(self.NEW_KEY.encode(), self.server.db_bytes())

        dashboard = self.client.get("/ht_admin?msg=key_changed")
        self.assertEqual(dashboard.status, 200)
        self.assertIn("仪表盘", dashboard.text)
        self.assertIn("管理密钥已更新", dashboard.text)

    def test_06_logout_and_formal_login(self) -> None:
        dashboard = self.client.get("/ht_admin")
        csrf = extract_csrf(dashboard.text)
        logout = self.client.post_form("/ht_admin/logout", {"csrf": csrf})
        self.assertEqual(logout.status, 302)
        self.assertEqual(logout.header("Location"), "/ht_admin")
        self.assertNotIn("properos_admin", self.client.cookies)

        logged_out = self.client.get("/ht_admin")
        self.assertEqual(logged_out.status, 200)
        self.assertIn("请输入管理密钥", logged_out.text)

        old = admin_login(self.client, self.server.temp_key)
        self.assertEqual(old.status, 401)

        formal = admin_login(self.client, self.NEW_KEY)
        self.assertEqual(formal.status, 302, formal.text)
        self.assertEqual(formal.header("Location"), "/ht_admin")

        dashboard = self.client.get("/ht_admin")
        self.assertEqual(dashboard.status, 200)
        self.assertIn("仪表盘", dashboard.text)

    def test_07_restart_does_not_regenerate_key(self) -> None:
        old_tmp = self.server.tmp_dir
        old_db = self.server.db_path
        self.server.stop()
        self.__class__.server = ServerProcess(db_path=old_db, cleanup=False)
        self.__class__.client = Client(self.server.port)
        self.__class__.temp_dirs.extend([old_tmp, self.server.tmp_dir])
        self.assertIsNone(self.server.temp_key, self.server.output)
        self.assertNotIn("临时密钥", self.server.output)

        result = admin_login(self.client, self.NEW_KEY)
        self.assertEqual(result.status, 302, result.text)
        self.assertEqual(result.header("Location"), "/ht_admin")
        self.assertEqual(self.client.get("/ht_admin").status, 200)

    def test_99_csrf_origin_is_enforced(self) -> None:
        page = self.client.get("/ht_admin")
        self.assertEqual(page.status, 200)
        csrf = extract_csrf(page.text)
        evil = self.client.post_form(
            "/ht_admin/logout",
            {"csrf": csrf},
            origin_value="https://evil.example.net",
        )
        self.assertEqual(evil.status, 403)
        self.assertIn("Origin", evil.text)
        # 会话仍然有效
        self.assertEqual(self.client.get("/ht_admin").status, 200)


# --------------------------------------------------------------------------- #
# 5. 后台功能 + 应用包目录
# --------------------------------------------------------------------------- #
class TestAdminFeaturesAndPackages(unittest.TestCase):
    PACKAGE_BYTES = b"PPKG\x00properos-test-package\x01\x02\x03"
    FORMAL_KEY = "Feature-Admin-Key-2026"

    @classmethod
    def setUpClass(cls) -> None:
        cls.server = ServerProcess()
        cls.packages_dir = cls.server.packages_dir
        cls.package_name = "notes-1.2.0"
        with open(
            os.path.join(cls.packages_dir, cls.package_name + ".ppkg"), "wb"
        ) as handle:
            handle.write(cls.PACKAGE_BYTES)
        with open(
            os.path.join(cls.packages_dir, cls.package_name + ".json"),
            "w",
            encoding="utf-8",
        ) as handle:
            json.dump(
                {
                    "id": "notes",
                    "name": "Notes",
                    "version": "1.2.0",
                    "summary": "轻量笔记应用",
                    "author": "ByUsi Studio",
                    "categories": ["utility"],
                },
                handle,
                ensure_ascii=False,
            )
        # 没有元数据的包也应该能列出（id/version 从文件名推断）
        with open(
            os.path.join(cls.packages_dir, "solo-0.9.papp"), "wb"
        ) as handle:
            handle.write(b"PAPP-solo")

        cls.client = Client(cls.server.port)
        cls.username = unique_name("featureuser")
        try:
            cls.user_token = register_and_login(cls.client, cls.username)

            temp_key = cls.server.temp_key
            assert temp_key, cls.server.output
            login = admin_login(cls.client, temp_key)
            assert login.status == 302, login.text
            changed = change_admin_key(cls.client, cls.FORMAL_KEY)
            assert changed.status == 302, changed.text
        except Exception:
            cls.server.stop()
            raise

    @classmethod
    def tearDownClass(cls) -> None:
        cls.server.stop()

    def test_dashboard_counts(self) -> None:
        result = self.client.get("/ht_admin")
        self.assertEqual(result.status, 200)
        for text in ("用户数", "解锁密钥", "应用包", "最近注册", "最近解锁"):
            self.assertIn(text, result.text)
        self.assertIn(self.username, result.text)
        self.assertIn("已设置", result.text)

    def test_users_page(self) -> None:
        result = self.client.get("/ht_admin/users")
        self.assertEqual(result.status, 200)
        self.assertIn(self.username, result.text)
        self.assertIn("搜索", result.text)

    def test_catalog_lists_packages(self) -> None:
        result = self.client.get("/api/v1/store/packages")
        self.assertEqual(result.status, 200)
        packages = result.json()
        self.assertEqual(len(packages), 2, packages)
        by_id = {item["id"]: item for item in packages}
        self.assertIn("notes", by_id)
        self.assertIn("solo", by_id)
        notes = by_id["notes"]
        self.assertEqual(notes["version"], "1.2.0")
        self.assertEqual(notes["name"], "Notes")
        self.assertEqual(notes["size"], len(self.PACKAGE_BYTES))
        self.assertEqual(
            notes["download_url"], "/api/v1/store/packages/notes/1.2.0/download"
        )
        self.assertNotIn("path", notes)
        for item in packages:
            self.assertTrue(
                item["filename"].endswith((".ppkg", ".papp")), item
            )
            self.assertNotIn(item["filename"], ("notes-1.2.0.json",))

    def test_package_download(self) -> None:
        result = self.client.get("/api/v1/store/packages/notes/1.2.0/download")
        self.assertEqual(result.status, 200)
        self.assertEqual(result.body, self.PACKAGE_BYTES)
        self.assertEqual(
            result.header("Content-Type"), "application/octet-stream"
        )
        self.assertIn("attachment", result.header("Content-Disposition") or "")
        self.assertEqual(result.header("X-Content-Type-Options"), "nosniff")

        head = self.client.head("/api/v1/store/packages/notes/1.2.0/download")
        self.assertEqual(head.status, 200)
        self.assertEqual(head.body, b"")
        self.assertEqual(
            head.header("Content-Length"), str(len(self.PACKAGE_BYTES))
        )

    def test_package_download_path_traversal(self) -> None:
        traversal_paths = (
            "/api/v1/store/packages/..%2F..%2Fetc%2Fpasswd/1.2.0/download",
            "/api/v1/store/packages/%2e%2e/%2e%2e/etc/passwd/download",
            "/api/v1/store/packages/notes/..%2F..%2F..%2Fproperos.db/download",
            "/api/v1/store/packages/..%5C..%5Cwindows%5Cwin.ini/1.2.0/download",
            "/api/v1/store/packages/../../1.2.0/download",
            "/api/v1/store/packages/notes/../../download",
            "/api/v1/store/packages//1.2.0/download",
            "/api/v1/store/packages/notes/1.2.0/download/../../../../etc/passwd",
            "/api/v1/store/packages/%252e%252e%252fetc%252fpasswd/1.2.0/download",
            "/api/v1/store/packages/notes/9.9.9/download",
            "/api/v1/store/packages/does-not-exist/1.0.0/download",
        )
        for path in traversal_paths:
            with self.subTest(path=path):
                result = self.client.get(path)
                self.assertEqual(result.status, 404, result.text)
                self.assertNotIn("root:", result.text)
                self.assertNotIn(b"PPKG", result.body)
                self.assertFalse(result.json()["ok"])
                assert_no_stack(result, self)

    def test_package_download_rejects_nul_byte(self) -> None:
        result = self.client.get("/api/v1/store/packages/notes%00/1.2.0/download")
        self.assertEqual(result.status, 400)
        self.assertFalse(result.json()["ok"])

    def test_admin_issue_and_revoke_key(self) -> None:
        page = self.client.get("/ht_admin/keys")
        self.assertEqual(page.status, 200)
        csrf = extract_csrf(page.text)

        invalid = self.client.post_form(
            "/ht_admin/keys", {"csrf": csrf, "device_id": "../evil"}
        )
        self.assertEqual(invalid.status, 200)
        self.assertIn("不合法", invalid.text)
        rows = self.server.db_query(
            "SELECT COUNT(*) AS n FROM unlock_keys WHERE device_id = '../evil'"
        )
        self.assertEqual(rows[0]["n"], 0)

        issued = self.client.post_form(
            "/ht_admin/keys", {"csrf": csrf, "device_id": "admin-device-1"}
        )
        self.assertEqual(issued.status, 200, issued.text)
        key = extract_unlock_key(issued.text)
        self.assertIsNotNone(key, issued.text)
        self.assertRegex(key, r"^PR(-[A-Z2-9]{4}){4}$")

        verified = self.client.post_json(
            "/api/v1/unlock/verify", {"device_id": "admin-device-1", "key": key}
        )
        self.assertEqual(verified.status, 200, verified.text)
        self.assertEqual(verified.json()["username"], "admin")

        # 与管理页面展示的掩码规则一致
        self.assertIn(auth.mask_unlock_key(key), issued.text)

    def test_admin_revoke_key(self) -> None:
        page = self.client.get("/ht_admin/keys")
        csrf = extract_csrf(page.text)
        issued = self.client.post_form(
            "/ht_admin/keys", {"csrf": csrf, "device_id": "admin-device-revoke"}
        )
        self.assertEqual(issued.status, 200, issued.text)
        key = extract_unlock_key(issued.text)
        self.assertIsNotNone(key)

        row = self.server.db_query(
            "SELECT id FROM unlock_keys WHERE device_id = ? ORDER BY id DESC LIMIT 1",
            ("admin-device-revoke",),
        )[0]
        revoked = self.client.post_form(
            "/ht_admin/keys/%d/revoke" % int(row["id"]), {"csrf": csrf}
        )
        self.assertEqual(revoked.status, 302, revoked.text)
        self.assertEqual(revoked.header("Location"), "/ht_admin/keys?msg=revoked")

        verify = self.client.post_json(
            "/api/v1/unlock/verify",
            {"device_id": "admin-device-revoke", "key": key},
        )
        self.assertEqual(verify.status, 403)
        self.assertEqual(verify.json()["error"], "key_revoked")

        listing = self.client.get("/ht_admin/keys")
        self.assertIn("已吊销", listing.text)

    def test_admin_packages_page(self) -> None:
        result = self.client.get("/ht_admin/packages")
        self.assertEqual(result.status, 200)
        self.assertIn("notes", result.text)
        self.assertIn("1.2.0", result.text)
        self.assertIn("/api/v1/store/packages/notes/1.2.0/download", result.text)


# --------------------------------------------------------------------------- #
# 6. 解锁密钥管理页统计
# --------------------------------------------------------------------------- #
class TestAdminLogoutFlow(unittest.TestCase):
    """后台注销 + Origin 校验的独立流程（不依赖上面类的执行顺序）。"""

    @classmethod
    def setUpClass(cls) -> None:
        cls.server = ServerProcess()
        cls.client = Client(cls.server.port)
        cls.key = "Logout-Flow-Key-2026"
        try:
            login = admin_login(cls.client, cls.server.temp_key)
            assert login.status == 302, login.text
            assert change_admin_key(cls.client, cls.key).status == 302
        except Exception:
            cls.server.stop()
            raise

    @classmethod
    def tearDownClass(cls) -> None:
        cls.server.stop()

    def test_cross_origin_post_rejected(self) -> None:
        page = self.client.get("/ht_admin")
        csrf = extract_csrf(page.text)
        result = self.client.post_form(
            "/ht_admin/keys",
            {"csrf": csrf, "device_id": "evil-device"},
            origin_value="https://evil.example.net",
        )
        self.assertEqual(result.status, 403)
        rows = self.server.db_query(
            "SELECT COUNT(*) AS n FROM unlock_keys WHERE device_id = 'evil-device'"
        )
        self.assertEqual(rows[0]["n"], 0)

    def test_logout_clears_session(self) -> None:
        page = self.client.get("/ht_admin")
        csrf = extract_csrf(page.text)
        result = self.client.post_form("/ht_admin/logout", {"csrf": csrf})
        self.assertEqual(result.status, 302)
        self.assertNotIn("properos_admin", self.client.cookies)
        self.assertIn("请输入管理密钥", self.client.get("/ht_admin").text)


# --------------------------------------------------------------------------- #
# 7. 旧库迁移
# --------------------------------------------------------------------------- #
class TestDatabaseMigration(unittest.TestCase):
    def test_upgrade_v1_with_backup_and_preserve_data(self) -> None:
        tmp_dir = tempfile.mkdtemp(prefix="properos-migrate-")
        path = os.path.join(tmp_dir, "legacy.db")
        try:
            conn = sqlite3.connect(path)
            try:
                conn.executescript(db.SCHEMA)
                conn.execute(
                    "INSERT INTO meta(key, value) VALUES('schema_version', '1')"
                )
                conn.execute(
                    "INSERT INTO users(username, password_hash, created_at) "
                    "VALUES('legacy', 'hash', '2026-01-01T00:00:00Z')"
                )
                conn.commit()
            finally:
                conn.close()

            result = db.init_db(path)
            self.assertEqual(result["from_version"], 1)
            self.assertEqual(result["to_version"], db.SCHEMA_VERSION)
            self.assertTrue(result["migrated"])
            self.assertTrue(result["backup"])
            self.assertTrue(os.path.exists(result["backup"]))

            conn = sqlite3.connect(path)
            try:
                version = conn.execute(
                    "SELECT value FROM meta WHERE key='schema_version'"
                ).fetchone()[0]
                tables = {
                    row[0]
                    for row in conn.execute(
                        "SELECT name FROM sqlite_master WHERE type='table'"
                    )
                }
                users = conn.execute(
                    "SELECT COUNT(*) FROM users WHERE username='legacy'"
                ).fetchone()[0]
            finally:
                conn.close()
            self.assertEqual(int(version), db.SCHEMA_VERSION)
            for table in ("audit_logs", "devices", "package_uploads", "package_stats"):
                self.assertIn(table, tables)
            self.assertEqual(users, 1)

            second = db.init_db(path)
            self.assertFalse(second["migrated"])
            self.assertIsNone(second["backup"])
        finally:
            shutil.rmtree(tmp_dir, ignore_errors=True)


# --------------------------------------------------------------------------- #
# 8. 新增功能：设备 / 改密 / 上传审核 / 审计
# --------------------------------------------------------------------------- #
class TestNewFeatures(unittest.TestCase):
    FORMAL_KEY = "New-Features-Admin-Key-2026"

    @classmethod
    def setUpClass(cls) -> None:
        cls.uploads_dir = tempfile.mkdtemp(prefix="properos-uploads-")
        cls.server = ServerProcess(
            extra_env={"PROPEROS_UPLOADS_DIR": cls.uploads_dir}
        )
        with open(
            os.path.join(cls.server.packages_dir, "notes-1.2.0.ppkg"), "wb"
        ) as handle:
            handle.write(b"PPKG-notes")
        with open(
            os.path.join(cls.server.packages_dir, "notes-1.2.0.json"),
            "w",
            encoding="utf-8",
        ) as handle:
            json.dump(
                {
                    "id": "notes",
                    "name": "Notes",
                    "version": "1.2.0",
                    "categories": ["utility"],
                    "author": "ByUsi",
                },
                handle,
            )
        cls.client = Client(cls.server.port)
        cls.username = unique_name("newfeat")
        try:
            cls.token = register_and_login(cls.client, cls.username)
            login = admin_login(cls.client, cls.server.temp_key)
            assert login.status == 302, login.text
            assert change_admin_key(cls.client, cls.FORMAL_KEY).status == 302
        except Exception:
            cls.server.stop()
            raise

    @classmethod
    def tearDownClass(cls) -> None:
        cls.server.stop()
        shutil.rmtree(cls.uploads_dir, ignore_errors=True)

    def test_user_devices_and_password(self) -> None:
        request = self.client.post_json(
            "/api/v1/unlock/request",
            {"device_id": "feat-device-1", "platform": "properos"},
            token=self.token,
        )
        self.assertEqual(request.status, 200, request.text)
        key = request.json()["key"]
        verified = self.client.post_json(
            "/api/v1/unlock/verify", {"device_id": "feat-device-1", "key": key}
        )
        self.assertEqual(verified.status, 200, verified.text)

        devices = self.client.get("/api/v1/devices", token=self.token).json()
        self.assertTrue(
            any(item["device_id"] == "feat-device-1" for item in devices["items"]),
            devices,
        )
        unlocks = self.client.get("/api/v1/unlocks", token=self.token).json()
        self.assertGreaterEqual(unlocks["total"], 1)

        bad = self.client.post_json(
            "/api/v1/password",
            {"old_password": "wrong", "new_password": "NewSecret123"},
            token=self.token,
        )
        self.assertEqual(bad.status, 403)
        changed = self.client.post_json(
            "/api/v1/password",
            {"old_password": "SecretPass123", "new_password": "NewSecret123"},
            token=self.token,
        )
        self.assertEqual(changed.status, 200, changed.text)
        new_token = changed.json()["token"]
        self.assertEqual(self.client.get("/api/v1/me", token=self.token).status, 401)
        me = self.client.get("/api/v1/me", token=new_token)
        self.assertEqual(me.status, 200)
        self.assertEqual(me.json()["user"]["username"], self.username)

        page = self.client.get("/ht_admin/devices")
        self.assertEqual(page.status, 200)
        csrf = extract_csrf(page.text)
        revoked = self.client.post_form(
            "/ht_admin/devices",
            {"csrf": csrf, "device_id": "feat-device-1"},
        )
        self.assertEqual(revoked.status, 302, revoked.text)
        blocked = self.client.post_json(
            "/api/v1/unlock/request",
            {"device_id": "feat-device-1"},
            token=new_token,
        )
        self.assertEqual(blocked.status, 403)
        self.assertEqual(blocked.json()["error"], "device_revoked")
        self.__class__.token = new_token

    def test_upload_config_and_entry(self) -> None:
        config = self.client.get("/api/v1/config").json()
        upload = config.get("upload") or {}
        self.assertTrue(upload.get("enabled"))
        self.assertIn(".ppkg", upload.get("extensions") or [])
        self.assertIn(".papp", upload.get("extensions") or [])
        self.assertGreater(int(upload.get("max_bytes") or 0), 0)
        self.assertEqual(upload.get("page_url"), SITE + "/upload")

        redirect = self.client.get("/upload")
        self.assertEqual(redirect.status, 302)
        self.assertEqual(redirect.header("Location"), SITE + "/upload")

    def test_catalog_filter_and_upload_review(self) -> None:
        filtered = self.client.get(
            "/api/v1/store/packages?q=note&category=utility&sort=name"
        ).json()
        self.assertEqual([item["id"] for item in filtered], ["notes"])

        payload = b"PPKG-uploaded"
        query = urlencode(
            {
                "id": "featapp",
                "version": "1.0.0",
                "filename": "featapp-1.0.0.ppkg",
                "name": "Feat App",
                "summary": "uploaded",
                "author": "tester",
                "categories": "utility,tools",
            }
        )
        upload = self.client.request(
            "POST",
            "/api/v1/store/packages/upload?" + query,
            raw_body=payload,
            content_type="application/octet-stream",
            token=self.token,
        )
        self.assertEqual(upload.status, 201, upload.text)
        upload_id = upload.json()["upload_id"]
        mine = self.client.get(
            "/api/v1/store/packages/uploads", token=self.token
        ).json()
        self.assertEqual(mine["items"][0]["status"], "pending")

        page = self.client.get("/ht_admin/uploads")
        self.assertEqual(page.status, 200)
        csrf = extract_csrf(page.text)
        approved = self.client.post_form(
            "/ht_admin/uploads/%d/approve" % upload_id, {"csrf": csrf}
        )
        self.assertEqual(approved.status, 302, approved.text)
        catalog = self.client.get("/api/v1/store/packages").json()
        self.assertTrue(
            any(
                item["id"] == "featapp" and item["version"] == "1.0.0"
                for item in catalog
            ),
            catalog,
        )

        downloaded = self.client.get("/api/v1/store/packages/featapp/1.0.0/download")
        self.assertEqual(downloaded.status, 200)
        self.assertEqual(downloaded.body, payload)
        versions = self.client.get("/api/v1/store/packages/featapp/versions").json()
        self.assertEqual(versions["versions"][0]["download_count"], 1)

        for path in (
            "/ht_admin/devices",
            "/ht_admin/uploads?status=all",
            "/ht_admin/logs",
            "/ht_admin/packages",
        ):
            result = self.client.get(path)
            self.assertEqual(result.status, 200, path)
        logs = self.client.get("/ht_admin/logs").text
        for action in ("package.approve", "admin.login", "admin.key_change"):
            self.assertIn(action, logs)


if __name__ == "__main__":
    unittest.main(verbosity=2)
