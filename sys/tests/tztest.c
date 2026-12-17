// SPDX-License-Identifier: BSD-3-Clause
// host test of kernel/timezones.c: offsets and DST switch instants checked against dates worked out by hand from the rules
#include <stdio.h>
#include <string.h>
#include "../kernel/timezones.h"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static unsigned long long ep(int y, int m, int d, int hh, int mm) {          // UTC civil time -> epoch seconds (independent: uses libc-free formula)
    long long yy = y - (m <= 2), era = (yy >= 0 ? yy : yy - 399) / 400, yoe = yy - era * 400;
    long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (unsigned long long)((era * 146097 + doe - 719468) * 86400 + hh * 3600 + mm * 60);
}
static int off(const char *z, unsigned long long t, int *dst) { const tz_zone_t *p = tz_find(z); if (!p) { fails++; printf("no zone %s\n", z); return 9999; } return tz_offset(p, t, dst); }

int main(void) {
    int d;
    CHECK(tz_count() > 150);
    for (int i = 0; i < tz_count(); i++) {                                       // names: unique, America/ or Europe/, offsets sane
        const tz_zone_t *a = tz_at(i);
        CHECK(!strncmp(a->name, "America/", 8) || !strncmp(a->name, "Europe/", 7));
        CHECK(a->std_min >= -720 && a->std_min <= 840);
        for (int j = i + 1; j < tz_count(); j++) if (!strcmp(a->name, tz_at(j)->name)) { CHECK(0); }
    }
    CHECK(tz_find("Africa/Cairo") == NULL && tz_find("america/new_york") == NULL);
    // civil date round trip, including a leap day and the epoch
    { int y, m, dd, h, mi, s, w; tz_civil(0, &y, &m, &dd, &h, &mi, &s, &w); CHECK(y == 1970 && m == 1 && dd == 1 && w == 4);
      tz_civil(ep(2024, 2, 29, 13, 45) + 7, &y, &m, &dd, &h, &mi, &s, &w); CHECK(y == 2024 && m == 2 && dd == 29 && h == 13 && mi == 45 && s == 7 && w == 4);
      tz_civil(ep(2026, 11, 16, 0, 0), &y, &m, &dd, &h, &mi, &s, &w); CHECK(y == 2026 && m == 11 && dd == 16 && w == 1); }   // Monday, today in this project's calendar
    // US: 2026 DST starts Sun 8 March 02:00 EST (= 07:00 UTC), ends Sun 1 Nov 02:00 EDT (= 06:00 UTC)
    CHECK(off("America/New_York", ep(2026, 3, 8, 6, 59), &d) == -300 && !d);
    CHECK(off("America/New_York", ep(2026, 3, 8, 7, 0), &d) == -240 && d);
    CHECK(off("America/New_York", ep(2026, 11, 1, 5, 59), &d) == -240 && d);
    CHECK(off("America/New_York", ep(2026, 11, 1, 6, 0), &d) == -300 && !d);
    CHECK(off("America/Los_Angeles", ep(2026, 7, 1, 12, 0), &d) == -420 && d);
    CHECK(off("America/Phoenix", ep(2026, 7, 1, 12, 0), &d) == -420 && !d);       // Arizona has no DST
    CHECK(off("America/St_Johns", ep(2026, 1, 15, 12, 0), &d) == -210 && !d);
    CHECK(off("America/St_Johns", ep(2026, 7, 15, 12, 0), &d) == -150 && d);
    // EU: 2026 last Sundays are 29 March and 25 October, both 01:00 UTC
    CHECK(off("Europe/Berlin", ep(2026, 3, 29, 0, 59), &d) == 60 && !d);
    CHECK(off("Europe/Berlin", ep(2026, 3, 29, 1, 0), &d) == 120 && d);
    CHECK(off("Europe/Berlin", ep(2026, 10, 25, 0, 59), &d) == 120 && d);
    CHECK(off("Europe/Berlin", ep(2026, 10, 25, 1, 0), &d) == 60 && !d);
    CHECK(off("Europe/London", ep(2026, 7, 1, 0, 0), &d) == 60 && d);
    CHECK(off("Europe/London", ep(2026, 12, 1, 0, 0), &d) == 0 && !d);
    CHECK(off("Europe/Athens", ep(2026, 7, 1, 0, 0), &d) == 180 && d);
    CHECK(off("Europe/Moscow", ep(2026, 7, 1, 0, 0), &d) == 180 && !d);
    CHECK(off("Europe/Istanbul", ep(2026, 1, 1, 0, 0), &d) == 180 && !d);
    // Trinidad (Port of Spain) is UTC-4 all year
    CHECK(off("America/Port_of_Spain", ep(2026, 1, 1, 0, 0), &d) == -240 && !d && off("America/Port_of_Spain", ep(2026, 7, 1, 0, 0), &d) == -240 && !d);
    // southern hemisphere and special rules
    CHECK(off("America/Santiago", ep(2026, 1, 15, 12, 0), &d) == -180 && d);      // summer, across the new year
    CHECK(off("America/Santiago", ep(2026, 7, 15, 12, 0), &d) == -240 && !d);
    CHECK(off("America/Sao_Paulo", ep(2026, 1, 15, 12, 0), &d) == -180 && !d);    // Brazil abolished DST in 2019
    CHECK(off("America/Havana", ep(2026, 7, 15, 12, 0), &d) == -240 && d);
    CHECK(off("America/Havana", ep(2026, 1, 15, 12, 0), &d) == -300 && !d);
    CHECK(off("Europe/Chisinau", ep(2026, 7, 15, 12, 0), &d) == 180 && d);
    CHECK(off("America/Mexico_City", ep(2026, 7, 15, 12, 0), &d) == -360 && !d);  // no DST since 2022
    CHECK(off("America/Tijuana", ep(2026, 7, 15, 12, 0), &d) == -420 && d);       // the border follows the US
    // offset text
    { char b[10]; tz_fmt_offset(-210, b); CHECK(!strcmp(b, "UTC-03:30")); tz_fmt_offset(120, b); CHECK(!strcmp(b, "UTC+02:00")); tz_fmt_offset(0, b); CHECK(!strcmp(b, "UTC+00:00")); }
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
