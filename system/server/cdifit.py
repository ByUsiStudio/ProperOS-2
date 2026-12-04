"""Cdifit（Cloudreve v4）账户 API 适配层。

真实服务在 https://www.cdifit.cn，接口文档在 https://docs.cdifit.com。
本模块对接的是 Cloudreve v4 的 JSON API（以 cloudrevev4.apifox.cn 为准）：

    密码登录   POST   /api/v4/session/token            {"email","password"[,"captcha","ticket"]}
    2FA 完成   POST   /api/v4/session/token/2fa        {"opt","session_id"}
    刷新令牌   POST   /api/v4/session/token/refresh    {"refresh_token"}
    退出登录   DELETE /api/v4/session/token            {"refresh_token"}
    用户信息   GET    /api/v4/session/oauth/userinfo   Authorization: Bearer
    注册账户   POST   /api/v4/user                     {"email","password","language"[,"captcha","ticket"]}
    获取验证码 GET    /api/v4/site/captcha             -> {"image","ticket"}
    OAuth 换码 POST   /api/v4/session/oauth/token      form: grant_type/client_id/client_secret/code

除 OAuth 换码外，响应统一为 {"code":0,"data":...,"msg":""}；
除 HTTP 状态码外还要看 code（40020 凭据错误、40026 验证码、203 需要 2FA 等）。

CDIFIT_MODE=proxy 时启用；具体凭据/回调由环境变量提供：
    CDIFIT_CLIENT_ID / CDIFIT_CLIENT_SECRET / CDIFIT_REDIRECT_URI
    CDIFIT_API_BASE（默认 https://www.cdifit.cn）
    CDIFIT_SCOPE（默认 openid profile offline_access Files.Write）
"""
from __future__ import annotations

import json
import os
import urllib.error
import urllib.parse
import urllib.request
from typing import Any, Dict, Optional, Tuple


class CdifitError(Exception):
    def __init__(self, status: int, message: str, code: Optional[int] = None,
                 data: Any = None) -> None:
        super().__init__(message)
        self.status = status          # 建议映射到的 HTTP 状态
        self.message = message
        self.code = code              # Cloudreve code
        self.data = data


def _env(name: str, default: str = "") -> str:
    value = os.environ.get(name, "").strip()
    return value or default


def _base() -> str:
    return _env("CDIFIT_API_BASE", "https://www.cdifit.cn").rstrip("/")


def _mode() -> str:
    return _env("CDIFIT_MODE", "off").lower()


def enabled() -> bool:
    return _mode() in ("proxy", "cdifit", "remote")


def client_id() -> str:
    return _env("CDIFIT_CLIENT_ID")


def client_secret() -> str:
    return _env("CDIFIT_CLIENT_SECRET")


def redirect_uri() -> str:
    return _env("CDIFIT_REDIRECT_URI", "https://yunserverapi.520world.top/api/v1/cdifit/oauth/callback")


def scope() -> str:
    return _env("CDIFIT_SCOPE", "openid profile offline_access Files.Write")


