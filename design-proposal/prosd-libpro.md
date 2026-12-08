# ProSD + libpro 设计方案

> 版本 v1.3 · 2026-12-09 · 适用 ProperOS 25.0.0 (Two Dot Five)
> v1.2→v1.3：对抗性复审修正 8 项设计缺陷（D22–D29）。其中三项属于「方案直接失效」级别：
> D23 socket 权限导致应用全部连不上、D22 REGISTER 可伪造身份、D19 沙箱内无 /run。
> 范围：系统属性/配置/权限/事件的统一服务（ProSD）与唯一客户端库（libpro）
> 前置：本文档第 8 节列出的 29 个缺陷均已处置，第 9 节列出残余风险

---

## 1. 定位与职责边界

**ProSD = ProperOS System Daemon**：系统属性、配置、运行时权限、事件的**唯一写者与唯一裁决者**。
**libpro = 唯一客户端库**：应用只调 libpro，不直接读写 sysfs、不拼 shell 命令。

现有 `properd` 继续只负责**服务生命周期**（list/status/start/stop/restart/launch）。二者共用一套帧协议、共用一个客户端库，但**不共用职责**：

| 能力 | 归属 | 理由 |
|---|---|---|
| 亮度 / 音量 / 电池 / 网络状态 / 温度 / 存储 | ProSD | 属性读写，需要单一写者 |
| 配置键值（原 `system.conf`） | ProSD | 现有多写者会丢键 |
| 运行时权限授予与校验 | ProSD | 需要全局裁决 |
| 事件（电量变化、网络切换、亮度调整） | ProSD | 统一事件源 |
| 日志收集 | prolog（独立进程，ProSD 只转发） | 防日志拖垮主循环 |
| 服务 start/stop/restart、应用 launch | properd | 进程生命周期 |
| **任意命令执行** | **两者都不提供** | 等于给所有 app 一个 root 后门 |

硬规则：

1. ProSD 永不 `fork/exec` 客户端提交的命令字符串；只按固定 argv 模板调 `nmcli` / `wpctl` / `mmcli`。
2. properd 永不读写系统属性。
3. libpro 内部按方法前缀路由：`sys.*` / `cfg.*` / `perm.*` / `ev.*` → `/run/prosd/*.sock`，`svc.*` → `/run/properd.sock`。对应用呈现为一个 API。

---

## 2. 架构

```text
  app (uid 10000)   shell (root)   settings (uid 10000)
        │                │               │
        └────────────────┴───────────────┘
                         │  libpro.a（静态库，两种链接方式都可用）
        ┌────────────────┼─────────────────┐
        │ sys.* cfg.*    │ ev.*            │ svc.*
        ▼                ▼                 ▼
  /run/prosd/ctl.sock  /run/prosd/sub.sock  /run/properd.sock（既有）
        │                │
        └───────┬────────┘
                ▼
        prosd（root，systemd socket-activated，epoll 单线程）
                │
      ┌─────────┼──────────┬──────────────┐
      ▼         ▼          ▼              ▼
   sysfs     procfs    nmcli/wpctl    存储层
  backlight  meminfo     /mmcli      /data/etc/properos/
  power_sup  uptime   （argv 数组，     config.db
  thermal    net       无 shell）       perm.db
                                        rate.db
                                        /data/log/{sys,audit}.log
```

ProSD 内部约束：

- **单线程 epoll 事件循环**，任何阻塞操作必须有超时（外部命令 800ms 硬超时，超时 `kill(SIGKILL)`）。
- 所有写操作在循环内串行执行，天然无锁。
- 外部命令用 `fork + pipe + O_NONBLOCK`，结果回填后由 `EPOLLIN` 唤醒，不允许 `waitpid` 阻塞主循环。

---

## 3. 协议

### 3.1 帧格式

```c
struct ps_frame {
    uint16_t magic;   /* 0x5053，小端 */
    uint8_t  ver;     /* 1 */
    uint8_t  type;    /* 1=REQ  2=RESP  3=EVENT */
    uint16_t flags;   /* bit0=保留 */
    uint32_t len;     /* payload 长度，1..65536 */
    uint32_t seq;     /* 请求序号，响应原样回填 */
    uint8_t  payload[];  /* 小端 TLV */
};
```

- 小端：aarch64 / x86_64 均为小端，无需字节序转换。
- `len == 0` 或 `> 65536` → 立即断连并记审计（防内存放大攻击）。
- 收到未知 `ver` → 回 `E_NOSUPPORT` 并附带本端 `ver`（版本协商，不直接断连）。

### 3.2 payload

```text
u16 opcode
u8  nargs            (0..8)
repeat nargs:
    u8  tag          (1=key:u8  2=ival:i64  3=str:utf8  4=mask:u64  5=raw)
    u16 vlen         (1..4096)
    u8  val[vlen]
```

