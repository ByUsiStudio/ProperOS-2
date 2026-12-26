/* ProperOS 25.0.0 Mobile · properos-bootctl
 * A/B 槽管理：查看状态、切换活动槽、标记启动成功、回滚
 * 开发者：ByUsi Studio · 北啊呢
 */
#define _GNU_SOURCE
#include <strings.h>
#include "../common/properos.h"
#include "../common/sha256.h"
#include "../common/ed25519.h"
#include "../common/volume.h"
#include <sys/statvfs.h>

#define ESP "/boot/efi"
#define STATE_LEGACY ESP "/proloader/slotstate"
#define CONF  ESP "/proloader/proloader.conf"
#define BOOTORDER ESP "/proloader/bootorder.conf"
/* 维护机把私钥放这里后，repair 才能重签；设备出厂镜像里不带该文件 */
#define SIGN_KEY "/etc/properos/boot-signing.key"

static char g_state_path[PATH_MAX_LEN];

static int hex_to_bytes(const char *hex, uint8_t *out, size_t outlen)
{
    if (!hex || strlen(hex) != outlen * 2) return -1;
    for (size_t i = 0; i < outlen; i++) {
        unsigned v = 0;
        for (int j = 0; j < 2; j++) {
            char c = hex[i * 2 + j];
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return -1;
            v = (v << 4) | (unsigned)d;
        }
        out[i] = (uint8_t)v;
    }
    return 0;
}

static void usage(void)
{
    printf("usage: properos-bootctl <command>\n\n");
    printf("  status              show A/B slot state\n");
    printf("  set-active <a|b>    select the slot for the next boot\n");
    printf("  confirm             confirm this boot (clear tries for the pending slot)\n");
    printf("  mark-good           alias of confirm (kept for compatibility)\n");
    printf("  rollback            roll back to the other slot\n");
    printf("  sync                copy the active slot to the other slot (fill B)\n");
    printf("  repair              rebuild SHA256SUMS and reset slot state\n");
    printf("  list                list volume groups with role / uuid / device / default\n");
    printf("  info <volume>       print one volume's metadata (uuid, PARTUUID or device)\n");
    printf("  role <volume>       print one volume's role (system|data|recovery)\n");
    printf("  set-default <vol>   set the default boot volume (role=system only)\n");
    printf("  bless <volume>      validate role and bless volume as default boot volume\n");
}

/* 当前运行系统的卷组 UUID：优先引导链写入的 /run 标记（不受 overlay 遮蔽），
 * 其次启动环境，最后才是 /etc/properos/volume.conf。 */
static int self_volume_uuid(char *out, size_t cap)
{
    out[0] = '\0';
    char *s = read_file("/run/properos/volume_uuid", NULL);
    if (s) {
        char *t = trim(s);
        int ok = volume_uuid_ok(t);
        if (ok) snprintf(out, cap, "%s", t);
        free(s);
        if (ok) return 0;
    }
    const char *env = getenv("PROPEROS_VOLUME");
    if (volume_uuid_ok(env)) { snprintf(out, cap, "%s", env); return 0; }
    kvlist_t vc;
    if (kv_load(&vc, "/etc/properos/volume.conf") == 0) {
        const char *u = kv_get(&vc, "volume_uuid", "");
        int ok = volume_uuid_ok(u);
        if (ok) snprintf(out, cap, "%s", u);
        kv_free(&vc);
        if (ok) return 0;
    }
    return -1;
}

static void resolve_state_path(void)
{
    if (g_state_path[0]) return;
    char uuid[72];
    if (self_volume_uuid(uuid, sizeof(uuid)) == 0)
        volume_state_path(ESP, uuid, g_state_path, sizeof(g_state_path));
    else
        snprintf(g_state_path, sizeof(g_state_path), "%s", STATE_LEGACY);
}

