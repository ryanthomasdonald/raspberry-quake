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
 * Mouse motion is coalesced: all REL_X/REL_Y up to the next SYN_REPORT
 * arrive as one RI_MOUSE_MOTION. Never blocks. */
int  ri_poll(ri_event *ev);
int  ri_device_count(void);
void ri_shutdown(void);

#endif