响应：`u16 status` + `u8 nargs` + 同构 TLV。
总 payload 上限 64 KiB；单字符串 4 KiB；`nargs > 8` 直接 `E_INVAL`。

**为什么不用 JSON**：`jspk/json.c` 已有 `depth > 64` 保护（`json.c:180`），够用，但它是递归下降 + 动态分配，且接口面向 UI 而非 IPC。root 服务选 TLV 的理由是：定长字段、无递归、无中间分配、可以逐字节穷举测试；调试期用 `prosd-probe` 把帧翻译成文本。

### 3.3 方法表（白名单，表外一律拒绝）

| op | 名称 | 权限 | 说明 |
|---|---|---|---|
| 0x0001 | SYS_PING | — | 返回 `ver` + 能力位图 `caps` |
| 0x0101 | SYS_GET | `sys.read` | 参数：key(u8) |
| 0x0102 | SYS_SET | 按 key 细分 | 参数：key + ival，服务端 clamp |
| 0x0103 | SYS_GET_MANY | `sys.read` | 参数：mask(u64)，一次返回 mask 指定的全部项 |
| 0x0201 | CFG_GET | `cfg.read` | 参数：str key |
| 0x0202 | CFG_SET | `cfg.write` | 参数：str key + str val |
| 0x0203 | CFG_DEL | `cfg.write` | — |
| 0x0301 | PERM_CHECK | — | 返回 1/0/-1（未决） |
| 0x0302 | PERM_REQUEST | `perm.request` | 可能触发 UI，最长 15s |
| 0x0303 | PERM_LIST | `perm.read` | 本 app 已授予列表 |
| 0x0401 | EV_SUBSCRIBE | `ev.read` | 参数：mask(u64) |
| 0x0402 | EV_UNSUBSCRIBE | — | — |
| 0x0501 | LOG_WRITE | `log.write` | 永不阻塞，满即丢 |
| 0x0601 | PHONE_DIAL | `phone.call` | 参数：号码 str，服务端校验后 `execv(mmcli, ...)` |
| 0x0900 | ERR | 服务端→客户端 | 统一错误通道 |

`SYS_SET` 的 key 是枚举，不是字符串：

```c
enum pro_key {
    PRO_BRIGHTNESS = 1, PRO_VOLUME, PRO_BATTERY_CAP, PRO_BATTERY_STATUS,
    PRO_NET_LINK, PRO_TEMP, PRO_STORAGE_FREE, PRO_SCREEN_ON, PRO_UPTIME,
    PRO_MEM_AVAIL, PRO_MODEL_ID
};
```

> 权限名必须与 opcode 一一对应。`sms.send` / `location.read` / `mic.use` **尚未进入首批权限表**，等对应 opcode 落地时一起加，避免出现"清单里有权限、协议里没实现"的空授权。后续每加一个敏感能力，必须同时交付：opcode + 权限名 + 输入校验 + 审计 + 弹窗文案。

### 3.4 错误码

| 码 | 名称 | 语义 |
|---|---|---|
| 0 | OK | 成功 |
| 1 | E_PERM | 权限未授予 |
| 2 | E_INVAL | 参数非法（越界、长度、枚举） |
| 3 | E_NOSUPPORT | 后端缺失（如无 NetworkManager）或版本不支持 |
| 4 | E_TIMEOUT | 后端超时 |
| 5 | E_BUSY | 磁盘满、限流、正在执行同类操作 |
| 6 | E_NOTFOUND | 键/包不存在 |
| 7 | E_INTERNAL | 内部错误（必写审计） |
| 8 | E_DENIED_BY_USER | 用户点了拒绝 |
| 9 | E_COOLDOWN | 授权冷却中，附 `retry_after_ms` |

---

## 4. 安全模型

### 4.1 连接身份：解决"所有 app 共用 uid 10000"

现状（`papp.c` 的 `sandbox_exec()`：`setuid(10000)`）：所有应用共用 10000，仅靠 mount namespace 做文件隔离。因此**不能按 uid 判定是哪个 app**，否则任意 app 都能冒充任意 app 申请权限。

三层校验，缺一不可：

1. **socket 权限：全部 0666，安全靠第 2、3 层**
   - `/run/prosd/` 目录 `0755 root:root`（`DirectoryMode`）
   - `ctl.sock` / `sub.sock` / `log.sock`：`0666`（`SocketMode=0666`）
   - **为什么不用 0660 + 组**：应用是 `setgid(10000)`，owner 是 1000，shell 是 root，三者不同组；用 POSIX 组要么把 10000 加进 `properos` 组（等于所有 app 共享一个身份，把第 3 层的意义削弱一半），要么维护 ACL。既然每条消息都要过凭据与主体表，socket 文件权限只当作"防误连"，不作为安全边界——**真正的门是默认 deny 的权限表**。未注册主体连上来只能 `PING`，其余全部 `E_PERM`。
