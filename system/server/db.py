"""ProperOS Yun —— SQLite 数据层。

本模块只做三件事：建表、连接管理、所有 SQL。HTTP 层不写 SQL，
这样接口与页面都能独立测试。只使用 Python 标准库。

时间戳统一用 UTC ISO-8601（``YYYY-MM-DDTHH:MM:SSZ``，定长），
因此可以直接用字符串比较大小、排序与判断过期。
"""

from __future__ import annotations

import contextlib
import os
import sqlite3
from typing import Any, Callable, Iterator, Optional

SCHEMA_VERSION = 1

# --------------------------------------------------------------------------- #
# 表结构
# --------------------------------------------------------------------------- #
SCHEMA = """
CREATE TABLE IF NOT EXISTS meta (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS users (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    username      TEXT    NOT NULL UNIQUE,
    password_hash TEXT    NOT NULL,
    created_at    TEXT    NOT NULL,
    last_login_at TEXT
);

CREATE TABLE IF NOT EXISTS api_tokens (
    token_hash TEXT PRIMARY KEY,
    user_id    INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    created_at TEXT NOT NULL,
    expires_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_api_tokens_user   ON api_tokens(user_id);
CREATE INDEX IF NOT EXISTS idx_api_tokens_expiry ON api_tokens(expires_at);

-- 后台只有一个管理员（id 固定为 1），密钥只存 PBKDF2 哈希。
CREATE TABLE IF NOT EXISTS admin_keys (
    id          INTEGER PRIMARY KEY CHECK (id = 1),
    key_hash    TEXT    NOT NULL,
    must_change INTEGER NOT NULL DEFAULT 1,
    created_at  TEXT    NOT NULL,
    updated_at  TEXT    NOT NULL
);

CREATE TABLE IF NOT EXISTS admin_sessions (
    sid_hash      TEXT PRIMARY KEY,
    csrf          TEXT    NOT NULL,
    authenticated INTEGER NOT NULL DEFAULT 0,
    created_at    TEXT    NOT NULL,
    expires_at    TEXT    NOT NULL
);

-- 一次性解锁密钥：只存 HMAC 哈希 + 掩码，明文仅在签发时返回一次。
CREATE TABLE IF NOT EXISTS unlock_keys (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    key_hash    TEXT    NOT NULL UNIQUE,
    key_masked  TEXT    NOT NULL,
    device_id   TEXT    NOT NULL,
    user_id     INTEGER REFERENCES users(id) ON DELETE SET NULL,
    issued_by   TEXT    NOT NULL,
    created_at  TEXT    NOT NULL,
    expires_at  TEXT    NOT NULL,
    used_at     TEXT,
    used_ip     TEXT,
    revoked_at  TEXT,
    revoked_by  TEXT
);
CREATE INDEX IF NOT EXISTS idx_unlock_keys_device  ON unlock_keys(device_id);
CREATE INDEX IF NOT EXISTS idx_unlock_keys_created ON unlock_keys(created_at DESC);
CREATE INDEX IF NOT EXISTS idx_unlock_keys_expiry  ON unlock_keys(expires_at);
"""


# --------------------------------------------------------------------------- #
# 连接 / 建表
# --------------------------------------------------------------------------- #
def ensure_parent_dir(path: str) -> None:
    """确保 SQLite 文件所在目录存在。"""
    parent = os.path.dirname(os.path.abspath(path))
    if parent:
        os.makedirs(parent, exist_ok=True)


def connect(db_path: str) -> sqlite3.Connection:
    """打开一条连接。每个请求一条，避免跨线程共享。"""
    conn = sqlite3.connect(db_path, timeout=15.0, isolation_level=None)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA journal_mode = WAL")
    conn.execute("PRAGMA synchronous = NORMAL")
    conn.execute("PRAGMA foreign_keys = ON")
    conn.execute("PRAGMA busy_timeout = 5000")
    return conn


@contextlib.contextmanager
def session(db_path: str) -> Iterator[sqlite3.Connection]:
    """请求级连接。自动关闭（autocommit 模式下无需 commit）。"""
    conn = connect(db_path)
    try:
        yield conn
    finally:
        conn.close()


