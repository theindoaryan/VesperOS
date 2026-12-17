// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_TIMEZONES_H
#define VESPEROS_TIMEZONES_H
#include "../include/types.h"

// Time zones for the installer and for `date`: the America/ and Europe/ names of the IANA database (major and small places),
// each with its standard offset and one of a few daylight-saving rules. This is NOT the whole tz database: no history before
// 2007, and zones whose rules do not fit one of the classes below are listed with the nearest one (see the comment per class).
// The data is plain tables, so it is built into host tests too.

typedef enum {
    TZR_NONE,        // no daylight saving time
    TZR_US,          // 2nd Sunday of March 02:00 local -> 1st Sunday of November 02:00 local (US, Canada, Bahamas, Haiti, ...)
    TZR_EU,          // last Sunday of March 01:00 UTC -> last Sunday of October 01:00 UTC (EU, UK, Greenland's Nuuk)
    TZR_CUBA,        // 2nd Sunday of March 00:00 -> 1st Sunday of November 01:00 local
    TZR_CHILE,       // 1st Sunday from Sep 2, 04:00 UTC -> 1st Sunday from Apr 2, 03:00 UTC (southern hemisphere)
    TZR_MOLDOVA      // last Sunday of March -> last Sunday of October, both at 00:00 UTC
} tz_rule_t;

typedef struct { const char *name; s16 std_min; u8 rule; } tz_zone_t;      // std_min: minutes east of UTC, standard time

int               tz_count(void);
const tz_zone_t  *tz_at(int i);
const tz_zone_t  *tz_find(const char *name);                    // exact, case-sensitive Olson name, e.g. "America/Port_of_Spain"; NULL if unknown
// minutes east of UTC at the UTC instant `utc` (seconds since 1970); *dst = 1 while daylight saving time is in effect
int               tz_offset(const tz_zone_t *z, u64 utc, int *dst);
// "UTC+01:00" / "UTC-04:30" for an offset in minutes, 10 bytes
void              tz_fmt_offset(int minutes, char out[10]);
// civil date and time of an epoch second count: Howard Hinnant's algorithm, no division of 64-bit by non-constants
void              tz_civil(u64 t, int *year, int *mon, int *day, int *hour, int *min, int *sec, int *wday);

#define TZ_FILE "/etc/timezone"
#endif
