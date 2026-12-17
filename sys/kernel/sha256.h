// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_SHA256_H
#define VESPEROS_SHA256_H
#include "../include/types.h"
typedef struct { u32 h[8]; u8 buf[64]; u64 len; u32 blen; } sha256_t;
void sha256_init(sha256_t *c);
void sha256_update(sha256_t *c, const void *data, u32 n);
void sha256_final(sha256_t *c, u8 out[32]);
void sha256_hex(const u8 d[32], char out[65]);          // lowercase hex + NUL
#endif
