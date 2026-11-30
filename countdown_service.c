/*
 * Countdown Timer background service.
 *
 * Starts at boot and keeps its own thread, so it is unaffected by apps being
 * opened or closed.
 *
 *  - Time is measured with the RTC, so it stays accurate through sleep.
 *  - A small "42m" style readout appears in the status bar while a timer runs.
 *  - One minute before the end there is a double chirp.
 *  - At zero a fullscreen alarm is drawn over whatever is on screen, a random
 *    tone loops, the Flipper vibrates and wakes the screen. Only OK stops it.
 *
 * Locking rule: the service never calls into the GUI while holding its mutex,
 * because the GUI calls the draw/input callbacks while holding its own lock.
 */

#include "countdown.h"

#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <notification/notification_messages.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BEEP_VOLUME         1.0f
#define ALARM_TICK_MS       50
#define HEADSUP_S           60
#define BACKLIGHT_REWAKE_MS 5000
#define STATUS_WIDTH        26

/* ---------- alarm tones ---------- */
/* Looping lists of {frequency Hz, length ms}. Frequency 0 is a rest. */

typedef struct {
    uint16_t freq;
    uint16_t ms;
} Note;

typedef struct {
    const char* name;
    const Note* notes;
    uint8_t count;
} Tone;

static const Note tone_classic[] = {{1000, 300}, {0, 300}};

static const Note tone_watch[] = {
    {2000, 70}, {0, 70}, {2000, 70}, {0, 70}, {2000, 70}, {0, 70}, {2000, 70}, {0, 600},
};

static const Note tone_siren[] = {
    {600, 100},
    {700, 100},
    {800, 100},
    {900, 100},
    {1000, 100},
    {1100, 100},
    {1200, 100},
    {1100, 100},
    {1000, 100},
    {900, 100},
    {800, 100},
    {700, 100},
};

static const Note tone_doorbell[] = {{659, 350}, {523, 500}, {0, 700}};

static const Note tone_chime[] = {{1047, 180}, {1319, 180}, {1568, 180}, {2093, 420}, {0, 600}};

static const Note tone_fanfare[] = {
    {523, 150}, {659, 150}, {784, 150}, {1047, 450}, {0, 150}, {784, 150}, {1047, 600}, {0, 600},
};

static const Note tone_warble[] = {
    {1400, 70},
    {1900, 70},
    {1400, 70},
    {1900, 70},
    {1400, 70},
    {1900, 70},
    {1400, 70},
    {1900, 70},
    {0, 500},
};

static const Note tone_sos[] = {
    {1200, 100}, {0, 100}, {1200, 100}, {0, 100}, {1200, 100}, {0, 250},
    {1200, 300}, {0, 100}, {1200, 300}, {0, 100}, {1200, 300}, {0, 250},
    {1200, 100}, {0, 100}, {1200, 100}, {0, 100}, {1200, 100}, {0, 800},
};

#define TONE(n, arr) {n, arr, (uint8_t)(sizeof(arr) / sizeof(arr[0]))}

static const Tone tones[] = {
    TONE("Classic Beep", tone_classic),
    TONE("Digital Watch", tone_watch),
    TONE("Siren", tone_siren),
    TONE("Doorbell", tone_doorbell),
    TONE("Chime", tone_chime),
    TONE("Fanfare", tone_fanfare),
    TONE("Warble", tone_warble),
    TONE("SOS", tone_sos),
};

#define TONE_COUNT ((uint32_t)(sizeof(tones) / sizeof(tones[0])))

/* ---------- state ---------- */

struct Countdown {
    FuriMutex* mutex;
    FuriMessageQueue* wake;

    /* shared, protected by mutex */
    CountdownState state;
    uint32_t total_s;
    uint32_t end_ts; /* RTC seconds */
    uint32_t paused_s;
    uint32_t alarm_start_tick;
    uint32_t overtime_ms;
    uint8_t tone;
    uint8_t last_tone;
    uint8_t note_index;
    bool warned;

    /* service thread only */
    Gui* gui;
    NotificationApp* notifications;
    ViewPort* alarm_vp;
    ViewPort* status_vp;
    bool speaker_on;
    uint32_t speaker_freq;
    uint32_t last_backlight_tick;
};

typedef struct {
    bool want_alarm_vp;
    bool want_status_vp;
    bool chirp;
    bool speaker_wanted;
    bool vibe;
    uint32_t freq; /* 0 = silence */
} TickResult;

