// SPDX-License-Identifier: BSD-3-Clause
// MFS, spec in docs/MFS.md: single-threaded, write-through, COW per txg
#include "mfsfs.h"
#include "diskfmt.h"
#include "string.h"

static int k_memcmp_(const void *a, const void *b, size_t n) { const u8 *x = a, *y = b; for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return 1; return 0; }

#define SPB 8u                                   // 512-byte sectors per block
#define INODE_SZ 256u
#define INO_PER_BLK (MFS_BLOCK / INODE_SZ)       // 16
#define DIRENT_SZ 256u
#define DE_PER_BLK (MFS_BLOCK / DIRENT_SZ)       // 16
#define BP_SZ 16u
#define BP_PER_BLK (MFS_BLOCK / BP_SZ)           // 256
#define UB_SLOTS 8u
#define LABEL_MAGIC "MFS2LBL"
#define UBER_MAGIC  "MFS2UBR"
#define SNAP_ENT 80u
#define MAX_HEIGHT 4

static void p32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void p64(u8 *p, u64 v) { p32(p, (u32)v); p32(p + 4, (u32)(v >> 32)); }
static u32 g32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u64 g64(const u8 *p) { return (u64)g32(p) | ((u64)g32(p + 4) << 32); }

static void bp_put(u8 *p, const mfs_bp_t *b) { p64(p, b->blk); p32(p + 8, b->crc); p32(p + 12, b->birth); }
static void bp_get(const u8 *p, mfs_bp_t *b) { b->blk = g64(p); b->crc = g32(p + 8); b->birth = g32(p + 12); }

static u64 now(mfs_t *m) { return m->clock ? m->clock() : 0; }

// raw block I/O, allocation

static int blk_rd(mfs_t *m, u64 blk, u8 *buf) {
    if (blk >= m->nblocks) return MFS_ECORRUPT;
    return blk_read(m->dev, m->base + blk * SPB, SPB, buf) ? MFS_EIO : 0;
}
static int blk_wr(mfs_t *m, u64 blk, const u8 *buf) {
    if (blk >= m->nblocks) return MFS_ECORRUPT;
    return blk_write(m->dev, m->base + blk * SPB, SPB, buf) ? MFS_EIO : 0;
}

static bool bit_get(const mfs_t *m, u64 b) { return (m->bitmap[b >> 3] >> (b & 7)) & 1; }
static void bit_set(mfs_t *m, u64 b)       { if (!bit_get(m, b)) { m->bitmap[b >> 3] |= (u8)(1u << (b & 7)); if (m->nfree) m->nfree--; } }
static void bit_clr(mfs_t *m, u64 b)       { if (bit_get(m, b))  { m->bitmap[b >> 3] &= (u8)~(1u << (b & 7)); m->nfree++; } }

static u64 alloc_block(mfs_t *m) {
    if (m->hold_reserve && m->nfree <= m->reserve) return 0;
    u32 span = m->data_end - m->data_start;
    for (u32 i = 0; i < span; i++) {
        u32 b = m->data_start + ((m->alloc_hint - m->data_start + i) % span);
        if (!bit_get(m, b)) { bit_set(m, b); m->alloc_hint = b + 1 < m->data_end ? b + 1 : m->data_start; return b; }
    }
    return 0;
}

static int commit_inner(mfs_t *m);

// block pointer replaced (COW) or subtree dropped
// born in the open txg: free now
// older: release after the next commit, never if a snapshot holds it
static int bp_release(mfs_t *m, const mfs_bp_t *b) {
    if (!b->blk) return 0;
    if (b->birth == (u32)m->cur_txg) { bit_clr(m, b->blk); return 0; }
    if (m->nsnaps && (u64)b->birth <= m->max_snap_txg) return 0;
    // list full: leave it marked, the next commit rebuilds the bitmap
    if (m->ntofree >= MFS_TOFREE) {
        m->leaked = true;
        return 0;
    }
    m->tofree[m->ntofree++] = b->blk;
    return 0;
}

// read a block through its pointer and verify the checksum, a null pointer is a hole (zeros)
static int bp_read(mfs_t *m, const mfs_bp_t *b, u8 *buf) {
    if (!b->blk) { k_memset(buf, 0, MFS_BLOCK); return 0; }
    int r = blk_rd(m, b->blk, buf);
    if (r) return r;
    if (df_crc32(buf, MFS_BLOCK) != b->crc) return MFS_ECORRUPT;
    return 0;
}

// write buf as the new content behind *slot, in place if born in this txg, else copy-on-write
static int bp_write(mfs_t *m, mfs_bp_t *slot, const u8 *buf) {
    u32 crc = df_crc32(buf, MFS_BLOCK);
    u64 blk;
    mfs_bp_t old = *slot;
    bool inplace = old.blk && old.birth == (u32)m->cur_txg;
    if (inplace) blk = old.blk;
    else { blk = alloc_block(m); if (!blk) return MFS_ENOSPC; }
    int r = blk_wr(m, blk, buf);
    if (r) { if (!inplace) bit_clr(m, blk); return r; }
    slot->blk = blk; slot->crc = crc; slot->birth = (u32)m->cur_txg;
    if (!inplace) { r = bp_release(m, &old); if (r) return r; }
    m->dirty = true;
    return 0;
}

// block trees (files, directories, the inode file)

static u8 lvl[MAX_HEIGHT + 2][MFS_BLOCK];        // one scratch block per recursion level

static u64 tree_cap(u32 h) { return h >= 4 ? (1ull << 32) : (1ull << (8 * h)); }

static int get_rec(mfs_t *m, const mfs_bp_t *slot, int level, u64 idx, u8 *out) {
    if (!slot->blk) { k_memset(out, 0, MFS_BLOCK); return 0; }
    if (level == 0) return bp_read(m, slot, out);
    u8 *ind = lvl[level];
    int r = bp_read(m, slot, ind);
    if (r) return r;
    u32 i = (u32)((idx >> (8 * (level - 1))) & 255);
    mfs_bp_t c; bp_get(ind + i * BP_SZ, &c);
    return get_rec(m, &c, level - 1, idx & ((1ull << (8 * (level - 1))) - 1), out);
}
static int tree_get(mfs_t *m, const mfs_tree_t *t, u64 idx, u8 *out) {
    if (idx >= tree_cap(t->height)) { k_memset(out, 0, MFS_BLOCK); return 0; }
    return get_rec(m, &t->root, (int)t->height, idx, out);
}

