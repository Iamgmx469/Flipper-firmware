#pragma once

/*
 * Countdown Timer service API.
 *
 * The service runs from boot, so a timer keeps running (and rings) no matter
 * which app is open, or whether any app is open at all.
 */

#include <furi.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RECORD_COUNTDOWN "countdown"

#define COUNTDOWN_MIN_MINUTES  5
#define COUNTDOWN_MAX_MINUTES  600
#define COUNTDOWN_STEP_MINUTES 5
#define COUNTDOWN_JUMP_MINUTES 60

typedef enum {
    CountdownStateIdle,
    CountdownStateRunning,
    CountdownStatePaused,
    CountdownStateAlarm,
} CountdownState;

typedef struct {
    CountdownState state;
    uint32_t total_s;
    uint32_t remaining_s;
} CountdownStatus;

typedef struct Countdown Countdown;

/** Start (or restart) a countdown. Minutes are clamped to the allowed range. */
void countdown_start(Countdown* c, uint16_t minutes);

/** Pause a running countdown, or resume a paused one. */
void countdown_toggle_pause(Countdown* c);

/** Cancel a running or paused countdown. */
void countdown_stop(Countdown* c);

/** Silence a ringing alarm. */
void countdown_silence(Countdown* c);

/** Read the current state. */
void countdown_get_status(Countdown* c, CountdownStatus* status);

#ifdef __cplusplus
}
#endif