static int state_write(kvlist_t *st)
{
    resolve_state_path();
    char dir[PATH_MAX_LEN];
    snprintf(dir, sizeof(dir), "%s", g_state_path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = '\0'; mkdir_p(dir, 0755); }
    return kv_save(st, g_state_path);
}

static int ensure_esp(void)
{
    /* 必须按 mountinfo 判断（H6）：ESP 未挂载但根分区残留
     * /boot/efi/proloader 目录时，旧实现会读写假目录并「成功」。 */
    if (mountinfo_mounted(ESP)) return 0;
    mkdir_p(ESP, 0755);

    /* udev 已建好链接时优先用 PARTLABEL；没有就静默跳过，
     * 否则 mount 会把 "Can't lookup blockdev" 打到内核日志里，很吓人。 */
    const char *cand[] = {
        "/dev/disk/by-partlabel/properos-esp",
        "/dev/disk/by-label/PROPEROS",
        "/dev/vda1", "/dev/sda1", "/dev/mmcblk0p1",
        "/dev/nvme0n1p1", "/dev/vdb1",
    };
    for (size_t i = 0; i < ARRAY_LEN(cand); i++) {
        if (access(cand[i], F_OK) != 0) continue;
        if (mount(cand[i], ESP, "vfat", 0, "utf8") == 0) return 0;
    }
    return -1;
}

static int slot_name_ok(const char *s)
{
    return s && (!strcmp(s, "a") || !strcmp(s, "b"));
}

static int load(kvlist_t *st, kvlist_t *cfg)
{
    if (ensure_esp() < 0) { err("cannot mount ESP at %s", ESP); return -1; }
    resolve_state_path();
    int loaded = kv_load(st, g_state_path);
    if (loaded < 0 && strcmp(g_state_path, STATE_LEGACY) != 0 &&
        file_exists(STATE_LEGACY)) {
        /* 单卷从 v2.0 升级到 v2.1 时按卷状态文件还没出现：继承旧全局状态 */
        loaded = kv_load(st, STATE_LEGACY);
    }
    if (loaded < 0) {
        memset(st, 0, sizeof(*st));
        kv_set(st, "active", "a");
        kv_set(st, "a_tries", "0");
        kv_set(st, "b_tries", "0");
        kv_set(st, "rescue_count", "0");
    }
    if (!kv_get(st, "rescue_count", NULL)) kv_set(st, "rescue_count", "0");
    if (kv_load(cfg, CONF) < 0) memset(cfg, 0, sizeof(*cfg));
    return 0;
}

static int cmd_status(void)
{
    kvlist_t st, cfg;
    if (load(&st, &cfg) < 0) return 1;

    const char *active = kv_get(&st, "active", "a");
    printf("ProperOS %s - ProLoader slot state\n\n", PROPEROS_VERSION);
    {
        char vuuid[72] = "";
        self_volume_uuid(vuuid, sizeof(vuuid));
        printf("  volume      : %s\n", vuuid[0] ? vuuid : "(legacy)");
        printf("  state file  : %s\n", g_state_path);
    }
    printf("  active slot : %s\n", active);
    printf("  pending     : %s (epoch %s)\n",
           kv_get(&st, "pending_slot", "-"), kv_get(&st, "pending_epoch", "-"));
    printf("  last boot   : %s\n", kv_get(&st, "last_slot", "-"));
    printf("  rescue count: %s\n", kv_get(&st, "rescue_count", "0"));
    printf("  last boot ms: %s\n", kv_get(&st, "last_boot_elapsed_ms", "-"));
    printf("  max tries   : %s\n", kv_get(&cfg, "max_tries", "3"));
    printf("\n  %-4s %-8s %-8s %-8s\n", "slot", "tries", "good", "state");
    for (const char *s = "ab"; *s; s++) {
        char tk[8], gk[8];
        snprintf(tk, sizeof(tk), "%c_tries", *s);
        snprintf(gk, sizeof(gk), "%c_good", *s);
        printf("  %-4c %-8d %-8s %s\n", *s, kv_get_int(&st, tk, 0),
               kv_get(&st, gk, "0"), strcmp(active, (char[]){ *s, 0 }) ? "" : "<- active");
    }
    kv_free(&st); kv_free(&cfg);
    return 0;
}