def init_db(db_path: str) -> None:
    """幂等建表，进程启动时调用。"""
    ensure_parent_dir(db_path)
    conn = connect(db_path)
    try:
        conn.executescript(SCHEMA)
        conn.execute(
            "INSERT INTO meta(key, value) VALUES('schema_version', ?) "
            "ON CONFLICT(key) DO UPDATE SET value = excluded.value",
            (str(SCHEMA_VERSION),),
        )
    finally:
        conn.close()


# --------------------------------------------------------------------------- #
# meta
# --------------------------------------------------------------------------- #
def get_meta(conn: sqlite3.Connection, key: str, default: Any = None) -> Any:
    row = conn.execute("SELECT value FROM meta WHERE key = ?", (key,)).fetchone()
    return row["value"] if row is not None else default


def set_meta(conn: sqlite3.Connection, key: str, value: str) -> None:
    conn.execute(
        "INSERT INTO meta(key, value) VALUES(?, ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value",
        (key, value),
    )


def get_or_create_secret(
    conn: sqlite3.Connection, key: str, factory: Callable[[], str]
) -> str:
    """读取一个服务端随机密钥，不存在则生成并持久化。"""
    value = get_meta(conn, key)
    if value:
        return str(value)
    value = factory()
    set_meta(conn, key, value)
    return value


# --------------------------------------------------------------------------- #
# 用户
# --------------------------------------------------------------------------- #
def create_user(
    conn: sqlite3.Connection, username: str, password_hash: str, now: str
) -> int:
    cur = conn.execute(
        "INSERT INTO users(username, password_hash, created_at) VALUES(?, ?, ?)",
        (username, password_hash, now),
    )
    return int(cur.lastrowid)


def find_user_by_username(
    conn: sqlite3.Connection, username: str
) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT * FROM users WHERE username = ?", (username,)
    ).fetchone()


def get_user(conn: sqlite3.Connection, user_id: int) -> Optional[sqlite3.Row]:
    return conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()


def touch_user_login(conn: sqlite3.Connection, user_id: int, now: str) -> None:
    conn.execute("UPDATE users SET last_login_at = ? WHERE id = ?", (now, user_id))


def count_users(conn: sqlite3.Connection) -> int:
    return int(conn.execute("SELECT COUNT(*) AS n FROM users").fetchone()["n"])


def _escape_like(value: str) -> str:
    return value.replace("\\", "\\\\").replace("%", "\\%").replace("_", "\\_")


def list_users(
    conn: sqlite3.Connection,
    limit: int,
    offset: int,
    query: Optional[str] = None,
) -> list:
    if query:
        pattern = "%" + _escape_like(query) + "%"
        return conn.execute(
            "SELECT id, username, created_at, last_login_at FROM users "
            "WHERE username LIKE ? ESCAPE '\\' "
            "ORDER BY id DESC LIMIT ? OFFSET ?",
            (pattern, limit, offset),
        ).fetchall()
    return conn.execute(
        "SELECT id, username, created_at, last_login_at FROM users "
        "ORDER BY id DESC LIMIT ? OFFSET ?",
        (limit, offset),
    ).fetchall()


def count_users_filtered(conn: sqlite3.Connection, query: Optional[str] = None) -> int:
    if query:
        pattern = "%" + _escape_like(query) + "%"
        return int(
            conn.execute(
                "SELECT COUNT(*) AS n FROM users WHERE username LIKE ? ESCAPE '\\'",
                (pattern,),
            ).fetchone()["n"]
        )
    return count_users(conn)


def recent_users(conn: sqlite3.Connection, limit: int = 5) -> list:
    return conn.execute(
        "SELECT username, created_at, last_login_at FROM users "
        "ORDER BY id DESC LIMIT ?",
        (limit,),
    ).fetchall()


# --------------------------------------------------------------------------- #
# API token
# --------------------------------------------------------------------------- #
def create_api_token(
    conn: sqlite3.Connection,
    token_hash: str,
    user_id: int,
    now: str,
    expires_at: str,
) -> None:
    conn.execute(
        "INSERT INTO api_tokens(token_hash, user_id, created_at, expires_at) "
        "VALUES(?, ?, ?, ?)",
        (token_hash, user_id, now, expires_at),
    )


