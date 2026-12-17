// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_TWSH_SCRIPT_H
#define VESPEROS_TWSH_SCRIPT_H
#include "../include/types.h"

// twsh scripting: a POSIX sh / dash style language. The engine knows variables, quoting, expansion, control flow and functions;
// it asks the host (the shell, kernel/twsh.c) to run every real command, which keeps it testable on a PC.
// not supported: pipes (|), input redirection (<), background jobs (&), wildcards in words, subshell isolation, here-documents.

#define TW_VARS   48
#define TW_NAME   24
#define TW_VAL    120
#define TW_FUNCS  16
#define TW_POOL   4096
#define TW_DEPTH  12
#define TW_WORDS  24
#define TW_POS    16

typedef struct {
    // run one command with its words expanded. out != NULL: put what it prints there instead of on the screen (NUL terminated, cut at outmax).
    // returns the exit status; 127 for "command not found"
    int  (*run)(void *ctx, int argc, char **argv, char *out, int outmax);
    int  (*test_file)(void *ctx, const char *path, char kind);                         // kind: e f d r w x -> 1 / 0
    int  (*write_file)(void *ctx, const char *path, const char *data, int len, bool append);   // 0 or <0
    int  (*read_file)(void *ctx, const char *path, char *buf, int max);                // bytes or <0 (for `source`)
    int  (*read_line)(void *ctx, char *buf, int max);                                  // for `read`, <0 on end of input
    void (*puts)(void *ctx, const char *s);                                            // text for the screen
    void *ctx;
} twsh_host_t;

typedef struct {
    const twsh_host_t *h;
    struct { char name[TW_NAME]; char val[TW_VAL]; bool used; } vars[TW_VARS];
    struct { char name[TW_NAME]; int off; } funcs[TW_FUNCS]; int nfuncs;
    char pool[TW_POOL]; int pool_used;                                                  // function bodies
    char pos[TW_POS][64]; int npos; char arg0[64];                                      // $1.. and $0
    int  status;                                                                        // $?
    bool exiting; int exit_status;                                                      // `exit` was run
    // execution state (private)
    int  flow, flow_n, depth;
    char err[96]; bool failed;
    char *cap; int cap_len, cap_max;
} twsh_env_t;

void twsh_init(twsh_env_t *e, const twsh_host_t *h);
// runs a script or one line (variables and functions stay in `e`, so a shell can call it for each line). returns the exit status
int  twsh_run(twsh_env_t *e, const char *src);
// runs a script file's text with $0 = name and $1.. = args
int  twsh_run_script(twsh_env_t *e, const char *src, const char *name, int argc, char **args);
// 1 when `src` stops in the middle of a construct (open quote, if without fi, trailing &&), so an interactive shell asks for another line
bool twsh_incomplete(const char *src);
const char *twsh_get(const twsh_env_t *e, const char *name);          // NULL if unset
int  twsh_set(twsh_env_t *e, const char *name, const char *value);    // 0 or -1 (table full)
// the glob used by `case` patterns: * ? [abc] [a-z] and backslash
bool twsh_glob(const char *pat, const char *str);

#endif
