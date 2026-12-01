/*
 * Alarm Clock background service.
 *
 * Starts at boot, keeps its own thread, and is unaffected by apps being
 * opened or closed. The schedule is saved to the SD card so it survives a
 * reboot.
 *
 *  - The day of week is worked out from the calendar date with our own
 *    formula, so correctness does not depend on guessing how the firmware's
 *    RTC numbers weekdays.
 *  - When it fires: a fullscreen alarm appears over whatever app is open,
 *    with a randomly picked tone (never the same one twice running),
 *    vibration and a screen wake.
 *  - OK stops it; it will not ring again until its next scheduled day.
 *  - Any other button snoozes it for 5 minutes.
 *
 * Locking rule: the service never touches the GUI, storage or speaker while
 * holding its mutex; it only reads/writes the shared struct under the lock,
 * then acts on a plain-data snapshot afterwards. This mirrors the countdown
 * timer service, which has already run correctly on real hardware.
 */

#include "alarm_clock.h"

#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <notification/notification_messages.h>
#include <storage/storage.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BEEP_VOLUME         1.0f
#define ALARM_TICK_MS        50
#define ARMED_POLL_MS       5000
#define SNOOZE_POLL_MS      1000
#define SNOOZE_SECONDS       300
#define BACKLIGHT_REWAKE_MS 5000
#define STATUS_WIDTH          30

#define CONFIG_DIR  "/ext/apps_data/alarm_clock"
#define CONFIG_PATH "/ext/apps_data/alarm_clock/config.bin"
#define CONFIG_MAGIC 0x414C4D31UL /* "ALM1" */

typedef struct {
    uint32_t magic;
    uint8_t enabled;
    uint8_t hour;
    uint8_t minute;
    uint8_t days;
} ConfigFile;

/* ---------- alarm tones (same set and style as the countdown timer) ---------- */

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

static const char* const day_names[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

/* ---------- state ---------- */

struct AlarmClock {
    FuriMutex* mutex;
    FuriMessageQueue* wake;

    /* shared, protected by mutex */
    AlarmClockState state;
    bool enabled;
    uint8_t hour;
    uint8_t minute;
    uint8_t days;
    uint32_t last_fired_minute_key; /* guards against re-firing within the same minute */
    uint32_t ring_start_tick;
    uint32_t snooze_until_ts;
    uint8_t tone;
    uint8_t last_tone;
    uint8_t note_index;
    uint32_t overtime_ms;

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
    bool speaker_wanted;
    bool vibe;
    uint32_t freq;
} TickResult;

/* ---------- calendar math ---------- */

/* Sakamoto's algorithm: 0 = Sunday .. 6 = Saturday. Independent of any
 * firmware weekday numbering - it only uses the plain calendar date. */
static int day_of_week(int y, int m, int d) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if(m < 3) y -= 1;
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
    if(w < 0) w += 7;
    return w;
}

typedef struct {
    int dow;
    uint8_t hour;
    uint8_t minute;
    uint32_t minute_key;
} NowInfo;

/* furi_hal_rtc_get_timestamp() is the same call the countdown timer already
 * uses successfully for its own elapsed-time tracking; here we also use it
 * for wall-clock hour/minute/weekday, assuming it reflects the Flipper's own
 * set clock (the one shown in the status bar and the stock Clock app). */
static void now_info(NowInfo* out) {
    uint32_t ts = furi_hal_rtc_get_timestamp();
    uint32_t days_since_epoch = ts / 86400UL;
    uint32_t sec_of_day = ts % 86400UL;

    /* Unix epoch (1 Jan 1970) -> proleptic Gregorian date, then weekday. */
    long z = (long)days_since_epoch + 719468L;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned long doe = (unsigned long)(z - era * 146097);
    unsigned long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = (long)yoe + era * 400;
    unsigned long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned long mp = (5 * doy + 2) / 153;
    unsigned long d = doy - (153 * mp + 2) / 5 + 1;
    unsigned long m = mp + (mp < 10 ? 3 : -9);
    if(m <= 2) y += 1;

    out->dow = day_of_week((int)y, (int)m, (int)d);
    out->hour = (uint8_t)(sec_of_day / 3600UL);
    out->minute = (uint8_t)((sec_of_day % 3600UL) / 60UL);
    out->minute_key = ts / 60UL;
}

