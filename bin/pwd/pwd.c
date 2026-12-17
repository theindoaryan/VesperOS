// SPDX-License-Identifier: BSD-3-Clause
#include <stdio.h>
#include <unistd.h>
int main(void) { char b[256]; if (!getcwd(b, sizeof b)) { fprintf(stderr, "pwd: cannot get the current directory\n"); return 1; } puts(b); return 0; }
