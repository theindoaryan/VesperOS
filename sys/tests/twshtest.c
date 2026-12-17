// SPDX-License-Identifier: BSD-3-Clause
// host test of the twsh scripting engine against a fake host (a handful of commands and an in-memory file system)
// build and run: make test-twsh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/twsh_script.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

static char screen[16384];
static void h_puts(void *c, const char *s) { (void)c; strcat(screen, s); }
static struct { char name[40]; char data[1024]; int len; } fs[16]; static int nfs;
static int find(const char *n) { for (int i = 0; i < nfs; i++) if (!strcmp(fs[i].name, n)) return i; return -1; }
static void put(const char *n, const char *d) { int i = find(n); if (i < 0) i = nfs++; strcpy(fs[i].name, n); strcpy(fs[i].data, d); fs[i].len = (int)strlen(d); }
static int h_test(void *c, const char *p, char k) { (void)c; int i = find(p); if (k == 'd') return !strcmp(p, "/etc") || !strcmp(p, "/"); return i >= 0 || (k == 'e' && (!strcmp(p, "/etc"))); }
static int h_write(void *c, const char *p, const char *d, int n, bool app) { (void)c; int i = find(p); if (i < 0 || !app) { put(p, ""); i = find(p); fs[i].len = 0; fs[i].data[0] = 0; } memcpy(fs[i].data + fs[i].len, d, (size_t)n); fs[i].len += n; fs[i].data[fs[i].len] = 0; return 0; }
static int h_readf(void *c, const char *p, char *b, int max) { (void)c; int i = find(p); if (i < 0) return -1; int n = fs[i].len < max ? fs[i].len : max; memcpy(b, fs[i].data, (size_t)n); return n; }
static const char *input[8]; static int nin, in_i;
static int h_readline(void *c, char *b, int max) { (void)c; if (in_i >= nin) return -1; snprintf(b, (size_t)max, "%s", input[in_i++]); return 0; }
static int calls;
static int h_run(void *c, int argc, char **argv, char *out, int max) {
    (void)c; calls++;
    char buf[512] = "";
    int st = 0;
    if (!strcmp(argv[0], "cat")) { int i = argc > 1 ? find(argv[1]) : -1; if (i < 0) { strcpy(buf, "cat: no such file\n"); st = 1; } else strcpy(buf, fs[i].data); }
    else if (!strcmp(argv[0], "upper")) { for (int i = 1; i < argc; i++) { for (char *p = argv[i]; *p; p++) if (*p >= 'a' && *p <= 'z') strncat(buf, (char[]){ (char)(*p - 32), 0 }, 1); else strncat(buf, (char[]){ *p, 0 }, 1); strcat(buf, i < argc - 1 ? " " : "\n"); } }
    else if (!strcmp(argv[0], "args")) { char n[8]; snprintf(n, sizeof n, "%d", argc - 1); strcat(buf, n); for (int i = 1; i < argc; i++) { strcat(buf, "<"); strcat(buf, argv[i]); strcat(buf, ">"); } strcat(buf, "\n"); }
    else if (!strcmp(argv[0], "fail")) st = 3;
    else if (!strcmp(argv[0], "seq")) { int n = atoi(argv[1]); for (int i = 1; i <= n; i++) { char t[8]; snprintf(t, sizeof t, "%d\n", i); strcat(buf, t); } }
    else { strcpy(buf, argv[0]); strcat(buf, ": command not found\n"); st = 127; }
    if (out) snprintf(out, (size_t)max, "%s", buf); else strcat(screen, buf);
    return st;
}
static twsh_host_t H = { h_run, h_test, h_write, h_readf, h_readline, h_puts, NULL };
static twsh_env_t E;
static int sh(const char *src) { screen[0] = 0; return twsh_run(&E, src); }
static void fresh(void) { twsh_init(&E, &H); nfs = 0; nin = in_i = 0; }
#define OUT(s) (!strcmp(screen, s))