/* 槽里至少要有内核与校验清单，否则切过去会直接起不来 */
static int slot_bootable(const char *slot)
{
    char p[PATH_MAX_LEN];
    snprintf(p, sizeof(p), ESP "/slots/%s/Image", slot);
    if (!file_exists(p)) return 0;
    snprintf(p, sizeof(p), ESP "/slots/%s/SHA256SUMS", slot);
    return file_exists(p);
}

static int cmd_set(const char *slot)
{
    if (!slot || (strcmp(slot, "a") && strcmp(slot, "b"))) { err("slot must be a or b"); return 1; }
    kvlist_t st, cfg;
    if (load(&st, &cfg) < 0) return 1;
    if (!slot_bootable(slot)) {
        err("slot %s has no kernel yet; run 'properos-bootctl sync' first", slot);
        kv_free(&st); kv_free(&cfg);
        return 1;
    }
    kv_set(&st, "active", slot);
    char key[8];
    snprintf(key, sizeof(key), "%s_tries", slot);
    kv_set(&st, key, "0");
    int rc = state_write(&st);
    printf(rc == 0 ? "active slot switched to %s\n" : "write failed\n", slot);
    kv_free(&st); kv_free(&cfg);
    return rc == 0 ? 0 : 1;
}

/* 确认本次启动：把 pending_slot 的未确认计数清零并标记 good。
 * tries 的语义是「尚未被用户态确认的启动次数」，所以这是每次启动都要做的
 * 动作，不再是 firstboot 的一次性行为（C1）。 */
static int cmd_confirm(void)
{
    kvlist_t st, cfg;
    if (load(&st, &cfg) < 0) return 1;

    const char *pending = kv_get(&st, "pending_slot", NULL);
    const char *active = kv_get(&st, "active", "a");
    const char *slot = (pending && *pending) ? pending : active;
    if (!slot_name_ok(slot)) {
        err("invalid slot '%s' in slotstate", slot);
        kv_free(&st); kv_free(&cfg);
        return 1;
    }

    char key[40], epoch[32];
    snprintf(epoch, sizeof(epoch), "%ld", (long)time(NULL));
    snprintf(key, sizeof(key), "%s_tries", slot);
    kv_set(&st, key, "0");
    snprintf(key, sizeof(key), "%s_good", slot);
    kv_set(&st, key, "1");
    snprintf(key, sizeof(key), "%s_confirmed_epoch", slot);
    kv_set(&st, key, epoch);
    kv_set(&st, "last_good_epoch", epoch);
    kv_set(&st, "rescue_count", "0");

    /* ESP 可能暂时不可写：重试 3 次，仍失败就留给下次引导由 StBoot 补写 */
    int rc = -1;
    for (int i = 0; i < 3; i++) {
        rc = state_write(&st);
        if (rc == 0) break;
        if (i < 2) {
            warn("failed to write slot state (attempt %d/3), retrying", i + 1);
            sleep(10);
        }
    }

    if (rc != 0) {
        char vuuid[72] = "";
        self_volume_uuid(vuuid, sizeof(vuuid));
        char buf[256];
        int n = snprintf(buf, sizeof(buf), "slot=%s\nepoch=%s\nvolume_uuid=%s\n",
                         slot, epoch, vuuid);
        mkdir_p("/data", 0755);
        if (write_file_atomic("/data/.pending-confirm", buf, (size_t)n) == 0) {
            warn("slot state not updated; queued /data/.pending-confirm for next boot");
            kv_free(&st); kv_free(&cfg);
            return 0;
        }
        err("cannot confirm boot: both ESP and /data are unwritable");
        kv_free(&st); kv_free(&cfg);
        return 1;
    }

    printf("slot %s confirmed (tries cleared)\n", slot);
    kv_free(&st); kv_free(&cfg);
    return 0;
}

