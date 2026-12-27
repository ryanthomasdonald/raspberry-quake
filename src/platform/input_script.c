/*
 * input_script.c - keys from a script, for tests on a PC (input.h):
 * RQUAKE_FAKE_KEYS="2.0:1,2.5:28" presses the Linux key codes 1 (Esc) 2.0
 * and 28 (Enter) 2.5 seconds after the game has started; each is let go
 * at the next poll.
 */
#define _GNU_SOURCE
#include "input.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *at;
static double start;
static int held;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

int ri_init(void)
{
    at = getenv("RQUAKE_FAKE_KEYS");
    start = now();
    return 0;
}

int ri_poll(ri_event *ev)
{
    double when;
    int code;
    if (held) {
        *ev = (ri_event){ RI_KEY_UP, held, 0, 0, 0 };
        held = 0;
        return 1;
    }
    if (!at || sscanf(at, "%lf:%d", &when, &code) != 2 || now() - start < when)
        return 0;
    at = strchr(at, ',');
    if (at)
        at++;
    *ev = (ri_event){ RI_KEY_DOWN, code, 1, 0, 0 };
    held = code;
    return 1;
}

void ri_motion(float *dx, float *dy) { *dx = *dy = 0; }
int ri_mouse_hz(void) { return 0; }
int ri_device_count(void) { return 1; }
void ri_shutdown(void) {}
