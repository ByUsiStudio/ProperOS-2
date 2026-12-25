/* ProperOS 25.0.0 Mobile · 卷组元数据单元测试（v2.1 §13–§16）
 * 覆盖 volume.conf 解析、角色/配对过滤、槽状态路径与 UUID 校验。
 */
#define _GNU_SOURCE
#include "../common/volume.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(text, f);
    fclose(f);
}

static void test_uuid(void)
{
    assert(volume_uuid_ok("2a2b3c4d-0002-4a2b-9c3d-000000000002"));
    assert(volume_uuid_ok("volume_01"));
    assert(!volume_uuid_ok(NULL));
    assert(!volume_uuid_ok(""));
    assert(!volume_uuid_ok("../etc"));
    assert(!volume_uuid_ok("a/b"));
    assert(!volume_uuid_ok("a b"));
    assert(!volume_uuid_ok(".."));
    char big[100];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    assert(!volume_uuid_ok(big));
}

static void test_state_paths(void)
{
    char buf[PATH_MAX_LEN];
    volume_state_relpath("2a2b3c4d-0002-4a2b-9c3d-000000000002", buf, sizeof(buf));
    assert(!strcmp(buf, "proloader/volumes/2a2b3c4d-0002-4a2b-9c3d-000000000002/slotstate"));

    volume_state_relpath("", buf, sizeof(buf));
    assert(!strcmp(buf, "proloader/slotstate"));
    volume_state_relpath("../escape", buf, sizeof(buf));
    assert(!strcmp(buf, "proloader/slotstate"));
    volume_state_relpath(NULL, buf, sizeof(buf));
    assert(!strcmp(buf, "proloader/slotstate"));

    assert(volume_state_path("/esp", "vol-1", buf, sizeof(buf)) == 0);
    assert(!strcmp(buf, "/esp/proloader/volumes/vol-1/slotstate"));
    assert(volume_state_path(NULL, "vol-1", buf, sizeof(buf)) < 0);
}

static void test_read_conf(void)
{
    char tmpl[] = "/tmp/properos-volume-test-XXXXXX";
    char *root = mkdtemp(tmpl);
    assert(root != NULL);
    char dir[PATH_MAX_LEN];
    snprintf(dir, sizeof(dir), "%s/etc/properos", root);
    assert(mkdir_p(dir, 0755) == 0);

    char *path = xasprintf("%s/volume.conf", dir);
    write_text(path,
               "# system volume\n"
               "volume_uuid=11111111-2222-3333-4444-555555555555\n"
               "role=system\n"
               "pair_data_uuid=AAAA-BBBB\n"
               "esp_uuid=ESP-UUID\n"
               "slot=a\n"
               "kernel=/slots/a/Image\n"
               "initrd=/slots/a/initramfs.img\n"
               "bootloader=/EFI/BOOT/BOOTAA64.EFI\n"
               "version=25.0.0\n"
               "arch=arm64\n"
               "schema=3\n");

    volume_t v;
    assert(volume_read_conf(root, &v) == 0);
    assert(v.has_conf == 1);
    assert(!strcmp(v.role, "system"));
    assert(!strcmp(v.volume_uuid, "11111111-2222-3333-4444-555555555555"));
    assert(!strcmp(v.pair_data_uuid, "AAAA-BBBB"));
    assert(!strcmp(v.version, "25.0.0"));
    assert(!strcmp(v.arch, "arm64"));
    assert(!strcmp(v.slot, "a"));
    assert(!strcmp(v.schema, "3"));
    assert(!strcmp(v.kernel, "/slots/a/Image"));
    assert(!strcmp(v.initrd, "/slots/a/initramfs.img"));

    /* 非法 role 必须落成 unknown，不能被当作可引导卷 */
    write_text(path,
               "volume_uuid=vol-data\n"
               "role=banana\n"
               "pair_system_uuid=vol-sys\n");
    assert(volume_read_conf(root, &v) == 0);
    assert(!strcmp(v.role, "unknown"));
    assert(volume_role_valid(v.role) == 0);

    /* data 卷 */
    write_text(path,
               "volume_uuid=vol-data\n"
               "role=data\n"
               "pair_system_uuid=vol-sys\n"
               "schema=3\n");
    assert(volume_read_conf(root, &v) == 0);
    assert(!strcmp(v.role, "data"));
    assert(!strcmp(v.pair_system_uuid, "vol-sys"));
    assert(!strcmp(v.pair_data_uuid, ""));

    /* 缺文件 */
    unlink(path);
    assert(volume_read_conf(root, &v) < 0);
    assert(v.has_conf == 0);
    assert(!strcmp(v.role, "unknown"));

    char cmd[PATH_MAX_LEN + 16];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    assert(system(cmd) == 0);
    free(path);
}

