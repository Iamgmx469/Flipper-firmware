/*
 * Main menu > Alarm Clock
 *
 * A front end for the background alarm service. Leaving this screen does
 * NOT turn the alarm off.
 *
 *   Up/Down   : move between Time / Days / Enabled / Save&Exit
 *   Left/Right: on Time, change the minute (hour carries); on Days, move the
 *               highlighted day
 *   OK        : on Days, toggle the highlighted day; on Enabled, toggle it;
 *               on Save&Exit, save and leave
 *   Back      : leave without saving
 *
 * If the alarm is already ringing or snoozed when this screen would be
 * shown, it closes itself straight away instead, so only the background
 * service's own fullscreen alarm (the same one used for every app) is ever
 * on screen - two fullscreen screens fighting for input is not something
 * worth risking.
 */

#include "alarm_clock.h"

#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POLL_MS 200

typedef enum {
    RowTime,
    RowDays,
    RowEnabled,
    RowSave,
    RowCount,
} Row;

static const char* const day_letters[7] = {"S", "M", "T", "W", "T", "F", "S"};

typedef struct {
    FuriMutex* mutex;
    FuriMessageQueue* queue;
    ViewPort* view_port;
    Gui* gui;
    AlarmClock* alarm;

    uint8_t hour;
    uint8_t minute;
    uint8_t days;
    bool enabled;
    Row row;
    uint8_t day_cursor;
    bool exit;
} App;

/* ---------- drawing ---------- */

static void draw_editor(Canvas* canvas, App* app) {
    char buf[24];

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 1, AlignCenter, AlignTop, "Alarm Clock");

    /* time */
    snprintf(buf, sizeof(buf), "%02u:%02u", (unsigned)app->hour, (unsigned)app->minute);
    canvas_set_font(canvas, FontBigNumbers);
    canvas_draw_str_aligned(canvas, 64, 20, AlignCenter, AlignCenter, buf);
    if(app->row == RowTime) {
        canvas_draw_frame(canvas, 36, 9, 56, 22);
    }

    /* days */
    int base_x = 20;
    int step = 13;
    int y = 38;
    for(int i = 0; i < 7; i++) {
        bool on = (app->days & (1 << i)) != 0;
        int x = base_x + i * step;
        canvas_set_color(canvas, ColorBlack);
        if(on) {
            canvas_draw_box(canvas, x - 4, y - 7, 9, 10);
            canvas_set_color(canvas, ColorWhite);
        }
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, x, y - 2, AlignCenter, AlignCenter, day_letters[i]);
        canvas_set_color(canvas, ColorBlack);
        if(app->row == RowDays && i == app->day_cursor) {
            canvas_draw_frame(canvas, x - 5, y - 8, 11, 12);
        }
    }

    /* enabled */
    snprintf(buf, sizeof(buf), "Alarm: %s", app->enabled ? "ON" : "OFF");
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 50, AlignCenter, AlignCenter, buf);
    if(app->row == RowEnabled) {
        canvas_draw_frame(canvas, 36, 44, 56, 12);
    }

    /* save */
    canvas_draw_str_aligned(canvas, 64, 62, AlignCenter, AlignCenter, "[ Save & Exit ]");
    if(app->row == RowSave) {
        canvas_draw_frame(canvas, 32, 55, 64, 12);
    }
}

static void draw_hint(Canvas* canvas, App* app) {
    const char* hint;
    switch(app->row) {
    case RowTime:
        hint = "Up/Dn: Row   L/R: Minute";
        break;
    case RowDays:
        hint = "Up/Dn: Row   L/R: Day  OK: Toggle";
        break;
    case RowEnabled:
        hint = "Up/Dn: Row   OK: Toggle";
        break;
    default:
        hint = "Up/Dn: Row   OK: Save";
        break;
    }
    canvas_draw_str_aligned(canvas, 64, 63, AlignCenter, AlignBottom, hint);
}

static void draw_callback(Canvas* canvas, void* ctx) {
    App* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    draw_editor(canvas, app);
    draw_hint(canvas, app);

    furi_mutex_release(app->mutex);
}