static int cmd_rollback(void)
{
    kvlist_t st, cfg;
    if (load(&st, &cfg) < 0) return 1;
    const char *active = kv_get(&st, "active", "a");
    const char *other = strcmp(active, "a") ? "a" : "b";
    if (!slot_bootable(other)) {
        err("slot %s has no kernel; refusing to roll back", other);
        kv_free(&st); kv_free(&cfg);
        return 1;
    }
    kv_set(&st, "active", other);
    int rc = state_write(&st);
    printf(rc == 0 ? "rolled back to slot %s\n" : "write failed\n", other);
    kv_free(&st); kv_free(&cfg);
    return rc == 0 ? 0 : 1;
}

/* 把活动槽的内核/initramfs/校验和复制到另一槽，让 B 槽可用；
 * 这是 OTA 与手工「补槽」的共同底座。
 * H4/H5：先做空间预检；只有全部文件都复制成功才标记 good。 */
static int cmd_sync(void)
{
    kvlist_t st, cfg;
    if (load(&st, &cfg) < 0) return 1;

    const char *active = kv_get(&st, "active", "a");
    if (!slot_name_ok(active)) {
        err("invalid active slot '%s'", active);
        kv_free(&st); kv_free(&cfg);
        return 1;
    }
    const char *other = strcmp(active, "a") ? "a" : "b";
    printf("sync slot %s -> %s\n", active, other);

    static const char *files[] = { "Image", "initramfs.img", "SHA256SUMS" };
    static const char *sigfile = "SHA256SUMS.sig";

    /* 空间预检：ESP 剩余空间必须容纳全部源文件 + 2 MiB 余量 */
    uint64_t need = 0;
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        char src[PATH_MAX_LEN];
        struct stat sb;
        snprintf(src, sizeof(src), ESP "/slots/%s/%s", active, files[i]);
        if (stat(src, &sb) == 0 && S_ISREG(sb.st_mode)) need += (uint64_t)sb.st_size;
    }
    {
        char src[PATH_MAX_LEN];
        struct stat sb;
        snprintf(src, sizeof(src), ESP "/slots/%s/%s", active, sigfile);
        if (stat(src, &sb) == 0 && S_ISREG(sb.st_mode)) need += (uint64_t)sb.st_size;
    }
    struct statvfs vfs;
    if (statvfs(ESP, &vfs) == 0) {
        uint64_t avail = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
        if (avail < need + (2u << 20)) {
            err("not enough space on ESP: need %llu MiB, available %llu MiB",
                (unsigned long long)((need + (2u << 20)) >> 20),
                (unsigned long long)(avail >> 20));
            kv_free(&st); kv_free(&cfg);
            return 1;
        }
    }

    int ok = 0, fail = 0;
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        char src[PATH_MAX_LEN], dst[PATH_MAX_LEN];
        snprintf(src, sizeof(src), ESP "/slots/%s/%s", active, files[i]);
        snprintf(dst, sizeof(dst), ESP "/slots/%s/%s", other, files[i]);
        if (access(src, F_OK) != 0) {
            printf("  skip  %-14s (missing in slot %s)\n", files[i], active);
            fail++;
            continue;
        }
        if (copy_file(src, dst, 0644) == 0) {
            printf("  ok    %-14s\n", files[i]);
            ok++;
        } else {
            printf("  FAIL  %-14s\n", files[i]);
            fail++;
        }
    }

    char key[40];
    /* 清单与签名必须成对复制：目标槽有清单无签名时，require_sig=1 下会直接校验失败 */
    char sigsrc[PATH_MAX_LEN], sigdst[PATH_MAX_LEN];
    snprintf(sigsrc, sizeof(sigsrc), ESP "/slots/%s/%s", active, sigfile);
    snprintf(sigdst, sizeof(sigdst), ESP "/slots/%s/%s", other, sigfile);
    if (file_exists(sigsrc)) {
        if (copy_file(sigsrc, sigdst, 0644) == 0) {
            printf("  ok    %-14s\n", sigfile);
            ok++;
        } else {
            printf("  FAIL  %-14s\n", sigfile);
            fail++;
        }
    } else {
        unlink(sigdst);              /* 源槽无签名时不能留下目标槽的旧签名 */
    }

    if (fail != 0) {
        /* 半残槽绝不能标 good：否则它会带着缺失的 initramfs 被切入，
         * 还要再失败 max_tries 次才会回滚。 */
        snprintf(key, sizeof(key), "%s_good", other);
        kv_set(&st, key, "0");
        state_write(&st);
        err("sync incomplete (%d ok, %d failed): slot %s left good=0", ok, fail, other);
        kv_free(&st); kv_free(&cfg);
        return 1;
    }

    snprintf(key, sizeof(key), "%s_good", other);
    kv_set(&st, key, "1");
    snprintf(key, sizeof(key), "%s_tries", other);
    kv_set(&st, key, "0");
    kv_set(&st, "synced_from", active);
    char epoch[32];
    snprintf(epoch, sizeof(epoch), "%ld", (long)time(NULL));
    kv_set(&st, "synced_epoch", epoch);
    int rc = state_write(&st);
    printf("\nslot %s is now bootable (%d file(s))\n", other, ok);
    if (rc != 0) err("failed to update slot state");
    kv_free(&st); kv_free(&cfg);
    return rc == 0 ? 0 : 1;
}

