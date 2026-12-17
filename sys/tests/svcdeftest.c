// SPDX-License-Identifier: BSD-3-Clause
// host test of kernel/svcdef.c: the definition parser (including hostile input) and the dependency ordering
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../kernel/svcdef.h"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static int parse(const char *file, const char *t, svcdef_t *o, char *err) { return svcdef_parse(file, t, (unsigned)strlen(t), o, err, 96); }
static int pos(const int *o, int n, int idx) { for (int i = 0; i < n; i++) if (o[i] == idx) return i; return -1; }

int main(void) {
    svcdef_t d; char err[96];
    const char *good = "# the network\n[Service]\nName=hespernetd\nDescription=VesperOS Network Manager\n\n[Start]\nExecStart=/usr/sbin/hespernetd\n\n[Install]\nDefaultEnabled=true\n";
    CHECK(parse("hespernetd", good, &d, err) == 0);
    CHECK(!strcmp(d.name, "hespernetd") && !strcmp(d.desc, "VesperOS Network Manager") && !strcmp(d.exec, "/usr/sbin/hespernetd") && d.default_enabled && d.nrequires == 0);
    CHECK(parse("hespernetd", "[Service]\r\nName=hespernetd\r\n[Install]\r\nDefaultEnabled=false\r\n", &d, err) == 0 && !d.default_enabled);          // CRLF, false
    CHECK(parse("x", "[Service]\nName=x\n[Dependencies]\nRequires=a b, c\nAfter=d\n", &d, err) == 0 && d.nrequires == 3 && d.nafter == 1 && !strcmp(d.requires[2], "c"));
    CHECK(parse("x", "[Service]\nName=x\n[Future]\nWhatever=1\n[Service]\nColor=blue\n", &d, err) == 0);          // unknown sections and keys are ignored
    // refused input, each with a message
    CHECK(parse("x", "[Service]\nName=y\n", &d, err) == -1 && strstr(err, "match"));
    CHECK(parse("x", "[Service]\nDescription=no name\n", &d, err) == -1 && strstr(err, "Name"));
    CHECK(parse("x", "Name=x\n", &d, err) == -1 && strstr(err, "section"));
    CHECK(parse("x", "[Service\nName=x\n", &d, err) == -1 && strstr(err, "unterminated"));
    CHECK(parse("x", "[Service]\nName x\n", &d, err) == -1 && strstr(err, "Key=Value"));
    CHECK(parse("x", "[Service]\nName=x\n[Install]\nDefaultEnabled=maybe\n", &d, err) == -1);
    CHECK(parse("x", "[Service]\nName=x\n[Dependencies]\nRequires=x\n", &d, err) == -1 && strstr(err, "itself"));
    CHECK(parse("../x", "[Service]\nName=../x\n", &d, err) == -1);                                                  // names with slashes
    CHECK(parse("x", "[Service]\nName=x\n[Dependencies]\nRequires=a b c d e f g\n", &d, err) == -1);               // too many
    { char big[3000]; memset(big, 'a', sizeof big - 1); big[sizeof big - 1] = 0; CHECK(parse("x", big, &d, err) == -1 && strstr(err, "2 KiB")); }
    { char longline[400] = "[Service]\nName=x\nDescription="; size_t l = strlen(longline); memset(longline + l, 'z', 300); longline[l + 300] = 0; CHECK(parse("x", longline, &d, err) == -1 && strstr(err, "255")); }
    // NUL inside the text must not run past len
    { char t[] = "[Service]\nName=x\n\0[Install]\nDefaultEnabled=true\n"; CHECK(svcdef_parse("x", t, sizeof t - 1, &d, err, 96) == -1); }       // refused (a NUL is not a valid key), and nothing is read past len
    srand(7); for (int i = 0; i < 3000; i++) { char junk[200]; int n = rand() % 199; for (int j = 0; j < n; j++) junk[j] = (char)(rand() % 256); junk[n] = 0; svcdef_parse("x", junk, (unsigned)n, &d, err, 96); }   // no crash on garbage (ASan checks)
    CHECK(svcdef_name_ok("syslogd") && svcdef_name_ok("a.b-c_d") && !svcdef_name_ok("") && !svcdef_name_ok(".hid") && !svcdef_name_ok("A") && !svcdef_name_ok("a b") && !svcdef_name_ok("a/b"));

    // ---- ordering
    svcdef_t defs[6]; memset(defs, 0, sizeof defs);
    strcpy(defs[0].name, "net");      strcpy(defs[0].requires[0], "devmgr"); defs[0].nrequires = 1; strcpy(defs[0].after[0], "syslogd"); defs[0].nafter = 1;
    strcpy(defs[1].name, "devmgr");
    strcpy(defs[2].name, "syslogd");
    strcpy(defs[3].name, "web");      strcpy(defs[3].requires[0], "net"); defs[3].nrequires = 1;
    strcpy(defs[4].name, "lonely");   strcpy(defs[4].requires[0], "missing"); defs[4].nrequires = 1;
    strcpy(defs[5].name, "unused");
    int order[SVC_MAX], nsk; svc_skip_t sk[SVC_MAX];
    bool want[6] = { false, false, false, true, false, false };           // only web is enabled
    int n = svcdef_plan(defs, 6, want, order, sk, &nsk);
    CHECK(n == 3 && nsk == 0);                                              // web pulls net and devmgr; syslogd is not wanted so After= does not drag it in
    CHECK(pos(order, n, 1) >= 0 && pos(order, n, 1) < pos(order, n, 0) && pos(order, n, 0) < pos(order, n, 3));   // devmgr, net, web
    CHECK(pos(order, n, 2) < 0 && pos(order, n, 5) < 0);
    want[2] = true; n = svcdef_plan(defs, 6, want, order, sk, &nsk);        // syslogd enabled: net starts after it
    CHECK(n == 4 && pos(order, n, 2) < pos(order, n, 0));
    want[4] = true; n = svcdef_plan(defs, 6, want, order, sk, &nsk);        // missing requirement: skipped with a reason, the rest unaffected
    CHECK(n == 4 && nsk == 1 && sk[0].idx == 4 && strstr(sk[0].why, "missing"));
    // a cycle
    svcdef_t cyc[3]; memset(cyc, 0, sizeof cyc);
    strcpy(cyc[0].name, "a"); strcpy(cyc[0].requires[0], "b"); cyc[0].nrequires = 1;
    strcpy(cyc[1].name, "b"); strcpy(cyc[1].requires[0], "a"); cyc[1].nrequires = 1;
    strcpy(cyc[2].name, "c");
    bool w3[3] = { true, false, true };
    n = svcdef_plan(cyc, 3, w3, order, sk, &nsk);
    CHECK(n == 1 && order[0] == 2 && nsk >= 1 && strstr(sk[0].why, "cycle"));
    // a requirement that was itself refused refuses its dependents
    svcdef_t chain[2]; memset(chain, 0, sizeof chain);
    strcpy(chain[0].name, "base"); strcpy(chain[0].requires[0], "gone"); chain[0].nrequires = 1;
    strcpy(chain[1].name, "app");  strcpy(chain[1].requires[0], "base"); chain[1].nrequires = 1;
    bool w2[2] = { false, true };
    n = svcdef_plan(chain, 2, w2, order, sk, &nsk);
    CHECK(n == 0 && nsk == 2);
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
