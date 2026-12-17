// SPDX-License-Identifier: BSD-3-Clause
#include "blk.h"
#include "../kernel/string.h"
#include "../kernel/debug.h"

static blk_dev_t devs[BLK_MAX_DEVS];
static int ndevs = 0;

static u8 bounce_buf[BLK_BOUNCE_SIZE] __attribute__((aligned(4096)));
void *blk_bounce(void) { return bounce_buf; }

blk_dev_t *blk_register(const blk_dev_t *proto) {
    if (ndevs >= BLK_MAX_DEVS) return NULL;
    blk_dev_t *d = &devs[ndevs++];
    *d = *proto;
    return d;
}

int blk_count(void) { return ndevs; }
blk_dev_t *blk_get(int i) { return (i >= 0 && i < ndevs) ? &devs[i] : NULL; }

blk_dev_t *blk_find(const char *name) {
    for (int i = 0; i < ndevs; i++)
        if (k_streq(devs[i].name, name)) return &devs[i];
    return NULL;
}

static int log_n = 0;
#define LOG_MAX 40
#define LOG_LEN 96
static char log_lines[LOG_MAX][LOG_LEN];

void blk_reset(void) { ndevs = 0; log_n = 0; k_memset(devs, 0, sizeof devs); }

void blk_log(const char *line) {
    dbg_puts("[blk] "); dbg_puts(line); dbg_puts("\n");
    if (log_n >= LOG_MAX) return;
    size_t n = k_strlen(line);
    if (n >= LOG_LEN) n = LOG_LEN - 1;
    k_memcpy(log_lines[log_n], line, n);
    log_lines[log_n][n] = 0;
    log_n++;
}
int blk_log_count(void) { return log_n; }
const char *blk_log_at(int i) { return (i >= 0 && i < log_n) ? log_lines[i] : ""; }

// count > sectors - lba (not lba + count > sectors) so a huge lba can't wrap
static int check_range(const blk_dev_t *d, u64 lba, u32 count) {
    if (!d || count == 0) return BLK_E_ARG;
    if (lba >= d->sectors || (u64)count > d->sectors - lba) return BLK_E_RANGE;
    return 0;
}

int blk_read(blk_dev_t *d, u64 lba, u32 count, void *buf) {
    int r = check_range(d, lba, count);
    if (r) return r;
    if (!buf || !d->read) return BLK_E_ARG;
    return d->read(d, lba, count, buf);
}

int blk_write(blk_dev_t *d, u64 lba, u32 count, const void *buf) {
    int r = check_range(d, lba, count);
    if (r) return r;
    if (!buf || !d->write) return BLK_E_ARG;
    return d->write(d, lba, count, buf);
}

int blk_flush(blk_dev_t *d) {
    if (!d) return BLK_E_ARG;
    return d->flush ? d->flush(d) : 0;
}

const char *blk_strerror(int err) {
    switch (err) {
        case 0:             return "ok";
        case BLK_E_IO:      return "I/O error reported by the drive";
        case BLK_E_RANGE:   return "sector range outside the device";
        case BLK_E_TIMEOUT: return "the drive did not respond (timeout)";
        case BLK_E_ARG:     return "invalid argument";
        case BLK_E_NOSUP:   return "unsupported drive feature";
        default:            return "unknown error";
    }
}

static void put_u32(char *out, size_t n, u32 v, const char *unit) {
    char tmp[12]; int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v) { tmp[i++] = (char)('0' + v % 10); v /= 10; }
    size_t p = 0;
    while (i && p + 1 < n) out[p++] = tmp[--i];
    while (*unit && p + 1 < n) out[p++] = *unit++;
    out[p] = 0;
}

void blk_size_str(u64 bytes, char *out, size_t n) {
    if (n == 0) return;
    // shifts only, no 64-bit division (the 32-bit kernel has no libgcc)
    if (bytes >= (1ULL << 40))      put_u32(out, n, (u32)(bytes >> 40), " TiB");
    else if (bytes >= (1ULL << 30)) put_u32(out, n, (u32)(bytes >> 30), " GiB");
    else if (bytes >= (1ULL << 20)) put_u32(out, n, (u32)(bytes >> 20), " MiB");
    else                            put_u32(out, n, (u32)(bytes >> 10), " KiB");
}