/* 一键修复（L3）：重算活动槽的 SHA256SUMS 并重置槽状态。
 * 只适用于 ESP 上的文件本身完整、只是清单或状态损坏的情况。 */
static int cmd_repair(void)
{
    kvlist_t st, cfg;
    if (load(&st, &cfg) < 0) return 1;

    const char *active = kv_get(&st, "active", "a");
    if (!slot_name_ok(active)) {
        err("invalid active slot '%s'", active);
        kv_free(&st); kv_free(&cfg);
        return 1;
    }

    static const char *files[] = { "Image", "initramfs.img" };
    char out[1024];
    size_t o = 0;
    int n = 0;
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        char path[PATH_MAX_LEN], hex[65];
        snprintf(path, sizeof(path), ESP "/slots/%s/%s", active, files[i]);
        if (!file_exists(path)) {
            err("slot %s: %s is missing", active, files[i]);
            continue;
        }
        if (sha256_file(path, hex) < 0) {
            err("cannot hash %s", path);
            continue;
        }
        o += (size_t)snprintf(out + o, sizeof(out) - o, "%s  %s\n", hex, files[i]);
        n++;
    }
    if (n < (int)ARRAY_LEN(files)) {
        err("repair aborted: slot %s is missing required files", active);
        kv_free(&st); kv_free(&cfg);
        return 1;
    }

    char sums[PATH_MAX_LEN];
    snprintf(sums, sizeof(sums), ESP "/slots/%s/SHA256SUMS", active);
    if (write_file_atomic(sums, out, o) < 0) {
        err("cannot write %s: %s", sums, strerror(errno));
        kv_free(&st); kv_free(&cfg);
        return 1;
    }

    /* 清单内容变了，旧签名必然失效。有维护私钥时立即重签；
     * 没有私钥就删掉 .sig 并告警——留着只会让 ProLoader 判定签名不符。 */
    char sigpath[PATH_MAX_LEN];
    snprintf(sigpath, sizeof(sigpath), ESP "/slots/%s/SHA256SUMS.sig", active);
    int signed_ok = 0;
    if (file_exists(SIGN_KEY)) {
        char *khex = read_file(SIGN_KEY, NULL);
        uint8_t sk[ED25519_SEC_LEN];
        if (!khex || hex_to_bytes(trim(khex), sk, sizeof(sk)) < 0) {
            warn("%s is not a valid Ed25519 private key", SIGN_KEY);
        } else {
            uint8_t sig[ED25519_SIG_LEN];
            if (ed25519_sign(sk, out, o, sig) == 0 &&
                write_file_atomic_mode(sigpath, (const char *)sig, sizeof(sig), 0644) == 0) {
                signed_ok = 1;
                info("re-signed %s", sums);
            } else {
                err("cannot write %s", sigpath);
            }
        }
        free(khex);
    }
    if (!signed_ok && file_exists(sigpath)) {
        unlink(sigpath);
        warn("removed %s: no signing key (require_sig=1 slots will fail verification)",
             sigpath);
    }

    char key[40], epoch[32];
    snprintf(epoch, sizeof(epoch), "%ld", (long)time(NULL));
    snprintf(key, sizeof(key), "%s_tries", active);           kv_set(&st, key, "0");
    snprintf(key, sizeof(key), "%s_good", active);            kv_set(&st, key, "1");
    snprintf(key, sizeof(key), "%s_confirmed_epoch", active); kv_set(&st, key, epoch);
    kv_set(&st, "pending_slot", active);
    kv_set(&st, "rescue_count", "0");
    int rc = state_write(&st);
    if (rc == 0) printf("slot %s repaired\n", active);
    else         err("SHA256SUMS rebuilt, but slot state write failed");
    kv_free(&st); kv_free(&cfg);
    return rc == 0 ? 0 : 1;
}