2. **每条消息取凭据**
   - `SO_PASSCRED` 开启，`recvmsg()` 读 `SCM_CREDENTIALS`。
   - 必须逐条校验，不能只在 `accept()` 时看 `SO_PEERCRED`：socket fd 可以被同 uid 进程传递，`SO_PEERCRED` 会一直返回原始 peer。
3. **归属判定（主体识别）**
   - 取 `(pid, starttime)`（`/proc/<pid>/stat` 第 22 字段），防 pid 复用。
   - 读 `/proc/<pid>/root` 的 `(st_dev, st_ino)`，与 ProSD 的**应用注册表**比对。
   - 注册表来源：`papp` 在 `pivot_root` 完成后、`setuid(10000)` 之前，以 root 身份发 `REGISTER(app_id, root_dev, root_ino)`。
   - **`REGISTER` 必须校验发送者**：`SCM_CREDENTIALS.uid == 0` 且 `/proc/<pid>/exe` 解析为 `/usr/bin/papp`，否则拒绝并审计。缺这一条，沙箱内的 app 就能抢先注册一个假 `app_id` 指向自己的根，从而冒充任意应用——这是本方案最危险的单点。
   - ProSD 额外校验三件事：`root_ino` 所在设备是应用目录设备；`readlink("/proc/<pid>/root")` 的路径以 `/data/apps/<app_id>/` 开头（防"A 把 B 的目录注册成自己"）；`app_id` 在 `ppkg` 数据库里签名有效。
   - 命中 → 主体 = `app:<id>`；未命中且 uid=0 → `system`；uid=1000 → `owner`；其余 → `uid:<n>`（无任何权限）。
   - 身份缓存 5 秒（键为 `pid`，比对 `starttime`），避免每条消息都读 `/proc`。

> `libpro` 的 `pro_init(app_id_hint)` 只是给日志用的提示，**ProSD 从不信任它**，主体一律以 root inode 为准。否则改一个字符串就能冒充。

> 为什么 `root` inode 是可靠证据：`papp` 用 `pivot_root` 把 app 私有目录变成 `/`，沙箱内无 `CAP_SYS_ADMIN`、有 `no_new_privs`，客户端无法伪造自己的根。`chroot` 回退路径下同样改变了根 inode。

> 为什么必须 socket activation：`papp` 把 `/run/prosd` bind mount 进沙箱，绑定的是**那一刻的目录与 socket inode**。若 ProSD 自己 `unlink` 再 `bind()`，重启后沙箱里指向的是已删除的旧 inode，应用会永久 `ECONNREFUSED`。由 systemd 持有监听 fd（`prosd.socket`），ProSD 重启不改变 inode，bind mount 才不会失效。

### 4.2 权限模型

- **声明在包内**：`manifest.conf` 的 `permissions=...`（已存在，但当前只被注释提到，无任何强制）。
- **授予在设备上**：`perm.db`，键 `(pkg_id, signer_fp, perm)`。
  - 绑 `signer_fp`（签名公钥指纹）而非文件哈希：应用升级后授权不失效；换签名者必须重新授权，防重打包劫持。
- **校验在 ProSD**：每次操作按主体查表，**默认 deny**（fail-closed）。
- **授权弹窗委托 shell**：ProSD 无 GUI，不能自己弹窗。
  1. 客户端 `PERM_REQUEST` → ProSD 推 `PERM_PROMPT(app_id, perm, 超时秒)` 事件给 shell。
  2. shell 画 UI，回 `PERM_REPLY(app_id, perm, allow=once|session|always, deny)`。
  3. **15 秒无回复按 deny 处理**，并对 `(app, perm)` 冷却 60 秒（`E_COOLDOWN`），防恶意 app 刷弹窗做 DoS。
  4. ProSD 维护 pending 表 `(app_id, perm) → (请求方 fd, deadline)`：
     - 同一 `(app, perm)` 重复请求直接挂到已有条目，**不重复弹窗**；
     - 请求方提前断开 → 清条目并 deny，不留僵尸弹窗；
     - shell 崩溃或重连 → 所有 pending 立即 deny，避免界面消失后无人裁决。
- **撤销**：`papp remove` 必须调 `PERM_REVOKE_ALL(app_id)`；ProSD 启动时按已装包清单 GC 孤儿授权（重装不能继承旧权限）。
- **`INTERNET` 例外**：它是 `papp` 启动时的 net namespace 开关（`papp.c:318`），属安装期静态授予，ProSD 不参与。

权限名（首批）：

