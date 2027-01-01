/*
 * scale.h - DOOM's 320x200 picture on any screen, with 90-degree rotation.
 *
 * Takes an 8-bit indexed source image (e.g. DOOM's 320x200 screen), looks
 * each pixel up in a 256-entry XRGB8888 palette, and writes it into a 32-bit
 * destination buffer.
 *
 * 4:3 (the default, how DOOM was meant to look) always fills the screen's
 * full height. When that needs whole-number factors (1920x1200: 5x6 =
 * 1600x1200) every source pixel becomes an exact block of identical
 * pixels. Otherwise (1920x1080: 4.5x5.4 = 1440x1080) each screen pixel
 * takes the source pixels under it weighted by how much of each it
 * covers ("area" / sharp-bilinear scaling): block interiors stay exact, and
 * only the one screen pixel where two source pixels meet is a mix, blended
 * in linear light so that a seam keeps its brightness. That removes the
 * shimmer of uneven nearest-neighbour blocks (4 and 5 pixels wide, say)
 * while staying as sharp as the screen allows.
 *
 * Rotation exists because panels such as the Raspberry Pi Touch Display 2
 * are natively portrait (1200x1920) while we want to play in landscape
 * (1920x1200). Rotating while scaling costs nothing extra: the same number
 * of destination pixels is written either way.
 */
#ifndef RQUAKE_SCALE_H
#define RQUAKE_SCALE_H

#include <stdint.h>
#include <stddef.h>

/* What a pixel can be: a colour of 256 at a brightness of 256. */
#define RS_COLOURS 65536

typedef enum {
    RS_ROTATE_0   = 0,
    RS_ROTATE_90  = 90,   /* image turned clockwise on the physical panel */
    RS_ROTATE_180 = 180,
    RS_ROTATE_270 = 270,  /* image turned counter-clockwise */
} rs_rotation;

typedef enum {
    /* A 4:3 image (320x200 at a 6:5 pixel aspect, as on a CRT; 4:3
     * sources such as Quake's 640x480 at square pixels)
     * filling the screen's height (its width, on screens narrower than
     * 4:3). Exact blocks when the factors are whole numbers, area-filtered
     * otherwise. Falls back to RS_FIT_SQUARE on screens smaller than
     * 320x240. */
    RS_FIT_ASPECT_4_3 = 0,
    /* Same integer factor on both axes (square pixels, 16:10 image). */
    RS_FIT_SQUARE     = 1,
    /* One source pixel per screen pixel, centred (the performance test
     * bed: what the renderer costs, with the scaling reduced to a copy). */
    RS_FIT_NATIVE     = 2,
} rs_fit;

/* At most this many bands of a frame are scaled at once: one on the
 * calling thread, the rest on persistent helper threads. */
#define RS_MAX_BANDS 4

typedef struct {
    /* inputs */
    int src_w, src_h;          /* source image size, e.g. 320x200 */
    int phys_w, phys_h;        /* physical framebuffer size, e.g. 1200x1920 */
    rs_rotation rotation;

    /* outputs (filled in by rs_setup) */
    int log_w, log_h;          /* display size as the player sees it */
    int scale_x, scale_y;      /* integer factors in the player's frame
                                * (filtered: the whole part of the factor) */
    int off_x, off_y;          /* top-left of the image in the player's frame */
    int img_w, img_h;          /* the image's size in the player's frame */
    int filtered;              /* 1: non-integer factors, area-filtered */

    /* filtered scaling: per image column/row, the first source pixel and
     * the weight (0..256) of the next one; and the work buffers */
    int32_t *fx_src, *fy_src;
    uint16_t *fx_w, *fy_w;
    int32_t *run_x0, *run_n;   /* per source column: its run of copies */
    uint16_t *seam_w;          /* ... then a seam pixel with this share of x+1 */
    int run_max;               /* the longest run */
    uint32_t *tmp[RS_MAX_BANDS];   /* per band: one source-width row */
    uint64_t *tmpl[RS_MAX_BANDS];  /* ... and its colours in linear light */
    uint32_t *frame;           /* rotated screens: the image, then rotated */

    /* overlay (the stats panel): premultiplied 0xAARRGGBB, drawn over the
     * image's top-right corner in screen pixels; NULL = none */
    const uint32_t *ov;
    int ov_w, ov_h;            /* drawn size (clipped to the image) */
    int ov_stride;             /* the overlay's own row length */
    uint32_t *line2[RS_MAX_BANDS]; /* per band: a row with the overlay blended in */

    /* internal lookup tables, phys_h and phys_w entries respectively.
     * A pixel is src[row_off[py] + col_off[px]]; -1 means border. */
    int32_t *row_off;
    int32_t *col_off;
    int span_x0, span_x1;      /* physical columns that hold the image */
    uint32_t *line[RS_MAX_BANDS];  /* per band: one cached-RAM scanline (phys_w pixels) */

    int bands;                 /* horizontal bands drawn at once (rs_set_bands) */
} rs_scaler;

