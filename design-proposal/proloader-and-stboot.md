# ProLoader + StBoot 引导链优化方案（v2.1）

> 版本 v2.1 · 2026-12-12 · 适用 ProperOS 25.0.0 (Two Dot Five) arm64
> 范围：GRUB → initramfs(/init=ProLoader) → StBoot → switch_root → systemd 全链路
> 依据：`src/proloader/proloader.c`(545) `src/stboot/stboot.c`(457) `src/bootctl/bootctl.c`(211)
>       `overlay/usr/lib/properos/firstboot` `build/arch/arm64/30-initramfs.sh` `40-image.sh`
> 前置：第 2 节 29 个缺陷（C6/H9/M10/L4）均已给处置，第 8 节列出残余风险
> **v2.1 新增**：第 13 节 多卷组与分区感知启动（macOS 式启动菜单）；第 14 节 卷组元数据与系统/数据卷区分；第 15 节 安全重装与数据抹除流程；第 16 节 实施阶段与验收用例补充

---

## 1. 现状链路（按代码实际行为，不是文档描述）

```text
UEFI/BIOS
  └─ GRUB（ESP:/boot/grub/grub.cfg，search --label PROPEROS）
       ├─ menuentry "槽 A"          : linux /slots/a/Image root=PARTUUID=… rw properos.slot=a
       │                              initrd /slots/a/initramfs.img
       ├─ menuentry "槽 A（详细日志）"  : 同上，loglevel=7
       └─ menuentry "Recovery shell"  : 同上 + init=/bin/bash        ← 实际无效，见 M9
            └─ /init = ProLoader（静态 C，PID 1）
                 ├─ setup_pseudo_fs：proc/sys/devtmpfs/run/tmp
                 ├─ wait_block_devices：任意块设备出现即返回
                 ├─ resolve_esp：cmdline > PARTNAME > PARTUUID > 8 个固定候选
                 ├─ mount ESP rw（vfat utf8）
                 ├─ 槽选择：properos.slot > slotstate.active；tries>=max 则回滚
                 ├─ verify_slot：SHA256SUMS 逐行校验
                 ├─ <slot>_tries++，写 slotstate
                 ├─ mount 系统分区 ro（ext4→btrfs→f2fs）
                 └─ execv(/usr/lib/properos/stboot)
                      └─ StBoot
                           ├─ resolve_data → mount /data（ext4/f2fs/btrfs，失败则 tmpfs）
                           ├─ seed_dir(etc,var,home,root)：tar 管道，tmp 后 rename
                           ├─ bind_over 四个目录（bind mount 覆盖系统只读副本）
                           ├─ apply_lock_policy：每次启动重写 shadow / securetty / autologin
                           ├─ write_boot_status → /run/properos/boot.status
                           ├─ 写 /run/properos/unlocked
                           ├─ switch_root → /sbin/init
```

---

## 2. 缺陷清单

### C 级 · 致命（会导致设备不可用或安全措施完全失效）

| # | 缺陷 | 证据 | 后果 |
|---|---|---|---|
| **C1** | **`mark-good` 只会在首次启动执行一次** | `firstboot:8` 调 `bootctl mark-good`，脚本末尾 `rm -f /data/.first-boot`；而 `proloader.c:491` 每次启动都 `tries++` | `max_tries=3`，第 4 次启动 `tries>=3` 触发回滚；回滚到 B 槽后同样只确认一次，约第 7 次启动两个槽都 `tries=3` → `emergency("both slots exceeded max tries")` → **正常系统被判死刑，永久启动失败** |
| **C2** | **emergency 无救援计数，重启即死循环** | `proloader.c:321-340`：打印 → `select(10s)` → `reboot()` | 移动设备无键盘，`select` 永远超时 → 重启 → 再 emergency → 无限重启。用户无法进入任何救援界面，只能重刷 |
| **C3** | **SHA-256 校验没有信任根，却被当成安全措施** | `SHA256SUMS` 与 `Image` 同在可写 FAT ESP（`proloader.c:424` 以 `0` 标志 rw 挂载）；全仓库无签名验证 | 能挂载 ESP 的人（任何 root、任何拆机者）可同时替换内核与清单，校验必过。README 与文档暗示"防篡改"，实际只防传输/存储损坏 |
| **C4** | **root 密码哈希以 0644 落盘** | `stboot.c:234` 把 `/etc/shadow` 的 root 行写入 `/etc/.properos-root-shadow`，`util.c:129` 的 `write_file` 固定 `0644` | 本机任意普通用户可读该文件，拿到 `$6$` 哈希离线爆破；等于把锁定策略的副作用变成新漏洞 |
| **C5** | **校验清单可被裁剪** | `proloader.c:213-239` 只要求"清单非空且每行匹配"，不要求必须包含 `Image` 与 `initramfs.img` | 攻击者/误操作只要在 `SHA256SUMS` 里留一行无关文件，`checked=1` 即通过，随后启动的是未经校验的内核 |
| **C6** | **`/data` 容量 1 GiB 承载全部可变状态** | `40-image.sh:16` `DATA_MIB=1024`；StBoot 把 `/etc /var /home /root` 全量播种进去 | `var/lib/dpkg` 约 150 MB 起，加应用、日志、podman 存储很快写满；写满后 prosD/日志/papp 全部失败，且无任何空间告警 |

### H 级 · 高危

