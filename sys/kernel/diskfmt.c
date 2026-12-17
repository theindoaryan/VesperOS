// SPDX-License-Identifier: BSD-3-Clause
#include "diskfmt.h"
#include "string.h"

// CRC32 / random

u32 df_crc32(const void *data, u32 len) {
    const u8 *p = (const u8 *)data;
    u32 crc = 0xFFFFFFFFu;
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xEDB88320u & (u32)(-(s32)(crc & 1)));
    }
    return ~crc;
}

#ifdef HOST_TEST
extern u32 df_test_entropy(void);
static u64 entropy(void) { return df_test_entropy(); }
#else
u32 net_time_ms(void);
static u64 entropy(void) {
    u32 lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return (((u64)hi << 32) | lo) ^ ((u64)net_time_ms() << 17);
}
#endif

static u64 rng_state;
void df_random(u8 *out, u32 n) {
    if (!rng_state) rng_state = 0x9E3779B97F4A7C15ull;
    rng_state ^= entropy();
    for (u32 i = 0; i < n; i++) {               // xorshift64*, re-seeded with the clock on every call
        rng_state ^= rng_state >> 12; rng_state ^= rng_state << 25; rng_state ^= rng_state >> 27;
        out[i] = (u8)((rng_state * 0x2545F4914F6CDD1Dull) >> 56);
    }
}

void df_make_guid(u8 out[16]) {
    df_random(out, 16);
    out[7] = (u8)((out[7] & 0x0F) | 0x40);      // version 4
    out[8] = (u8)((out[8] & 0x3F) | 0x80);      // RFC 4122 variant
}

static u8 zero_buf[16384];                      // 32 sectors of zeros (never written to)

int df_zero(blk_dev_t *d, u64 lba, u64 count) {
    while (count) {
        u32 n = count > 32 ? 32 : (u32)count;
        int r = blk_write(d, lba, n, zero_buf);
        if (r) return r;
        lba += n; count -= n;
    }
    return 0;
}

static void le16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void le32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void le64(u8 *p, u64 v) { le32(p, (u32)v); le32(p + 4, (u32)(v >> 32)); }

// GPT

// GUIDs as stored on disk: first three fields little-endian
const u8 DF_GUID_ESP[16] = { 0x28,0x73,0x2A,0xC1, 0x1F,0xF8, 0xD2,0x11, 0xBA,0x4B, 0x00,0xA0,0xC9,0x3E,0xC9,0x3B };
// 56455350-4552-4F53-8000-4E4542554C41
const u8 DF_GUID_VESPER_DATA[16] = { 0x50,0x53,0x45,0x56, 0x52,0x45, 0x53,0x4F, 0x80,0x00, 0x4E,0x45,0x42,0x55,0x4C,0x41 };

#define GPT_ENTRIES 128
#define GPT_ENTRY_SZ 128
static u8 gpt_ent[GPT_ENTRIES * GPT_ENTRY_SZ];

static void gpt_header(u8 *h, u64 my, u64 alt, u64 first_usable, u64 last_usable, const u8 *guid, u64 ent_lba, u32 ent_crc) {
    k_memset(h, 0, 512);
    k_memcpy(h, "EFI PART", 8);
    le32(h + 8, 0x00010000u);
    le32(h + 12, 92);
    le64(h + 24, my); le64(h + 32, alt);
    le64(h + 40, first_usable); le64(h + 48, last_usable);
    k_memcpy(h + 56, guid, 16);
    le64(h + 72, ent_lba);
    le32(h + 80, GPT_ENTRIES); le32(h + 84, GPT_ENTRY_SZ);
    le32(h + 88, ent_crc);
    le32(h + 16, df_crc32(h, 92));              // header CRC is computed with its own field zero
}

