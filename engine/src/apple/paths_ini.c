/* SPDX-License-Identifier: MIT */
#include "paths_ini.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void set(char *dst, size_t cap, const char *v, size_t n)
{
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, v, n);
    dst[n] = 0;
}

void paths_ini_parse(const char *text, paths_ini *out)
{
    memset(out, 0, sizeof *out);
    while (text && *text) {
        const char *end = strchr(text, '\n');
        const char *line = text, *eq, *k0, *k1, *v0, *v1;
        size_t len = end ? (size_t)(end - text) : strlen(text);

        text = end ? end + 1 : text + len;
        while (len && isspace((unsigned char)*line)) {
            line++;
            len--;
        }
        if (!len || *line == ';')
            continue;
        eq = memchr(line, '=', len);
        if (!eq)
            continue;
        k0 = line;
        k1 = eq;
        while (k1 > k0 && isspace((unsigned char)k1[-1]))
            k1--;
        v0 = eq + 1;
        v1 = line + len;
        while (v0 < v1 && isspace((unsigned char)*v0))
            v0++;
        while (v1 > v0 && isspace((unsigned char)v1[-1]))
            v1--;
#define KEY(name) ((size_t)(k1 - k0) == sizeof #name - 1 && !memcmp(k0, #name, sizeof #name - 1))
#define SET(f) set(out->f, sizeof out->f, v0, (size_t)(v1 - v0))
        if (KEY(game)) SET(game);
        else if (KEY(saves)) SET(saves);
        else if (KEY(logs)) SET(logs);
        else if (KEY(port_version)) SET(port_version);
        else if (KEY(installer_version)) SET(installer_version);
        else if (KEY(installed)) SET(installed);
#undef KEY
#undef SET
    }
}

int paths_ini_load(const char *file, paths_ini *out)
{
    char buf[8192];
    size_t n;
    FILE *f = fopen(file, "rb");

    memset(out, 0, sizeof *out);
    if (!f)
        return 0;
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    paths_ini_parse(buf, out);
    return 1;
}
