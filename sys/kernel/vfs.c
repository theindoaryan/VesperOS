// SPDX-License-Identifier: BSD-3-Clause
#include "../include/version.h"
#include "../include/arch.h"
#include "vfs.h"

static u32 vfs_cred_uid, vfs_cred_gid;                                  // who new files belong to: the shell's current user
void vfs_set_cred(u32 uid, u32 gid) { vfs_cred_uid = uid; vfs_cred_gid = gid; }
#include "string.h"
#include "mfsfs.h"

static vfs_node_t pool[VFS_MAX_NODES];
static int pool_used = 0;
static vfs_node_t *root;
static mfs_t *g_vfs_mfs;
static bool mfs_dir(const vfs_node_t *n) { return (n->on_mfs || n->union_dir) && g_vfs_mfs; }
bool vfs_is_persistent(const vfs_node_t *n) { return mfs_dir(n); }

// backing storage for writable files, no heap so each one gets a fixed slice from this pool
#define WRITE_POOL_FILES 8
static char write_pool[WRITE_POOL_FILES][VFS_WRITE_BUF];
static int write_pool_used = 0;

vfs_node_t *vfs_dir_bin;
vfs_node_t *vfs_dir_etc;
vfs_node_t *vfs_dir_home;
vfs_node_t *vfs_dir_sbin;
vfs_node_t *vfs_dir_usrbin;
vfs_node_t *vfs_dir_usrsbin;
vfs_node_t *vfs_dir_proc;
vfs_node_t *vfs_dir_sys;

static vfs_node_t *alloc_node(vfs_node_t *parent, const char *name, vfs_type_t type) {
    if (pool_used >= VFS_MAX_NODES) return NULL;
    vfs_node_t *n = &pool[pool_used++];
    k_memset(n, 0, sizeof(*n));
    k_strcpy(n->name, name);
    n->type = type;
    n->parent = parent;
    if (parent && parent->child_count < VFS_MAX_CHILDREN) {
        parent->children[parent->child_count++] = n;
    }
    return n;
}

vfs_node_t *vfs_mkdir(vfs_node_t *parent, const char *name) {
    return alloc_node(parent, name, VFS_DIR);
}

vfs_node_t *vfs_mkfile(vfs_node_t *parent, const char *name, const char *text) {
    vfs_node_t *n = alloc_node(parent, name, VFS_FILE);
    if (n) n->text = text;
    return n;
}

vfs_node_t *vfs_mkfile_writable(vfs_node_t *parent, const char *name) {
    if (write_pool_used >= WRITE_POOL_FILES) return NULL; // pool exhausted
    vfs_node_t *n = alloc_node(parent, name, VFS_FILE);
    if (!n) return NULL;
    n->wbuf = write_pool[write_pool_used++];
    n->wcap = VFS_WRITE_BUF;
    n->wbuf[0] = 0;
    n->text = n->wbuf; // so `cat` and anything else reading ->text sees live content
    return n;
}

vfs_node_t *vfs_mkgen(vfs_node_t *parent, const char *name, int (*gen)(const struct vfs_node *n, char *buf, int cap)) {
    vfs_node_t *n = alloc_node(parent, name, VFS_FILE);
    if (n) n->gen = gen;
    return n;
}

vfs_node_t *vfs_mkprogram(vfs_node_t *parent, const char *name, void (*run)(int, char**)) {
    vfs_node_t *n = alloc_node(parent, name, VFS_PROGRAM);
    if (n) n->run = run;
    return n;
}

static vfs_node_t *mfs_node(vfs_node_t *parent, u32 ino, const char *name);