```text
sys.read  sys.brightness.write  sys.volume.write
cfg.read  cfg.write
ev.read   log.write
perm.request  phone.call
```

**配置按主体分区**（否则第三方应用连自己的设置都存不了，会逼着大家回去写文件）：

- `app:<id>` 主体：只能读写 `app.<id>.*`，**隐式授权，不需要 `cfg.write`**；访问其他前缀 → `E_PERM`。
- `system` / `owner`：可读写 `system.*`、`ui.*`、`device.*`，需 `cfg.write`。
- libpro 对 `app:` 主体自动加 `app.<id>.` 前缀，应用传裸键即可；对系统主体不加前缀。这样越权在协议层就不可能发生，而不是靠调用方自觉。

### 4.3 反提权硬约束

1. **协议层不存在"执行命令"这个 opcode**，无法被社工成后门。
2. 外部命令固定 argv，**永不经过 shell**：`fork(); execv("/usr/bin/nmcli", argv)`，参数来自枚举或白名单字符集（SSID 限 32 字节 UTF-8、无控制字符）。
3. `SYS_SET` 一律 clamp：先从 sysfs 读 `max_brightness`，`brightness` 限 `1..max`；`volume` 限 `0..100`；越界返回 `E_INVAL` 而不是静默截断。
4. 限流：每主体每 opcode 100 次/秒（令牌桶，同一主体的多条连接共享配额，防止开多个连接绕过），超限 `E_BUSY` + 审计；`PERM_REQUEST` 限 1 次/分钟。
5. 审计：`SYS_SET` / `CFG_SET` / `CFG_DEL` / `PERM_*` 全量追加 `/data/log/audit.log`（`0640 root:adm`，按 8MB 轮转保留 3 份），记录主体、op、旧值、新值、结果、boot_id。审计写失败不影响业务，但会置 `degraded=audit` 并在 `SYS_PING.caps` 里暴露。
6. 已装应用清单由 `ppkg` 数据库提供，ProSD 只认签名校验通过的 `pkg_id`。

### 4.4 对 papp 的硬性改造（否则 app 根本连不上）

现状：`sandbox_exec` 只 bind `/usr /lib /lib64 /bin /sbin /etc /var` 与 `/dev`，**没有 `/run`**。应用在沙箱里看不到 `/run/prosd/ctl.sock`。

必须新增（在 `pivot_root` 之前）：

```c
char dst[PATH_MAX_LEN];
snprintf(dst, sizeof(dst), "%s/run/prosd", root);
mkdir_p(dst, 0755);
if (mount("/run/prosd", dst, NULL, MS_BIND, NULL) < 0)
    return err("bind /run/prosd 失败: %s", strerror(errno));
mount(NULL, dst, NULL, MS_BIND | MS_REMOUNT | MS_RDONLY, NULL);
```

只 bind `/run/prosd` 这一个子目录，**不要 bind 整个 `/run`**：`/run/properos/unlocked` 是 `sudo-gate` 的判据，虽然只读，但泄露引导状态没有好处，且能减少未来误挂风险。

---

## 5. 存储与一致性

### 5.1 config.db

```text
header:  "PSDB" | u16 ver | u16 recsz | u32 count | u32 crc32
record:  key[64] | u8 type | u8 flags | u16 pad | i64 ival | char sval[192]
```

- **原子写**：`open(config.db.tmp) → write → fsync → rename → fsync(dir)`。
- **双副本**：写前把旧文件 `rename` 成 `config.db.bak`；启动时 CRC 失败 → 读 `.bak` → 再失败 → 用默认值 + 审计 + `degraded=config`。
- **单一写者**：只有 ProSD 写。`shell` 的 `set_conf()`（`shell.c:787` 起，现状是 `open(..., O_TRUNC)` 直写）与 `settings` 的写配置文件全部改为 `pro_cfg_set_str()`。
- **一次性迁移**：首次启动读 `/data/home/.config/properos/system.conf`，按键映射表导入，原文件改名 `system.conf.migrated` 保留。
  - **`brightness` / `volume` 不导入 CFG**，直接丢弃：它们已经是 `SYS_*` 的后端真值（sysfs/ wpctl）。若同时留在 CFG 里，就会出现"配置写 60、硬件实际 40"的两套真值，用户按亮度和设置页显示不一致。迁移表里明确标为 `-> SYS (drop)`。
  - 其余键（`wifi`/`bt`/`dnd`/`airplane`/`auto_rotate`/`battery_saver` 等磁贴开关）入 `ui.*` 前缀，供 shell 订阅。
- **写后失效**：`SYS_SET` 成功后必须让该 key 的读缓存立即失效（write-through），否则 UI 会读到 500ms 内的旧值，出现"调了亮度但滑块回弹"。`pro_set_int` 返回后调 `pro_get_int` 必须拿到新值，这条写进 M1 验收。

