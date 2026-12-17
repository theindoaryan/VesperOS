// SPDX-License-Identifier: BSD-3-Clause
// twsh scripting engine. It executes while it parses: a construct that must not run (the untaken branch of an if, the rest of a
// list after `break`) is parsed in "dry" mode and skipped; a loop remembers where its body starts and runs it again. No syntax tree.
#include "twsh_script.h"
#include "string.h"

#define NFRAMES   32
#define RAW_MAX   1024
#define FPOOL     768
#define TOK_MAX   256
#define CAP_BUFS  8
#define CAP_SIZE  2048
#define LOOP_MAX  1000000

enum { FL_NONE, FL_BREAK, FL_CONTINUE, FL_RETURN, FL_EXIT };
enum { T_END, T_NL, T_SEMI, T_DSEMI, T_AMP, T_AND, T_OR, T_PIPE, T_LP, T_RP, T_GT, T_GTGT, T_LT, T_WORD, T_BAD };
typedef struct { int k; char text[TOK_MAX]; } tok_t;
typedef struct { twsh_env_t *e; const char *p, *start; } S_t;

typedef struct { char raw[RAW_MAX]; int rawn; char pool[FPOOL]; int pn; char *w[TW_WORDS]; int nw; bool used; } frame_t;
static frame_t frames[NFRAMES];
static char capbufs[CAP_BUFS][CAP_SIZE];
static int capuse;

// ------------------------------------------------------------------ small helpers

static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static bool is_name_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_name_char(char c) { return is_name_start(c) || (c >= '0' && c <= '9'); }
static bool valid_name(const char *s) { if (!is_name_start(*s)) return false; for (; *s; s++) if (!is_name_char(*s)) return false; return true; }

static int fail(S_t *s, const char *msg) {
    twsh_env_t *e = s->e;
    if (!e->failed) {
        e->failed = true;
        int line = 1; for (const char *q = s->start; q < s->p && *q; q++) if (*q == '\n') line++;
        char num[12]; k_itoa((u32)line, num, 10);
        k_strcpy(e->err, "line "); k_strcat(e->err, num); k_strcat(e->err, ": "); 
        size_t n = k_strlen(e->err), m = k_strlen(msg); if (m > sizeof e->err - n - 1) m = sizeof e->err - n - 1;
        k_memcpy(e->err + n, msg, m); e->err[n + m] = 0;
    }
    return 2;
}

// ------------------------------------------------------------------ variables

static int var_index(const twsh_env_t *e, const char *name) { for (int i = 0; i < TW_VARS; i++) if (e->vars[i].used && k_streq(e->vars[i].name, name)) return i; return -1; }
const char *twsh_get(const twsh_env_t *e, const char *name) { int i = var_index(e, name); return i < 0 ? NULL : e->vars[i].val; }
int twsh_set(twsh_env_t *e, const char *name, const char *value) {
    int i = var_index(e, name);
    if (i < 0) { for (i = 0; i < TW_VARS && e->vars[i].used; i++) ; if (i == TW_VARS || k_strlen(name) >= TW_NAME) return -1; e->vars[i].used = true; k_strcpy(e->vars[i].name, name); }
    size_t n = k_strlen(value); if (n >= TW_VAL) n = TW_VAL - 1;
    k_memcpy(e->vars[i].val, value, n); e->vars[i].val[n] = 0;
    return 0;
}
static void unset_var(twsh_env_t *e, const char *name) { int i = var_index(e, name); if (i >= 0) e->vars[i].used = false; }

static void itoa_s(int v, char *out) { if (v < 0) { *out++ = '-'; v = -v; } k_itoa((u32)v, out, 10); }

// value of a parameter name (specials included) into tmp, NULL if unset
static const char *param(twsh_env_t *e, const char *name, char *tmp) {
    if (!k_strcmp(name, "?")) { itoa_s(e->status, tmp); return tmp; }
    if (!k_strcmp(name, "#")) { itoa_s(e->npos, tmp); return tmp; }
    if (!k_strcmp(name, "0")) return e->arg0;
    if (name[0] >= '1' && name[0] <= '9' && !name[1]) { int i = name[0] - '1'; return i < e->npos ? e->pos[i] : NULL; }
    return twsh_get(e, name);
}

// ------------------------------------------------------------------ lexer

static const char *skip_blank(const char *p) {
    for (;;) {
        if (is_blank(*p)) p++;
        else if (*p == '\\' && p[1] == '\n') p += 2;
        else if (*p == '#') { while (*p && *p != '\n') p++; }
        else return p;
    }
}

static const char *skip_paren(const char *p);
static const char *skip_quoted(const char *p) {              // p at an opening ' or ", returns after the closing one, NULL if missing
    char q = *p++;
    while (*p && *p != q) {
        if (q == '"' && *p == '\\' && p[1]) p++;
        else if (q == '"' && p[0] == '$' && p[1] == '(') { p = skip_paren(p + 1); if (!p) return NULL; continue; }
        p++;
    }
    return *p ? p + 1 : NULL;
}
static const char *skip_paren(const char *p) {                // p at '(' of $( or $((, returns after the matching ')'
    int depth = 0;
    for (; *p; p++) {
        if (*p == '\'' || *p == '"') { p = skip_quoted(p); if (!p) return NULL; p--; }
        else if (*p == '\\' && p[1]) p++;
        else if (*p == '(') depth++;
        else if (*p == ')') { if (--depth == 0) return p + 1; }
    }
    return NULL;
}

static const char *lex(const char *p, tok_t *t) {
    p = skip_blank(p);
    t->text[0] = 0;
    switch (*p) {
        case 0:    t->k = T_END; return p;
        case '\n': t->k = T_NL; return p + 1;
        case ';':  if (p[1] == ';') { t->k = T_DSEMI; return p + 2; } t->k = T_SEMI; return p + 1;
        case '&':  if (p[1] == '&') { t->k = T_AND; return p + 2; } t->k = T_AMP; return p + 1;
        case '|':  if (p[1] == '|') { t->k = T_OR; return p + 2; } t->k = T_PIPE; return p + 1;
        case '(':  t->k = T_LP; return p + 1;
        case ')':  t->k = T_RP; return p + 1;
        case '>':  if (p[1] == '>') { t->k = T_GTGT; return p + 2; } t->k = T_GT; return p + 1;
        case '<':  t->k = T_LT; return p + 1;
    }
    const char *q = p;
    while (*q && !is_blank(*q) && *q != '\n' && *q != ';' && *q != '&' && *q != '|' && *q != '(' && *q != ')' && *q != '<' && *q != '>') {
        if (*q == '\'' || *q == '"') { q = skip_quoted(q); if (!q) { t->k = T_BAD; return p + k_strlen(p); } }
        else if (*q == '$' && q[1] == '(') { q = skip_paren(q + 1); if (!q) { t->k = T_BAD; return p + k_strlen(p); } }
        else if (*q == '$' && q[1] == '{') { while (*q && *q != '}') q++; if (!*q) { t->k = T_BAD; return p + k_strlen(p); } q++; }
        else if (*q == '`') { q++; while (*q && *q != '`') q++; if (!*q) { t->k = T_BAD; return p + k_strlen(p); } q++; }
        else if (*q == '\\' && q[1]) q += 2;
        else q++;
    }
    size_t n = (size_t)(q - p);
    if (n >= TOK_MAX) { t->k = T_BAD; return q; }
    k_memcpy(t->text, p, n); t->text[n] = 0; t->k = T_WORD;
    return q;
}

