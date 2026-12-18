/*
 * video_ppm.c - host-only stand-in for video_drm.c.
 *
 * Pretends to be a panel of RQUAKE_FAKE_PANEL=WxH (default 1200x1920, the
 * Touch Display 2 in its native portrait orientation) and writes frame
 * number RQUAKE_FAKE_FRAME (default 1) to RQUAKE_FAKE_OUT (default
 * frame.ppm). With RQUAKE_FAKE_EVERY=N it keeps going and writes every Nth
 * frame after that, RQUAKE_FAKE_COUNT (default 1) frames in total, and
 * RQUAKE_FAKE_OUT may then contain a %d for the frame number. After the
 * last frame it raises SIGTERM so the program exits cleanly. Lets the
 * whole video path be checked on a PC with no DRM device.
 *
 * RQUAKE_FAKE_VSYNC_HZ=60 makes each present wait for the next simulated
 * vertical blank, like a real panel with vsync, and RQUAKE_FAKE_STATS=1
 * prints frames per second and how many presented frames were exact
 * repeats of the previous one.
 */
#include "video.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "present_queue.h"

static struct {
    rs_scaler sc;
    uint32_t pal[256];
    uint32_t *fb;
    int frame, target, every, remaining;
    const char *out;
    int vsync_hz, stats, waited;
    long long next_vblank_ns;
    uint8_t *prev;              /* previous source frame, for repeat stats */
    int stat_frames, stat_repeats;
    long long stat_start_ns;
    int buffered;               /* frames go through present_queue */
    rs_fit fit;
    const uint32_t *ov;
    int ow, oh;
} P;

static void show_frame(const uint8_t *src, const uint32_t pal[256],
                       const uint32_t *ov, int ow, int oh);

void rv_default_config(rv_config *cfg, int src_w, int src_h)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->src_w = src_w;
    cfg->src_h = src_h;
    cfg->rotation = -1;
    cfg->fit = RS_FIT_ASPECT_4_3;
    const char *e;
    if ((e = getenv("RQUAKE_ROTATE")) && *e)
        cfg->rotation = atoi(e);
    if ((e = getenv("RQUAKE_FIT")) && *e)
        cfg->fit = strcmp(e, "square") == 0 ? RS_FIT_SQUARE
                 : strcmp(e, "native") == 0 ? RS_FIT_NATIVE : RS_FIT_ASPECT_4_3;
}

int rv_init(const rv_config *cfg)
{
    int pw = 1200, ph = 1920;
    const char *e = getenv("RQUAKE_FAKE_PANEL");
    if (e)
        sscanf(e, "%dx%d", &pw, &ph);
    P.target = (e = getenv("RQUAKE_FAKE_FRAME")) ? atoi(e) : 1;
    P.out = (e = getenv("RQUAKE_FAKE_OUT")) ? e : "frame.ppm";
    P.every = (e = getenv("RQUAKE_FAKE_EVERY")) ? atoi(e) : 0;
    P.vsync_hz = (e = getenv("RQUAKE_FAKE_VSYNC_HZ")) ? atoi(e) : 0;
    P.stats = (e = getenv("RQUAKE_FAKE_STATS")) ? atoi(e) : 0;
    P.prev = calloc((size_t)cfg->src_w * cfg->src_h, 1);
    P.remaining = (e = getenv("RQUAKE_FAKE_COUNT")) ? atoi(e) : 1;
    if (P.remaining < 1)
        P.remaining = 1;
    int rot = cfg->rotation < 0 ? (ph > pw ? 90 : 0) : cfg->rotation;
    P.fit = cfg->fit;
    if (rs_setup(&P.sc, cfg->src_w, cfg->src_h, pw, ph, (rs_rotation)rot,
                 cfg->fit) < 0)
        return -1;
    P.fb = calloc((size_t)pw * ph, 4);
    if (!P.fb)
        return -1;
    rs_clear(&P.sc, P.fb, (size_t)pw * 4, 0xff000000u);
    if (cfg->buffered) {
        int n = rs_bands_from_env();
        rs_set_bands(&P.sc, n > 1 ? n - 1 : 1);
        P.buffered = pq_start(show_frame, cfg->src_w, cfg->src_h) == 0;
    } else
        rs_set_bands(&P.sc, rs_bands_from_env());
    if (P.buffered)
        fprintf(stderr, "video_ppm: buffered (scaling on a presenter thread)\n");
    return 0;
}

void rv_get_info(rv_info *i)
{
    memset(i, 0, sizeof(*i));
    i->phys_w = P.sc.phys_w; i->phys_h = P.sc.phys_h; i->refresh_hz = 60;
    i->log_w = P.sc.log_w; i->log_h = P.sc.log_h;
    i->scale_x = P.sc.scale_x; i->scale_y = P.sc.scale_y;
    i->off_x = P.sc.off_x; i->off_y = P.sc.off_y;
    i->img_w = P.sc.img_w; i->img_h = P.sc.img_h; i->filtered = P.sc.filtered;
    i->rotation = P.sc.rotation;
    snprintf(i->connector, sizeof(i->connector), "FAKE-1");
    i->refresh_mhz = (P.vsync_hz > 0 ? P.vsync_hz : 60) * 1000;
    i->preferred = 1;
    i->modes = 1;
    i->vsync = P.vsync_hz > 0;
    snprintf(i->monitor, sizeof(i->monitor), "PPM FILES");
}

