/*
 * Main menu > Countdown Timer
 *
 * A front end for the background countdown service. Leaving this screen does
 * NOT stop the timer.
 *
 *   Idle      Up/Down: +/- 5 min   Left/Right: -/+ 1 hour   OK: start   Back: exit
 *   Running   OK: pause/resume     Hold OK: stop            Back: leave (keeps running)
 */

#include "countdown.h"

#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POLL_MS 250

#define BAR_X     14
#define BAR_Y     35
#define BAR_W     100
#define BAR_H     8
#define BAR_INNER 96

/* Remembered until the Flipper reboots. */
static uint16_t last_minutes = 10;

typedef struct {
    FuriMutex* mutex;
    FuriMessageQueue* queue;
    ViewPort* view_port;
    Gui* gui;
    Countdown* countdown;

    CountdownStatus status;
    uint16_t minutes;
    bool exit;
} SettingsApp;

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

/* ---------- drawing ---------- */

static void draw_select(Canvas* canvas, SettingsApp* app) {
    char buf[24];
    const char* label;

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 2, AlignCenter, AlignTop, "Countdown Timer");

    if(app->minutes < 60) {
        snprintf(buf, sizeof(buf), "%u", (unsigned)app->minutes);
        label = "min";
    } else {
        snprintf(
            buf, sizeof(buf), "%u:%02u", (unsigned)(app->minutes / 60), (unsigned)(app->minutes % 60));
        label = "hr";
    }

    canvas_set_font(canvas, FontBigNumbers);
    canvas_draw_str_aligned(canvas, 46, 30, AlignCenter, AlignCenter, buf);

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 82, 32, AlignLeft, AlignCenter, label);

    /* up arrow */
    canvas_draw_line(canvas, 108, 26, 114, 20);
    canvas_draw_line(canvas, 114, 20, 120, 26);
    canvas_draw_line(canvas, 108, 26, 120, 26);
    /* down arrow */
    canvas_draw_line(canvas, 108, 34, 114, 40);
    canvas_draw_line(canvas, 114, 40, 120, 34);
    canvas_draw_line(canvas, 108, 34, 120, 34);

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 51, AlignCenter, AlignBottom, "Up/Dn: 5m   L/R: 1h");
    canvas_draw_str_aligned(canvas, 64, 62, AlignCenter, AlignBottom, "OK: Start   Back: Exit");
}

static void draw_running(Canvas* canvas, SettingsApp* app) {
    char buf[24];
    bool paused = (app->status.state == CountdownStatePaused);

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(
        canvas, 64, 1, AlignCenter, AlignTop, paused ? "Paused" : "Counting down...");

    format_time(buf, sizeof(buf), app->status.remaining_s);
    canvas_set_font(canvas, FontBigNumbers);
    canvas_draw_str_aligned(canvas, 64, 24, AlignCenter, AlignCenter, buf);

    /* progress bar (time left) */
    canvas_draw_frame(canvas, BAR_X, BAR_Y, BAR_W, BAR_H);
    uint32_t total = app->status.total_s ? app->status.total_s : 1;
    uint32_t fill = (uint32_t)(((uint64_t)app->status.remaining_s * BAR_INNER) / total);
    if(fill > BAR_INNER) fill = BAR_INNER;
    if(fill > 0) {
        canvas_draw_box(canvas, BAR_X + 2, BAR_Y + 2, fill, BAR_H - 4);
    }

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(
        canvas,
        64,
        53,
        AlignCenter,
        AlignBottom,
        paused ? "OK: Resume  Back: Leave" : "OK: Pause  Back: Leave");
    canvas_draw_str_aligned(canvas, 64, 63, AlignCenter, AlignBottom, "Hold OK: Stop");
}

static void draw_alarm(Canvas* canvas) {
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 22, AlignCenter, AlignCenter, "TIME'S UP!");
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 40, AlignCenter, AlignCenter, "Press OK to stop");
}

