/*
 * input_evdev.c - evdev backend for input.h.
 */
#define _GNU_SOURCE
#include "input.h"
#include "motion.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVS 16
#define QUEUE_LEN 256

#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NLONGS(n) (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)
#define TEST_BIT(bit, arr) \
    (((arr)[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

typedef struct {
    int fd;
    char path[32];
    int acc_dx, acc_dy;   /* relative motion since the last SYN_REPORT */
    motion move;
} dev;

static struct {
    dev devs[MAX_DEVS];
    int ndevs;
    int inotify_fd;
    int watching;         /* inotify watch on /dev/input is active */
    ri_event q[QUEUE_LEN];
    int q_head, q_tail;
    float raw_dx, raw_dy; /* reported since the last ri_motion */
    int smooth;
    int hz;
    int initialised;
} I = { .inotify_fd = -1 };

static void push(const ri_event *e)
{
    int next = (I.q_tail + 1) % QUEUE_LEN;

    /* a mouse can report a thousand times a second: motion after motion is one */
    if (e->type == RI_MOUSE_MOTION && I.q_head != I.q_tail) {
        ri_event *last = &I.q[(I.q_tail + QUEUE_LEN - 1) % QUEUE_LEN];
        if (last->type == RI_MOUSE_MOTION) {
            last->dx += e->dx;
            last->dy += e->dy;
            return;
        }
    }
    if (next == I.q_head)
        return; /* queue full: drop rather than block */
    I.q[I.q_tail] = *e;
    I.q_tail = next;
}

static int already_open(const char *path)
{
    for (int i = 0; i < I.ndevs; i++)
        if (strcmp(I.devs[i].path, path) == 0)
            return 1;
    return 0;
}

static void try_open(const char *path)
{
    if (I.ndevs >= MAX_DEVS || already_open(path))
        return;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return;

    unsigned long evbits[NLONGS(EV_MAX + 1)] = { 0 };
    unsigned long keybits[NLONGS(KEY_MAX + 1)] = { 0 };
    ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits);
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits);

    int is_kbd = TEST_BIT(EV_KEY, evbits) && TEST_BIT(KEY_A, keybits) &&
                 TEST_BIT(KEY_ENTER, keybits);
    int is_mouse = TEST_BIT(EV_REL, evbits) && TEST_BIT(BTN_LEFT, keybits);
    if (!is_kbd && !is_mouse) {
        close(fd);
        return;
    }
    ioctl(fd, EVIOCGRAB, (void *)1);
    int clock = CLOCK_MONOTONIC; /* for the time of each report */
    ioctl(fd, EVIOCSCLOCKID, &clock);

    char name[128] = "?";
    ioctl(fd, EVIOCGNAME(sizeof(name)), name);
    fprintf(stderr, "input: %s: \"%s\"%s%s\n", path, name,
            is_kbd ? " [keyboard]" : "", is_mouse ? " [mouse]" : "");

    dev *d = &I.devs[I.ndevs++];
    memset(d, 0, sizeof(*d));
    d->fd = fd;
    snprintf(d->path, sizeof(d->path), "%s", path);
}

static void scan(void)
{
    DIR *dir = opendir("/dev/input");
    if (!dir)
        return;
    struct dirent *de;
    while ((de = readdir(dir))) {
        if (strncmp(de->d_name, "event", 5) != 0)
            continue;
        char path[32];
        snprintf(path, sizeof(path), "/dev/input/%.20s", de->d_name);
        try_open(path);
    }
    closedir(dir);
}

static void drop(int i)
{
    fprintf(stderr, "input: %s removed\n", I.devs[i].path);
    close(I.devs[i].fd);
    I.devs[i] = I.devs[--I.ndevs];
}

/* Watch /dev/input for hotplugged devices. The directory itself only
 * appears once the first input device exists, so if it is missing (booted
 * with nothing plugged in) this is retried from pump() until it works. */
static void try_watch(void)
{
    if (I.watching || I.inotify_fd < 0)
        return;
    if (inotify_add_watch(I.inotify_fd, "/dev/input",
                          IN_CREATE | IN_ATTRIB) >= 0) {
        I.watching = 1;
        scan(); /* catch anything created before the watch existed */
    }
}

int ri_init(void)
{
    if (I.initialised)
        return 0;
    const char *smooth = getenv("RQUAKE_MOUSE_SMOOTH");
    I.smooth = !smooth || !*smooth || atoi(smooth) != 0;
    I.inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    try_watch();
    scan();
    I.initialised = 1;
    return 0;
}

int ri_device_count(void)
{
    return I.ndevs;
}

static void handle(dev *d, const struct input_event *e)
{
    ri_event out = { 0 };
    switch (e->type) {
    case EV_KEY:
        out.code = e->code;
        out.value = e->value;
        if (e->code >= BTN_MISC && e->code < KEY_OK) {
            out.type = RI_MOUSE_BUTTON;
        } else {
            out.type = e->value == 0 ? RI_KEY_UP
                     : e->value == 2 ? RI_KEY_REPEAT : RI_KEY_DOWN;
        }
        push(&out);
        break;
    case EV_REL:
        if (e->code == REL_X)
            d->acc_dx += e->value;
        else if (e->code == REL_Y)
            d->acc_dy += e->value;
        else if (e->code == REL_WHEEL) {
            out.type = RI_MOUSE_WHEEL;
            out.value = e->value;
            push(&out);
        }
        break;
    case EV_SYN:
        if (e->code == SYN_REPORT && (d->acc_dx || d->acc_dy)) {
            out.type = RI_MOUSE_MOTION;
            out.dx = d->acc_dx;
            out.dy = d->acc_dy;
            d->acc_dx = d->acc_dy = 0;
            push(&out);
            I.raw_dx += out.dx;
            I.raw_dy += out.dy;
            motion_report(&d->move, e->input_event_sec + e->input_event_usec * 1e-6, out.dx, out.dy);
            if (d->move.ngaps >= 8 && d->move.period > 0)
                I.hz = (int)(1.0 / d->move.period + 0.5);
        }
        break;
    }
}

static void pump(void)
{
    try_watch();
    if (I.inotify_fd >= 0) {
        char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
        ssize_t n;
        int changed = 0;
        while ((n = read(I.inotify_fd, buf, sizeof(buf))) > 0)
            changed = 1;
        /* devtmpfs creates the node before udev-less permissions settle;
         * IN_ATTRIB catches that, and a rescan is cheap. */
        if (changed)
            scan();
    }

    for (int i = 0; i < I.ndevs; i++) {
        struct input_event evs[64];
        for (;;) {
            ssize_t n = read(I.devs[i].fd, evs, sizeof(evs));
            if (n < 0) {
                if (errno == ENODEV) { /* unplugged */
                    drop(i--);
                }
                break;
            }
            if (n == 0)
                break;
            for (size_t k = 0; k < (size_t)n / sizeof(evs[0]); k++)
                handle(&I.devs[i], &evs[k]);
        }
    }
}

int ri_poll(ri_event *ev)
{
    if (I.q_head == I.q_tail)
        pump();
    if (I.q_head == I.q_tail)
        return 0;
    *ev = I.q[I.q_head];
    I.q_head = (I.q_head + 1) % QUEUE_LEN;
    return 1;
}

void ri_motion(float *dx, float *dy)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    *dx = *dy = 0;
    for (int i = 0; i < I.ndevs; i++) {
        float x, y;
        motion_take(&I.devs[i].move, t.tv_sec + t.tv_nsec * 1e-9, &x, &y);
        *dx += x;
        *dy += y;
    }
    if (!I.smooth) {
        *dx = I.raw_dx;
        *dy = I.raw_dy;
    }
    I.raw_dx = I.raw_dy = 0;
}

int ri_mouse_hz(void)
{
    return I.hz;
}

void ri_shutdown(void)
{
    for (int i = 0; i < I.ndevs; i++) {
        ioctl(I.devs[i].fd, EVIOCGRAB, (void *)0);
        close(I.devs[i].fd);
    }
    I.ndevs = 0;
    if (I.inotify_fd >= 0)
        close(I.inotify_fd);
    I.inotify_fd = -1;
    I.watching = 0;
    I.initialised = 0;
}
