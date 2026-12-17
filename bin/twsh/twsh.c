// SPDX-License-Identifier: BSD-3-Clause
// twsh - the Twilight shell, in Ring 3. Everything goes through fork/execve/pipe/dup2/wait4 like any Unix shell.
//   twsh            interactive (raw-mode line editor: history, arrows, trailing cursor)       twsh -c 'cmd'     twsh file
//   configuration:  /etc/twshrc then ~/.twshrc, one command per line:
//     alias ll='ls -l'      export NAME=value      set prompt '\u@\h \w \$ '      set trail on|off      set trailchar '_'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <agni.h>

#define MAXARG 64
#define MAXCMD 16
#define MAXLINE 512
#define HIST 64
static struct { char n[24], v[128]; } alias[32];
static char prompt_fmt[128] = "\\u@\\h \\w \\$ ";
static int trail_on = 1;
static char trail_glyph[8] = "_";
static int status;
static int interactive;
static char hist[HIST][MAXLINE];
static int nhist;

typedef struct { char *argv[MAXARG]; int argc; char *in, *out; int append; } cmd_t;

// ---------- configuration ----------
static void add_alias(const char *n, const char *v) {
    for (int i = 0; i < 32; i++) if (!strcmp(alias[i].n, n)) { snprintf(alias[i].v, sizeof alias[i].v, "%s", v); return; }
    for (int i = 0; i < 32; i++) if (!alias[i].n[0]) { snprintf(alias[i].n, sizeof alias[i].n, "%s", n); snprintf(alias[i].v, sizeof alias[i].v, "%s", v); return; }
}
static const char *find_alias(const char *n) { for (int i = 0; i < 32; i++) if (alias[i].n[0] && !strcmp(alias[i].n, n)) return alias[i].v; return 0; }
static char *unquote(char *s) { size_t n = strlen(s); if (n >= 2 && (s[0] == '\'' || s[0] == '"') && s[n - 1] == s[0]) { s[n - 1] = 0; return s + 1; } return s; }
static int run_line(char *line);
static int in_alias;

static void source(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) return;
    char l[MAXLINE];
    while (fgets(l, sizeof l, f)) { size_t n = strlen(l); while (n && (l[n - 1] == '\n' || l[n - 1] == '\r')) l[--n] = 0; run_line(l); }
    fclose(f);
}
static void load_rc(void) {
    source("/etc/twshrc");
    const char *home = getenv("HOME"); char p[160];
    if (home) { snprintf(p, sizeof p, "%s/.twshrc", home); source(p); }
}

// ---------- tokenizer ----------
static char *expand(const char *w, char *out, size_t cap) {
    size_t o = 0;
    for (const char *p = w; *p && o + 1 < cap; p++) {
        if (*p == '\001' && p[1]) { out[o++] = *++p; continue; }
        if (*p == '~' && p == w && (p[1] == 0 || p[1] == '/')) { const char *h = getenv("HOME"); if (h) { for (; *h && o + 1 < cap; h++) out[o++] = *h; continue; } }
        if (*p == '$' && (p[1] == '?' || p[1] == '_' || (p[1] >= 'A' && p[1] <= 'Z') || (p[1] >= 'a' && p[1] <= 'z'))) {
            char name[48]; size_t n = 0; const char *v;
            if (p[1] == '?') { snprintf(name, sizeof name, "%d", status); v = name; p++; }
            else { p++; while ((*p == '_' || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) && n < sizeof name - 1) name[n++] = *p++; name[n] = 0; p--; v = getenv(name); }
            if (v) for (; *v && o + 1 < cap; v++) out[o++] = *v;
            continue;
        }
        out[o++] = *p;
    }
    out[o] = 0; return out;
}
// splits one pipeline (no ';' or '&' inside) into commands. returns the number of commands, -1 on a syntax error
static char wordbuf[MAXLINE * 2];
static int parse(char *line, cmd_t *c) {
    int nc = 0; char *p = line; size_t wb = 0;
    memset(&c[0], 0, sizeof c[0]);
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '|') { if (!c[nc].argc || ++nc >= MAXCMD) return -1; memset(&c[nc], 0, sizeof c[nc]); p++; continue; }
        int redir = 0;
        if (*p == '<') { redir = 1; p++; } else if (*p == '>') { redir = 2; p++; if (*p == '>') { redir = 3; p++; } }
        while (*p == ' ' || *p == '\t') p++;
        char raw[MAXLINE]; size_t n = 0; char q = 0;
        while (*p && (q || (*p != ' ' && *p != '\t' && *p != '|' && *p != '<' && *p != '>'))) {
            if (q) { if (*p == q) { q = 0; p++; continue; } }
            else if (*p == '\'' || *p == '"') { q = *p; p++; continue; }
            if (q == '\'' && (*p == '$' || *p == '~') && n < sizeof raw - 2) raw[n++] = '\001';       // no expansion inside single quotes
            if (n < sizeof raw - 1) raw[n++] = *p;
            p++;
        }
        raw[n] = 0;
        if (!n && !redir) continue;
        char *w = wordbuf + wb; if (wb + n * 2 + 2 > sizeof wordbuf) return -1;
        expand(raw, w, sizeof wordbuf - wb); wb += strlen(w) + 1;
        if (redir == 1) c[nc].in = w; else if (redir == 2 || redir == 3) { c[nc].out = w; c[nc].append = redir == 3; }
        else if (redir == 0) { if (c[nc].argc >= MAXARG - 1) return -1; c[nc].argv[c[nc].argc++] = w; }
        if (redir && !n) return -1;
    }
    if (!c[nc].argc) return nc ? -1 : 0;
    return nc + 1;
}