vfs_node_t *vfs_find_on_volume(vfs_node_t *dir, const char *name);
vfs_node_t *vfs_find_child(vfs_node_t *dir, const char *name) {
    if (!dir) return NULL;
    if (dir->union_dir) {                                          // built-ins win, then fall through to the volume
        for (int i = 0; i < dir->child_count; i++)
            if (k_streq(dir->children[i]->name, name)) {
                if (dir->children[i]->shadowable) { vfs_node_t *v = vfs_find_on_volume(dir, name); if (v && v->type == VFS_FILE) return v; }
                return dir->children[i];
            }
    }
    if (dir->lookup) { vfs_node_t *d = dir->lookup(dir, name); if (d) return d; }
    if (mfs_dir(dir)) {
        u32 ino;
        if (k_streq(name, ".")) return dir;
        if (k_streq(name, "..")) return dir->parent ? dir->parent : dir;
        if (mfs_lookup(g_vfs_mfs, dir->mfs_ino, name, &ino) != 0) return NULL;
        mfs_stat_t st;
        if (mfs_stat(g_vfs_mfs, ino, &st)) return NULL;
        if ((st.mode & MFS_S_IFMT) == MFS_S_IFLNK) {                    // follow symlinks to what they point at
            u32 t;
            if (mfs_resolve(g_vfs_mfs, dir->mfs_ino, name, true, &t) != 0) return NULL;
            ino = t;
        }
        return mfs_node(dir, ino, name);
    }
    for (int i = 0; i < dir->child_count; i++)
        if (k_streq(dir->children[i]->name, name)) return dir->children[i];
    return NULL;
}

// the entry of the volume's directory with this name, ignoring the kernel's built-in entries of the same name (those win in vfs_find_child).
// Used to find the real program file behind a built-in command.
vfs_node_t *vfs_find_on_volume(vfs_node_t *dir, const char *name) {
    u32 ino; mfs_stat_t st;
    if (!dir || !mfs_dir(dir)) return NULL;
    if (mfs_lookup(g_vfs_mfs, dir->mfs_ino, name, &ino) != 0 || mfs_stat(g_vfs_mfs, ino, &st)) return NULL;
    return mfs_node(dir, ino, name);
}

// used by vpkg install: re-parents a reference into dest_dir without duplicating the node
vfs_node_t *vfs_link(vfs_node_t *dest_dir, vfs_node_t *existing_node) {
    if (!dest_dir || !existing_node) return NULL;
    if (dest_dir->child_count >= VFS_MAX_CHILDREN) return NULL;
    if (vfs_find_child(dest_dir, existing_node->name)) return vfs_find_child(dest_dir, existing_node->name);
    dest_dir->children[dest_dir->child_count++] = existing_node;
    return existing_node;
}

void vfs_path(vfs_node_t *node, char *out, size_t outsz) {
    char stack[16][VFS_MAX_NAME];
    int depth = 0;
    vfs_node_t *n = node;
    while (n && n->parent && depth < 16) {
        k_strcpy(stack[depth++], n->name);
        n = n->parent;
    }
    out[0] = 0;
    if (depth == 0) { k_strcpy(out, "/"); return; }
    for (int i = depth - 1; i >= 0; i--) {
        k_strcat(out, "/");
        k_strcat(out, stack[i]);
        (void)outsz;
    }
}

vfs_node_t *vfs_root(void) { return root; }

// MFS-backed nodes

// one cached node per inode, reused when the inode shows up again
// keeps the pool bounded by distinct files touched
static vfs_node_t *mfs_node(vfs_node_t *parent, u32 ino, const char *name) {
    mfs_stat_t st;
    if (!g_vfs_mfs || mfs_stat(g_vfs_mfs, ino, &st)) return NULL;
    vfs_node_t *n = NULL;
    for (int i = 0; i < pool_used; i++)
        if (pool[i].on_mfs && pool[i].mfs_ino == ino) { n = &pool[i]; break; }
    if (!n) {
        if (pool_used >= VFS_MAX_NODES) return NULL;
        n = &pool[pool_used++];
        k_memset(n, 0, sizeof *n);
        n->on_mfs = true; n->mfs_ino = ino;
    }
    size_t l = k_strlen(name);
    if (l >= VFS_MAX_NAME) l = VFS_MAX_NAME - 1;
    k_memcpy(n->name, name, l); n->name[l] = 0;               // display name is truncated to 31 chars
    n->parent = parent;
    n->type = ((st.mode & MFS_S_IFMT) == MFS_S_IFDIR) ? VFS_DIR : VFS_FILE;
    return n;
}