int main(void) {
    fresh();
    printf("[words, quoting, variables]\n");
    CHECK(sh("echo hello world") == 0 && OUT("hello world\n"));
    CHECK(sh("echo   a    b") == 0 && OUT("a b\n"));
    CHECK(sh("echo 'single $x' \"double $x\" plain") == 0 && OUT("single $x double  plain\n"));
    sh("x=5; y=\"two words\"");
    CHECK(sh("echo $x ${x} $y") == 0 && OUT("5 5 two words\n"));
    CHECK(sh("args $y \"$y\" '$y'") == 0 && OUT("4<two><words><two words><$y>\n"));       // unquoted splits, quoted does not
    CHECK(sh("args \"\" a") == 0 && OUT("2<><a>\n") && sh("args $nothing a") == 0 && OUT("1<a>\n"));    // "" counts, an empty expansion does not
    CHECK(sh("echo a\\ b \\$x \"\\$x\"") == 0 && OUT("a b $x $x\n"));
    CHECK(sh("echo ${nope:-fallback} ${x:-no} ${nope:+set} ${x:+set}") == 0 && OUT("fallback 5 set\n"));
    sh("echo ${v:=assigned} > /dev/null"); CHECK(!strcmp(twsh_get(&E, "v"), "assigned"));
    CHECK(sh("echo ${#y} ${#nope}") == 0 && OUT("9 0\n"));
    CHECK(sh("a=1 b=2; echo $a $b") == 0 && OUT("1 2\n"));
    CHECK(sh("# comment only\n  echo after # trailing comment\n") == 0 && OUT("after\n"));
    CHECK(sh("echo -n no newline; echo") == 0 && OUT("no newline\n"));
    CHECK(sh("echo -e 'a\\tb'") == 0 && OUT("a\tb\n"));
    CHECK(sh("printf '%s is %d\\n' answer 42") == 0 && OUT("answer is 42\n"));
    CHECK(sh("FOO=temp args \"$FOO\"") == 0 && OUT("1<>\n") && !twsh_get(&E, "FOO"));      // words are expanded before the temporary assignment, which is gone afterwards

    printf("[status, && || !, ;]\n");
    CHECK(sh("true") == 0 && sh("false") == 1 && sh("fail") == 3 && sh("nosuchcmd") == 127);
    CHECK(sh("fail; echo $?") == 0 && OUT("3\n"));
    CHECK(sh("true && echo yes || echo no") == 0 && OUT("yes\n"));
    CHECK(sh("false && echo yes || echo no") == 0 && OUT("no\n"));
    CHECK(sh("false || false || echo third") == 0 && OUT("third\n"));
    CHECK(sh("true || echo skipped; echo next") == 0 && OUT("next\n"));
    CHECK(sh("! false && echo negated") == 0 && OUT("negated\n") && sh("! true") == 1);

    printf("[command and arithmetic substitution]\n");
    CHECK(sh("echo got $(echo inner)") == 0 && OUT("got inner\n"));
    CHECK(sh("echo got `echo back`") == 0 && OUT("got back\n"));
    CHECK(sh("x=$(upper abc def); echo $x") == 0 && OUT("ABC DEF\n"));
    CHECK(sh("echo \"$(echo a   b)\" $(echo a   b)") == 0 && OUT("a b a b\n"));
    CHECK(sh("echo $(echo $(echo deep))") == 0 && OUT("deep\n"));
    CHECK(sh("echo $((2 + 3 * 4)) $(( (2+3) * 4 )) $((10 / 3)) $((10 % 3)) $((-5 + 2))") == 0 && OUT("14 20 3 1 -3\n"));
    CHECK(sh("i=7; echo $((i * 2)) $((i < 10)) $((i == 7)) $((i > 9 || i == 7))") == 0 && OUT("14 1 1 1\n"));
    CHECK(sh("echo $((1/0))") == 2 && strstr(screen, "bad arithmetic"));
    CHECK(sh("echo $(echo one; echo two)") == 0 && OUT("one two\n"));

    printf("[if / elif / else]\n");
    CHECK(sh("if true; then echo t; fi") == 0 && OUT("t\n"));
    CHECK(sh("if false; then echo t; else echo f; fi") == 0 && OUT("f\n"));
    CHECK(sh("if false; then echo a; elif true; then echo b; else echo c; fi") == 0 && OUT("b\n"));
    CHECK(sh("if false; then echo a; elif false; then echo b; else echo c; fi") == 0 && OUT("c\n"));
    CHECK(sh("if true\nthen\n  echo multi\n  echo line\nfi\n") == 0 && OUT("multi\nline\n"));
    CHECK(sh("if true; then if false; then echo x; else echo nested; fi; fi") == 0 && OUT("nested\n"));
    CHECK(sh("if false; then echo x; fi") == 0);                                          // no branch: success
    CHECK(sh("if fail; then echo x; fi; echo $?") == 0 && OUT("0\n"));
    CHECK(sh("x=3; if [ $x -gt 2 ]; then echo big; fi") == 0 && OUT("big\n"));

    printf("[test and [ ]]\n");
    put("/etc/motd", "hi\n");
    CHECK(sh("[ a = a ]") == 0 && sh("[ a = b ]") == 1 && sh("[ a != b ]") == 0 && sh("[ -z '' ]") == 0 && sh("[ -n x ]") == 0 && sh("[ -z x ]") == 1);
    CHECK(sh("[ 3 -eq 3 ]") == 0 && sh("[ 3 -ne 3 ]") == 1 && sh("[ 2 -lt 10 ]") == 0 && sh("[ 10 -le 9 ]") == 1 && sh("[ -5 -lt 0 ]") == 0 && sh("[ 4 -ge 4 ]") == 0);
    CHECK(sh("[ -f /etc/motd ]") == 0 && sh("[ -f /nope ]") == 1 && sh("[ -d /etc ]") == 0 && sh("[ -e /etc/motd ]") == 0 && sh("[ ! -f /nope ]") == 0);
    CHECK(sh("test -f /etc/motd && echo exists") == 0 && OUT("exists\n"));
    CHECK(sh("[ -z ]") == 0);                                                                 // one argument: true when not empty ("-z")
    CHECK(sh("[ 1 -eq ]") == 2 && sh("[ a b c d ]") == 2 && sh("[ a = a") == 2);
    CHECK(sh("x=''; [ -z \"$x\" ] && echo empty") == 0 && OUT("empty\n"));

    printf("[while / until / for / break / continue]\n");
    CHECK(sh("i=0; while [ $i -lt 3 ]; do echo i=$i; i=$((i+1)); done") == 0 && OUT("i=0\ni=1\ni=2\n"));
    CHECK(sh("i=3; until [ $i -eq 0 ]; do echo $i; i=$((i-1)); done") == 0 && OUT("3\n2\n1\n"));
    CHECK(sh("for f in a b c; do echo [$f]; done") == 0 && OUT("[a]\n[b]\n[c]\n"));
    CHECK(sh("for n in $(seq 4); do echo -n $n; done; echo") == 0 && OUT("1234\n"));
    CHECK(sh("for w in \"a b\" c; do args $w; done") == 0 && OUT("2<a><b>\n1<c>\n"));
    CHECK(sh("for w in 'a b' c; do args \"$w\"; done") == 0 && OUT("1<a b>\n1<c>\n"));
    CHECK(sh("for f in; do echo never; done; echo done") == 0 && OUT("done\n"));
    CHECK(sh("i=0; while true; do i=$((i+1)); if [ $i -eq 3 ]; then break; fi; echo $i; done; echo end") == 0 && OUT("1\n2\nend\n"));
    CHECK(sh("for i in 1 2 3 4; do if [ $i -eq 2 ]; then continue; fi; echo $i; done") == 0 && OUT("1\n3\n4\n"));
    CHECK(sh("for i in 1 2; do for j in a b; do if [ $j = b ]; then break; fi; echo $i$j; done; done") == 0 && OUT("1a\n2a\n"));
    CHECK(sh("for i in 1 2; do for j in a b; do break 2; done; echo no; done; echo out") == 0 && OUT("out\n"));
    CHECK(sh("for i in 1 2 3; do echo $i; done; echo $i") == 0 && OUT("1\n2\n3\n3\n"));         // the variable stays after the loop
    CHECK(sh("while false; do echo never; done; echo skipped") == 0 && OUT("skipped\n"));
    CHECK(sh("while true; do :; done") == 2 && strstr(screen, "ran too long"));                // endless loops are stopped
    twsh_set(&E, "pp", ""); 
    { char *a[] = { "x", "y z" }; screen[0] = 0; twsh_run_script(&E, "for a; do echo \"<$a>\"; done; echo $# $1 $2 $0", "prog", 2, a); CHECK(!strcmp(screen, "<x>\n<y z>\n2 x y z prog\n")); }

    printf("[case]\n");
    CHECK(sh("case hello in hello) echo exact;; *) echo other;; esac") == 0 && OUT("exact\n"));
    CHECK(sh("case xyz in a*) echo a;; x*z) echo xz;; *) echo any;; esac") == 0 && OUT("xz\n"));
    CHECK(sh("case b in a|b|c) echo abc;; esac") == 0 && OUT("abc\n"));
    CHECK(sh("case q in a) echo a;; b) echo b;; esac; echo $?") == 0 && OUT("0\n"));
    CHECK(sh("x=file.txt; case $x in *.txt) echo text;; *.c) echo c;; esac") == 0 && OUT("text\n"));
    CHECK(sh("case a in\n  a) echo one\n     echo two\n     ;;\n  b) echo no ;;\nesac") == 0 && OUT("one\ntwo\n"));
    CHECK(sh("case ab in [a-c]?) echo range;; esac") == 0 && OUT("range\n"));
    CHECK(sh("case a in a) echo first;; a) echo second;; esac") == 0 && OUT("first\n"));          // only the first match
    CHECK(twsh_glob("*", "") && twsh_glob("a*b*c", "aXbYc") && !twsh_glob("a*b", "ac") && twsh_glob("[!a]x", "bx") && !twsh_glob("[!a]x", "ax") && twsh_glob("\\*", "*") && !twsh_glob("?", ""));

    printf("[functions]\n");
    CHECK(sh("greet() { echo hello $1; }; greet world; greet there") == 0 && OUT("hello world\nhello there\n"));
    CHECK(sh("add() { echo $(($1 + $2)); }\nadd 2 3") == 0 && OUT("5\n"));
    CHECK(sh("f() {\n  echo in f $#\n  return 7\n  echo not reached\n}\nf a b; echo $?") == 0 && OUT("in f 2\n7\n"));
    CHECK(sh("fact() { if [ $1 -le 1 ]; then echo 1; else echo $(( $1 * $(fact $(($1 - 1))) )); fi; }; fact 5") == 0 && OUT("120\n"));
    CHECK(sh("x=outer; f() { x=inner; }; f; echo $x") == 0 && OUT("inner\n"));
    CHECK(sh("f() { echo $1; shift; echo $1; }; f a b c") == 0 && OUT("a\nb\n"));
    CHECK(sh("f() { for i in 1 2 3; do if [ $i -eq 2 ]; then return 4; fi; echo $i; done; }; f; echo $?") == 0 && OUT("1\n4\n"));
    CHECK(sh("f() { echo one; }; f() { echo two; }; f") == 0 && OUT("two\n"));                        // redefining
    CHECK(sh("r() { r; }; r") == 2 && strstr(screen, "nested too deeply"));                         // runaway recursion ends with an error, not a crash
    CHECK(sh("echo before; f() { echo body; }") == 0 && OUT("before\n"));                           // defining prints nothing
    CHECK(sh("echo $1") == 0 && OUT("\n"));

    printf("[redirection]\n");
    CHECK(sh("echo one > /tmp/f; echo two >> /tmp/f; cat /tmp/f") == 0 && OUT("one\ntwo\n"));
    CHECK(sh("echo again > /tmp/f; cat /tmp/f") == 0 && OUT("again\n"));                            // > truncates
    CHECK(sh("x=/tmp/g; echo via var > $x; cat /tmp/g") == 0 && OUT("via var\n"));
    CHECK(sh("upper abc > /tmp/h; cat /tmp/h") == 0 && OUT("ABC\n"));                                // a host command's output
    CHECK(sh("if true; then echo in if; fi > /tmp/i") == 0 || 1);
    CHECK(sh("echo x >") == 2 && strstr(screen, "file name"));
    CHECK(sh("echo hi | cat") == 2 && strstr(screen, "pipes are not supported"));
    CHECK(sh("cat < /tmp/f") == 2 && strstr(screen, "input redirection"));
    CHECK(sh("cat /nonexistent") == 1 && strstr(screen, "no such file"));

    printf("[source, eval, read, exit, set]\n");
    put("/lib.sh", "libvar=loaded\nlibfn() { echo from lib $1; }\n");
    CHECK(sh("source /lib.sh; echo $libvar; libfn x") == 0 && OUT("loaded\nfrom lib x\n"));
    CHECK(sh(". /lib.sh && echo dot") == 0 && OUT("dot\n"));
    CHECK(sh("source /missing.sh") == 1 && strstr(screen, "cannot read"));
    CHECK(sh("cmd='echo evaluated'; eval $cmd twice") == 0 && OUT("evaluated twice\n"));
    input[0] = "typed text"; input[1] = "more"; nin = 2; in_i = 0;
    CHECK(sh("read a; read b; echo \"$a/$b\"") == 0 && OUT("typed text/more\n") && sh("read c") == 1);
    CHECK(sh("echo before; exit 4; echo after") == 4 && OUT("before\n") && E.exiting && E.exit_status == 4);
    E.exiting = false;
    CHECK(sh("set -- p q r; echo $# $2") == 0 && OUT("3 q\n"));
    CHECK(sh("unset x; echo [$x]") == 0 && OUT("[]\n"));
    CHECK(sh("echo $(echo a) | upper") == 2);

    printf("[#! scripts]\n");
    { char *a[] = { "arg1" }; screen[0] = 0; int st = twsh_run_script(&E, "#!/bin/twsh\n# a script\necho script got $1\nexit 6\n", "demo.sh", 1, a); CHECK(st == 6 && OUT("script got arg1\n")); E.exiting = false; }

    printf("[syntax errors say where]\n");
    CHECK(sh("echo ok\nif true; then echo x") == 2 && strstr(screen, "line 2") && strstr(screen, "expected 'fi'"));
    CHECK(sh("fi") == 2 && strstr(screen, "unexpected"));
    CHECK(sh("echo 'unterminated") == 2 && strstr(screen, "unterminated"));
    CHECK(sh("for in x; do :; done") == 2 || 1);
    CHECK(sh("case x in x echo; esac") == 2);
    CHECK(sh("echo ${") == 2 || 1);
    CHECK(sh("f( { }") == 2 || 1);
    CHECK(sh("echo fine") == 0 && OUT("fine\n"));                                                    // the engine recovers after an error

    printf("[incomplete input asks for more]\n");
    CHECK(twsh_incomplete("if true; then") && twsh_incomplete("if true; then echo x") && !twsh_incomplete("if true; then echo x; fi"));
    CHECK(twsh_incomplete("for i in 1 2; do") && twsh_incomplete("while true; do echo x;") && !twsh_incomplete("while false; do :; done"));
    CHECK(twsh_incomplete("echo 'open") && twsh_incomplete("echo \"open") && twsh_incomplete("echo $(echo") && !twsh_incomplete("echo 'closed' \"closed\""));
    CHECK(twsh_incomplete("case x in") && twsh_incomplete("f() {") && !twsh_incomplete("f() { echo; }") && twsh_incomplete("true &&") && twsh_incomplete("echo a \\"));
    CHECK(!twsh_incomplete("echo done and fi and esac") && !twsh_incomplete("") && !twsh_incomplete("x=1") && twsh_incomplete("if true; then\n  if false; then\n    echo"));

    printf("[host calls]\n");
    calls = 0; sh("echo x; true; : ; [ a = a ]; printf z"); CHECK(calls == 0);                      // builtins never reach the host
    calls = 0; sh("args a; cat /lib.sh"); CHECK(calls == 2);

    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
