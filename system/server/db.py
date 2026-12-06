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
import sys
import time
from typing import Any, Callable, Iterator, Optional

SCHEMA_VERSION = 5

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
# 迁移
#
# ``SCHEMA`` 是 v1 基线；旧库（schema_version=1）只需要按顺序执行下列迁移，
# 新库先执行 SCHEMA 再执行全部迁移，两者最终结构一致。迁移只新增表/索引，
# 不修改旧表，因此不会破坏旧版数据。
# --------------------------------------------------------------------------- #
MIGRATIONS = (
    (
        2,
        "审计日志",
        (
            """
            CREATE TABLE IF NOT EXISTS audit_logs (
                id         INTEGER PRIMARY KEY AUTOINCREMENT,
                created_at TEXT NOT NULL,
                actor_type TEXT NOT NULL DEFAULT 'system',
                actor      TEXT NOT NULL DEFAULT '',
                action     TEXT NOT NULL,
                target     TEXT NOT NULL DEFAULT '',
                ip         TEXT NOT NULL DEFAULT '',
                detail     TEXT NOT NULL DEFAULT ''
            )
            """,
            "CREATE INDEX IF NOT EXISTS idx_audit_created "
            "ON audit_logs(created_at DESC)",
            "CREATE INDEX IF NOT EXISTS idx_audit_action "
            "ON audit_logs(action, id DESC)",
        ),
    ),
    (
        3,
        "设备管理",
        (
            """
            CREATE TABLE IF NOT EXISTS devices (
                device_id    TEXT PRIMARY KEY,
                user_id      INTEGER REFERENCES users(id) ON DELETE SET NULL,
                display_name TEXT NOT NULL DEFAULT '',
                platform     TEXT NOT NULL DEFAULT '',
                app_version  TEXT NOT NULL DEFAULT '',
                first_seen_at TEXT NOT NULL,
                last_seen_at  TEXT NOT NULL,
                last_ip      TEXT NOT NULL DEFAULT '',
                activated_at TEXT,
                revoked_at   TEXT,
                revoked_by   TEXT
            )
            """,
            "CREATE INDEX IF NOT EXISTS idx_devices_user "
            "ON devices(user_id)",
            "CREATE INDEX IF NOT EXISTS idx_devices_seen "
            "ON devices(last_seen_at DESC)",
        ),
    ),
    (
        4,
        "应用包上传审核",
        (
            """
            CREATE TABLE IF NOT EXISTS package_uploads (
                id               INTEGER PRIMARY KEY AUTOINCREMENT,
                package_id       TEXT NOT NULL,
                version          TEXT NOT NULL,
                name             TEXT NOT NULL DEFAULT '',
                summary          TEXT NOT NULL DEFAULT '',
                description      TEXT NOT NULL DEFAULT '',
                author           TEXT NOT NULL DEFAULT '',
                categories       TEXT NOT NULL DEFAULT '[]',
                filename         TEXT NOT NULL,
                stored_name      TEXT NOT NULL,
                extension        TEXT NOT NULL,
                size             INTEGER NOT NULL,
                sha256           TEXT NOT NULL,
                uploader_user_id INTEGER REFERENCES users(id) ON DELETE SET NULL,
                uploader_name    TEXT NOT NULL DEFAULT '',
                status           TEXT NOT NULL DEFAULT 'pending',
                review_note      TEXT NOT NULL DEFAULT '',
                created_at       TEXT NOT NULL,
                reviewed_at      TEXT,
                reviewed_by      TEXT
            )
            """,
            "CREATE INDEX IF NOT EXISTS idx_uploads_status "
            "ON package_uploads(status, id DESC)",
            "CREATE INDEX IF NOT EXISTS idx_uploads_user "
            "ON package_uploads(uploader_user_id, id DESC)",
            "CREATE UNIQUE INDEX IF NOT EXISTS idx_uploads_pending_unique "
            "ON package_uploads(package_id, version) WHERE status = 'pending'",
            "CREATE UNIQUE INDEX IF NOT EXISTS idx_uploads_approved_unique "
            "ON package_uploads(package_id, version) WHERE status = 'approved'",
        ),
    ),
    (
        5,
        "应用包下载统计",
        (
            """
            CREATE TABLE IF NOT EXISTS package_stats (
                package_id         TEXT NOT NULL,
                version            TEXT NOT NULL,
                download_count     INTEGER NOT NULL DEFAULT 0,
                last_downloaded_at TEXT,
                PRIMARY KEY (package_id, version)
            )
            """,
            "CREATE INDEX IF NOT EXISTS idx_package_stats_count "
            "ON package_stats(download_count DESC)",
        ),
    ),
)


