/*
 * scale.c - see scale.h.
 *
 * The trick that makes every rotation share one inner loop:
 *
 *   rotation 0/180 : a physical row is a source row, a physical column
 *                    is a source column.
 *   rotation 90/270: a physical row is a source *column* and a physical
 *                    column is a source *row*.
 *
 * Either way a destination pixel is src[row_off[py] + col_off[px]], where
 * row_off and col_off are precomputed once. Rotating is therefore just a
 * different pair of tables.
 */
#include "scale.h"

#include <math.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------- linear light (filtered) */

/* sRGB <-> linear light, 12 bits linear: blending in linear light keeps a
 * seam pixel as bright as the two pixels it mixes (in sRGB values a mix of
 * light and dark comes out too dark, and moving detail would pulse). */
static uint16_t s2l[256];
static uint8_t l2s[4096];

static void gamma_tables(void)
{
    if (l2s[4095])
        return;
    for (int i = 0; i < 256; i++) {
        double c = i / 255.0;
        double l = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
        s2l[i] = (uint16_t)lround(l * 4095.0);
    }
    for (int i = 0; i < 4096; i++) {
        double l = i / 4095.0;
        double c = l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1 / 2.4) - 0.055;
        l2s[i] = (uint8_t)lround(c * 255.0);
    }
}

/* Per output column (or row) of an n_out-pixel image of n_src source
 * pixels: the source pixel under its left (top) edge, and the share of the
 * next source pixel in it, 0..256 (the area it covers). With n_out >=
 * n_src an output pixel spans at most one source boundary. */
static void axis_table(int n_out, int n_src, int32_t *src, uint16_t *w)
{
    double f = (double)n_out / n_src;
    for (int l = 0; l < n_out; l++) {
        double s0 = l / f, s1 = (l + 1) / f;
        int a = (int)floor(s0 + 1e-9);
        if (a > n_src - 1)
            a = n_src - 1;
        int b = a + 1;
        long wt = 0;
        if (b < n_src && s1 > b + 1e-9)
            wt = lround((s1 - b) / (s1 - s0) * 256.0);
        if (wt >= 256) {            /* (rounding) entirely the next pixel */
            a = b;
            wt = 0;
        }
        src[l] = a;
        w[l] = (uint16_t)(wt < 0 ? 0 : wt);
    }
}

/* The image size for `fit`; sets filtered when the factors aren't whole
 * numbers. */
static void choose_scale(rs_scaler *s, rs_fit fit)
{
    if (fit == RS_FIT_ASPECT_4_3) {
        /* 4:3 from a 16:10 source means a 6:5 pixel aspect ratio. The
         * image fills the height: h x h*4/3 (1080 -> 1440x1080), or the
         * width on screens narrower than 4:3 (5:4: 1280x960). */
        /* (But for 320x200 and 640x400 pixels are square, so a wide source
         * makes a wide image) */
        const double shape = s->src_w <= 640 && s->src_w * 10 == s->src_h * 16
                             ? 4.0 / 3.0 : (double)s->src_w / s->src_h;
        int h = s->log_h, w = (int)lround(h * shape);
        if (w > s->log_w) {
            w = s->log_w;
            h = (int)lround(w / shape);
        }
        if (w >= s->src_w && h >= s->src_h) {
            s->img_w = w;
            s->img_h = h;
            s->scale_x = w / s->src_w;
            s->scale_y = h / s->src_h;
            s->filtered = (w % s->src_w) != 0 || (h % s->src_h) != 0;
            return;
        }
    }
    int kx = s->log_w / s->src_w;
    int ky = s->log_h / s->src_h;
    int k = kx < ky ? kx : ky;
    if (fit == RS_FIT_NATIVE)
        k = 1;
    if (k < 1)
        k = 1; /* display smaller than the source; image gets cropped */
    s->scale_x = k;
    s->scale_y = k;
    s->img_w = s->src_w * k;
    s->img_h = s->src_h * k;
}

/* Map a logical (player's view) coordinate to a source index along one
 * axis, or -1 when it falls in the border. */
static int log_to_src(int l, int off, int scale, int src_len)
{
    if (l < off)
        return -1;
    int v = (l - off) / scale;
    return v < src_len ? v : -1;
}