/* Caller must hold the mutex. */
static uint32_t remaining_s_locked(Countdown* c) {
    if(c->state == CountdownStatePaused) return c->paused_s;
    if(c->state != CountdownStateRunning) return 0;
    int32_t left = (int32_t)(c->end_ts - furi_hal_rtc_get_timestamp());
    return (left > 0) ? (uint32_t)left : 0;
}

static void wake_service(Countdown* c) {
    uint8_t m = 0;
    furi_message_queue_put(c->wake, &m, 0);
}

/* ---------- public API ---------- */

void countdown_start(Countdown* c, uint16_t minutes) {
    if(minutes < COUNTDOWN_MIN_MINUTES) minutes = COUNTDOWN_MIN_MINUTES;
    if(minutes > COUNTDOWN_MAX_MINUTES) minutes = COUNTDOWN_MAX_MINUTES;

    furi_mutex_acquire(c->mutex, FuriWaitForever);
    if(c->state != CountdownStateAlarm) {
        c->total_s = (uint32_t)minutes * 60U;
        c->end_ts = furi_hal_rtc_get_timestamp() + c->total_s;
        c->paused_s = 0;
        c->warned = false;
        c->state = CountdownStateRunning;
    }
    furi_mutex_release(c->mutex);
    wake_service(c);
}

void countdown_toggle_pause(Countdown* c) {
    furi_mutex_acquire(c->mutex, FuriWaitForever);
    if(c->state == CountdownStateRunning) {
        c->paused_s = remaining_s_locked(c);
        c->state = CountdownStatePaused;
    } else if(c->state == CountdownStatePaused) {
        c->end_ts = furi_hal_rtc_get_timestamp() + c->paused_s;
        c->state = CountdownStateRunning;
    }
    furi_mutex_release(c->mutex);
    wake_service(c);
}

void countdown_stop(Countdown* c) {
    furi_mutex_acquire(c->mutex, FuriWaitForever);
    if(c->state == CountdownStateRunning || c->state == CountdownStatePaused) {
        c->state = CountdownStateIdle;
    }
    furi_mutex_release(c->mutex);
    wake_service(c);
}

void countdown_silence(Countdown* c) {
    furi_mutex_acquire(c->mutex, FuriWaitForever);
    if(c->state == CountdownStateAlarm) {
        c->state = CountdownStateIdle;
    }
    furi_mutex_release(c->mutex);
    wake_service(c);
}

void countdown_get_status(Countdown* c, CountdownStatus* status) {
    furi_mutex_acquire(c->mutex, FuriWaitForever);
    status->state = c->state;
    status->total_s = c->total_s;
    status->remaining_s = remaining_s_locked(c);
    furi_mutex_release(c->mutex);
}

/* ---------- tone helpers ---------- */

/* Caller must hold the mutex. Random tone, never the same twice in a row. */
static uint8_t pick_tone(Countdown* c) {
    uint32_t idx;
    if(c->last_tone >= TONE_COUNT) {
        idx = furi_hal_random_get() % TONE_COUNT;
    } else {
        idx = (c->last_tone + 1 + (furi_hal_random_get() % (TONE_COUNT - 1))) % TONE_COUNT;
    }
    c->last_tone = (uint8_t)idx;
    return (uint8_t)idx;
}

/* The alarm speeds up the longer it is ignored (percent of normal note length). */
static uint32_t alarm_length_pct(uint32_t overtime_ms) {
    if(overtime_ms < 30000UL) return 100;
    if(overtime_ms < 60000UL) return 75;
    return 55;
}

static uint32_t scaled_ms(uint16_t ms, uint32_t pct) {
    uint32_t v = ((uint32_t)ms * pct) / 100U;
    return v ? v : 1;
}

/* ---------- speaker (service thread only) ---------- */

static void speaker_off(Countdown* c) {
    if(c->speaker_on) {
        furi_hal_speaker_stop();
        furi_hal_speaker_release();
        c->speaker_on = false;
        c->speaker_freq = 0;
    }
}