// ---------- builtins ----------
static int builtin(cmd_t *c) {
    char **a = c->argv; const char *n = a[0];
    if (!strcmp(n, "cd")) {
        const char *d = c->argc > 1 ? a[1] : getenv("HOME"); if (!d) d = "/";
        if (chdir(d)) { fprintf(stderr, "cd: %s: %s\n", d, strerror(errno)); return 1; } return 0;
    }
    if (!strcmp(n, "exit")) { exit(c->argc > 1 ? atoi(a[1]) : status); }
    if (!strcmp(n, "pwd")) { char b[256]; if (getcwd(b, sizeof b)) puts(b); return 0; }
    if (!strcmp(n, "echo")) { int i = 1, nl = 1; if (c->argc > 1 && !strcmp(a[1], "-n")) { nl = 0; i = 2; } for (; i < c->argc; i++) { fputs(a[i], stdout); if (i + 1 < c->argc) putchar(' '); } if (nl) putchar('\n'); fflush(stdout); return 0; }
    if (!strcmp(n, "export")) { for (int i = 1; i < c->argc; i++) { char *eq = strchr(a[i], '='); if (eq) { *eq = 0; setenv(a[i], eq + 1, 1); *eq = '='; } } return 0; }
    if (!strcmp(n, "alias")) {
        if (c->argc == 1) { for (int i = 0; i < 32; i++) if (alias[i].n[0]) printf("alias %s='%s'\n", alias[i].n, alias[i].v); return 0; }
        for (int i = 1; i < c->argc; i++) { char *eq = strchr(a[i], '='); if (eq) { *eq = 0; add_alias(a[i], unquote(eq + 1)); *eq = '='; } }
        return 0;
    }
    if (!strcmp(n, "unalias")) { for (int i = 1; i < c->argc; i++) for (int j = 0; j < 32; j++) if (!strcmp(alias[j].n, a[i])) alias[j].n[0] = 0; return 0; }
    if (!strcmp(n, "set")) {
        if (c->argc >= 3 && !strcmp(a[1], "prompt")) { snprintf(prompt_fmt, sizeof prompt_fmt, "%s", a[2]); return 0; }
        if (c->argc >= 3 && !strcmp(a[1], "trail")) { trail_on = !strcmp(a[2], "on"); return 0; }
        if (c->argc >= 3 && !strcmp(a[1], "trailchar")) { snprintf(trail_glyph, sizeof trail_glyph, "%s", a[2]); return 0; }
        fprintf(stderr, "set: prompt STRING | trail on|off | trailchar CHAR\n"); return 1;
    }
    if (!strcmp(n, "source") || !strcmp(n, ".")) { if (c->argc > 1) source(a[1]); return 0; }
    if (!strcmp(n, "clear")) { fputs("\033[2J\033[H", stdout); fflush(stdout); return 0; }
    if (!strcmp(n, "history")) { for (int i = 0; i < nhist; i++) printf("%4d  %s\n", i + 1, hist[i]); return 0; }
    if (!strcmp(n, "true")) return 0;
    if (!strcmp(n, "false")) return 1;
    if (!strcmp(n, "help")) { puts("twsh builtins: cd exit pwd echo export alias unalias set source clear history help\n  | pipes, < > >> redirection, ; and & separators, $VAR $? ~ expansion\n  config: /etc/twshrc and ~/.twshrc   (set prompt/trail/trailchar, alias, export)"); return 0; }
    return -1;
}