static void draw_callback(Canvas* canvas, void* ctx) {
    SettingsApp* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);

    switch(app->status.state) {
    case CountdownStateIdle:
        draw_select(canvas, app);
        break;
    case CountdownStateRunning:
    case CountdownStatePaused:
        draw_running(canvas, app);
        break;
    case CountdownStateAlarm:
        draw_alarm(canvas);
        break;
    }

    furi_mutex_release(app->mutex);
}

static void input_callback(InputEvent* event, void* ctx) {
    SettingsApp* app = ctx;
    furi_message_queue_put(app->queue, event, 0);
}

/* ---------- logic ---------- */

static void handle_input(SettingsApp* app, InputEvent* event) {
    switch(app->status.state) {
    case CountdownStateIdle:
        if(event->type == InputTypeShort || event->type == InputTypeRepeat) {
            if(event->key == InputKeyUp) {
                if(app->minutes + COUNTDOWN_STEP_MINUTES <= COUNTDOWN_MAX_MINUTES)
                    app->minutes += COUNTDOWN_STEP_MINUTES;
            } else if(event->key == InputKeyDown) {
                if(app->minutes >= COUNTDOWN_MIN_MINUTES + COUNTDOWN_STEP_MINUTES)
                    app->minutes -= COUNTDOWN_STEP_MINUTES;
            } else if(event->key == InputKeyRight) {
                if(app->minutes + COUNTDOWN_JUMP_MINUTES <= COUNTDOWN_MAX_MINUTES) {
                    app->minutes += COUNTDOWN_JUMP_MINUTES;
                } else {
                    app->minutes = COUNTDOWN_MAX_MINUTES;
                }
            } else if(event->key == InputKeyLeft) {
                if(app->minutes >= COUNTDOWN_MIN_MINUTES + COUNTDOWN_JUMP_MINUTES) {
                    app->minutes -= COUNTDOWN_JUMP_MINUTES;
                } else {
                    app->minutes = COUNTDOWN_MIN_MINUTES;
                }
            }
            last_minutes = app->minutes;
        }
        if(event->type == InputTypeShort) {
            if(event->key == InputKeyOk) {
                countdown_start(app->countdown, app->minutes);
            } else if(event->key == InputKeyBack) {
                app->exit = true;
            }
        }
        break;

    case CountdownStateRunning:
    case CountdownStatePaused:
        if(event->key == InputKeyOk && event->type == InputTypeShort) {
            countdown_toggle_pause(app->countdown);
        } else if(event->key == InputKeyOk && event->type == InputTypeLong) {
            countdown_stop(app->countdown);
        } else if(event->key == InputKeyBack && event->type == InputTypeShort) {
            app->exit = true; /* the timer keeps running in the background */
        }
        break;

    case CountdownStateAlarm:
        if(event->key == InputKeyOk &&
           (event->type == InputTypeShort || event->type == InputTypeLong)) {
            countdown_silence(app->countdown);
        }
        break;
    }
}

/* ---------- entry point ---------- */

int32_t countdown_settings_app(void* p) {
    UNUSED(p);

    SettingsApp* app = malloc(sizeof(SettingsApp));
    memset(app, 0, sizeof(SettingsApp));
    app->minutes = last_minutes;

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->countdown = furi_record_open(RECORD_COUNTDOWN);
    countdown_get_status(app->countdown, &app->status);

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, draw_callback, app);
    view_port_input_callback_set(app->view_port, input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    InputEvent event;
    while(!app->exit) {
        FuriStatus status = furi_message_queue_get(app->queue, &event, POLL_MS);

        furi_mutex_acquire(app->mutex, FuriWaitForever);
        countdown_get_status(app->countdown, &app->status);
        if(status == FuriStatusOk) {
            handle_input(app, &event);
            countdown_get_status(app->countdown, &app->status);
        }
        furi_mutex_release(app->mutex);

        view_port_update(app->view_port);
    }

    gui_remove_view_port(app->gui, app->view_port);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_COUNTDOWN);
    view_port_free(app->view_port);
    furi_message_queue_free(app->queue);
    furi_mutex_free(app->mutex);
    free(app);

    return 0;
}
