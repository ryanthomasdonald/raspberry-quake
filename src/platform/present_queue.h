/*
 * present_queue.h - "buffered" presenting: a frame is handed to a presenter
 * thread, which scales it and puts it on screen while the caller draws the
 * next one.
 *
 * Unbuffered, a frame's time is drawing + scaling + waiting for the screen.
 * Buffered, the caller only draws: the presenter scales (on the other
 * cores) at the same time, so a frame costs the longer of the two instead
 * of their sum. The price is one more frame between drawing a frame and
 * seeing it.
 *
 * One frame at a time is queued: pq_submit copies the frame (and its
 * palette and overlay) and returns as soon as the presenter has taken the
 * previous one off its hands, so the caller can never run more than a
 * frame ahead of the screen.
 */
#ifndef RQUAKE_PRESENT_QUEUE_H
#define RQUAKE_PRESENT_QUEUE_H

#include <stdint.h>

/* Puts one frame on screen (runs on the presenter thread). `ov` is NULL or
 * ow x oh overlay pixels, as rs_set_overlay takes them. */
typedef void (*pq_show_fn)(const uint8_t *src, const uint32_t pal[256],
                           const uint32_t *ov, int ow, int oh);

/* Start the presenter for src_w x src_h frames. Returns 0, or -1 (then
 * present unbuffered). */
int pq_start(pq_show_fn show, int src_w, int src_h);
int pq_running(void);

/* Queue a frame (copied). Blocks while the presenter is still busy with
 * the frame before. */
void pq_submit(const uint8_t *src, const uint32_t pal[256],
               const uint32_t *ov, int ow, int oh);

/* Wait until the queued frame is on its way to the screen (the presenter
 * is idle). */
void pq_drain(void);

/* Drain, then end the presenter thread. */
void pq_stop(void);

/* Seconds the caller has spent blocked in pq_submit / pq_drain, and the
 * presenter thread's CPU time (both cumulative). */
double pq_wait_time(void);
double pq_presenter_cpu(void);

#endif