int rs_setup(rs_scaler *s, int src_w, int src_h, int phys_w, int phys_h,
             rs_rotation rot, rs_fit fit)
{
    memset(s, 0, sizeof(*s));
    if (src_w <= 0 || src_h <= 0 || phys_w <= 0 || phys_h <= 0)
        return -1;
    if (rot != RS_ROTATE_0 && rot != RS_ROTATE_90 &&
        rot != RS_ROTATE_180 && rot != RS_ROTATE_270)
        return -1;

    s->src_w = src_w;
    s->src_h = src_h;
    s->phys_w = phys_w;
    s->phys_h = phys_h;
    s->rotation = rot;

    int sideways = (rot == RS_ROTATE_90 || rot == RS_ROTATE_270);
    s->log_w = sideways ? phys_h : phys_w;
    s->log_h = sideways ? phys_w : phys_h;

    choose_scale(s, fit);
    s->off_x = (s->log_w - s->img_w) / 2;
    s->off_y = (s->log_h - s->img_h) / 2;

    if (s->filtered) {
        gamma_tables();
        s->fx_src = malloc(sizeof(int32_t) * (size_t)s->img_w);
        s->fy_src = malloc(sizeof(int32_t) * (size_t)s->img_h);
        s->fx_w = malloc(sizeof(uint16_t) * (size_t)s->img_w);
        s->fy_w = malloc(sizeof(uint16_t) * (size_t)s->img_h);
        if (rot != RS_ROTATE_0)
            s->frame = malloc(sizeof(uint32_t) * (size_t)s->img_w * (size_t)s->img_h);
        if (!s->fx_src || !s->fy_src || !s->fx_w || !s->fy_w ||
            (rot != RS_ROTATE_0 && !s->frame)) {
            rs_free(s);
            return -1;
        }
        axis_table(s->img_w, src_w, s->fx_src, s->fx_w);
        axis_table(s->img_h, src_h, s->fy_src, s->fy_w);
        /* the columns as runs per source pixel: run_n copies from run_x0,
         * then a seam pixel when seam_w (the next pixel's share) > 0 */
        s->run_x0 = calloc((size_t)src_w, sizeof(int32_t));
        s->run_n = calloc((size_t)src_w, sizeof(int32_t));
        s->seam_w = calloc((size_t)src_w, sizeof(uint16_t));
        int ok = s->run_x0 && s->run_n && s->seam_w;
        for (int b = 0; b < RS_MAX_BANDS; b++)
        {
            ok &= (s->tmp[b] = malloc(sizeof(uint32_t) * (size_t)src_w)) != NULL;
            ok &= (s->tmpl[b] = malloc(sizeof(uint64_t) * (size_t)src_w)) != NULL;
        }
        if (!ok) {
            rs_free(s);
            return -1;
        }
        for (int x = 0; x < src_w; x++)
            s->run_x0[x] = -1;
        for (int ix = 0; ix < s->img_w; ix++) {
            int a = s->fx_src[ix];
            if (s->fx_w[ix])
                s->seam_w[a] = s->fx_w[ix];     /* last column of a's run */
            else {
                if (s->run_x0[a] < 0)
                    s->run_x0[a] = ix;
                s->run_n[a]++;
            }
        }
        for (int x = 0; x < src_w; x++)
            if (s->run_n[x] > s->run_max)
                s->run_max = s->run_n[x];
        for (int x = 0; x < src_w; x++)         /* (a pixel narrower than */
            if (s->run_x0[x] < 0)               /*  a screen pixel: none here) */
                s->run_x0[x] = x > 0 ? s->run_x0[x - 1] + s->run_n[x - 1] + (s->seam_w[x - 1] != 0) : 0;
    }

    s->row_off = malloc(sizeof(int32_t) * (size_t)phys_h);
    s->col_off = malloc(sizeof(int32_t) * (size_t)phys_w);
    int ok = s->row_off && s->col_off;
    for (int b = 0; b < RS_MAX_BANDS; b++) {
        /* (rotated filtered panels build image rows here: up to phys_h) */
        size_t n = (size_t)(phys_w > phys_h ? phys_w : phys_h) + 4;  /* (+ hexpand's extras) */
        ok &= (s->line[b] = malloc(sizeof(uint32_t) * n)) != NULL;
        ok &= (s->line2[b] = malloc(sizeof(uint32_t) * n)) != NULL;
    }
    s->bands = 1;
    if (!ok) {
        rs_free(s);
        return -1;
    }

    /* Physical -> logical, per rotation (lw/lh = logical size):
     *   0  : lx = px,          ly = py
     *   90 : lx = py,          ly = lh - 1 - px   (clockwise)
     *   180: lx = lw - 1 - px, ly = lh - 1 - py
     *   270: lx = lw - 1 - py, ly = px            (counter-clockwise)
     */
    for (int py = 0; py < phys_h; py++) {
        int v;
        switch (rot) {
        case RS_ROTATE_0:
            v = log_to_src(py, s->off_y, s->scale_y, src_h);
            s->row_off[py] = v < 0 ? -1 : v * src_w;
            break;
        case RS_ROTATE_180:
            v = log_to_src(s->log_h - 1 - py, s->off_y, s->scale_y, src_h);
            s->row_off[py] = v < 0 ? -1 : v * src_w;
            break;
        case RS_ROTATE_90:
            s->row_off[py] = log_to_src(py, s->off_x, s->scale_x, src_w);
            break;
        default: /* 270 */
            s->row_off[py] = log_to_src(s->log_w - 1 - py, s->off_x,
                                        s->scale_x, src_w);
            break;
        }
    }

    s->span_x0 = phys_w;
    s->span_x1 = 0;
    for (int px = 0; px < phys_w; px++) {
        int v;
        switch (rot) {
        case RS_ROTATE_0:
            v = log_to_src(px, s->off_x, s->scale_x, src_w);
            s->col_off[px] = v;
            break;
        case RS_ROTATE_180:
            v = log_to_src(s->log_w - 1 - px, s->off_x, s->scale_x, src_w);
            s->col_off[px] = v;
            break;
        case RS_ROTATE_90:
            v = log_to_src(s->log_h - 1 - px, s->off_y, s->scale_y, src_h);
            s->col_off[px] = v < 0 ? -1 : v * src_w;
            break;
        default: /* 270 */
            v = log_to_src(px, s->off_y, s->scale_y, src_h);
            s->col_off[px] = v < 0 ? -1 : v * src_w;
            break;
        }
        if (s->col_off[px] >= 0) {
            if (px < s->span_x0)
                s->span_x0 = px;
            s->span_x1 = px + 1;
        }
    }
    return 0;
}