static bool is_stop(const char *w) {
    return !k_strcmp(w, "then") || !k_strcmp(w, "else") || !k_strcmp(w, "elif") || !k_strcmp(w, "fi") || !k_strcmp(w, "do") || !k_strcmp(w, "done") || !k_strcmp(w, "esac") || !k_strcmp(w, "}");
}

// consumes the keyword `kw` (after newlines and ;) or fails
static int expect(S_t *s, const char *kw) {
    for (;;) {
        tok_t t; const char *np = lex(s->p, &t);
        if (t.k == T_NL || t.k == T_SEMI) { s->p = np; continue; }
        if (t.k == T_WORD && !k_strcmp(t.text, kw)) { s->p = np; return 0; }
        char m[48] = "expected '"; k_strcat(m, kw); k_strcat(m, "'"); return fail(s, m);
    }
}
static void skip_nl(S_t *s) { for (;;) { tok_t t; const char *np = lex(s->p, &t); if (t.k != T_NL) return; s->p = np; } }

// ------------------------------------------------------------------ output capture

static void emit(twsh_env_t *e, const char *str) {
    if (!e->cap) { e->h->puts(e->h->ctx, str); return; }
    for (; *str && e->cap_len + 1 < e->cap_max; str++) e->cap[e->cap_len++] = *str;
    e->cap[e->cap_len] = 0;
}
typedef struct { char *buf; int len, max; } capsave_t;
static capsave_t cap_begin(twsh_env_t *e, char *buf, int max) { capsave_t o = { e->cap, e->cap_len, e->cap_max }; e->cap = buf; e->cap_len = 0; e->cap_max = max; buf[0] = 0; return o; }
static void cap_end(twsh_env_t *e, capsave_t o) { e->cap = o.buf; e->cap_len = o.len; e->cap_max = o.max; }

// ------------------------------------------------------------------ arithmetic: $((1 + 2 * x)), 32-bit integers

typedef struct { const char *p; twsh_env_t *e; bool err; } ar_t;
static void ar_ws(ar_t *a) { while (is_blank(*a->p)) a->p++; }
static int ar_expr(ar_t *a);
static int ar_atom(ar_t *a) {
    ar_ws(a);
    if (*a->p == '(') { a->p++; int v = ar_expr(a); ar_ws(a); if (*a->p == ')') a->p++; else a->err = true; return v; }
    if (*a->p == '-') { a->p++; return -ar_atom(a); }
    if (*a->p == '+') { a->p++; return ar_atom(a); }
    if (*a->p == '!') { a->p++; return !ar_atom(a); }
    if (*a->p >= '0' && *a->p <= '9') { int v = 0; while (*a->p >= '0' && *a->p <= '9') v = v * 10 + (*a->p++ - '0'); return v; }
    if (is_name_start(*a->p)) {
        char n[TW_NAME]; int i = 0; while (is_name_char(*a->p) && i < TW_NAME - 1) n[i++] = *a->p++; n[i] = 0;
        char tmp[16]; const char *v = param(a->e, n, tmp); int r = 0, neg = 0;
        if (v) { if (*v == '-') { neg = 1; v++; } while (*v >= '0' && *v <= '9') r = r * 10 + (*v++ - '0'); }
        return neg ? -r : r;
    }
    a->err = true; return 0;
}
static int ar_mul(ar_t *a) {
    int v = ar_atom(a);
    for (;;) { ar_ws(a); char c = *a->p;
        if (c == '*') { a->p++; v = v * ar_atom(a); }
        else if (c == '/' || c == '%') { a->p++; int r = ar_atom(a); if (r == 0) { a->err = true; return 0; } v = c == '/' ? v / r : v % r; }
        else return v; }
}
static int ar_add(ar_t *a) {
    int v = ar_mul(a);
    for (;;) { ar_ws(a); char c = *a->p;
        if ((c == '+' || c == '-') && a->p[1] != '=') { a->p++; int r = ar_mul(a); v = c == '+' ? v + r : v - r; } else return v; }
}
static int ar_cmp(ar_t *a) {
    int v = ar_add(a);
    for (;;) { ar_ws(a); const char *p = a->p; int r;
        if (p[0] == '=' && p[1] == '=') { a->p += 2; r = ar_add(a); v = v == r; }
        else if (p[0] == '!' && p[1] == '=') { a->p += 2; r = ar_add(a); v = v != r; }
        else if (p[0] == '<' && p[1] == '=') { a->p += 2; r = ar_add(a); v = v <= r; }
        else if (p[0] == '>' && p[1] == '=') { a->p += 2; r = ar_add(a); v = v >= r; }
        else if (p[0] == '<') { a->p++; r = ar_add(a); v = v < r; }
        else if (p[0] == '>') { a->p++; r = ar_add(a); v = v > r; }
        else return v; }
}
static int ar_and(ar_t *a) {
    int v = ar_cmp(a);
    for (;;) { ar_ws(a); if (a->p[0] == '&' && a->p[1] == '&') { a->p += 2; int r = ar_cmp(a); v = v && r; } else return v; }
}
static int ar_expr(ar_t *a) {
    int v = ar_and(a);
    for (;;) { ar_ws(a); if (a->p[0] == '|' && a->p[1] == '|') { a->p += 2; int r = ar_and(a); v = v || r; } else return v; }
}

// ------------------------------------------------------------------ expansion

typedef struct {
    S_t *s; frame_t *f; bool split;
    char cur[TOK_MAX * 2]; int cl; bool have;      // the field being built; have: a quote was seen, so an empty field still counts
    char *out; int outmax;                          // single-string mode
} xp_t;

static int run_sub(twsh_env_t *e, const char *text);