static int put_rec(mfs_t *m, mfs_bp_t *slot, int level, u64 idx, const u8 *data) {
    if (level == 0) return bp_write(m, slot, data);
    u8 *ind = lvl[level];
    int r = bp_read(m, slot, ind);
    if (r) return r;
    u32 i = (u32)((idx >> (8 * (level - 1))) & 255);
    mfs_bp_t c; bp_get(ind + i * BP_SZ, &c);
    r = put_rec(m, &c, level - 1, idx & ((1ull << (8 * (level - 1))) - 1), data);
    if (r) return r;
    bp_put(ind + i * BP_SZ, &c);                  // lvl[level] is untouched by the deeper calls
    return bp_write(m, slot, ind);
}
static int tree_put(mfs_t *m, mfs_tree_t *t, u64 idx, const u8 *data) {
    if (idx >= (1ull << 32)) return MFS_EFBIG;
    while (idx >= tree_cap(t->height)) {
        if (t->root.blk) {                        // new root indirect block whose first slot is the old root
            u8 *ind = lvl[MAX_HEIGHT + 1];
            k_memset(ind, 0, MFS_BLOCK);
            bp_put(ind, &t->root);
            mfs_bp_t nb = { 0, 0, 0 };
            int r = bp_write(m, &nb, ind);
            if (r) return r;
            t->root = nb;
        }
        t->height++;
    }
    return put_rec(m, &t->root, (int)t->height, idx, data);
}

// release every block of the subtree at *slot that lies at index >= first
static int free_rec(mfs_t *m, mfs_bp_t *slot, int level, u64 first) {
    if (!slot->blk) return 0;
    if (level == 0) { int r = bp_release(m, slot); slot->blk = 0; return r; }
    u8 *ind = lvl[level];
    int r = bp_read(m, slot, ind);
    if (r) return r;
    u64 csz = 1ull << (8 * (level - 1));
    bool any = false;
    for (u32 i = 0; i < BP_PER_BLK; i++) {
        mfs_bp_t c; bp_get(ind + i * BP_SZ, &c);
        if (!c.blk) continue;
        u64 cs = (u64)i * csz;
        if (cs + csz <= first) { any = true; continue; }
        u64 cf = first > cs ? first - cs : 0;
        r = free_rec(m, &c, level - 1, cf);
        if (r) return r;
        mfs_bp_t keep = c;
        if (keep.blk) any = true;
        bp_put(ind + i * BP_SZ, &keep);           // a null pointer if the child was dropped
    }
    if (!any) { r = bp_release(m, slot); slot->blk = 0; return r; }
    return bp_write(m, slot, ind);
}
static int tree_free_from(mfs_t *m, mfs_tree_t *t, u64 first) {
    int r = free_rec(m, &t->root, (int)t->height, first);
    if (r) return r;
    if (!t->root.blk) t->height = 0;
    while (t->height > 0) {                       // a root whose only child is slot 0 is a wasted level: collapse it
        u8 *ind = lvl[MAX_HEIGHT + 1];
        if ((r = bp_read(m, &t->root, ind))) return r;
        bool only0 = true;
        for (u32 i = 1; i < BP_PER_BLK && only0; i++) { mfs_bp_t c; bp_get(ind + i * BP_SZ, &c); if (c.blk) only0 = false; }
        if (!only0) break;
        mfs_bp_t child; bp_get(ind, &child);
        mfs_bp_t old = t->root;
        t->root = child; t->height--;
        if ((r = bp_release(m, &old))) return r;
    }
    m->dirty = true;
    return 0;
}

// inodes

typedef struct { u32 mode, uid, gid, nlink, parent; u64 size, atime, mtime, ctime; mfs_tree_t tree; } inode_t;

static u8 ibuf[MFS_BLOCK];

static void inode_decode(const u8 *p, inode_t *n) {
    n->mode = g32(p); n->uid = g32(p + 4); n->gid = g32(p + 8); n->nlink = g32(p + 12);
    n->size = g64(p + 16); n->atime = g64(p + 24); n->mtime = g64(p + 32); n->ctime = g64(p + 40);
    n->parent = g32(p + 48); n->tree.height = g32(p + 52); bp_get(p + 56, &n->tree.root);
}
static void inode_encode(u8 *p, const inode_t *n) {
    k_memset(p, 0, INODE_SZ);
    p32(p, n->mode); p32(p + 4, n->uid); p32(p + 8, n->gid); p32(p + 12, n->nlink);
    p64(p + 16, n->size); p64(p + 24, n->atime); p64(p + 32, n->mtime); p64(p + 40, n->ctime);
    p32(p + 48, n->parent); p32(p + 52, n->tree.height); bp_put(p + 56, &n->tree.root);
}

static int inode_load(mfs_t *m, u32 ino, inode_t *n) {
    if (ino == 0 || ino >= m->ino_blocks * INO_PER_BLK) return MFS_ENOENT;
    int r = tree_get(m, &m->itree, ino / INO_PER_BLK, ibuf);
    if (r) return r;
    inode_decode(ibuf + (ino % INO_PER_BLK) * INODE_SZ, n);
    return n->mode ? 0 : MFS_ENOENT;
}
static int inode_store(mfs_t *m, u32 ino, const inode_t *n) {
    int r = tree_get(m, &m->itree, ino / INO_PER_BLK, ibuf);
    if (r) return r;
    inode_encode(ibuf + (ino % INO_PER_BLK) * INODE_SZ, n);
    return tree_put(m, &m->itree, ino / INO_PER_BLK, ibuf);
}

static int inode_alloc(mfs_t *m, u32 *out) {
    for (u32 b = 0; b < m->ino_blocks; b++) {
        int r = tree_get(m, &m->itree, b, ibuf);
        if (r) return r;
        for (u32 s = (b == 0 ? 2 : 0); s < INO_PER_BLK; s++)        // inode 0 is invalid, 1 is the root
            if (g32(ibuf + s * INODE_SZ) == 0) { *out = b * INO_PER_BLK + s; return 0; }
    }
    u32 nb = m->ino_blocks;                                          // grow the inode file by one block
    k_memset(ibuf, 0, MFS_BLOCK);
    int r = tree_put(m, &m->itree, nb, ibuf);
    if (r) return r;
    m->ino_blocks++;
    *out = nb * INO_PER_BLK;
    return 0;
}

// directories (array of 256-byte entries)

static u8 dbuf[MFS_BLOCK];

static int dir_find(mfs_t *m, const inode_t *d, const char *name, u32 *ino, u32 *slot, u8 *type) {
    u32 len = (u32)k_strlen(name);
    u32 nslots = (u32)(d->size / DIRENT_SZ);
    for (u32 b = 0; b * DE_PER_BLK < nslots; b++) {
        int r = tree_get(m, &d->tree, b, dbuf);
        if (r) return r;
        for (u32 s = 0; s < DE_PER_BLK && b * DE_PER_BLK + s < nslots; s++) {
            u8 *e = dbuf + s * DIRENT_SZ;
            if (g32(e) && e[5] == len && !k_memcmp_(e + 6, name, len)) {
                if (ino) *ino = g32(e);
                if (slot) *slot = b * DE_PER_BLK + s;
                if (type) *type = e[4];
                return 0;
            }
        }
    }
    return MFS_ENOENT;
}