# --------------------------------------------------------------------------- #
# 连接 / 建表 / 迁移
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


def _read_schema_version(conn: sqlite3.Connection) -> Optional[int]:
    """读取数据库版本；meta 表不存在或没有版本时视为未初始化。"""
    try:
        row = conn.execute(
            "SELECT value FROM meta WHERE key = 'schema_version'"
        ).fetchone()
    except sqlite3.OperationalError:
        return None
    if row is None:
        return None
    try:
        version = int(row["value"])
    except (TypeError, ValueError):
        return 1
    return version if version >= 1 else 1


def backup_database(conn: sqlite3.Connection, db_path: str) -> str:
    """用 SQLite 在线备份 API 生成一致性快照，迁移前调用。"""
    stamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    candidate = "%s.bak-%s" % (db_path, stamp)
    suffix = 1
    while os.path.exists(candidate):
        suffix += 1
        candidate = "%s.bak-%s-%d" % (db_path, stamp, suffix)
    destination = sqlite3.connect(candidate)
    try:
        conn.backup(destination)
    finally:
        destination.close()
    return candidate


def _apply_migration(
    conn: sqlite3.Connection,
    version: int,
    name: str,
    statements: tuple,
) -> None:
    """在单个事务里执行一条迁移；失败回滚到迁移前状态。"""
    conn.execute("BEGIN IMMEDIATE")
    try:
        for statement in statements:
            conn.execute(statement)
        conn.execute(
            "INSERT INTO meta(key, value) VALUES('schema_version', ?) "
            "ON CONFLICT(key) DO UPDATE SET value = excluded.value",
            (str(version),),
        )
        conn.execute("COMMIT")
    except Exception:
        try:
            conn.execute("ROLLBACK")
        except sqlite3.Error:
            pass
        try:
            sys.stderr.write(
                "[properos-yun] 数据库迁移失败（v%s %s），已回滚\n" % (version, name)
            )
            sys.stderr.flush()
        except Exception:
            pass
        raise


def init_db(db_path: str) -> dict:
    """幂等建表并自动迁移旧库。

    返回迁移信息：``from_version`` / ``to_version`` / ``backup`` / ``migrated``。
    旧库升级前会生成 ``<db>.bak-YYYYmmdd-HHMMSS`` 一致性备份；任何一步失败都会
    回滚该步并抛异常（调用方应拒绝启动，避免半迁移状态）。
    """
    ensure_parent_dir(db_path)
    conn = connect(db_path)
    result = {
        "from_version": None,
        "to_version": SCHEMA_VERSION,
        "backup": None,
        "migrated": False,
    }
    try:
        current = _read_schema_version(conn)
        fresh = current is None
        if fresh:
            # 新库：先落 v1 基线，再走下面的迁移链到最新版本
            conn.executescript(SCHEMA)
            conn.execute(
                "INSERT INTO meta(key, value) VALUES('schema_version', '1') "
                "ON CONFLICT(key) DO UPDATE SET value = '1'"
            )
            current = 1
        result["from_version"] = current

        if current > SCHEMA_VERSION:
            raise RuntimeError(
                "数据库版本 v%d 高于当前程序支持的 v%d，请升级服务端"
                % (current, SCHEMA_VERSION)
            )

        if current < SCHEMA_VERSION:
            if not fresh:
                result["backup"] = backup_database(conn, db_path)
            for version, name, statements in MIGRATIONS:
                if version <= current:
                    continue
                _apply_migration(conn, version, name, statements)
                current = version
            result["migrated"] = True
        else:
            set_meta(conn, "schema_version", str(current))
        return result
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


# --------------------------------------------------------------------------- #
# 用户自助（改密 / 注销令牌 / 自己的解锁记录）
# --------------------------------------------------------------------------- #
def update_user_password(
    conn: sqlite3.Connection, user_id: int, password_hash: str
) -> None:
    conn.execute(
        "UPDATE users SET password_hash = ? WHERE id = ?",
        (password_hash, user_id),
    )


def delete_api_token(conn: sqlite3.Connection, token_hash: str) -> None:
    conn.execute("DELETE FROM api_tokens WHERE token_hash = ?", (token_hash,))


def delete_user_tokens(
    conn: sqlite3.Connection, user_id: int, keep_token_hash: Optional[str] = None
) -> None:
    if keep_token_hash:
        conn.execute(
            "DELETE FROM api_tokens WHERE user_id = ? AND token_hash <> ?",
            (user_id, keep_token_hash),
        )
    else:
        conn.execute("DELETE FROM api_tokens WHERE user_id = ?", (user_id,))