def find_api_token(
    conn: sqlite3.Connection, token_hash: str, now: str
) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT t.token_hash, t.user_id, t.expires_at, u.username "
        "FROM api_tokens AS t JOIN users AS u ON u.id = t.user_id "
        "WHERE t.token_hash = ? AND t.expires_at > ?",
        (token_hash, now),
    ).fetchone()


def purge_expired_tokens(conn: sqlite3.Connection, now: str) -> None:
    conn.execute("DELETE FROM api_tokens WHERE expires_at <= ?", (now,))


# --------------------------------------------------------------------------- #
# 管理员密钥
# --------------------------------------------------------------------------- #
def get_admin(conn: sqlite3.Connection) -> Optional[sqlite3.Row]:
    return conn.execute("SELECT * FROM admin_keys WHERE id = 1").fetchone()


def set_admin_key(
    conn: sqlite3.Connection, key_hash: str, must_change: bool, now: str
) -> None:
    conn.execute(
        "INSERT INTO admin_keys(id, key_hash, must_change, created_at, updated_at) "
        "VALUES(1, ?, ?, ?, ?) "
        "ON CONFLICT(id) DO UPDATE SET key_hash = excluded.key_hash, "
        "must_change = excluded.must_change, updated_at = excluded.updated_at",
        (key_hash, 1 if must_change else 0, now, now),
    )


# --------------------------------------------------------------------------- #
# 后台会话
# --------------------------------------------------------------------------- #
def create_admin_session(
    conn: sqlite3.Connection,
    sid_hash: str,
    csrf: str,
    authenticated: bool,
    now: str,
    expires_at: str,
) -> None:
    conn.execute(
        "INSERT INTO admin_sessions(sid_hash, csrf, authenticated, created_at, expires_at) "
        "VALUES(?, ?, ?, ?, ?)",
        (sid_hash, csrf, 1 if authenticated else 0, now, expires_at),
    )


def get_admin_session(
    conn: sqlite3.Connection, sid_hash: str, now: str
) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT * FROM admin_sessions WHERE sid_hash = ? AND expires_at > ?",
        (sid_hash, now),
    ).fetchone()


def delete_admin_session(conn: sqlite3.Connection, sid_hash: str) -> None:
    conn.execute("DELETE FROM admin_sessions WHERE sid_hash = ?", (sid_hash,))


def delete_admin_sessions_except(conn: sqlite3.Connection, keep_sid_hash: str) -> None:
    conn.execute("DELETE FROM admin_sessions WHERE sid_hash <> ?", (keep_sid_hash,))


def purge_expired_admin_sessions(conn: sqlite3.Connection, now: str) -> None:
    conn.execute("DELETE FROM admin_sessions WHERE expires_at <= ?", (now,))


def count_admin_sessions(conn: sqlite3.Connection, now: str) -> int:
    return int(
        conn.execute(
            "SELECT COUNT(*) AS n FROM admin_sessions WHERE expires_at > ?", (now,)
        ).fetchone()["n"]
    )


# --------------------------------------------------------------------------- #
# 解锁密钥
# --------------------------------------------------------------------------- #
def create_unlock_key(
    conn: sqlite3.Connection,
    key_hash: str,
    key_masked: str,
    device_id: str,
    user_id: Optional[int],
    issued_by: str,
    now: str,
    expires_at: str,
) -> int:
    cur = conn.execute(
        "INSERT INTO unlock_keys("
        "key_hash, key_masked, device_id, user_id, issued_by, created_at, expires_at) "
        "VALUES(?, ?, ?, ?, ?, ?, ?)",
        (key_hash, key_masked, device_id, user_id, issued_by, now, expires_at),
    )
    return int(cur.lastrowid)


_STATUS_CASE = """
CASE
    WHEN k.revoked_at IS NOT NULL THEN 'revoked'
    WHEN k.used_at    IS NOT NULL THEN 'used'
    WHEN k.expires_at <= :now    THEN 'expired'
    ELSE 'active'
END
"""