int df_gpt_write(blk_dev_t *d, const u8 disk_guid[16], const gpt_part_t *parts, int nparts) {
    if (d->sector_size != 512 || nparts < 1 || nparts > GPT_ENTRIES) return BLK_E_ARG;
    u64 total = d->sectors;
    if (total < 68) return BLK_E_RANGE;
    u64 first_usable = 34, last_usable = total - 34;

    k_memset(gpt_ent, 0, sizeof gpt_ent);
    for (int i = 0; i < nparts; i++) {
        if (parts[i].first < first_usable || parts[i].last > last_usable || parts[i].first > parts[i].last) return BLK_E_RANGE;
        u8 *e = gpt_ent + i * GPT_ENTRY_SZ;
        k_memcpy(e, parts[i].type_guid, 16);
        k_memcpy(e + 16, parts[i].part_guid, 16);
        le64(e + 32, parts[i].first); le64(e + 40, parts[i].last);
        for (int c = 0; c < 35 && parts[i].name && parts[i].name[c]; c++) le16(e + 56 + 2 * c, (u8)parts[i].name[c]);
    }
    u32 ecrc = df_crc32(gpt_ent, sizeof gpt_ent);

    u8 sec[512];
    // protective MBR: one 0xEE partition covering the disk (capped at 2 TiB - 512)
    k_memset(sec, 0, 512);
    u8 *pe = sec + 446;
    pe[1] = 0x00; pe[2] = 0x02; pe[3] = 0x00;   // CHS of LBA 1
    pe[4] = 0xEE;
    pe[5] = 0xFF; pe[6] = 0xFF; pe[7] = 0xFF;
    le32(pe + 8, 1);
    le32(pe + 12, (total - 1) > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)(total - 1));
    sec[510] = 0x55; sec[511] = 0xAA;
    int r;
    // backup first (entries then header), primary last, a torn write leaves a recoverable backup
    if ((r = blk_write(d, total - 33, 32, gpt_ent))) return r;
    gpt_header(sec, total - 1, 1, first_usable, last_usable, disk_guid, total - 33, ecrc);
    if ((r = blk_write(d, total - 1, 1, sec))) return r;
    if ((r = blk_write(d, 2, 32, gpt_ent))) return r;
    gpt_header(sec, 1, total - 1, first_usable, last_usable, disk_guid, 2, ecrc);
    if ((r = blk_write(d, 1, 1, sec))) return r;

    k_memset(sec, 0, 512);
    pe = sec + 446;
    pe[1] = 0x00; pe[2] = 0x02; pe[3] = 0x00; pe[4] = 0xEE; pe[5] = pe[6] = pe[7] = 0xFF;
    le32(pe + 8, 1);
    le32(pe + 12, (total - 1) > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)(total - 1));
    sec[510] = 0x55; sec[511] = 0xAA;
    return blk_write(d, 0, 1, sec);
}

// MBR

void df_mbr_build(u8 s[512], const u8 *boot_code, u32 disk_sig, const mbr_part_t parts[4]) {
    k_memset(s, 0, 512);
    if (boot_code) k_memcpy(s, boot_code, 440);
    le32(s + 440, disk_sig);
    for (int i = 0; i < 4; i++) {
        if (!parts[i].type) continue;
        u8 *e = s + 446 + 16 * i;
        e[0] = parts[i].active ? 0x80 : 0x00;
        e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;  // CHS "too large": addressing is by LBA
        e[4] = parts[i].type;
        e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
        le32(e + 8, parts[i].first);
        le32(e + 12, parts[i].count);
    }
    s[510] = 0x55; s[511] = 0xAA;
}

// FAT32

#define EOC 0x0FFFFFFFu

void fat32_set_time(fat32_t *v, u16 year, u8 month, u8 day, u8 hour, u8 min, u8 sec) {
    if (year < 1980 || year > 2107 || month < 1 || month > 12 || day < 1 || day > 31) { year = 2026; month = 1; day = 1; hour = min = sec = 0; }
    v->date = (u16)(((year - 1980) << 9) | (month << 5) | day);
    v->time = (u16)((hour << 11) | (min << 5) | (sec / 2));
}

static int vr(fat32_t *v, u32 sec, u32 n, void *buf) { return blk_read(v->dev, v->start + sec, n, buf); }
static int vw(fat32_t *v, u32 sec, u32 n, const void *buf) { return blk_write(v->dev, v->start + sec, n, buf); }