| # | 缺陷 | 证据 | 后果 |
|---|---|---|---|
| H1 | `/var/lib/dpkg` 被跨槽共享 | `stboot.c:399` `bind_over("var")` | A/B 回滚后，旧系统的 dpkg 数据库已被新系统写入 → 包状态与磁盘文件不一致，`apt` 直接报错或误删 |
| H2 | 每次启动重写 `/etc/shadow`，非原子 | `stboot.c:248` `write_file(shadow, ...)`，`write_file` 是 `O_TRUNC` 直写 | 掉电在写入中途 → shadow 被截断 → 无法登录（包括 root）。锁定态每次启动都写，风险累积 |
| H3 | 引导日志无持久化 | `util.c:14` 只有 `PROPEROS_LOG` 环境变量才写文件，initramfs 里未设置；`CONFIG_PSTORE_RAM=y` 但 cmdline 无 `ramoops.mem_address` | 黑屏/卡死后没有任何现场，只能靠猜。与"移动设备不能接串口"直接冲突 |
| H4 | `bootctl sync` 部分失败仍标 good | `bootctl.c` `cmd_sync`：逐个复制，`ok>0` 就 `b_good=1`、`b_tries=0` | 只复制成功 `Image`、`initramfs` 失败 → 半残槽被标为可启动，且 tries 从 0 开始，要再失败 3 次才回滚 |
| H5 | `sync` 无空间预检 | 同上，`copy_file` 失败只计 `fail` | ESP 256 MiB，两套 `Image`(50 MB) + initramfs 后余量约 140 MB；Image 一旦增大就静默半途失败 |
| H6 | `ensure_esp` 用目录存在判断挂载状态 | `bootctl.c:24` `if (dir_exists(ESP "/proloader")) return 0;` | ESP 未挂载但根分区残留该目录时，读写落在根分区上的假目录，命令"成功"但状态丢失 |
| H7 | ESP 在整条引导期间保持 rw | `proloader.c:424` 挂载标志 `0` | 用户态可写 ESP = C3 的放大器；也让 Secure Boot 之外的篡改更简单 |
| H8 | 回滚后 `/data` 无版本协商 | 全仓库无 `data_schema`/`schema_ver` | 新系统升过 `prosd` 配置或 `ppkg` 数据库后回滚，旧系统读新格式 → 解析失败或数据损坏 |
| H9 | **安装器只填 A 槽，B 槽从未被填充** | `install.sh:388-395` 只复制到 `slots/a`，`slots/b` 仅 `mkdir -p` | A/B 冗余实际不存在：A 一旦校验失败或超过 tries，备槽没有内核 → `emergency` → 叠加 C2 变成无法自救的重启循环 |

### M 级 · 中危

| # | 缺陷 | 证据 | 后果 |
|---|---|---|---|
| M1 | 校验清单路径可穿越，槽名未校验 | `proloader.c:220-221` 直接拼接 `name`；`properos.slot` 未限定 `a|b` | `name=../../etc/passwd` 可让校验读 ESP 外文件；`properos.slot=../../x` 会污染 slotstate 键名 |
| M2 | `wait_block_devices` 判据过宽 | `proloader.c:142-162`：任意非 loop/ram 块设备即返回 | eMMC 初始化慢于 10 s，或先出现的是无关 U 盘 → `resolve_esp` 失败进 emergency |
| M3 | `bind_over` 的"递归标记"语义错误 | `stboot.c:151` `mount(NULL, dst, NULL, MS_BIND|MS_REC, NULL)` 是对自身再做一次 bind | 不会把子树设为 private，子挂载仍可能泄漏；正确做法是 `MS_REC|MS_PRIVATE` |
| M4 | switch_root 前无 `sync` | `stboot.c:294-313` | `slotstate` 的 tries 计数可能仍在页缓存，掉电后丢失 → 回滚计数不准 |
| M5 | `/data` 掉电后无 fsck | `stboot.c:66` 直接 `mount -o rw` | ext4 journal 自动 replay 能覆盖多数情况，但元数据损坏时会带病挂载，后续越写越坏 |
| M6 | 无"健康确认"延迟，也无 watchdog | 无硬件看门狗；确认逻辑不存在（C1） | 内核起来但桌面崩溃、systemd 卡在半路，都不会触发回滚 |
| M7 | tmpfs `/data` 时 firstboot 每次执行 | `stboot.c:441` 标记写在 tmpfs；`firstboot` 末尾删除 | 每次启动都 `chown -R /data/home`、`ssh-keygen -A`、`systemctl enable podman.socket`，启动变慢且可能重置配置 |
| M8 | `resolve_data` 兜底固定 `/dev/vda3` | `stboot.c:55-58` | 多盘设备可能把 U 盘当 `/data`，用户数据落到错误介质 |
| M9 | Recovery 菜单项无效 | `40-image.sh:63-67`：带 `initrd` 又传 `init=/bin/bash`；ProLoader 不读 `init=` | 用户选"Recovery shell"仍走完整引导；系统坏了就进 emergency（再叠加 C2 死循环） |
| M10 | cmdline 的 `root=` 与 ProLoader 探测口径不一致 | `40-image.sh:50` 写 `root=PARTUUID`，`proloader.c` 只认 `properos.system` / PARTNAME | 两个来源可能指向不同分区，排查时产生假象 |

### L 级 · 低危/优化