static void xp_put(xp_t *x, char c) { if (x->cl + 1 < (int)sizeof x->cur) x->cur[x->cl++] = c; }
static void xp_flush(xp_t *x) {
    if (!x->f) return;
    if (x->cl == 0 && !x->have) return;
    x->cur[x->cl] = 0;
    if (x->f->nw >= TW_WORDS || x->f->pn + x->cl + 1 > FPOOL) { fail(x->s, "too many words"); return; }
    char *d = x->f->pool + x->f->pn; k_memcpy(d, x->cur, (size_t)x->cl + 1); x->f->pn += x->cl + 1;
    x->f->w[x->f->nw++] = d; x->cl = 0; x->have = false;
}
static void xp_text(xp_t *x, const char *t, bool quoted) {
    for (; *t; t++) {
        if (!quoted && x->split && (*t == ' ' || *t == '\t' || *t == '\n')) xp_flush(x);
        else xp_put(x, *t);
    }
}

static frame_t *frame_take(S_t *s) {
    for (int i = 0; i < NFRAMES; i++) if (!frames[i].used) { frames[i].used = true; frames[i].rawn = frames[i].pn = frames[i].nw = 0; return &frames[i]; }
    fail(s, "nested too deeply"); return NULL;
}
static void frame_free(frame_t *f) { if (f) f->used = false; }

// $( ... ) and `...`: runs the text, result without trailing newlines
static void subst(S_t *s, const char *body, int len, char *res, int max) {
    twsh_env_t *e = s->e;
    res[0] = 0;
    if (len >= RAW_MAX || capuse >= CAP_BUFS || e->depth >= TW_DEPTH) { fail(s, "substitution too deep or too long"); return; }
    char text[RAW_MAX]; k_memcpy(text, body, (size_t)len); text[len] = 0;
    char *buf = capbufs[capuse++];
    capsave_t sv = cap_begin(e, buf, CAP_SIZE);
    e->depth++;
    int st = run_sub(e, text);
    e->depth--;
    e->status = st;
    int n = e->cap_len; while (n > 0 && buf[n - 1] == '\n') n--;
    if (n >= max) n = max - 1;
    k_memcpy(res, buf, (size_t)n); res[n] = 0;
    cap_end(e, sv);
    capuse--;
}

static void expand_param(xp_t *x, const char *spec, int len, bool dq);

// expands the raw word `raw` into x (fields in x->f when splitting, else one string in x->out)
static void expand_raw(xp_t *x, const char *raw) {
    S_t *s = x->s; twsh_env_t *e = s->e;
    bool dq = false;
    for (const char *p = raw; *p && !e->failed; ) {
        char c = *p;
        if (c == '\\' && p[1]) { if (dq && !(p[1] == '$' || p[1] == '"' || p[1] == '\\' || p[1] == '`')) xp_put(x, '\\'); xp_put(x, p[1]); x->have = true; p += 2; continue; }
        if (c == '\'' && !dq) { x->have = true; p++; while (*p && *p != '\'') xp_put(x, *p++); if (*p) p++; continue; }
        if (c == '"') { dq = !dq; x->have = true; p++; continue; }
        if (c == '`' ) {
            const char *q = p + 1; while (*q && *q != '`') q++;
            char r[CAP_SIZE]; subst(s, p + 1, (int)(q - p - 1), r, sizeof r); xp_text(x, r, dq); p = *q ? q + 1 : q; continue;
        }
        if (c == '$') {
            if (p[1] == '(' && p[2] == '(') {
                const char *q = skip_paren(p + 1);
                if (!q) { fail(s, "unterminated $(("); return; }
                char raw_ex[200], ex[200]; int n = (int)(q - (p + 3)) - 2; if (n < 0) n = 0; if (n >= (int)sizeof raw_ex) n = (int)sizeof raw_ex - 1;
                k_memcpy(raw_ex, p + 3, (size_t)n); raw_ex[n] = 0;
                { xp_t y; k_memset(&y, 0, sizeof y); y.s = s; y.split = false; expand_raw(&y, raw_ex); y.cur[y.cl] = 0; k_strcpy(ex, y.cur); }     // $1 and $x inside the expression
                ar_t a = { ex, e, false }; int v = ar_expr(&a); ar_ws(&a);
                if (a.err || *a.p) { fail(s, "bad arithmetic expression"); return; }
                char num[16]; itoa_s(v, num); xp_text(x, num, true); p = q; continue;
            }
            if (p[1] == '(') {
                const char *q = skip_paren(p + 1);
                if (!q) { fail(s, "unterminated $("); return; }
                char r[CAP_SIZE]; subst(s, p + 2, (int)(q - p - 3), r, sizeof r); xp_text(x, r, dq); p = q; continue;
            }
            if (p[1] == '{') {
                const char *q = p + 2; while (*q && *q != '}') q++;
                expand_param(x, p + 2, (int)(q - p - 2), dq); p = *q ? q + 1 : q; continue;
            }
            if (p[1] == '@' || p[1] == '*') {                       // all positional parameters
                for (int i = 0; i < e->npos; i++) {
                    if (i) { if (p[1] == '@' && x->split) xp_flush(x), x->have = true; else xp_put(x, ' '); }
                    xp_text(x, e->pos[i], true);
                }
                p += 2; continue;
            }
            if (p[1] == '?' || p[1] == '#' || (p[1] >= '0' && p[1] <= '9')) { char nm[2] = { p[1], 0 }, tmp[16]; const char *v = param(e, nm, tmp); xp_text(x, v ? v : "", dq); p += 2; continue; }
            if (is_name_start(p[1])) {
                char nm[TW_NAME]; int i = 0; p++;
                while (is_name_char(*p) && i < TW_NAME - 1) nm[i++] = *p++;
                nm[i] = 0; char tmp[16]; const char *v = param(e, nm, tmp);
                xp_text(x, v ? v : "", dq); continue;
            }
            xp_put(x, '$'); p++; continue;
        }
        if (c == '~' && p == raw && (p[1] == 0 || p[1] == '/')) { const char *h = twsh_get(e, "HOME"); xp_text(x, h ? h : "/", true); p++; continue; }
        xp_put(x, c); p++;
    }
}

