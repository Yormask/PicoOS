// The date and time. The Pico has no battery clock, so it gets the time over Wi-Fi
// after every start (see wifi.c), or from 'date set'.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os.h"
#include "zones.h"

#define SAVED "/zone.cfg"
#define DAY 86400

static bool known;
static int64_t started;         // the time (UTC, in us since 1970) when hal_now_us() was 0
static int zone = -1;           // index in ZONES, -1 = none chosen: UTC

bool clock_is_set(void) { return known; }

void clock_set(uint32_t seconds, uint32_t us) {
    started = (int64_t)seconds * 1000000 + us - (int64_t)hal_now_us();
    known = true;
}

void clock_get(uint32_t *seconds, uint32_t *us) {
    int64_t now = started + (int64_t)hal_now_us();
    *seconds = (uint32_t)(now / 1000000);
    *us = (uint32_t)(now % 1000000);
}

// ---------------------------------------------------------------- calendar

typedef struct { int year, month, day; } date_t;

// Days since 1 January 1970. Counts years from March, so 29 February comes last.
static int64_t days_of(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400), doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static date_t date_of(int64_t days) {
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int doe = (int)(days - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    date_t r = {.month = mp < 10 ? mp + 3 : mp - 9, .day = doy - (153 * mp + 2) / 5 + 1};
    r.year = (int)(yoe + era * 400) + (r.month <= 2);
    return r;
}

static int64_t day_of(int64_t seconds) { return (seconds >= 0 ? seconds : seconds - DAY + 1) / DAY; }

// ---------------------------------------------------------------- time zones

// Rules look like "CET-1CEST,M3.5.0,M10.5.0/3": the names, how far behind UTC,
// and when summer time starts and ends (the 5th = last Sunday of March, at 2:00).
// In front there can be exceptions, see tools/make_zones.py.

static void skip_name(const char **s) {
    if (**s == '<') { while (**s && *(*s)++ != '>') {} }
    else while (isalpha((unsigned char)**s)) (*s)++;
}

static int read_time(const char **s) {      // [-]hh[:mm[:ss]] in seconds
    int sign = 1, total = 0;
    if (**s == '-' || **s == '+') sign = *(*s)++ == '-' ? -1 : 1;
    for (int unit = 3600; unit; unit /= 60) {
        char *end;
        total += (int)strtol(*s, &end, 10) * unit;
        *s = end;
        if (**s != ':') break;
        (*s)++;
    }
    return sign * total;
}

static int64_t read_rule(const char **s, int year) {    // ,Mmonth.week.weekday[/time] or ,[J]day[/time]
    char *end;
    int64_t day;
    if (**s == ',') (*s)++;
    if (**s == 'M') {
        int month = (int)strtol(*s + 1, &end, 10), week = (int)strtol(end + 1, &end, 10), weekday = (int)strtol(end + 1, &end, 10);
        int64_t first = days_of(year, month, 1), next = month == 12 ? days_of(year + 1, 1, 1) : days_of(year, month + 1, 1);
        day = first + (weekday - (int)((first + 4) % 7) + 7) % 7 + (week - 1) * 7;
        if (day >= next) day -= 7;
    } else {
        bool julian = **s == 'J';           // J counts 1-365 and skips 29 February
        int n = (int)strtol(*s + julian, &end, 10);
        day = julian ? days_of(year, 1, 1) + n - 1 + (n >= 60 && days_of(year, 3, 1) - days_of(year, 1, 1) == 60)
                     : days_of(year, 1, 1) + n;
    }
    *s = end;
    int time = 7200;
    if (**s == '/') { (*s)++; time = read_time(s); }
    return day * DAY + time;
}

int64_t clock_to_local(const char *rule, int64_t utc) {
    while (*rule == '@') {
        char *end;
        int64_t until = strtoll(rule + 1, &end, 10), offset = strtol(end + 1, &end, 10);
        if (utc < until) return utc + offset;
        rule = end;
    }
    skip_name(&rule);
    int normal = -read_time(&rule);
    if (!*rule) return utc + normal;
    skip_name(&rule);
    int summer = *rule && *rule != ',' ? -read_time(&rule) : normal + 3600;
    int year = date_of(day_of(utc + normal)).year;
    int64_t start = read_rule(&rule, year) - normal, end = read_rule(&rule, year) - summer;
    bool is_summer = start < end ? utc >= start && utc < end : utc >= start || utc < end;
    return utc + (is_summer ? summer : normal);
}

static const char *rule(void) { return zone < 0 ? "UTC0" : ZONES[zone].rule; }

const char *clock_zone_name(int i) { return i < NZONES ? ZONES[i].name : NULL; }
const char *clock_zone_rule(int i) { return ZONES[i].rule; }

int64_t clock_local(void) {
    uint32_t seconds, us;
    clock_get(&seconds, &us);
    return clock_to_local(rule(), seconds);
}

void clock_text(char *text, int size) {
    if (!known) { snprintf(text, (size_t)size, "not set"); return; }
    int64_t now = clock_local();
    date_t d = date_of(day_of(now));
    int s = (int)(now - day_of(now) * DAY);
    snprintf(text, (size_t)size, "%04d-%02d-%02d %02d:%02d:%02d", d.year, d.month, d.day, s / 3600, s / 60 % 60, s % 60);
}

// "new york" and "New_York" are the same
static char plain(char c) { return c == ' ' || c == '-' ? '_' : (char)tolower((unsigned char)c); }

static bool same(const char *a, const char *b) {
    while (*a && plain(*a) == plain(*b)) a++, b++;
    return !*a && !*b;
}

static bool contains(const char *text, const char *part) {
    for (; *text; text++) {
        size_t i = 0;
        while (part[i] && plain(text[i]) == plain(part[i])) i++;
        if (!part[i]) return true;
    }
    return false;
}

static const char *city(int i) {
    const char *slash = strrchr(ZONES[i].name, '/');
    return slash ? slash + 1 : ZONES[i].name;
}

void clock_start(void) {
    struct lfs_info info;
    int len;
    if (!fs_ready || lfs_stat(&lfs, SAVED, &info)) return;
    char *text = fs_load(SAVED, 64, &len);
    if (!text) return;
    text[strcspn(text, "\r\n")] = 0;
    for (int i = 0; i < NZONES; i++) if (same(ZONES[i].name, text)) zone = i;
    free(text);
}

// ---------------------------------------------------------------- commands

static void show(void) {
    static const char *const DAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    char text[32];
    if (!known) {
        err("The clock is not set yet. It sets itself when Wi-Fi is connected, or use\ndate set 2026-12-31 18:00\n");
        return;
    }
    clock_text(text, sizeof text);
    out("%s %s  %s\n", DAYS[(day_of(clock_local()) + 4) % 7], text, zone < 0 ? "UTC" : ZONES[zone].name);
    if (zone < 0) say("That is world time. For your own: date zone CITY   for example: date zone London\n");
}

static void set_zone(int argc, char **argv) {
    char wanted[40] = "";
    int hit = -1, hits = 0;
    if (argc < 3) {
        out("%s\n", zone < 0 ? "UTC, no city chosen. Try: date zone London" : ZONES[zone].name);
        return;
    }
    for (int i = 2; i < argc; i++) {
        size_t n = strlen(wanted);
        snprintf(wanted + n, sizeof wanted - n, "%s%s", n ? " " : "", argv[i]);
    }
    for (int i = 0; i < NZONES && hits != 1; i++)
        if (same(ZONES[i].name, wanted) || same(city(i), wanted)) { hit = i; hits = 1; }
    if (!hits)
        for (int i = 0; i < NZONES; i++) if (contains(ZONES[i].name, wanted)) { hit = i; hits++; }
    if (hits != 1) {
        if (!hits) err("I don't know %s. Try the capital or a big city in your time zone.\n", wanted);
        else {
            err("Which one?\n");
            for (int i = 0, n = 0; i < NZONES && n < 20; i++)
                if (contains(ZONES[i].name, wanted)) { err("  %s\n", ZONES[i].name); n++; }
            if (hits > 20) err("  and %d more\n", hits - 20);
        }
        return;
    }
    zone = hit;
    char line[64];
    int n = snprintf(line, sizeof line, "%s\n", ZONES[zone].name);
    if (!fs_ready || !fs_save(SAVED, line, n)) err("I could not save it, so it is forgotten at the next start\n");
    if (known) show(); else say("Time zone: %s\n", ZONES[zone].name);
}

static void set_by_hand(int argc, char **argv) {
    int y, mo, d, h, mi, s = 0;
    char extra;
    if (argc != 4 || sscanf(argv[2], "%d-%d-%d%c", &y, &mo, &d, &extra) != 3 || (sscanf(argv[3], "%d:%d%c", &h, &mi, &extra) != 2 &&
        sscanf(argv[3], "%d:%d:%d%c", &h, &mi, &s, &extra) != 3) ||
        y < 2020 || y > 2099 || mo < 1 || mo > 12 || d < 1 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59 ||
        date_of(days_of(y, mo, d)).month != mo) {
        err("usage: date set 2026-12-31 18:00\n");
        return;
    }
    int64_t local = days_of(y, mo, d) * DAY + h * 3600 + mi * 60 + s, utc = local;
    for (int i = 0; i < 2; i++) utc = local - (clock_to_local(rule(), utc) - utc);
    clock_set((uint32_t)utc, 0);
    show();
}

static void cmd_date(int argc, char **argv) {
    if (argc < 2) show();
    else if (!strcmp(argv[1], "zone")) set_zone(argc, argv);
    else if (!strcmp(argv[1], "set")) set_by_hand(argc, argv);
    else err("usage: date [zone CITY|set YYYY-MM-DD HH:MM]\n");
}

static void cmd_stamp(int argc, char **argv) {
    char text[LINE_LEN] = "";
    for (int i = 1; i < argc; i++) {
        size_t n = strlen(text);
        snprintf(text + n, sizeof text - n, "%s%s", n ? " " : "", argv[i]);
    }
    char now[32];
    if (known) clock_text(now, sizeof now);
    else snprintf(now, sizeof now, "%lu s after start", (unsigned long)(hal_now_us() / 1000000));
    out("%s  ", now);
    run_line(text);
}

static const command_t CLOCK_CMDS[] = {
    {"date",  0, 0, 0, cmd_date,  "date [zone CITY|set ...]", "date and time, from the internet"},
    {"stamp", 1, 0, 0, cmd_stamp, "stamp COMMAND",            "put the time in front, for logs"},
};
const group_t CLOCK_GROUP = GROUP("CLOCK", CLOCK_CMDS);
