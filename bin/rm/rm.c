// SPDX-License-Identifier: BSD-3-Clause
// rm file ...   (rmdir semantics for an empty directory with -d)
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
int main(int argc, char **argv) { int rc = 0, d = 0, i = 1; if (argc > 1 && !strcmp(argv[1], "-d")) { d = 1; i = 2; } if (i >= argc) { fprintf(stderr, "usage: rm [-d] file ...\n"); return 2; }
    for (; i < argc; i++) { if ((d ? rmdir(argv[i]) : unlink(argv[i]))) { fprintf(stderr, "rm: %s: %s\n", argv[i], strerror(errno)); rc = 1; } }
    return rc; }