// ${name}  ${name:-w}  ${name:=w}  ${name:+w}  ${#name}
static void expand_param(xp_t *x, const char *spec, int len, bool dq) {
    char buf[TOK_MAX]; if (len >= TOK_MAX) len = TOK_MAX - 1;
    k_memcpy(buf, spec, (size_t)len); buf[len] = 0;
    twsh_env_t *e = x->s->e; char tmp[16];
    if (buf[0] == '#' && buf[1]) { const char *v = param(e, buf + 1, tmp); char n[12]; k_itoa((u32)(v ? k_strlen(v) : 0), n, 10); xp_text(x, n, true); return; }
    char name[TW_NAME]; int i = 0;
    while (is_name_char(buf[i]) && i < TW_NAME - 1) { name[i] = buf[i]; i++; }
    if (i == 0 && (buf[0] == '?' || buf[0] == '#' || buf[0] == '@' || buf[0] == '*')) { name[0] = buf[0]; i = 1; }
    name[i] = 0;
    const char *v = param(e, name, tmp);
    if (buf[i] == 0) { xp_text(x, v ? v : "", dq); return; }
    if (buf[i] == ':' && (buf[i + 1] == '-' || buf[i + 1] == '=' || buf[i + 1] == '+')) {
        char op = buf[i + 1], w[TOK_MAX]; xp_t y = *x; y.f = NULL; y.split = false; y.cl = 0; y.have = false; y.out = NULL;
        expand_raw(&y, buf + i + 2); y.cur[y.cl] = 0; k_strcpy(w, y.cur);
        bool set = v && *v;
        if (op == '+') { if (set) xp_text(x, w, dq); return; }
        if (!set && op == '=') twsh_set(e, name, w);
        xp_text(x, set ? v : w, dq); return;
    }
    fail(x->s, "unsupported ${...} form");
}

// ------------------------------------------------------------------ glob (case patterns)

bool twsh_glob(const char *p, const char *s) {
    for (; *p; ) {
        if (*p == '*') { while (*p == '*') p++; if (!*p) return true; for (; *s; s++) if (twsh_glob(p, s)) return true; return twsh_glob(p, s); }
        if (!*s) return false;
        if (*p == '?') { p++; s++; continue; }
        if (*p == '[') {
            const char *q = p + 1; bool neg = false, ok = false;
            if (*q == '!' || *q == '^') { neg = true; q++; }
            const char *first = q;
            while (*q && (*q != ']' || q == first)) {
                if (q[1] == '-' && q[2] && q[2] != ']') { if (*s >= q[0] && *s <= q[2]) ok = true; q += 3; }
                else { if (*s == *q) ok = true; q++; }
            }
            if (!*q) return false;
            if (ok == neg) return false;
            p = q + 1; s++; continue;
        }
        if (*p == '\\' && p[1]) p++;
        if (*p != *s) return false;
        p++; s++;
    }
    return !*s;
}

// ------------------------------------------------------------------ the executor

static int exec_list(S_t *s, int dry);

static int run_sub(twsh_env_t *e, const char *text) {
    S_t sub = { e, text, text };
    int st = exec_list(&sub, 0);
    if (!e->failed) {
        tok_t t; lex(sub.p, &t);
        if (t.k == T_RP || t.k == T_DSEMI || (t.k == T_WORD && is_stop(t.text))) fail(&sub, "unexpected keyword or ')'");
    }
    return e->failed ? 2 : st;
}

static int test_expr(twsh_env_t *e, int argc, char **argv) {          // the `test` builtin: 0 true, 1 false, 2 error
    if (argc == 0) return 1;
    if (!k_strcmp(argv[0], "!")) { int r = test_expr(e, argc - 1, argv + 1); return r == 2 ? 2 : !r; }
    if (argc == 1) return argv[0][0] ? 0 : 1;
    if (argc == 2) {
        const char *o = argv[0], *a = argv[1];
        if (!k_strcmp(o, "-z")) return a[0] ? 1 : 0;
        if (!k_strcmp(o, "-n")) return a[0] ? 0 : 1;
        if (o[0] == '-' && o[1] && !o[2] && (o[1] == 'e' || o[1] == 'f' || o[1] == 'd' || o[1] == 'r' || o[1] == 'w' || o[1] == 'x')) return e->h->test_file(e->h->ctx, a, o[1]) ? 0 : 1;
        return 2;
    }
    if (argc == 3) {
        const char *a = argv[0], *o = argv[1], *b = argv[2];
        if (!k_strcmp(o, "=") || !k_strcmp(o, "==")) return k_strcmp(a, b) == 0 ? 0 : 1;
        if (!k_strcmp(o, "!=")) return k_strcmp(a, b) != 0 ? 0 : 1;
        int x = 0, y = 0, nx = 0, ny = 0; const char *q;
        q = a; if (*q == '-') { nx = 1; q++; } if (!*q) return 2; for (; *q; q++) { if (*q < '0' || *q > '9') return 2; x = x * 10 + (*q - '0'); } if (nx) x = -x;
        q = b; if (*q == '-') { ny = 1; q++; } if (!*q) return 2; for (; *q; q++) { if (*q < '0' || *q > '9') return 2; y = y * 10 + (*q - '0'); } if (ny) y = -y;
        if (!k_strcmp(o, "-eq")) return x == y ? 0 : 1;
        if (!k_strcmp(o, "-ne")) return x != y ? 0 : 1;
        if (!k_strcmp(o, "-lt")) return x < y ? 0 : 1;
        if (!k_strcmp(o, "-le")) return x <= y ? 0 : 1;
        if (!k_strcmp(o, "-gt")) return x > y ? 0 : 1;
        if (!k_strcmp(o, "-ge")) return x >= y ? 0 : 1;
        return 2;
    }
    return 2;
}

static int do_printf(twsh_env_t *e, int argc, char **argv) {
    if (argc < 1) return 1;
    const char *f = argv[0]; int ai = 1; char one[2] = { 0, 0 };
    for (; *f; f++) {
        if (*f == '\\' && f[1]) { f++; one[0] = *f == 'n' ? '\n' : (*f == 't' ? '\t' : *f); emit(e, one); }
        else if (*f == '%' && f[1]) {
            f++;
            if (*f == '%') emit(e, "%");
            else if (*f == 's') emit(e, ai < argc ? argv[ai++] : "");
            else if (*f == 'c') { one[0] = ai < argc ? argv[ai++][0] : 0; if (one[0]) emit(e, one); }
            else if (*f == 'd' || *f == 'i') { int v = 0, neg = 0; const char *a = ai < argc ? argv[ai++] : "0"; if (*a == '-') { neg = 1; a++; } while (*a >= '0' && *a <= '9') v = v * 10 + (*a++ - '0'); char n[16]; itoa_s(neg ? -v : v, n); emit(e, n); }
            else { one[0] = '%'; emit(e, one); one[0] = *f; emit(e, one); }
        } else { one[0] = *f; emit(e, one); }
    }
    return 0;
}

static int call_function(S_t *s, int idx, int argc, char **argv) {
    twsh_env_t *e = s->e;
    if (e->depth >= TW_DEPTH) return fail(s, "functions nested too deeply");
    char save[TW_POS][64]; int savn = e->npos;
    for (int i = 0; i < e->npos; i++) k_strcpy(save[i], e->pos[i]);
    e->npos = 0;
    for (int i = 1; i < argc && e->npos < TW_POS; i++) { size_t n = k_strlen(argv[i]); if (n > 63) n = 63; k_memcpy(e->pos[e->npos], argv[i], n); e->pos[e->npos][n] = 0; e->npos++; }
    e->depth++;
    int st = run_sub(e, e->pool + e->funcs[idx].off);
    e->depth--;
    if (e->flow == FL_RETURN) { st = e->flow_n; e->flow = FL_NONE; }
    e->npos = savn; for (int i = 0; i < savn; i++) k_strcpy(e->pos[i], save[i]);
    return st;
}