static u8 mode_to_dt(u32 mode) { u32 t = mode & MFS_S_IFMT; return t == MFS_S_IFDIR ? 4 : t == MFS_S_IFLNK ? 10 : 8; }

static int dir_add(mfs_t *m, u32 dino, inode_t *d, const char *name, u32 ino, u32 mode) {
    u32 len = (u32)k_strlen(name);
    u32 nslots = (u32)(d->size / DIRENT_SZ), slot = nslots;
    int r;
    for (u32 b = 0; b * DE_PER_BLK < nslots && slot == nslots; b++) {         // reuse a freed slot if there is one
        if ((r = tree_get(m, &d->tree, b, dbuf))) return r;
        for (u32 s = 0; s < DE_PER_BLK && b * DE_PER_BLK + s < nslots; s++)
            if (!g32(dbuf + s * DIRENT_SZ)) { slot = b * DE_PER_BLK + s; break; }
    }
    u32 b = slot / DE_PER_BLK;
    if (slot == nslots && slot % DE_PER_BLK == 0) k_memset(dbuf, 0, MFS_BLOCK);
    else if ((r = tree_get(m, &d->tree, b, dbuf))) return r;
    u8 *e = dbuf + (slot % DE_PER_BLK) * DIRENT_SZ;
    k_memset(e, 0, DIRENT_SZ);
    p32(e, ino); e[4] = mode_to_dt(mode); e[5] = (u8)len; k_memcpy(e + 6, name, len);
    if ((r = tree_put(m, &d->tree, b, dbuf))) return r;
    if (slot == nslots) d->size += DIRENT_SZ;
    d->mtime = d->ctime = now(m);
    return inode_store(m, dino, d);
}

static int dir_remove_slot(mfs_t *m, u32 dino, inode_t *d, u32 slot) {
    u32 b = slot / DE_PER_BLK;
    int r = tree_get(m, &d->tree, b, dbuf);
    if (r) return r;
    k_memset(dbuf + (slot % DE_PER_BLK) * DIRENT_SZ, 0, DIRENT_SZ);
    if ((r = tree_put(m, &d->tree, b, dbuf))) return r;
    d->mtime = d->ctime = now(m);
    return inode_store(m, dino, d);
}

static int dir_is_empty(mfs_t *m, const inode_t *d) {
    u32 nslots = (u32)(d->size / DIRENT_SZ);
    for (u32 b = 0; b * DE_PER_BLK < nslots; b++) {
        int r = tree_get(m, &d->tree, b, dbuf);
        if (r) return r;
        for (u32 s = 0; s < DE_PER_BLK && b * DE_PER_BLK + s < nslots; s++)
            if (g32(dbuf + s * DIRENT_SZ)) return 0;
    }
    return 1;
}

static int valid_name(const char *n) {
    size_t l = k_strlen(n);
    if (l == 0) return MFS_EINVAL;
    if (l > MFS_NAME_MAX) return MFS_ENAMETOOLONG;
    for (size_t i = 0; i < l; i++) if (n[i] == '/') return MFS_EINVAL;
    if ((l == 1 && n[0] == '.') || (l == 2 && n[0] == '.' && n[1] == '.')) return MFS_EINVAL;
    return 0;
}

// bitmap rebuild / consistency walk

static u8 mbuf[MFS_BLOCK];
#define WALK_REBUILD 0
#define WALK_CHECK   1

static int mark_bp(mfs_t *m, const mfs_bp_t *b, int level, int mode) {
    if (!b->blk) return 0;
    if (b->blk < m->data_start || b->blk >= m->data_end) return MFS_ECORRUPT;
    if (mode == WALK_REBUILD) bit_set(m, b->blk);
    else if (!bit_get(m, b->blk)) return MFS_ECORRUPT;       // reachable but marked free: a double-allocation waiting to happen
    if (level == 0) {
        if (mode == WALK_CHECK) return bp_read(m, b, lvl[0]);  // verifies the data block's checksum
        return 0;
    }
    u8 *ind = lvl[level];
    int r = bp_read(m, b, ind);
    if (r) return r;
    for (u32 i = 0; i < BP_PER_BLK; i++) {
        mfs_bp_t c; bp_get(ind + i * BP_SZ, &c);
        if ((r = mark_bp(m, &c, level - 1, mode))) return r;
    }
    return 0;
}

static int mark_volume(mfs_t *m, const mfs_tree_t *it, u32 ino_blocks, int mode) {
    int r = mark_bp(m, &it->root, (int)it->height, mode);
    if (r) return r;
    for (u32 b = 0; b < ino_blocks; b++) {
        if ((r = tree_get(m, it, b, mbuf))) return r;
        for (u32 s = 0; s < INO_PER_BLK; s++) {
            inode_t n;
            inode_decode(mbuf + s * INODE_SZ, &n);
            if (!n.mode) continue;
            if (n.tree.height > MAX_HEIGHT) return MFS_ECORRUPT;
            if ((r = mark_bp(m, &n.tree.root, (int)n.tree.height, mode))) return r;
        }
    }
    return 0;
}

static int rebuild_bitmap(mfs_t *m) {
    k_memset(m->bitmap, 0, ((u64)m->nblocks + 7) >> 3);
    m->nfree = m->data_end - m->data_start;
    int r = mark_volume(m, &m->itree, m->ino_blocks, WALK_REBUILD);
    if (r) return r;
    if (m->snap_bp.blk) bit_set(m, m->snap_bp.blk);
    for (int i = 0; i < m->nsnaps; i++)
        if ((r = mark_volume(m, &m->snaps[i].itree, m->snaps[i].ino_blocks, WALK_REBUILD))) return r;
    m->ntofree = 0;
    return 0;
}

int mfs_check(mfs_t *m) {
    int r = mark_volume(m, &m->itree, m->ino_blocks, WALK_CHECK);
    for (int i = 0; !r && i < m->nsnaps; i++) r = mark_volume(m, &m->snaps[i].itree, m->snaps[i].ino_blocks, WALK_CHECK);
    return r;
}

// label, uberblocks, commit, mount

static u8 sbuf[MFS_BLOCK];

static void seal(u8 *blk) { p32(blk + 4092, df_crc32(blk, 4092)); }
static int sealed_ok(const u8 *blk) { return g32(blk + 4092) == df_crc32(blk, 4092); }