void rv_set_palette(const uint8_t rgb[768])
{
    for (int i = 0; i < 256; i++)
        P.pal[i] = 0xff000000u | (uint32_t)rgb[i * 3] << 16 |
                   (uint32_t)rgb[i * 3 + 1] << 8 | rgb[i * 3 + 2];
}

static long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Sleep until the next simulated vertical blank (RQUAKE_FAKE_VSYNC_HZ). */
static void wait_vblank(void)
{
    if (P.vsync_hz <= 0)
        return;
    long long period = 1000000000LL / P.vsync_hz, t = now_ns();
    if (P.next_vblank_ns <= t)
        P.next_vblank_ns = t + period;
    struct timespec ts = { P.next_vblank_ns / 1000000000LL,
                           P.next_vblank_ns % 1000000000LL };
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    P.next_vblank_ns += period;
}

void rv_wait_ready(void)
{
    if (P.buffered)
        return;         /* the presenter waits for the "screen" */
    if (!P.waited) {
        wait_vblank();
        P.waited = 1;
    }
}

static void output_frame(void);

void rv_present(const uint8_t *src)
{
    size_t n = (size_t)P.sc.src_w * P.sc.src_h;

    if (P.stats && P.prev) {
        long long t = now_ns();
        if (!P.stat_start_ns)
            P.stat_start_ns = t;
        P.stat_frames++;
        if (memcmp(P.prev, src, n) == 0)
            P.stat_repeats++;
        memcpy(P.prev, src, n);
        if (t - P.stat_start_ns >= 1000000000LL) {
            fprintf(stderr, "video_ppm: %.1f fps, %d of %d frames were "
                    "repeats\n", P.stat_frames * 1e9 / (t - P.stat_start_ns),
                    P.stat_repeats, P.stat_frames);
            P.stat_frames = P.stat_repeats = 0;
            P.stat_start_ns = t;
        }
    }
    if (P.buffered) {
        pq_submit(src, P.pal, P.ov, P.ow, P.oh);
        return;
    }
    if (!P.waited)                      /* caller didn't rv_wait_ready() */
        wait_vblank();
    P.waited = 0;
    rs_blit(&P.sc, P.fb, (size_t)P.sc.phys_w * 4, src, P.pal);
    output_frame();
}

/* Buffered: one frame, on the presenter thread. */
static void show_frame(const uint8_t *src, const uint32_t pal[256],
                       const uint32_t *ov, int ow, int oh)
{
    wait_vblank();
    rs_set_overlay(&P.sc, ov, ow, oh);
    rs_blit(&P.sc, P.fb, (size_t)P.sc.phys_w * 4, src, pal);
    output_frame();
}

void rv_present32(const uint32_t *src)
{
    pq_drain();
    if (!P.waited)
        wait_vblank();
    P.waited = 0;
    rs_blit32(&P.sc, P.fb, (size_t)P.sc.phys_w * 4, src);
    output_frame();
}

/* Write the frame out if it is one of those asked for. */
static void output_frame(void)
{
    if (++P.frame != P.target || P.remaining <= 0)
        return;
    char path[512];
    snprintf(path, sizeof(path), P.out, P.frame);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", P.sc.phys_w, P.sc.phys_h);
        for (int i = 0; i < P.sc.phys_w * P.sc.phys_h; i++) {
            uint8_t rgb[3] = { P.fb[i] >> 16, P.fb[i] >> 8, P.fb[i] };
            fwrite(rgb, 1, 3, f);
        }
        fclose(f);
        fprintf(stderr, "video_ppm: wrote frame %d to %s\n", P.frame, path);
    }
    if (--P.remaining > 0 && P.every > 0)
        P.target += P.every;
    else
        raise(SIGTERM);
}

void rv_shutdown(void)
{
    pq_stop();
    P.buffered = 0;
    rs_free(&P.sc);
    free(P.fb);
    free(P.prev);
    P.fb = NULL;
    P.prev = NULL;
}

static rv_timing PT;

void rv_set_overlay(const uint32_t *ov, int w, int h)
{
    if (P.buffered) {
        P.ov = ov;
        P.ow = w;
        P.oh = h;
        return;
    }
    rs_set_overlay(&P.sc, ov, w, h);
}

void rv_get_timing(rv_timing *t)
{
    *t = PT;    /* (the fake panel doesn't time anything) */
    t->helper_cpu = rs_helper_cpu();
    t->bands = P.sc.bands;
    if (P.buffered) {
        t->wait_present = pq_wait_time();
        t->helper_cpu += pq_presenter_cpu();
        t->bands = P.sc.bands + 1;
        t->buffered = 1;
    }
}

int rv_resize(int src_w, int src_h, int fit)
{
    rs_fit f = fit >= 0 ? (rs_fit)fit : P.fit;
    rs_scaler n;
    if (rs_setup(&n, src_w, src_h, P.sc.phys_w, P.sc.phys_h, P.sc.rotation, f) < 0)
        return -1;
    int buffered = P.buffered, bands = P.sc.bands;
    pq_stop();
    P.buffered = 0;
    rs_free(&P.sc);
    P.sc = n;
    P.fit = f;
    P.ov = NULL;
    rs_set_bands(&P.sc, bands);
    free(P.prev);
    P.prev = calloc((size_t)src_w * src_h, 1);
    rs_clear(&P.sc, P.fb, (size_t)P.sc.phys_w * 4, 0xff000000u);
    if (buffered)
        P.buffered = pq_start(show_frame, src_w, src_h) == 0;
    return 0;
}

void rv_set_vsync(int on)
{
    (void)on;   /* (the fake panel's pacing is RQUAKE_FAKE_VSYNC_HZ) */
}
