# ProperOS Yun —— 云端后端

ProperOS 的云服务端：账号注册/登录、一次性解锁密钥、应用包目录，以及一个
**唯一入口为 `/ht_admin`** 的管理后台。

* Python **3.11+**，**只用标准库**（`http.server` / `sqlite3` / `hashlib` / `hmac` /
  `secrets` / `json` / `html` / `urllib` / `threading`），无第三方依赖。
* 监听 `0.0.0.0:9790`，可用环境变量 `HOST` / `PORT` 覆盖。
* SQLite 数据库默认 `system/server/properos.db`（`PROPEROS_DB`），启动时自动建表。
* 除 `/ht_admin*`、`/api/*`、`/health` 之外的任何路径都 **302 → https://www.520world.top**。

## 目录结构

```text
system/server/
  app.py                  HTTP 路由、JSON API、包下载、启动横幅
  db.py                   SQLite 建表与全部 SQL
  auth.py                 PBKDF2 口令、令牌、解锁密钥、校验、限流
  admin.py                /ht_admin 登录/改密/仪表盘/用户/密钥/包页面
  test_server.py          端到端测试（临时 DB、随机端口、不依赖外网）
  properos-yun.service    systemd 单元（0.0.0.0:9790）
  packages/               应用包目录（.ppkg / .papp + 同名 .json 元数据）
  uploads/                用户上传的待审核包（通过后移入 packages/）
  README.md
```

## 快速开始

```bash
cd system/server
python3 app.py
```

启动后会打印一段醒目横幅（示例）：

```text
==============================================================================
  ProperOS Yun 1.0.0 —— 云服务后端
------------------------------------------------------------------------------
  监听地址 : 0.0.0.0:9790
  后台入口 : http://0.0.0.0:9790/ht_admin
  本机入口 : http://127.0.0.1:9790/ht_admin
  数据库   : /path/to/system/server/properos.db
  应用包   : /path/to/system/server/packages
------------------------------------------------------------------------------
  !!! 首次启动：已生成临时管理密钥（must_change=1） !!!
  临时密钥 : K7F2M9QX4T8B3N6R5V2W
  该密钥登录后必须立即修改；数据库只保存其哈希，
  进程重启不会重新生成。请勿让本横幅留在公开日志中。
==============================================================================
[properos-yun] listening on http://0.0.0.0:9790 (db=/path/to/system/server/properos.db)
```

### 首次启动的临时密钥

* 数据库里还没有管理员记录时，进程启动会生成一个 **20 位大写字母数字** 的临时
  密钥，把它打印到 stdout，并把 **PBKDF2 哈希** 写入 `admin_keys`，同时标记
  `must_change=1`。数据库里没有明文。
* 用临时密钥登录成功后，**强制跳转** `/ht_admin/change-key`；改密之前访问任何其它
  后台页面都会被重定向回改密页。
* 进程重启 **不会** 重新生成密钥（只在没有管理员记录时才生成）。
* 临时密钥遗失或忘记正式密钥时，在服务器上执行：

  ```bash
  python3 app.py --reset-admin-key
  ```

  会生成新的临时密钥（`must_change=1`）并打印在横幅里。
* 生产环境建议把首次启动的 stdout 收进受控日志（journald），改密后清理该段日志。

## 环境变量

| 变量 | 默认值 | 说明 |
| --- | --- | --- |
| `HOST` | `0.0.0.0` | 监听地址，可为 `127.0.0.1`（配合反向代理） |
| `PORT` | `9790` | 监听端口；`0` 表示随机端口（测试用） |
| `PROPEROS_DB` | `system/server/properos.db` | SQLite 文件路径，自动建目录与建表 |
| `PROPEROS_PACKAGES_DIR` | `system/server/packages` | 应用包目录 |
| `PROPEROS_UPLOADS_DIR` | `system/server/uploads` | 用户上传待审核包的暂存目录 |
| `PROPEROS_UPLOAD_MAX_MB` | `128` | 单个上传包的大小上限（MB） |
| `PROPEROS_TOKEN_TTL_HOURS` | `168` | API `login` 返回令牌的有效小时数 |
| `PROPEROS_ADMIN_SESSION_HOURS` | `8` | 后台会话 Cookie 有效小时数 |
| `PROPEROS_UNLOCK_HOURS` | `24` | 解锁密钥有效期（默认 24 小时） |
| `PROPEROS_COOKIE_SECURE` | `0` | `1` 时后台 Cookie 加 `Secure`（HTTPS 必开） |
| `PROPEROS_TRUST_PROXY` | `0` | `1` 时信任 `X-Real-IP` / `X-Forwarded-For` |
| `PROPEROS_CSRF_LENIENT` | `0` | `1` 时允许无 Origin/Referer 的后台 POST（不推荐） |
| `PROPEROS_PEPPER` | 自动生成并存 `meta` | 解锁密钥 HMAC 用的服务端 pepper（≥16 字符） |
| `PROPEROS_BOOTSTRAP_ADMIN_KEY` | 空 | 首次启动时用指定临时密钥代替随机生成（仍 `must_change=1`） |

