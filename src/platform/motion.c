/*
 * motion.c - see motion.h.
 */
#include "motion.h"

#include <stdlib.h>
#include <string.h>

#define LONGEST_GAP 0.040   /* longer: the mouse was at rest in between */
#define FIRST_GUESS 0.008   /* what most mice do */

static int by_size(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* The mouse's rhythm, from the last gaps between its reports. Moved slowly it
 * leaves some out, so the short ones tell; the delay covers what those vary. */
static void measure(motion *m)
{
    float g[MOTION_GAPS];
    int n = m->ngaps < MOTION_GAPS ? m->ngaps : MOTION_GAPS;

    if (n < 8)
        return;
    memcpy(g, m->gaps, n * sizeof(g[0]));
    qsort(g, n, sizeof(g[0]), by_size);
    m->period = g[n / 4];
    m->delay = m->period;
    for (int i = 0; i < n && g[i] <= m->period * 1.4; i++)
        m->delay = g[i] > m->delay ? g[i] : m->delay;
}

void motion_report(motion *m, double t, int dx, int dy)
{
    if (m->period <= 0)
        m->period = m->delay = FIRST_GUESS;

    double gap = t - m->last;
    if (gap < 0)
        gap = 0;
    if (gap < LONGEST_GAP) {
        m->gaps[m->ngaps++ % MOTION_GAPS] = (float)gap;
        if (m->ngaps >= 2 * MOTION_GAPS)
            m->ngaps -= MOTION_GAPS;
        measure(m);
    }

    /* since the last report, or if it was at rest, for as long as one takes */
    double from = gap > m->period * 1.5 ? t - m->period : t - gap;
    m->last = t;

    if (m->count == MOTION_SEGS) { /* a long time without a frame */
        m->late_dx += m->seg[m->first].dx;
        m->late_dy += m->seg[m->first].dy;
        m->first = (m->first + 1) % MOTION_SEGS;
        m->count--;
    }
    int i = (m->first + m->count++) % MOTION_SEGS;
    m->seg[i].from = from;
    m->seg[i].to = t;
    m->seg[i].dx = (float)dx;
    m->seg[i].dy = (float)dy;
}

void motion_take(motion *m, double now, float *dx, float *dy)
{
    double upto = now - m->delay;

    *dx = m->late_dx;
    *dy = m->late_dy;
    m->late_dx = m->late_dy = 0;

    while (m->count > 0) {
        int i = m->first;
        double from = m->seg[i].from, to = m->seg[i].to;

        if (to <= upto) { /* all of it */
            *dx += m->seg[i].dx;
            *dy += m->seg[i].dy;
            m->first = (m->first + 1) % MOTION_SEGS;
            m->count--;
            continue;
        }
        if (from < upto) { /* the part that is in the past already */
            float part = (float)((upto - from) / (to - from));

            *dx += m->seg[i].dx * part;
            *dy += m->seg[i].dy * part;
            m->seg[i].dx -= m->seg[i].dx * part;
            m->seg[i].dy -= m->seg[i].dy * part;
            m->seg[i].from = upto;
        }
        break;
    }
}
