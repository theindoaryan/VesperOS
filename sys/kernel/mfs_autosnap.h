// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MFS_AUTOSNAP_H
#define VESPEROS_MFS_AUTOSNAP_H
#include "../include/types.h"
#include "mfsfs.h"

// automatic MFS snapshots, configured by /boot/vesperkrnl/MFS.conf (on the MFS volume, next to the kernel's directory name on the boot partition)
//   - every `snapshot_interval_days` days            -> "auto-YYYYMMDD-HHMMSS"   (checked at boot and after every commit)
//   - after a change to the volume                   -> "chg-YYYYMMDD-HHMMSS"    (at most one per `snapshot_change_gap_minutes`)
//   - after an update (vpkg install/remove/update)   -> "upd-YYYYMMDD-HHMMSS"    (always)
// old automatic snapshots rotate out (`snapshot_keep_timer`, `snapshot_keep_change`), snapshots made by hand are never touched
// nothing happens while the clock is unset (before 2020), because the names and the interval need a real date

#define MFS_CONF_PATH "/boot/vesperkrnl/MFS.conf"

static const char mfs_snap_default_conf[] =
    "# /boot/vesperkrnl/MFS.conf: automatic snapshots of the MFS root volume\n"
    "# 'mfs autosnap' shows the state, 'mfs autosnap now' takes one, 'mfs snaps' lists them, 'mfs rollback <name>' goes back.\n"
    "# format as in /etc/agni/rc.conf: name=\"value\", booleans TRUE/FALSE, '#' starts a comment. Read at boot and after every change.\n"
    "\n"
    "snapshots_enable=\"TRUE\"             # master switch\n"
    "snapshot_interval_days=\"2\"          # a timed snapshot every N days (0 = no timed snapshots)\n"
    "snapshot_on_change=\"TRUE\"           # snapshot after files change ...\n"
    "snapshot_change_gap_minutes=\"10\"    # ... but at most one per this many minutes\n"
    "snapshot_on_update=\"TRUE\"           # snapshot after every package install / remove / update (no gap)\n"
    "snapshot_keep_timer=\"8\"             # how many timed snapshots (auto-*) to keep, 1..12\n"
    "snapshot_keep_change=\"8\"            # how many change/update snapshots (chg-*, upd-*) to keep, 1..12\n"
    "snapshot_min_free_percent=\"15\"      # when free space falls below this, the oldest automatic snapshots are deleted (never your own), 5..50\n"
    "scrub_interval_days=\"30\"            # read and verify every block's checksum this often (0 = never); 'mfs scrub' does it now\n";

typedef enum { SNAP_TIMER = 0, SNAP_CHANGE = 1, SNAP_UPDATE = 2 } snap_kind_t;

typedef struct {
    bool enabled, on_change, on_update;
    u32  interval_days, change_gap_min, keep_timer, keep_change;
    u32  min_free_pct, scrub_days;                     // space management and integrity checking, see below
} autosnap_cfg_t;

void autosnap_defaults(autosnap_cfg_t *c);
void autosnap_parse(autosnap_cfg_t *c, const char *text);     // unknown / invalid settings keep the default
// reads MFS_CONF_PATH from the volume: 0 file read, 1 no file (defaults used)
int  autosnap_load(mfs_t *m, autosnap_cfg_t *c);
// takes the snapshot of `kind` if one is due. 1 taken (name in `name`, 32 bytes, may be NULL), 0 not due, <0 error
int  autosnap_check(mfs_t *m, const autosnap_cfg_t *c, snap_kind_t kind, char *name);
// "auto-..." etc. is an automatic snapshot
bool autosnap_is_auto(const char *name);
// when the next timed snapshot is due (epoch seconds), 0 = none planned / unknown
u64  autosnap_next_due(const mfs_t *m, const autosnap_cfg_t *c);
// Space management: automatic snapshots hold on to blocks that later changes replaced, so they must not eat the disk. When the free space is
// below min_free_pct, delete the oldest automatic snapshots (auto-*, chg-*, upd-*; never hand-made ones) until it is back above, or none is left.
// Returns how many were deleted; *still_low is set when the volume is below the limit even with no automatic snapshot left.
int  autosnap_reclaim(mfs_t *m, const autosnap_cfg_t *c, bool *still_low);
// free space in percent of the volume (0..100)
u32  autosnap_free_percent(const mfs_t *m);

// Integrity: read every block reachable from the volume (live tree and snapshots) and verify its checksum (mfs_check). Result and time are logged in
// /var/log/mfs-scrub.log, the time of the last run is kept in /var/lib/mfs/last-scrub. scrub_due is true when scrub_days have passed since then;
// on the first run of a volume it only records "now" (a volume is not scrubbed the moment it is installed).
bool mfs_scrub_due(mfs_t *m, const autosnap_cfg_t *c);
int  mfs_scrub_run(mfs_t *m);          // 0 clean, MFS_ECORRUPT or another negative code when damage was found; always logs
// "YYYY-MM-DD HH:MM:SS" for an epoch time (UTC), 20 bytes
void autosnap_fmt_time(u64 t, char out[20]);
#endif