/* ---------- persistence ---------- */

static void config_load(AlarmClock* a) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    ConfigFile cfg;
    memset(&cfg, 0, sizeof(cfg));

    bool ok = storage_file_open(file, CONFIG_PATH, FSAM_READ, FSOM_OPEN_EXISTING);
    if(ok) {
        uint16_t got = storage_file_read(file, &cfg, sizeof(cfg));
        ok = (got == sizeof(cfg)) && (cfg.magic == CONFIG_MAGIC);
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);

    furi_mutex_acquire(a->mutex, FuriWaitForever);
    if(ok) {
        a->enabled = cfg.enabled != 0;
        a->hour = cfg.hour % 24;
        a->minute = cfg.minute % 60;
        a->days = cfg.days & ALARM_DAY_ALL;
    } else {
        a->enabled = false;
        a->hour = 7;
        a->minute = 0;
        a->days = ALARM_DAY_ALL;
    }
    a->state = a->enabled ? AlarmClockArmed : AlarmClockIdle;
    furi_mutex_release(a->mutex);
}

static void config_save(AlarmClock* a) {
    ConfigFile cfg;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    cfg.magic = CONFIG_MAGIC;
    cfg.enabled = a->enabled ? 1 : 0;
    cfg.hour = a->hour;
    cfg.minute = a->minute;
    cfg.days = a->days;
    furi_mutex_release(a->mutex);

    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_common_mkdir(storage, "/ext/apps_data");
    storage_common_mkdir(storage, CONFIG_DIR);
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, CONFIG_PATH, FSAM_WRITE, FSOM_CREATE_ALWAYS)) {
        storage_file_write(file, &cfg, sizeof(cfg));
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

/* ---------- public API ---------- */

void alarm_clock_set(AlarmClock* a, uint8_t hour, uint8_t minute, uint8_t days, bool enabled) {
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->hour = hour % 24;
    a->minute = minute % 60;
    a->days = days & ALARM_DAY_ALL;
    a->enabled = enabled;
    if(!enabled) {
        a->state = AlarmClockIdle;
    } else if(a->state == AlarmClockIdle) {
        a->state = AlarmClockArmed;
    }
    furi_mutex_release(a->mutex);

    config_save(a);

    uint8_t m = 0;
    furi_message_queue_put(a->wake, &m, 0);
}

void alarm_clock_get_status(AlarmClock* a, AlarmClockStatus* status) {
    NowInfo now;
    now_info(&now);

    furi_mutex_acquire(a->mutex, FuriWaitForever);
    status->state = a->state;
    status->enabled = a->enabled;
    status->hour = a->hour;
    status->minute = a->minute;
    status->days = a->days;
    status->today_dow = (uint8_t)now.dow;
    if(a->state == AlarmClockSnoozed) {
        uint32_t ts = furi_hal_rtc_get_timestamp();
        status->snooze_remaining_s = (a->snooze_until_ts > ts) ? (a->snooze_until_ts - ts) : 0;
    } else {
        status->snooze_remaining_s = 0;
    }
    furi_mutex_release(a->mutex);
}

/* ---------- tone helpers (same approach as the countdown timer) ---------- */

static uint8_t pick_tone(AlarmClock* a) {
    uint32_t idx;
    if(a->last_tone >= TONE_COUNT) {
        idx = furi_hal_random_get() % TONE_COUNT;
    } else {
        idx = (a->last_tone + 1 + (furi_hal_random_get() % (TONE_COUNT - 1))) % TONE_COUNT;
    }
    a->last_tone = (uint8_t)idx;
    return (uint8_t)idx;
}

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

static void speaker_off(AlarmClock* a) {
    if(a->speaker_on) {
        furi_hal_speaker_stop();
        furi_hal_speaker_release();
        a->speaker_on = false;
        a->speaker_freq = 0;
    }
}

static void speaker_play(AlarmClock* a, uint32_t freq) {
    if(freq == 0) {
        speaker_off(a);
        return;
    }
    if(!a->speaker_on) {
        if(!furi_hal_speaker_acquire(20)) return;
        a->speaker_on = true;
        a->speaker_freq = 0;
    }
    if(a->speaker_freq != freq) {
        furi_hal_speaker_start((float)freq, BEEP_VOLUME);
        a->speaker_freq = freq;
    }
}

/* ---------- drawing ---------- */

static void alarm_draw(Canvas* canvas, void* ctx) {
    AlarmClock* a = ctx;

    furi_mutex_acquire(a->mutex, FuriWaitForever);
    uint32_t overtime_ms = a->overtime_ms;
    uint8_t tone = a->tone;
    uint8_t hour = a->hour;
    uint8_t minute = a->minute;
    furi_mutex_release(a->mutex);

    char buf[32];
    bool flash = ((overtime_ms / 500U) % 2) == 0;

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    if(flash) {
        canvas_draw_box(canvas, 0, 0, 128, 64);
        canvas_set_color(canvas, ColorWhite);
    }

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 9, AlignCenter, AlignCenter, "ALARM!");

    snprintf(buf, sizeof(buf), "%02u:%02u", (unsigned)hour, (unsigned)minute);
    canvas_set_font(canvas, FontBigNumbers);
    canvas_draw_str_aligned(canvas, 64, 28, AlignCenter, AlignCenter, buf);

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 45, AlignCenter, AlignCenter, "OK: Stop");
    canvas_draw_str_aligned(canvas, 64, 56, AlignCenter, AlignCenter, "Any other key: Snooze 5m");

    snprintf(buf, sizeof(buf), "%s", tones[tone % TONE_COUNT].name);
    canvas_draw_str_aligned(canvas, 118, 7, AlignRight, AlignCenter, buf);
}

