/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* NtQueryDirectoryFile (kernel_file.c): the length it reports is the entry's header, up to its name, plus the name; a
 * name that does not fit the caller's buffer is left out, the length still tells what it needs. */
#include "kernel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Provided by a generated title; this test has none and calls no guest function. */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    enum { HEADER = 64, NAME = 8 };       /* the NT layout: FileName at 64 */
    char dir[] = "/tmp/test_kernel_dir.XXXXXX", file[64];
    union { XBOX_FILE_DIRECTORY_INFORMATION d; char bytes[256]; } e;
    XBOX_IO_STATUS_BLOCK io;
    HANDLE h;
    FILE *f;

    CHECK(mkdtemp(dir) != NULL);
    snprintf(file, sizeof file, "%s/save.dat", dir);
    f = fopen(file, "w");
    CHECK(f != NULL);
    if (f)
        fclose(f);
    h = CreateFileA(dir, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);

    memset(&e, 0, sizeof e);
    CHECK(xbox_NtQueryDirectoryFile(h, NULL, NULL, NULL, &io, &e, sizeof e, XboxFileDirectoryInformation, NULL, TRUE)
          == STATUS_SUCCESS);
    CHECK(io.Information == HEADER + NAME && e.d.FileNameLength == NAME && !memcmp(e.bytes + HEADER, "save.dat", NAME));

    memset(&e, 0, sizeof e);
    CHECK(xbox_NtQueryDirectoryFile(h, NULL, NULL, NULL, &io, &e, HEADER + NAME - 1, XboxFileDirectoryInformation, NULL,
                                    TRUE) == STATUS_SUCCESS);
    CHECK(io.Information == HEADER + NAME && e.bytes[HEADER] == 0);

    CloseHandle(h);
    unlink(file);
    rmdir(dir);
    printf("kernel_dir: %d failed\n", fails);
    return fails != 0;
}