void rs_free(rs_scaler *s)
{
    free(s->row_off);
    free(s->col_off);
    for (int b = 0; b < RS_MAX_BANDS; b++) {
        free(s->line[b]);
        free(s->line2[b]);
        free(s->tmp[b]);
        free(s->tmpl[b]);
        s->line[b] = s->line2[b] = s->tmp[b] = NULL;
        s->tmpl[b] = NULL;
    }
    free(s->fx_src);
    free(s->fy_src);
    free(s->fx_w);
    free(s->fy_w);
    free(s->frame);
    free(s->run_x0);
    free(s->run_n);
    free(s->seam_w);
    s->run_x0 = s->run_n = NULL;
    s->seam_w = NULL;
    s->row_off = s->col_off = s->fx_src = s->fy_src = NULL;
    s->frame = NULL;
    s->ov = NULL;
    s->fx_w = s->fy_w = NULL;
}

/* ---------------------------------------------------------------- overlay */

static void dim_build(void);

void rs_set_overlay(rs_scaler *s, const uint32_t *ov, int w, int h)
{
    if (!ov || w <= 0 || h <= 0) {
        s->ov = NULL;
        return;
    }
    dim_build();
    s->ov_stride = w;
    if (w > s->img_w)
        w = s->img_w;
    if (h > s->img_h)
        h = s->img_h;
    s->ov = ov;
    s->ov_w = w;
    s->ov_h = h;
}

/* The overlay's top-left corner in the player's frame. */
static inline int ov_x0(const rs_scaler *s) { return s->off_x + s->img_w - s->ov_w; }
static inline int ov_y0(const rs_scaler *s) { return s->off_y; }

/* Premultiplied "over": overlay RGB plus the background scaled by 1 - A.
 * The background's scaling comes from a table per alpha: exact
 * (x * (255 - A) / 255) without three divisions per pixel, which cost the
 * Pi ~1.8 ms a frame for the stats panel. Opaque and transparent pixels
 * skip it altogether. Built whole when the first overlay is set (on the
 * caller's thread: the bands only read it). */
static uint8_t dim_tab[256][256];
static int dim_built;