命令行参数可临时覆盖：`--host`、`--port`、`--db`、`--reset-admin-key`。

## 数据库版本与自动迁移

`db.py` 里 `SCHEMA_VERSION` 是当前结构版本（目前 **v5**），`MIGRATIONS` 按版本
保存新增表/索引。启动时 `db.init_db()` 会：

1. 读取 `meta.schema_version`；没有记录时按 v1 基线建表。
2. 旧库版本低于当前版本时，先用 SQLite 在线备份 API 生成一致性快照
   `<db>.bak-YYYYmmdd-HHMMSS`，再按顺序执行迁移。
3. 每条迁移在单独事务里执行，失败立即 `ROLLBACK` 并拒绝启动；
   不会出现“迁移到一半”的库。
4. 已经是当前版本的库不会重复迁移，也不会产生多余备份。

迁移只新增表与索引（`audit_logs`、`devices`、`package_uploads`、
`package_stats`），不修改 v1 的旧表，因此旧数据、旧账号、旧解锁密钥全部保留。
启动横幅会显示「数据库版本」；升级旧库时还会打印备份文件路径。

## 账户体系对接 www.cdifit.cn（Cloudreve v4）

`docs.cdifit.com` 只是 API 文档站，真实服务是 **https://www.cdifit.cn**
（Cloudreve `4.19.1-pro`）。默认 `CDIFIT_MODE=off` 时账号由本服务本地保存；
设置 `CDIFIT_MODE=proxy` 后，登录会调用 Cloudreve v4 的 JSON API，本地只创建
镜像用户并签发本服务 token，**不保存第三方密码**。

本项目实际对接的接口（见 `cdifit.py`）：

| 用途 | 请求 |
|---|---|
| 密码登录 | `POST /api/v4/session/token`，`{email,password[,captcha,ticket]}` |
| 2FA | `POST /api/v4/session/token/2fa`，`{opt,session_id}` |
| 刷新令牌 | `POST /api/v4/session/token/refresh`，`{refresh_token}` |
| 退出 | `DELETE /api/v4/session/token`，`{refresh_token}` |
| 用户信息 | `GET /api/v4/session/oauth/userinfo`，Bearer |
| 注册 | `POST /api/v4/user`，`{email,password,language[,captcha,ticket]}` |
| 图形验证码 | `GET /api/v4/site/captcha` → `{image,ticket}` |
| OAuth 换码 | `POST /api/v4/session/oauth/token`（form） |
| 授权页 | `GET https://www.cdifit.cn/session/authorize?response_type=code&...` |

Cloudreve 的响应固定 HTTP 200，真实错误在 `code` 字段：`40020` 凭据错误、
`203` 需要 2FA、`40026/40027` 需要图形验证码、`40017/40018` 封禁/未激活。
这些都会映射成本服务明确的 HTTP 错误。

| 变量 | 说明 | 默认 |
|---|---|---|
| `CDIFIT_MODE` | `off` / `proxy` | `off` |
| `CDIFIT_API_BASE` | 真实服务根地址 | `https://www.cdifit.cn` |
| `CDIFIT_CLIENT_ID` | Cdifit OAuth 客户端 ID | 空 |
| `CDIFIT_CLIENT_SECRET` | OAuth 客户端密钥（只放环境变量） | 空 |
| `CDIFIT_REDIRECT_URI` | OAuth 回调 | `https://yunserverapi.520world.top/api/v1/cdifit/oauth/callback` |
| `CDIFIT_SCOPE` | OAuth scope | `openid profile offline_access Files.Write` |
| `PROPEROS_ACCOUNT_URL` | 登录成功回跳的官网账户页 | `https://www.520world.top/account.html` |