### 5.2 perm.db

```text
record: pkg_id[64] | signer_fp[64] | perm[32] | decision(u8) | scope(u8) | ts(i64)
```

同样原子写 + CRC；`decision`: 0=deny 1=allow 2=prompt-pending；`scope`: 0=always 1=session 2=once。

### 5.3 rate.db

令牌桶状态每 60 秒落盘一次（崩溃后最多放宽 60 秒配额，可接受）；不参与关键路径。

---

## 6. 故障与降级

| 故障 | 行为 |
|---|---|
| ProSD 未启动 | libpro 连接失败 → **只读降级**，且降级能力按主体区分：`system`/`owner`（不在沙箱，能读 `/sys`）直读 sysfs/procfs；`app:` 主体沙箱里没有 `/sys`，一律返回 `E_NOSUPPORT` + 未知值，UI 显示"服务不可用"，**绝不伪造数据**。不阻塞进程启动，只在首次失败时 `pro_log(WARN)` 一次 |
| ProSD 崩溃 | systemd `Restart=on-failure` + `RestartSec=200ms` + `StartLimitBurst=5/10s`；libpro 退避重连 100ms→200→400→…→3.2s 封顶，**订阅自动重放，写操作不重放**（避免重连风暴下重复写） |
| 慢客户端 | 空闲 30 秒断连（`sub.sock` 订阅者除外）；每连接输出缓冲上限 256 KiB，超限断连并审计；全部写操作走 `EPOLLOUT`，事件循环内**不存在阻塞 write** |
| 日志洪泛 | `LOG_WRITE` 进独立有界环（4096 条、单条 ≤1 KiB），1/4 配额预留给 `WARN` 以上；满则丢弃并计数，`log.sock` 每 5 秒回 `dropped=n` |
| 磁盘满 | 写前 `statvfs`，可用 < 64 MiB 直接 `E_BUSY` + 审计，不做半截写 |
| 配置损坏 | CRC 失败 → `.bak` → 默认值 + 审计 + `degraded=config` |
| 时钟跳变 | 所有超时用 `CLOCK_BOOTTIME`；日志时间戳记 `CLOCK_REALTIME` + `boot_id`，便于跨重启排序 |
| A/B 回滚到旧系统 | config.db 头含 `schema_ver`；旧 ProSD 读到更高版本 → **只读模式** + 告警，绝不降级写坏新格式 |
| 后端缺失（无 NM/mmcli） | `E_NOSUPPORT`，`SYS_PING.caps` 位图里对应位置 0，UI 据此隐藏入口，而不是让按钮点了没反应 |

---

## 7. libpro API

```c
/* libpro.h —— ProperOS 应用唯一入口
 * 并发模型：内部两条连接。
 *   ctl —— 请求/响应，受互斥保护，可多线程调用；
 *   sub —— 只读事件，由 pro_poll() 独占，绝不在其他线程读。
 * 因为收发分属不同 fd，pro_poll 与 pro_get_int 之间不存在抢读。
 * pro_perm_request 走一次性独立连接（要等 UI，不能占着 ctl 锁 15 秒）。
 * 所有函数不抛异常、不 abort；失败返回 pro_err。 */

typedef enum {
    PRO_OK = 0, PRO_EPERM = 1, PRO_EINVAL = 2, PRO_ENOSUPPORT = 3,
    PRO_ETIMEOUT = 4, PRO_EBUSY = 5, PRO_ENOTFOUND = 6,
    PRO_EINTERNAL = 7, PRO_EDENIED = 8, PRO_ECOOLDOWN = 9
} pro_err;

typedef enum {
    PRO_BRIGHTNESS = 1, PRO_VOLUME, PRO_BATTERY_CAP, PRO_BATTERY_STATUS,
    PRO_NET_LINK, PRO_TEMP, PRO_STORAGE_FREE, PRO_SCREEN_ON,
    PRO_UPTIME, PRO_MEM_AVAIL, PRO_MODEL_ID
} pro_key;

/* 连接生命周期 */
int  pro_init(const char *app_id_hint);   /* 0=可写模式，1=只读降级，<0=错误 */
void pro_fini(void);
int  pro_ping(uint32_t *caps);            /* 顺带探测重连 */

/* 属性 */
int  pro_get_int(pro_key k, int *out);    /* 命中 500ms 缓存；SET 后立即失效 */
int  pro_set_int(pro_key k, int v);       /* 需对应权限；返回后 get 必得新值 */

/* 配置 */
int  pro_cfg_get_str(const char *key, char *buf, size_t n);
int  pro_cfg_set_str(const char *key, const char *val);

/* 事件：回调在 pro_poll() 内执行，不可重入、不可调用 pro_poll */
typedef void (*pro_ev_cb)(pro_key k, int v, void *ud);
int  pro_subscribe(uint64_t mask, pro_ev_cb cb, void *ud);
int  pro_poll(int timeout_ms);            /* 主循环每 ≤200ms 调一次 */

/* 权限：pro_perm_request 可能阻塞 ≤15s，仅允许主线程调用 */
int  pro_perm_check(const char *perm);                 /* 1/0/-1 */
int  pro_perm_request(const char *perm, int *granted);

/* 电话：号码字符集 ^[0-9+*#]{1,32}$，服务端校验后 execv(mmcli) */
int  pro_phone_dial(const char *number);

/* 日志：永不阻塞、永不失败；内部 trylock 失败即丢 */
void pro_log(int level, const char *fmt, ...);
```