static void dim_build(void)
{
    if (dim_built)
        return;
    for (unsigned a = 0; a < 256; a++)
        for (unsigned v = 0; v < 256; v++)
            dim_tab[a][v] = (uint8_t)(v * (255 - a) / 255);
    dim_built = 1;
}

static inline const uint8_t *dim_for(unsigned a)
{
    return dim_tab[a];
}

static inline uint32_t ov_over(uint32_t bg, uint32_t o, const uint8_t *dim)
{
    unsigned r = ((o >> 16) & 255) + dim[(bg >> 16) & 255];
    unsigned g = ((o >> 8) & 255) + dim[(bg >> 8) & 255];
    unsigned b = (o & 255) + dim[bg & 255];
    return (bg & 0xff000000u) | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 |
           (b > 255 ? 255 : b);
}

/* The stats panel's backdrop: 3/8 of the background, all three channels
 * at once (two shifts, two masks, an add). */
static inline uint32_t ov_backdrop(uint32_t b)
{
    return (b & 0xff000000u) | (((b >> 2) & 0x3f3f3fu) + ((b >> 3) & 0x1f1f1fu));
}

static inline uint32_t ov_blend(uint32_t bg, uint32_t o)
{
    unsigned a = o >> 24;
    if (a == 0)
        return bg;
    if (a == 255)
        return (bg & 0xff000000u) | (o & 0xffffffu);
    if (o == RS_OV_BACKDROP)
        return ov_backdrop(bg);
    return ov_over(bg, o, dim_for(a));
}

/* Blend the overlay's row for logical row ly into `line`, whose element 0
 * is logical column lx0. */
static void ov_row(const rs_scaler *s, int ly, uint32_t *line, int lx0)
{
    int oy = ly - ov_y0(s);
    if (!s->ov || oy < 0 || oy >= s->ov_h)
        return;
    const uint32_t *o = s->ov + (size_t)oy * s->ov_stride;
    uint32_t *d = line + (ov_x0(s) - lx0);
    unsigned last_a = 256;
    const uint8_t *dim = NULL;
    for (int x = 0; x < s->ov_w; x++) {
        uint32_t ox = o[x];
        unsigned a = ox >> 24;
        if (a == 255)
            d[x] = (d[x] & 0xff000000u) | (ox & 0xffffffu);
        else if (ox == RS_OV_BACKDROP)
            d[x] = ov_backdrop(d[x]);
        else if (a) {
            if (a != last_a) {          /* (the panel uses one alpha) */
                dim = dim_for(a);
                last_a = a;
            }
            d[x] = ov_over(d[x], ox, dim);
        }
    }
}

/* Rotated panels with whole-number scaling write straight to the screen:
 * blend the overlay there afterwards (reads back the panel's pixels). */
static void ov_post(const rs_scaler *s, uint32_t *dst, size_t pitch)
{
    if (!s->ov || s->rotation == RS_ROTATE_0)
        return;
    for (int oy = 0; oy < s->ov_h; oy++)
        for (int ox = 0; ox < s->ov_w; ox++) {
            uint32_t o = s->ov[(size_t)oy * s->ov_stride + ox];
            if (!(o >> 24))
                continue;
            int lx = ov_x0(s) + ox, ly = ov_y0(s) + oy, px, py;
            switch (s->rotation) {
            case RS_ROTATE_90:  px = s->log_h - 1 - ly; py = lx; break;
            case RS_ROTATE_180: px = s->log_w - 1 - lx; py = s->log_h - 1 - ly; break;
            default:            px = ly; py = s->log_w - 1 - lx; break;   /* 270 */
            }
            uint32_t *p = (uint32_t *)((uint8_t *)dst + (size_t)py * pitch) + px;
            *p = ov_blend(*p, o);
        }
}

/* ------------------------------------------------------------ the bands */

/* Scaling writes ~1.5-2 million screen pixels a frame (the Pi spends most
 * of its time on the stores into the uncached scanout buffer and on the
 * area filter) while three of the Pi's four cores sit idle. So each frame
 * is cut into horizontal bands done at once: band 0 on the caller's
 * thread, the others on helper threads that live for the whole run and
 * sleep between frames. Every band has its own row buffers; a band only
 * reads shared tables and writes its own rows, so the result is the same
 * whatever the band count. */

typedef struct {
    uint32_t *dst;
    size_t pitch;
    const uint16_t *src16;
    const uint32_t *pal;
    const uint32_t *src32;
} blit_args;