| # | 项 | 说明 |
|---|---|---|
| L1 | 校验耗时 | 纯 C SHA-256 校验 Image(50 MB)+initramfs，ARM64 约 0.3–0.6 s；可双线程并行，收益有限，暂不做 |
| L2 | 引导无进度 | 只有文字 splash；可加 framebuffer 进度条（已有 gfx 能力，但 initramfs 未链接） |
| L3 | 无 `proloader repair` | 缺"重建槽状态/补 SHA256SUMS"的一键修复 |
| L4 | 引导时长无度量 | 无 `boot.time` 记录，无法定位"越来越慢" |

---

## 3. 核心设计一：启动确认状态机（修 C1、C2、M4、M6）

### 3.1 语义纠正

`tries` 不是"启动失败次数"，而是**"尚未被用户态确认的启动次数"**。确认动作从 `firstboot`（一次性）移到**健康确认服务**（每次启动）。

### 3.2 slotstate 新字段

```text
active=a
pending_slot=a
pending_epoch=1765238400     # 本次引导开始时间
a_tries=1                    # 未确认计数
b_tries=0
a_good=1
b_good=0
a_confirmed_epoch=1765235000
b_confirmed_epoch=0
rescue_count=0               # 连续进入 emergency 的次数
last_rescue_epoch=0
data_schema=3                # /data 布局版本，供回滚协商
```

### 3.3 三个确认来源（任一满足即确认）

| 来源 | 条件 | 目的 |
|---|---|---|
| A. properd 健康检查 | `properd` 自己 + `properos-shell` 或 `multi-user.target` 就绪，且**持续存活 30 s 无重启** | 主路径 |
| B. 定时兜底 | `bootconfirm.timer` 在启动后 90 s 执行一次，且只在 `/run/properos/health` 由 `properd` 写入 `ok` 时确认 | 防"shell 崩了但系统其实是好的"误回滚；但**不能只看 PID 1 活着**，否则 systemd 正常而桌面崩溃的坏系统会被标成 good |
| C. 手动 | `properos-bootctl confirm` | 调试与恢复 |

三者都调用同一个 `cmd_confirm()`：把 `pending_slot` 的 `tries` 清零、`good=1`、写 `confirmed_epoch`、`rescue_count=0`。

**confirm 自身失败的处理**（否则 ESP 只读/挂载失败会让 tries 永不清零，重新触发 C1）：

1. `cmd_confirm()` 失败时重试 3 次（间隔 10 s）。
2. 仍失败 → 写 `/data/.pending-confirm`（内容为 slot + epoch），系统继续运行。
3. 下次启动时 StBoot 发现该文件 → 用 `PROPEROS_ESP` 自行挂载 ESP（ProLoader 在 exec 前已 umount）→ 补写 slotstate 的 `tries=0` → 删除标记 → umount。
4. 依然失败 → 记 `degraded=slotstate`，`prosd` 在设置页显示"启动确认不可用"，此时 A/B 退化为"只校验不回滚"，避免误判。

> 依赖确认：`/etc/fstab` 已含 `LABEL=PROPEROS /boot/efi vfat rw`（`20-rootfs.sh:209`），所以 bootctl 能挂 ESP；`bootconfirm.service` 必须 `After=local-fs.target` 且 `RequiresMountsFor=/boot/efi`。

> 关键点：确认必须在**系统真正可用之后**，而不是 systemd 刚起来。用"服务存活 30 s"同时挡住"起来就崩"和"起来就卡"。

### 3.4 rescue 状态机（修 C2）

```text
emergency(why):
  rescue_count++
  rescue_count <= 2  → 写 boot.log → 3 s 后 reboot（快速重试，覆盖瞬时故障）
  rescue_count >= 3  → 不再 reboot
        ├─ ESP 存在 /recovery/initramfs.img → 优先 kexec（依赖 busybox kexec applet + CONFIG_KEXEC，不可用则降级）；否则用 GRUB 的一次性变量 chainload；两者都不可用则落到下面的 TUI
        └─ 否则停在 initramfs 的 recovery shell，并：
             · 打开 USB gadget 串口（g_serial）/ 以太网
             · 提供 TUI：重试（并清零 rescue_count）/ 回滚到另一槽 / 恢复出厂 / 导出日志到 ESP
             · "重试"必须同时把 rescue_count 归零，否则用户修好系统后重启仍会掉回 TUI
```

同时把 `select(STDIN, 10s)` 换成：**检测 `/dev/console` 是否可读**（`isatty` + 有输入源），无输入源立即走状态机，不再空等 10 秒。

### 3.5 回滚决策表

| 条件 | 动作 |
|---|---|
| `tries >= max_tries` 且备槽 `good=1` 且 `tries < max` | 回滚，`active=备槽` |
| `tries >= max_tries` 且备槽不可用 | `emergency("no usable slot")`，进 rescue 状态机 |
| 校验失败（非 max_tries） | **立即回滚**，不消耗 tries（`verify=1` 下校验失败说明该槽数据已坏，等 3 次没有意义） |
| 回滚发生 | 写 `last_rollback={from,to,why,epoch}`，用户态首启弹出提示 |

---

## 4. 核心设计二：校验信任链（修 C3、C5、M1、H7）

### 4.1 分级，并把话说清楚

| 级别 | 机制 | 防什么 | 不防什么 | 成本 |
|---|---|---|---|---|
| **L0（当前）** | SHA-256 清单 | 存储位翻转、传输截断 | **本地篡改** | 已有 |
| **L1（本方案落地）** | `SHA256SUMS.sig`（Ed25519，公钥编译进 ProLoader） | 改内核但无签名私钥 | 改 initramfs 本身（无 Secure Boot 时） | 引入 ~600 行 Ed25519（TweetNaCl/monocypher，公有领域） |
| **L2（二期）** | dm-verity + 签名的 root hash | 系统分区逐块校验 | 同上 | 构建期生成 hash tree；内核 `CONFIG_DM_VERITY=y` 已就绪 |
| **L3（信任根）** | UEFI Secure Boot + MOK | 替换 initramfs/内核镜像本身 | — | 仓库已有 `tools/mok-enroll.sh`，需签名流程闭环 |