static int fat_flush(fat32_t *v) {
    if (!v->fat_dirty) return 0;
    int r = vw(v, v->rsvd + v->fat_sec, 1, v->fatbuf);
    if (!r) r = vw(v, v->rsvd + v->fatsz + v->fat_sec, 1, v->fatbuf);
    if (!r) v->fat_dirty = false;
    return r;
}

static int fat_set(fat32_t *v, u32 cluster, u32 val) {
    u32 sec = cluster >> 7;
    if (sec != v->fat_sec || v->fat_sec == 0xFFFFFFFFu) {
        int r = fat_flush(v);
        if (r) return r;
        r = vr(v, v->rsvd + sec, 1, v->fatbuf);
        if (r) return r;
        v->fat_sec = sec;
    }
    le32(v->fatbuf + 4 * (cluster & 127), val & 0x0FFFFFFFu);
    v->fat_dirty = true;
    return 0;
}

static u32 clus_sector(const fat32_t *v, u32 c) { return v->data_start + (c - 2) * v->spc; }

static void boot_sector(const fat32_t *v, u8 *b, u64 start) {
    k_memset(b, 0, 512);
    b[0] = 0xEB; b[1] = 0x58; b[2] = 0x90;
    k_memcpy(b + 3, "VESPEROS", 8);
    le16(b + 11, 512); b[13] = (u8)v->spc; le16(b + 14, v->rsvd);
    b[16] = 2; le16(b + 17, 0); le16(b + 19, 0); b[21] = 0xF8; le16(b + 22, 0);
    le16(b + 24, 63); le16(b + 26, 255);
    le32(b + 28, start > 0xFFFFFFFFull ? 0 : (u32)start);
    le32(b + 32, v->total); le32(b + 36, v->fatsz);
    le16(b + 40, 0); le16(b + 42, 0);
    le32(b + 44, FAT32_ROOT); le16(b + 48, 1); le16(b + 50, 6);
    b[64] = 0x80; b[66] = 0x29; le32(b + 67, v->volid);
    k_memcpy(b + 71, v->label, 11);
    k_memcpy(b + 82, "FAT32   ", 8);
    b[510] = 0x55; b[511] = 0xAA;
}

static void fsinfo_sector(const fat32_t *v, u8 *b) {
    k_memset(b, 0, 512);
    le32(b, 0x41615252u); le32(b + 484, 0x61417272u);
    le32(b + 488, v->nclusters - v->used_clusters);
    le32(b + 492, v->next_cluster);
    b[510] = 0x55; b[511] = 0xAA;               // trail signature 0xAA550000
}

static void upper_label(char out[11], const char *in) {
    int i = 0;
    for (; i < 11 && in[i]; i++) out[i] = (in[i] >= 'a' && in[i] <= 'z') ? (char)(in[i] - 32) : in[i];
    for (; i < 11; i++) out[i] = ' ';
}

int fat32_format(fat32_t *v, blk_dev_t *d, u64 start, u32 sectors, const char *label, u32 volid) {
    if (d->sector_size != 512) return BLK_E_NOSUP;
    k_memset(v, 0, sizeof *v);
    v->dev = d; v->start = start; v->total = sectors; v->rsvd = 32; v->volid = volid;
    v->fat_sec = 0xFFFFFFFFu;
    upper_label(v->label, label);
    fat32_set_time(v, 0, 0, 0, 0, 0, 0);

    // biggest cluster size (max 4 KiB) that still gives >= 65525 clusters
    // fewer than that and it's FAT16 by spec
    u32 spc = 0;
    for (u32 try = 8; try >= 1; try >>= 1) {
        u32 cc = sectors / try, fz = 0;
        for (int k = 0; k < 3; k++) {
            fz = ((cc + 2) * 4 + 511) / 512;
            cc = (sectors - v->rsvd - 2 * fz) / try;
        }
        if (cc >= 65525 + 16) { spc = try; v->fatsz = fz; v->nclusters = cc; break; }
    }
    if (!spc || sectors > 0x7FFFFFFFu) return DF_E_GEOM;
    v->spc = spc;
    v->data_start = v->rsvd + 2 * v->fatsz;
    v->next_cluster = 3;                        // cluster 2 is the root directory
    v->used_clusters = 1;

    int r;
    if ((r = df_zero(d, start, v->data_start + spc))) return r;      // reserved + both FATs + root directory cluster
    u8 b[512];
    boot_sector(v, b, start);
    if ((r = vw(v, 0, 1, b)) || (r = vw(v, 6, 1, b))) return r;
    fsinfo_sector(v, b);
    if ((r = vw(v, 1, 1, b)) || (r = vw(v, 7, 1, b))) return r;

    if ((r = fat_set(v, 0, 0x0FFFFFF8u)) || (r = fat_set(v, 1, 0x0FFFFFFFu)) || (r = fat_set(v, FAT32_ROOT, EOC))) return r;

    // volume label entry in the root directory
    u8 e[512];
    k_memset(e, 0, 512);
    k_memcpy(e, v->label, 11);
    e[11] = 0x08;
    le16(e + 22, v->time); le16(e + 24, v->date);
    return vw(v, clus_sector(v, FAT32_ROOT), 1, e);
}

