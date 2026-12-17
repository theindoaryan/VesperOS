// SPDX-License-Identifier: BSD-3-Clause
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../kernel/modconf.h"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static modconf_t m;
static void P(const char *t) { modconf_parse(t, (unsigned)strlen(t), &m); }
int main(void) {
    P("# comment\n[Modules]\nxhci=true        # USB 3\nusb_uhci = false\nhello=yes\nold=0\n");
    CHECK(m.n == 4 && m.bad == 0 && !strcmp(m.e[0].name, "xhci") && m.e[0].on && !m.e[1].on && m.e[2].on && !m.e[3].on && m.e[0].line == 3);
    P("xhci=true\n[Other]\nfoo=bar\n[Modules]\nnet-drv=true\n");                    // lines outside [Modules] are ignored
    CHECK(m.n == 1 && !strcmp(m.e[0].name, "net-drv") && m.bad == 0);
    P("[Modules]\nBad Name=true\nxhci=maybe\njustaword\n=true\nok=true\n");
    CHECK(m.n == 1 && m.bad == 4 && strstr(m.first_error, "bad module name") && strstr(m.first_error, "line 2"));
    P("[Modules\nx=true\n"); CHECK(m.bad == 1 && strstr(m.first_error, "unterminated"));
    { char big[4000] = "[Modules]\n"; for (int i = 0; i < 100; i++) { char l[24]; sprintf(l, "m%d=true\n", i); strcat(big, l); } P(big); CHECK(m.n == 32 && m.bad == 68); }
    P("[Modules]\r\nxhci=true\r\n"); CHECK(m.n == 1 && m.e[0].on);                    // CRLF
    srand(5); for (int i = 0; i < 3000; i++) { char j[300]; int n = rand() % 299; for (int k = 0; k < n; k++) j[k] = (char)(rand() % 256); j[n] = 0; modconf_parse(j, (unsigned)n, &m); }
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