// ---------- running ----------
static void tty_fg(pid_t p) { if (interactive) { int pid = p; ioctl(0, TIOCSPGRP, &pid); } }
static int run_pipeline(cmd_t *c, int nc, int bg) {
    if (nc == 1 && !c[0].in && !c[0].out) {
        const char *al = in_alias ? 0 : find_alias(c[0].argv[0]);
        if (al) {                                            // one level of alias expansion: the alias text, then the rest of the words
            char l[MAXLINE]; snprintf(l, sizeof l, "%s", al);
            for (int i = 1; i < c[0].argc; i++) { strncat(l, " ", sizeof l - strlen(l) - 1); strncat(l, c[0].argv[i], sizeof l - strlen(l) - 1); }
            in_alias = 1; int r = run_line(l); in_alias = 0; return r;
        }
        int r = builtin(&c[0]); if (r >= 0) return r;
    }
    pid_t pids[MAXCMD]; int prev = -1;
    for (int i = 0; i < nc; i++) {
        int pfd[2] = { -1, -1 };
        if (i + 1 < nc && pipe(pfd)) { perror("pipe"); return 1; }
        fflush(stdout);
        pid_t p = fork();
        if (p < 0) { perror("fork"); return 1; }
        if (!p) {
            if (prev >= 0) { dup2(prev, 0); close(prev); }
            if (pfd[1] >= 0) { dup2(pfd[1], 1); close(pfd[0]); close(pfd[1]); }
            if (c[i].in) { int fd = open(c[i].in, O_RDONLY); if (fd < 0) { fprintf(stderr, "twsh: %s: %s\n", c[i].in, strerror(errno)); _exit(1); } dup2(fd, 0); close(fd); }
            if (c[i].out) { int fd = open(c[i].out, O_WRONLY | O_CREAT | (c[i].append ? O_APPEND : O_TRUNC), 0644); if (fd < 0) { fprintf(stderr, "twsh: %s: %s\n", c[i].out, strerror(errno)); _exit(1); } dup2(fd, 1); close(fd); }
            int r = builtin(&c[i]); if (r >= 0) { fflush(stdout); _exit(r); }
            execvp(c[i].argv[0], c[i].argv);
            fprintf(stderr, "twsh: %s: %s\n", c[i].argv[0], errno == ENOENT ? "command not found" : strerror(errno));
            _exit(errno == ENOENT ? 127 : 126);
        }
        pids[i] = p;
        if (prev >= 0) close(prev);
        if (pfd[1] >= 0) close(pfd[1]);
        prev = pfd[0];
    }
    if (bg) { printf("[%d]\n", pids[nc - 1]); return 0; }
    tty_fg(pids[nc - 1]);
    int st = 0;
    for (int i = 0; i < nc; i++) { int s; if (waitpid(pids[i], &s, 0) >= 0 && i == nc - 1) st = s; }
    tty_fg(getpid());
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return WEXITSTATUS(st);
}
// ';' and '&' separate pipelines (quotes respected)
static int run_line(char *line) {
    char *p = line; int rc = 0;
    while (*p) {
        char *s = p; char q = 0; int bg = 0;
        while (*p) { if (q) { if (*p == q) q = 0; } else if (*p == '\'' || *p == '"') q = *p; else if (*p == ';') break; else if (*p == '&') { bg = 1; break; } else if (*p == '#' && (p == line || p[-1] == ' ')) { *p = 0; break; } p++; }
        char sep = *p; if (sep) { *p++ = 0; }
        cmd_t c[MAXCMD]; int nc = parse(s, c);
        if (nc < 0) { fprintf(stderr, "twsh: syntax error\n"); status = rc = 2; }
        else if (nc > 0) { status = rc = run_pipeline(c, nc, bg && sep == '&'); }
        if (!sep) break;
    }
    return rc;
}

