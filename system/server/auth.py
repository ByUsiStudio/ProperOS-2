"""ProperOS Yun —— 密钥、口令、令牌与校验工具。

设计要点：
* 用户口令与后台管理密钥都用 PBKDF2-HMAC-SHA256 + 每用户随机盐存储，
  数据库中不出现任何明文。
* 一次性解锁密钥（PR-XXXX-XXXX-XXXX-XXXX）用服务端 pepper 做 HMAC-SHA256
  后入库，只能单向校验；明文只在签发时返回一次。
* 会话令牌是高熵随机串，库里只放它的 SHA-256。
"""

from __future__ import annotations

import base64
import hashlib
import hmac
import re
import secrets
import threading
import time
from collections import deque
from datetime import datetime, timedelta, timezone
from typing import Optional

# --------------------------------------------------------------------------- #
# 常量
# --------------------------------------------------------------------------- #
PBKDF2_ITERATIONS = 200_000
PBKDF2_ALGORITHM = "pbkdf2_sha256"
MIN_PASSWORD_LENGTH = 8
MAX_PASSWORD_LENGTH = 1024
MIN_ADMIN_KEY_LENGTH = 12
MAX_ADMIN_KEY_LENGTH = 128

USERNAME_RE = re.compile(r"^[a-z0-9_.-]{3,32}$")
DEVICE_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.:-]{0,127}$")
# 后台密钥：可打印、非空白、12~128 位（临时密钥为 20 位大写字母数字）
ADMIN_KEY_RE = re.compile(r"^[^\s\x00-\x1f\x7f]{%d,%d}$" % (
    MIN_ADMIN_KEY_LENGTH,
    MAX_ADMIN_KEY_LENGTH,
))

# 去掉容易看错的 0/O/1/I，方便用户手抄设备上的解锁密钥
UNLOCK_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
UNLOCK_GROUPS = 4
UNLOCK_GROUP_LEN = 4
UNLOCK_BODY_LEN = UNLOCK_GROUPS * UNLOCK_GROUP_LEN  # 16

# 用于抵御用户名枚举的假哈希（首次使用时生成，保证校验耗时相近）
_DUMMY_HASH: Optional[str] = None


def dummy_password_hash() -> str:
    global _DUMMY_HASH
    if _DUMMY_HASH is None:
        _DUMMY_HASH = hash_password(secrets.token_urlsafe(32))
    return _DUMMY_HASH


# --------------------------------------------------------------------------- #
# 时间
# --------------------------------------------------------------------------- #
def utcnow() -> datetime:
    return datetime.now(timezone.utc)


def to_iso(moment: datetime) -> str:
    """定长 UTC ISO 字符串，便于 SQLite 里直接比较大小。"""
    return (
        moment.astimezone(timezone.utc)
        .replace(microsecond=0)
        .strftime("%Y-%m-%dT%H:%M:%SZ")
    )


def utcnow_iso() -> str:
    return to_iso(utcnow())


def iso_in(seconds: float) -> str:
    return to_iso(utcnow() + timedelta(seconds=seconds))


def parse_iso(value: str) -> Optional[datetime]:
    if not isinstance(value, str):
        return None
    try:
        return datetime.strptime(value, "%Y-%m-%dT%H:%M:%SZ").replace(
            tzinfo=timezone.utc
        )
    except ValueError:
        return None


def is_expired(value: str, now: Optional[str] = None) -> bool:
    """字符串比较即可：两边都是同格式 UTC。"""
    if not isinstance(value, str):
        return True
    return value <= (now or utcnow_iso())


# --------------------------------------------------------------------------- #
# 口令 / 后台密钥
# --------------------------------------------------------------------------- #
def _b64encode(raw: bytes) -> str:
    return base64.b64encode(raw).decode("ascii")


def hash_password(password: str, iterations: int = PBKDF2_ITERATIONS) -> str:
    """PBKDF2-HMAC-SHA256，返回 ``algo$iterations$salt$digest``。"""
    if not isinstance(password, str):
        raise TypeError("password must be str")
    salt = secrets.token_bytes(16)
    digest = hashlib.pbkdf2_hmac(
        "sha256", password.encode("utf-8"), salt, iterations
    )
    return "$".join(
        (PBKDF2_ALGORITHM, str(iterations), _b64encode(salt), _b64encode(digest))
    )


def verify_password(password: str, stored: str) -> bool:
    """常量时间校验，格式损坏时返回 False 而不抛异常。"""
    if not isinstance(password, str) or not isinstance(stored, str):
        return False
    try:
        algorithm, iterations_text, salt_text, digest_text = stored.split("$")
        if algorithm != PBKDF2_ALGORITHM:
            return False
        iterations = int(iterations_text)
        if not (10_000 <= iterations <= 2_000_000):
            return False
        salt = base64.b64decode(salt_text.encode("ascii"), validate=True)
        expected = base64.b64decode(digest_text.encode("ascii"), validate=True)
        if len(salt) < 8 or len(expected) < 16:
            return False
        actual = hashlib.pbkdf2_hmac(
            "sha256", password.encode("utf-8"), salt, iterations
        )
        return hmac.compare_digest(actual, expected)
    except (ValueError, TypeError, AttributeError):
        return False