**文档与 UI 必须同步改口径**：没有 L3 时，L0/L1 只能写"完整性校验"，不能写"防篡改"。这是 C3 的一部分——把安全假象从宣传层拿掉。

### 4.1.1 dm-verity 评估（M3-③，本期只评估不落地）

结论：**暂不引入，保留为 L2**。依据：

1. **内核条件已满足**：`CONFIG_DM_VERITY=y` 已编入 25.0.0 内核；缺的是用户态组装与构建期产出。
2. **收益边界有限**：dm-verity 保证"rootfs 块设备内容 = 构建期签名的哈希树"，能挡住改系统分区文件；但**挡不住替换 initramfs**（验签代码与哈希树根都在 initramfs/ESP 上）。没有 L3（Secure Boot/MOK）时，它并不闭合信任链，只是把篡改成本从"改一个文件"提高到"整分区重建"。
3. **改造成本**：构建期需为 6 GiB 系统分区生成 hash tree（`veritysetup format`）并额外占用 ESP 数百 MB 存树；StBoot 前必须由 initramfs 用 `veritysetup open` 组装 dm 设备，再挂载 `/sysroot`；A/B 每槽各需一套树与根哈希，ESP 容量与镜像体积都要重算。
4. **兼容性风险**：存量设备无法原地启用（需要重装并重签），且与当前"系统分区只读 + overlay"的写入模型叠加后，任何系统分区修复流程都会让哈希树失效，必须同步重建。

因此 M3 只落地 L1（Ed25519 验签），L2 在引入 Secure Boot/MOK 后一并设计，避免做出"看起来防篡改、实际仍可绕过"的中间态。

### 4.2 校验规则收紧（修 C5、M1）

1. **强制必需项**：清单必须包含 `Image` 与 `initramfs.img`，缺一即校验失败。
2. **路径白名单**：`name` 只允许 `[A-Za-z0-9._/-]`，拒绝以 `/` 开头、含 `..`、含空段。
3. **槽名白名单**：`properos.slot` 只接受 `a`/`b`，否则忽略并告警（不让它污染 slotstate 键名）。
4. **清单自检**：`SHA256SUMS` 行数上限 64，单行 512 字节；超出即失败。

### 4.3 ESP 挂载策略（修 H7）

```text
ProLoader：
  1. mount ESP ro  → 校验（只读，安全）
  2. 需要写 slotstate 时 remount rw → 写 → 同步 → remount ro
  3. exec StBoot 前 umount ESP（用户态由 bootctl 需要时再挂）
```

失败兜底：remount rw 失败不影响启动，只记 `degraded=slotstate`（tries 不累加，避免误判）。

---

## 5. 核心设计三：/data 布局重构（修 C6、H1、H8、M7）

现状一刀切 `bind_over(etc|var|home|root)` 把"必须跨槽共享"和"必须按槽隔离"混在一起。按用途分类：

| 路径 | 新策略 | 理由 |
|---|---|---|
| `/etc` | **overlayfs**：lower=`/sysroot/etc`(ro)，upper=`/data/overlay/<slot>/etc` | 升级后新文件可见（bind 做不到）；**upper 必须按槽隔离**，否则回滚后旧系统会读到新系统改过的 `/etc`，A/B 语义被破坏 |
| `/etc/machine-id` `hostname` `passwd` `shadow` `group` `localtime` | 直接 bind 自 `/data/identity/`，且 overlay 之后覆盖 | 必须跨槽一致；不能进 overlay（否则回滚时白化丢失） |
| `/var/lib/dpkg` `/var/lib/apt/extended_states` `/var/lib/apt/lists` | bind 自 `/data/slots/<slot>/` | **与系统文件强绑定，绝不能跨槽共享**（H1） |
| `/var/lib/{prosd,ppkg,papp,properos}` | bind 自 `/data/lib/` | 跨槽共享，属于用户态数据 |
| `/var/log` | bind 自 `/data/log` | 跨槽共享，便于回滚后仍能看历史 |
| `/var/cache` `/var/tmp` | tmpfs | 可重建，省 /data |
| `/home` `/root` | bind 自 `/data/` | 用户数据 |
| `/opt/properos/apps` | bind 自 `/data/apps` | 应用 |

配套：

- **identity 首启初始化**：`/data/identity/` 为空时，从系统只读副本复制 `machine-id`（若已有则保留）、`hostname`、`passwd`、`shadow`、`group`、`localtime`，权限逐一还原（shadow/group 0600、0640）。复制失败则**不启用 overlay**，退回"系统只读 /etc + tmpfs upper"，并提示"配置不会保存"。
- `CONFIG_OVERLAY_FS=y` 已确认，无需改内核。
- `/data/schema` 存 `data_schema=N`；ProLoader 读到 `schema > 当前槽支持版本` 时，**不直接回滚**，而是带 `properos.safe=1` 启动（只读 + 最小服务），让用户选择"继续/恢复出厂"，而不是让旧系统去解析新格式（H8）。
- `/data` 空间水位：`< 256 MB` 时 `prosd` 拒绝写日志以外的数据并告警；`< 64 MB` 时只保留系统关键写入。