### 登录方式

1. **邮箱密码**：`POST /api/v1/login {"email":"...","password":"..."}`。
   如果 Cdifit 要求图形验证码，会返回 `400 captcha_required`；先调用
   `GET /api/v1/cdifit/captcha` 拿到 `{image,ticket}`，把用户输入的 `captcha`
   和 `ticket` 一并提交即可。如果开启 2FA，返回 `428` 与 `X-2FA-Session`，
   再用 `/api/v1/cdifit/2fa {"session_id":"...","code":"..."}` 完成。
2. **Cdifit OAuth（推荐）**：
   - `GET /api/v1/cdifit/oauth/start` → `{"authorize_url":"..."}`
   - 浏览器跳到授权页，回调 `/api/v1/cdifit/oauth/callback?code&state`
   - 换取 token、拉取 userinfo、创建镜像用户，最后 302 回
     `PROPEROS_ACCOUNT_URL#cdifit_token=...&username=...`
3. **注册**：`POST /api/v1/register {"email":"...","password":"...","captcha":"...","ticket":"..."}`。
   `CDIFIT_MODE=proxy` 时转调 Cdifit 的 `POST /api/v4/user`；Cdifit 若开启
   图形验证码或邮件激活，会分别返回 `captcha_required` 或提示账户待激活。

### 网站

`account.html` 会请求 `GET /api/v1/config`，检测到 `cdifit: true` 后显示
「使用 Cdifit 账户登录」「去 Cdifit 注册账户」，邮箱登录失败时提示改用 OAuth。
OAuth 回调带回的 token 存在 `localStorage`，用于后续申请 ProLoader 解锁密钥。

## 官网跨域

官网 `account.html` 直接从浏览器调用本服务的 `/api/v1/*`。`/api/*` 的响应带
`Access-Control-Allow-Origin`（默认 `*`，可用 `PROPEROS_CORS_ORIGIN` 限制为
`https://www.520world.top`），并处理 `OPTIONS` 预检。生产环境建议把官网与
API 放在同一域名下反代，或设置精确的 CORS 源。

## 公共 API

所有接口返回 JSON；错误统一为：

```json
{"ok": false, "error": "invalid_credentials", "message": "用户名或密码错误"}
```

不会把堆栈或 SQL 细节返回给客户端。

### `GET /health`

```json
{"ok": true, "service": "properos-yun", "version": "1.0.0"}
```

### `POST /api/v1/register`

```bash
curl -sS -X POST http://127.0.0.1:9790/api/v1/register \
  -H 'Content-Type: application/json' \
  -d '{"username":"alice","password":"SecretPass123"}'
# 201
{"user_id":1,"username":"alice"}
```

用户名 `3-32` 位，只允许 `[a-z0-9_.-]`；密码至少 8 位。重复用户名返回 `409`。

### `POST /api/v1/login`

```bash
curl -sS -X POST http://127.0.0.1:9790/api/v1/login \
  -H 'Content-Type: application/json' \
  -d '{"username":"alice","password":"SecretPass123"}'
# 200
{"token":"...","expires_at":"2026-12-06T03:44:18Z"}
```

口令以 `PBKDF2-HMAC-SHA256`（20 万次迭代，每用户 16 字节随机盐）存储。

### `POST /api/v1/unlock/request`（需要 Bearer token）

```bash
curl -sS -X POST http://127.0.0.1:9790/api/v1/unlock/request \
  -H 'Authorization: Bearer <token>' \
  -H 'Content-Type: application/json' \
  -d '{"device_id":"demo-device-01"}'
# 200
{"key":"PR-7K2M-9QXR-4T8B-3N6R","expires_at":"2026-11-30T03:44:18Z"}
```

密钥 24 小时有效并绑定 `device_id`；数据库中只保存 HMAC-SHA256 哈希与掩码
（`PR-****-****-****-3N6R`），**明文只在这一次响应里出现**。

### `POST /api/v1/unlock/verify`