static int source_text(S_t *s, const char *text, const char *name, int argc, char **argv) {
    twsh_env_t *e = s->e;
    if (e->depth >= TW_DEPTH) return fail(s, "scripts nested too deeply");
    char save[TW_POS][64]; int savn = e->npos; char a0[64]; k_strcpy(a0, e->arg0);
    for (int i = 0; i < e->npos; i++) k_strcpy(save[i], e->pos[i]);
    if (name) { k_strcpy(e->arg0, name); e->npos = 0; for (int i = 0; i < argc && e->npos < TW_POS; i++) { size_t n = k_strlen(argv[i]); if (n > 63) n = 63; k_memcpy(e->pos[e->npos], argv[i], n); e->pos[e->npos][n] = 0; e->npos++; } }
    e->depth++;
    int st = run_sub(e, text);
    e->depth--;
    if (e->flow == FL_RETURN) { st = e->flow_n; e->flow = FL_NONE; }
    if (name) { e->npos = savn; for (int i = 0; i < savn; i++) k_strcpy(e->pos[i], save[i]); k_strcpy(e->arg0, a0); }
    return st;
}

// runs a command whose words are expanded: builtins, then functions, then the host
static int run_command(S_t *s, int argc, char **argv) {
    twsh_env_t *e = s->e;
    const char *c = argv[0];
    if (!k_strcmp(c, ":") || !k_strcmp(c, "true")) return 0;
    if (!k_strcmp(c, "false")) return 1;
    if (!k_strcmp(c, "echo")) {
        int i = 1; bool nl = true, esc = false;
        for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) { const char *o = argv[i] + 1; bool ok = true; for (; *o; o++) if (*o != 'n' && *o != 'e') ok = false; if (!ok) break; for (o = argv[i] + 1; *o; o++) { if (*o == 'n') nl = false; else esc = true; } }
        for (; i < argc; i++) {
            if (!esc) emit(e, argv[i]);
            else for (const char *a = argv[i]; *a; a++) { char o[2] = { *a, 0 }; if (*a == '\\' && a[1]) { a++; o[0] = *a == 'n' ? '\n' : (*a == 't' ? '\t' : *a); } emit(e, o); }
            if (i < argc - 1) emit(e, " ");
        }
        if (nl) emit(e, "\n");
        return 0;
    }
    if (!k_strcmp(c, "printf")) return do_printf(e, argc - 1, argv + 1);
    if (!k_strcmp(c, "test")) { int r = test_expr(e, argc - 1, argv + 1); if (r == 2) emit(e, "twsh: test: bad expression\n"); return r; }
    if (!k_strcmp(c, "[")) {
        if (argc < 2 || k_strcmp(argv[argc - 1], "]")) { emit(e, "twsh: [: missing ]\n"); return 2; }
        int r = test_expr(e, argc - 2, argv + 1); if (r == 2) emit(e, "twsh: [: bad expression\n"); return r;
    }
    if (!k_strcmp(c, "exit")) { int st = argc > 1 ? 0 : e->status; if (argc > 1) { const char *a = argv[1]; while (*a >= '0' && *a <= '9') st = st * 10 + (*a++ - '0'); } e->flow = FL_EXIT; e->flow_n = st; return st; }
    if (!k_strcmp(c, "return")) { int st = argc > 1 ? 0 : e->status; if (argc > 1) { const char *a = argv[1]; while (*a >= '0' && *a <= '9') st = st * 10 + (*a++ - '0'); } e->flow = FL_RETURN; e->flow_n = st; return st; }
    if (!k_strcmp(c, "break") || !k_strcmp(c, "continue")) { int n = 1; if (argc > 1) { n = 0; for (const char *a = argv[1]; *a >= '0' && *a <= '9'; a++) n = n * 10 + (*a - '0'); if (n < 1) n = 1; } e->flow = c[0] == 'b' ? FL_BREAK : FL_CONTINUE; e->flow_n = n; return 0; }
    if (!k_strcmp(c, "shift")) { int n = 1; if (argc > 1) { n = 0; for (const char *a = argv[1]; *a >= '0' && *a <= '9'; a++) n = n * 10 + (*a - '0'); } if (n > e->npos) return 1; for (int i = 0; i + n < e->npos; i++) k_strcpy(e->pos[i], e->pos[i + n]); e->npos -= n; return 0; }
    if (!k_strcmp(c, "read")) {
        char line[TW_VAL]; if (!e->h->read_line || e->h->read_line(e->h->ctx, line, sizeof line) < 0) return 1;
        if (argc > 1) twsh_set(e, argv[1], line);
        return 0;
    }
    if (!k_strcmp(c, "export") || !k_strcmp(c, "local")) {                  // no environment to export to and no function scope yet: plain assignments
        for (int i = 1; i < argc; i++) { char *eq = argv[i]; while (*eq && *eq != '=') eq++; if (*eq) { *eq = 0; if (valid_name(argv[i])) twsh_set(e, argv[i], eq + 1); *eq = '='; } }
        return 0;
    }
    if (!k_strcmp(c, "unset")) { for (int i = 1; i < argc; i++) unset_var(e, argv[i]); return 0; }
    if (!k_strcmp(c, "set")) {
        if (argc > 1 && !k_strcmp(argv[1], "--")) { e->npos = 0; for (int i = 2; i < argc && e->npos < TW_POS; i++) { size_t n = k_strlen(argv[i]); if (n > 63) n = 63; k_memcpy(e->pos[e->npos], argv[i], n); e->pos[e->npos][n] = 0; e->npos++; } return 0; }
        for (int i = 0; i < TW_VARS; i++) if (e->vars[i].used) { emit(e, e->vars[i].name); emit(e, "="); emit(e, e->vars[i].val); emit(e, "\n"); }
        return 0;
    }
    if (!k_strcmp(c, "eval")) {
        char text[RAW_MAX]; text[0] = 0;
        for (int i = 1; i < argc; i++) { if (k_strlen(text) + k_strlen(argv[i]) + 2 >= sizeof text) return fail(s, "eval: too long"); if (i > 1) k_strcat(text, " "); k_strcat(text, argv[i]); }
        if (e->depth >= TW_DEPTH) return fail(s, "eval nested too deeply");
        e->depth++; int st = run_sub(e, text); e->depth--; return st;
    }
    if (!k_strcmp(c, "source") || !k_strcmp(c, ".")) {
        static char files[TW_DEPTH + 1][2048];
        if (argc < 2) { emit(e, "twsh: source: file name needed\n"); return 2; }
        if (!e->h->read_file || e->depth >= TW_DEPTH) return 1;
        int n = e->h->read_file(e->h->ctx, argv[1], files[e->depth], sizeof files[0] - 1);
        if (n < 0) { emit(e, "twsh: source: cannot read "); emit(e, argv[1]); emit(e, "\n"); return 1; }
        files[e->depth][n] = 0;
        return source_text(s, files[e->depth], NULL, 0, NULL);
    }
    for (int i = 0; i < e->nfuncs; i++) if (!k_strcmp(e->funcs[i].name, c)) return call_function(s, i, argc, argv);
    // the host: with a capture active the command's output lands in the capture buffer
    char *out = NULL; int outmax = 0;
    if (e->cap) { out = e->cap + e->cap_len; outmax = e->cap_max - e->cap_len; if (outmax < 2) { out = NULL; } else out[0] = 0; }
    int st = e->h->run(e->h->ctx, argc, argv, out, outmax);
    if (out) { int n = 0; while (out[n]) n++; e->cap_len += n; }
    return st;
}