> 容量建议：`DATA_MIB` 从 1024 提到 **4096**（移动端 1 GiB 放不下 dpkg + 应用 + 日志 + 容器存储）。若产品定死 1 GiB，则必须在首次启动时裁剪 `apt lists`、把 podman 存储移到外部或禁用。

---

## 6. 核心设计四：可观测性（修 H3、L3、L4）

1. **引导日志落 ESP**：`/proloder/boot.log`（追加写，64 KiB 后轮转 `boot.log.1`）。
   - ProLoader 在 `setup_pseudo_fs()` 后打开该文件，**双写**（文件 + console）：不能简单 `dup2`，否则串口/屏幕上的引导信息消失，现场调试反而更难。`plog` 增加第二输出目标即可。
   - 记录：时间、槽、tries、每个阶段的 `t0/t1`、校验结果、报错原因。
   - 用户态 `proloader status --log` 直接读出来；售后只要拿到 ESP 就能定位。
   - ESP 剩余 < 2 MB 时停止写日志并记 `log=truncated`，不能因为日志把 ESP 写满导致 slotstate 写不进去。
2. **ramoops 只作为增强**：`CONFIG_PSTORE_RAM=y` 已开，但 ARM64 通用镜像无法可靠固定 `mem_address`；不把 pstore 当主方案，避免"配置了却收不到"的假象。
3. **`proloader repair`**（L3）：重算 `SHA256SUMS`、重建 slotstate、清 rescue_count。
4. **引导耗时**（L4）：每个阶段写 `elapsed_ms`，`boot.status` 汇总；超过基线 2 倍时 `prosd` 告警。

---

## 7. 核心设计五：StBoot 加固（修 C4、H2、M3、M5、M9）

| 项 | 改法 |
|---|---|
| shadow 备份（C4） | 移到 `/data/identity/.root-shadow.bak`，`0600 root:root`；`write_file_mode()` 新增 mode 参数，不再固定 0644 |
| shadow 重写（H2） | 先读比较——已是 `root:!…` 就跳过写入；需要写时用 `write_file_atomic()`；写前 `stat` 校验原文件行数，异常则放弃并告警 |
| 锁定策略生效性 | `securetty` 在 Debian 13 的 PAM 栈里默认不生效，**真正的屏障是 shadow 的 `!`**；文档删掉对 securetty 的安全承诺，或显式启用 `pam_securetty` |
| bind 语义（M3） | `bind_over` 末尾改为 `mount(NULL, dst, NULL, MS_REC|MS_PRIVATE, NULL)` |
| /data 检查（M5） | 只读挂载探测 → `e2fsck -p`（initramfs 需带 e2fsprogs 的 fsck.ext4，或改由 `prosd` 在用户态做只读检查）；至少给 ext4 加 `errors=remount-ro` |
| switch_root 前（M4） | `sync(); sync();` 再 `switch_root`，保证 tries 落盘 |
| Recovery（M9） | 新增 `properos.recovery=1` 内核参数；ProLoader 识别后直接执行 initramfs 内的恢复 TUI，不进入正常引导 |
| `/data` 识别（M8） | 只认 `PARTNAME=properos-data` 或 `/dev/disk/by-label/properos-data` 或 `proloader.conf` 里的 `data_partuuid`；**删除按 `/dev/vda3` 的兜底** |
| tmpfs /data（M7） | tmpfs 时设置 `PROPEROS_EPHEMERAL=1`，firstboot 检查该变量，跳过 `chown -R` 等重操作，只做最小初始化 |

---

## 8. 新链路时序（目标态）

```text
GRUB（menuentry 只保留：正常 / 详细日志 / 恢复模式）
  └─ Image + initramfs → /init = ProLoader
       ├─ [t0] pseudo fs + 日志重定向到 ESP:/proloader/boot.log
       ├─ [t1] 等目标分区（按 PARTNAME，最长 30 s）→ 不是"任意块设备"
       ├─ [t2] mount ESP ro
       ├─ [t3] 校验：清单必需项 + 路径白名单 + Ed25519 验签
       │        失败 → 立即回滚（不消耗 tries）→ 备槽；备槽也坏 → rescue
       ├─ [t4] 选槽：tries>=max → 回滚
       ├─ [t5] remount ESP rw → pending_slot/tries++ → sync → remount ro → umount
       ├─ [t6] mount 系统分区 ro
       └─ execv(stboot)
            ├─ /data：PARTNAME/by-label，失败 → tmpfs + EPHEMERAL 标记
            ├─ overlayfs 组装 /etc；按槽隔离 dpkg；绑定 /home /root /apps
            ├─ 锁定策略（仅状态变化时原子改写 shadow）
            ├─ 写 boot.status（含 elapsed_ms）
            ├─ sync
            └─ switch_root → systemd
                 └─ multi-user.target + 30 s 存活 → bootctl confirm（清零 tries）
```

---

## 9. 实施阶段

