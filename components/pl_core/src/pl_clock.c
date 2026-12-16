#include "pl_clock.h"
#include <stdio.h>
#include <string.h>

int64_t pl_clock_epoch(int year, int month, int day, int hour, int min, int sec) {
    /* Days from the civil date, with years starting in March. */
    int64_t y = month <= 2 ? year - 1 : year;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (era * 146097 + doe - 719468) * 86400 + hour * 3600 + min * 60 + sec;
}

int64_t pl_clock_floor(const char *date, const char *time) {
    static const char MONTHS[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const int64_t fallback = pl_clock_epoch(2025, 1, 1, 0, 0, 0);
    char mon[4];
    int day, year, hh, mm, ss;
    if (!date || !time || sscanf(date, "%3s %2d %4d", mon, &day, &year) != 3 ||
        sscanf(time, "%2d:%2d:%2d", &hh, &mm, &ss) != 3 || strlen(mon) != 3) {
        return fallback;
    }
    const char *m = strstr(MONTHS, mon);
    if (!m || (m - MONTHS) % 3 != 0 || day < 1 || day > 31) return fallback;
    int64_t t = pl_clock_epoch(year, (int)(m - MONTHS) / 3 + 1, day, hh, mm, ss) - 86400;
    return t > fallback ? t : fallback;
}

pl_clock_action_t pl_clock_decide(int64_t now_us, int64_t ntp_us, int64_t floor_s) {
    if (ntp_us < floor_s * 1000000) return PL_CLOCK_REJECT;
    if (now_us < floor_s * 1000000) return PL_CLOCK_STEP;
    int64_t off = ntp_us - now_us;
    return off > -PL_CLOCK_STEP_US && off < PL_CLOCK_STEP_US ? PL_CLOCK_SLEW : PL_CLOCK_STEP;
}