static int exec_simple(S_t *s, int dry) {
    twsh_env_t *e = s->e;
    frame_t *f = frame_take(s); if (!f) return 2;
    char *rawp[TW_WORDS]; int nraw = 0, redir_kind = 0; char *redir_raw = NULL;
    int st = 0;
    for (;;) {                                                   // gather the words and redirections of this one command
        tok_t t; const char *np = lex(s->p, &t);
        if (t.k == T_WORD) {
            size_t n = k_strlen(t.text);
            if (f->rawn + (int)n + 1 > RAW_MAX || nraw >= TW_WORDS) { st = fail(s, "command too long"); break; }
            char *d = f->raw + f->rawn; k_memcpy(d, t.text, n + 1); f->rawn += (int)n + 1;
            if (redir_kind == -1) { redir_raw = d; redir_kind = -2; } else rawp[nraw++] = d;
            s->p = np; continue;
        }
        if (t.k == T_GT || t.k == T_GTGT) {
            if (redir_kind) { st = fail(s, "only one redirection per command"); break; }
            redir_kind = -1; s->p = np;                         // the file name is the next word; f->w[0] carries > (1) or >> (2) until the words are expanded
            f->w[0] = (char *)(uptr)(t.k == T_GTGT ? 2 : 1);
            continue;
        }
        if (t.k == T_LT || t.k == T_PIPE) { st = fail(s, t.k == T_PIPE ? "pipes are not supported, use $(...) or > file" : "input redirection is not supported"); break; }
        if (t.k == T_BAD) { st = fail(s, "unterminated quote or substitution"); break; }
        if (t.k == T_LP) { st = fail(s, "unexpected '('"); break; }
        break;
    }
    if (redir_kind == -1) st = fail(s, "a file name is needed after >");
    if (st || e->failed || dry) { frame_free(f); return e->failed ? 2 : 0; }
    int append = (int)(uptr)f->w[0] == 2; f->w[0] = NULL;
    if (nraw == 0 && !redir_raw) { frame_free(f); return 0; }

    // leading NAME=value words are assignments
    int first = 0;
    char *anames[TW_WORDS]; char *avals[TW_WORDS]; int na = 0;
    while (first < nraw) {
        char *w = rawp[first], *eq = w;
        if (!is_name_start(*w)) break;
        while (is_name_char(*eq)) eq++;
        if (*eq != '=') break;
        anames[na] = w; avals[na] = eq + 1; *eq = 0; na++; first++;
    }
    // expand the command words into fields
    xp_t x; k_memset(&x, 0, sizeof x); x.s = s; x.f = f; x.split = true;
    for (int i = first; i < nraw && !e->failed; i++) { x.cl = 0; x.have = false; expand_raw(&x, rawp[i]); xp_flush(&x); }
    char *rfile = NULL;
    if (redir_raw && !e->failed) {
        xp_t y; k_memset(&y, 0, sizeof y); y.s = s; y.f = f; y.split = true; expand_raw(&y, redir_raw); xp_flush(&y);
        rfile = f->nw > 0 ? f->w[f->nw - 1] : NULL;
        if (rfile) f->nw--;                                      // the last field is the file name, not an argument
        else fail(s, "bad redirection target");
    }
    int argc = f->nw;
    // assignment values (not field-split)
    char sv_old[TW_WORDS][TW_VAL]; bool sv_had[TW_WORDS];
    for (int i = 0; i < na && !e->failed; i++) {
        xp_t y; k_memset(&y, 0, sizeof y); y.s = s; y.split = false; expand_raw(&y, avals[i]); y.cur[y.cl] = 0;
        const char *old = twsh_get(e, anames[i]);
        sv_had[i] = old != NULL; if (old) k_strcpy(sv_old[i], old);
        twsh_set(e, anames[i], y.cur);
    }
    if (e->failed) { frame_free(f); return 2; }
    if (argc == 0) { frame_free(f); e->status = 0; return 0; }           // plain assignments stay
    char *argvv[TW_WORDS + 1]; for (int i = 0; i < argc; i++) argvv[i] = f->w[i]; argvv[argc] = NULL;

    capsave_t sv = {0}; char *cb = NULL;
    if (rfile) { if (capuse >= CAP_BUFS) { frame_free(f); return fail(s, "redirections nested too deeply"); } cb = capbufs[capuse++]; sv = cap_begin(e, cb, CAP_SIZE); }
    st = run_command(s, argc, argvv);
    if (rfile) {
        int n = e->cap_len; cap_end(e, sv); capuse--;
        if (e->h->write_file(e->h->ctx, rfile, cb, n, append) < 0) { emit(e, "twsh: cannot write to "); emit(e, rfile); emit(e, "\n"); st = 1; }
    }
    for (int i = na - 1; i >= 0; i--) { if (sv_had[i]) twsh_set(e, anames[i], sv_old[i]); else unset_var(e, anames[i]); }   // NAME=x cmd: only for that command
    frame_free(f);
    return st;
}

static int exec_command(S_t *s, int dry);

static int exec_and_or(S_t *s, int dry) {
    int st = exec_command(s, dry);
    for (;;) {
        tok_t t; const char *np = lex(s->p, &t);
        if ((t.k != T_AND && t.k != T_OR) || s->e->failed) return st;
        s->p = np; skip_nl(s);
        int run = !dry && !s->e->flow && (t.k == T_AND ? st == 0 : st != 0);
        int r = exec_command(s, !run);
        if (run) st = r;
    }
}

