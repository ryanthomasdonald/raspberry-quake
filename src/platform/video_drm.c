/*
 * video_drm.c - DRM/KMS backend for video.h.
 *
 * On a Raspberry Pi 5 the display pipeline is driven by the vc4 KMS driver
 * (/dev/dri/card*). The V3D GPU shows up as a separate render-only device,
 * so we probe cards until we find one with a connected connector.
 */
#define _GNU_SOURCE
#include "video.h"
#include "modepick.h"
#include "present_queue.h"
#include <pthread.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

typedef struct {
    uint32_t handle, fb_id, pitch;
    uint64_t size;
    uint32_t *map;
} dumb_buf;

static struct {
    int fd;
    uint32_t conn_id, crtc_id;
    drmModeModeInfo mode;
    drmModeCrtc *saved_crtc;
    dumb_buf buf[2];
    int back;            /* index of the buffer we draw into next */
    int flip_pending;
    int vsync;
    rs_scaler sc;
    const uint32_t *pal;        /* RS_COLOURS of them */
    char conn_name[32];
    char monitor[16];           /* from the display's EDID */
    int modes;
    int buffered;               /* frames go through present_queue */
    rs_fit fit;
    const uint32_t *ov;         /* buffered: the overlay, for pq_submit */
    int ow, oh;
} V = { .fd = -1 };

static void show_frame(const uint16_t *src, const uint32_t *pal,
                       const uint32_t *ov, int ow, int oh);

static const char *conn_type_name(uint32_t t)
{
    switch (t) {
    case DRM_MODE_CONNECTOR_DSI:   return "DSI";
    case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A";
    case DRM_MODE_CONNECTOR_DPI:   return "DPI";
    case DRM_MODE_CONNECTOR_Composite: return "Composite";
    case DRM_MODE_CONNECTOR_VIRTUAL:   return "Virtual";
    default: return "Unknown";
    }
}

void rv_default_config(rv_config *cfg, int src_w, int src_h)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->src_w = src_w;
    cfg->src_h = src_h;
    cfg->rotation = -1;
    cfg->fit = RS_FIT_ASPECT_4_3;
    cfg->vsync = 1;

    const char *e;
    if ((e = getenv("RQUAKE_ROTATE")) && *e)
        cfg->rotation = atoi(e);
    if ((e = getenv("RQUAKE_FIT")) && *e)
        cfg->fit = strcmp(e, "square") == 0 ? RS_FIT_SQUARE
                 : strcmp(e, "native") == 0 ? RS_FIT_NATIVE : RS_FIT_ASPECT_4_3;
    if ((e = getenv("RQUAKE_VSYNC")) && *e)
        cfg->vsync = atoi(e) != 0;
    if ((e = getenv("RQUAKE_DRM_DEVICE")) && *e)
        cfg->device = e;
}

/* The display's name from its EDID (the "monitor name" descriptor), for
 * the stats panel; "" when it has none. */