static int write_label(mfs_t *m) {
    k_memset(sbuf, 0, MFS_BLOCK);
    k_memcpy(sbuf, LABEL_MAGIC, 8);
    p32(sbuf + 8, 1); p32(sbuf + 12, MFS_BLOCK); p64(sbuf + 16, m->nblocks);
    k_memcpy(sbuf + 24, m->uuid, 16); k_memcpy(sbuf + 40, m->label, 32);
    seal(sbuf);
    int r = blk_wr(m, 0, sbuf);
    if (!r) r = blk_wr(m, m->nblocks - 1, sbuf);
    return r;
}

static int write_snap_table(mfs_t *m) {
    mfs_bp_t old = m->snap_bp;
    if (m->nsnaps == 0) { m->snap_bp.blk = 0; return bp_release(m, &old); }
    k_memset(sbuf, 0, MFS_BLOCK);
    for (int i = 0; i < m->nsnaps; i++) {
        u8 *e = sbuf + i * SNAP_ENT; const mfs_snap_t *s = &m->snaps[i];
        k_memcpy(e, s->name, 32); p64(e + 32, s->txg); p64(e + 40, s->time);
        bp_put(e + 48, &s->itree.root); p32(e + 64, s->itree.height); p32(e + 68, s->ino_blocks);
    }
    mfs_bp_t nb = { 0, 0, 0 };
    int r = bp_write(m, &nb, sbuf);
    if (r) return r;
    m->snap_bp = nb;
    return bp_release(m, &old);
}

static int commit_inner(mfs_t *m) {
    int r = blk_flush(m->dev);                                      // every data/metadata block of this txg is durable
    if (r) return MFS_EIO;
    u8 ub[MFS_BLOCK];
    k_memset(ub, 0, MFS_BLOCK);
    k_memcpy(ub, UBER_MAGIC, 8);
    p64(ub + 8, m->cur_txg); p64(ub + 16, now(m));
    bp_put(ub + 24, &m->itree.root); p32(ub + 40, m->itree.height); p32(ub + 44, m->ino_blocks);
    bp_put(ub + 48, &m->snap_bp); p32(ub + 64, (u32)m->nsnaps);
    k_memcpy(ub + 68, m->uuid, 16);
    seal(ub);
    u32 slot = (u32)(m->cur_txg % UB_SLOTS);
    if ((r = blk_wr(m, 1 + slot, ub))) return r;                    // ... before the uberblock that points at them
    if (blk_flush(m->dev)) return MFS_EIO;
    if ((r = blk_wr(m, m->data_end + slot, ub))) return r;          // mirror ring at the end of the volume
    if (blk_flush(m->dev)) return MFS_EIO;
    for (int i = 0; i < m->ntofree; i++) bit_clr(m, m->tofree[i]);  // now the replaced blocks may be reused
    m->ntofree = 0;
    m->cur_txg++;
    m->dirty = false;
    return 0;
}

int mfs_commit(mfs_t *m) {
    if (!m->mounted) return MFS_EINVAL;
    if (m->tainted) return MFS_EIO;                                 // never persist a half-applied operation
    if (!m->dirty && m->ntofree == 0) return 0;
    int r = commit_inner(m);
    if (!r && m->leaked) { m->leaked = false; r = rebuild_bitmap(m); }
    return r;
}
int mfs_unmount(mfs_t *m) {
    int r = mfs_commit(m);
    m->mounted = false;
    return r;
}

static void init_geometry(mfs_t *m, blk_dev_t *d, u64 base, u32 nblocks, u8 *bitmap, u64 (*clock)(void)) {
    k_memset(m, 0, sizeof *m);
    m->dev = d; m->base = base; m->nblocks = nblocks;
    m->data_start = 1 + UB_SLOTS;
    m->data_end = nblocks - 1 - UB_SLOTS;
    m->alloc_hint = m->data_start;
    m->bitmap = bitmap; m->clock = clock;
    m->nfree = m->data_end - m->data_start;
    m->reserve = 64 + nblocks / 64;
}

static int usable_blocks(blk_dev_t *d, u64 sectors, u32 *nb) {
    if (d->sector_size != 512) return MFS_EINVAL;
    u64 n = sectors / SPB;
    if (n > MFS_MAX_BLOCKS) n = MFS_MAX_BLOCKS;
    if (n < 64) return MFS_ENOSPC;
    *nb = (u32)n;
    return 0;
}

int mfs_format(mfs_t *m, blk_dev_t *d, u64 base, u64 sectors, const char *label, u8 *bitmap, u64 (*clock)(void)) {
    u32 nb; int r = usable_blocks(d, sectors, &nb);
    if (r) return r;
    init_geometry(m, d, base, nb, bitmap, clock);
    k_memset(bitmap, 0, ((u64)nb + 7) >> 3);
    df_make_guid(m->uuid);
    size_t ll = k_strlen(label); if (ll > 31) ll = 31;
    k_memcpy(m->label, label, ll);
    k_memset(sbuf, 0, MFS_BLOCK);
    for (u32 i = 0; i < UB_SLOTS; i++) {                           // clear any old uberblocks that happen to be on the disk
        if ((r = blk_wr(m, 1 + i, sbuf))) return r;
        if ((r = blk_wr(m, m->data_end + i, sbuf))) return r;
    }
    if ((r = write_label(m))) return r;
    m->cur_txg = 1; m->mounted = true;
    k_memset(ibuf, 0, MFS_BLOCK);                                   // inode file block 0 holds inode 1 = root directory
    if ((r = tree_put(m, &m->itree, 0, ibuf))) return r;
    m->ino_blocks = 1;
    inode_t root; k_memset(&root, 0, sizeof root);
    root.mode = MFS_S_IFDIR | 0755; root.nlink = 2; root.parent = MFS_ROOT_INO;
    root.atime = root.mtime = root.ctime = now(m);
    if ((r = inode_store(m, MFS_ROOT_INO, &root))) return r;
    m->dirty = true;
    return mfs_commit(m);
}