static int exec_list(S_t *s, int dry) {
    int st = 0;
    for (;;) {
        for (;;) { tok_t t; const char *np = lex(s->p, &t); if (t.k == T_NL || t.k == T_SEMI || t.k == T_AMP) { s->p = np; continue; } break; }
        tok_t t; lex(s->p, &t);
        if (t.k == T_END || t.k == T_RP || t.k == T_DSEMI) return st;
        if (t.k == T_BAD) return fail(s, "unterminated quote or substitution");
        if (t.k == T_WORD && is_stop(t.text)) return st;
        int r = exec_and_or(s, dry);
        if (!dry) { st = r; s->e->status = r; }
        if (s->e->failed) return 2;
        if (s->e->flow) dry = 1;                                 // break, continue, return, exit: the rest is only parsed
    }
}

// loops: returns 1 to stop iterating
static int loop_flow(twsh_env_t *e) {
    if (e->flow == FL_BREAK)    { if (--e->flow_n <= 0) e->flow = FL_NONE; return 1; }
    if (e->flow == FL_CONTINUE) { if (--e->flow_n <= 0) { e->flow = FL_NONE; return 0; } return 1; }
    return e->flow != FL_NONE;                                   // return / exit leave the loop
}

static int exec_command(S_t *s, int dry) {
    twsh_env_t *e = s->e;
    tok_t t; const char *np = lex(s->p, &t);
    if (t.k == T_LP) { s->p = np; int r = exec_list(s, dry); tok_t c; const char *n2 = lex(s->p, &c); if (c.k != T_RP) return fail(s, "missing ')'"); s->p = n2; return r; }
    if (t.k == T_BAD) return fail(s, "unterminated quote or substitution");
    if (t.k != T_WORD) {
        if (t.k == T_PIPE) return fail(s, "pipes are not supported, use $(...) or > file");
        return fail(s, "unexpected token");
    }
    const char *w = t.text;
    if (!k_strcmp(w, "!")) { s->p = np; int r = exec_command(s, dry); return dry ? r : (r == 0); }
    if (!k_strcmp(w, "{")) { s->p = np; int r = exec_list(s, dry); if (expect(s, "}")) return 2; return r; }

    if (!k_strcmp(w, "if")) {
        s->p = np;
        int c = exec_list(s, dry); if (expect(s, "then")) return 2;
        int taken = 0, r = 0;
        int go = !dry && !e->flow && c == 0;
        int r2 = exec_list(s, !go); if (go) { taken = 1; r = r2; }
        for (;;) {
            tok_t k; const char *n2 = lex(s->p, &k);
            if (k.k == T_WORD && !k_strcmp(k.text, "elif")) {
                s->p = n2; c = exec_list(s, dry || taken); if (expect(s, "then")) return 2;
                go = !dry && !taken && !e->flow && c == 0;
                r2 = exec_list(s, !go); if (go) { taken = 1; r = r2; }
            } else if (k.k == T_WORD && !k_strcmp(k.text, "else")) {
                s->p = n2; go = !dry && !taken && !e->flow;
                r2 = exec_list(s, !go); if (go) { taken = 1; r = r2; }
            } else break;
            if (e->failed) return 2;
        }
        if (expect(s, "fi")) return 2;
        return dry || !taken ? 0 : r;
    }

    if (!k_strcmp(w, "while") || !k_strcmp(w, "until")) {
        bool until = w[0] == 'u';
        s->p = np;
        const char *cond = s->p; int r = 0;
        for (int iter = 0; ; iter++) {
            s->p = cond;
            int c = exec_list(s, dry); if (expect(s, "do")) return 2;
            int go = !dry && !e->flow && (until ? c != 0 : c == 0);
            if (go && iter >= LOOP_MAX) return fail(s, "loop ran too long");
            int rb = exec_list(s, !go); if (expect(s, "done")) return 2;
            if (!go) break;
            r = rb;
            if (loop_flow(e)) break;
            if (e->failed) return 2;
        }
        return dry ? 0 : r;
    }

    if (!k_strcmp(w, "for")) {
        s->p = np;
        tok_t v; const char *n2 = lex(s->p, &v);
        if (v.k != T_WORD || !valid_name(v.text)) return fail(s, "for needs a variable name");
        s->p = n2;
        char name[TW_NAME]; k_strcpy(name, v.text);
        frame_t *f = frame_take(s); if (!f) return 2;
        bool positional = true;
        skip_nl(s);
        tok_t in; n2 = lex(s->p, &in);
        if (in.k == T_WORD && !k_strcmp(in.text, "in")) {
            positional = false; s->p = n2;
            xp_t x; k_memset(&x, 0, sizeof x); x.s = s; x.f = f; x.split = true;
            for (;;) {
                tok_t wt; n2 = lex(s->p, &wt);
                if (wt.k != T_WORD) break;
                s->p = n2;
                if (!dry) { x.cl = 0; x.have = false; expand_raw(&x, wt.text); xp_flush(&x); }
            }
        }
        if (expect(s, "do")) { frame_free(f); return 2; }
        const char *body = s->p; int r = 0;
        int count = dry ? 0 : (positional ? e->npos : f->nw);
        if (e->failed) { frame_free(f); return 2; }
        char item[64];
        for (int i = 0; i < (count ? count : 1); i++) {
            int go = count > 0 && !dry && !e->flow;
            if (go) { const char *val = positional ? e->pos[i] : f->w[i]; size_t n = k_strlen(val); if (n > 63) n = 63; k_memcpy(item, val, n); item[n] = 0; twsh_set(e, name, item); }
            s->p = body;
            int rb = exec_list(s, !go);
            if (!go) break;
            r = rb;
            if (loop_flow(e)) break;
            if (e->failed) { frame_free(f); return 2; }
        }
        // leave the parser after `done`: after a break the body was parsed to its end already, so only `done` is left
        frame_free(f);
        if (expect(s, "done")) return 2;
        return dry ? 0 : r;
    }

    if (!k_strcmp(w, "case")) {
        s->p = np;
        tok_t sub; const char *n2 = lex(s->p, &sub);
        if (sub.k != T_WORD) return fail(s, "case needs a word");
        s->p = n2;
        char val[TW_VAL * 2]; val[0] = 0;
        if (!dry) { xp_t y; k_memset(&y, 0, sizeof y); y.s = s; y.split = false; expand_raw(&y, sub.text); y.cur[y.cl] = 0; k_strcpy(val, y.cur); }
        if (expect(s, "in")) return 2;
        int done = 0, r = 0;
        for (;;) {
            skip_nl(s);
            tok_t k; n2 = lex(s->p, &k);
            if (k.k == T_WORD && !k_strcmp(k.text, "esac")) { s->p = n2; break; }
            if (k.k == T_LP) { s->p = n2; }
            int match = 0;
            for (;;) {                                           // pattern | pattern )
                tok_t pt; n2 = lex(s->p, &pt);
                if (pt.k != T_WORD) return fail(s, "bad case pattern");
                s->p = n2;
                if (!dry && !done) { xp_t y; k_memset(&y, 0, sizeof y); y.s = s; y.split = false; expand_raw(&y, pt.text); y.cur[y.cl] = 0; if (twsh_glob(y.cur, val)) match = 1; }
                tok_t sep; n2 = lex(s->p, &sep);
                if (sep.k == T_PIPE) { s->p = n2; continue; }
                if (sep.k == T_RP) { s->p = n2; break; }
                return fail(s, "missing ')' in case");
            }
            int go = match && !dry && !done && !e->flow;
            int rb = exec_list(s, !go);
            if (go) { done = 1; r = rb; }
            tok_t d; n2 = lex(s->p, &d);
            if (d.k == T_DSEMI) s->p = n2;
            if (e->failed) return 2;
        }
        return dry ? 0 : r;
    }

    // name() { ... }
    if (valid_name(w)) {
        tok_t a; const char *n2 = lex(np, &a);
        if (a.k == T_LP) {
            tok_t b; const char *n3 = lex(n2, &b);
            if (b.k == T_RP) {
                s->p = n3; skip_nl(s);
                tok_t o; const char *n4 = lex(s->p, &o);
                if (o.k != T_WORD || k_strcmp(o.text, "{")) return fail(s, "a function body starts with {");
                const char *body = n4; s->p = n4;
                exec_list(s, 1);
                const char *close = skip_blank(s->p);
                if (expect(s, "}")) return 2;
                if (!dry) {
                    int len = (int)(close - body); int slot = -1;
                    for (int i = 0; i < e->nfuncs; i++) if (!k_strcmp(e->funcs[i].name, w)) slot = i;
                    if (slot < 0) { if (e->nfuncs >= TW_FUNCS) return fail(s, "too many functions"); slot = e->nfuncs++; }
                    if (e->pool_used + len + 1 > TW_POOL) return fail(s, "function memory is full");
                    k_memcpy(e->pool + e->pool_used, body, (size_t)len); e->pool[e->pool_used + len] = 0;
                    k_strcpy(e->funcs[slot].name, w); e->funcs[slot].off = e->pool_used; e->pool_used += len + 1;
                }
                return 0;
            }
        }
    }
    return exec_simple(s, dry);
}

