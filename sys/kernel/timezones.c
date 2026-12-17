// SPDX-License-Identifier: BSD-3-Clause
#include "timezones.h"
#include "string.h"

// zones are listed by region, the picker and `tzlist` show them in this order
static const tz_zone_t zones[] = {
    { "America/New_York", -300, TZR_US },
    { "America/Chicago", -360, TZR_US },
    { "America/Denver", -420, TZR_US },
    { "America/Los_Angeles", -480, TZR_US },
    { "America/Phoenix", -420, TZR_NONE },
    { "America/Anchorage", -540, TZR_US },
    { "America/Adak", -600, TZR_US },
    { "America/Detroit", -300, TZR_US },
    { "America/Boise", -420, TZR_US },
    { "America/Juneau", -540, TZR_US },
    { "America/Sitka", -540, TZR_US },
    { "America/Nome", -540, TZR_US },
    { "America/Yakutat", -540, TZR_US },
    { "America/Metlakatla", -540, TZR_US },
    { "America/Menominee", -360, TZR_US },
    { "America/Indiana/Indianapolis", -300, TZR_US },
    { "America/Indiana/Knox", -360, TZR_US },
    { "America/Indiana/Tell_City", -360, TZR_US },
    { "America/Indiana/Vincennes", -300, TZR_US },
    { "America/Indiana/Petersburg", -300, TZR_US },
    { "America/Indiana/Winamac", -300, TZR_US },
    { "America/Indiana/Marengo", -300, TZR_US },
    { "America/Indiana/Vevay", -300, TZR_US },
    { "America/Kentucky/Louisville", -300, TZR_US },
    { "America/Kentucky/Monticello", -300, TZR_US },
    { "America/North_Dakota/Center", -360, TZR_US },
    { "America/North_Dakota/New_Salem", -360, TZR_US },
    { "America/North_Dakota/Beulah", -360, TZR_US },
    { "America/Toronto", -300, TZR_US },
    { "America/Vancouver", -480, TZR_US },
    { "America/Edmonton", -420, TZR_US },
    { "America/Winnipeg", -360, TZR_US },
    { "America/Halifax", -240, TZR_US },
    { "America/St_Johns", -210, TZR_US },
    { "America/Regina", -360, TZR_NONE },
    { "America/Whitehorse", -420, TZR_NONE },
    { "America/Dawson", -420, TZR_NONE },
    { "America/Iqaluit", -300, TZR_US },
    { "America/Moncton", -240, TZR_US },
    { "America/Glace_Bay", -240, TZR_US },
    { "America/Goose_Bay", -240, TZR_US },
    { "America/Cambridge_Bay", -420, TZR_US },
    { "America/Rankin_Inlet", -360, TZR_US },
    { "America/Resolute", -360, TZR_US },
    { "America/Inuvik", -420, TZR_US },
    { "America/Atikokan", -300, TZR_NONE },
    { "America/Dawson_Creek", -420, TZR_NONE },
    { "America/Fort_Nelson", -420, TZR_NONE },
    { "America/Creston", -420, TZR_NONE },
    { "America/Swift_Current", -360, TZR_NONE },
    { "America/Mexico_City", -360, TZR_NONE },
    { "America/Cancun", -300, TZR_NONE },
    { "America/Merida", -360, TZR_NONE },
    { "America/Monterrey", -360, TZR_NONE },
    { "America/Chihuahua", -360, TZR_NONE },
    { "America/Ciudad_Juarez", -420, TZR_US },
    { "America/Mazatlan", -420, TZR_NONE },
    { "America/Hermosillo", -420, TZR_NONE },
    { "America/Tijuana", -480, TZR_US },
    { "America/Matamoros", -360, TZR_US },
    { "America/Ojinaga", -360, TZR_US },
    { "America/Bahia_Banderas", -360, TZR_NONE },
    { "America/Guatemala", -360, TZR_NONE },
    { "America/Belize", -360, TZR_NONE },
    { "America/El_Salvador", -360, TZR_NONE },
    { "America/Tegucigalpa", -360, TZR_NONE },
    { "America/Managua", -360, TZR_NONE },
    { "America/Costa_Rica", -360, TZR_NONE },
    { "America/Panama", -300, TZR_NONE },
    { "America/Havana", -300, TZR_CUBA },
    { "America/Jamaica", -300, TZR_NONE },
    { "America/Port-au-Prince", -300, TZR_US },
    { "America/Santo_Domingo", -240, TZR_NONE },
    { "America/Puerto_Rico", -240, TZR_NONE },
    { "America/Port_of_Spain", -240, TZR_NONE },
    { "America/Barbados", -240, TZR_NONE },
    { "America/Martinique", -240, TZR_NONE },
    { "America/Guadeloupe", -240, TZR_NONE },
    { "America/Curacao", -240, TZR_NONE },
    { "America/Aruba", -240, TZR_NONE },
    { "America/Nassau", -300, TZR_US },
    { "America/Grand_Turk", -300, TZR_US },
    { "America/Cayman", -300, TZR_NONE },
    { "America/St_Lucia", -240, TZR_NONE },
    { "America/St_Vincent", -240, TZR_NONE },
    { "America/Grenada", -240, TZR_NONE },
    { "America/Antigua", -240, TZR_NONE },
    { "America/Dominica", -240, TZR_NONE },
    { "America/St_Kitts", -240, TZR_NONE },
    { "America/Montserrat", -240, TZR_NONE },
    { "America/Anguilla", -240, TZR_NONE },
    { "America/Tortola", -240, TZR_NONE },
    { "America/St_Thomas", -240, TZR_NONE },
    { "America/Marigot", -240, TZR_NONE },
    { "America/St_Barthelemy", -240, TZR_NONE },
    { "America/Lower_Princes", -240, TZR_NONE },
    { "America/Kralendijk", -240, TZR_NONE },
    { "America/Sao_Paulo", -180, TZR_NONE },
    { "America/Argentina/Buenos_Aires", -180, TZR_NONE },
    { "America/Argentina/Cordoba", -180, TZR_NONE },
    { "America/Argentina/Mendoza", -180, TZR_NONE },
    { "America/Argentina/Salta", -180, TZR_NONE },
    { "America/Argentina/Ushuaia", -180, TZR_NONE },
    { "America/Bogota", -300, TZR_NONE },
    { "America/Lima", -300, TZR_NONE },
    { "America/Caracas", -240, TZR_NONE },
    { "America/Santiago", -240, TZR_CHILE },
    { "America/Punta_Arenas", -180, TZR_NONE },
    { "America/La_Paz", -240, TZR_NONE },
    { "America/Guayaquil", -300, TZR_NONE },
    { "America/Montevideo", -180, TZR_NONE },
    { "America/Asuncion", -180, TZR_NONE },
    { "America/Guyana", -240, TZR_NONE },
    { "America/Paramaribo", -180, TZR_NONE },
    { "America/Cayenne", -180, TZR_NONE },
    { "America/Manaus", -240, TZR_NONE },
    { "America/Belem", -180, TZR_NONE },
    { "America/Fortaleza", -180, TZR_NONE },
    { "America/Recife", -180, TZR_NONE },
    { "America/Bahia", -180, TZR_NONE },
    { "America/Maceio", -180, TZR_NONE },
    { "America/Araguaina", -180, TZR_NONE },
    { "America/Santarem", -180, TZR_NONE },
    { "America/Cuiaba", -240, TZR_NONE },
    { "America/Campo_Grande", -240, TZR_NONE },
    { "America/Porto_Velho", -240, TZR_NONE },
    { "America/Boa_Vista", -240, TZR_NONE },
    { "America/Rio_Branco", -300, TZR_NONE },
    { "America/Eirunepe", -300, TZR_NONE },
    { "America/Noronha", -120, TZR_NONE },
    { "America/Nuuk", -120, TZR_EU },
    { "America/Thule", -240, TZR_US },
    { "America/Scoresbysund", -120, TZR_EU },
    { "America/Danmarkshavn", 0, TZR_NONE },
    { "America/Miquelon", -180, TZR_US },
    { "Europe/London", 0, TZR_EU },
    { "Europe/Dublin", 0, TZR_EU },
    { "Europe/Lisbon", 0, TZR_EU },
    { "Europe/Isle_of_Man", 0, TZR_EU },
    { "Europe/Jersey", 0, TZR_EU },
    { "Europe/Guernsey", 0, TZR_EU },
    { "Europe/Paris", 60, TZR_EU },
    { "Europe/Berlin", 60, TZR_EU },
    { "Europe/Madrid", 60, TZR_EU },
    { "Europe/Rome", 60, TZR_EU },
    { "Europe/Amsterdam", 60, TZR_EU },
    { "Europe/Brussels", 60, TZR_EU },
    { "Europe/Vienna", 60, TZR_EU },
    { "Europe/Zurich", 60, TZR_EU },
    { "Europe/Stockholm", 60, TZR_EU },
    { "Europe/Oslo", 60, TZR_EU },
    { "Europe/Copenhagen", 60, TZR_EU },
    { "Europe/Prague", 60, TZR_EU },
    { "Europe/Warsaw", 60, TZR_EU },
    { "Europe/Budapest", 60, TZR_EU },
    { "Europe/Belgrade", 60, TZR_EU },
    { "Europe/Zagreb", 60, TZR_EU },
    { "Europe/Ljubljana", 60, TZR_EU },
    { "Europe/Sarajevo", 60, TZR_EU },
    { "Europe/Skopje", 60, TZR_EU },
    { "Europe/Podgorica", 60, TZR_EU },
    { "Europe/Tirane", 60, TZR_EU },
    { "Europe/Bratislava", 60, TZR_EU },
    { "Europe/Luxembourg", 60, TZR_EU },
    { "Europe/Monaco", 60, TZR_EU },
    { "Europe/Malta", 60, TZR_EU },
    { "Europe/Andorra", 60, TZR_EU },
    { "Europe/Vaduz", 60, TZR_EU },
    { "Europe/San_Marino", 60, TZR_EU },
    { "Europe/Vatican", 60, TZR_EU },
    { "Europe/Gibraltar", 60, TZR_EU },
    { "Europe/Busingen", 60, TZR_EU },
    { "Europe/Helsinki", 120, TZR_EU },
    { "Europe/Tallinn", 120, TZR_EU },
    { "Europe/Riga", 120, TZR_EU },
    { "Europe/Vilnius", 120, TZR_EU },
    { "Europe/Kyiv", 120, TZR_EU },
    { "Europe/Bucharest", 120, TZR_EU },
    { "Europe/Sofia", 120, TZR_EU },
    { "Europe/Athens", 120, TZR_EU },
    { "Europe/Nicosia", 120, TZR_EU },
    { "Europe/Mariehamn", 120, TZR_EU },
    { "Europe/Chisinau", 120, TZR_MOLDOVA },
    { "Europe/Kaliningrad", 120, TZR_NONE },
    { "Europe/Istanbul", 180, TZR_NONE },
    { "Europe/Moscow", 180, TZR_NONE },
    { "Europe/Minsk", 180, TZR_NONE },
    { "Europe/Simferopol", 180, TZR_NONE },
    { "Europe/Kirov", 180, TZR_NONE },
    { "Europe/Volgograd", 180, TZR_NONE },
    { "Europe/Samara", 240, TZR_NONE },
    { "Europe/Saratov", 240, TZR_NONE },
    { "Europe/Ulyanovsk", 240, TZR_NONE },
    { "Europe/Astrakhan", 240, TZR_NONE }
};
#define NZONES ((int)(sizeof zones / sizeof zones[0]))

