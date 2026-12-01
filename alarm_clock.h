#pragma once

/*
 * Alarm Clock service API.
 *
 * A single recurring alarm with a day-of-week schedule. Runs from boot, so it
 * rings no matter which app is open, and the schedule survives a reboot
 * (saved to the SD card).
 */

#include <furi.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RECORD_ALARM_CLOCK "alarm_clock"

/* Day bits, Sunday = bit 0 .. Saturday = bit 6. Computed from the calendar
 * date with our own formula (see alarm_clock_service.c), so it does not
 * depend on how the firmware's own RTC numbers weekdays. */
#define ALARM_DAY_SUN (1 << 0)
#define ALARM_DAY_MON (1 << 1)
#define ALARM_DAY_TUE (1 << 2)
#define ALARM_DAY_WED (1 << 3)
#define ALARM_DAY_THU (1 << 4)
#define ALARM_DAY_FRI (1 << 5)
#define ALARM_DAY_SAT (1 << 6)
#define ALARM_DAY_ALL 0x7F

typedef enum {
    AlarmClockIdle, /* disabled */
    AlarmClockArmed, /* enabled, waiting for its time */
    AlarmClockRinging,
    AlarmClockSnoozed,
} AlarmClockState;

typedef struct {
    AlarmClockState state;
    bool enabled;
    uint8_t hour; /* 0-23 */
    uint8_t minute; /* 0-59 */
    uint8_t days; /* ALARM_DAY_* bitmask */
    uint8_t today_dow; /* 0=Sun..6=Sat, for the settings screen to show */
    uint32_t snooze_remaining_s;
} AlarmClockStatus;

typedef struct AlarmClock AlarmClock;

/** Save a new schedule. Takes effect immediately and persists across reboot. */
void alarm_clock_set(AlarmClock* a, uint8_t hour, uint8_t minute, uint8_t days, bool enabled);

/** Read the current schedule and live state. */
void alarm_clock_get_status(AlarmClock* a, AlarmClockStatus* status);

#ifdef __cplusplus
}
#endif