typedef void (*band_fn)(const rs_scaler *s, int b, int nb, const blit_args *a);

static struct {
    pthread_mutex_t m;
    pthread_cond_t go, done;
    int helpers;                /* started */
    unsigned gen;               /* bumped per job */
    int pending;                /* helper bands still running */
    band_fn fn;
    const rs_scaler *s;
    const blit_args *a;
    int nb;
    pthread_t th[RS_MAX_BANDS - 1];
    clockid_t clk[RS_MAX_BANDS - 1];
    unsigned start_gen[RS_MAX_BANDS - 1];   /* the job count when started */
} P = { .m = PTHREAD_MUTEX_INITIALIZER, .go = PTHREAD_COND_INITIALIZER,
        .done = PTHREAD_COND_INITIALIZER };

static void *helper(void *arg)
{
    int me = (int)(intptr_t)arg + 1;    /* the band this helper draws */
    pthread_mutex_lock(&P.m);
    /* (not P.gen now: a job may have been posted before this thread ran) */
    unsigned seen = P.start_gen[me - 1];
    for (;;) {
        while (P.gen == seen)
            pthread_cond_wait(&P.go, &P.m);
        seen = P.gen;
        if (me >= P.nb)
            continue;                   /* not needed for this job */
        band_fn fn = P.fn;
        const rs_scaler *s = P.s;
        const blit_args *a = P.a;
        int nb = P.nb;
        pthread_mutex_unlock(&P.m);
        fn(s, me, nb, a);
        pthread_mutex_lock(&P.m);
        if (--P.pending == 0)
            pthread_cond_signal(&P.done);
    }
    return NULL;
}

int rs_set_bands(rs_scaler *s, int n)
{
    if (n < 1)
        n = 1;
    if (n > RS_MAX_BANDS)
        n = RS_MAX_BANDS;
    pthread_mutex_lock(&P.m);
    while (P.helpers < n - 1) {
        int k = P.helpers;
        P.start_gen[k] = P.gen;
        if (pthread_create(&P.th[k], NULL, helper, (void *)(intptr_t)k) != 0)
            break;
        if (pthread_getcpuclockid(P.th[k], &P.clk[k]) != 0)
            P.clk[k] = (clockid_t)-1;
        P.helpers++;
    }
    if (n > P.helpers + 1)
        n = P.helpers + 1;
    pthread_mutex_unlock(&P.m);
    s->bands = n;
    return n;
}

int rs_bands_from_env(void)
{
    const char *e = getenv("RQUAKE_SCALE_BANDS");
    int n = e && *e ? atoi(e) : (int)sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : n > RS_MAX_BANDS ? RS_MAX_BANDS : n;
}

double rs_helper_cpu(void)
{
    double t = 0;
    pthread_mutex_lock(&P.m);
    for (int k = 0; k < P.helpers; k++) {
        struct timespec ts;
        if (P.clk[k] != (clockid_t)-1 && clock_gettime(P.clk[k], &ts) == 0)
            t += ts.tv_sec + ts.tv_nsec * 1e-9;
    }
    pthread_mutex_unlock(&P.m);
    return t;
}

/* Run fn over every band; returns when all are done. */
static void run_bands(const rs_scaler *s, band_fn fn, const blit_args *a)
{
    int nb = s->bands;
    if (nb <= 1) {
        fn(s, 0, 1, a);
        return;
    }
    pthread_mutex_lock(&P.m);
    P.fn = fn;
    P.s = s;
    P.a = a;
    P.nb = nb;
    P.pending = nb - 1;
    P.gen++;
    pthread_cond_broadcast(&P.go);
    pthread_mutex_unlock(&P.m);
    fn(s, 0, nb, a);
    pthread_mutex_lock(&P.m);
    while (P.pending > 0)
        pthread_cond_wait(&P.done, &P.m);
    pthread_mutex_unlock(&P.m);
}

/* Band b of nb over n items: [*lo, *hi). */
static inline void band(int n, int b, int nb, int *lo, int *hi)
{
    *lo = (int)((long)n * b / nb);
    *hi = (int)((long)n * (b + 1) / nb);
}

/* ------------------------------------------------------- filtered blits */

/* A colour in linear light, all three channels in one 64-bit word: blue
 * in bits 0-20, green 21-41, red 42-62. A channel is 12 bits, and a blend
 * of two at weights summing to 256 stays under 2^20, so one multiply-add
 * of the words blends all three channels with no carry between them. */