static void test_roles_and_pairing(void)
{
    volume_t vols[4];
    memset(vols, 0, sizeof(vols));

    /* 0: system 卷，配对数据卷 PARTUUID = DATA-PARTUUID */
    snprintf(vols[0].device, sizeof(vols[0].device), "/dev/vda2");
    snprintf(vols[0].partname, sizeof(vols[0].partname), "properos-system");
    snprintf(vols[0].partuuid, sizeof(vols[0].partuuid), "SYS-PARTUUID");
    snprintf(vols[0].role, sizeof(vols[0].role), "system");
    snprintf(vols[0].volume_uuid, sizeof(vols[0].volume_uuid), "vol-sys");
    snprintf(vols[0].pair_data_uuid, sizeof(vols[0].pair_data_uuid), "DATA-PARTUUID");
    vols[0].has_conf = 1;

    /* 1: data 卷 */
    snprintf(vols[1].device, sizeof(vols[1].device), "/dev/vda3");
    snprintf(vols[1].partname, sizeof(vols[1].partname), "properos-data");
    snprintf(vols[1].partuuid, sizeof(vols[1].partuuid), "DATA-PARTUUID");
    snprintf(vols[1].role, sizeof(vols[1].role), "data");
    snprintf(vols[1].volume_uuid, sizeof(vols[1].volume_uuid), "vol-data");
    snprintf(vols[1].pair_system_uuid, sizeof(vols[1].pair_system_uuid), "vol-sys");
    vols[1].has_conf = 1;

    /* 2: 另一个 recovery 卷 */
    snprintf(vols[2].device, sizeof(vols[2].device), "/dev/vda4");
    snprintf(vols[2].role, sizeof(vols[2].role), "recovery");
    snprintf(vols[2].volume_uuid, sizeof(vols[2].volume_uuid), "vol-rec");
    vols[2].has_conf = 1;

    assert(volume_is_system_role("system"));
    assert(volume_is_system_role("recovery"));
    assert(!volume_is_system_role("data"));
    assert(!volume_is_system_role("unknown"));
    assert(!volume_is_system_role(NULL));

    char out[PATH_MAX_LEN];
    assert(volume_resolve_data(vols, 3, &vols[0], out, sizeof(out)) == 0);
    assert(!strcmp(out, "/dev/vda3"));

    /* pair_data_uuid 指向一个 system 卷：绝不能当数据卷挂载 */
    snprintf(vols[0].pair_data_uuid, sizeof(vols[0].pair_data_uuid), "SYS-PARTUUID");
    memset(out, 0, sizeof(out));
    assert(volume_resolve_data(vols, 3, &vols[0], out, sizeof(out)) < 0);
    assert(out[0] == '\0');

    /* 没有 pair_data_uuid：按 data 卷的 pair_system_uuid 反查 */
    vols[0].pair_data_uuid[0] = '\0';
    assert(volume_resolve_data(vols, 3, &vols[0], out, sizeof(out)) == 0);
    assert(!strcmp(out, "/dev/vda3"));

    /* 系统卷 UUID 不匹配且没有 pair 信息 → 解析失败 */
    snprintf(vols[0].volume_uuid, sizeof(vols[0].volume_uuid), "vol-other");
    assert(volume_resolve_data(vols, 3, &vols[0], out, sizeof(out)) < 0);

    /* 按 volume uuid / device / PARTUUID 查找 */
    snprintf(vols[0].volume_uuid, sizeof(vols[0].volume_uuid), "vol-sys");
    assert(volume_find_uuid(vols, 3, "vol-sys") == 0);
    assert(volume_find_selector(vols, 3, "vol-data") == 1);
    assert(volume_find_selector(vols, 3, "/dev/vda2") == 0);
    assert(volume_find_selector(vols, 3, "DATA-PARTUUID") == 1);
    assert(volume_find_selector(vols, 3, "/dev/nope") == -1);
    assert(volume_find_selector(vols, 3, "") == -1);
}

int main(void)
{
    test_uuid();
    test_state_paths();
    test_read_conf();
    test_roles_and_pairing();
    puts("OK volume");
    return 0;
}