/* freq == 0 is a rest. If another app owns the speaker we simply retry next tick. */
static void speaker_play(Countdown* c, uint32_t freq) {
    if(freq == 0) {
        speaker_off(c);
        return;
    }
    if(!c->speaker_on) {
        if(!furi_hal_speaker_acquire(20)) return;
        c->speaker_on = true;
        c->speaker_freq = 0;
    }
    if(c->speaker_freq != freq) {
        furi_hal_speaker_start((float)freq, BEEP_VOLUME);
        c->speaker_freq = freq;
    }
}

static void chirp(Countdown* c) {
    notification_message(c->notifications, &sequence_single_vibro);
    if(furi_hal_speaker_acquire(20)) {
        for(int i = 0; i < 2; i++) {
            furi_hal_speaker_start(1500.0f, 0.6f);
            furi_delay_ms(100);
            furi_hal_speaker_stop();
            furi_delay_ms(80);
        }
        furi_hal_speaker_release();
    }
}

/* ---------- drawing ---------- */

static void format_time(char* buf, size_t size, uint32_t total_s) {
    unsigned long h = total_s / 3600UL;
    unsigned long m = (total_s % 3600UL) / 60UL;
    unsigned long s = total_s % 60UL;
    if(h > 0) {
        snprintf(buf, size, "%lu:%02lu:%02lu", h, m, s);
    } else {
        snprintf(buf, size, "%02lu:%02lu", m, s);
    }
}

static void alarm_draw(Canvas* canvas, void* ctx) {
    Countdown* c = ctx;

    furi_mutex_acquire(c->mutex, FuriWaitForever);
    uint32_t overtime_ms = c->overtime_ms;
    uint8_t tone = c->tone;
    furi_mutex_release(c->mutex);

    char tmp[16];
    char buf[32];
    bool flash = ((overtime_ms / 500U) % 2) == 0;

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    if(flash) {
        canvas_draw_box(canvas, 0, 0, 128, 64);
        canvas_set_color(canvas, ColorWhite);
    }

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 11, AlignCenter, AlignCenter, "TIME'S UP!");

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 26, AlignCenter, AlignCenter, "Press OK to stop");

    format_time(tmp, sizeof(tmp), overtime_ms / 1000U);
    snprintf(buf, sizeof(buf), "Over by %s", tmp);
    canvas_draw_str_aligned(canvas, 64, 39, AlignCenter, AlignCenter, buf);

    snprintf(buf, sizeof(buf), "Tone: %s", tones[tone % TONE_COUNT].name);
    canvas_draw_str_aligned(canvas, 64, 53, AlignCenter, AlignCenter, buf);
}

static void alarm_input(InputEvent* event, void* ctx) {
    Countdown* c = ctx;
    /* Only OK silences the alarm. Back is ignored on purpose. */
    if(event->key == InputKeyOk &&
       (event->type == InputTypeShort || event->type == InputTypeLong)) {
        countdown_silence(c);
    }
}

static void status_draw(Canvas* canvas, void* ctx) {
    Countdown* c = ctx;

    furi_mutex_acquire(c->mutex, FuriWaitForever);
    uint32_t left = remaining_s_locked(c);
    furi_mutex_release(c->mutex);

    char buf[12];
    if(left >= 3600UL) {
        snprintf(buf, sizeof(buf), "%lu:%02lu", (unsigned long)(left / 3600UL), (unsigned long)((left % 3600UL) / 60UL));
    } else if(left >= 60UL) {
        snprintf(buf, sizeof(buf), "%lum", (unsigned long)((left + 59UL) / 60UL));
    } else {
        snprintf(buf, sizeof(buf), "%lus", (unsigned long)left);
    }

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 0, 7, buf);
}

/* ---------- service loop ---------- */

static void ensure_records(Countdown* c) {
    if(!c->gui) c->gui = furi_record_open(RECORD_GUI);
    if(!c->notifications) c->notifications = furi_record_open(RECORD_NOTIFICATION);
}