```bash
curl -sS -X POST http://127.0.0.1:9790/api/v1/unlock/verify \
  -H 'Content-Type: application/json' \
  -d '{"device_id":"demo-device-01","key":"PR-7K2M-9QXR-4T8B-3N6R"}'
# 200
{"ok":true,"unlock_id":1,"username":"alice"}
```

| 状态 | `error` | 含义 |
| --- | --- | --- |
| `400` | `invalid_device_id` / `invalid_key_format` | 参数或密钥格式不对 |
| `403` | `device_mismatch` | 密钥不属于该设备（不消耗密钥） |
| `403` | `key_already_used` | 已被使用（一次性） |
| `403` | `key_revoked` / `key_expired` | 已吊销 / 已过期 |
| `404` | `key_not_found` | 不存在 |

成功时原子地把 `used_at` 置位，并发重复提交只有一个能成功。

### 用户自助（均需要 Bearer token）

| 接口 | 说明 |
|---|---|
| `GET /api/v1/me` | 当前用户资料、设备数、解锁密钥统计 |
| `POST /api/v1/password` | `{"old_password","new_password"}`；改密后旧 token 全部失效，返回新 token |
| `POST /api/v1/logout` | 注销当前 token |
| `GET /api/v1/unlocks` | 自己的解锁记录；`status` / `limit` / `offset` 可选 |
| `GET /api/v1/devices` | 自己绑定过的设备、最近在线与 IP |

`CDIFIT_MODE=proxy` 时密码由 Cdifit 管理，`/api/v1/password` 返回
`409 cdifit_managed`。

### 应用包目录

* `GET /api/v1/store/packages` → 数组（目录为空时 `[]`）。可选查询参数：
  * `q`：按 id / 名称 / 简介 / 作者 / 文件名搜索；
  * `category`：按分类精确筛选；
  * `sort`：`id`（默认）/ `name` / `updated` / `downloads`；
  * `limit`：默认 200，最大 500。
  每个包额外返回 `download_count` 与 `last_downloaded_at`。
* `GET /api/v1/store/packages/<id>/versions` → 该包所有版本及下载统计。
* `GET /api/v1/store/packages/<id>/<version>/download` → 文件流
  （`Content-Type: application/octet-stream`、`Content-Disposition: attachment`）。
  `GET` 成功下载会累加下载次数，`HEAD` 不计入。

### 用户上传应用包（需要登录 + 后台审核）

官网 **`/upload`**（`www.520world.top/upload`）提供可视化上传入口：登录后选择
`.ppkg` / `.papp`、填写包元数据、查看上传进度与「我的上传」审核状态。
`yunserverapi.520world.top/upload` 也会 302 到该页面。上传限制由
`GET /api/v1/config` 的 `upload` 字段返回（`max_bytes`、`extensions`、
`max_pending`、`review_required`）。

```bash
curl -sS -X POST \
  "http://127.0.0.1:9790/api/v1/store/packages/upload?id=notes&version=1.3.0&filename=notes-1.3.0.ppkg&name=Notes&summary=%E8%BD%BB%E9%87%8F%E7%AC%94%E8%AE%B0&author=alice&categories=utility,tools" \
  -H "Authorization: Bearer <token>" \
  -H 'Content-Type: application/octet-stream' \
  --data-binary @notes-1.3.0.ppkg
# 201
{"ok":true,"upload_id":1,"status":"pending","sha256":"...","size":12345}
```

* 元数据走查询参数，文件本体是原始字节（`Content-Type:
  application/octet-stream`），不引入 multipart 解析。
* 只接受 `.ppkg` / `.papp`；`id` / `version` 规则与包目录一致；
  单文件默认上限 128 MB；普通用户最多同时保留 20 个待审核上传。
* 同 `id + version` 已存在或已有待审核上传时返回 `409`。
* `GET /api/v1/store/packages/uploads` 查看自己的上传及审核状态
  （`pending` / `approved` / `rejected`，含审核备注）。
* 文件先保存在 `PROPEROS_UPLOADS_DIR`；后台审核通过后才移动到
  `packages/` 并生成同名 `.json` 元数据，随后出现在公开目录中。
  拒绝不会删除文件，便于事后核查。