#define LIN_G 21
#define LIN_R 42

static inline uint64_t lin_of(uint32_t c)
{
    return (uint64_t)s2l[(c >> 16) & 255] << LIN_R | (uint64_t)s2l[(c >> 8) & 255] << LIN_G |
           s2l[c & 255];
}

/* The blend of c0 (alpha kept) and c1, w/256 of c1, in linear light. */
static inline uint32_t mix(uint32_t c0, uint64_t l0, uint64_t l1, unsigned w)
{
    uint64_t m = l0 * (256 - w) + l1 * w;
    return (c0 & 0xff000000u) | (uint32_t)l2s[(m >> (LIN_R + 8)) & 0xfff] << 16 |
           (uint32_t)l2s[(m >> (LIN_G + 8)) & 0xfff] << 8 | l2s[(m >> 8) & 0xfff];
}

/* Expand one source row (display colours and their linear values, src_w
 * pixels) to the image's width: each source pixel is a run of copies,
 * then (where its right edge falls inside a screen pixel) one seam pixel
 * mixing it with the next. */
static void hexpand(const rs_scaler *s, const uint32_t *row, const uint64_t *lin, uint32_t *out)
{
    if (s->run_max <= 4) {
        /* (the usual case, 1080p: runs of 1-2 or 3-4) four stores, then
         * the seam or the next run lands on the extras; the row buffers
         * have room past the end for them */
        for (int x = 0; x < s->src_w; x++) {
            uint32_t c = row[x];
            uint32_t *o = out + s->run_x0[x];
            o[0] = c;
            o[1] = c;
            o[2] = c;
            o[3] = c;
            if (s->seam_w[x])
                o[s->run_n[x]] = row[x + 1] == c ? c : mix(c, lin[x], lin[x + 1], s->seam_w[x]);
        }
        return;
    }
    for (int x = 0; x < s->src_w; x++) {
        uint32_t c = row[x];
        uint32_t *o = out + s->run_x0[x];
        for (int k = s->run_n[x]; k > 0; k--)
            *o++ = c;
        if (s->seam_w[x])
            *o = row[x + 1] == c ? c : mix(c, lin[x], lin[x + 1], s->seam_w[x]);
    }
}

/* Source row r, expanded, into out. */
static void expand_src_row(const rs_scaler *s, int b, int r, uint32_t *out, const blit_args *a)
{
    uint32_t *tmp = s->tmp[b];
    uint64_t *lin = s->tmpl[b];
    if (a->src16) {
        const uint16_t *row = a->src16 + (size_t)r * s->src_w;
        for (int x = 0; x < s->src_w; x++) {
            tmp[x] = a->pal[row[x]];
            lin[x] = lin_of(tmp[x]);
        }
    } else {
        const uint32_t *row = a->src32 + (size_t)r * s->src_w;
        for (int x = 0; x < s->src_w; x++) {
            tmp[x] = row[x];
            lin[x] = lin_of(row[x]);
        }
    }
    hexpand(s, tmp, lin, out);
}

/* Image row y. Rows with no seam are their expanded source row: built
 * into `cache` unless it already holds it (*built: the source row it
 * holds), since each is shown two or three times running. Seam rows mix
 * the two source rows first, at source width (640 mixes, not 1440), then
 * expand into `scratch`. Returns the row. */
static const uint32_t *image_row(const rs_scaler *s, int b, int y, uint32_t *cache,
                                 int *built, uint32_t *scratch, const blit_args *a)
{
    int r = s->fy_src[y];
    unsigned w = s->fy_w[y];
    if (!w) {
        if (*built != r) {
            expand_src_row(s, b, r, cache, a);
            *built = r;
        }
        return cache;
    }
    uint32_t *tmp = s->tmp[b];
    uint64_t *lin = s->tmpl[b];
    if (a->src16) {
        const uint16_t *p0 = a->src16 + (size_t)r * s->src_w, *p1 = p0 + s->src_w;
        for (int x = 0; x < s->src_w; x++) {
            uint32_t c0 = a->pal[p0[x]], c1 = a->pal[p1[x]];
            tmp[x] = c0 == c1 ? c0 : mix(c0, lin_of(c0), lin_of(c1), w);
            lin[x] = lin_of(tmp[x]);
        }
    } else {
        const uint32_t *p0 = a->src32 + (size_t)r * s->src_w, *p1 = p0 + s->src_w;
        for (int x = 0; x < s->src_w; x++) {
            uint32_t c0 = p0[x], c1 = p1[x];
            tmp[x] = c0 == c1 ? c0 : mix(c0, lin_of(c0), lin_of(c1), w);
            lin[x] = lin_of(tmp[x]);
        }
    }
    hexpand(s, tmp, lin, scratch);
    return scratch;
}