/* Choose scale factors for `fit`, centre the image, build the lookup tables.
 * Returns 0 on success, -1 on bad arguments or allocation failure. */
int  rs_setup(rs_scaler *s, int src_w, int src_h, int phys_w, int phys_h,
              rs_rotation rot, rs_fit fit);
void rs_free(rs_scaler *s);

/* Fill the whole destination with one colour (used once per buffer so the
 * borders around the image never have to be redrawn). */
void rs_clear(const rs_scaler *s, uint32_t *dst, size_t dst_pitch_bytes,
              uint32_t color);

/* Draw `src` into `dst`. Only the image area is written. Output rows that
 * repeat (same source line) are built once in a cached row and then memcpy'd,
 * so the cost is one palette lookup per *distinct* output row. */
void rs_blit(const rs_scaler *s, uint32_t *dst, size_t dst_pitch_bytes,
             const uint16_t *src, const uint32_t pal[RS_COLOURS]);
/* Draw `ov` (w x h screen pixels, premultiplied alpha: 0xAARRGGBB, where
 * the result is RGB + background * (255 - A) / 255) over the top-right
 * corner of the image on every following blit, or nothing with NULL. The
 * pixels are in the player's frame (rotated panels rotate it too) and are
 * blended while each row is built in cached memory: the screen is never
 * read back (except on rotated panels with whole-number scaling). The
 * caller keeps `ov` alive while it is set. */
void rs_set_overlay(rs_scaler *s, const uint32_t *ov, int w, int h);
/* A translucent black overlay pixel with a fast path: the background is
 * kept at 3/8 (62.5% black; channel-wise (c >> 2) + (c >> 3)). */
#define RS_OV_BACKDROP 0xa0000000u

/* Scale each frame in n horizontal bands at once (1..RS_MAX_BANDS): the
 * calling thread draws one, persistent helper threads (started the first
 * time, shared by every scaler, woken per frame) draw the others, and the
 * blit returns when all are done. The output is identical for any n.
 * Returns the number of bands in use (1 if the helpers can't start). */
int rs_set_bands(rs_scaler *s, int n);
/* The band count to use: RQUAKE_SCALE_BANDS (1..RS_MAX_BANDS), else one
 * per CPU core up to RS_MAX_BANDS. */
int rs_bands_from_env(void);
/* CPU time (seconds) the helper threads have used so far, for the stats. */
double rs_helper_cpu(void);

/* Same for a true-colour source (XRGB8888 pixels, src_w * src_h). */
void rs_blit32(const rs_scaler *s, uint32_t *dst, size_t dst_pitch_bytes,
               const uint32_t *src);

/* The frame as it is, src_w x src_h, in true colour (drm_chip.h). */
void rs_expand(const rs_scaler *s, uint32_t *dst, size_t dst_pitch_bytes,
               const uint16_t *src, const uint32_t pal[RS_COLOURS]);

/* The helper threads do something else for the caller, between frames: fn(1), fn(2)...
 * on threads - 1 of them (at most rs_job_threads() - 1) until rs_job_finish, which waits
 * for them. The caller can do its share, fn(0), before that. */
int  rs_job_threads(void);
void rs_job_start(void (*fn)(int who), int threads);
void rs_job_finish(void);

#endif
