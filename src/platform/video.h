/*
 * video.h - fullscreen 8-bit indexed video straight to DRM/KMS.
 *
 * No X11, no Wayland, no SDL: we become DRM master, pick the connected
 * panel's native mode, allocate two "dumb" scanout buffers and page-flip
 * between them on vblank.
 */
#ifndef RQUAKE_VIDEO_H
#define RQUAKE_VIDEO_H

#include <stdint.h>
#include "scale.h"

typedef struct {
    int src_w, src_h;      /* game resolution, e.g. 320x200 */
    int rotation;          /* 0/90/180/270, or -1 = auto (portrait panel -> 90) */
    rs_fit fit;
    int vsync;             /* 1 = wait for vblank on present */
    const char *device;    /* NULL = /dev/dri/card* auto-detect */
    int buffered;          /* 1 = scale each frame on a presenter thread
                            * while the caller draws the next (one more
                            * frame of latency; see present_queue.h).
                            * Default 0; the caller decides. */
} rv_config;

typedef struct {
    int phys_w, phys_h, refresh_hz;
    int log_w, log_h, scale_x, scale_y, off_x, off_y, rotation;
    int img_w, img_h;          /* the image on screen (the player's frame) */
    int filtered;              /* non-integer 4:3, area-filtered */
    char connector[32];
    /* the mode in detail (the stats panel's video lines) */
    int refresh_mhz;           /* exactly: 59950 = 59.950 Hz */
    int clock_khz;             /* pixel clock (0: unknown) */
    int preferred;             /* the display's preferred (native) mode */
    int modes;                 /* modes the display offers */
    int vsync;
    char monitor[16];          /* its name, from its EDID ("" unknown) */
    int hardware;              /* the display chip does the scaling (drm_chip.h) */
} rv_info;

/* Fills in defaults, then applies the environment overrides
 * RQUAKE_ROTATE=0|90|180|270, RQUAKE_FIT=aspect|square, RQUAKE_VSYNC=0|1,
 * RQUAKE_DRM_DEVICE=/dev/dri/cardN. */
void rv_default_config(rv_config *cfg, int src_w, int src_h);

int  rv_init(const rv_config *cfg);
void rv_get_info(rv_info *info);
/* what each pixel is on the screen: RS_COLOURS of 0xffRRGGBB, which stay where
 * they are and may change between two rv_present */
void rv_set_colours(const uint32_t *colours);
void rv_present(const uint16_t *src);        /* src_w * src_h of them */
/* True-colour frame: src_w * src_h XRGB8888 pixels (the loader). */
void rv_present32(const uint32_t *src);
/* Block until the last presented frame is on screen (with vsync: the next
 * vertical blank). Call this *before* drawing a frame, so the frame is
 * drawn just after a vblank and shown at the next one; otherwise it is
 * drawn early and waits inside rv_present, adding a refresh of latency.
 * Optional: rv_present still waits itself if needed. */
void rv_wait_ready(void);
void rv_shutdown(void);
/* Change the game's resolution (and, fit >= 0, how it is fitted to the
 * screen) without reopening the display: Quake's video modes. The overlay
 * is dropped (set it again). Returns 0, or -1 (the old size stays). */
int  rv_resize(int src_w, int src_h, int fit);
/* Wait for vertical blank on present (1) or not (0), from now on. */
void rv_set_vsync(int on);

#ifdef __EMSCRIPTEN__
/* The browser build (video_web.c): let the GL context go (the page closed
 * the game); paused (the window minimized: the mouse is given back). */
void rv_web_release(void);
void rv_web_pause(int paused);
#endif

/* Draw `ov` (w x h screen pixels, premultiplied 0xAARRGGBB) over the top
 * right corner of the image on every following present, or nothing with
 * NULL (see rs_set_overlay). Used by the stats panel. */
void rv_set_overlay(const uint32_t *ov, int w, int h);

/* Time spent so far (seconds, cumulative) scaling frames, and waiting for
 * the screen: in rv_wait_ready, and inside rv_present. */
typedef struct {
    double scale, wait_ready, wait_present;
    double helper_cpu;          /* CPU time of the scaler's helper threads */
    int bands;                  /* the scaler's bands (1: no helpers) */
    int buffered;               /* scaling runs beside drawing: scale is
                                 * not part of the caller's frame time */
} rv_timing;
void rv_get_timing(rv_timing *t);

#endif
