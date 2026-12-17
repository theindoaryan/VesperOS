// SPDX-License-Identifier: BSD-3-Clause
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
int main(int argc, char **argv) { int rc = 0; if (argc < 2) { fprintf(stderr, "usage: mkdir dir ...\n"); return 2; }
    for (int i = 1; i < argc; i++) { if (mkdir(argv[i], 0755)) { fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno)); rc = 1; } }
    return rc; }
