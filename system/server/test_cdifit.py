"""cdifit.py 的离线单元测试：用本地 mock 模拟 Cloudreve v4 的响应。"""
from __future__ import annotations

import json
import os
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs

import cdifit


class MockHandler(BaseHTTPRequestHandler):
    routes = {}

    def log_message(self, *_args):
        pass

    def _reply(self, payload, status=200):
        raw = json.dumps(payload).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_POST(self):  # noqa: N802
        size = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(size).decode()
        handler = self.routes.get((self.command, self.path))
        if handler is None:
            self._reply({"code": 404, "msg": "not found"}, 404)
            return
        handler(self, body)

    def do_GET(self):  # noqa: N802
        handler = self.routes.get((self.command, self.path))
        if handler is None:
            self._reply({"code": 404, "msg": "not found"}, 404)
            return
        handler(self, "")

    def do_PUT(self):  # noqa: N802
        self.do_POST()

    def do_DELETE(self):  # noqa: N802
        self.do_POST()


class MockServer:
    def __enter__(self):
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), MockHandler)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()
        return self

    def __exit__(self, *_exc):
        self.httpd.shutdown()
        self.httpd.server_close()


class CdifitTests(unittest.TestCase):
    def setUp(self):
        MockHandler.routes = {}
        self.env = dict(os.environ)
        self.server = MockServer().__enter__()
        os.environ["CDIFIT_API_BASE"] = "http://127.0.0.1:%d" % self.server.port
        os.environ["CDIFIT_MODE"] = "proxy"
        os.environ["CDIFIT_CLIENT_ID"] = "cid"
        os.environ["CDIFIT_CLIENT_SECRET"] = "secret"

    def tearDown(self):
        self.server.__exit__(None, None, None)
        os.environ.clear()
        os.environ.update(self.env)

    def test_password_login_success(self):
        def handler(h, body):
            data = json.loads(body)
            self.assertEqual(data["email"], "a@b.c")
            h._reply({"code": 0, "data": {
                "user": {"id": "u1", "email": "a@b.c", "nickname": "Alice"},
                "token": {"access_token": "at", "refresh_token": "rt",
                          "access_expires": "x", "refresh_expires": "y"},
            }, "msg": ""})
        MockHandler.routes[("POST", "/api/v4/session/token")] = handler
        info = cdifit.password_login("a@b.c", "pw")
        self.assertEqual(info["user_id"], "u1")
        self.assertEqual(info["access_token"], "at")
        self.assertEqual(info["nickname"], "Alice")

    def test_invalid_credentials_maps_401(self):
        MockHandler.routes[("POST", "/api/v4/session/token")] = (
            lambda h, b: h._reply({"code": 40020, "msg": "wrong", "data": None}))
        with self.assertRaises(cdifit.CdifitError) as ctx:
            cdifit.password_login("a@b.c", "bad")
        self.assertEqual(ctx.exception.status, 401)
        self.assertEqual(ctx.exception.code, 40020)

    def test_2fa_maps_428_with_session(self):
        MockHandler.routes[("POST", "/api/v4/session/token")] = (
            lambda h, b: h._reply({"code": 203, "data": "sess-1", "msg": ""}))
        with self.assertRaises(cdifit.CdifitError) as ctx:
            cdifit.password_login("a@b.c", "pw")
        self.assertEqual(ctx.exception.status, 428)
        self.assertEqual(ctx.exception.data, "sess-1")

    def test_captcha_maps_message(self):
        MockHandler.routes[("POST", "/api/v4/session/token")] = (
            lambda h, b: h._reply({"code": 40026, "msg": "captcha", "data": None}))
        with self.assertRaises(cdifit.CdifitError) as ctx:
            cdifit.password_login("a@b.c", "pw")
        self.assertEqual(ctx.exception.status, 400)
        self.assertIn("验证码", ctx.exception.message)

    def test_userinfo(self):
        def handler(h, body):
            self.assertEqual(h.headers.get("Authorization"), "Bearer at")
            h._reply({"sub": "u1", "name": "Alice", "email": "a@b.c"})
        MockHandler.routes[("GET", "/api/v4/session/oauth/userinfo")] = handler
        info = cdifit.userinfo("at")
        self.assertEqual(info["email"], "a@b.c")

    def test_refresh(self):
        MockHandler.routes[("POST", "/api/v4/session/token/refresh")] = (
            lambda h, b: h._reply({"code": 0, "data": {
                "access_token": "at2", "refresh_token": "rt2"}, "msg": ""}))
        data = cdifit.refresh("rt")
        self.assertEqual(data["access_token"], "at2")

    def test_captcha(self):
        MockHandler.routes[("GET", "/api/v4/site/captcha")] = (
            lambda h, b: h._reply({"code": 0, "data": {
                "image": "data:image/png;base64,xx", "ticket": "t1"}, "msg": ""}))
        data = cdifit.captcha()
        self.assertEqual(data["image"], "data:image/png;base64,xx")
        self.assertEqual(data["ticket"], "t1")

    def test_finish_2fa_body(self):
        def handler(h, body):
            data = json.loads(body)
            self.assertEqual(data["opt"], "123456")
            self.assertEqual(data["session_id"], "sess-1")
            h._reply({"code": 0, "data": {
                "user": {"id": "u1", "email": "a@b.c"},
                "token": {"access_token": "at"}}, "msg": ""})
        MockHandler.routes[("POST", "/api/v4/session/token/2fa")] = handler
        info = cdifit.finish_2fa("sess-1", "123456")
        self.assertEqual(info["access_token"], "at")

    def test_oauth_exchange_direct_token(self):
        def handler(h, body):
            form = parse_qs(body)
            self.assertEqual(form["code"][0], "code1")
            h._reply({"access_token": "at", "refresh_token": "rt",
                      "token_type": "Bearer", "expires_in": 3600})
        MockHandler.routes[("POST", "/api/v4/session/oauth/token")] = handler
        data = cdifit.oauth_exchange("code1")
        self.assertEqual(data["access_token"], "at")

    def test_oauth_authorize_url(self):
        url = cdifit.oauth_authorize_url("state1")
        self.assertIn("/session/authorize?", url)
        self.assertIn("client_id=cid", url)
        self.assertIn("state=state1", url)

    def test_sign_up_success(self):
        def handler(h, body):
            data = json.loads(body)
            self.assertEqual(data["email"], "a@b.c")
            self.assertEqual(data["captcha"], "abcd")
            self.assertEqual(data["ticket"], "t1")
            h._reply({"code": 0, "data": {
                "id": "u1", "email": "a@b.c", "nickname": "Alice",
                "status": "active"}, "msg": ""})
        MockHandler.routes[("POST", "/api/v4/user")] = handler
        info = cdifit.sign_up("a@b.c", "password123", "abcd", "t1")
        self.assertEqual(info["id"], "u1")
        self.assertEqual(info["status"], "active")

    def test_network_error_maps_502(self):
        os.environ["CDIFIT_API_BASE"] = "http://127.0.0.1:1"
        with self.assertRaises(cdifit.CdifitError) as ctx:
            cdifit.password_login("a@b.c", "pw")
        self.assertEqual(ctx.exception.status, 502)


if __name__ == "__main__":
    unittest.main(verbosity=2)