// make every built-in directory under `legacy` a union with an MFS directory
static void union_attach(vfs_node_t *legacy, u32 ino) {
    for (int i = 0; i < legacy->child_count; i++) {
        vfs_node_t *c = legacy->children[i];
        if (c->type != VFS_DIR || c->on_mfs) continue;
        u32 cino;
        int r = mfs_lookup(g_vfs_mfs, ino, c->name, &cino);
        if (r == MFS_ENOENT) r = mfs_mkdir(g_vfs_mfs, ino, c->name, 0755, 0, 0, &cino);
        if (r) continue;
        c->union_dir = true; c->mfs_ino = cino;
        union_attach(c, cino);
    }
}

void vfs_mount_mfs(vfs_node_t *dir, struct mfs *m) {
    g_vfs_mfs = m;
    dir->union_dir = true; dir->on_mfs = false; dir->mfs_ino = MFS_ROOT_INO; dir->type = VFS_DIR;
    union_attach(dir, MFS_ROOT_INO);
    mfs_commit(m);
}
struct mfs *vfs_mfs(void) { return g_vfs_mfs; }

vfs_node_t *vfs_resolve(vfs_node_t *start, const char *path) {
    vfs_node_t *cur = (path[0] == '/') ? root : start;
    while (*path == '/') path++;
    while (*path) {
        char comp[VFS_MAX_NAME * 4];
        size_t n = 0;
        while (path[n] && path[n] != '/') n++;
        if (n >= sizeof comp) return NULL;
        k_memcpy(comp, path, n); comp[n] = 0;
        path += n;
        while (*path == '/') path++;
        if (k_streq(comp, ".")) continue;
        if (k_streq(comp, "..")) { if (cur->parent) cur = cur->parent; continue; }
        if (cur->type != VFS_DIR) return NULL;
        cur = vfs_find_child(cur, comp);
        if (!cur) return NULL;
    }
    return cur;
}

int vfs_readdir(vfs_node_t *dir, u32 *cookie, char *name, size_t namesz, vfs_type_t *type) {
    u32 legacy = (dir->on_mfs) ? 0 : (u32)dir->child_count;        // cookie 0..legacy-1: built-ins, after that the volume's entries
    if (*cookie < legacy) {
        vfs_node_t *c = dir->children[(*cookie)++];
        k_strcpy(name, c->name); *type = c->type;
        return 1;
    }
    u32 dyn = dir->list ? VFS_DYN_MAX : 0;                         // then the dynamic entries (process ids in /proc)
    while (*cookie < legacy + dyn) {
        u32 i = *cookie - legacy; (*cookie)++;
        if (dir->list(dir, i, name, namesz)) { *type = VFS_DIR; return 1; }
    }
    if (mfs_dir(dir)) {
        u32 mc = *cookie - legacy - dyn;
        mfs_dirent_t e;
        for (;;) {
            int r = mfs_readdir(g_vfs_mfs, dir->mfs_ino, &mc, &e);
            if (r <= 0) { *cookie = legacy + dyn + mc; return 0; }
            if (k_streq(e.name, ".") || k_streq(e.name, "..")) continue;
            bool dup = false;                                       // a built-in of the same name hides the volume's
            for (u32 i = 0; i < legacy; i++) if (k_streq(dir->children[i]->name, e.name)) dup = true;
            if (dup) continue;
            size_t l = k_strlen(e.name); if (l >= namesz) l = namesz - 1;
            k_memcpy(name, e.name, l); name[l] = 0;
            *type = e.type == 4 ? VFS_DIR : VFS_FILE;
            *cookie = legacy + dyn + mc;
            return 1;
        }
    }
    return 0;
}