static int to83(const char *name, u8 out[11]) {
    k_memset(out, ' ', 11);
    int n = 0, ext = 0, in_ext = 0;
    for (const char *p = name; *p; p++) {
        char c = *p;
        if (c == '.') { if (in_ext || n == 0) return DF_E_NAME; in_ext = 1; continue; }
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '~')) return DF_E_NAME;
        if (in_ext) { if (ext >= 3) return DF_E_NAME; out[8 + ext++] = (u8)c; }
        else        { if (n >= 8)   return DF_E_NAME; out[n++] = (u8)c; }
    }
    return n ? 0 : DF_E_NAME;
}

static int dir_add(fat32_t *v, u32 dir, const u8 name83[11], u8 attr, u32 first, u32 size) {
    u8 sec[512];
    for (u32 s = 0; s < v->spc; s++) {
        u32 lba = clus_sector(v, dir) + s;
        int r = vr(v, lba, 1, sec);
        if (r) return r;
        for (int i = 0; i < 16; i++) {
            u8 *e = sec + 32 * i;
            if (e[0] == 0x00 || e[0] == 0xE5) {
                k_memset(e, 0, 32);
                k_memcpy(e, name83, 11);
                e[11] = attr;
                le16(e + 14, v->time); le16(e + 16, v->date); le16(e + 18, v->date);
                le16(e + 20, first >> 16); le16(e + 22, v->time); le16(e + 24, v->date);
                le16(e + 26, first & 0xFFFF); le32(e + 28, size);
                return vw(v, lba, 1, sec);
            }
        }
    }
    return DF_E_FULL;
}

// ---- long file names (VFAT)
// a name that does not fit 8.3 is stored as a run of long-name entries (13 UTF-16 characters each, last piece first)
// directly in front of the normal short entry, which gets a generated alias like VESPER~1. 8.3 names are written as before.

static int lfn_name_ok(const char *name) {
    size_t n = k_strlen(name);
    if (n == 0 || n > 255 || name[n - 1] == ' ' || name[n - 1] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c > 0x7E) return 0;
        if (c == '"' || c == '*' || c == '/' || c == ':' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|') return 0;
    }
    return 1;
}

static u8 lfn_sum(const u8 n83[11]) {
    u8 sum = 0;
    for (int i = 0; i < 11; i++) sum = (u8)(((sum & 1) << 7) + (sum >> 1) + n83[i]);
    return sum;
}

static int alias_taken(fat32_t *v, u32 dir, const u8 n83[11]) {
    u8 sec[512];
    for (u32 s = 0; s < v->spc; s++) {
        if (vr(v, clus_sector(v, dir) + s, 1, sec)) return 1;
        for (int i = 0; i < 16; i++) {
            u8 *e = sec + 32 * i;
            if (e[0] == 0x00) return 0;
            if (e[0] == 0xE5 || e[11] == 0x0F) continue;
            int same = 1;
            for (int j = 0; j < 11; j++) if (e[j] != n83[j]) same = 0;
            if (same) return 1;
        }
    }
    return 0;
}

static char alias_char(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') return c;
    return '_';
}