static void input_callback(InputEvent* event, void* ctx) {
    App* app = ctx;
    furi_message_queue_put(app->queue, event, 0);
}

/* ---------- logic ---------- */

static void handle_input(App* app, InputEvent* event) {
    if(event->type == InputTypeShort && event->key == InputKeyBack) {
        app->exit = true; /* discard unsaved changes */
        return;
    }

    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return;

    if(event->key == InputKeyUp) {
        app->row = (app->row == 0) ? (Row)(RowCount - 1) : (Row)(app->row - 1);
        return;
    }
    if(event->key == InputKeyDown) {
        app->row = (Row)((app->row + 1) % RowCount);
        return;
    }

    switch(app->row) {
    case RowTime:
        if(event->key == InputKeyRight) {
            app->minute++;
            if(app->minute >= 60) {
                app->minute = 0;
                app->hour = (uint8_t)((app->hour + 1) % 24);
            }
        } else if(event->key == InputKeyLeft) {
            if(app->minute == 0) {
                app->minute = 59;
                app->hour = (uint8_t)((app->hour + 23) % 24);
            } else {
                app->minute--;
            }
        }
        break;

    case RowDays:
        if(event->type != InputTypeShort) break;
        if(event->key == InputKeyRight) {
            app->day_cursor = (uint8_t)((app->day_cursor + 1) % 7);
        } else if(event->key == InputKeyLeft) {
            app->day_cursor = (uint8_t)((app->day_cursor + 6) % 7);
        } else if(event->key == InputKeyOk) {
            app->days ^= (uint8_t)(1 << app->day_cursor);
        }
        break;

    case RowEnabled:
        if(event->type == InputTypeShort && event->key == InputKeyOk) {
            app->enabled = !app->enabled;
        }
        break;

    case RowSave:
        if(event->type == InputTypeShort && event->key == InputKeyOk) {
            alarm_clock_set(app->alarm, app->hour, app->minute, app->days, app->enabled);
            app->exit = true;
        }
        break;

    default:
        break;
    }
}

/* ---------- entry point ---------- */

int32_t alarm_app(void* p) {
    UNUSED(p);

    App* app = malloc(sizeof(App));
    memset(app, 0, sizeof(App));

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->alarm = furi_record_open(RECORD_ALARM_CLOCK);

    AlarmClockStatus status;
    alarm_clock_get_status(app->alarm, &status);

    if(status.state == AlarmClockRinging || status.state == AlarmClockSnoozed) {
        /* Let the background alarm's own fullscreen view handle it. */
        furi_record_close(RECORD_ALARM_CLOCK);
        furi_mutex_free(app->mutex);
        furi_message_queue_free(app->queue);
        free(app);
        return 0;
    }

    app->hour = status.hour;
    app->minute = status.minute;
    app->days = status.days;
    app->enabled = status.enabled;
    app->row = RowTime;

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, draw_callback, app);
    view_port_input_callback_set(app->view_port, input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    InputEvent event;
    while(!app->exit) {
        FuriStatus mstatus = furi_message_queue_get(app->queue, &event, POLL_MS);

        furi_mutex_acquire(app->mutex, FuriWaitForever);
        if(mstatus == FuriStatusOk) {
            handle_input(app, &event);
        } else {
            /* If the alarm starts ringing while this screen is open, get out
             * of the way so there is only ever one fullscreen view. */
            AlarmClockStatus live;
            alarm_clock_get_status(app->alarm, &live);
            if(live.state == AlarmClockRinging || live.state == AlarmClockSnoozed) {
                app->exit = true;
            }
        }
        furi_mutex_release(app->mutex);

        view_port_update(app->view_port);
    }

    gui_remove_view_port(app->gui, app->view_port);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_ALARM_CLOCK);
    view_port_free(app->view_port);
    furi_message_queue_free(app->queue);
    furi_mutex_free(app->mutex);
    free(app);

    return 0;
}
