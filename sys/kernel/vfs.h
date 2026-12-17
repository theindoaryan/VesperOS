// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_VFS_H
#define VESPEROS_VFS_H
#include "../include/types.h"

#define VFS_MAX_NAME     32
#define VFS_MAX_CHILDREN 24
#define VFS_MAX_NODES    768
#define VFS_DYN_MAX       64     // dynamic directory entries a `list` callback may produce
#define VFS_GEN_MAX       4096   // largest text a generated file can have
#define VFS_WRITE_BUF     2048   // capacity of an editable file created via vfs_mkfile_writable

typedef enum { VFS_DIR, VFS_FILE, VFS_PROGRAM } vfs_type_t;

typedef struct vfs_node {
    char name[VFS_MAX_NAME];
    vfs_type_t type;
    struct vfs_node *parent;
    struct vfs_node *children[VFS_MAX_CHILDREN];
    int child_count;
    const char *text;        // for VFS_FILE: static content to `cat`
    char *wbuf;               // for a writable VFS_FILE created via vfs_mkfile_writable
    size_t wcap;              // capacity of wbuf
    void (*run)(int argc, char **argv); // for VFS_PROGRAM
    u32  mfs_ino;            // on_mfs: inode number in the mounted MFS volume
    bool on_mfs;             // node lives entirely on the MFS volume
    // virtual files and directories (procfs, sysfs): the content is made when it is read, nothing is stored
    int  (*gen)(const struct vfs_node *n, char *buf, int cap);              // VFS_FILE: writes the current text into buf, returns its length
    struct vfs_node *(*lookup)(struct vfs_node *dir, const char *name);     // VFS_DIR: a child that is not in children[] (e.g. /proc/<pid>), or NULL
    int  (*list)(struct vfs_node *dir, u32 idx, char *name, size_t namesz); // VFS_DIR: the idx-th dynamic entry (0..VFS_DYN_MAX-1), 1 = valid, 0 = none at this index
    bool shadowable;                                                          // a built-in placeholder: a file of the same name on the volume wins
    long ctx;                                                                // free for the backend (procfs keeps the process id here)
    bool union_dir;          // a built-in (RAM) directory that is merged with the MFS directory mfs_ino: built-ins first, then the volume
} vfs_node_t;

void vfs_init(void);
vfs_node_t *vfs_root(void);
vfs_node_t *vfs_mkdir(vfs_node_t *parent, const char *name);
vfs_node_t *vfs_mkfile(vfs_node_t *parent, const char *name, const char *text);
// file with its own fixed writable buffer (VFS_WRITE_BUF bytes) from a static pool, used by se
vfs_node_t *vfs_mkfile_writable(vfs_node_t *parent, const char *name);
vfs_node_t *vfs_mkgen(vfs_node_t *parent, const char *name, int (*gen)(const struct vfs_node *n, char *buf, int cap));
vfs_node_t *vfs_mkprogram(vfs_node_t *parent, const char *name, void (*run)(int, char**));
vfs_node_t *vfs_find_child(vfs_node_t *dir, const char *name);
// the volume's own entry behind a built-in one of the same name (NULL if the volume has none)
vfs_node_t *vfs_find_on_volume(vfs_node_t *dir, const char *name);
vfs_node_t *vfs_link(vfs_node_t *dest_dir, vfs_node_t *existing_node); // installs a reference, not a copy
void vfs_path(vfs_node_t *node, char *out, size_t outsz);

// MFS mount: a directory node can be the root of an MFS volume
// everything below it lives in the copy-on-write fs, no limits except the volume's
// helpers work on both kinds of node
struct mfs;
// mount the volume at dir (the root "/")
// built-in ram dirs become union dirs merged with the volume's, so built-ins stay visible and writes go to the volume
void        vfs_mount_mfs(vfs_node_t *dir, struct mfs *m);
bool        vfs_is_persistent(const vfs_node_t *n);   // creations here are stored on the MFS volume
struct mfs *vfs_mfs(void);

// "a/b/../c", "/usr/x", "." ... relative to `start`
vfs_node_t *vfs_resolve(vfs_node_t *start, const char *path);
// cookie starts at 0, returns 1 and fills name/type per entry, 0 at the end
int         vfs_readdir(vfs_node_t *dir, u32 *cookie, char *name, size_t namesz, vfs_type_t *type);
// file content: legacy files read from ->text, MFS files from disk
int         vfs_read(vfs_node_t *f, u64 off, void *buf, u32 len);
int         vfs_write(vfs_node_t *f, u64 off, const void *buf, u32 len);       // MFS files only
int         vfs_truncate(vfs_node_t *f, u64 size);
u64         vfs_size(vfs_node_t *f);
// namespace changes (MFS dirs only), return 0 or a negative errno
int         vfs_create(vfs_node_t *dir, const char *name, vfs_node_t **out);
int         vfs_mkdir_on_mfs(vfs_node_t *dir, const char *name, vfs_node_t **out);
int         vfs_remove(vfs_node_t *dir, const char *name);                      // file or empty directory
int         vfs_rename(vfs_node_t *odir, const char *oname, vfs_node_t *ndir, const char *nname);
int         vfs_symlink_on_mfs(vfs_node_t *dir, const char *name, const char *target);
void        vfs_set_cred(u32 uid, u32 gid);                                         // owner of files and directories created from now on
void        vfs_set_sync_hook(void (*hook)(struct mfs *m, bool changed));       // called after every vfs_sync() commit
int         vfs_sync(void);                                                     // commit the MFS volume
int         vfs_stat(vfs_node_t *n, u32 *mode, u32 *uid, u32 *gid, u32 *nlink, u64 *size, u64 *mtime);

// well-known directories, valid after vfs_init()
extern vfs_node_t *vfs_dir_bin;
extern vfs_node_t *vfs_dir_etc;
extern vfs_node_t *vfs_dir_home;
extern vfs_node_t *vfs_dir_sbin;
extern vfs_node_t *vfs_dir_usrbin;
extern vfs_node_t *vfs_dir_usrsbin;
extern vfs_node_t *vfs_dir_proc;
extern vfs_node_t *vfs_dir_sys;

#endif