| 阶段 | 内容 | 工期 | 验收 |
|---|---|---|---|
| **M1 止血**（必须先做） | ① `mark-good` 移出 firstboot，新增 `bootconfirm`（服务+定时器）；② emergency 加 rescue_count 与恢复入口；③ 校验清单强制 Image+initramfs + 路径白名单；④ shadow 备份 0600 + 状态不变不写；⑤ switch_root 前 sync | 3–4 天 | 连续 10 次正常重启后 `a_tries` 始终为 0；人为破坏 Image 后 3 次内回滚且不再循环重启 |
| **M2 结构** | ① overlayfs /etc；② dpkg 按槽隔离；③ /data schema 版本与安全模式；④ ESP 日志 + `repair`；⑤ bootctl sync 原子化 + 空间预检 + 全槽校验后才标 good | 1.5 周 | 回滚到旧槽后 `apt` 正常；升级新增的 `/etc` 文件在旧系统可见；sync 中断后目标槽 `good=0` |
| **M3 安全** | ① Ed25519 验签；② ESP ro/rw 切换；③ dm-verity 评估；④ 文档口径整改（去掉"防篡改"表述） | 1–2 周 | 换掉 Image 未换签名 → 校验失败并回滚；`strings` 检查文档无过度承诺 |
| **M4 体验** | ① Recovery TUI（重试/回滚/恢复出厂/导出日志）；② 引导进度；③ 引导耗时报文 | 1 周 | 无键盘设备可进入恢复界面并完成回滚 |

---

## 10. 验收用例

| 用例 | 断言 |
|---|---|
| 连续正常重启 10 次 | `a_tries` 每次都被 confirm 清零，永不触发回滚（**当前实现第 4 次就会回滚**） |
| 把 Image 改一个字节 | `verify` 失败 → 立即切备槽，不等 3 次；`last_rollback.why=checksum` |
| 两个槽的 Image 都破坏 | `rescue_count` 递增到 3 后停住，进恢复 TUI，**不再重启** |
| `SHA256SUMS` 只留一行无关文件 | 校验失败（缺 `Image`/`initramfs.img`） |
| `SHA256SUMS` 里写 `../../etc/passwd` | 校验失败（路径白名单），不读取 ESP 外文件 |
| `properos.slot=../../x` | 忽略并告警，`slotstate` 无污染键 |
| 断掉 /data 分区 | 进 EPHEMERAL 模式，firstboot 只做最小初始化；重启后不重复 `chown -R` |
| 写 shadow 时掉电（截断文件） | 下次启动检测到行数异常 → 放弃改写 + 告警，仍可登录 |
| 普通用户读 `/etc/.properos-root-shadow` | 权限拒绝（0600） |
| `bootctl sync` 复制到一半拔电 | 目标槽 `good=0`，ProLoader 拒绝切入 |
| ESP 未挂载但 `/boot/efi/proloader` 目录存在 | `ensure_esp` 通过 mountinfo 识别未挂载并真正挂载 |
| 回滚到旧槽后执行 `apt install` | 不报 dpkg 状态错误（dpkg 按槽隔离） |
| `/data` 剩余 50 MB | 写入被拒并告警，不产生截断文件 |
| 拔掉 ESP 后取 `boot.log` | 能看到完整引导阶段与失败原因 |
| **全新安装后立即断电重启 3 次** | B 槽可启动（安装时已填充），不会因 A 槽未确认而进 emergency |
| 人为把 `/boot/efi` 挂载点变成不可写 | confirm 重试后写 `/data/.pending-confirm`，下次启动由 StBoot 补齐，tries 不累加 |
| systemd 正常但 `properos-shell` 反复崩溃 | `properd` 的 health 为 degraded，**不 confirm**，3 次后回滚 |

---

## 11. 改动清单

| 文件 | 改动 |
|---|---|
| `src/proloader/proloader.c` | 槽名白名单；清单必需项 + 路径校验；ESP ro/rw 切换；`pending_slot`；rescue 状态机；日志重定向；`properos.recovery=1`；删除 `/dev/vdX3` 兜底 |
| `src/stboot/stboot.c` | overlayfs 组装；dpkg 按槽隔离；shadow 原子写 + 0600 + 状态比较；`MS_PRIVATE`；`sync`；EPHEMERAL；data schema 协商 |
| `src/bootctl/bootctl.c` | 新增 `confirm`；`sync` 原子化 + 空间预检 + 全槽校验；`ensure_esp` 改 mountinfo 判断；`repair` |
| `overlay/usr/lib/properos/firstboot` | **删除 `mark-good`**（只保留一次性初始化）；加 EPHEMERAL 判断 |
| `overlay/usr/lib/systemd/system/` | 新增 `properos-bootconfirm.service` + `.timer` |
| `src/common/util.c` | 新增 `write_file_mode()`；`mount_ensure` 支持 remount |
| `src/common/` | 新增 `ed25519.c`（M3） |
| `build/arch/arm64/30-initramfs.sh` | 打包 `boot.log` 支持所需工具；M5 时加入 `fsck.ext4` |
| `build/arch/arm64/40-image.sh` | Recovery 条目改 `properos.recovery=1`；去掉失效的 `init=/bin/bash`；`DATA_MIB` 提到 4096 |
| `installer/install.sh` | **同时填充 `slots/b`（当前只填 a）**；Recovery 条目改参；生成 `data_partuuid` 写入 proloader.conf |
| `docs/05-移动端架构实现.md` | 按新状态机与"完整性≠防篡改"口径重写 |

---

## 12. 残余风险