def find_unlock_by_hash(
    conn: sqlite3.Connection, key_hash: str, now: str
) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT k.*, u.username AS username, "
        + _STATUS_CASE
        + " AS status "
        "FROM unlock_keys AS k LEFT JOIN users AS u ON u.id = k.user_id "
        "WHERE k.key_hash = :key_hash",
        {"key_hash": key_hash, "now": now},
    ).fetchone()


def get_unlock(conn: sqlite3.Connection, unlock_id: int) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT * FROM unlock_keys WHERE id = ?", (unlock_id,)
    ).fetchone()


def mark_unlock_used(
    conn: sqlite3.Connection, unlock_id: int, now: str, used_ip: str
) -> bool:
    """原子地标记已用；并发重复使用时只有一个请求能成功。"""
    cur = conn.execute(
        "UPDATE unlock_keys SET used_at = ?, used_ip = ? "
        "WHERE id = ? AND used_at IS NULL AND revoked_at IS NULL",
        (now, used_ip, unlock_id),
    )
    return cur.rowcount == 1


def revoke_unlock(
    conn: sqlite3.Connection, unlock_id: int, now: str, by: str
) -> bool:
    cur = conn.execute(
        "UPDATE unlock_keys SET revoked_at = ?, revoked_by = ? "
        "WHERE id = ? AND used_at IS NULL AND revoked_at IS NULL",
        (now, by, unlock_id),
    )
    return cur.rowcount == 1


def list_unlocks(
    conn: sqlite3.Connection,
    now: str,
    limit: int,
    offset: int,
    status: Optional[str] = None,
) -> list:
    sql = (
        "SELECT * FROM ("
        "  SELECT k.*, u.username AS username, "
        + _STATUS_CASE
        + " AS status "
        "  FROM unlock_keys AS k LEFT JOIN users AS u ON u.id = k.user_id"
        ") WHERE (:status IS NULL OR status = :status) "
        "ORDER BY id DESC LIMIT :limit OFFSET :offset"
    )
    return conn.execute(
        sql,
        {
            "now": now,
            "status": status,
            "limit": limit,
            "offset": offset,
        },
    ).fetchall()


def count_unlocks(
    conn: sqlite3.Connection, now: str, status: Optional[str] = None
) -> int:
    sql = (
        "SELECT COUNT(*) AS n FROM ("
        "  SELECT k.id, " + _STATUS_CASE + " AS status "
        "  FROM unlock_keys AS k"
        ") WHERE (:status IS NULL OR status = :status)"
    )
    return int(
        conn.execute(sql, {"now": now, "status": status}).fetchone()["n"]
    )


def unlock_stats(conn: sqlite3.Connection, now: str) -> dict:
    row = conn.execute(
        """
        SELECT
            COUNT(*) AS total,
            COALESCE(SUM(CASE WHEN used_at IS NOT NULL THEN 1 ELSE 0 END), 0) AS used,
            COALESCE(SUM(CASE WHEN used_at IS NULL AND revoked_at IS NULL
                              THEN 1 ELSE 0 END), 0) AS unused,
            COALESCE(SUM(CASE WHEN used_at IS NULL AND revoked_at IS NULL
                                   AND expires_at > ? THEN 1 ELSE 0 END), 0) AS active,
            COALESCE(SUM(CASE WHEN used_at IS NULL AND revoked_at IS NULL
                                   AND expires_at <= ? THEN 1 ELSE 0 END), 0) AS expired,
            COALESCE(SUM(CASE WHEN revoked_at IS NOT NULL THEN 1 ELSE 0 END), 0) AS revoked
        FROM unlock_keys
        """,
        (now, now),
    ).fetchone()
    return {key: int(row[key]) for key in row.keys()}


def recent_unlocks(conn: sqlite3.Connection, now: str, limit: int = 5) -> list:
    return conn.execute(
        "SELECT k.*, u.username AS username, "
        + _STATUS_CASE
        + " AS status "
        "FROM unlock_keys AS k LEFT JOIN users AS u ON u.id = k.user_id "
        "ORDER BY k.id DESC LIMIT :limit",
        {"now": now, "limit": limit},
    ).fetchall()