使用约束写进头文件注释（否则会出现"事件延迟 5 秒"这类问题）：

1. `pro_poll()` 必须挂在应用主循环上，`timeout_ms ≤ 200`；不调就永远收不到事件。
2. `pro_perm_request()` 会等待 UI，禁止在动画帧回调里调。
3. `pro_init()` 返回 1（降级）时，应用必须切到只读界面，不要循环重试。

---

## 8. 缺陷自查与处置（设计阶段发现的 29 项）

| # | 缺陷 | 后果 | 处置 |
|---|---|---|---|
| D1 | ProSD 与 properd 职责重叠，形成双总线 | 状态不一致、维护翻倍 | §1 划死边界 + libpro 按前缀路由 |
| D2 | 所有 app 共享 uid 10000，无法按 uid 归属 | 任意 app 可冒充他人申请权限 | §4.1 root-inode + 注册表；v1.1 改每 app 独立 uid |
| D3 | 只在 `accept()` 查一次 `SO_PEERCRED` | socket fd 被传递后身份冒用 | §4.1 `SO_PASSCRED` + 每条消息校验 |
| D4 | 提供通用 exec 接口 | 等于给所有 app root | §4.3 协议层不存在该 opcode |
| D5 | 用 `system()` 拼命令 | 参数注入（SSID/号码/音量值） | §4.3 fixed argv + 枚举 + 字符集校验 |
| D6 | 无长度前缀，`read()` 一次 | 半包/粘包导致协议错乱 | §3.1 固定帧头 + 读满 + 64 KiB 上限 |
| D7 | 慢客户端或大响应 | 事件循环阻塞，全系统卡死 | §6 `EPOLLOUT` + 256 KiB 缓冲上限 + 空闲断连 |
| D8 | 日志写入走主循环 | 日志洪泛拖死服务 | §6 独立有界环 + 丢弃计数 + 预留 WARN 配额 |
| D9 | 授权绑文件哈希 | 每次升级都要重新授权，用户必然一路点允许 | §4.2 绑 `(pkg_id, signer_fp)` |
| D10 | 授权弹窗无超时 | 恶意 app 拿无限弹窗锁死 UI | §4.2 15s fail-closed + 60s 冷却 |
| D11 | 现网 `set_conf()` 用 `O_TRUNC` 直写（`shell.c:821` 的 `open(..., O_TRUNC)`） | 掉电即配置损坏、全部键丢失 | §5.1 tmp+rename+fsync+.bak+CRC |
| D12 | shell 与 settings 各自读改写同一 `system.conf` | 并发丢键（读改写无锁） | §5.1 单一写者 + 一次性迁移 |
| D13 | 权限默认放行 | 静默提权 | §4.2 默认 deny |
| D14 | 卸载后授权残留 | 重装即继承旧权限 | §4.2 remove hook + 启动 GC |
| D15 | 事件全量推送 | 电量 1 秒一推，CPU 与唤醒率上升 | 变化才推 + 200ms 合并 + 每订阅者队列上限 64 |
| D16 | 提供路径参数 API | 路径穿越读写任意文件 | 无路径 API，只逻辑键 + `^[a-z][a-z0-9_.]{0,63}$` |
| D17 | 用 `CLOCK_REALTIME` 做超时 | NTP 跳变导致超时错乱 | §6 `CLOCK_BOOTTIME` |
| D18 | ProSD 崩溃 + 客户端猛重连 | 重启风暴 | systemd 限流 + libpro 退避 + 只读降级 |
| D19 | 沙箱内不存在 `/run`（`papp.c:333` 的 `sysdirs[]` 只 bind 7 个目录） | 所有 app 连不上 ProSD，方案直接失效 | §4.4 papp 新增只读 bind `/run/prosd` |
| D20 | 旧系统读新 `config.db` | A/B 回滚后写坏数据 | §6 `schema_ver` + 只读模式 |
| D21 | 审计日志可被普通用户删除 | 事后无法追责 | `/data/log` 0755 root、audit 0640 root:adm、追加写 |
| D22 | `REGISTER` 不校验发送者 | 沙箱内 app 抢先注册假 `app_id`，冒充任意应用 | §4.1 要求 uid==0 且 `/proc/<pid>/exe` 为 `/usr/bin/papp` |
| D23 | `ctl.sock` 设 0660 + 组 | 应用是 `setgid(10000)`，不在 `properos` 组，**全部连不上**，方案直接失效 | §4.1 改用 0666，安全交给逐消息凭据 + 默认 deny |
| D24 | ProSD 自行 `unlink` + `bind` socket | 重启后沙箱内 bind mount 指向已删除 inode，永久 `ECONNREFUSED` | §4.1 强制 systemd socket activation，`SocketMode=0666` |
| D25 | 迁移时把 `brightness`/`volume` 也导进 CFG | 出现"配置 60 / 硬件 40"两套真值 | §5.1 迁移表标 `-> SYS (drop)` |
| D26 | 权限名与 opcode 不对应（如 `sms.send` 无实现） | 用户授权了但功能不存在，或反之绕过 | §3.3 一一对应；未实现的权限显式返回 `E_NOSUPPORT` |
| D27 | 配置只有一个全局命名空间 | app 能读写系统键，或连自己的设置都存不了 | §4.2 按主体分区 `app.<id>.*` 隐式授权 |
| D28 | 降级方案假定"直读 sysfs" | 沙箱里没有 `/sys`（`papp.c:333`），app 降级后读不到任何东西，只能假装成功 | §6 按主体区分降级能力，app 返回 `E_NOSUPPORT` 而不是假数据 |
| D29 | libpro 用单连接同时跑请求与事件 | `pro_poll` 与 `pro_get_int` 抢同一个 fd，多线程下事件被请求吞掉 | §7 ctl/sub 双连接，perm 走一次性连接 |