| # | 风险 | 影响 | 缓解 | 计划 |
|---|---|---|---|---|
| R1 | 无 Secure Boot/MOK 时，攻击者可替换 initramfs 本身 | L1 验签被整体绕过 | 文档明确边界；MOK 流程闭环 | M3 |
| R2 | overlayfs 的 upper 在 `/data`，`/data` 损坏会导致 `/etc` 不可用 | 系统起不来 | upper 缺失时降级为 lower 只读 + tmpfs upper（内存中运行，提示"配置未持久化"） | M2 |
| R3 | 无硬件看门狗（`CONFIG_WATCHDOG=y` 但未接具体设备） | 内核卡死不重启，A/B 无从触发 | 用户态 softdog；或由 `prosd` 喂 `/dev/watchdog` | M4 |
| R4 | Ed25519 引入新代码面 | 验签实现漏洞 | 用成熟公有领域实现 + 测试向量 + 仅做验签不做签名 | M3 |
| R5 | `/data` 扩容需要改分区表 | 存量设备无法原地扩容 | 保留 1 GiB 时按 §5 裁剪；新镜像默认 4 GiB | M2 |

> 结论：在当前代码上，**C1 使 A/B 机制在正常使用中必然误判并最终锁死设备，H9 让"回滚"从一开始就无处可去**，这是必须先修的；C2 让设备进入无法自救的重启循环；C3/C5 让校验在安全语义上不成立。三处修完，A/B 才真正可用，其余优化才有意义。

---

## 13. 多卷组与分区感知启动（v2.1 新增 · macOS 式启动菜单）

### 13.1 目标

在现有"单 ESP + 单系统卷 + 单数据卷"基础上，支持**多个卷组（Volume Group）**，每个卷组 = 一个系统卷 + 配对的数据卷 + 槽状态。ProLoader/StBoot 在启动时枚举所有卷组，呈现选择界面（类似 macOS Option 启动管理器），而不是只认一个固定分区。

### 13.2 卷组元数据 `volume.conf`

放在每个**系统卷**的 `/etc/properos/volume.conf`（或 ESP 的 `/slots/<slot>/volume.conf`，二选一，建议系统卷内，避免 ESP 容量压力）：

```ini
volume_uuid=<UUID>
role=system                 # system | data | recovery
pair_data_uuid=<UUID>       # 配对数据卷
esp_uuid=<UUID>             # 该卷组使用的 ESP
slot=a                      # 当前槽（若系统卷内按槽分目录）
kernel=/boot/Image
initrd=/boot/initramfs.img
bootloader=/EFI/properos/stboot.efi
version=25.0.0
arch=arm64
schema=3
```

数据卷的 `/etc/properos/volume.conf`：

```ini
volume_uuid=<UUID>
role=data
pair_system_uuid=<UUID>
schema=3
```

### 13.3 ProLoader 扫描逻辑

```text
enumerate_volumes():
  遍历 /sys/class/block，收集所有 PARTNAME=properos-system 的分区
  对每个候选：
    mount ro → 读取 /etc/properos/volume.conf
    role=system → 加入候选列表
    role=data → 记录配对关系，不加入启动菜单
  若 volume.conf 缺失 → 按旧行为（PARTNAME 单卷）兜底
  返回候选数组（含卷组 UUID、配对数据卷、槽状态路径）
```

### 13.4 启动菜单

- **默认卷组**：ESP 上 `/proloader/bootorder.conf` 记录 `default_volume=<UUID>`；`bootctl set-default <uuid>` 写入。
- **超时**：默认 5 s 后启动默认卷组；用户按键（`console_interactive()` 判断）进入菜单。
- **菜单项**：每个 `role=system` 卷组一项，显示 `version / arch / volume_uuid 短码`；`role=recovery` 单独分组。
- **实现位置**：initramfs 版 ProLoader 做文本菜单（改动最小）；若要做 UEFI 图形菜单，需另一个 UEFI 阶段 ProLoader，职责划分见 §13.5。

### 13.5 两级 ProLoader 职责划分（需决策）

| 阶段 | 职责 | 现状 |
|---|---|---|
| **UEFI ProLoader**（若有） | 扫描 ESP/卷组、显示图形菜单、chainload 选中卷的 GRUB/StBoot | README 提到 ProLoader/GRUB EFI，需确认是否存在独立 UEFI 应用 |
| **initramfs ProLoader**（现有 `proloader.c`） | A/B 槽校验、回滚、挂载系统卷、移交 StBoot | 已实现，需扩展为"接收选中卷组"而非"自己找唯一系统卷" |

若只有 initramfs ProLoader，则菜单是内核启动后的文本菜单，不是固件菜单——这与 macOS 的 boot.efi 模型不同，但功能上等价。

### 13.6 与现有 `proloader.conf` 的关系

- `proloader.conf` 保留为**全局配置**（`max_tries`、`verify`、`require_sig`、`esp_partuuid`）。
- 卷组级配置移到 `volume.conf`；`data_partuuid` 从 `proloader.conf` 移到 `volume.conf`，`proloader.conf` 里的旧字段作为兼容回退。

---

## 14. 卷组元数据与系统/数据卷区分（v2.1 新增）

### 14.1 区分机制汇总

| 层面 | 系统卷 | 数据卷 | 依据 |
|---|---|---|---|
| PARTNAME | `properos-system` | `properos-data` | 现有 `resolve_system()` / `resolve_data()` |
| `volume.conf` | `role=system` | `role=data` | 新增，显式声明 |
| GPT 类型 GUID | 可选自定义 | 可选自定义 | 辅助校验，防误标 |
| 卷组绑定 | `pair_data_uuid` | `pair_system_uuid` | 新增，持久化配对 |

### 14.2 ProLoader/StBoot 的 role 过滤

