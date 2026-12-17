// SPDX-License-Identifier: BSD-3-Clause
// ls [-a] [-l] [-1] [path...]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
static int aflag, lflag;
static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void mode_str(mode_t m, char *o) {
    o[0] = S_ISDIR(m) ? 'd' : S_ISCHR(m) ? 'c' : (m & S_IFMT) == S_IFLNK ? 'l' : (m & S_IFMT) == S_IFIFO ? 'p' : '-';
    for (int i = 0; i < 9; i++) o[1 + i] = (m & (0400 >> i)) ? "rwx"[i % 3] : '-';
    o[10] = 0;
}
static void show(const char *dir, const char *name) {
    if (!lflag) { printf("%s%s\n", name, ""); return; }
    char path[1024]; snprintf(path, sizeof path, "%s/%s", dir, name);
    struct stat st; char m[11];
    if (stat(path, &st)) { if (lstat(path, &st)) { printf("?????????? %s\n", name); return; } }
    mode_str(st.st_mode, m);
    printf("%s %2lu %4u %8ld %s%s\n", m, (unsigned long)st.st_nlink, st.st_uid, (long)st.st_size, name, S_ISDIR(st.st_mode) ? "/" : "");
}
static int list(const char *p) {
    struct stat st;
    if (stat(p, &st)) { fprintf(stderr, "ls: %s: %s\n", p, strerror(errno)); return 1; }
    if (!S_ISDIR(st.st_mode)) { show(".", p); return 0; }
    DIR *d = opendir(p); if (!d) { fprintf(stderr, "ls: %s: %s\n", p, strerror(errno)); return 1; }
    char **v = 0; size_t n = 0, cap = 0; struct dirent *e;
    while ((e = readdir(d))) {
        if (!aflag && e->d_name[0] == '.') continue;
        if (n == cap) { cap = cap ? cap * 2 : 32; v = realloc(v, cap * sizeof *v); if (!v) return 1; }
        v[n++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(v, n, sizeof *v, cmp);
    for (size_t i = 0; i < n; i++) { show(p, v[i]); free(v[i]); }
    free(v); return 0;
}
int main(int argc, char **argv) {
    int i = 1, rc = 0;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) for (char *f = argv[i] + 1; *f; f++) { if (*f == 'a') aflag = 1; else if (*f == 'l') lflag = 1; else if (*f != '1') { fprintf(stderr, "usage: ls [-al1] [path ...]\n"); return 2; } }
    if (i == argc) return list(".");
    int many = argc - i > 1;
    for (; i < argc; i++) { if (many) printf("%s:\n", argv[i]); rc |= list(argv[i]); }
    return rc;
}