/* ---------------- 多卷组（v2.1 §13–§15） ---------------- */
static int cmd_list(void)
{
    volume_t vols[VOLUME_MAX];
    int n = volume_scan(vols, VOLUME_MAX);

    char def[72] = "";
    kvlist_t bo;
    if (ensure_esp() == 0 && kv_load(&bo, BOOTORDER) == 0) {
        snprintf(def, sizeof(def), "%s", kv_get(&bo, "default_volume", ""));
        kv_free(&bo);
    }

    for (int i = 0; i < n; i++) {
        const volume_t *v = &vols[i];
        const char *role = (v->has_conf && volume_role_valid(v->role)) ? v->role : "unknown";
        printf("role=%s volume_uuid=%s device=%s version=%s arch=%s "
               "pair_data_uuid=%s pair_system_uuid=%s schema=%s has_conf=%d default=%d\n",
               role,
               v->volume_uuid[0] ? v->volume_uuid : "-",
               v->device,
               v->version[0] ? v->version : "-",
               v->arch[0] ? v->arch : "-",
               v->pair_data_uuid[0] ? v->pair_data_uuid : "-",
               v->pair_system_uuid[0] ? v->pair_system_uuid : "-",
               v->schema[0] ? v->schema : "-",
               v->has_conf,
               (def[0] && v->volume_uuid[0] &&
                !strcasecmp(def, v->volume_uuid)) ? 1 : 0);
    }
    if (n == 0) fprintf(stderr, "no ProperOS volumes found\n");
    return 0;
}

static void print_volume_fields(const volume_t *v)
{
    printf("device=%s\n", v->device);
    printf("partname=%s\n", v->partname);
    printf("partuuid=%s\n", v->partuuid);
    printf("role=%s\n", (v->has_conf && volume_role_valid(v->role)) ? v->role : "unknown");
    printf("volume_uuid=%s\n", v->volume_uuid);
    printf("pair_data_uuid=%s\n", v->pair_data_uuid);
    printf("pair_system_uuid=%s\n", v->pair_system_uuid);
    printf("version=%s\n", v->version);
    printf("arch=%s\n", v->arch);
    printf("slot=%s\n", v->slot);
    printf("kernel=%s\n", v->kernel);
    printf("initrd=%s\n", v->initrd);
    printf("bootloader=%s\n", v->bootloader);
    printf("schema=%s\n", v->schema);
    printf("has_conf=%d\n", v->has_conf);
}