static char gen_buf[VFS_GEN_MAX];                                 // the kernel is single threaded: one generated text at a time
int vfs_read(vfs_node_t *f, u64 off, void *buf, u32 len) {
    if (f->on_mfs && g_vfs_mfs) return mfs_read(g_vfs_mfs, f->mfs_ino, off, buf, len);
    if (f->gen) {
        int n = f->gen(f, gen_buf, sizeof gen_buf);
        if (n < 0) return n;
        if (off >= (u64)n) return 0;
        if (len > (u64)n - off) len = (u32)((u64)n - off);
        k_memcpy(buf, gen_buf + off, len);
        return (int)len;
    }
    if (!f->text) return 0;
    u64 sz = k_strlen(f->text);
    if (off >= sz) return 0;
    if (len > sz - off) len = (u32)(sz - off);
    k_memcpy(buf, f->text + off, len);
    return (int)len;
}
int vfs_write(vfs_node_t *f, u64 off, const void *buf, u32 len) {
    if (!f->on_mfs || !g_vfs_mfs) return -1;
    return mfs_write(g_vfs_mfs, f->mfs_ino, off, buf, len);
}
int vfs_truncate(vfs_node_t *f, u64 size) {
    if (!f->on_mfs || !g_vfs_mfs) return -1;
    return mfs_truncate(g_vfs_mfs, f->mfs_ino, size);
}
u64 vfs_size(vfs_node_t *f) {
    if (f->on_mfs && g_vfs_mfs) { mfs_stat_t st; return mfs_stat(g_vfs_mfs, f->mfs_ino, &st) ? 0 : st.size; }
    if (f->gen) { int n = f->gen(f, gen_buf, sizeof gen_buf); return n < 0 ? 0 : (u64)n; }
    return f->text ? k_strlen(f->text) : 0;
}