static void alarm_input(InputEvent* event, void* ctx) {
    AlarmClock* a = ctx;
    if(event->type != InputTypeShort) return;

    furi_mutex_acquire(a->mutex, FuriWaitForever);
    if(event->key == InputKeyOk) {
        /* Fully stop: won't ring again until its next scheduled day. */
        a->state = a->enabled ? AlarmClockArmed : AlarmClockIdle;
    } else {
        /* Any other button: snooze. */
        a->state = AlarmClockSnoozed;
        a->snooze_until_ts = furi_hal_rtc_get_timestamp() + SNOOZE_SECONDS;
    }
    furi_mutex_release(a->mutex);

    uint8_t m = 0;
    furi_message_queue_put(a->wake, &m, 0);
}

static void status_draw(Canvas* canvas, void* ctx) {
    AlarmClock* a = ctx;

    furi_mutex_acquire(a->mutex, FuriWaitForever);
    AlarmClockState state = a->state;
    uint8_t hour = a->hour;
    uint8_t minute = a->minute;
    uint32_t snooze_until = a->snooze_until_ts;
    furi_mutex_release(a->mutex);

    char buf[16];
    if(state == AlarmClockSnoozed) {
        uint32_t ts = furi_hal_rtc_get_timestamp();
        uint32_t left = (snooze_until > ts) ? (snooze_until - ts) : 0;
        snprintf(buf, sizeof(buf), "zz %lu:%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
    } else {
        snprintf(buf, sizeof(buf), "A %02u:%02u", (unsigned)hour, (unsigned)minute);
    }

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 0, 7, buf);
}

/* ---------- service loop ---------- */

static void ensure_records(AlarmClock* a) {
    if(!a->gui) a->gui = furi_record_open(RECORD_GUI);
    if(!a->notifications) a->notifications = furi_record_open(RECORD_NOTIFICATION);
}