- **ProLoader**：只把 `role=system` / `role=recovery` 的卷放进启动菜单；`role=data` 仅记录配对关系，不引导。
- **StBoot**：`resolve_data()` 优先用 `PROPEROS_DATA`（由 ProLoader 从选中卷组的 `pair_data_uuid` 解析），其次 `PARTNAME=properos-data`，最后 `/dev/disk/by-label/properos-data`；**删除 `/dev/vda3` 兜底**（已在 M8 处置）。
- **bootctl**：`bootctl list` 输出 role；`bootctl set-default` 只接受 `role=system`；`bootctl bless <volume>` 校验 role 后写入 `bootorder.conf`。

### 14.3 数据卷不可引导的硬约束

- `role=data` 卷即使含有 `Image`/`initramfs.img`，ProLoader 也不将其列入启动菜单（防止误操作把数据卷当系统卷启动）。
- 安装器在格式化前必须通过 `bootctl` 查询目标卷 role，拒绝格式化 `role=system` 时误删配对数据卷（见 §15）。

---

## 15. 安全重装与数据抹除流程（v2.1 新增）

### 15.1 重装系统（保留数据卷）

```text
1. 安装器调用 bootctl list → 列出 role=system 候选
2. 用户选中目标系统卷 → bootctl 返回其 pair_data_uuid
3. 安装器标记配对数据卷为"保留"，禁止格式化
4. 格式化目标系统卷 → 写入新系统文件 + 新 volume.conf
   （保留 volume_uuid、pair_data_uuid、schema）
5. 更新 ESP 上的 StBoot/GRUB（如需），不触碰数据卷
6. 重启 → ProLoader 扫描到新系统卷 → StBoot 用原数据卷 UUID 挂载
```

### 15.2 抹除用户数据（保留系统）

```text
1. 用户选择"抹除数据" → 安装器列出 role=data 卷
2. 确认后格式化数据卷 → 重建文件系统
3. 写入新的空 volume.conf（保留 volume_uuid、pair_system_uuid、schema）
4. 系统卷与引导链不动 → 重启后系统正常启动，数据卷为空
```

### 15.3 安装器强制校验（防误格式化）

- 格式化前必须读取目标卷 `volume.conf` 并确认 `role`：
  - `role=system` → 允许格式化，但必须保留 `pair_data_uuid` 指向的数据卷。
  - `role=data` → 只在用户明确选择"抹除数据"时格式化。
  - `volume.conf` 缺失或 role 未知 → **拒绝自动操作**，要求用户手动确认。
- 安装器不得自己解析分区号猜 role，必须走 `bootctl` 查询接口。

### 15.4 抹除时的元数据清理

- 数据卷 `volume.conf` 里若含敏感信息（卷名、用户信息），抹除时重置为空标记（保留 UUID 与配对关系）。
- 系统卷 `volume.conf` 在重装时保留 `volume_uuid` 与 `pair_data_uuid`，避免配对关系丢失。

### 15.5 与 A/B 槽、schema 的交互

- 重装只影响目标系统卷的槽（默认 A 槽）；B 槽按现有 `bootctl sync` 流程重新填充（修 H9）。
- `/data/schema` 在重装时若高于新系统支持版本，ProLoader 走 `properos.safe=1` 安全模式（§5），不直接回滚。
- 抹除数据卷后 `schema` 重置为当前版本，避免旧系统误判。

---

## 16. 实施阶段与验收用例补充（v2.1）

### 16.1 新增阶段

| 阶段 | 内容 | 工期 | 验收 |
|---|---|---|---|
| **M5 多卷组** | ① `volume.conf` 格式与读写；② `enumerate_volumes()`；③ 文本启动菜单 + `bootorder.conf`；④ `bootctl list/set-default/bless` | 1.5 周 | QEMU 构造两个卷组，菜单可选、默认卷生效、`role=data` 不出现在菜单 |
| **M6 安全重装** | ① 安装器走 `bootctl` 查询 role；② 重装保留配对数据卷；③ 抹除数据重置标记；④ 强制 role 校验 | 1 周 | 重装后数据卷内容完好；抹除后系统正常启动；role 缺失时安装器拒绝格式化 |

### 16.2 新增验收用例

| 用例 | 断言 |
|---|---|
| 两个系统卷 + 各自数据卷 | ProLoader 菜单列出两个系统卷；选任一卷启动后 StBoot 挂载其配对数据卷 |
| `role=data` 卷含 Image | 不出现在启动菜单；`bootctl list` 标为 data |
| 重装系统卷 A | 配对数据卷内容不变；`volume.conf` 的 `pair_data_uuid` 保留 |
| 抹除数据卷 | 系统卷与引导链不变；重启正常；数据卷为空且 `volume.conf` 保留配对 |
| 安装器遇到 `volume.conf` 缺失 | 拒绝自动格式化，要求手动确认 |
| `bootctl set-default` 指向 `role=data` | 拒绝并报错 |
| 删除 `/dev/vda3` 兜底后多盘环境 | 数据卷仍按 PARTNAME/by-label 正确识别（M8 回归） |

---

> **v2.1 结论**：原 v2.0 的 29 个缺陷处置不变；新增的第 13–16 节把"多卷组 + 分区感知启动 + 系统/数据区分 + 安全重装/抹除"落到 `volume.conf`、`enumerate_volumes()`、`bootorder.conf`、`bootctl` 扩展和安装器 role 校验上。核心约束是：**role 显式声明、安装器强制走 bootctl 查询、数据卷永不进启动菜单、重装保留配对关系**。这样 macOS 式分区启动与安全重装/抹除可以共用同一套元数据，且不破坏原有 A/B 槽与校验信任链。