int tz_count(void) { return NZONES; }
const tz_zone_t *tz_at(int i) { return (i >= 0 && i < NZONES) ? &zones[i] : NULL; }
const tz_zone_t *tz_find(const char *name) {
    for (int i = 0; i < NZONES; i++) if (k_streq(zones[i].name, name)) return &zones[i];
    return NULL;
}

// ---- calendar arithmetic (days since 1970-01-01)

static s64 days_from_civil(s64 y, int m, int d) {
    y -= m <= 2;
    s64 era = (y >= 0 ? y : y - 399) / 400;
    s64 yoe = y - era * 400;
    s64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    s64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static int weekday(s64 days) { s64 w = (days + 4) % 7; return (int)(w < 0 ? w + 7 : w); }      // 0 = Sunday

void tz_civil(u64 t, int *year, int *mon, int *day, int *hour, int *min, int *sec, int *wday) {
    s64 z = (s64)(t / 86400u) + 719468;
    u32 sod = (u32)(t % 86400u);
    s64 era = z / 146097;
    s64 doe = z - era * 146097;
    s64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    s64 y = yoe + era * 400;
    s64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    s64 mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2) y++;
    if (year) *year = (int)y;
    if (mon) *mon = m;
    if (day) *day = d;
    if (hour) *hour = (int)(sod / 3600);
    if (min) *min = (int)(sod % 3600 / 60);
    if (sec) *sec = (int)(sod % 60);
    if (wday) *wday = weekday((s64)(t / 86400u));
}

