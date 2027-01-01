/*
 * present_queue.c - see present_queue.h.
 */
#include "present_queue.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static struct {
    pthread_mutex_t m;
    pthread_cond_t cv;          /* job posted, job done, or quit */
    pthread_t th;
    clockid_t clk;
    int started, quit;
    int busy;                   /* a frame queued or being shown */
    pq_show_fn show;
    size_t n;                   /* bytes per frame */
    uint16_t *src;
    uint32_t pal[65536];
    uint32_t *ov;               /* the overlay's copy */
    size_t ov_cap;
    int ow, oh, has_ov;
    double waited;              /* the caller's time blocked */
} Q = { .m = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void *presenter(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&Q.m);
    for (;;) {
        while (!Q.busy && !Q.quit)
            pthread_cond_wait(&Q.cv, &Q.m);
        if (!Q.busy)
            break;                          /* quit, nothing queued */
        pthread_mutex_unlock(&Q.m);
        /* the frame's buffers are the presenter's until busy is cleared */
        Q.show(Q.src, Q.pal, Q.has_ov ? Q.ov : NULL, Q.ow, Q.oh);
        pthread_mutex_lock(&Q.m);
        Q.busy = 0;
        pthread_cond_broadcast(&Q.cv);
    }
    pthread_mutex_unlock(&Q.m);
    return NULL;
}

int pq_start(pq_show_fn show, int src_w, int src_h)
{
    if (Q.started)
        return 0;
    Q.show = show;
    Q.n = (size_t)src_w * (size_t)src_h * sizeof(*Q.src);
    Q.src = malloc(Q.n);
    if (!Q.src)
        return -1;
    Q.quit = Q.busy = 0;
    if (pthread_create(&Q.th, NULL, presenter, NULL) != 0) {
        free(Q.src);
        Q.src = NULL;
        return -1;
    }
    if (pthread_getcpuclockid(Q.th, &Q.clk) != 0)
        Q.clk = (clockid_t)-1;
    Q.started = 1;
    return 0;
}

int pq_running(void)
{
    return Q.started;
}

/* (with Q.m held) wait for the presenter to be idle, timing the wait */
static void wait_idle(void)
{
    if (!Q.busy)
        return;
    double t0 = now_s();
    while (Q.busy)
        pthread_cond_wait(&Q.cv, &Q.m);
    Q.waited += now_s() - t0;
}

void pq_submit(const uint16_t *src, const uint32_t *pal,
               const uint32_t *ov, int ow, int oh)
{
    pthread_mutex_lock(&Q.m);
    wait_idle();
    pthread_mutex_unlock(&Q.m);

    /* the presenter is idle: the buffers are the caller's to fill */
    memcpy(Q.src, src, Q.n);
    memcpy(Q.pal, pal, sizeof(Q.pal));
    Q.has_ov = 0;
    if (ov && ow > 0 && oh > 0) {
        size_t need = (size_t)ow * (size_t)oh;
        if (need > Q.ov_cap) {
            uint32_t *p = realloc(Q.ov, need * sizeof(*Q.ov));
            if (p) {
                Q.ov = p;
                Q.ov_cap = need;
            }
        }
        if (need <= Q.ov_cap) {
            memcpy(Q.ov, ov, need * sizeof(*Q.ov));
            Q.ow = ow;
            Q.oh = oh;
            Q.has_ov = 1;
        }
    }

    pthread_mutex_lock(&Q.m);
    Q.busy = 1;
    pthread_cond_broadcast(&Q.cv);
    pthread_mutex_unlock(&Q.m);
}

void pq_drain(void)
{
    if (!Q.started)
        return;
    pthread_mutex_lock(&Q.m);
    wait_idle();
    pthread_mutex_unlock(&Q.m);
}

void pq_stop(void)
{
    if (!Q.started)
        return;
    pthread_mutex_lock(&Q.m);
    wait_idle();
    Q.quit = 1;
    pthread_cond_broadcast(&Q.cv);
    pthread_mutex_unlock(&Q.m);
    pthread_join(Q.th, NULL);
    Q.started = 0;
    free(Q.src);
    free(Q.ov);
    Q.src = NULL;
    Q.ov = NULL;
    Q.ov_cap = 0;
}

double pq_wait_time(void)
{
    pthread_mutex_lock(&Q.m);
    double w = Q.waited;
    pthread_mutex_unlock(&Q.m);
    return w;
}

double pq_presenter_cpu(void)
{
    struct timespec ts;
    if (!Q.started || Q.clk == (clockid_t)-1 || clock_gettime(Q.clk, &ts) != 0)
        return 0;
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
