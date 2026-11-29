"""docs.cdifit.com 账户 API 适配层。

ProperOS 的账户体系不直接保存第三方密码：当 CDIFIT_MODE=proxy 时，
yunserverapi 的注册/登录会转发给 docs.cdifit.com 的账户 API，成功后只在本
地建立镜像用户（随机密码），用于签发本服务的 token。

上游接口按下面约定实现（路径可用环境变量覆盖，便于对方 API 调整）：

    POST {CDIFIT_API_BASE}{CDIFIT_LOGIN_PATH}
         {"username": "...", "password": "...",
          "client_id": "...", "client_secret": "..."}
      -> 200 {"access_token"|"token": "...", "username"?: "...",
              "user": {"username"?: "..."}}
      -> 401/403 用户名或密码错误

    POST {CDIFIT_API_BASE}{CDIFIT_REGISTER_PATH}
         同上请求体
      -> 201/200 {"ok": true, ...}；409 用户名已存在

所有请求 8 秒超时；错误统一抛 CdifitError，由 app.py 映射为 HTTP 响应。
"""
from __future__ import annotations

import json
import os
import urllib.error
import urllib.request
from typing import Any, Dict, Optional


class CdifitError(Exception):
    def __init__(self, status: int, message: str) -> None:
        super().__init__(message)
        self.status = status
        self.message = message


def _env(name: str, default: str) -> str:
    value = os.environ.get(name, "").strip()
    return value or default


def _base() -> str:
    return _env("CDIFIT_API_BASE", "https://docs.cdifit.com/api").rstrip("/")


def _mode() -> str:
    return _env("CDIFIT_MODE", "off").lower()


def enabled() -> bool:
    return _mode() in ("proxy", "cdifit", "remote")


def _client() -> tuple[str, str]:
    return (
        _env("CDIFIT_CLIENT_ID", "properos-yun"),
        os.environ.get("CDIFIT_CLIENT_SECRET", ""),
    )


def _post(path_env: str, default_path: str, payload: Dict[str, Any]) -> Dict[str, Any]:
    client_id, secret = _client()
    body = dict(payload)
    body["client_id"] = client_id
    if secret:
        body["client_secret"] = secret
    data = json.dumps(body).encode("utf-8")
    url = _base() + _env(path_env, default_path)
    request = urllib.request.Request(
        url,
        data=data,
        method="POST",
        headers={
            "Content-Type": "application/json",
            "Accept": "application/json",
            "User-Agent": "properos-yun/1.0",
        },
    )
    try:
        with urllib.request.urlopen(request, timeout=8) as response:
            raw = response.read(1 << 20)
            try:
                parsed = json.loads(raw.decode("utf-8") or "{}")
            except (UnicodeDecodeError, json.JSONDecodeError):
                parsed = {}
            return parsed if isinstance(parsed, dict) else {}
    except urllib.error.HTTPError as exc:
        message = "上游账户服务拒绝请求"
        try:
            detail = json.loads(exc.read(1 << 16).decode("utf-8") or "{}")
            if isinstance(detail, dict):
                message = str(detail.get("error") or detail.get("message") or message)
        except Exception:
            pass
        if exc.code in (401, 403):
            return {"_error": "invalid_credentials", "_status": 401, "_message": message}
        if exc.code == 409:
            return {"_error": "username_taken", "_status": 409, "_message": message}
        raise CdifitError(502, message)
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        raise CdifitError(502, "无法连接上游账户服务：%s" % exc)
    except Exception as exc:  # 兜底，不向上游泄露细节
        raise CdifitError(502, "上游账户服务异常：%s" % exc)


def login(username: str, password: str) -> Dict[str, Any]:
    result = _post("CDIFIT_LOGIN_PATH", "/auth/login",
                   {"username": username, "password": password})
    if result.get("_error"):
        raise CdifitError(int(result.get("_status", 401)), str(result.get("_message")))
    token = result.get("access_token") or result.get("token") or ""
    user = result.get("user")
    name: Optional[str] = None
    if isinstance(user, dict):
        name = user.get("username") or user.get("name")
    name = name or result.get("username") or username
    return {"username": name, "upstream_token": token, "upstream": result}


def register(username: str, password: str) -> Dict[str, Any]:
    result = _post("CDIFIT_REGISTER_PATH", "/auth/register",
                   {"username": username, "password": password})
    if result.get("_error"):
        raise CdifitError(int(result.get("_status", 400)), str(result.get("_message")))
    return {"username": result.get("username") or username, "upstream": result}