int mfs_mount(mfs_t *m, blk_dev_t *d, u64 base, u64 sectors, u8 *bitmap, u64 (*clock)(void)) {
    u32 nb; int r = usable_blocks(d, sectors, &nb);
    if (r) return r;
    mfs_t tmp;                                                     // only used to reach the label before we know the geometry
    init_geometry(&tmp, d, base, nb, bitmap, clock);
    if (blk_rd(&tmp, 0, sbuf) || !sealed_ok(sbuf) || k_memcmp_(sbuf, LABEL_MAGIC, 8)) {
        r = blk_rd(&tmp, nb - 1, sbuf);                            // the copy at the end, only exists if sizes agree (nblocks may have truncated the volume)
        if (r || !sealed_ok(sbuf) || k_memcmp_(sbuf, LABEL_MAGIC, 8)) return MFS_ECORRUPT;
    }
    u64 lab_nb = g64(sbuf + 16);
    if (g32(sbuf + 12) != MFS_BLOCK || lab_nb > nb || lab_nb < 64) return MFS_ECORRUPT;
    nb = (u32)lab_nb;
    init_geometry(m, d, base, nb, bitmap, clock);
    k_memcpy(m->uuid, sbuf + 24, 16); k_memcpy(m->label, sbuf + 40, 32); m->label[31] = 0;

    u8 ub[MFS_BLOCK], best[MFS_BLOCK]; u64 best_txg = 0; bool found = false;
    for (u32 i = 0; i < 2 * UB_SLOTS; i++) {
        u64 blk = i < UB_SLOTS ? 1 + i : m->data_end + (i - UB_SLOTS);
        if (blk_rd(m, blk, ub) || k_memcmp_(ub, UBER_MAGIC, 8) || !sealed_ok(ub) || k_memcmp_(ub + 68, m->uuid, 16)) continue;
        u64 txg = g64(ub + 8);
        if (!found || txg > best_txg) { best_txg = txg; k_memcpy(best, ub, MFS_BLOCK); found = true; }
    }
    if (!found) return MFS_ECORRUPT;
    bp_get(best + 24, &m->itree.root); m->itree.height = g32(best + 40); m->ino_blocks = g32(best + 44);
    bp_get(best + 48, &m->snap_bp); m->nsnaps = (int)g32(best + 64);
    if (m->itree.height > MAX_HEIGHT || m->nsnaps < 0 || m->nsnaps > MFS_MAX_SNAPS) return MFS_ECORRUPT;
    if (m->nsnaps) {
        u8 tb[MFS_BLOCK];
        if ((r = bp_read(m, &m->snap_bp, tb))) return r;
        for (int i = 0; i < m->nsnaps; i++) {
            const u8 *e = tb + i * SNAP_ENT; mfs_snap_t *s = &m->snaps[i];
            k_memcpy(s->name, e, 32); s->name[31] = 0; s->txg = g64(e + 32); s->time = g64(e + 40);
            bp_get(e + 48, &s->itree.root); s->itree.height = g32(e + 64); s->ino_blocks = g32(e + 68);
            if (s->itree.height > MAX_HEIGHT) return MFS_ECORRUPT;
            if (s->txg > m->max_snap_txg) m->max_snap_txg = s->txg;
        }
    }
    m->cur_txg = best_txg + 1;
    m->mounted = true;
    if ((r = rebuild_bitmap(m))) { m->mounted = false; return r; }
    return 0;
}

// path resolution

#define MAX_LINKS 16
#define LINKBUF 512

static int read_link_target(mfs_t *m, const inode_t *n, char *buf, u32 cap);

