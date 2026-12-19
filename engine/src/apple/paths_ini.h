/* SPDX-License-Identifier: MIT */
/* paths.ini of the player folder: lines "key=value", ';' starts a comment line. */
#ifndef PATHS_INI_H
#define PATHS_INI_H

#include <stddef.h>

typedef struct {
    char game[1024];
    char saves[1024];
    char logs[1024];
    char port_version[64];
    char installer_version[64];
    char installed[64];
} paths_ini;

/* Parse `text` (NUL-terminated) into `out`. Missing keys stay empty strings,
 * unknown keys are ignored. Spaces around the key and the value are trimmed;
 * the value keeps spaces inside it (a path with spaces). */
void paths_ini_parse(const char *text, paths_ini *out);

/* Read and parse `file`. Returns 1 if the file was read, 0 if it is missing
 * (out is empty then). */
int paths_ini_load(const char *file, paths_ini *out);

#endif