static void read_monitor_name(int fd, drmModeConnector *c, char *out, size_t n)
{
    out[0] = 0;
    drmModeObjectProperties *props =
        drmModeObjectGetProperties(fd, c->connector_id, DRM_MODE_OBJECT_CONNECTOR);
    if (!props)
        return;
    for (uint32_t i = 0; i < props->count_props && !out[0]; i++) {
        drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);
        if (!p)
            continue;
        if (strcmp(p->name, "EDID") == 0 && (p->flags & DRM_MODE_PROP_BLOB)) {
            drmModePropertyBlobRes *b = drmModeGetPropertyBlob(fd, (uint32_t)props->prop_values[i]);
            if (b && b->length >= 128) {
                const uint8_t *e = b->data;
                /* four 18-byte descriptors from byte 54; 0xFC: the name */
                for (int d = 54; d <= 108 && !out[0]; d += 18)
                    if (!e[d] && !e[d + 1] && e[d + 3] == 0xFC) {
                        size_t k = 0;
                        for (int j = d + 5; j < d + 18 && e[j] != 0x0A && k + 1 < n; j++)
                            out[k++] = (char)(e[j] >= 32 && e[j] < 127 ? e[j] : ' ');
                        while (k && out[k - 1] == ' ')
                            k--;
                        out[k] = 0;
                    }
            }
            if (b)
                drmModeFreePropertyBlob(b);
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
}

/* Pick a connected connector, preferring DSI (the built-in panel) over
 * HDMI, and its preferred (native) mode. */
static int find_output(int fd, drmModeRes *res)
{
    drmModeConnector *best = NULL;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c)
            continue;
        if (c->connection != DRM_MODE_CONNECTED || c->count_modes == 0) {
            drmModeFreeConnector(c);
            continue;
        }
        if (!best || (c->connector_type == DRM_MODE_CONNECTOR_DSI &&
                      best->connector_type != DRM_MODE_CONNECTOR_DSI)) {
            if (best)
                drmModeFreeConnector(best);
            best = c;
        } else {
            drmModeFreeConnector(c);
        }
    }
    if (!best)
        return -1;

    /* the preferred mode, unless it's 4K-class or below 50 Hz (see
     * modepick.h); RQUAKE_MODE=WxH overrides */
    mp_mode *mm = calloc((size_t)best->count_modes, sizeof(*mm));
    int m = 0;
    if (mm) {
        for (int i = 0; i < best->count_modes; i++) {
            mm[i].w = best->modes[i].hdisplay;
            mm[i].h = best->modes[i].vdisplay;
            mm[i].hz = (int)best->modes[i].vrefresh;
            mm[i].preferred = (best->modes[i].type & DRM_MODE_TYPE_PREFERRED) != 0;
        }
        m = mp_pick(mm, best->count_modes, getenv("RQUAKE_MODE"));
        if (m < 0)
            m = 0;
        if (!mm[m].preferred)
            fprintf(stderr, "video: using %dx%d@%d instead of the preferred mode\n",
                    mm[m].w, mm[m].h, mm[m].hz);
        free(mm);
    }
    V.mode = best->modes[m];
    V.conn_id = best->connector_id;
    V.modes = best->count_modes;
    read_monitor_name(fd, best, V.monitor, sizeof(V.monitor));
    snprintf(V.conn_name, sizeof(V.conn_name), "%s-%u",
             conn_type_name(best->connector_type), best->connector_type_id);

    /* Find a CRTC this connector can drive: try the current encoder first,
     * then any encoder/CRTC combination that is compatible. */
    V.crtc_id = 0;
    if (best->encoder_id) {
        drmModeEncoder *enc = drmModeGetEncoder(fd, best->encoder_id);
        if (enc) {
            V.crtc_id = enc->crtc_id;
            drmModeFreeEncoder(enc);
        }
    }
    for (int e = 0; !V.crtc_id && e < best->count_encoders; e++) {
        drmModeEncoder *enc = drmModeGetEncoder(fd, best->encoders[e]);
        if (!enc)
            continue;
        for (int c = 0; c < res->count_crtcs; c++)
            if (enc->possible_crtcs & (1u << c)) {
                V.crtc_id = res->crtcs[c];
                break;
            }
        drmModeFreeEncoder(enc);
    }
    drmModeFreeConnector(best);
    return V.crtc_id ? 0 : -1;
}

static int g_quiet; /* suppress probe diagnostics while still retrying */

/* Open a card that can drive a connected display. On failure, explain why
 * on stderr: these messages are what you see on screen when it goes wrong. */
static int open_card(const char *path, int quiet_if_missing)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (!g_quiet && (errno != ENOENT || !quiet_if_missing))
            fprintf(stderr, "video: %s: %s\n", path, strerror(errno));
        return -1;
    }
    const char *why = NULL;
    uint64_t has_dumb = 0;
    drmModeRes *res = NULL;
    drmVersionPtr ver = drmGetVersion(fd);

    if (drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &has_dumb) < 0 || !has_dumb)
        why = "no scanout (dumb) buffers - render-only GPU node";
    else if (!(res = drmModeGetResources(fd)))
        why = "no display (KMS) resources";
    else if (find_output(fd, res) < 0)
        why = "no connected display on any connector";

    if (why && !g_quiet)
        fprintf(stderr, "video: %s (%s): %s\n", path,
                ver ? ver->name : "?", why);
    if (ver)
        drmFreeVersion(ver);
    if (res)
        drmModeFreeResources(res);
    if (why) {
        close(fd);
        return -1;
    }
    return fd;
}