static uint32_t alarm_tick(AlarmClock* a, TickResult* r) {
    memset(r, 0, sizeof(*r));
    uint32_t wait = FuriWaitForever;
    uint32_t now_tick = furi_get_tick();

    furi_mutex_acquire(a->mutex, FuriWaitForever);

    if(a->state == AlarmClockArmed) {
        NowInfo now;
        now_info(&now);
        uint8_t day_bit = (uint8_t)(1U << now.dow);
        bool due = (a->days & day_bit) && (now.hour == a->hour) && (now.minute == a->minute);

        if(due && now.minute_key != a->last_fired_minute_key) {
            a->last_fired_minute_key = now.minute_key;
            a->state = AlarmClockRinging;
            a->ring_start_tick = now_tick;
            a->overtime_ms = 0;
            a->tone = pick_tone(a);
            a->note_index = 0xFF;
        } else {
            wait = ARMED_POLL_MS;
        }
    }

    if(a->state == AlarmClockSnoozed) {
        uint32_t ts = furi_hal_rtc_get_timestamp();
        if(ts >= a->snooze_until_ts) {
            a->state = AlarmClockRinging;
            a->ring_start_tick = now_tick;
            a->overtime_ms = 0;
            a->tone = pick_tone(a);
            a->note_index = 0xFF;
        } else {
            wait = SNOOZE_POLL_MS;
        }
    }

    if(a->state == AlarmClockRinging) {
        uint32_t overtime = now_tick - a->ring_start_tick;
        const Tone* tone = &tones[a->tone % TONE_COUNT];
        uint32_t pct = alarm_length_pct(overtime);

        uint32_t cycle = 0;
        for(uint8_t i = 0; i < tone->count; i++) cycle += scaled_ms(tone->notes[i].ms, pct);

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

        if(idx == 0 && a->note_index != 0 && overtime < 60000UL) {
            r->vibe = true;
        }
        a->note_index = idx;
        a->overtime_ms = overtime;

        r->speaker_wanted = true;
        r->freq = tone->notes[idx].freq;
        wait = ALARM_TICK_MS;
    }

    r->want_alarm_vp = (a->state == AlarmClockRinging);
    r->want_status_vp = (a->state == AlarmClockArmed || a->state == AlarmClockSnoozed);

    furi_mutex_release(a->mutex);
    return wait;
}

static void alarm_apply(AlarmClock* a, const TickResult* r) {
    bool need_records = r->want_alarm_vp || r->want_status_vp || a->alarm_vp || a->status_vp;
    if(need_records) ensure_records(a);

    if(r->want_alarm_vp && !a->alarm_vp) {
        a->alarm_vp = view_port_alloc();
        view_port_draw_callback_set(a->alarm_vp, alarm_draw, a);
        view_port_input_callback_set(a->alarm_vp, alarm_input, a);
        gui_add_view_port(a->gui, a->alarm_vp, GuiLayerFullscreen);
        a->last_backlight_tick = 0;
    } else if(!r->want_alarm_vp && a->alarm_vp) {
        gui_remove_view_port(a->gui, a->alarm_vp);
        view_port_free(a->alarm_vp);
        a->alarm_vp = NULL;
    }

    if(r->want_status_vp && !a->status_vp) {
        a->status_vp = view_port_alloc();
        view_port_set_width(a->status_vp, STATUS_WIDTH);
        view_port_draw_callback_set(a->status_vp, status_draw, a);
        gui_add_view_port(a->gui, a->status_vp, GuiLayerStatusBarRight);
    } else if(!r->want_status_vp && a->status_vp) {
        gui_remove_view_port(a->gui, a->status_vp);
        view_port_free(a->status_vp);
        a->status_vp = NULL;
    }

    if(a->alarm_vp) view_port_update(a->alarm_vp);
    if(a->status_vp) view_port_update(a->status_vp);

    if(r->speaker_wanted) {
        speaker_play(a, r->freq);
        if(r->vibe) notification_message(a->notifications, &sequence_single_vibro);
        uint32_t now = furi_get_tick();
        if(a->last_backlight_tick == 0 || (now - a->last_backlight_tick) >= BACKLIGHT_REWAKE_MS) {
            notification_message(a->notifications, &sequence_display_backlight_on);
            a->last_backlight_tick = now ? now : 1;
        }
    } else {
        speaker_off(a);
    }
}

int32_t alarm_clock_srv(void* p) {
    UNUSED(p);
    UNUSED(day_names);

    AlarmClock* a = malloc(sizeof(AlarmClock));
    memset(a, 0, sizeof(AlarmClock));
    a->last_tone = 0xFF;
    a->note_index = 0xFF;
    a->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    a->wake = furi_message_queue_alloc(4, sizeof(uint8_t));

    config_load(a);

    furi_record_create(RECORD_ALARM_CLOCK, a);

    while(true) {
        TickResult r;
        uint32_t wait = alarm_tick(a, &r);
        alarm_apply(a, &r);

        uint8_t msg;
        furi_message_queue_get(a->wake, &msg, wait);
    }

    return 0;
}
