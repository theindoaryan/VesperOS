/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _SYS_IOCTL_H_
#define _SYS_IOCTL_H_
#define TCGETS 0x5401
#define TCSETS 0x5402
#define TCSETSW 0x5403
#define TCSETSF 0x5404
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
#define TIOCGPGRP 0x540F
#define TIOCSPGRP 0x5410
#define VT_ACTIVATE 0x5606
#define VT_GETSTATE 0x5603
struct winsize { unsigned short ws_row, ws_col, ws_xpixel, ws_ypixel; };
int ioctl(int, unsigned long, ...);
#endif