static int create_buf(dumb_buf *b, int w, int h)
{
    struct drm_mode_create_dumb creq = { .width = w, .height = h, .bpp = 32 };
    if (drmIoctl(V.fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0)
        return -1;
    b->handle = creq.handle;
    b->pitch = creq.pitch;
    b->size = creq.size;

    uint32_t handles[4] = { b->handle }, pitches[4] = { b->pitch },
             offsets[4] = { 0 };
    if (drmModeAddFB2(V.fd, w, h, DRM_FORMAT_XRGB8888, handles, pitches,
                      offsets, &b->fb_id, 0) < 0)
        return -1;

    struct drm_mode_map_dumb mreq = { .handle = b->handle };
    if (drmIoctl(V.fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0)
        return -1;
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, V.fd,
                  mreq.offset);
    if (b->map == MAP_FAILED) {
        b->map = NULL;
        return -1;
    }
    return 0;
}

static void destroy_buf(dumb_buf *b)
{
    if (b->map)
        munmap(b->map, b->size);
    if (b->fb_id)
        drmModeRmFB(V.fd, b->fb_id);
    if (b->handle) {
        struct drm_mode_destroy_dumb d = { .handle = b->handle };
        drmIoctl(V.fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
    }
    memset(b, 0, sizeof(*b));
}

#define CHIP_ENV "RQUAKE_HW_SCALE"
#define CHIP_WANTED 1
#define CHIP_PIXEL uint16_t
#include "drm_chip.h"

int rv_init(const rv_config *cfg)
{
    /* At boot the display driver may still be probing: on a Pi 4 the 3D
     * engine (v3d, render-only) can appear as card0 before the display
     * controller (vc4) is ready. Keep re-probing for up to
     * RQUAKE_DISPLAY_WAIT seconds (default 10), quietly except for the last
     * attempt, which explains what was found. */
    const char *e = getenv("RQUAKE_DISPLAY_WAIT");
    int attempts = ((e && *e) ? atoi(e) : 10) * 4 + 1;
    for (int a = 1; a <= attempts && V.fd < 0; a++) {
        int verbose = (a == attempts);
        if (!verbose)
            g_quiet = 1;
        if (cfg->device) {
            V.fd = open_card(cfg->device, 0);
        } else {
            char path[32];
            for (int i = 0; i < 8 && V.fd < 0; i++) {
                snprintf(path, sizeof(path), "/dev/dri/card%d", i);
                V.fd = open_card(path, 1);
            }
        }
        g_quiet = 0;
        if (V.fd < 0 && !verbose)
            usleep(250 * 1000);
        else if (V.fd >= 0 && a > 1)
            fprintf(stderr, "video: display ready after %.2fs\n",
                    (a - 1) * 0.25);
    }
    if (V.fd < 0) {
        if (access("/dev/dri", F_OK) != 0)
            fprintf(stderr, "video: /dev/dri does not exist: no display "
                    "driver is loaded (check 'dmesg' and 'lsmod')\n");
        fprintf(stderr, "video: no DRM device with a connected display\n");
        return -1;
    }

    int pw = V.mode.hdisplay, ph = V.mode.vdisplay;
    int rot = cfg->rotation;
    if (rot < 0)
        rot = ph > pw ? 90 : 0; /* portrait panel -> play in landscape */

    V.fit = cfg->fit;
    if (rs_setup(&V.sc, cfg->src_w, cfg->src_h, pw, ph, (rs_rotation)rot,
                 cfg->fit) < 0) {
        fprintf(stderr, "video: bad scaler setup (rotation %d)\n", rot);
        rv_shutdown();
        return -1;
    }
    if (cfg->buffered) {
        /* the caller draws on one core meanwhile: the presenter and its
         * helpers take the others */
        int n = rs_bands_from_env();
        rs_set_bands(&V.sc, n > 1 ? n - 1 : 1);
        V.buffered = pq_start(show_frame, cfg->src_w, cfg->src_h) == 0;
    } else
        rs_set_bands(&V.sc, rs_bands_from_env());
    printf("video: scaling in %d band(s)%s\n", V.sc.bands,
           V.buffered ? ", buffered (on a presenter thread)" : "");

    for (int i = 0; i < 2; i++) {
        if (create_buf(&V.buf[i], pw, ph) < 0) {
            fprintf(stderr, "video: dumb buffer: %s\n", strerror(errno));
            rv_shutdown();
            return -1;
        }
        rs_clear(&V.sc, V.buf[i].map, V.buf[i].pitch, 0xff000000u);
    }

    V.saved_crtc = drmModeGetCrtc(V.fd, V.crtc_id);
    if (drmModeSetCrtc(V.fd, V.crtc_id, V.buf[0].fb_id, 0, 0, &V.conn_id, 1,
                       &V.mode) < 0) {
        fprintf(stderr, "video: modeset failed: %s\n", strerror(errno));
        rv_shutdown();
        return -1;
    }
    V.back = 1;
    V.vsync = cfg->vsync;
    chip_setup();

    return 0;
}

void rv_get_info(rv_info *info)
{
    memset(info, 0, sizeof(*info));
    info->phys_w = V.sc.phys_w;
    info->phys_h = V.sc.phys_h;
    info->refresh_hz = V.mode.vrefresh;
    info->log_w = V.sc.log_w;
    info->log_h = V.sc.log_h;
    info->scale_x = V.sc.scale_x;
    info->scale_y = V.sc.scale_y;
    info->img_w = V.sc.img_w;
    info->img_h = V.sc.img_h;
    info->filtered = V.sc.filtered;
    info->off_x = V.sc.off_x;
    info->off_y = V.sc.off_y;
    info->rotation = V.sc.rotation;
    snprintf(info->connector, sizeof(info->connector), "%s", V.conn_name);
    long long t = (long long)V.mode.htotal * V.mode.vtotal;
    info->refresh_mhz = t ? (int)((long long)V.mode.clock * 1000000LL / t)
                          : (int)V.mode.vrefresh * 1000;
    info->clock_khz = (int)V.mode.clock;
    info->preferred = (V.mode.type & DRM_MODE_TYPE_PREFERRED) != 0;
    info->modes = V.modes;
    info->vsync = V.vsync;
    info->hardware = CHIP.on;
    snprintf(info->monitor, sizeof(info->monitor), "%s", V.monitor);
}

void rv_set_colours(const uint32_t *colours)
{
    V.pal = colours;
}

static void on_flip(int fd, unsigned seq, unsigned sec, unsigned usec,
                    void *data)
{
    (void)fd; (void)seq; (void)sec; (void)usec; (void)data;
    V.flip_pending = 0;
}

static void wait_flip(void)
{
    drmEventContext ev = { .version = 2, .page_flip_handler = on_flip };
    struct pollfd pfd = { .fd = V.fd, .events = POLLIN };
    while (V.flip_pending) {
        int r = poll(&pfd, 1, 100);
        if (r < 0 && errno != EINTR)
            break;
        if (r == 0) {       /* no vblank within 100ms: don't hang forever */
            V.flip_pending = 0;
            break;
        }
        if (r > 0)
            drmHandleEvent(V.fd, &ev);
    }
}

static rv_timing T;
static pthread_mutex_t T_lock = PTHREAD_MUTEX_INITIALIZER;  /* T (buffered:
                                                         * the presenter adds) */

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

void rv_get_timing(rv_timing *t)
{
    pthread_mutex_lock(&T_lock);
    *t = T;
    pthread_mutex_unlock(&T_lock);
    t->helper_cpu = rs_helper_cpu();
    t->bands = V.sc.bands;
    if (V.buffered) {
        /* the caller's waits are for the presenter; the presenter is one
         * more of the threads scaling */
        t->wait_present = pq_wait_time();
        t->helper_cpu += pq_presenter_cpu();
        t->bands = V.sc.bands + 1;
        t->buffered = 1;
    }
}

void rv_set_overlay(const uint32_t *ov, int w, int h)
{
    if (V.buffered) {           /* copied with each frame (pq_submit) */
        V.ov = ov;
        V.ow = w;
        V.oh = h;
        return;
    }
    rs_set_overlay(&V.sc, ov, w, h);
}

void rv_wait_ready(void)
{
    if (V.buffered)
        return;     /* the presenter waits for the screen, not the caller */
    if (V.fd >= 0) {
        double t0 = now_s();
        wait_flip();
        double w = now_s() - t0;
        pthread_mutex_lock(&T_lock);
        T.wait_ready += w;
        pthread_mutex_unlock(&T_lock);
    }
}

static void flip(dumb_buf *b);

/* Buffered: one frame, on the presenter thread (the only thread that
 * touches the scanout buffers, the flips and the scaler meanwhile). */
static void show_frame(const uint16_t *src, const uint32_t *pal,
                       const uint32_t *ov, int ow, int oh)
{
    wait_flip();
    double t1 = now_s();
    dumb_buf *b = &V.buf[V.back];
    rs_set_overlay(&V.sc, ov, ow, oh);
    rs_blit(&V.sc, b->map, b->pitch, src, pal);
    double t2 = now_s();
    pthread_mutex_lock(&T_lock);
    T.scale += t2 - t1;
    pthread_mutex_unlock(&T_lock);
    flip(b);
}

void rv_present(const uint16_t *src)
{
    if (V.fd < 0)
        return;
    if (V.buffered) {
        pq_submit(src, V.pal, V.ov, V.ow, V.oh);
        return;
    }
    /* The back buffer may still be on screen until the previous flip
     * completes, so wait for it before drawing. */
    double t0 = now_s();
    wait_flip();
    double t1 = now_s();
    dumb_buf *b = &V.buf[V.back];
    const int chip = chip_present(src, NULL) == 0;
    if (!chip)
        rs_blit(&V.sc, b->map, b->pitch, src, V.pal);
    pthread_mutex_lock(&T_lock);
    T.wait_present += t1 - t0;
    T.scale += now_s() - t1;
    pthread_mutex_unlock(&T_lock);
    if (!chip)
        flip(b);
}

void rv_present32(const uint32_t *src)
{
    if (V.fd < 0)
        return;
    pq_drain();         /* (buffered: the presenter's frame first) */
    wait_flip();
    if (chip_present(NULL, src) == 0)
        return;
    dumb_buf *b = &V.buf[V.back];
    rs_blit32(&V.sc, b->map, b->pitch, src);
    flip(b);
}

static void flip(dumb_buf *b)
{
    if (V.vsync &&
        drmModePageFlip(V.fd, V.crtc_id, b->fb_id, DRM_MODE_PAGE_FLIP_EVENT,
                        NULL) == 0) {
        V.flip_pending = 1;
    } else {
        drmModeSetCrtc(V.fd, V.crtc_id, b->fb_id, 0, 0, &V.conn_id, 1,
                       &V.mode);
    }
    V.back ^= 1;
}

void rv_shutdown(void)
{
    if (V.fd < 0)
        return;
    pq_stop();
    V.buffered = 0;
    wait_flip();
    chip_stop();
    if (V.saved_crtc) {
        drmModeSetCrtc(V.fd, V.saved_crtc->crtc_id, V.saved_crtc->buffer_id,
                       V.saved_crtc->x, V.saved_crtc->y, &V.conn_id, 1,
                       &V.saved_crtc->mode);
        drmModeFreeCrtc(V.saved_crtc);
        V.saved_crtc = NULL;
    }
    for (int i = 0; i < 2; i++)
        destroy_buf(&V.buf[i]);
    rs_free(&V.sc);
    close(V.fd);
    V.fd = -1;
}

int rv_resize(int src_w, int src_h, int fit)
{
    if (V.fd < 0)
        return -1;
    rs_fit f = fit >= 0 ? (rs_fit)fit : V.fit;
    rs_scaler n;
    if (rs_setup(&n, src_w, src_h, V.sc.phys_w, V.sc.phys_h, V.sc.rotation, f) < 0)
        return -1;
    int buffered = V.buffered, bands = V.sc.bands;
    pq_stop();                  /* (its frames are the old size) */
    V.buffered = 0;
    wait_flip();
    chip_stop();
    rs_free(&V.sc);
    V.sc = n;
    V.fit = f;
    V.ov = NULL;
    rs_set_bands(&V.sc, bands);
    for (int i = 0; i < 2; i++)  /* new borders */
        rs_clear(&V.sc, V.buf[i].map, V.buf[i].pitch, 0xff000000u);
    if (buffered)
        V.buffered = pq_start(show_frame, src_w, src_h) == 0;
    chip_setup();
    return 0;
}

void rv_set_vsync(int on)
{
    if (V.fd < 0)
        return;
    wait_flip();
    if (!on)
        chip_stop();            /* (it always waits for the screen) */
    V.vsync = on != 0;
    if (on && !CHIP.on)
        chip_setup();
}