/* Unrotated: this band's image rows, straight to the screen. Rows are
 * built in cached RAM, then copied in one sequential run: the
 * destination is usually write-combined GPU memory. */
static void vpass_band(const rs_scaler *s, int b, int nb, const blit_args *a)
{
    int y0, y1, built = -1;
    band(s->img_h, b, nb, &y0, &y1);
    uint32_t *cache = s->line[b], *scratch = s->line2[b];
    for (int y = y0; y < y1; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)a->dst + (size_t)(s->off_y + y) * a->pitch);
        const uint32_t *p = image_row(s, b, y, cache, &built, scratch, a);
        int oy = s->off_y + y - ov_y0(s);
        if (s->ov && oy >= 0 && oy < s->ov_h) {
            if (p != scratch)       /* (the cache is reused: blend a copy) */
                memcpy(scratch, p, sizeof(uint32_t) * (size_t)s->img_w);
            ov_row(s, s->off_y + y, scratch, s->off_x);
            p = scratch;
        }
        memcpy(row + s->off_x, p, sizeof(uint32_t) * (size_t)s->img_w);
    }
}

/* Rotated panels: this band's image rows into the frame... */
static void vframe_band(const rs_scaler *s, int b, int nb, const blit_args *a)
{
    int y0, y1, built = -1;
    band(s->img_h, b, nb, &y0, &y1);
    for (int y = y0; y < y1; y++) {
        uint32_t *f = s->frame + (size_t)y * s->img_w;
        const uint32_t *p = image_row(s, b, y, s->line[b], &built, s->line2[b], a);
        memcpy(f, p, sizeof(uint32_t) * (size_t)s->img_w);
        ov_row(s, s->off_y + y, f, s->off_x);
    }
}

/* ...then this band's screen rows, from the frame (physical ->
 * logical as in rs_setup; only the image's pixels). */
static void rotate_band(const rs_scaler *s, int b, int nb, const blit_args *a)
{
    int p0, p1;
    band(s->phys_h, b, nb, &p0, &p1);
    for (int py = p0; py < p1; py++) {
        uint32_t *row = (uint32_t *)((uint8_t *)a->dst + (size_t)py * a->pitch);
        for (int px = 0; px < s->phys_w; px++) {
            int lx, ly;
            switch (s->rotation) {
            case RS_ROTATE_90:  lx = py; ly = s->log_h - 1 - px; break;
            case RS_ROTATE_180: lx = s->log_w - 1 - px; ly = s->log_h - 1 - py; break;
            default:            lx = s->log_w - 1 - py; ly = px; break;     /* 270 */
            }
            int ix = lx - s->off_x, iy = ly - s->off_y;
            if (ix >= 0 && ix < s->img_w && iy >= 0 && iy < s->img_h)
                row[px] = s->frame[(size_t)iy * s->img_w + ix];
        }
    }
}

static void filtered_out(const rs_scaler *s, const blit_args *a)
{
    if (s->rotation == RS_ROTATE_0) {
        run_bands(s, vpass_band, a);
        return;
    }
    run_bands(s, vframe_band, a);
    run_bands(s, rotate_band, a);
}

/* --------------------------------------------------------- integer blits */

/* This band's screen rows. Rows that repeat (the same source row) are
 * built once in the band's cached row, then copied. */
