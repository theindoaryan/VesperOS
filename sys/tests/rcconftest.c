// SPDX-License-Identifier: BSD-3-Clause
// host tests for kernel/rcconf.c, the /etc/agni/rc.conf parser
// build and run: make test-rcconf
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/rcconf.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

static int nwarn, warn_line[32];
static void warn(int line, const char *msg) { (void)msg; if (nwarn < 32) warn_line[nwarn] = line; nwarn++; }
static const char *get(const rc_conf_t *c, const char *k) { const rc_entry_t *e = rc_find(c, k); return e ? e->val : NULL; }

static rc_conf_t C;
static void parse(const char *t) { nwarn = 0; rc_parse(&C, t, warn); }

static void test_basic(void) {
    parse("hostname=\"vesper\"\n"
          "# a comment\n"
          "\n"
          "   xhci_enable_init=\"FALSE\"   # trailing comment\n"
          "hespernetd_enable_init=TRUE\n"
          "motd='hello world'\n");
    CHECK(nwarn == 0 && C.n == 4);
    CHECK(!strcmp(get(&C, "hostname"), "vesper"));
    CHECK(!strcmp(get(&C, "xhci_enable_init"), "FALSE"));
    CHECK(!strcmp(get(&C, "hespernetd_enable_init"), "TRUE"));
    CHECK(!strcmp(get(&C, "motd"), "hello world"));
    CHECK(rc_find(&C, "xhci_enable_init")->line == 4);
    CHECK(get(&C, "nothing") == NULL);
}

static void test_syntax(void) {
    parse("a=\"x y\" b=2 c='3'\n");                         // several on one line
    CHECK(nwarn == 0 && C.n == 3 && !strcmp(get(&C, "a"), "x y") && !strcmp(get(&C, "b"), "2") && !strcmp(get(&C, "c"), "3"));
    parse("a = \"spaced\"\r\nb=\"crlf\"\r\n");              // spaces around =, windows line ends
    CHECK(nwarn == 0 && !strcmp(get(&C, "a"), "spaced") && !strcmp(get(&C, "b"), "crlf"));
    parse("q=\"say \\\"hi\\\" \\\\ ok\"\n");                  // escapes inside double quotes
    CHECK(nwarn == 0 && !strcmp(get(&C, "q"), "say \"hi\" \\ ok"));
    parse("s='no \\n escapes'\n");
    CHECK(!strcmp(get(&C, "s"), "no \\n escapes"));
    parse("e=\"\"\nf=\n");                                  // empty values
    CHECK(nwarn == 0 && !strcmp(get(&C, "e"), "") && !strcmp(get(&C, "f"), ""));
    parse("v=\"$HOME\"\n");                                  // nothing is expanded
    CHECK(!strcmp(get(&C, "v"), "$HOME"));
    parse("a=\"1\"\na=\"2\"\n");                             // last one wins, one entry
    CHECK(C.n == 1 && !strcmp(get(&C, "a"), "2") && rc_find(&C, "a")->line == 2);
    parse("last=\"no newline at the end\"");
    CHECK(nwarn == 0 && !strcmp(get(&C, "last"), "no newline at the end"));
    parse("");
    CHECK(C.n == 0 && nwarn == 0);
    parse("# only comments\n   \n\t# more\n");
    CHECK(C.n == 0 && nwarn == 0);
}

static void test_bad_lines(void) {
    parse("ok1=\"1\"\n"
          "this is not a setting\n"                          // line 2
          "ok2=\"2\"\n"
          "broken=\"unterminated\n"                          // line 4
          "ok3=\"3\"\n"
          "9bad=\"x\"\n"                                     // line 6
          "name-with-dash=\"x\"\n"                           // line 7
          "x=\"a\"junk\n"                                    // line 8
          "ok4=\"4\"\n");
    CHECK(nwarn == 5);
    CHECK(warn_line[0] == 2 && warn_line[1] == 4 && warn_line[2] == 6 && warn_line[3] == 7 && warn_line[4] == 8);
    CHECK(get(&C, "ok1") && get(&C, "ok2") && get(&C, "ok3") && get(&C, "ok4"));     // the rest still loads
    CHECK(get(&C, "broken") == NULL && get(&C, "9bad") == NULL);
    CHECK(C.warnings == 5);
}

static void test_limits(void) {
    char big[600]; strcpy(big, "k=\""); for (int i = 0; i < 200; i++) strcat(big, "x"); strcat(big, "\"\n");
    parse(big);
    CHECK(nwarn == 1 && strlen(get(&C, "k")) == RC_VAL_MAX - 1);             // cut, not overflowed
    char longkey[200]; memset(longkey, 'a', 150); strcpy(longkey + 150, "=\"1\"\n");
    parse(longkey); CHECK(nwarn == 1 && C.n == 0);
    char many[RC_MAX * 20 + 100]; many[0] = 0;
    for (int i = 0; i < RC_MAX + 10; i++) { char l[32]; snprintf(l, sizeof l, "k%d=\"1\"\n", i); strcat(many, l); }
    parse(many);
    CHECK(C.n == RC_MAX && nwarn == 10);
}

static void test_bool(void) {
    CHECK(rc_bool("TRUE") == 1 && rc_bool("true") == 1 && rc_bool("True") == 1 && rc_bool("YES") == 1 && rc_bool("on") == 1 && rc_bool("1") == 1);
    CHECK(rc_bool("FALSE") == 0 && rc_bool("no") == 0 && rc_bool("Off") == 0 && rc_bool("0") == 0);
    CHECK(rc_bool("") == -1 && rc_bool("maybe") == -1 && rc_bool("2") == -1 && rc_bool("truee") == -1 && rc_bool("tru") == -1);
}

static void test_enable_lookup(void) {
    parse("xhci_enable_init=\"FALSE\"\nusb_uhci_enable=\"NO\"\nhespernetd_enable_init=\"TRUE\"\nhespernetd_enable=\"FALSE\"\nmy_svc_enable_init=\"YES\"\n");
    CHECK(!strcmp(rc_find_enable(&C, "xhci")->val, "FALSE"));
    CHECK(!strcmp(rc_find_enable(&C, "usb_uhci")->val, "NO"));                  // FreeBSD-style alias
    CHECK(!strcmp(rc_find_enable(&C, "hespernetd")->val, "TRUE"));              // _enable_init wins over _enable
    CHECK(!strcmp(rc_find_enable(&C, "my-svc")->val, "YES"));                   // '-' is written '_'
    CHECK(rc_find_enable(&C, "nothing") == NULL);
    char longname[100]; memset(longname, 'z', 99); longname[99] = 0;
    CHECK(rc_find_enable(&C, longname) == NULL);                                // too long to be a key, no overflow
}

static unsigned rng = 5;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void test_fuzz(void) {
    static const char alphabet[] = "abc_=\"' \t\r\n#\\$-x019TRUE";
    char t[400];
    for (int it = 0; it < 30000; it++) {
        int n = (int)(rnd() % (sizeof t - 1));
        for (int i = 0; i < n; i++) t[i] = alphabet[rnd() % (sizeof alphabet - 1)];
        t[n] = 0;
        rc_parse(&C, t, NULL);
        rc_find_enable(&C, "abc-x"); rc_bool(t);
        if (C.n < 0 || C.n > RC_MAX) { CHECK(0); return; }
    }
    CHECK(1);
}

int main(void) {
    test_basic(); test_syntax(); test_bad_lines(); test_limits(); test_bool(); test_enable_lookup(); test_fuzz();
    printf("rcconf: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