// BASIS~N.EXT: up to 6 characters of the name, N = 1..9 until the alias is unused in this directory
static int make_alias(fat32_t *v, u32 dir, const char *name, u8 out[11]) {
    size_t n = k_strlen(name), dot = n;
    for (size_t i = n; i > 1; i--) if (name[i - 1] == '.') { dot = i - 1; break; }
    k_memset(out, ' ', 11);
    int b = 0, e = 0;
    for (size_t i = 0; i < dot && b < 6; i++) if (name[i] != ' ' && name[i] != '.') out[b++] = (u8)alias_char(name[i]);
    if (b == 0) out[b++] = '_';
    if (dot < n) for (size_t i = dot + 1; i < n && e < 3; i++) if (name[i] != ' ') out[8 + e++] = (u8)alias_char(name[i]);
    out[b] = '~';
    for (int tail = 1; tail <= 9; tail++) {
        out[b + 1] = (u8)('0' + tail);
        if (!alias_taken(v, dir, out)) return 0;
    }
    return DF_E_FULL;
}

// writes count consecutive directory entries at the first free run of the directory's cluster
static int dir_add_run(fat32_t *v, u32 dir, const u8 (*ents)[32], int count) {
    u8 sec[512];
    u32 per = v->spc * 16, start = 0, run = 0, loaded = 0xFFFFFFFFu;
    int found = 0;
    for (u32 idx = 0; idx < per && !found; idx++) {
        u32 s = idx / 16;
        if (s != loaded) { int r = vr(v, clus_sector(v, dir) + s, 1, sec); if (r) return r; loaded = s; }
        u8 f = sec[32 * (idx % 16)];
        if (f == 0x00 || f == 0xE5) { if (run == 0) start = idx; if (++run == (u32)count) found = 1; }
        else run = 0;
    }
    if (!found) return DF_E_FULL;
    for (int k = 0; k < count; k++) {
        u32 idx = start + (u32)k, lba = clus_sector(v, dir) + idx / 16;
        int r = vr(v, lba, 1, sec);
        if (r) return r;
        k_memcpy(sec + 32 * (idx % 16), ents[k], 32);
        if ((r = vw(v, lba, 1, sec))) return r;
    }
    return 0;
}

static int dir_add_lfn(fat32_t *v, u32 dir, const char *name, const u8 n83[11], u8 attr, u32 first, u32 size) {
    u8 ents[22][32];
    int len = (int)k_strlen(name), pieces = (len + 12) / 13;
    u8 sum = lfn_sum(n83);
    k_memset(ents, 0, sizeof ents);
    for (int k = 0; k < pieces; k++) {                       // stored last piece first
        int seq = pieces - k;
        u8 *e = ents[k];
        e[0] = (u8)(seq | (k == 0 ? 0x40 : 0));
        e[11] = 0x0F; e[13] = sum;
        for (int j = 0; j < 13; j++) {
            int ci = (seq - 1) * 13 + j;
            u16 ch = ci < len ? (u16)(u8)name[ci] : (ci == len ? 0x0000 : 0xFFFF);
            int off = j < 5 ? 1 + 2 * j : (j < 11 ? 14 + 2 * (j - 5) : 28 + 2 * (j - 11));
            le16(e + off, ch);
        }
    }
    u8 *e = ents[pieces];
    k_memcpy(e, n83, 11);
    e[11] = attr;
    le16(e + 14, v->time); le16(e + 16, v->date); le16(e + 18, v->date);
    le16(e + 20, first >> 16); le16(e + 22, v->time); le16(e + 24, v->date);
    le16(e + 26, first & 0xFFFF); le32(e + 28, size);
    return dir_add_run(v, dir, (const u8 (*)[32])ents, pieces + 1);
}

static int alloc_run(fat32_t *v, u32 n, u32 *first) {
    if (v->next_cluster - 2 + n > v->nclusters) return DF_E_FULL;
    *first = v->next_cluster;
    for (u32 i = 0; i < n; i++) {
        int r = fat_set(v, *first + i, (i + 1 == n) ? EOC : *first + i + 1);
        if (r) return r;
    }
    v->next_cluster += n;
    v->used_clusters += n;
    return 0;
}

