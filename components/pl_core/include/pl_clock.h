/*
 * pl_clock: decisions about the wall clock (docs/DESIGN.md 3.4). Pure C,
 * host-tested; the SNTP client and the system clock are in pl_time.
 *
 * The earliest time believed is a day before the firmware was built (the
 * build time carries no zone). An earlier clock has not been set, and an
 * NTP answer before it is wrong.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_CLOCK_STEP_US  1000000     /* smaller errors are slewed */

/* Seconds since 1970 of a UTC date and time. */
int64_t pl_clock_epoch(int year, int month, int day, int hour, int min, int sec);

/* The earliest time to believe, from the compiler's __DATE__ ("Dec  5 2026")
 * and __TIME__ ("12:34:56"). 2025-01-01 if they can't be read. */
int64_t pl_clock_floor(const char *date, const char *time);

typedef enum {
    PL_CLOCK_REJECT,    /* not a believable time */
    PL_CLOCK_STEP,      /* the clock isn't set, or is far off: set it */
    PL_CLOCK_SLEW,      /* close: adjust gradually */
} pl_clock_action_t;

/* What to do with an NTP answer, given the clock's current reading. */
pl_clock_action_t pl_clock_decide(int64_t now_us, int64_t ntp_us, int64_t floor_s);

#ifdef __cplusplus
}
#endif
