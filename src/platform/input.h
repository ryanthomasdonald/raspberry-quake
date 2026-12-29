/*
 * input.h - keyboard and mouse straight from the kernel's evdev interface.
 *
 * Every /dev/input/event* node that reports keys or relative motion is
 * opened and grabbed (EVIOCGRAB) so keystrokes don't also leak into the
 * text console underneath us. USB devices plugged in later are picked up
 * through inotify on /dev/input.
 */
#ifndef RQUAKE_INPUT_H
#define RQUAKE_INPUT_H

typedef enum {
    RI_KEY_DOWN = 1,     /* code = Linux KEY_* (see <linux/input-event-codes.h>) */
    RI_KEY_UP,
    RI_KEY_REPEAT,
    RI_MOUSE_BUTTON,     /* code = BTN_LEFT/RIGHT/MIDDLE..., value = 0/1 */
    RI_MOUSE_MOTION,     /* dx, dy in device counts */
    RI_MOUSE_WHEEL,      /* value = +/- detents */
} ri_type;

typedef struct {
    ri_type type;
    int code;
    int value;
    int dx, dy;
} ri_event;

int  ri_init(void);
/* Returns 1 and fills *ev while events are queued, 0 when drained.
 * Mouse motion is coalesced: all REL_X/REL_Y since the last other event
 * arrive as one RI_MOUSE_MOTION. Never blocks. */
int  ri_poll(ri_event *ev);

/* For looking around, instead of the RI_MOUSE_MOTION events (a cursor is
 * better off with those): what the mouse moved since the last call, in even
 * shares (see motion.h). Call it once a frame, after ri_poll says 0.
 * RQUAKE_MOUSE_SMOOTH=0 gives what was reported, as it came. */
void ri_motion(float *dx, float *dy);

/* The rate the mouse in use reports at, measured (0: not moved yet). */
int  ri_mouse_hz(void);
int  ri_device_count(void);
void ri_shutdown(void);

#endif