int fat32_mkdir(fat32_t *v, u32 parent, const char *name, u32 *cluster_out) {
    u8 n83[11];
    int r = to83(name, n83);
    int lfn = 0;
    if (r == DF_E_NAME && lfn_name_ok(name)) { lfn = 1; r = make_alias(v, parent, name, n83); }   // like fat32_put: a long name + alias
    if (r) return r;
    u32 c;
    if ((r = alloc_run(v, 1, &c))) return r;
    if ((r = df_zero(v->dev, v->start + clus_sector(v, c), v->spc))) return r;
    u8 sec[512];
    k_memset(sec, 0, 512);
    u8 *dot = sec, *dd = sec + 32;
    k_memset(dot, ' ', 11); dot[0] = '.';
    k_memset(dd, ' ', 11);  dd[0] = dd[1] = '.';
    dot[11] = dd[11] = 0x10;
    le16(dot + 22, v->time); le16(dot + 24, v->date); le16(dd + 22, v->time); le16(dd + 24, v->date);
    le16(dot + 20, c >> 16); le16(dot + 26, c & 0xFFFF);
    u32 pc = (parent == FAT32_ROOT) ? 0 : parent;   // ".." of a root child points to cluster 0, not 2
    le16(dd + 20, pc >> 16); le16(dd + 26, pc & 0xFFFF);
    if ((r = vw(v, clus_sector(v, c), 1, sec))) return r;
    if ((r = lfn ? dir_add_lfn(v, parent, name, n83, 0x10, c, 0) : dir_add(v, parent, n83, 0x10, c, 0))) return r;
    if (cluster_out) *cluster_out = c;
    return 0;
}

static int k_memcmp_(const void *a, const void *b, size_t n) {
    const u8 *x = (const u8 *)a, *y = (const u8 *)b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return 1;
    return 0;
}

static u8 vbuf[32768];                          // read-back verification window: 64 sectors

static int write_verified(fat32_t *v, u32 sec, const u8 *src, u32 nsec) {
    while (nsec) {
        u32 n = nsec > 64 ? 64 : nsec;
        int r = vw(v, sec, n, src);
        if (r) return r;
        r = vr(v, sec, n, vbuf);
        if (r) return r;
        if (k_memcmp_(vbuf, src, n * 512)) return DF_E_VERIFY;
        sec += n; src += n * 512; nsec -= n;
    }
    return 0;
}

int fat32_put(fat32_t *v, u32 dir, const char *name, const void *data, u32 len) {
    u8 n83[11];
    int r = to83(name, n83);
    int lfn = 0;
    if (r == DF_E_NAME && lfn_name_ok(name)) { lfn = 1; r = make_alias(v, dir, name, n83); }   // not 8.3: long name + alias
    if (r) return r;
    u32 cbytes = v->spc * 512;
    u32 nclus = (len + cbytes - 1) / cbytes;
    u32 first = 0;
    if (nclus && (r = alloc_run(v, nclus, &first))) return r;
    if (nclus) {
        u32 sec = clus_sector(v, first);
        u32 full = len / 512, tail = len % 512;
        if ((r = write_verified(v, sec, (const u8 *)data, full))) return r;
        u32 done = full;
        if (tail) {
            u8 last[512];
            k_memset(last, 0, 512);
            k_memcpy(last, (const u8 *)data + (size_t)full * 512, tail);
            if ((r = write_verified(v, sec + full, last, 1))) return r;
            done++;
        }
        u32 slack = nclus * v->spc - done;       // rest of the last cluster: clear stale disk contents
        if (slack && (r = df_zero(v->dev, v->start + sec + done, slack))) return r;
    }
    return lfn ? dir_add_lfn(v, dir, name, n83, 0x20, first, len) : dir_add(v, dir, n83, 0x20, first, len);
}

int fat32_finish(fat32_t *v) {
    int r = fat_flush(v);
    if (r) return r;
    u8 b[512];
    fsinfo_sector(v, b);
    if ((r = vw(v, 1, 1, b)) || (r = vw(v, 7, 1, b))) return r;
    return blk_flush(v->dev);
}