static void int_band(const rs_scaler *s, int b, int nb, const blit_args *a)
{
    const int x0 = s->span_x0, x1 = s->span_x1;
    const size_t span_bytes = sizeof(uint32_t) * (size_t)(x1 - x0);
    uint32_t *line = s->line[b], *line2 = s->line2[b];
    int32_t built = -1;             /* row_off value currently held in line */
    int p0, p1;
    band(s->phys_h, b, nb, &p0, &p1);
    for (int py = p0; py < p1; py++) {
        int32_t ro = s->row_off[py];
        if (ro < 0)
            continue;
        if (ro != built) {
            if (a->src16) {
                const uint16_t *base = a->src16 + ro;
                for (int px = x0; px < x1; px++)
                    line[px] = a->pal[base[s->col_off[px]]];
            } else {
                const uint32_t *base = a->src32 + ro;
                for (int px = x0; px < x1; px++)
                    line[px] = base[s->col_off[px]];
            }
            built = ro;
        }
        /* The destination is usually write-combined GPU memory: write it
         * strictly sequentially and never read it back. */
        uint32_t *row = (uint32_t *)((uint8_t *)a->dst + (size_t)py * a->pitch);
        const uint32_t *out = line;
        if (s->ov && s->rotation == RS_ROTATE_0 && py >= ov_y0(s) &&
            py < ov_y0(s) + s->ov_h) {
            memcpy(line2 + x0, line + x0, span_bytes);   /* line is reused */
            ov_row(s, py, line2, 0);
            out = line2;
        }
        memcpy(row + x0, out + x0, span_bytes);
    }
}

static void blit(const rs_scaler *s, const blit_args *a)
{
    if (s->filtered) {
        filtered_out(s, a);
        return;
    }
    if (s->span_x1 <= s->span_x0)
        return;
    run_bands(s, int_band, a);
    ov_post(s, a->dst, a->pitch);
}

void rs_clear(const rs_scaler *s, uint32_t *dst, size_t pitch, uint32_t color)
{
    for (int y = 0; y < s->phys_h; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)dst + (size_t)y * pitch);
        for (int x = 0; x < s->phys_w; x++)
            row[x] = color;
    }
}

void rs_blit32(const rs_scaler *s, uint32_t *dst, size_t pitch, const uint32_t *src)
{
    blit_args a = { dst, pitch, NULL, NULL, src };
    blit(s, &a);
}

void rs_blit(const rs_scaler *s, uint32_t *dst, size_t pitch,
             const uint16_t *src, const uint32_t pal[RS_COLOURS])
{
    blit_args a = { dst, pitch, src, pal, NULL };
    blit(s, &a);
}

/* ------------------------------------------------------- for drm_chip.h */

/* The frame as it is, in true colour, in bands. */
static void expand_band(const rs_scaler *s, int b, int nb, const blit_args *a)
{
    int y0, y1;
    band(s->src_h, b, nb, &y0, &y1);
    for (int y = y0; y < y1; y++) {
        const uint16_t *p = a->src16 + (size_t)y * s->src_w;
        uint32_t *d = (uint32_t *)(void *)((uint8_t *)a->dst + (size_t)y * a->pitch);
        int x = 0;
        for (; x + 4 <= s->src_w; x += 4) {     /* (few, large stores: the memory isn't cached) */
            const uint32_t four[4] = { a->pal[p[x]], a->pal[p[x + 1]], a->pal[p[x + 2]], a->pal[p[x + 3]] };
            memcpy(d + x, four, sizeof(four));
        }
        for (; x < s->src_w; x++)
            d[x] = a->pal[p[x]];
    }
}

void rs_expand(const rs_scaler *s, uint32_t *dst, size_t pitch, const uint16_t *src, const uint32_t pal[RS_COLOURS])
{
    blit_args a = { .dst = dst, .pitch = pitch, .src16 = src, .pal = pal };
    if (s->src_w * s->src_h < 100000)   /* (waking the others would take longer) */
        expand_band(s, 0, 1, &a);
    else
        run_bands(s, expand_band, &a);
}

/* ---------------------------------------------------- other work for them */

/* (the game's drawing, r_jobs.c) */
static void (*job_fn)(int who);

static void job_band(const rs_scaler *s, int b, int nb, const blit_args *a)
{
    (void)s; (void)nb; (void)a;
    job_fn(b);
}

int rs_job_threads(void)
{
    return P.helpers + 1;
}

void rs_job_start(void (*fn)(int who), int threads)
{
    pthread_mutex_lock(&P.m);
    job_fn = fn;
    P.fn = job_band;
    P.s = NULL;
    P.a = NULL;
    P.nb = threads;
    P.pending = threads - 1;
    P.gen++;
    pthread_cond_broadcast(&P.go);
    pthread_mutex_unlock(&P.m);
}

void rs_job_finish(void)
{
    pthread_mutex_lock(&P.m);
    while (P.pending > 0)
        pthread_cond_wait(&P.done, &P.m);
    pthread_mutex_unlock(&P.m);
}
