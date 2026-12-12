# ProLoader 解锁、sudo 门禁、云端账户与原生 .ppkg

> **状态说明**：本篇是 25.0.0 开发期的设计记录。其中的图形解锁窗口、原生 .ppkg
> 应用与自绘 UI（`src/gfx/`、`src/ui/`）已在后续清理中移除，现行的 `proloader`
> 只保留 `verify` / `status` 两条命令行；桌面侧统一走 KWin + Wayland
> （见 `docs/08-图形界面与桌面实现.md`）。下文保留原设计以便追溯。

本轮交付把「安全开关 + 账户/商店后端 + 系统应用原生化」串成一条完整链路。

## 1. ProLoader 解锁

### 1.1 命令

安装后的系统提供 `/usr/bin/proloader`：

```bash
proloader                # 打开图形解锁窗口（无图形环境自动回退终端）
proloader unlock --no-gui
proloader status         # 0=已解锁，1=未解锁
proloader device-id      # A1B2-C3D4-E5F6-7890
proloader --server https://yunserverapi.520world.top unlock
```

图形窗口用 gfx + ui 软键盘自绘（Wayland 会话里是窗口，否则 fbdev），
显示设备码、密钥输入框、取消/解锁按钮；键盘也能输入（Esc 取消、回车确认）。
提交后由 `curl` 调用 `POST {server}/api/v1/unlock/verify`（表单
`device_id` + `key`），成功才写 `/boot/efi/proloader/unlock`。

服务器地址读取顺序：`--server` > `/etc/properos/unlock.conf` 的 `server=` > 官方默认。
环境变量不再能改写服务器地址（防止把校验引导到伪造服务器）。

解锁时必须同时设置 **6 位数字回锁密码**：它只以 `sha256(salt|password)`
形式写入解锁记录。之后运行 `proloader relock`（或图形界面的“回锁”按钮）
输入同一密码即可删除解锁记录，下次启动恢复锁定态。

### 1.2 解锁文件与开机红色警告

`/boot/efi/proloader/unlock`（ESP，0600）内容：

```text
unlocked=1
epoch=1790000000
device=A1B2-C3D4-E5F6-7890
key_id=PR-****-****-****-ABCD
user=alice
relock_salt=1f3c9a70b2d84e56
relock_hash=<sha256(salt|password)>
mac=<HMAC-SHA256(device, 上面各行)>
```

`mac` 由设备码派生的密钥计算；ProLoader 首阶段会重新计算并校验，
设备码不匹配或文件被手工改写时按未解锁处理。ESP 在运行期以只读挂载，
`proloader unlock/relock` 需要时临时 remount 为可写。

ProLoader 首阶段检测到该文件时：

- 串口/控制台打印 **ANSI 红色** 警告（`\x1b[1;31m`）：ProLoader 已解锁、
  系统可能不再安全；
- 通过 `PROPEROS_UNLOCKED=1` 传给 StBoot；
- StBoot 在 `switch_root` 前写 `/run/properos/unlocked`（root:root 0644），
  该标记随 `/run` 进入新根，供 sudo 门禁读取。

QEMU 实测：解锁镜像启动时日志出现红色警告块，init 读到
`unlocked=1`；未解锁镜像没有该标记。

## 2. sudo 门禁

- 构建时把真实 `sudo` 通过 `dpkg-divert` 改名为 `/usr/bin/sudo.real`，
  安装 `/usr/bin/sudo` 为 setuid 包装器（`system/src/sudo-gate/sudo_gate.c`）。
- 包装器只检查 `/run/properos/unlocked` 是否为 `1`：未解锁直接拒绝并提示
  `proloader unlock`；已解锁 `exec /usr/bin/sudo.real`。
- 普通用户无法伪造该文件（`/run` 由 root 拥有，标记由引导链写入）。

实测：

```text
REAL_SUDO_OK   (unlocked_rc=0)
sudo: ProLoader is locked.  (locked_rc=1)
```

## 3. 安装时强制普通账户

- 图形安装器「账户与设备」页改为：设备名称、管理员账户、账户密码；
  root 使用空密码，日常用普通账户登录。
- 文本安装器同样强制：用户名 3-32 位、小写字母开头、仅 `a-z0-9_-`，
  密码至少 8 位；自动安装必须提供 `--user` / `--user-password`
  （或内核参数 `properos.user=` / `properos.userpass=`）。
- 安装时创建用户并加入 `sudo,properapps` 组。

## 4. 只允许应用商店签名软件

- `.ppkg`：`ppkg install` 必须有包内 `SIGNATURE`（对 `FILES` 的 SHA-256
  签名），公钥固定为 `/etc/properos/keys/store.pub`。
- `.papp`：必须有旁文件 `<包名>.sig`（对整包的签名）。
- 缺失签名、缺少公钥、校验失败一律拒绝；开发测试可设
  `PROPEROS_DEV_ALLOW_UNSIGNED=1`。
- 构建时用 `tools/store-keygen.sh` 生成 RSA-3072 密钥对，安装公钥：
  `STORE_PUB=<store.pub>` 或放到 `$WORK/keys/store.pub`。
  `ppkg-app.py --key <store.key>` 可直接给应用包签名（该工具已移除，
  现在用 `ppkg build` 加 `--key`）。

实测：签名包安装/校验通过，未签名包被拒绝。

## 5. Python 后端（yunserverapi）

