// SPDX-License-Identifier: BSD-3-Clause
// host test of kernel/pager.c: scripted key presses against a fake 20x6 screen; checks what is on the screen after each step
#include <stdio.h>
#include <string.h>
#include "../kernel/pager.h"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static const char *script; static int spos;
static char screen[4096];                         // everything drawn since the last clear
static int clears;
static void f_put(const char *s, int st) { (void)st; strncat(screen, s, sizeof screen - strlen(screen) - 1); }
static void f_clear(void) { screen[0] = 0; clears++; }
static int f_key(void) { if (!script[spos]) return 27; return (unsigned char)script[spos++]; }            // out of script: Esc (quits the pager, cancels a prompt) so a bug cannot hang the test
static int f_nb(void) { return script[spos] ? (unsigned char)script[spos++] : 0; }

static const pager_env_t env = { 20, 6, f_put, f_clear, f_key, f_nb };
static const char text[] = "\x01Title\nline 1\nline 2\nline 3\nline 4\nfind me here\nline 6\nline 7\nline 8\nline 9\nline 10\nthe end\n";
// 12 lines: 5 visible per screen (6 rows, one is the status bar), so maxtop = 7

static int run(const char *keys) { script = keys; spos = 0; screen[0] = 0; return pager_run(&env, "t(1)", text); }
// the first visible line after the session: re-run the keys without the final quit and look at the last drawn screen
static char last[4096];
static int f_key_rec(void) { if (!script[spos]) strcpy(last, screen); return f_key(); }
static const char *top_after(const char *keys) {
    static const pager_env_t e2 = { 20, 6, f_put, f_clear, f_key_rec, f_nb };
    script = keys; spos = 0; screen[0] = 0; last[0] = 0; pager_run(&e2, "t(1)", text);
    return last;
}

int main(void) {
    CHECK(strstr(top_after(""), "Title") != NULL);                      // starts at the top
    CHECK(strstr(top_after("jjj"), "line 3") && !strstr(top_after("jjj"), "Title"));   // j scrolls
    CHECK(strstr(top_after("\x1b[B\x1b[B"), "line 2") && !strstr(top_after("\x1b[B\x1b[B"), "Title"));   // down arrow x2: top is "line 2"
    CHECK(strstr(top_after("\x1b[B\x1b[B\x1b[A"), "line 1"));            // up arrow
    CHECK(strstr(top_after(" "), "line 4") && !strstr(top_after(" "), "line 3"));        // space: one screen (5 rows) less one line of overlap
    CHECK(strstr(top_after("\x1b[6~"), "line 4"));                        // Page Down
    CHECK(strstr(top_after("\x1b[6~\x1b[5~"), "Title"));                  // Page Up goes back
    CHECK(strstr(top_after("G"), "the end") && strstr(top_after("G"), "(END)"));          // G = bottom
    CHECK(strstr(top_after("Gg"), "Title"));                              // g = top
    CHECK(strstr(top_after("\x1b[F"), "the end") && strstr(top_after("\x1b[H"), "Title"));   // End and Home
    CHECK(strstr(top_after("jjjjjjjjjjjjjjjjjjjj"), "the end"));         // cannot scroll past the end
    CHECK(strstr(top_after("kkkk"), "Title"));                            // nor above the start
    CHECK(strstr(top_after("/find\n"), "find me here"));                  // search scrolls to the match
    CHECK(strstr(top_after("/line 1\nn"), "line 10") != NULL);            // n: next match after the first
    CHECK(strstr(top_after("/zzz\n"), "pattern not found"));
    CHECK(strstr(top_after(":7\n"), "line 6"));                           // :N goes to line N
    CHECK(strstr(top_after(":x"), "unknown") == NULL);                   // incomplete command: still in the prompt, no crash
    // leaving: q, :q Enter, a lone Esc, all return 0 right away and clear the screen
    clears = 0; CHECK(run("q") == 0 && clears >= 2);        // one clear to draw, one when leaving
    CHECK(run(":q\n") == 0);
    CHECK(run("\x1b") == 0);
    CHECK(run("jj:q!\n") == 0);
    // an unknown escape sequence does nothing, the pager keeps going (then the script ends with q)
    CHECK(strstr(top_after("\x1b[Zj"), "line 1"));
    // the help screen returns to the text on any key
    CHECK(strstr(top_after("hx"), "Title"));
    // status bar shows position
    CHECK(strstr(top_after("j"), "lines 2-6/12"));
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
