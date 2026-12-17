// SPDX-License-Identifier: BSD-3-Clause
// uname [-a|-s|-n|-r|-m]
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
int main(int argc, char **argv) { struct utsname u; uname(&u); const char *f = argc > 1 ? argv[1] : "-s";
    if (!strcmp(f, "-a")) printf("%s %s %s %s %s\n", u.sysname, u.nodename, u.release, u.version, u.machine);
    else if (!strcmp(f, "-n")) puts(u.nodename); else if (!strcmp(f, "-r")) puts(u.release); else if (!strcmp(f, "-m")) puts(u.machine); else puts(u.sysname); return 0; }