static int walk(mfs_t *m, u32 cur, const char *path, bool follow_last, bool want_parent, int *links, u32 *out, char *last) {
    if (*path == '/') cur = MFS_ROOT_INO;
    while (*path == '/') path++;
    while (*path) {
        const char *e = path;
        while (*e && *e != '/') e++;
        size_t cl = (size_t)(e - path);
        const char *rest = e;
        while (*rest == '/') rest++;
        bool is_last = (*rest == 0);
        if (cl > MFS_NAME_MAX) return MFS_ENAMETOOLONG;
        char comp[MFS_NAME_MAX + 1];
        k_memcpy(comp, path, cl); comp[cl] = 0;
        inode_t ci;
        int r = inode_load(m, cur, &ci);
        if (r) return r;
        if ((ci.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
        if (want_parent && is_last) {
            if (k_streq(comp, ".") || k_streq(comp, "..")) return MFS_EINVAL;
            k_memcpy(last, comp, cl + 1);
            *out = cur;
            return 0;
        }
        if (k_streq(comp, ".")) { path = rest; continue; }
        if (k_streq(comp, "..")) { cur = ci.parent; path = rest; continue; }
        u32 child;
        if ((r = dir_find(m, &ci, comp, &child, NULL, NULL))) return r;
        inode_t chn;
        if ((r = inode_load(m, child, &chn))) return r;
        if ((chn.mode & MFS_S_IFMT) == MFS_S_IFLNK && (!is_last || follow_last)) {
            if (++*links > MAX_LINKS) return MFS_ELOOP;
            char tgt[LINKBUF];
            if ((r = read_link_target(m, &chn, tgt, sizeof tgt)) < 0) return r;
            if ((r = walk(m, cur, tgt, true, false, links, &child, NULL))) return r;
        }
        cur = child;
        path = rest;
    }
    if (want_parent) return MFS_EINVAL;
    *out = cur;
    return 0;
}

int mfs_resolve(mfs_t *m, u32 cwd, const char *path, bool follow_last, u32 *ino) {
    int links = 0;
    if (!*path) return MFS_ENOENT;
    return walk(m, cwd ? cwd : MFS_ROOT_INO, path, follow_last, false, &links, ino, NULL);
}
int mfs_resolve_parent(mfs_t *m, u32 cwd, const char *path, u32 *dir, char name[MFS_NAME_MAX + 1]) {
    int links = 0;
    if (!*path) return MFS_ENOENT;
    return walk(m, cwd ? cwd : MFS_ROOT_INO, path, true, true, &links, dir, name);
}

int mfs_lookup(mfs_t *m, u32 dir, const char *name, u32 *ino) {
    inode_t d; int r = inode_load(m, dir, &d);
    if (r) return r;
    if ((d.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    if (k_streq(name, ".")) { *ino = dir; return 0; }
    if (k_streq(name, "..")) { *ino = d.parent; return 0; }
    return dir_find(m, &d, name, ino, NULL, NULL);
}

// file data

static u8 xbuf[MFS_BLOCK];

int mfs_read(mfs_t *m, u32 ino, u64 off, void *buf, u32 len) {
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    if ((n.mode & MFS_S_IFMT) == MFS_S_IFDIR) return MFS_EISDIR;
    if (off >= n.size) return 0;
    if ((u64)len > n.size - off) len = (u32)(n.size - off);
    u8 *o = (u8 *)buf; u32 done = 0;
    while (done < len) {
        u32 bo = (u32)(off & (MFS_BLOCK - 1)), cnt = MFS_BLOCK - bo;
        if (cnt > len - done) cnt = len - done;
        if ((r = tree_get(m, &n.tree, off >> 12, xbuf))) return r;
        k_memcpy(o + done, xbuf + bo, cnt);
        done += cnt; off += cnt;
    }
    return (int)done;
}

static int write_inode_data(mfs_t *m, u32 ino, inode_t *n, u64 off, const u8 *buf, u32 len) {
    if (off + len < off || off + len >= (1ull << 44)) return MFS_EFBIG;
    u32 done = 0; int r;
    while (done < len) {
        u32 bo = (u32)(off & (MFS_BLOCK - 1)), cnt = MFS_BLOCK - bo;
        if (cnt > len - done) cnt = len - done;
        if (cnt == MFS_BLOCK) k_memcpy(xbuf, buf + done, cnt);
        else {
            if ((r = tree_get(m, &n->tree, off >> 12, xbuf))) return r;
            k_memcpy(xbuf + bo, buf + done, cnt);
        }
        if ((r = tree_put(m, &n->tree, off >> 12, xbuf))) return r;
        done += cnt; off += cnt;
    }
    if (off > n->size) n->size = off;
    n->mtime = n->ctime = now(m);
    if ((r = inode_store(m, ino, n))) return r;
    return (int)done;
}

static int impl_write(mfs_t *m, u32 ino, u64 off, const void *buf, u32 len) {
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    u32 t = n.mode & MFS_S_IFMT;
    if (t == MFS_S_IFDIR) return MFS_EISDIR;
    if (t != MFS_S_IFREG) return MFS_EINVAL;
    if (len == 0) return 0;
    return write_inode_data(m, ino, &n, off, (const u8 *)buf, len);
}

static int impl_truncate(mfs_t *m, u32 ino, u64 size) {
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    if ((n.mode & MFS_S_IFMT) != MFS_S_IFREG) return (n.mode & MFS_S_IFMT) == MFS_S_IFDIR ? MFS_EISDIR : MFS_EINVAL;
    if (size >= (1ull << 44)) return MFS_EFBIG;
    if (size < n.size) {
        u64 keep = (size + MFS_BLOCK - 1) >> 12;
        if ((r = tree_free_from(m, &n.tree, keep))) return r;
        u32 tail = (u32)(size & (MFS_BLOCK - 1));
        if (tail) {                                               // zero the cut-off part of the last block so regrowth reads zeros
            if ((r = tree_get(m, &n.tree, size >> 12, xbuf))) return r;
            k_memset(xbuf + tail, 0, MFS_BLOCK - tail);
            if ((r = tree_put(m, &n.tree, size >> 12, xbuf))) return r;
        }
    }
    n.size = size; n.mtime = n.ctime = now(m);
    return inode_store(m, ino, &n);
}

static int read_link_target(mfs_t *m, const inode_t *n, char *buf, u32 cap) {
    if (n->size >= cap) return MFS_ENAMETOOLONG;
    u32 len = (u32)n->size;
    u8 *tb = lvl[MAX_HEIGHT + 1];                                  // tree_put/get never use this slot except for height growth
    int r = tree_get(m, &n->tree, 0, tb);
    if (r) return r;
    k_memcpy(buf, tb, len); buf[len] = 0;
    return (int)len;
}

int mfs_readlink(mfs_t *m, u32 ino, char *buf, u32 n) {
    inode_t i; int r = inode_load(m, ino, &i);
    if (r) return r;
    if ((i.mode & MFS_S_IFMT) != MFS_S_IFLNK) return MFS_EINVAL;
    return read_link_target(m, &i, buf, n);
}

// namespace operations

static int new_node(mfs_t *m, u32 dir, const char *name, u32 mode, u32 uid, u32 gid, u32 *ino_out, const char *target) {
    int r = valid_name(name);
    if (r) return r;
    inode_t d;
    if ((r = inode_load(m, dir, &d))) return r;
    if ((d.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    r = dir_find(m, &d, name, NULL, NULL, NULL);
    if (r == 0) return MFS_EEXIST;
    if (r != MFS_ENOENT) return r;
    u32 ino;
    if ((r = inode_alloc(m, &ino))) return r;
    inode_t n; k_memset(&n, 0, sizeof n);
    n.mode = mode; n.uid = uid; n.gid = gid; n.nlink = ((mode & MFS_S_IFMT) == MFS_S_IFDIR) ? 2 : 1;
    n.parent = dir; n.atime = n.mtime = n.ctime = now(m);
    if ((r = inode_store(m, ino, &n))) return r;
    if (target) {
        u32 tl = (u32)k_strlen(target);
        if ((r = write_inode_data(m, ino, &n, 0, (const u8 *)target, tl)) < 0) { n.mode = 0; inode_store(m, ino, &n); return r; }
    }
    if ((mode & MFS_S_IFMT) == MFS_S_IFDIR) d.nlink++;
    if ((r = dir_add(m, dir, &d, name, ino, mode))) {
        inode_t z; k_memset(&z, 0, sizeof z); tree_free_from(m, &n.tree, 0); inode_store(m, ino, &z);
        return r;
    }
    if (ino_out) *ino_out = ino;
    return 0;
}

static int impl_create(mfs_t *m, u32 dir, const char *name, u32 mode, u32 uid, u32 gid, u32 *ino) {
    return new_node(m, dir, name, MFS_S_IFREG | (mode & 07777), uid, gid, ino, NULL);
}
static int impl_mkdir(mfs_t *m, u32 dir, const char *name, u32 mode, u32 uid, u32 gid, u32 *ino) {
    return new_node(m, dir, name, MFS_S_IFDIR | (mode & 07777), uid, gid, ino, NULL);
}
static int impl_symlink(mfs_t *m, u32 dir, const char *name, const char *target, u32 uid, u32 gid, u32 *ino) {
    size_t tl = k_strlen(target);
    if (tl == 0) return MFS_ENOENT;
    if (tl >= LINKBUF) return MFS_ENAMETOOLONG;
    return new_node(m, dir, name, MFS_S_IFLNK | 0777, uid, gid, ino, target);
}

static int impl_link(mfs_t *m, u32 dir, const char *name, u32 ino) {
    int r = valid_name(name);
    if (r) return r;
    inode_t n, d;
    if ((r = inode_load(m, ino, &n))) return r;
    if ((n.mode & MFS_S_IFMT) == MFS_S_IFDIR) return MFS_EPERM;
    if (n.nlink >= 65000) return MFS_EMLINK;
    if ((r = inode_load(m, dir, &d))) return r;
    if ((d.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    r = dir_find(m, &d, name, NULL, NULL, NULL);
    if (r == 0) return MFS_EEXIST;
    if (r != MFS_ENOENT) return r;
    if ((r = dir_add(m, dir, &d, name, ino, n.mode))) return r;
    n.nlink++; n.ctime = now(m);
    return inode_store(m, ino, &n);
}

static int drop_inode(mfs_t *m, u32 ino, inode_t *n) {
    int r = tree_free_from(m, &n->tree, 0);
    if (r) return r;
    inode_t z; k_memset(&z, 0, sizeof z);
    return inode_store(m, ino, &z);
}

static int impl_unlink(mfs_t *m, u32 dir, const char *name) {
    inode_t d, n; u32 ino, slot; int r;
    if ((r = inode_load(m, dir, &d))) return r;
    if ((d.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    if ((r = dir_find(m, &d, name, &ino, &slot, NULL))) return r;
    if ((r = inode_load(m, ino, &n))) return r;
    if ((n.mode & MFS_S_IFMT) == MFS_S_IFDIR) return MFS_EISDIR;
    if ((r = dir_remove_slot(m, dir, &d, slot))) return r;
    if (--n.nlink == 0) return drop_inode(m, ino, &n);
    n.ctime = now(m);
    return inode_store(m, ino, &n);
}

static int impl_rmdir(mfs_t *m, u32 dir, const char *name) {
    inode_t d, n; u32 ino, slot; int r;
    if ((r = inode_load(m, dir, &d))) return r;
    if ((d.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    if ((r = dir_find(m, &d, name, &ino, &slot, NULL))) return r;
    if ((r = inode_load(m, ino, &n))) return r;
    if ((n.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    if ((r = dir_is_empty(m, &n)) < 0) return r;
    if (!r) return MFS_ENOTEMPTY;
    d.nlink--;
    if ((r = dir_remove_slot(m, dir, &d, slot))) return r;
    return drop_inode(m, ino, &n);
}

static int impl_rename(mfs_t *m, u32 odir, const char *oname, u32 ndir, const char *nname) {
    int r;
    if ((r = valid_name(nname))) return r;
    inode_t od, ndv, si, di;
    inode_t *nd = (odir == ndir) ? &od : &ndv;
    u32 sino, sslot, dino = 0, dslot = 0;
    if ((r = inode_load(m, odir, &od))) return r;
    if (nd != &od && (r = inode_load(m, ndir, nd))) return r;
    if ((od.mode & MFS_S_IFMT) != MFS_S_IFDIR || (nd->mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    if ((r = dir_find(m, &od, oname, &sino, &sslot, NULL))) return r;
    if ((r = inode_load(m, sino, &si))) return r;
    bool sdir = (si.mode & MFS_S_IFMT) == MFS_S_IFDIR;
    if (odir == ndir && k_streq(oname, nname)) return 0;
    if (sdir && odir != ndir) {                                    // a directory may not move into its own subtree
        u32 c = ndir;
        for (int guard = 0; guard < 4096; guard++) {
            if (c == sino) return MFS_EINVAL;
            if (c == MFS_ROOT_INO) break;
            inode_t t; if ((r = inode_load(m, c, &t))) return r;
            c = t.parent;
        }
    }
    r = dir_find(m, nd, nname, &dino, &dslot, NULL);
    if (r && r != MFS_ENOENT) return r;
    if (r == 0) {
        if (dino == sino) return 0;                                // two names of the same file: nothing to do
        if ((r = inode_load(m, dino, &di))) return r;
        bool ddir = (di.mode & MFS_S_IFMT) == MFS_S_IFDIR;
        if (sdir && !ddir) return MFS_ENOTDIR;
        if (!sdir && ddir) return MFS_EISDIR;
        if (ddir) {
            if ((r = dir_is_empty(m, &di)) < 0) return r;
            if (!r) return MFS_ENOTEMPTY;
            nd->nlink--;
        }
        if ((r = dir_remove_slot(m, ndir, nd, dslot))) return r;
        if (ddir) { if ((r = drop_inode(m, dino, &di))) return r; }
        else if (--di.nlink == 0) { if ((r = drop_inode(m, dino, &di))) return r; }
        else { di.ctime = now(m); if ((r = inode_store(m, dino, &di))) return r; }
    }
    if (sdir && odir != ndir) { nd->nlink++; od.nlink--; }
    if ((r = dir_add(m, ndir, nd, nname, sino, si.mode))) return r;
    if ((r = dir_remove_slot(m, odir, &od, sslot))) return r;
    si.parent = sdir ? ndir : si.parent; si.ctime = now(m);
    return inode_store(m, sino, &si);
}

// attributes, readdir

int mfs_stat(mfs_t *m, u32 ino, mfs_stat_t *st) {
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    st->ino = ino; st->mode = n.mode; st->uid = n.uid; st->gid = n.gid; st->nlink = n.nlink;
    st->size = n.size; st->atime = n.atime; st->mtime = n.mtime; st->ctime = n.ctime;
    return 0;
}
static int impl_chmod(mfs_t *m, u32 ino, u32 mode) {
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    n.mode = (n.mode & MFS_S_IFMT) | (mode & 07777); n.ctime = now(m);
    return inode_store(m, ino, &n);
}
static int impl_chown(mfs_t *m, u32 ino, u32 uid, u32 gid) {
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    n.uid = uid; n.gid = gid; n.ctime = now(m);
    return inode_store(m, ino, &n);
}
static int impl_utimes(mfs_t *m, u32 ino, u64 atime, u64 mtime) {
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    n.atime = atime; n.mtime = mtime; n.ctime = now(m);
    return inode_store(m, ino, &n);
}

int mfs_readdir(mfs_t *m, u32 dir, u32 *cookie, mfs_dirent_t *e) {
    inode_t d; int r = inode_load(m, dir, &d);
    if (r) return r;
    if ((d.mode & MFS_S_IFMT) != MFS_S_IFDIR) return MFS_ENOTDIR;
    if (*cookie == 0) { e->ino = dir; e->type = 4; k_strcpy(e->name, "."); *cookie = 1; return 1; }
    if (*cookie == 1) { e->ino = d.parent; e->type = 4; k_strcpy(e->name, ".."); *cookie = 2; return 1; }
    u32 nslots = (u32)(d.size / DIRENT_SZ);
    for (u32 s = *cookie - 2; s < nslots; s++) {
        if ((r = tree_get(m, &d.tree, s / DE_PER_BLK, dbuf))) return r;
        const u8 *x = dbuf + (s % DE_PER_BLK) * DIRENT_SZ;
        if (!g32(x)) continue;
        e->ino = g32(x); e->type = x[4];
        k_memcpy(e->name, x + 6, x[5]); e->name[x[5]] = 0;
        *cookie = s + 3;
        return 1;
    }
    return 0;
}

// snapshots

static int find_snap(const mfs_t *m, const char *name) {
    for (int i = 0; i < m->nsnaps; i++) if (k_streq(m->snaps[i].name, name)) return i;
    return -1;
}
static void recompute_max_snap(mfs_t *m) {
    m->max_snap_txg = 0;
    for (int i = 0; i < m->nsnaps; i++) if (m->snaps[i].txg > m->max_snap_txg) m->max_snap_txg = m->snaps[i].txg;
}

static int impl_snapshot(mfs_t *m, const char *name) {
    size_t nl = k_strlen(name);
    if (nl == 0 || nl > 31) return MFS_EINVAL;
    if (find_snap(m, name) >= 0) return MFS_EEXIST;
    if (m->nsnaps >= MFS_MAX_SNAPS) return MFS_ENOSPC;
    m->dirty = true;
    int r = commit_inner(m);                                      // the snapshot is exactly the state just made durable
    if (r) return r;
    mfs_snap_t *s = &m->snaps[m->nsnaps];
    k_memset(s, 0, sizeof *s);
    k_memcpy(s->name, name, nl);
    s->txg = m->cur_txg - 1; s->time = now(m); s->itree = m->itree; s->ino_blocks = m->ino_blocks;
    m->nsnaps++;
    recompute_max_snap(m);
    if ((r = write_snap_table(m))) { m->nsnaps--; recompute_max_snap(m); return r; }
    m->dirty = true;
    return commit_inner(m);
}

static int impl_snapshot_delete(mfs_t *m, const char *name) {
    int i = find_snap(m, name);
    if (i < 0) return MFS_ENOENT;
    for (int j = i; j < m->nsnaps - 1; j++) m->snaps[j] = m->snaps[j + 1];
    m->nsnaps--;
    recompute_max_snap(m);
    int r = write_snap_table(m);
    if (r) return r;
    m->dirty = true;
    if ((r = commit_inner(m))) return r;
    return rebuild_bitmap(m);                                     // reclaim whatever only that snapshot kept alive
}

static int impl_snapshot_rollback(mfs_t *m, const char *name) {
    int i = find_snap(m, name);
    if (i < 0) return MFS_ENOENT;
    m->itree = m->snaps[i].itree; m->ino_blocks = m->snaps[i].ino_blocks;
    m->dirty = true;
    int r = commit_inner(m);
    if (r) return r;
    return rebuild_bitmap(m);
}
int mfs_snapshot_count(const mfs_t *m) { return m->nsnaps; }
const mfs_snap_t *mfs_snapshot_at(const mfs_t *m, int i) { return (i >= 0 && i < m->nsnaps) ? &m->snaps[i] : NULL; }

void mfs_statfs(const mfs_t *m, u64 *total, u64 *freeb) {
    *total = m->data_end - m->data_start;
    *freeb = m->nfree > m->reserve ? m->nfree - m->reserve : 0;       // what ordinary writes can still use
}


// public mutators: failure atomicity
// errors after blocks started changing (io, no space, bad crc) leave uncommitted state broken
// never commit it, mfs_abort() goes back to the last commit
// validation errors (ENOENT, EEXIST...) hit before any change, harmless
#define TAINTED(m, r) (((r) == MFS_EIO || (r) == MFS_ECORRUPT || (r) == MFS_ENOSPC) ? ((m)->tainted = true, (r)) : (r))
#define GUARD(m) do { if (!(m)->mounted) return MFS_EINVAL; if ((m)->tainted) return MFS_EIO; } while (0)

int mfs_create(mfs_t *m, u32 d, const char *n, u32 mode, u32 u, u32 g, u32 *i) { GUARD(m); int r = impl_create(m, d, n, mode, u, g, i); return TAINTED(m, r); }
int mfs_mkdir(mfs_t *m, u32 d, const char *n, u32 mode, u32 u, u32 g, u32 *i)  { GUARD(m); int r = impl_mkdir(m, d, n, mode, u, g, i); return TAINTED(m, r); }
int mfs_symlink(mfs_t *m, u32 d, const char *n, const char *t, u32 u, u32 g, u32 *i) { GUARD(m); int r = impl_symlink(m, d, n, t, u, g, i); return TAINTED(m, r); }
int mfs_link(mfs_t *m, u32 d, const char *n, u32 i)  { GUARD(m); int r = impl_link(m, d, n, i); return TAINTED(m, r); }
int mfs_unlink(mfs_t *m, u32 d, const char *n)       { GUARD(m); int r = impl_unlink(m, d, n); return TAINTED(m, r); }
int mfs_rmdir(mfs_t *m, u32 d, const char *n)        { GUARD(m); int r = impl_rmdir(m, d, n); return TAINTED(m, r); }
int mfs_rename(mfs_t *m, u32 a, const char *an, u32 b, const char *bn) { GUARD(m); int r = impl_rename(m, a, an, b, bn); return TAINTED(m, r); }
int mfs_truncate(mfs_t *m, u32 i, u64 sz)            { GUARD(m); int r = impl_truncate(m, i, sz); return TAINTED(m, r); }
int mfs_chmod(mfs_t *m, u32 i, u32 mode)             { GUARD(m); int r = impl_chmod(m, i, mode); return TAINTED(m, r); }
int mfs_chown(mfs_t *m, u32 i, u32 u, u32 g)         { GUARD(m); int r = impl_chown(m, i, u, g); return TAINTED(m, r); }
int mfs_utimes(mfs_t *m, u32 i, u64 a, u64 mt)       { GUARD(m); int r = impl_utimes(m, i, a, mt); return TAINTED(m, r); }
int mfs_snapshot(mfs_t *m, const char *n)            { GUARD(m); int r = impl_snapshot(m, n); return TAINTED(m, r); }
int mfs_snapshot_delete(mfs_t *m, const char *n)     { GUARD(m); int r = impl_snapshot_delete(m, n); return TAINTED(m, r); }
int mfs_snapshot_rollback(mfs_t *m, const char *n)   { GUARD(m); int r = impl_snapshot_rollback(m, n); return TAINTED(m, r); }

// data writes must not eat the reserve or fail halfway
// work out the worst-case block count first, shorten the write if it won't fit
// short count is returned like posix write(), no room gives ENOSPC
int mfs_write(mfs_t *m, u32 ino, u64 off, const void *buf, u32 len) {
    GUARD(m);
    if (len == 0) return impl_write(m, ino, off, buf, 0);
    inode_t n; int r = inode_load(m, ino, &n);
    if (r) return r;
    u32 per_block = n.tree.height + 2 + m->itree.height + 2 + 1;     // data + path + inode file path, generously
    u32 avail = m->nfree > m->reserve ? m->nfree - m->reserve : 0;
    u32 room_blocks = avail / per_block;
    if (room_blocks == 0) return MFS_ENOSPC;
    u64 first_blk = off >> 12, last_blk = (off + len - 1) >> 12;
    u64 spans = last_blk - first_blk + 1;
    if (spans > room_blocks) {                                        // shorten to the blocks that fit
        u64 end = ((first_blk + room_blocks) << 12);
        len = (u32)(end - off);
    }
    m->hold_reserve = true;
    r = impl_write(m, ino, off, buf, len);
    m->hold_reserve = false;
    return TAINTED(m, r);
}

int mfs_abort(mfs_t *m) {
    blk_dev_t *d = m->dev; u64 base = m->base; u32 nb = m->nblocks; u8 *bm = m->bitmap; u64 (*clk)(void) = m->clock;
    return mfs_mount(m, d, base, (u64)nb * SPB, bm, clk);
}
