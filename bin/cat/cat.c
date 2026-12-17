// SPDX-License-Identifier: BSD-3-Clause
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
static int dump(int fd) { char b[4096]; ssize_t n; while ((n = read(fd, b, sizeof b)) > 0) { ssize_t o = 0; while (o < n) { ssize_t w = write(1, b + o, (size_t)(n - o)); if (w < 0) return -1; o += w; } } return n < 0 ? -1 : 0; }
int main(int argc, char **argv) {
    int rc = 0;
    if (argc < 2) return dump(0) ? 1 : 0;
    for (int i = 1; i < argc; i++) {
        int fd = strcmp(argv[i], "-") ? open(argv[i], O_RDONLY) : 0;
        if (fd < 0) { fprintf(stderr, "cat: %s: %s\n", argv[i], strerror(errno)); rc = 1; continue; }
        if (dump(fd)) { fprintf(stderr, "cat: %s: %s\n", argv[i], strerror(errno)); rc = 1; }
        if (fd) close(fd);
    }
    return rc;
}
