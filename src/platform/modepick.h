/*
 * modepick.h - which display mode to use (pure logic, unit-tested in
 * tests/test_modepick.c; video_drm.c feeds it the connector's modes).
 *
 * The screen's preferred (native) mode, unless it is a poor fit for a
 * 320x200 game: above ~4 megapixels (4K: the Pi 4 then also drives it at
 * only 30 Hz, and every frame is 8 million pixels to fill for no visible
 * gain) or below 50 Hz. Then the largest mode with at least 50 Hz within
 * that size, nearest 60 Hz on a tie. RQUAKE_MODE=WxH picks a size
 * explicitly (its refresh nearest 60 Hz).
 */
#ifndef RQUAKE_MODEPICK_H
#define RQUAKE_MODEPICK_H

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    int w, h, hz, preferred;
} mp_mode;

#define MP_MAX_PIXELS (2560 * 1600)
#define MP_MIN_HZ 50

static inline int mp_hz_dist(int hz)
{
    return abs(hz - 60);
}

/* Index of the mode to use; want: "WxH" or NULL/"" for automatic. */
static inline int mp_pick(const mp_mode *m, int n, const char *want)
{
    if (n <= 0)
        return -1;
    int pref = 0;
    for (int i = 0; i < n; i++)
        if (m[i].preferred) {
            pref = i;
            break;
        }

    int ww, wh;
    if (want && *want && sscanf(want, "%dx%d", &ww, &wh) == 2) {
        int best = -1;
        for (int i = 0; i < n; i++)
            if (m[i].w == ww && m[i].h == wh &&
                (best < 0 || mp_hz_dist(m[i].hz) < mp_hz_dist(m[best].hz)))
                best = i;
        if (best >= 0)
            return best;
    }

    const mp_mode *p = &m[pref];
    if ((long)p->w * p->h <= MP_MAX_PIXELS && p->hz >= MP_MIN_HZ)
        return pref;

    int best = -1;
    for (int i = 0; i < n; i++) {
        long a = (long)m[i].w * m[i].h;
        if (a > MP_MAX_PIXELS || m[i].hz < MP_MIN_HZ)
            continue;
        if (best < 0)
            best = i;
        else {
            long b = (long)m[best].w * m[best].h;
            if (a > b || (a == b && mp_hz_dist(m[i].hz) < mp_hz_dist(m[best].hz)))
                best = i;
        }
    }
    return best >= 0 ? best : pref;
}

#endif