# --------------------------------------------------------------------------- #
# 随机串与令牌
# --------------------------------------------------------------------------- #
def new_token(nbytes: int = 32) -> str:
    return secrets.token_urlsafe(nbytes)


def token_hash(token: str) -> str:
    """令牌高熵，直接 SHA-256 即可作为索引。"""
    return hashlib.sha256(token.encode("utf-8")).hexdigest()


def new_csrf() -> str:
    return secrets.token_urlsafe(32)


def generate_temp_admin_key() -> str:
    """首次启动的临时后台密钥：20 位大写字母数字。"""
    return "".join(secrets.choice(UNLOCK_ALPHABET) for _ in range(20))


# --------------------------------------------------------------------------- #
# 一次性解锁密钥
# --------------------------------------------------------------------------- #
def generate_unlock_key() -> str:
    """生成 ``PR-XXXX-XXXX-XXXX-XXXX`` 形式的密钥。"""
    chars = [secrets.choice(UNLOCK_ALPHABET) for _ in range(UNLOCK_BODY_LEN)]
    groups = [
        "".join(chars[i : i + UNLOCK_GROUP_LEN])
        for i in range(0, UNLOCK_BODY_LEN, UNLOCK_GROUP_LEN)
    ]
    return "PR-" + "-".join(groups)


def normalize_unlock_key(raw: object) -> Optional[str]:
    """把用户输入的密钥规范成 ``PR-XXXX-XXXX-XXXX-XXXX``；不合法返回 None。

    容忍小写、空格、多余的分隔符，但不接受任何非字母数字字符。
    """
    if not isinstance(raw, str):
        return None
    cleaned = re.sub(r"[^A-Za-z0-9]", "", raw).upper()
    if len(cleaned) != 2 + UNLOCK_BODY_LEN or not cleaned.startswith("PR"):
        return None
    body = cleaned[2:]
    if any(char not in UNLOCK_ALPHABET for char in body):
        return None
    groups = [
        body[i : i + UNLOCK_GROUP_LEN]
        for i in range(0, UNLOCK_BODY_LEN, UNLOCK_GROUP_LEN)
    ]
    return "PR-" + "-".join(groups)


def mask_unlock_key(canonical: str) -> str:
    """``PR-ABCD-EFGH-IJKL-MNOP`` -> ``PR-****-****-****-MNOP``。"""
    parts = canonical.split("-")
    tail = parts[-1] if parts else ""
    return "PR-****-****-****-" + tail


def hash_unlock_key(pepper: str, canonical: str) -> str:
    return hmac.new(
        pepper.encode("utf-8"), canonical.encode("ascii"), hashlib.sha256
    ).hexdigest()


# --------------------------------------------------------------------------- #
# 输入校验
# --------------------------------------------------------------------------- #
def valid_username(value: object) -> bool:
    return isinstance(value, str) and USERNAME_RE.fullmatch(value) is not None


def valid_password(value: object) -> bool:
    return (
        isinstance(value, str)
        and MIN_PASSWORD_LENGTH <= len(value) <= MAX_PASSWORD_LENGTH
    )


def valid_device_id(value: object) -> bool:
    return isinstance(value, str) and DEVICE_ID_RE.fullmatch(value) is not None


def valid_admin_key(value: object) -> bool:
    return isinstance(value, str) and ADMIN_KEY_RE.fullmatch(value) is not None


# --------------------------------------------------------------------------- #
# 简单的内存失败计数（防暴力破解）
# --------------------------------------------------------------------------- #
class RateLimiter:
    """滑动窗口失败计数器。

    只用于“失败次数”，成功一次即清零；进程重启即重置。多进程部署时
    每进程独立计数，作为最外层速率限制的补充（见 README 的 nginx 配置）。
    """

    def __init__(self, limit: int = 15, window_seconds: float = 300.0) -> None:
        self.limit = limit
        self.window = float(window_seconds)
        self._hits: dict[str, deque] = {}
        self._lock = threading.Lock()

    def _prune(self, key: str, now: float) -> deque:
        hits = self._hits.get(key)
        if hits is None:
            hits = deque()
            self._hits[key] = hits
        cutoff = now - self.window
        while hits and hits[0] < cutoff:
            hits.popleft()
        return hits

    def _sweep(self, now: float) -> None:
        if len(self._hits) <= 4096:
            return
        cutoff = now - self.window
        for key in [k for k, hits in self._hits.items() if not hits or hits[-1] < cutoff]:
            self._hits.pop(key, None)

    def is_limited(self, key: str) -> bool:
        now = time.monotonic()
        with self._lock:
            self._sweep(now)
            return len(self._prune(key, now)) >= self.limit

    def record(self, key: str) -> None:
        now = time.monotonic()
        with self._lock:
            self._prune(key, now).append(now)

    def reset(self, key: str) -> None:
        with self._lock:
            self._hits.pop(key, None)
