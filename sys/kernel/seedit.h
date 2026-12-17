// SPDX-License-Identifier: BSD-3-Clause
// se's text buffer and command interpreter: no screen and no files in here, so the host tests can drive it
#ifndef VESPEROS_SEEDIT_H
#define VESPEROS_SEEDIT_H

#define SE_CAP 16384

typedef struct { char *buf; int len, cap; int dirty; } se_text_t;
typedef enum { SE_NOP, SE_LIST, SE_SAVE, SE_SAVEQUIT, SE_QUIT, SE_HELP, SE_ERR } se_act_t;
typedef struct { se_act_t act; int from, to; const char *msg; } se_cmd_t;

void se_text_init(se_text_t *t, char *storage, int cap);
int  se_text_load(se_text_t *t, const char *data, int len);     // 0, -1 does not fit, -2 not text (has a NUL)
int  se_lines(const se_text_t *t);
const char *se_line(const se_text_t *t, int n, int *len);       // line n (from 1), NULL when there is none
se_cmd_t se_exec(se_text_t *t, const char *cmd);                // p [N [M]] | a TEXT | i N TEXT | r N TEXT | d N | w | wq | q | q! | h
#endif
