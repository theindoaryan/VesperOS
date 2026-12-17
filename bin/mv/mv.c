// SPDX-License-Identifier: BSD-3-Clause
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
extern int rename(const char *, const char *);
int main(int argc, char **argv) { if (argc != 3) { fprintf(stderr, "usage: mv source target\n"); return 2; } if (rename(argv[1], argv[2])) { fprintf(stderr, "mv: %s: %s\n", argv[1], strerror(errno)); return 1; } return 0; }