包扫描规则：`packages/` 下扩展名为 `.ppkg` / `.papp` 的文件，可选同名
`.json` 元数据（如 `notes-1.2.0.ppkg` + `notes-1.2.0.json`）：

```json
{
  "id": "notes",
  "name": "Notes",
  "version": "1.2.0",
  "summary": "轻量笔记应用",
  "description": "……",
  "author": "ByUsi Studio",
  "categories": ["utility"],
  "icon": "notes",
  "sha256": "可选：64 位十六进制"
}
```

没有元数据时，`id`/`version` 从文件名推断（`notes-1.2.0.ppkg` → `notes` / `1.2.0`）；
不符合 `[A-Za-z0-9][A-Za-z0-9._-]*` 的 id 或版本会被跳过并写 stderr。

下载 **不在 URL 上拼接文件路径**：先把目录扫描结果做成 `(id, version)` 清单，
再用清单里的真实路径打开，并用 `realpath` 校验文件仍在 `packages/` 内。
`../`、`%2F`、`%252e`、NUL 字节等穿越尝试一律 `400/404`，不会返回目录外文件。

## 管理后台 `/ht_admin`

* 唯一入口：`/ht_admin`（`/ht_admin/login` 同页）。未登录显示淡绿色登录页。
* 页面：仪表盘、用户、设备、解锁密钥、应用包、上传审核、审计日志、
  修改管理密钥、注销。
* 仪表盘：用户数、解锁密钥（总数/已用/未用/已吊销）、应用包数、设备数、
  待审核上传数、最近注册、最近解锁。
* 解锁密钥页：输入 `device_id` 手动签发（明文只显示一次）、按状态筛选、吊销。
* 用户页：搜索、翻页。
* 设备页：按设备 ID / 用户名搜索；「解绑并停用」会阻止该设备继续解锁，
  并吊销该设备所有未使用的解锁密钥。
* 上传审核页：按待审核/已通过/已拒绝筛选；通过后发布到 `packages/` 并写元数据，
  拒绝可填写原因。
* 审计日志页：记录管理员登录/改密、密钥签发/吊销、设备解绑、包审核、
  用户注册/改密/注销/上传等操作；支持按动作筛选与关键词搜索。
* 应用包页显示每个包的下载次数与累计下载。
* 样式内联、无外部资源、相对布局（`%`/`em`/`rem`/flex，无固定像素宽度），
  移动端可用；淡绿配色（`#E8F5E9` / `#2E7D32` / `#A5D6A7`）。
* 会话 Cookie：`HttpOnly`、`SameSite=Lax`、`Path=/ht_admin`（HTTPS 可加 `Secure`）。
* 所有后台 POST 都要求：同源（`Origin`/`Referer` 与 `Host` 一致）+ 会话内随机
  CSRF token；改密后会轮换会话并踢掉其它会话。

访问控制示例：

```bash
# 非后台路径：302 到官网
curl -sS -o /dev/null -w '%{http_code} %{redirect_url}\n' http://127.0.0.1:9790/
# 302 https://www.520world.top
```

## 部署到 Linux（systemd）

```bash
sudo useradd --system --home /opt/properos --shell /usr/sbin/nologin properos
sudo mkdir -p /opt/properos /var/lib/properos-yun
sudo cp -r system/server /opt/properos/server
sudo chown -R properos:properos /opt/properos /var/lib/properos-yun
sudo install -m 0644 /opt/properos/server/properos-yun.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now properos-yun
sudo journalctl -u properos-yun -n 50 --no-pager   # 首次启动看临时密钥
```

单元文件默认 `User=properos`、`/opt/properos/server`、数据库
`/var/lib/properos-yun/properos.db`；按实际路径/用户调整即可。
数据库与 WAL 文件在 `/var/lib/properos-yun`，备份时用
`sqlite3 /var/lib/properos-yun/properos.db ".backup /backup/properos.db"`。

## 反向代理（nginx，`yunserverapi.520world.top`）

