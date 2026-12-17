// SPDX-License-Identifier: BSD-3-Clause
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: cp source target\n"); return 2; }
    int in = open(argv[1], O_RDONLY); if (in < 0) { fprintf(stderr, "cp: %s: %s\n", argv[1], strerror(errno)); return 1; }
    int out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644); if (out < 0) { fprintf(stderr, "cp: %s: %s\n", argv[2], strerror(errno)); return 1; }
    char b[4096]; ssize_t n;
    while ((n = read(in, b, sizeof b)) > 0) { if (write(out, b, (size_t)n) != n) { fprintf(stderr, "cp: %s: %s\n", argv[2], strerror(errno)); return 1; } }
    close(in); close(out); return n < 0;
}
