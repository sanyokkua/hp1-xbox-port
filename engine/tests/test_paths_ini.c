/* SPDX-License-Identifier: MIT */
#include "apple/paths_ini.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define STREQ(a, b) CHECK(strcmp((a), (b)) == 0)

int main(void)
{
    paths_ini p;

    paths_ini_parse("; comment\n\n  \ngame=/a/b\nsaves = /c d/e f \nlogs=/l\r\n"
                    "port_version=1.2.3\ninstaller_version=0.4\ninstalled=2026-12-14\n", &p);
    STREQ(p.game, "/a/b");
    STREQ(p.saves, "/c d/e f");           /* spaces around '=' trimmed, inside kept */
    STREQ(p.logs, "/l");                  /* CRLF */
    STREQ(p.port_version, "1.2.3");
    STREQ(p.installer_version, "0.4");
    STREQ(p.installed, "2026-12-14");

    paths_ini_parse("; game=/no\nbogus=1\nsaves=/s\ngamex=/no\nnoequals\n  ; saves=/no", &p);
    STREQ(p.game, "");                    /* comment line, unknown and near-miss keys */
    STREQ(p.saves, "/s");                 /* last line without newline works too */
    STREQ(p.logs, "");

    paths_ini_parse("", &p);
    STREQ(p.game, "");

    CHECK(paths_ini_load("/nonexistent/paths.ini", &p) == 0);
    STREQ(p.saves, "");

    printf(fails ? "paths_ini: %d FAILED\n" : "paths_ini: OK\n", fails);
    return fails != 0;
}