def list_user_unlocks(
    conn: sqlite3.Connection,
    user_id: int,
    now: str,
    limit: int,
    offset: int,
    status: Optional[str] = None,
) -> list:
    sql = (
        "SELECT * FROM ("
        "  SELECT k.*, " + _STATUS_CASE + " AS status "
        "  FROM unlock_keys AS k WHERE k.user_id = :user_id"
        ") WHERE (:status IS NULL OR status = :status) "
        "ORDER BY id DESC LIMIT :limit OFFSET :offset"
    )
    return conn.execute(
        sql,
        {
            "user_id": user_id,
            "now": now,
            "status": status,
            "limit": limit,
            "offset": offset,
        },
    ).fetchall()


def count_user_unlocks(
    conn: sqlite3.Connection,
    user_id: int,
    now: str,
    status: Optional[str] = None,
) -> int:
    sql = (
        "SELECT COUNT(*) AS n FROM ("
        "  SELECT k.id, " + _STATUS_CASE + " AS status "
        "  FROM unlock_keys AS k WHERE k.user_id = :user_id"
        ") WHERE (:status IS NULL OR status = :status)"
    )
    return int(
        conn.execute(
            sql, {"user_id": user_id, "now": now, "status": status}
        ).fetchone()["n"]
    )


def user_unlock_stats(conn: sqlite3.Connection, user_id: int, now: str) -> dict:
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
        FROM unlock_keys WHERE user_id = ?
        """,
        (now, now, user_id),
    ).fetchone()
    return {key: int(row[key]) for key in row.keys()}


# --------------------------------------------------------------------------- #
# 设备
# --------------------------------------------------------------------------- #
def upsert_device(
    conn: sqlite3.Connection,
    device_id: str,
    user_id: Optional[int],
    now: str,
    ip: str = "",
    platform: str = "",
    app_version: str = "",
    display_name: str = "",
) -> None:
    """首次见到设备时登记；之后只更新最近在线信息，不覆盖已有绑定。"""
    conn.execute(
        """
        INSERT INTO devices(
            device_id, user_id, display_name, platform, app_version,
            first_seen_at, last_seen_at, last_ip, activated_at
        ) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(device_id) DO UPDATE SET
            user_id      = COALESCE(excluded.user_id, devices.user_id),
            last_seen_at = excluded.last_seen_at,
            last_ip      = excluded.last_ip,
            platform     = CASE WHEN excluded.platform <> ''
                                THEN excluded.platform ELSE devices.platform END,
            app_version  = CASE WHEN excluded.app_version <> ''
                                THEN excluded.app_version ELSE devices.app_version END,
            display_name = CASE WHEN excluded.display_name <> ''
                                THEN excluded.display_name ELSE devices.display_name END
        """,
        (
            device_id,
            user_id,
            display_name,
            platform,
            app_version,
            now,
            now,
            ip,
            now,
        ),
    )


def get_device(conn: sqlite3.Connection, device_id: str) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT * FROM devices WHERE device_id = ?", (device_id,)
    ).fetchone()


def list_devices(
    conn: sqlite3.Connection,
    limit: int,
    offset: int,
    query: Optional[str] = None,
) -> list:
    base = (
        "SELECT d.*, u.username AS username FROM devices AS d "
        "LEFT JOIN users AS u ON u.id = d.user_id "
    )
    if query:
        pattern = "%" + _escape_like(query) + "%"
        return conn.execute(
            base
            + "WHERE d.device_id LIKE ? ESCAPE '\\' "
            "OR u.username LIKE ? ESCAPE '\\' "
            "ORDER BY d.last_seen_at DESC, d.device_id LIMIT ? OFFSET ?",
            (pattern, pattern, limit, offset),
        ).fetchall()
    return conn.execute(
        base + "ORDER BY d.last_seen_at DESC, d.device_id LIMIT ? OFFSET ?",
        (limit, offset),
    ).fetchall()


def count_devices_filtered(
    conn: sqlite3.Connection, query: Optional[str] = None
) -> int:
    if query:
        pattern = "%" + _escape_like(query) + "%"
        return int(
            conn.execute(
                "SELECT COUNT(*) AS n FROM devices AS d "
                "LEFT JOIN users AS u ON u.id = d.user_id "
                "WHERE d.device_id LIKE ? ESCAPE '\\' "
                "OR u.username LIKE ? ESCAPE '\\'",
                (pattern, pattern),
            ).fetchone()["n"]
        )
    return count_devices(conn)


def count_devices(conn: sqlite3.Connection) -> int:
    return int(conn.execute("SELECT COUNT(*) AS n FROM devices").fetchone()["n"])


def revoke_device(
    conn: sqlite3.Connection, device_id: str, now: str, by: str
) -> bool:
    cur = conn.execute(
        "UPDATE devices SET revoked_at = ?, revoked_by = ? "
        "WHERE device_id = ? AND revoked_at IS NULL",
        (now, by, device_id),
    )
    return cur.rowcount == 1


def revoke_device_unlocks(
    conn: sqlite3.Connection, device_id: str, now: str, by: str
) -> int:
    """设备解绑时吊销该设备所有尚未使用的解锁密钥。"""
    cur = conn.execute(
        "UPDATE unlock_keys SET revoked_at = ?, revoked_by = ? "
        "WHERE device_id = ? AND used_at IS NULL AND revoked_at IS NULL",
        (now, by, device_id),
    )
    return cur.rowcount


def list_user_devices(conn: sqlite3.Connection, user_id: int) -> list:
    return conn.execute(
        "SELECT * FROM devices WHERE user_id = ? "
        "ORDER BY last_seen_at DESC, device_id",
        (user_id,),
    ).fetchall()


def count_user_devices(conn: sqlite3.Connection, user_id: int) -> int:
    return int(
        conn.execute(
            "SELECT COUNT(*) AS n FROM devices WHERE user_id = ?", (user_id,)
        ).fetchone()["n"]
    )


# --------------------------------------------------------------------------- #
# 审计日志
# --------------------------------------------------------------------------- #
def add_audit(
    conn: sqlite3.Connection,
    now: str,
    actor_type: str,
    actor: str,
    action: str,
    target: str = "",
    ip: str = "",
    detail: str = "",
) -> int:
    cur = conn.execute(
        "INSERT INTO audit_logs(created_at, actor_type, actor, action, target, ip, detail) "
        "VALUES(?, ?, ?, ?, ?, ?, ?)",
        (
            now,
            str(actor_type)[:16],
            str(actor)[:64],
            str(action)[:64],
            str(target)[:200],
            str(ip)[:64],
            str(detail)[:500],
        ),
    )
    return int(cur.lastrowid)


def list_audit(
    conn: sqlite3.Connection,
    limit: int,
    offset: int,
    action: Optional[str] = None,
    query: Optional[str] = None,
) -> list:
    clauses = []
    params: list = []
    if action:
        clauses.append("action = ?")
        params.append(action)
    if query:
        pattern = "%" + _escape_like(query) + "%"
        clauses.append(
            "(actor LIKE ? ESCAPE '\\' OR target LIKE ? ESCAPE '\\' "
            "OR detail LIKE ? ESCAPE '\\')"
        )
        params.extend((pattern, pattern, pattern))
    where = ("WHERE " + " AND ".join(clauses)) if clauses else ""
    params.extend((limit, offset))
    return conn.execute(
        "SELECT * FROM audit_logs " + where + " ORDER BY id DESC LIMIT ? OFFSET ?",
        tuple(params),
    ).fetchall()


def count_audit(
    conn: sqlite3.Connection,
    action: Optional[str] = None,
    query: Optional[str] = None,
) -> int:
    clauses = []
    params: list = []
    if action:
        clauses.append("action = ?")
        params.append(action)
    if query:
        pattern = "%" + _escape_like(query) + "%"
        clauses.append(
            "(actor LIKE ? ESCAPE '\\' OR target LIKE ? ESCAPE '\\' "
            "OR detail LIKE ? ESCAPE '\\')"
        )
        params.extend((pattern, pattern, pattern))
    where = ("WHERE " + " AND ".join(clauses)) if clauses else ""
    return int(
        conn.execute(
            "SELECT COUNT(*) AS n FROM audit_logs " + where, tuple(params)
        ).fetchone()["n"]
    )


def audit_actions(conn: sqlite3.Connection) -> list:
    return [
        str(row["action"])
        for row in conn.execute(
            "SELECT action, MAX(id) AS last_id FROM audit_logs "
            "GROUP BY action ORDER BY last_id DESC LIMIT 50"
        ).fetchall()
    ]


# --------------------------------------------------------------------------- #
# 应用包上传（待审核）
# --------------------------------------------------------------------------- #
def create_package_upload(
    conn: sqlite3.Connection,
    *,
    package_id: str,
    version: str,
    name: str,
    summary: str,
    description: str,
    author: str,
    categories: str,
    filename: str,
    stored_name: str,
    extension: str,
    size: int,
    sha256: str,
    uploader_user_id: Optional[int],
    uploader_name: str,
    now: str,
) -> int:
    cur = conn.execute(
        """
        INSERT INTO package_uploads(
            package_id, version, name, summary, description, author, categories,
            filename, stored_name, extension, size, sha256,
            uploader_user_id, uploader_name, status, created_at
        ) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 'pending', ?)
        """,
        (
            package_id,
            version,
            name,
            summary,
            description,
            author,
            categories,
            filename,
            stored_name,
            extension,
            size,
            sha256,
            uploader_user_id,
            uploader_name,
            now,
        ),
    )
    return int(cur.lastrowid)


def get_package_upload(
    conn: sqlite3.Connection, upload_id: int
) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT * FROM package_uploads WHERE id = ?", (upload_id,)
    ).fetchone()


def find_pending_upload(
    conn: sqlite3.Connection, package_id: str, version: str
) -> Optional[sqlite3.Row]:
    return conn.execute(
        "SELECT * FROM package_uploads "
        "WHERE package_id = ? AND version = ? AND status = 'pending'",
        (package_id, version),
    ).fetchone()


def count_user_pending_uploads(conn: sqlite3.Connection, user_id: int) -> int:
    return int(
        conn.execute(
            "SELECT COUNT(*) AS n FROM package_uploads "
            "WHERE uploader_user_id = ? AND status = 'pending'",
            (user_id,),
        ).fetchone()["n"]
    )


def list_package_uploads(
    conn: sqlite3.Connection,
    limit: int,
    offset: int,
    status: Optional[str] = None,
    user_id: Optional[int] = None,
) -> list:
    clauses = []
    params: list = []
    if status:
        clauses.append("status = ?")
        params.append(status)
    if user_id is not None:
        clauses.append("uploader_user_id = ?")
        params.append(user_id)
    where = ("WHERE " + " AND ".join(clauses)) if clauses else ""
    params.extend((limit, offset))
    return conn.execute(
        "SELECT * FROM package_uploads " + where
        + " ORDER BY id DESC LIMIT ? OFFSET ?",
        tuple(params),
    ).fetchall()


def count_package_uploads(
    conn: sqlite3.Connection,
    status: Optional[str] = None,
    user_id: Optional[int] = None,
) -> int:
    clauses = []
    params: list = []
    if status:
        clauses.append("status = ?")
        params.append(status)
    if user_id is not None:
        clauses.append("uploader_user_id = ?")
        params.append(user_id)
    where = ("WHERE " + " AND ".join(clauses)) if clauses else ""
    return int(
        conn.execute(
            "SELECT COUNT(*) AS n FROM package_uploads " + where, tuple(params)
        ).fetchone()["n"]
    )


def count_uploads_by_status(conn: sqlite3.Connection, status: str) -> int:
    return count_package_uploads(conn, status)


def set_upload_status(
    conn: sqlite3.Connection,
    upload_id: int,
    status: str,
    reviewed_by: str,
    note: str,
    now: str,
) -> bool:
    cur = conn.execute(
        "UPDATE package_uploads SET status = ?, reviewed_at = ?, "
        "reviewed_by = ?, review_note = ? WHERE id = ? AND status = 'pending'",
        (status, now, reviewed_by, note, upload_id),
    )
    return cur.rowcount == 1


# --------------------------------------------------------------------------- #
# 应用包下载统计
# --------------------------------------------------------------------------- #
def increment_package_download(
    conn: sqlite3.Connection, package_id: str, version: str, now: str
) -> None:
    conn.execute(
        "INSERT INTO package_stats(package_id, version, download_count, last_downloaded_at) "
        "VALUES(?, ?, 1, ?) "
        "ON CONFLICT(package_id, version) DO UPDATE SET "
        "download_count = package_stats.download_count + 1, "
        "last_downloaded_at = excluded.last_downloaded_at",
        (package_id, version, now),
    )


def package_stats_map(conn: sqlite3.Connection) -> dict:
    return {
        (str(row["package_id"]), str(row["version"])): row
        for row in conn.execute("SELECT * FROM package_stats").fetchall()
    }


def package_stats_for(conn: sqlite3.Connection, package_id: str) -> dict:
    return {
        str(row["version"]): row
        for row in conn.execute(
            "SELECT * FROM package_stats WHERE package_id = ?", (package_id,)
        ).fetchall()
    }


def total_downloads(conn: sqlite3.Connection) -> int:
    row = conn.execute(
        "SELECT COALESCE(SUM(download_count), 0) AS n FROM package_stats"
    ).fetchone()
    return int(row["n"])
