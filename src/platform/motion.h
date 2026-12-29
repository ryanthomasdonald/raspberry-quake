/*
 * motion.h - mouse motion in even shares: what each frame gets is what the
 * hand did in that frame's time, whatever the mouse's own rhythm.
 *
 * A mouse reports at its own rate (every 8 ms, say), the screen has another
 * (16.7 ms). Adding up the reports that came since the last frame gives two of
 * them to most frames and three to every fifth or so: the view jumps by half a
 * step more, five times a second, when the hand moves steadily. (On the
 * Raspberry Pi's kernel, which asks a mouse every 16 ms only, it was a double
 * step every 0.4 s.) So each report is taken as motion spread over the time
 * since the one before, and a frame takes the part that falls in its own time.
 * For that it looks one report interval into the past: with a fast mouse 1 ms,
 * with a common one 8.
 */
#ifndef RQUAKE_MOTION_H
#define RQUAKE_MOTION_H

#define MOTION_SEGS 128
#define MOTION_GAPS 32

typedef struct {
    struct { double from, to; float dx, dy; } seg[MOTION_SEGS];
    int first, count;            /* a ring, oldest first */
    float late_dx, late_dy;      /* didn't fit: for the next frame */
    double last;                 /* time of the last report */
    float gaps[MOTION_GAPS];     /* between reports, seconds */
    int ngaps;
    double period, delay;        /* between reports; how far back we look */
} motion;

/* A report at time t (seconds, any steady clock). */
void motion_report(motion *m, double t, int dx, int dy);

/* What was moved up to now, and hasn't been taken yet. */
void motion_take(motion *m, double now, float *dx, float *dy);

#endif
