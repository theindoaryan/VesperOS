// SPDX-License-Identifier: BSD-3-Clause
#include <unistd.h>
int main(void) { static const char s[] = "\033[2J\033[H"; write(1, s, sizeof s - 1); return 0; }