// ------------------------------------------------------------------ public

void twsh_init(twsh_env_t *e, const twsh_host_t *h) {
    k_memset(e, 0, sizeof *e);
    e->h = h;
    k_strcpy(e->arg0, "twsh");
}

int twsh_run(twsh_env_t *e, const char *src) {
    S_t s = { e, src, src };
    e->failed = false; e->flow = FL_NONE; e->depth = 0; e->cap = NULL; capuse = 0;
    for (int i = 0; i < NFRAMES; i++) frames[i].used = false;
    int st = exec_list(&s, 0);
    if (!e->failed) {
        tok_t t; lex(s.p, &t);
        if (t.k == T_RP || t.k == T_DSEMI || (t.k == T_WORD && is_stop(t.text))) fail(&s, "unexpected keyword or ')'");
    }
    if (e->failed) { e->h->puts(e->h->ctx, "twsh: "); e->h->puts(e->h->ctx, e->err); e->h->puts(e->h->ctx, "\n"); st = 2; }
    if (e->flow == FL_EXIT) { e->exiting = true; e->exit_status = e->flow_n; st = e->flow_n; }
    e->flow = FL_NONE;
    e->status = st;
    return st;
}

int twsh_run_script(twsh_env_t *e, const char *src, const char *name, int argc, char **args) {
    char save[TW_POS][64]; int savn = e->npos; char a0[64]; k_strcpy(a0, e->arg0);
    for (int i = 0; i < e->npos; i++) k_strcpy(save[i], e->pos[i]);
    k_strcpy(e->arg0, name); e->npos = 0;
    for (int i = 0; i < argc && e->npos < TW_POS; i++) { size_t n = k_strlen(args[i]); if (n > 63) n = 63; k_memcpy(e->pos[e->npos], args[i], n); e->pos[e->npos][n] = 0; e->npos++; }
    if (src[0] == '#' && src[1] == '!') { while (*src && *src != '\n') src++; }       // the #! line is a comment to us
    int st = twsh_run(e, src);
    e->npos = savn; for (int i = 0; i < savn; i++) k_strcpy(e->pos[i], save[i]); k_strcpy(e->arg0, a0);
    return st;
}

bool twsh_incomplete(const char *src) {
    int depth_if = 0, depth_do = 0, depth_case = 0, depth_brace = 0, parens = 0;
    bool start = true, cont = false;
    for (const char *p = src; ; ) {
        tok_t t; const char *np = lex(p, &t);
        if (t.k == T_BAD) return true;
        if (t.k == T_END) break;
        cont = false;
        if (t.k == T_NL || t.k == T_SEMI || t.k == T_AMP) { start = true; p = np; continue; }
        if (t.k == T_AND || t.k == T_OR || t.k == T_PIPE) { cont = true; start = true; p = np; continue; }
        if (t.k == T_LP) parens++;
        if (t.k == T_RP) { if (parens) parens--; start = true; p = np; continue; }       // after f() or a case pattern a command follows
        if (t.k == T_WORD && start) {
            const char *w = t.text;
            if (!k_strcmp(w, "if")) depth_if++; else if (!k_strcmp(w, "fi")) depth_if--;
            else if (!k_strcmp(w, "while") || !k_strcmp(w, "until") || !k_strcmp(w, "for")) depth_do++;
            else if (!k_strcmp(w, "done")) depth_do--;
            else if (!k_strcmp(w, "case")) depth_case++; else if (!k_strcmp(w, "esac")) depth_case--;
            else if (!k_strcmp(w, "{")) depth_brace++; else if (!k_strcmp(w, "}")) depth_brace--;
        }
        if (t.k == T_WORD && !k_strcmp(t.text, "do")) { /* `do` closes the header, not a new block */ }
        start = (t.k == T_WORD && (!k_strcmp(t.text, "then") || !k_strcmp(t.text, "else") || !k_strcmp(t.text, "do") || !k_strcmp(t.text, "elif") || !k_strcmp(t.text, "!") || !k_strcmp(t.text, "{")));
        p = np;
    }
    // a line ending in a backslash also asks for more
    size_t n = k_strlen(src); if (n && src[n - 1] == '\\') return true;
    return cont || depth_if > 0 || depth_do > 0 || depth_case > 0 || depth_brace > 0 || parens > 0;
}