int vfs_create(vfs_node_t *dir, const char *name, vfs_node_t **out) {
    if (!mfs_dir(dir)) return -30;                          // EROFS: directories outside the volume are fixed
    if (dir->union_dir) { for (int i = 0; i < dir->child_count; i++) if (k_streq(dir->children[i]->name, name)) return MFS_EEXIST; }
    u32 ino; int r = mfs_create(g_vfs_mfs, dir->mfs_ino, name, 0644, vfs_cred_uid, vfs_cred_gid, &ino);
    if (r) return r;
    if (out) *out = mfs_node(dir, ino, name);
    return 0;
}
int vfs_mkdir_on_mfs(vfs_node_t *dir, const char *name, vfs_node_t **out) {
    if (!mfs_dir(dir)) return -30;
    if (dir->union_dir) { for (int i = 0; i < dir->child_count; i++) if (k_streq(dir->children[i]->name, name)) return MFS_EEXIST; }
    u32 ino; int r = mfs_mkdir(g_vfs_mfs, dir->mfs_ino, name, 0755, vfs_cred_uid, vfs_cred_gid, &ino);
    if (r) return r;
    if (out) *out = mfs_node(dir, ino, name);
    return 0;
}
int vfs_remove(vfs_node_t *dir, const char *name) {
    if (!mfs_dir(dir)) return -30;
    if (dir->union_dir)                                            // a built-in entry (or the volume directory behind a built-in directory) is not removable
        for (int i = 0; i < dir->child_count; i++) if (k_streq(dir->children[i]->name, name)) return -30;
    u32 ino; int r = mfs_lookup(g_vfs_mfs, dir->mfs_ino, name, &ino);
    if (r) return r;
    mfs_stat_t st; if ((r = mfs_stat(g_vfs_mfs, ino, &st))) return r;
    r = ((st.mode & MFS_S_IFMT) == MFS_S_IFDIR) ? mfs_rmdir(g_vfs_mfs, dir->mfs_ino, name) : mfs_unlink(g_vfs_mfs, dir->mfs_ino, name);
    if (r == 0) {                                            // drop the cached node so a stale pointer cannot resurrect it
        for (int i = 0; i < pool_used; i++) if (pool[i].on_mfs && pool[i].mfs_ino == ino && st.nlink <= 1) { pool[i].mfs_ino = 0; pool[i].on_mfs = false; pool[i].name[0] = 0; }
    }
    return r;
}
int vfs_rename(vfs_node_t *od, const char *on, vfs_node_t *nd, const char *nn) {
    if (!mfs_dir(od) || !mfs_dir(nd)) return -18;   // EXDEV: across the legacy/MFS boundary
    return mfs_rename(g_vfs_mfs, od->mfs_ino, on, nd->mfs_ino, nn);
}
int vfs_symlink_on_mfs(vfs_node_t *dir, const char *name, const char *target) {
    if (!mfs_dir(dir)) return -30;
    return mfs_symlink(g_vfs_mfs, dir->mfs_ino, name, target, 0, 0, NULL);
}
static void (*g_sync_hook)(struct mfs *m, bool changed);
void vfs_set_sync_hook(void (*hook)(struct mfs *m, bool changed)) { g_sync_hook = hook; }
int vfs_sync(void) {
    if (!g_vfs_mfs) return 0;
    bool changed = g_vfs_mfs->dirty;                              // was there anything to commit?
    int r = mfs_commit(g_vfs_mfs);
    if (r == 0 && g_sync_hook) g_sync_hook(g_vfs_mfs, changed);   // automatic snapshots look at every commit (storage_mount.c)
    return r;
}
int vfs_stat(vfs_node_t *n, u32 *mode, u32 *uid, u32 *gid, u32 *nlink, u64 *size, u64 *mtime) {
    if (mfs_dir(n)) {
        mfs_stat_t st; int r = mfs_stat(g_vfs_mfs, n->mfs_ino, &st);
        if (r) return r;
        *mode = st.mode; *uid = st.uid; *gid = st.gid; *nlink = st.nlink; *size = st.size; *mtime = st.mtime;
        return 0;
    }
    *mode = (n->type == VFS_DIR ? MFS_S_IFDIR | 0555 : n->type == VFS_PROGRAM ? MFS_S_IFREG | 0555 : MFS_S_IFREG | 0444); *uid = *gid = 0; *nlink = 1; *size = vfs_size(n); *mtime = 0;
    return 0;
}

void vfs_init(void) {
    pool_used = 0;
    root = alloc_node(NULL, "/", VFS_DIR);
    // the built-in part of the tree: directories that hold commands built into the kernel, /proc and /sys. Each becomes a union
    // with the same directory of the MFS volume when it is mounted (vfs_mount_mfs), so a file on the volume shows up next to them.
    vfs_dir_bin  = vfs_mkdir(root, "bin");
    vfs_dir_sbin = vfs_mkdir(root, "sbin");
    vfs_dir_etc  = vfs_mkdir(root, "etc");
    vfs_dir_home = vfs_mkdir(root, "home");
    vfs_dir_proc = vfs_mkdir(root, "proc");
    vfs_dir_sys  = vfs_mkdir(root, "sys");
    vfs_node_t *usr = vfs_mkdir(root, "usr");
    vfs_dir_usrbin  = vfs_mkdir(usr, "bin");
    vfs_dir_usrsbin = vfs_mkdir(usr, "sbin");

    vfs_mkfile(vfs_dir_etc, "version",
        VESPER_OS_FULLNAME "\nKernel: " VESPER_KERNEL_TAG " (codename \"" VESPER_CODENAME "\")\nArch: " VESPER_ARCH "\nBoot: VesperBoot (multiboot2, BIOS+UEFI)\nLicense: BSD 3-Clause\n");
    vfs_mkfile(vfs_dir_etc, "motd",
        "Welcome to " VESPER_OS_FULLNAME ". Type 'help' to get started.\n");
}