---

## 9. 残余风险（不隐瞒）

| # | 风险 | 影响 | 缓解 | 计划 |
|---|---|---|---|---|
| R1 | 共享 uid 10000 下，同 uid 进程理论上可 `ptrace` 彼此（Debian 默认 `yama.ptrace_scope=1` 限制为仅后代） | app 间可读取内存，绕过 mount 隔离 | 依赖 yama=1；沙箱已 `no_new_privs` | v1.1 每 app 独立 uid（10000+idx），彻底消除 |
| R2 | 网络/电话后端依赖 `NetworkManager` / `ModemManager` 存在 | 无后端时功能不可用 | `E_NOSUPPORT` + caps 位图，UI 隐藏入口，不假装成功 | 长期可换 D-Bus 直连（会引入依赖，暂不做） |
| R3 | ProSD 以 root 运行，自身被攻破即全盘失守 | 提权 | 协议无 exec、无路径 API、输入全量校验、代码面约 2.5k 行、静态链接 | 可选：`seccomp` 白名单（注意需保留 `execve` 给 nmcli），M4 评估 |
| R4 | `perm.db` 无用户维度（安装器强制单管理员账户） | 未来多用户时 A 的授权被 B 继承 | 当前产品是单用户移动端，可接受 | 加 user 维度时升 `schema_ver`，旧记录默认只给 uid 1000 |

> 结论：在按本方案落地（含 D19/D22/D23 三项前置改造）的前提下，当前代码基线**不存在可被应用层利用的提权路径**（无 exec、无路径、每消息凭据、默认 deny）；残余风险集中在"同 uid 横向"与"外部后端缺失"，均已给出明确缓解与后续动作。

---

## 10. 实施阶段

| 阶段 | 内容 | 工期 | 验收 |
|---|---|---|---|
| M1 | 帧协议 + ProSD 骨架 + `SYS_PING/GET/SET/GET_MANY` + libpro 最小集 + papp bind `/run/prosd` + shell 亮度改走 libpro | 1 周 | 亮度只有一个写者；`strace -f` 下 shell 不再 `open("/sys/class/backlight/...")` 写；`pro_set_int` 后立刻 `pro_get_int` 返回新值 |
| M2 | `CFG_*` + 原子写 + `system.conf` 迁移 + 事件订阅 + shell 磁贴改订阅 | 1.5 周 | 并发 200 次 `CFG_SET` 无丢键；`kill -9` 后重启配置完好 |
| M3 | 权限：`perm.db` + 弹窗委托 + 审计 + GC + settings 权限页 | 1 周 | 未授权 app 调 `phone.call` 返回 `E_PERM`；拒绝后 60s 内不再弹窗 |
| M4 | 故障注入与压测 | 0.5 周 | 见 §11 |

---

## 11. 验收用例

