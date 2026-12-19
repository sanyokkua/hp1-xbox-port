/* SPDX-License-Identifier: MIT */
/* Real kernel_path.c (POSIX backend) with two stubs; paths into a temp save/game dir.
 * KPATH_TMP=<dir> puts the temp dir elsewhere (a case-sensitive volume runs the case fix). */
#include "kernel.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

const char *xbox_LookupSymbolicLink(const char *link) { (void)link; return NULL; }
void xbox_log(int level, const char *subsystem, const char *fmt, ...) { (void)level; (void)subsystem; (void)fmt; }

char *mkdtemp(char *tmpl);   /* hidden by the strict feature macros of kernel.h */

static int fails;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL %s\n", what);
        fails++;
    }
}

static uint32_t le32(const unsigned char *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void touch(const char *path)
{
    FILE *f = fopen(path, "w");
    if (f) fclose(f);
}

/* The partition sector at 0x800 of Partition0.img, and the sizes of 1..5. */
static void check_partition_images(const char *save)
{
    static const struct { const char *name; uint32_t start, size; } want[] = {
        { "XBOX_PART_X     ", 0x00000400u, 0x00177000u },
        { "XBOX_PART_Y     ", 0x00177400u, 0x00177000u },
        { "XBOX_PART_Z     ", 0x002EE400u, 0x00177000u },
        { "XBOX_PART_C     ", 0x00465400u, 0x000FA000u },
        { "XBOX_PART_E     ", 0x0055F400u, 0x00465400u },
    };
    static const uint32_t sectors[6] = { 0, 0x465400u, 0xFA000u, 0x177000u, 0x177000u, 0x177000u };
    unsigned char sec[512];
    char path[512];
    struct stat st;
    FILE *f;
    int i;

    snprintf(path, sizeof path, "%s/Partition0.img", save);
    f = fopen(path, "rb");
    check(f && fseek(f, 0x800, SEEK_SET) == 0 && fread(sec, 1, 512, f) == 512, "read Partition0.img sector 4");
    if (f) fclose(f);
    check(!memcmp(sec, "****PARTINFO****", 16), "partition magic");
    for (i = 16; i < 48; i++)
        check(sec[i] == 0, "partition reserved bytes are 0");
    for (i = 0; i < 5; i++) {
        const unsigned char *e = sec + 48 + i * 32;
        check(!memcmp(e, want[i].name, 16), want[i].name);
        check(le32(e + 16) == 0x80000000u, "entry in use");
        check(le32(e + 20) == want[i].start, "entry LBA start");
        check(le32(e + 24) == want[i].size, "entry LBA size");
        check(le32(e + 28) == 0, "entry reserved");
    }
    check(sec[48 + 5 * 32] == 0, "no sixth entry");
    for (i = 1; i <= 5; i++) {
        snprintf(path, sizeof path, "%s/Partition%d.img", save, i);
        check(stat(path, &st) == 0 && (uint64_t)st.st_size == (uint64_t)sectors[i] * 512,
              "PartitionN.img has its table size");
        check(xbox_partition_bytes(path) == (uint64_t)sectors[i] * 512, "xbox_partition_bytes");
    }
}

static void expect(const char *guest, const char *host)
{
    char out[MAX_PATH];

    xbox_translate_path(guest, out, sizeof out);
    if (strcmp(out, host)) {
        printf("FAIL %s\n  got  %s\n  want %s\n", guest, out, host);
        fails++;
    }
}

int main(void)
{
    const char *tmp = getenv("KPATH_TMP");   /* another volume, e.g. a case-sensitive one */
    char root[256], game[256], save[256], want[512];

    snprintf(root, sizeof root, "%s/recomp-kpath-XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
    if (!mkdtemp(root))
        return 2;
    snprintf(game, sizeof game, "%s/game", root);
    snprintf(save, sizeof save, "%s/saves/xboxrecomp", root);
    xbox_path_init(game, save);

    /* a UDATA file, a TDATA file, UDATA itself, with and without a trailing '\' */
    snprintf(want, sizeof want, "%s/UDATA/45410047/AB/p.nfs", save);
    expect("\\Device\\Harddisk0\\Partition1\\UDATA\\45410047\\AB\\p.nfs", want);
    snprintf(want, sizeof want, "%s/TDATA/45410047/x.dat", save);
    expect("\\Device\\Harddisk0\\Partition1\\TDATA\\45410047\\x.dat", want);
    snprintf(want, sizeof want, "%s/UDATA", save);
    expect("\\Device\\Harddisk0\\Partition1\\UDATA", want);
    expect("\\Device\\Harddisk0\\Partition1\\UDATA\\", want);
    /* mixed case, mixed prefix case */
    snprintf(want, sizeof want, "%s/UDATA/45410047", save);
    expect("\\device\\harddisk0\\PARTITION1\\uData\\45410047", want);
    snprintf(want, sizeof want, "%s/TDATA", save);
    expect("\\Device\\Harddisk0\\Partition1\\tdata", want);
    /* near misses stay in the game dir */
    snprintf(want, sizeof want, "%s/UDATAX/a.nfs", game);
    expect("\\Device\\Harddisk0\\Partition1\\UDATAX\\a.nfs", want);
    snprintf(want, sizeof want, "%s/UDAT/a.nfs", game);
    expect("\\Device\\Harddisk0\\Partition1\\UDAT\\a.nfs", want);
    snprintf(want, sizeof want, "%s/sub/UDATA/a", game);
    expect("\\Device\\Harddisk0\\Partition1\\sub\\UDATA\\a", want);
    /* a normal Partition1 path, D:, and the U:/T: folders are unchanged */
    snprintf(want, sizeof want, "%s/default.xbe", game);
    expect("\\Device\\Harddisk0\\Partition1\\default.xbe", want);
    snprintf(want, sizeof want, "%s/DATADIR/zdir.bin", game);
    expect("D:\\DATADIR\\zdir.bin", want);
    snprintf(want, sizeof want, "%s/UserData/a", save);
    expect("U:\\a", want);
    snprintf(want, sizeof want, "%s/TitleData/a", save);
    expect("T:\\a", want);

    /* partition devices: the bare device is its image; "PartitionN\" is the
     * volume root, a directory from the rules table */
    snprintf(want, sizeof want, "%s/Partition0.img", save);
    expect("\\Device\\Harddisk0\\Partition0", want);
    snprintf(want, sizeof want, "%s/Partition3.img", save);
    expect("\\device\\harddisk0\\partition3", want);
    snprintf(want, sizeof want, "%s/Partition1.img", save);
    expect("\\Device\\Harddisk0\\Partition1", want);
    snprintf(want, sizeof want, "%s/Cache", save);
    expect("\\Device\\Harddisk0\\Partition3\\", want);
    expect("\\Device\\Harddisk0\\Partition5\\", want);
    expect("\\Device\\Harddisk0\\Partition2\\", game);
    expect("\\Device\\Harddisk0\\Partition1\\", game);
    check_partition_images(save);

    check(xbox_partition_bytes("Partition5.img") == 0x177000ull * 512, "bytes: bare name");
    check(xbox_partition_bytes("C:\\s\\Partition2.img") == 0xFA000ull * 512, "bytes: backslash path");
    check(xbox_partition_bytes("/s/Partition0.img") == 0, "bytes: whole disk is 0");
    check(xbox_partition_bytes("/s/Partition6.img") == 0, "bytes: no partition 6");
    check(xbox_partition_bytes("/s/Partition1.imgx") == 0, "bytes: other suffix");
    check(xbox_partition_bytes("/s/xPartition1.img") == 0, "bytes: other name");
    check(xbox_partition_bytes("/Partition1.img/a") == 0, "bytes: directory of that name");
    check(xbox_partition_bytes(NULL) == 0, "bytes: NULL");

    /* case: an upper-case tree opened by a lower-case path. On a case-sensitive
     * volume the path takes the names on disk; on a case-insensitive one it
     * stays as written (and opens either way). A missing component and all
     * after it stay as written. */
    {
        char dir[512], out[MAX_PATH];
        struct stat st;
        int insensitive;

        snprintf(dir, sizeof dir, "%s/DATADIR", game);
        mkdir(game, 0755);
        mkdir(dir, 0755);
        snprintf(dir, sizeof dir, "%s/DATADIR/ZDIR.BIN", game);
        touch(dir);
        snprintf(dir, sizeof dir, "%s/datadir/zdir.bin", game);
        insensitive = stat(dir, &st) == 0;
        printf("kernel_path: volume is case-%ssensitive\n", insensitive ? "in" : "");

        xbox_translate_path("D:\\datadir\\zdir.bin", out, sizeof out);
        check(stat(out, &st) == 0, "lower-case path opens");
        snprintf(want, sizeof want, "%s/%s", game, insensitive ? "datadir/zdir.bin" : "DATADIR/ZDIR.BIN");
        expect("D:\\datadir\\zdir.bin", want);
        snprintf(want, sizeof want, "%s/%s", game, insensitive ? "datadir/new/zdir.bin" : "DATADIR/new/zdir.bin");
        expect("D:\\datadir\\new\\zdir.bin", want);
        snprintf(want, sizeof want, "%s/%s", game, insensitive ? "datadir/zdir.binx" : "DATADIR/zdir.binx");
        expect("D:\\datadir\\zdir.binx", want);
    }

    snprintf(want, sizeof want, "rm -rf '%s'", root);
    if (system(want)) {}
    printf(fails ? "kernel_path: %d FAILED\n" : "kernel_path: OK\n", fails);
    return fails != 0;
}