static int days_in_month(int y, int m) {
    static const u8 dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[m - 1];
}
// day of the month of the n-th Sunday (n = 1..4), of the last Sunday (n = 0), or of the first Sunday on or after day `from` (n = -1)
static int sunday(int y, int m, int n, int from) {
    if (n == 0) { int ld = days_in_month(y, m); return ld - weekday(days_from_civil(y, m, ld)); }
    int base = n > 0 ? 1 : from;
    int d = base + (7 - weekday(days_from_civil(y, m, base))) % 7;
    return n > 0 ? d + 7 * (n - 1) : d;
}
static s64 at(int y, int m, int d, int hh) { return days_from_civil(y, m, d) * 86400 + hh * 3600; }

// [start, end) of daylight saving time in UTC seconds, for the year `y`; returns false when the rule has none
static bool dst_window(const tz_zone_t *z, int y, s64 *start, s64 *end) {
    s64 std = (s64)z->std_min * 60;
    switch (z->rule) {
    case TZR_US:    *start = at(y, 3, sunday(y, 3, 2, 0), 2) - std;          *end = at(y, 11, sunday(y, 11, 1, 0), 2) - (std + 3600); return true;
    case TZR_EU:    *start = at(y, 3, sunday(y, 3, 0, 0), 1);                *end = at(y, 10, sunday(y, 10, 0, 0), 1);                return true;
    case TZR_CUBA:  *start = at(y, 3, sunday(y, 3, 2, 0), 0) - std;          *end = at(y, 11, sunday(y, 11, 1, 0), 1) - (std + 3600); return true;
    case TZR_CHILE: *start = at(y, 9, sunday(y, 9, -1, 2), 4);               *end = at(y, 4, sunday(y, 4, -1, 2), 3);                 return true;
    case TZR_MOLDOVA: *start = at(y, 3, sunday(y, 3, 0, 0), 0);              *end = at(y, 10, sunday(y, 10, 0, 0), 0);                return true;
    default: return false;
    }
}

int tz_offset(const tz_zone_t *z, u64 utc, int *dst) {
    int d = 0, y;
    if (!z) { if (dst) *dst = 0; return 0; }
    tz_civil(utc, &y, NULL, NULL, NULL, NULL, NULL, NULL);
    s64 s, e;
    if (y >= 2007 && dst_window(z, y, &s, &e)) {
        s64 t = (s64)utc;
        d = (z->rule == TZR_CHILE) ? (t >= s || t < e) : (t >= s && t < e);          // Chile's summer spans the new year
    }
    if (dst) *dst = d;
    return z->std_min + (d ? 60 : 0);
}

void tz_fmt_offset(int minutes, char out[10]) {
    int a = minutes < 0 ? -minutes : minutes;
    out[0] = 'U'; out[1] = 'T'; out[2] = 'C'; out[3] = minutes < 0 ? '-' : '+';
    out[4] = (char)('0' + a / 600); out[5] = (char)('0' + a / 60 % 10); out[6] = ':';
    out[7] = (char)('0' + a % 60 / 10); out[8] = (char)('0' + a % 10); out[9] = 0;
}
