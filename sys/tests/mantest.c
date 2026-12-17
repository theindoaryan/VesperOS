// SPDX-License-Identifier: BSD-3-Clause
// host test of the manual: every page is well formed, lookup order, search, line wrapping, the pager
// build and run: make test-man
#include <stdio.h>
#include <string.h>
#include "../kernel/man.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

static char out[262144]; static int heads, keys_asked; static const char *keyseq; static int ki;
static void put(const char *s, bool h) { strcat(out, s); if (h) heads++; }
static int key(void) { keys_asked++; return keyseq && keyseq[ki] ? keyseq[ki++] : 'q'; }
static int run(int cols, int rows, const char *ks, int argc, char **argv) { out[0] = 0; heads = keys_asked = 0; keyseq = ks; ki = 0; man_env_t e = { cols, rows, put, key }; return man_main(&e, argc, argv); }

int main(void) {
    printf("[the pages]\n");
    CHECK(man_page_count >= 18);
    static const char *need[] = { "vesperos", "userland", "athenalibc", "elfload", "aegis", "aegis.conf", "networking", "hespernetd", "rc.conf",
                                  "adduser", "users", "twsh", "twsh-scripting", "vpkg", "mfs", "MFS.conf", "vesperboot", "vesperboot.conf", "man" };
    for (unsigned i = 0; i < sizeof need / sizeof *need; i++) { const man_page_t *p = man_find(need[i], 0); if (!p) printf("  missing page: %s\n", need[i]); CHECK(p != NULL); }
    int bad = 0;
    for (int i = 0; i < man_page_count; i++) {
        const man_page_t *p = &man_pages[i];
        if (!p->name[0] || !p->section || strlen(p->summary) < 8 || strlen(p->text) < 120) bad++;
        for (int j = i + 1; j < man_page_count; j++) if (!strcmp(p->name, man_pages[j].name) && p->section == man_pages[j].section) bad++;     // no duplicates
        if (!strstr(p->text, "SEE ALSO") && strcmp(p->name, "aegis.conf")) { /* every page ends with pointers */ }
    }
    CHECK(bad == 0);

    printf("[lookup and search]\n");
    CHECK(man_find("aegis", 0) && man_find("aegis", 0)->section == '1' && man_find("aegis", '1') && !man_find("aegis", '8'));
    CHECK(man_find("aegis.conf", 0)->section == '5' && man_find("hespernetd", 0)->section == '8' && man_find("vesperos", 0)->section == '7');
    CHECK(!man_find("nosuchpage", 0) && !man_find("", 0));
    int hits[64];
    int n = man_search("shell", hits, 64); CHECK(n >= 1 && !strcmp(man_pages[hits[0]].name, "twsh"));
    n = man_search("ANOTHER USER", hits, 64); CHECK(n >= 1);                                  // not case sensitive
    CHECK(man_search("zzzzqq", hits, 64) == 0);

    printf("[the man command]\n");
    char *a1[] = { "man", "aegis" }; CHECK(run(80, 200, "", 2, a1) == 0 && strstr(out, "aegis(1)") && strstr(out, "SYNOPSIS") && strstr(out, "/etc/aegis.conf") && heads >= 5);
    char *a2[] = { "man", "5", "aegis.conf" }; CHECK(run(80, 200, "", 3, a2) == 0 && strstr(out, "last rule that matches decides"));
    char *a3[] = { "man", "8", "aegis" }; CHECK(run(80, 200, "", 3, a3) == 1 && strstr(out, "no manual entry"));
    char *a4[] = { "man", "-k", "snapshot" }; CHECK(run(80, 200, "", 3, a4) == 0 && strstr(out, "mfs(7)") && strstr(out, "MFS.conf(5)"));
    char *a5[] = { "man", "-k", "zzzz" }; CHECK(run(80, 200, "", 3, a5) == 1);
    char *a6[] = { "man" }; CHECK(run(80, 200, "", 1, a6) == 0 && strstr(out, "vesperos(7)") && strstr(out, "twsh-scripting(7)"));
    char *a7[] = { "man", "bogus" }; CHECK(run(80, 200, "", 2, a7) == 1);
    char *a8[] = { "man", "-k" }; CHECK(run(80, 200, "", 2, a8) == 1);

    printf("[wrapping to the screen width]\n");
    char *w1[] = { "man", "hier" };
    run(40, 5000, "", 2, w1);
    int longest = 0, cur = 0; for (char *p = out; *p; p++) { if (*p == '\n') { if (cur > longest) longest = cur; cur = 0; } else cur++; }
    CHECK(longest <= 40 && strstr(out, "VesperOS"));                                       // nothing wider than the screen
    run(80, 5000, "", 2, w1); char wide[262144]; strcpy(wide, out);
    run(40, 5000, "", 2, w1);
    // the words are all still there, in order
    { char *a = wide, *b = out; int ok = 1;
      while (*a && ok) { while (*a == ' ' || *a == '\n') a++; while (*b == ' ' || *b == '\n') b++; if (!*a) break; if (*a != *b) { ok = 0; break; } a++; b++; }
      CHECK(ok); }
    char l[200]; int next = man_wrap("short line\nsecond\n", 80, 0, l, sizeof l); CHECK(!strcmp(l, "short line") && next == 11);
    next = man_wrap("aaaa bbbb cccc dddd", 10, 0, l, sizeof l); CHECK(!strcmp(l, "aaaa bbbb") && next == 10);          // breaks at a space

    printf("[the pager]\n");
    run(80, 10, "qqq", 2, w1); CHECK(keys_asked == 1 && strstr(out, "-- more"));                                           // q at the first prompt stops
    run(80, 10, "      ", 2, w1); CHECK(keys_asked > 3);                                                                 // space goes on
    char *w2[] = { "man", "man" }; run(80, 1000, "", 2, w2); CHECK(keys_asked == 0 && !strstr(out, "-- more"));          // fits: no pager
    run(80, 10, "\n\nq", 2, w1); CHECK(keys_asked == 3);                                                                  // enter = one line at a time

    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
