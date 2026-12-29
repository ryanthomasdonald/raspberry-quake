/*
 * test_motion.c - the mouse in even shares (motion.c): a hand that moves at a
 * steady speed, a mouse with a rhythm of its own, and 60 frames a second. Every
 * frame has to get the same, and nothing may get lost.
 *
 *   gcc -O2 -o /tmp/test_motion src/tests/test_motion.c src/platform/motion.c -lm
 *   /tmp/test_motion
 */
#include "../platform/motion.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static double some(double most)     /* -most .. most */
{
    return most * (2.0 * rand() / RAND_MAX - 1.0);
}

/* reports every 'ms' (give or take 'uneven'), 'speed' counts a second */
static void steady(const char *name, double ms, double uneven, double speed)
{
    enum { FRAMES = 1200, SKIP = 60 };
    static double raw[FRAMES], even[FRAMES];
    double hz = 59.95, last = 0, next = ms / 1000, part = 0;
    double reported = 0, given = 0, worst_raw = 0, worst_even = 0;
    int k = 1;
    motion m;

    memset(&m, 0, sizeof(m));
    srand(1);
    for (int f = 0; f < FRAMES; f++) {
        double now = (f + 1) / hz + fabs(some(0.0002)); /* (read a little late) */
        float x, y;

        raw[f] = 0;
        while (next <= now) {
            part += speed * (next - last);
            last = next;
            int n = (int)part;
            part -= n;
            if (n)
                motion_report(&m, last, n, 0);
            raw[f] += n;
            reported += n;
            next = ++k * ms / 1000 + some(uneven / 1000);
            if (next <= last)
                next = last + 1e-5;
        }
        motion_take(&m, now, &x, &y);
        even[f] = x;
        given += x;
    }
    for (int i = 0; i < m.count; i++)   /* (still to come) */
        given += m.seg[(m.first + i) % MOTION_SEGS].dx;

    for (int f = SKIP; f < FRAMES; f++) {
        double want = speed / hz;
        worst_raw = fmax(worst_raw, fabs(raw[f] / want - 1));
        worst_even = fmax(worst_even, fabs(even[f] / want - 1));
    }
    int ok = worst_even < 0.12 && fabs(given - reported) < 0.1;
    printf("  %-28s a frame's step is off by up to %3.0f%% as reported, %2.0f%% in even shares%s\n",
           name, worst_raw * 100, worst_even * 100, ok ? "" : "   FAIL");
    if (!ok)
        failures++;
}

static void total(const char *name, float got, float want)
{
    int ok = fabsf(got - want) < 0.01f;
    printf("  %-28s %.1f of %.1f counts%s\n", name, got, want, ok ? "" : "   FAIL");
    if (!ok)
        failures++;
}

int main(void)
{
    motion m;
    float x, y, sum = 0;

    steady("every 16 ms", 16, 0.05, 1000);
    steady("every 8 ms", 8, 0.05, 1000);
    steady("every 8 ms, unevenly", 8, 1, 1000);
    steady("every 8 ms, asked every 1", 8, 0.5, 1000);
    steady("every 2 ms, fast", 2, 0.1, 3000);
    steady("every 1 ms", 1, 0.02, 1000);

    /* from rest to rest: all of it arrives */
    memset(&m, 0, sizeof(m));
    for (int r = 0; r < 20; r++)
        motion_report(&m, 5 + r * 0.008, 10, -3);
    for (int f = 0; f < 20; f++) {
        motion_take(&m, 5 + f * 0.0167, &x, &y);
        sum += x;
    }
    total("a flick", sum, 200);

    /* a second without a frame, while the mouse goes on */
    memset(&m, 0, sizeof(m));
    for (int r = 0; r < 1000; r++)
        motion_report(&m, 1 + r * 0.001, 1, 0);
    motion_take(&m, 3, &x, &y);
    total("a second without a frame", x, 1000);

    printf(failures ? "motion: %d FAILED\n" : "motion: all passed\n", failures);
    return failures != 0;
}
