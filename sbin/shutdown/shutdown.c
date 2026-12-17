// SPDX-License-Identifier: BSD-3-Clause
// shutdown, halt, poweroff and reboot are this one program, told apart by the name it is run under (see shutdown(8)).
// The kernel does the work (it writes the volume out and flushes the disks first) and only lets root ask for it.
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <agni.h>
int main(int argc, char **argv) {
    const char *me = strrchr(argv[0], '/'); me = me ? me + 1 : argv[0];
    int op = AGNI_HALT;                                            // FreeBSD's shutdown halts unless told otherwise
    if (!strcmp(me, "reboot")) op = AGNI_REBOOT;
    else if (!strcmp(me, "poweroff")) op = AGNI_POWEROFF;
    else if (!strcmp(me, "halt")) op = AGNI_HALT;
    else {                                                         // shutdown [-h | -p | -r] [now]
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "-r")) op = AGNI_REBOOT;
            else if (!strcmp(argv[i], "-p") || !strcmp(argv[i], "-P")) op = AGNI_POWEROFF;
            else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "now") || !strcmp(argv[i], "+0")) ;
            else { fprintf(stderr, "usage: shutdown [-h | -p | -r] [now]\n"); return 2; }
        }
    }
    if (getuid() != 0) { fprintf(stderr, "%s: only root may do that\n", me); return 1; }
    long r = agni(op, 0, 0);                                       // does not return when it works
    fprintf(stderr, "%s: the kernel refused (%ld)\n", me, r);
    return 1;
}