```nginx
# /etc/nginx/conf.d/properos-yun.conf
limit_req_zone $binary_remote_addr zone=properos_login:10m rate=5r/m;
limit_req_zone $binary_remote_addr zone=properos_api:10m rate=30r/s;

server {
    listen 80;
    listen [::]:80;
    server_name yunserverapi.520world.top;
    return 301 https://$host$request_uri;
}

server {
    listen 443 ssl;
    listen [::]:443 ssl;
    http2 on;
    server_name yunserverapi.520world.top;

    ssl_certificate     /etc/letsencrypt/live/yunserverapi.520world.top/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/yunserverapi.520world.top/privkey.pem;
    ssl_protocols TLSv1.2 TLSv1.3;

    client_max_body_size 16m;
    add_header Strict-Transport-Security "max-age=31536000" always;

    # 登录/解锁校验做一层限速（应用内也有限流）
    location ~ ^/api/v1/(login|unlock/verify)$ {
        limit_req zone=properos_login burst=10 nodelay;
        proxy_pass http://127.0.0.1:9790;
        include /etc/nginx/snippets/properos-proxy.conf;
    }

    location / {
        limit_req zone=properos_api burst=60 nodelay;
        proxy_pass http://127.0.0.1:9790;
        include /etc/nginx/snippets/properos-proxy.conf;
    }
}
```

`/etc/nginx/snippets/properos-proxy.conf`：

```nginx
proxy_http_version 1.1;
proxy_set_header Host              $host;
proxy_set_header X-Real-IP         $remote_addr;
proxy_set_header X-Forwarded-For   $proxy_add_x_forwarded_for;
proxy_set_header X-Forwarded-Proto $scheme;
proxy_set_header Connection        "";
proxy_read_timeout 60s;
```

要点：

* **必须透传 `Host`**：后台 POST 的 Origin/Referer 同源校验依赖它。
* 服务端只监听 `127.0.0.1:9790`（`HOST=127.0.0.1`）时，`proxy_pass` 指向
  `http://127.0.0.1:9790`；本仓库默认 `0.0.0.0` 以便局域网访问。
* HTTPS 部署请设置 `PROPEROS_COOKIE_SECURE=1`；
  如需要真实客户端 IP 的限流，再设置 `PROPEROS_TRUST_PROXY=1`。
* 解锁密钥验证与登录在应用内也有滑动窗口失败限制（每进程内存计数），
  nginx 的 `limit_req` 是更外层的补充。

## 测试

```bash
cd system/server
python3 test_server.py
```

测试会为每个测试类启动真实的 `app.py` 子进程（临时目录里的 SQLite、
`PORT=0` 随机端口、只监听 `127.0.0.1`），不访问外网、不需要第三方库。
覆盖：

* `/health` 精确响应与 HEAD；
* 注册（校验、重复 409、口令哈希落库）、登录（200/401/400）、Bearer 保护；
* 首次启动临时密钥横幅、`must_change=1`、数据库无明文、重启不重生成；
* 临时密钥登录 → 强制改密 → 改密后正常访问；改密 CSRF/确认校验、注销、正式密钥登录；
* 非 `/ht_admin` 路径（`/`、`/apps/foo`、`/ht_adminx` 等）302 到官网；
* 解锁密钥签发/验证/重复使用 403/设备不匹配/未知 404/格式 400/过期 403；
* 后台手动签发、吊销、用户/包页面；
* 应用包列表、下载、HEAD，以及 `../`、`%2F`、`%252e`、反斜杠、NUL 等穿越拒绝；
* 新旧数据库迁移、设备绑定/停用、用户改密/注销、上传审核与审计日志；
* 后台 Cookie 标志、CSRF、跨站 Origin 拒绝、错误响应不含堆栈。

## 安全说明与已知限制

* 口令和管理密钥只存 `PBKDF2-HMAC-SHA256` 哈希；解锁密钥只存 HMAC 哈希 + 掩码；
  会话令牌只存 SHA-256。后台/接口响应均为 `Cache-Control: no-store`。
* 后台页面带 CSP（`default-src 'none'`，仅允许内联样式）、`X-Frame-Options: DENY`、
  `nosniff`、`Referrer-Policy: no-referrer`。
* 单管理员模型（`admin_keys` 只有 `id=1` 一行）；多进程部署时进程内限流不共享，
  请以 nginx / 防火墙层限速为主。
* SQLite 适合中小流量；高并发写场景建议换 PostgreSQL（数据层集中在 `db.py`，
  便于替换）。
* 解锁密钥明文不可找回：后台只显示掩码，丢失后请吊销并重新签发。