static int cmd_info(const char *sel)
{
    volume_t vols[VOLUME_MAX];
    int n = volume_scan(vols, VOLUME_MAX);
    int i = volume_find_selector(vols, n, sel);
    if (i < 0) { err("volume not found: %s", sel); return 1; }
    print_volume_fields(&vols[i]);
    return 0;
}

static int cmd_role(const char *sel)
{
    volume_t vols[VOLUME_MAX];
    int n = volume_scan(vols, VOLUME_MAX);
    int i = volume_find_selector(vols, n, sel);
    if (i < 0) return 1;
    if (!vols[i].has_conf || !volume_role_valid(vols[i].role)) return 1;
    printf("%s\n", vols[i].role);
    return 0;
}

static int write_bootorder(const char *uuid)
{
    if (ensure_esp() < 0) return -1;
    mkdir_p(ESP "/proloader", 0755);
    kvlist_t bo;
    memset(&bo, 0, sizeof(bo));
    kv_load(&bo, BOOTORDER);          /* 文件不存在是新装场景，不是错误 */
    kv_set(&bo, "default_volume", uuid);
    int rc = kv_save(&bo, BOOTORDER);
    kv_free(&bo);
    if (rc == 0) sync();
    return rc;
}

static int cmd_set_default(const char *sel, int bless)
{
    volume_t vols[VOLUME_MAX];
    int n = volume_scan(vols, VOLUME_MAX);
    int i = volume_find_selector(vols, n, sel);
    if (i < 0) { err("volume not found: %s", sel); return 1; }
    const volume_t *v = &vols[i];

    /* §14.2 / §15.3：数据卷永不进启动菜单，也绝不能被设为默认/被 bless */
    if (!v->has_conf || strcmp(v->role, "system")) {
        err("refusing to %s volume %s: role=%s (only role=system is allowed)",
            bless ? "bless" : "set-default",
            v->volume_uuid[0] ? v->volume_uuid : v->device,
            v->has_conf ? v->role : "unknown (no volume.conf)");
        return 1;
    }
    if (!volume_uuid_ok(v->volume_uuid)) {
        err("volume %s has no valid volume_uuid", v->device);
        return 1;
    }
    if (write_bootorder(v->volume_uuid) < 0) {
        err("cannot write %s: %s", BOOTORDER, strerror(errno));
        return 1;
    }
    if (bless) printf("blessed volume %s (%s)\n", v->volume_uuid, v->device);
    else       printf("default volume set to %s (%s)\n", v->volume_uuid, v->device);
    return 0;
}

int main(int argc, char **argv)
{
    plog_open("bootctl");
    if (argc < 2 || !strcmp(argv[1], "--help")) { usage(); return argc < 2; }
    if (!strcmp(argv[1], "status")) return cmd_status();
    if (!strcmp(argv[1], "set-active") && argc >= 3) return cmd_set(argv[2]);
    if (!strcmp(argv[1], "confirm")) return cmd_confirm();
    if (!strcmp(argv[1], "mark-good")) return cmd_confirm();
    if (!strcmp(argv[1], "rollback")) return cmd_rollback();
    if (!strcmp(argv[1], "sync")) return cmd_sync();
    if (!strcmp(argv[1], "repair")) return cmd_repair();
    if (!strcmp(argv[1], "list")) return cmd_list();
    if (!strcmp(argv[1], "info") && argc >= 3) return cmd_info(argv[2]);
    if (!strcmp(argv[1], "role") && argc >= 3) return cmd_role(argv[2]);
    if (!strcmp(argv[1], "set-default") && argc >= 3)
        return cmd_set_default(argv[2], 0);
    if (!strcmp(argv[1], "bless") && argc >= 3) return cmd_set_default(argv[2], 1);
    if (!strcmp(argv[1], "--version")) {
        printf("properos-bootctl %s (%s)\n", PROPEROS_VERSION, PROPEROS_VENDOR);
        return 0;
    }
    usage();
    return 1;
}