static uint32_t countdown_tick(Countdown* c, TickResult* r) {
    memset(r, 0, sizeof(*r));
    uint32_t wait = FuriWaitForever;
    uint32_t now_tick = furi_get_tick();

    furi_mutex_acquire(c->mutex, FuriWaitForever);

    if(c->state == CountdownStateRunning) {
        uint32_t left = remaining_s_locked(c);
        if(left == 0) {
            c->state = CountdownStateAlarm;
            c->alarm_start_tick = now_tick;
            c->overtime_ms = 0;
            c->tone = pick_tone(c);
            c->note_index = 0xFF;
        } else {
            if(!c->warned && left <= HEADSUP_S) {
                c->warned = true;
                r->chirp = true;
            }
            wait = (left > 70) ? 10000 : 1000;
        }
    }

    if(c->state == CountdownStateAlarm) {
        uint32_t overtime = now_tick - c->alarm_start_tick;
        const Tone* tone = &tones[c->tone % TONE_COUNT];
        uint32_t pct = alarm_length_pct(overtime);

        uint32_t cycle = 0;
        for(uint8_t i = 0; i < tone->count; i++) {
            cycle += scaled_ms(tone->notes[i].ms, pct);
        }

        uint32_t pos = overtime % cycle;
        uint32_t acc = 0;
        uint8_t idx = 0;
        for(uint8_t i = 0; i < tone->count; i++) {
            acc += scaled_ms(tone->notes[i].ms, pct);
            if(pos < acc) {
                idx = i;
                break;
            }
        }

        /* buzz at the start of every loop for the first minute */
        if(idx == 0 && c->note_index != 0 && overtime < 60000UL) {
            r->vibe = true;
        }
        c->note_index = idx;
        c->overtime_ms = overtime;

        r->speaker_wanted = true;
        r->freq = tone->notes[idx].freq;
        wait = ALARM_TICK_MS;
    }

    r->want_alarm_vp = (c->state == CountdownStateAlarm);
    r->want_status_vp = (c->state == CountdownStateRunning || c->state == CountdownStatePaused);

    furi_mutex_release(c->mutex);
    return wait;
}

/* Everything that touches the GUI, speaker or notifications happens here, without the mutex. */
static void countdown_apply(Countdown* c, const TickResult* r) {
    bool need_records = r->chirp || r->want_alarm_vp || r->want_status_vp || c->alarm_vp ||
                        c->status_vp;
    if(need_records) ensure_records(c);

    if(r->chirp) chirp(c);

    if(r->want_alarm_vp && !c->alarm_vp) {
        c->alarm_vp = view_port_alloc();
        view_port_draw_callback_set(c->alarm_vp, alarm_draw, c);
        view_port_input_callback_set(c->alarm_vp, alarm_input, c);
        gui_add_view_port(c->gui, c->alarm_vp, GuiLayerFullscreen);
        c->last_backlight_tick = 0;
    } else if(!r->want_alarm_vp && c->alarm_vp) {
        gui_remove_view_port(c->gui, c->alarm_vp);
        view_port_free(c->alarm_vp);
        c->alarm_vp = NULL;
    }

    if(r->want_status_vp && !c->status_vp) {
        c->status_vp = view_port_alloc();
        view_port_set_width(c->status_vp, STATUS_WIDTH);
        view_port_draw_callback_set(c->status_vp, status_draw, c);
        gui_add_view_port(c->gui, c->status_vp, GuiLayerStatusBarLeft);
    } else if(!r->want_status_vp && c->status_vp) {
        gui_remove_view_port(c->gui, c->status_vp);
        view_port_free(c->status_vp);
        c->status_vp = NULL;
    }

    if(c->alarm_vp) view_port_update(c->alarm_vp);
    if(c->status_vp) view_port_update(c->status_vp);

    if(r->speaker_wanted) {
        speaker_play(c, r->freq);
        if(r->vibe) {
            notification_message(c->notifications, &sequence_single_vibro);
        }
        uint32_t now = furi_get_tick();
        if(c->last_backlight_tick == 0 || (now - c->last_backlight_tick) >= BACKLIGHT_REWAKE_MS) {
            notification_message(c->notifications, &sequence_display_backlight_on);
            c->last_backlight_tick = now ? now : 1;
        }
    } else {
        speaker_off(c);
    }
}

int32_t countdown_srv(void* p) {
    UNUSED(p);

    Countdown* c = malloc(sizeof(Countdown));
    memset(c, 0, sizeof(Countdown));
    c->state = CountdownStateIdle;
    c->last_tone = 0xFF;
    c->note_index = 0xFF;
    c->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    c->wake = furi_message_queue_alloc(4, sizeof(uint8_t));

    furi_record_create(RECORD_COUNTDOWN, c);

    while(true) {
        TickResult r;
        uint32_t wait = countdown_tick(c, &r);
        countdown_apply(c, &r);

        uint8_t msg;
        furi_message_queue_get(c->wake, &msg, wait);
    }

    return 0;
}