| 用例 | 断言 |
|---|---|
| 未注册 uid 连 `ctl.sock` 调 `SYS_SET` | `E_PERM`，审计有记录，无写入 |
| app A 把自己的 socket fd 传给 app B | B 的请求被识别为 B（每消息凭据），无法借用 A 的授权 |
| 把 `len` 改成 `0xFFFFFFFF` 发送 | 连接立即断开，ProSD 不分配内存，审计 `bad_frame` |
| 单条 1 MiB 日志 | 被截断为 1 KiB 或拒绝，ProSD 内存不增长 |
| 1000 个并发连接 | 第 65 个起被拒（`EMFILE` 前主动 `E_BUSY`），已有连接不受影响 |
| 慢读客户端 + 100 次 `SYS_GET_MANY` | 该连接在缓冲超限后断开，其他连接 RTT < 5ms |
| `kill -9 prosd` 后 100ms 重启 | libpro 在 ≤3.2s 内重连，订阅自动恢复，无写重放 |
| `prosd` 不存在 | app 启动耗时 < 50ms，进入只读模式，`pro_set_int` 返回 `E_NOSUPPORT` |
| 写配置时 `dd` 断电模拟（截断文件） | 下次启动 CRC 失败 → `.bak` 恢复，`degraded=config` |
| 磁盘剩余 10 MiB 时 `CFG_SET` | `E_BUSY`，不产生半截文件 |
| `brightness=99999` | `E_INVAL`，sysfs 未被写 |
| SSID 含 `; rm -rf /` | 作为普通字符串传入 argv，不执行；`execv` 参数断言 |
| `PERM_REQUEST` 后 shell 15s 无响应 | 返回 `E_DENIED`，60s 内再请求返回 `E_COOLDOWN` |
| 卸载应用后重装 | 旧授权已清除，首次调用仍返回 `E_PERM` |
| A/B 回滚到 `schema_ver` 更低的系统 | 新 `config.db` 不被改写，ProSD 进只读模式 |
| 连续 200 次 `CFG_SET` + 中途 `kill -9` | 重启后键值完整（CRC 通过），无半写记录 |
| 沙箱内 app 自行发 `REGISTER("com.evil")` | 拒绝（uid != 0 且 exe != papp），审计 `bad_register` |
| app 调 `CFG_SET("system.locale", ...)` | `E_PERM`（前缀不属于自己） |
| app 调 `CFG_SET("theme", "dark")` | 成功，实际落盘键为 `app.<id>.theme` |
| `kill -9 prosd` 后，已在运行的 app 再次调用 | ≤3.2s 恢复；沙箱内 socket 仍有效（socket activation） |
| `pro_set_int(PRO_BRIGHTNESS, 60)` 后立刻 `pro_get_int` | 返回 60，不是缓存旧值 |
| `pro_phone_dial("10086;reboot")` | `E_INVAL`，mmcli 未被调用 |
| 线程 A 卡在 `pro_perm_request`，线程 B 调 `pro_get_int` | B 立即返回（perm 走独立连接），不被 15s 阻塞 |
| `pro_poll` 与 `pro_get_int` 在两条线程并发跑 10 万次 | 事件零丢失、响应零错配（seq 校验） |

---

## 12. 与现有代码的改动清单

| 文件 | 改动 |
|---|---|
| `system/src/prosd/`（新增） | `main.c` `proto.c` `sysfs.c` `cfgdb.c` `permdb.c` `backends.c` `audit.c` |
| `system/src/common/libpro/`（新增） | `libpro.c` `libpro.h`，产出 `libpro.a` |
| `system/src/papp/papp.c` | ① sandbox 内 bind `/run/prosd`（只读）；② `pivot_root` 后发 `REGISTER`；③ `remove` 时发 `PERM_REVOKE_ALL`；④ v1.1 改独立 uid |
| `system/src/shell/shell.c` | `set_conf()` 改 `pro_cfg_set_str()`；`apply_brightness()` 改 `pro_set_int()`；磁贴改订阅事件 |
| `system/src/apps-native/*/main.c` | 11 处 `system()` 中，亮度/音量/网络/拨号/播放/建目录改走 libpro（短信无 opcode，留到 M3 之后） |
| `system/src/Makefile` | 新增 `prosd` 目标 + `libpro.a` 静态库 + 安装规则（`/usr/sbin/prosd`、`/usr/lib/libpro.a`、头文件） |
| `system/overlay/usr/lib/systemd/system/` | 新增 `prosd.socket`（3 个 `ListenStream`，`SocketMode=0666`、`DirectoryMode=0755`）+ `prosd.service`（`Requires=prosd.socket`、`Restart=on-failure`、`LimitNOFILE=4096`） |
| `system/overlay/etc/properos/permissions/` | 各系统应用的默认权限清单（`shell`/`settings` 全量；第三方默认空） |