def _request(method: str, path: str, *, json_body: Any = None,
             form_body: Optional[Dict[str, str]] = None,
             token: Optional[str] = None) -> Any:
    url = path if path.startswith("http") else _base() + path
    data = None
    headers = {
        "Accept": "application/json",
        "User-Agent": "ProperOS-Yun/1.0 (+https://www.520world.top)",
    }
    if token:
        headers["Authorization"] = "Bearer " + token
    if json_body is not None:
        data = json.dumps(json_body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    elif form_body is not None:
        data = urllib.parse.urlencode(form_body).encode("utf-8")
        headers["Content-Type"] = "application/x-www-form-urlencoded"

    request = urllib.request.Request(url, data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(request, timeout=10) as response:
            raw = response.read(1 << 20)
    except urllib.error.HTTPError as exc:
        raw = exc.read(1 << 16)
        raise CdifitError(502, "Cdifit 返回 HTTP %s" % exc.code,
                          data=_try_json(raw))
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        raise CdifitError(502, "无法连接 Cdifit：%s" % exc)

    payload = _try_json(raw)
    if not isinstance(payload, dict):
        raise CdifitError(502, "Cdifit 返回了非 JSON 响应")
    return payload


def _try_json(raw: bytes) -> Any:
    try:
        return json.loads(raw.decode("utf-8") or "{}")
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None


_CODE_MESSAGES = {
    40017: "Cdifit 账户已被封禁",
    40018: "Cdifit 账户未激活",
    40019: "Cdifit 未开启该功能",
    40020: "Cdifit 邮箱或密码错误",
    40021: "Cdifit 用户不存在",
    40022: "2FA 验证码错误",
    40026: "请输入正确的图形验证码",
    40027: "图形验证码已刷新，请重新输入",
    40032: "该邮箱已在 Cdifit 注册",
    40033: "验证邮件发送过于频繁，请稍后再试",
    40034: "Cdifit 账户无法激活，请联系 Cdifit",
    40069: "Cdifit 密码错误",
}

# 需要前端重新获取图形验证码的业务码
CAPTCHA_CODES = (40026, 40027)


def _unwrap(payload: Dict[str, Any]) -> Any:
    code = payload.get("code", 0)
    try:
        code = int(code)
    except (TypeError, ValueError):
        code = 0
    if code == 0:
        return payload.get("data")
    message = str(_CODE_MESSAGES.get(code) or payload.get("msg") or "Cdifit 请求失败")
    if code in (40020, 40021, 40069):
        status = 401
    elif code in CAPTCHA_CODES:
        status = 400
    elif code == 203:
        status = 428            # 需要 2FA
    elif code in (40017, 40018, 40019, 40034):
        status = 403
    elif code == 40032:
        status = 409
    elif code == 40033:
        status = 429
    else:
        status = 502
    raise CdifitError(status, message, code=code, data=payload.get("data"))


def password_login(account: str, password: str, captcha: str = "",
                   ticket: str = "") -> Dict[str, Any]:
    """Cloudreve 密码登录。account 为邮箱（也兼容用户名，服务端按邮箱校验）。"""
    body: Dict[str, Any] = {"email": account, "password": password}
    if captcha:
        body["captcha"] = captcha
    if ticket:
        body["ticket"] = ticket
    data = _unwrap(_request("POST", "/api/v4/session/token", json_body=body))
    if not isinstance(data, dict):
        raise CdifitError(502, "Cdifit 登录响应缺少 data")
    user = data.get("user") or {}
    token = data.get("token") or {}
    return {
        "user_id": str(user.get("id") or ""),
        "email": user.get("email") or account,
        "nickname": user.get("nickname") or "",
        "access_token": token.get("access_token") or "",
        "refresh_token": token.get("refresh_token") or "",
        "access_expires": token.get("access_expires") or "",
        "refresh_expires": token.get("refresh_expires") or "",
    }


def finish_2fa(session_id: str, code: str) -> Dict[str, Any]:
    data = _unwrap(_request("POST", "/api/v4/session/token/2fa",
                            json_body={"opt": code, "session_id": session_id}))
    if not isinstance(data, dict):
        raise CdifitError(502, "Cdifit 2FA 响应缺少 data")
    user = data.get("user") or {}
    token = data.get("token") or {}
    return {
        "user_id": str(user.get("id") or ""),
        "email": user.get("email") or "",
        "nickname": user.get("nickname") or "",
        "access_token": token.get("access_token") or "",
        "refresh_token": token.get("refresh_token") or "",
    }


def userinfo(access_token: str) -> Dict[str, Any]:
    data = _request("GET", "/api/v4/session/oauth/userinfo", token=access_token)
    if not isinstance(data, dict):
        raise CdifitError(502, "Cdifit 用户信息响应无效")
    if "code" in data and int(data.get("code", 0)) != 0:
        _unwrap(data)
    return data


def refresh(refresh_token: str) -> Dict[str, Any]:
    payload = _request("POST", "/api/v4/session/token/refresh",
                       json_body={"refresh_token": refresh_token})
    if isinstance(payload, dict) and "code" in payload:
        data = _unwrap(payload)
    else:
        data = payload
    if not isinstance(data, dict):
        raise CdifitError(502, "Cdifit 刷新令牌响应无效")
    return data


def sign_out(refresh_token: str) -> None:
    try:
        _request("DELETE", "/api/v4/session/token",
                 json_body={"refresh_token": refresh_token})
    except CdifitError:
        pass


def oauth_authorize_url(state: str) -> str:
    cid = client_id()
    if not cid:
        raise CdifitError(503, "未配置 CDIFIT_CLIENT_ID")
    query = urllib.parse.urlencode({
        "response_type": "code",
        "client_id": cid,
        "redirect_uri": redirect_uri(),
        "scope": scope(),
        "state": state,
    })
    return _base() + "/session/authorize?" + query


def oauth_exchange(code: str) -> Dict[str, Any]:
    cid, secret = client_id(), client_secret()
    if not cid or not secret:
        raise CdifitError(503, "未配置 Cdifit OAuth client_id/client_secret")
    payload = _request("POST", "/api/v4/session/oauth/token", form_body={
        "grant_type": "authorization_code",
        "client_id": cid,
        "client_secret": secret,
        "code": code,
    })
    # 换码接口直接返回 token 字段，不套 code/data
    if "code" in payload and payload.get("code") not in (0, "0", None):
        _unwrap(payload)
    if not isinstance(payload, dict):
        raise CdifitError(502, "Cdifit OAuth 换码响应无效")
    if "access_token" not in payload and isinstance(payload.get("data"), dict):
        payload = payload["data"]
    if not payload.get("access_token"):
        raise CdifitError(502, "Cdifit OAuth 未返回 access_token")
    return payload


def captcha() -> Dict[str, Any]:
    """获取图形验证码：返回 {"image": dataURI, "ticket": ...}。"""
    data = _unwrap(_request("GET", "/api/v4/site/captcha"))
    if not isinstance(data, dict):
        raise CdifitError(502, "Cdifit 验证码响应无效")
    return {"image": str(data.get("image") or ""), "ticket": str(data.get("ticket") or "")}


def sign_up(email: str, password: str, captcha_value: str = "",
            ticket: str = "", language: str = "zh-CN") -> Dict[str, Any]:
    """Cdifit 注册（POST /api/v4/user）。

    若站点开启了图形验证码或邮件激活，需同时提供 captcha/ticket。
    成功时返回新建的用户对象；需要邮件激活时 status 为 inactive。
    """
    body: Dict[str, Any] = {
        "email": email,
        "password": password,
        "language": language,
    }
    if captcha_value:
        body["captcha"] = captcha_value
    if ticket:
        body["ticket"] = ticket
    data = _unwrap(_request("POST", "/api/v4/user", json_body=body))
    return data if isinstance(data, dict) else {}