目录 `system/server/`，仅标准库，监听 `0.0.0.0:9790`：

- 公共 API：`/health`、注册/登录、`/api/v1/unlock/request|verify`、
  应用商店包列表/下载。
- 管理后台 **仅** `/ht_admin`；其他路径 302 到 [**https://www.520world.top**](https://www.520world.top)。
- 首次启动生成临时管理密钥并在 stdout 打印横幅；临时密钥登录后强制进入
  `/ht_admin/change-key` 改密，改密前其他后台页面全部重定向。
- 后台相对布局 + 淡绿配色，包含仪表盘、用户、解锁密钥、应用包。
- 接口 `/api/*` 带 CORS（默认 `*`，可用 `PROPEROS_CORS_ORIGIN` 收紧）。
- 账户对接真实服务 [**https://www.cdifit.cn**](https://www.cdifit.cn)。
  [**docs.cdifit.com**](https://docs.cdifit.com) 只是文档站）：`CDIFIT_MODE=proxy`，支持
  `POST /api/v4/session/token` 邮箱密码登录、`POST /api/v4/session/token/2fa` 2FA、
  `POST /api/v4/session/token/refresh` 刷新令牌、`GET /api/v4/session/oauth/userinfo`，
  以及 Cdifit OAuth 授权码流程（`/session/authorize` → `/api/v4/session/oauth/token`）。
  Cloudreve 的 `code=40020/203/40026` 等错误会映射成明确的 HTTP 错误；需要
  图形验证码时，官网账户页通过 `GET /api/v1/cdifit/captcha` 取图并随请求提交
  `captcha`/`ticket`。
- 注册直接调用 Cloudreve v4 的 `POST /api/v4/user`（邮箱 + 密码 + 可选验证码），
  本地只存镜像用户，不保存第三方密码；若 Cdifit 开启邮件激活，需先完成激活再登录。
  OAuth 客户端 ID/密钥通过 `CDIFIT_CLIENT_ID` / `CDIFIT_CLIENT_SECRET` 提供。
  详见 `system/server/README.md`。

启动：

```bash
cd system/server
python3 app.py            # 0.0.0.0:9790，首次会打印临时密钥
python3 test_server.py    # 36 项后端测试
python3 test_cdifit.py    # 10 项 Cdifit 适配层测试（本地 mock）
```

## 6. 官网账户入口

- 新增 `system/site/account.html` + `assets/account.js`，导航栏「账户」。
- 登录/注册直接调用 [**https://yunserverapi.520world.top**](https://yunserverapi.520world.top)；检测到
  `cdifit: true` 时显示「使用 Cdifit 账户登录」「去 Cdifit 注册账户」，
  邮箱密码登录失败会提示改用 OAuth。登录后可获取 ProLoader 解锁密钥
  （设备码 + 一次性密钥）。
- 静态导出脚本会一并复制账户页与脚本。

## 7. 系统应用原生化（.ppkg / 无 JSON UI）

- `properos-app` 支持 `manifest.json` 的 `runtime: "native"`：直接 exec
  包内 ELF（`binary`/`entry`），不再解析 JSON UI；ZIP 包暂不支持原生。
- `ppkg-app.py` 会把 `binary` 对应文件以 0755 打进 payload（该工具已移除）。
- 新增原生应用框架 `apps-native/common/napp.{h,c}`：统一 Wayland/fbdev 入口、
  `--render WxH out.bmp` 离屏验证、输入轮询与淡绿/淡蓝控件。
- 已迁移全部 11 个系统应用：welcome、calc、clock、files、terminal、settings、
  phone、message、music、store、camera，全部由 C/gfx 绘制，无 JSON UI。
- 构建/打包脚本 `system/build/arch/arm64/25-native-apps.sh` 会自动发现
  `apps-native/*/main.c`，编译并打包为 `.ppkg`（bin 权限 0755）。
- `20-rootfs.sh` 默认（`NATIVE_APPS=1`）构建原生应用并覆盖
  `/opt/properos/apps` 下的 JSON 版本；构建失败才回退 JSON，避免断链。
- 系统配色改为淡绿/淡蓝（gfx 主题、安装器、11 个应用 manifest 主色）。

实测：`properos-app` 正确执行原生 ELF；三个应用均能用
`--render 720x1280 out.bmp` 离屏渲染（计算器/时钟截图已验证布局）；
打包后 `bin/{calc,clock,welcome}` 权限为 0755。

## 8. 仍待完成

1. 11 个系统应用已全部提供原生 `.ppkg` 版本；仍需在真机/ISO 上做逐项功能
   回归（相机帧率、音频输出、调制解调器路径等），并确认构建机上 arm64
   动态链接（Wayland）依赖齐全。
2. Cdifit OAuth 需要在 Cdifit 管理端登记 ProperOS 的 client_id/secret 与回调
   [**https://yunserverapi.520world.top/api/v1/cdifit/oauth/callback**](https://yunserverapi.520world.top/api/v1/cdifit/oauth/callback)；当前代码
   已按 Cloudreve v4 文档实现，拿到凭据后即可联调。若站点开启 Turnstile，
   密码登录必须走 OAuth。
3. sudo 门禁依赖构建时 divert；已有系统升级时需要在打包脚本里重复执行。
4. 解锁命令的服务器联调需要可用的 `yunserverapi` 与测试密钥；本轮验证了
   服务器 API、命令编译/`device-id`/`status`、QEMU 解锁状态与红色警告。