// ---------- interactive line editor ----------
static struct termios saved_tio;
static int plen_cache;
static void pputc(int c) { putchar(c); plen_cache++; }
static void pputs(const char *t) { for (; *t; t++) pputc(*t); }
static void prompt_print(void) {
    struct utsname u; char host[65] = "vesper"; if (!uname(&u)) snprintf(host, sizeof host, "%s", u.nodename);
    const char *user = getenv("USER"); if (!user) user = "root";
    char cwd[128]; if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "?");
    const char *home = getenv("HOME"); char shown[160]; snprintf(shown, sizeof shown, "%s", cwd);
    if (home && !strncmp(cwd, home, strlen(home)) && (cwd[strlen(home)] == 0 || cwd[strlen(home)] == '/')) snprintf(shown, sizeof shown, "~%s", cwd + strlen(home));
    for (const char *f = prompt_fmt; *f; f++) {
        if (*f != '\\' || !f[1]) { pputc(*f); continue; }
        f++;
        if (*f == 'u') pputs(user); else if (*f == 'h') pputs(host); else if (*f == 'w') pputs(shown);
        else if (*f == '$') pputc(getuid() ? '$' : '#'); else if (*f == 'n') { putchar('\n'); plen_cache = 0; } else pputc(*f);
    }
}
static int cur_row;                                  // the terminal row of the cursor, counted from the first row of the line being edited
static int term_cols = 80;
static void redraw(const char *buf, int len, int pos) {
    if (cur_row) printf("\033[%dA", cur_row);
    fputs("\r", stdout);
    plen_cache = 0; prompt_print();
    fwrite(buf, 1, (size_t)len, stdout);
    int gl = 0;
    if (trail_on) { gl = (int)strlen(trail_glyph); fputs("\033[2m", stdout); fputs(trail_glyph, stdout); fputs("\033[0m", stdout); }
    fputs("\033[J", stdout);                          // clear what an older, longer version of the line left behind
    int end = plen_cache + len + gl, endrow = end / term_cols;
    int target = plen_cache + pos, trow = target / term_cols, tcol = target % term_cols;
    if (endrow > trow) printf("\033[%dA", endrow - trow);
    fputs("\r", stdout); if (tcol) printf("\033[%dC", tcol);
    cur_row = trow;
    fflush(stdout);
}
static int readkey(void) { unsigned char c; ssize_t n = read(0, &c, 1); return n == 1 ? c : -1; }
// returns the length, -1 at end of input
static int edit_line(char *buf, int cap) {
    int len = 0, pos = 0, hi = nhist; buf[0] = 0;
    struct termios t = saved_tio; t.c_lflag &= ~(unsigned)(ICANON | ECHO | ISIG); t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0; tcsetattr(0, TCSANOW, &t);
    redraw(buf, len, pos);
    for (;;) {
        int c = readkey();
        if (c < 0 || (c == 4 && !len)) { tcsetattr(0, TCSANOW, &saved_tio); return -1; }
        if (c == '\r' || c == '\n') { buf[len] = 0; redraw(buf, len, len); fputs("\033[K", stdout); putchar('\n'); cur_row = 0; fflush(stdout); break; }
        if (c == 3) { redraw(buf, len, len); fputs("^C\n", stdout); cur_row = 0; len = pos = 0; buf[0] = 0; redraw(buf, len, pos); continue; }
        if (c == 12) { fputs("\033[2J\033[H", stdout); redraw(buf, len, pos); continue; }
        if (c == 21) { len = pos = 0; buf[0] = 0; }
        else if (c == 1) pos = 0; else if (c == 5) pos = len;
        else if (c == 127 || c == 8) { if (pos) { memmove(buf + pos - 1, buf + pos, (size_t)(len - pos)); pos--; len--; } }
        else if (c == 27) {
            int k = readkey(); if (k != '[' && k != 'O') continue;
            k = readkey();
            if (k == 'A') { if (hi > 0) { hi--; len = pos = (int)strlen(strcpy(buf, hist[hi])); } }
            else if (k == 'B') { if (hi < nhist) { hi++; if (hi == nhist) len = pos = 0, buf[0] = 0; else len = pos = (int)strlen(strcpy(buf, hist[hi])); } }
            else if (k == 'C') { if (pos < len) pos++; } else if (k == 'D') { if (pos) pos--; }
            else if (k == 'H') pos = 0; else if (k == 'F') pos = len;
            else if (k >= '0' && k <= '9') { int k2 = readkey(); if (k2 == '~') { if (k == '3' && pos < len) { memmove(buf + pos, buf + pos + 1, (size_t)(len - pos - 1)); len--; } else if (k == '1') pos = 0; else if (k == '4') pos = len; } }
        }
        else if (c >= 32 && c < 127 && len < cap - 1) { memmove(buf + pos + 1, buf + pos, (size_t)(len - pos)); buf[pos++] = (char)c; len++; }
        buf[len] = 0;
        redraw(buf, len, pos);
    }
    tcsetattr(0, TCSANOW, &saved_tio);
    return len;
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "-c")) { load_rc(); char l[MAXLINE]; snprintf(l, sizeof l, "%s", argv[2]); return run_line(l); }
    FILE *in = stdin;
    if (argc > 1 && strcmp(argv[1], "-l")) { in = fopen(argv[1], "r"); if (!in) { fprintf(stderr, "twsh: %s: %s\n", argv[1], strerror(errno)); return 127; } }
    interactive = in == stdin && isatty(0);
    load_rc();
    if (interactive) { tcgetattr(0, &saved_tio); struct winsize ws; if (ioctl(0, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 10) term_cols = ws.ws_col; }
    char line[MAXLINE];
    for (;;) {
        int n;
        if (interactive) n = edit_line(line, sizeof line);
        else { if (!fgets(line, sizeof line, in)) break; n = (int)strlen(line); while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0; }
        if (n < 0) { if (interactive) putchar('\n'); break; }
        if (!n) continue;
        if (interactive) { if (nhist == HIST) { memmove(hist[0], hist[1], sizeof hist[0] * (HIST - 1)); nhist--; } snprintf(hist[nhist++], MAXLINE, "%s", line); }
        run_line(line);
    }
    return status;
}
