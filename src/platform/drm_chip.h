/*
 * drm_chip.h - the Pi's display chip puts the game's picture on the screen.
 *
 * It can enlarge a picture by itself, on its way to the screen: then only the game's own
 * pixels are written, not the screen's, and no processor core has to do it. (From Raspberry
 * Half-Life, by way of the Pi game hub. The chip doesn't know Quake's pixels, a colour and how
 * it is lit, so a frame is written in true colour.)
 *
 * By a whole number each way, the chip repeats pixels: the same picture as scale.c's, bit for
 * bit (320x200 on 1920x1200: 5 times and 6 times). By any other it smooths, a little softer than
 * scale.c. The stats panel is a second picture, over the first.
 *
 * Only unrotated, with vsync and unbuffered. What the driver refuses (it is asked first) is
 * scale.c's, as ever.
 *
 * Included by video_drm.c, after its buffers: it uses V and dumb_buf.
 * CHIP_ENV is the name of the setting: 0 never, 1 always, 2 only by whole numbers. CHIP_WANTED
 * is what it is when not set.
 */
#ifndef RQUAKE_DRM_CHIP_H
#define RQUAKE_DRM_CHIP_H

#include <stddef.h>

static void wait_flip(void);

static struct {
    int on, back, fails;
    uint32_t plane, panel_plane;
    struct chip_props {         /* a plane's properties, by name */
        uint32_t fb_id, crtc_id, src_x, src_y, src_w, src_h, crtc_x, crtc_y, crtc_w, crtc_h;
        uint32_t filter;
        uint64_t nearest, smooth;
    } p, o;
    dumb_buf buf[2], panel[2];
    uint32_t *copy;             /* what the panel's picture is now */
    int pw, ph;                 /* its size; 0: no panel */
    int panel_back, panel_shown, panel_pending;
} CHIP = { .panel_shown = -1 };

/* the picture is a whole number of times larger each way */
static int chip_exact(void)
{
    return V.sc.img_w % V.sc.src_w == 0 && V.sc.img_h % V.sc.src_h == 0;
}

/* The ids of a plane's properties; 0 if it lacks one we need. */
static int chip_props(uint32_t plane, struct chip_props *p, uint64_t *type)
{
    static const struct { const char *name; size_t at; } NAMES[] = {
        { "FB_ID", offsetof(struct chip_props, fb_id) },
        { "CRTC_ID", offsetof(struct chip_props, crtc_id) },
        { "SRC_X", offsetof(struct chip_props, src_x) },
        { "SRC_Y", offsetof(struct chip_props, src_y) },
        { "SRC_W", offsetof(struct chip_props, src_w) },
        { "SRC_H", offsetof(struct chip_props, src_h) },
        { "CRTC_X", offsetof(struct chip_props, crtc_x) },
        { "CRTC_Y", offsetof(struct chip_props, crtc_y) },
        { "CRTC_W", offsetof(struct chip_props, crtc_w) },
        { "CRTC_H", offsetof(struct chip_props, crtc_h) },
    };
    memset(p, 0, sizeof(*p));
    drmModeObjectProperties *props = drmModeObjectGetProperties(V.fd, plane, DRM_MODE_OBJECT_PLANE);
    if (!props)
        return 0;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyRes *r = drmModeGetProperty(V.fd, props->props[i]);
        if (!r)
            continue;
        for (size_t k = 0; k < sizeof(NAMES) / sizeof(NAMES[0]); k++)
            if (strcmp(r->name, NAMES[k].name) == 0)
                *(uint32_t *)((char *)p + NAMES[k].at) = r->prop_id;
        if (strcmp(r->name, "type") == 0)
            *type = props->prop_values[i];
        if (strcmp(r->name, "SCALING_FILTER") == 0)
            for (int e = 0; e < r->count_enums; e++) {
                if (strcmp(r->enums[e].name, "Nearest Neighbor") == 0) {
                    p->filter = r->prop_id;
                    p->nearest = r->enums[e].value;
                } else if (strcmp(r->enums[e].name, "Default") == 0)
                    p->smooth = r->enums[e].value;
            }
        drmModeFreeProperty(r);
    }
    drmModeFreeObjectProperties(props);
    return p->fb_id && p->crtc_id && p->src_x && p->src_y && p->src_w && p->src_h &&
           p->crtc_x && p->crtc_y && p->crtc_w && p->crtc_h;
}

static int chip_has_format(const drmModePlane *pl, uint32_t format)
{
    for (uint32_t i = 0; i < pl->count_formats; i++)
        if (pl->formats[i] == format)
            return 1;
    return 0;
}

/* Our screen's own plane, and one to put over it. */
static int chip_find_planes(void)
{
    int crtc = -1;
    drmModeRes *res = drmModeGetResources(V.fd);
    if (!res)
        return -1;
    for (int i = 0; i < res->count_crtcs; i++)
        if (res->crtcs[i] == V.crtc_id)
            crtc = i;
    drmModeFreeResources(res);
    drmModePlaneRes *planes = crtc < 0 ? NULL : drmModeGetPlaneResources(V.fd);
    if (!planes)
        return -1;
    CHIP.plane = CHIP.panel_plane = 0;
    for (uint32_t i = 0; i < planes->count_planes; i++) {
        drmModePlane *pl = drmModeGetPlane(V.fd, planes->planes[i]);
        if (!pl)
            continue;
        struct chip_props p;
        uint64_t type = DRM_PLANE_TYPE_CURSOR;
        if ((pl->possible_crtcs & (1u << crtc)) && chip_props(pl->plane_id, &p, &type)) {
            /* (several screens: ours is the one that shows something) */
            if (type == DRM_PLANE_TYPE_PRIMARY && p.filter &&
                (!CHIP.plane || pl->crtc_id == V.crtc_id)) {
                CHIP.plane = pl->plane_id;
                CHIP.p = p;
            } else if (type == DRM_PLANE_TYPE_OVERLAY && !CHIP.panel_plane && !pl->crtc_id &&
                       chip_has_format(pl, DRM_FORMAT_ARGB8888)) {
                CHIP.panel_plane = pl->plane_id;
                CHIP.o = p;
            }
        }
        drmModeFreePlane(pl);
    }
    drmModeFreePlaneResources(planes);
    return CHIP.plane && CHIP.panel_plane ? 0 : -1;
}

/* Show picture `fb` (sw x sh) at x, y on the screen, w x h large; fb 0: nothing. */
static void chip_set_plane(drmModeAtomicReq *r, uint32_t plane, const struct chip_props *p,
                           uint32_t fb, int sw, int sh, int x, int y, int w, int h)
{
#define SET(prop, v) drmModeAtomicAddProperty(r, plane, p->prop, (uint64_t)(v))
    SET(fb_id, fb);
    SET(crtc_id, fb ? V.crtc_id : 0);
    SET(src_x, 0);
    SET(src_y, 0);
    SET(src_w, (uint64_t)sw << 16);
    SET(src_h, (uint64_t)sh << 16);
    SET(crtc_x, x);
    SET(crtc_y, y);
    SET(crtc_w, w);
    SET(crtc_h, h);
#undef SET
}

static int chip_commit(uint32_t fb, uint32_t flags)
{
    drmModeAtomicReq *r = drmModeAtomicAlloc();
    if (!r)
        return -ENOMEM;
    chip_set_plane(r, CHIP.plane, &CHIP.p, fb, V.sc.src_w, V.sc.src_h, V.sc.off_x, V.sc.off_y,
                   V.sc.img_w, V.sc.img_h);
    drmModeAtomicAddProperty(r, CHIP.plane, CHIP.p.filter,
                             chip_exact() ? CHIP.p.nearest : CHIP.p.smooth);
    if (CHIP.panel_pending) {
        if (CHIP.panel_shown >= 0)
            chip_set_plane(r, CHIP.panel_plane, &CHIP.o, CHIP.panel[CHIP.panel_shown].fb_id,
                           CHIP.pw, CHIP.ph, V.sc.off_x + V.sc.img_w - CHIP.pw, V.sc.off_y,
                           CHIP.pw, CHIP.ph);
        else
            chip_set_plane(r, CHIP.panel_plane, &CHIP.o, 0, 0, 0, 0, 0, 0, 0);
    }
    int e = drmModeAtomicCommit(V.fd, r, flags, NULL);
    drmModeAtomicFree(r);
    return e;
}

static void chip_free(void)
{
    for (int i = 0; i < 2; i++) {
        destroy_buf(&CHIP.buf[i]);
        destroy_buf(&CHIP.panel[i]);
    }
    free(CHIP.copy);
    memset(&CHIP, 0, sizeof(CHIP));
    CHIP.panel_shown = -1;
}

/* Turn it on, if everything it needs is there: once the screen is set up, and after each change
 * of the game's size. */
static void chip_setup(void)
{
    const char *e = getenv(CHIP_ENV), *why = NULL;
    const int wanted = e && *e ? atoi(e) : CHIP_WANTED;

    chip_free();
    if (wanted == 0 || V.buffered || !V.vsync || V.sc.rotation != RS_ROTATE_0)
        return;
    if (wanted == 2 && !chip_exact())
        return;

    if (drmSetClientCap(V.fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) < 0 ||
        drmSetClientCap(V.fd, DRM_CLIENT_CAP_ATOMIC, 1) < 0)
        why = "no atomic modesetting";
    else if (chip_find_planes() < 0)
        why = "no planes for it";
    for (int i = 0; i < 2 && !why; i++)
        if (create_buf(&CHIP.buf[i], V.sc.src_w, V.sc.src_h) < 0)
            why = "no memory for it";
    if (!why) {
        memset(CHIP.buf[0].map, 0, CHIP.buf[0].size);
        int r = chip_commit(CHIP.buf[0].fb_id, DRM_MODE_ATOMIC_TEST_ONLY);
        if (r < 0)
            why = strerror(-r);
    }
    if (why) {
        printf("video: the display chip can't scale this (%s): the CPU does\n", why);
        chip_free();
        return;
    }
    CHIP.on = 1;
    printf("video: %dx%d scaled to %dx%d by the display chip (%s)\n", V.sc.src_w, V.sc.src_h,
           V.sc.img_w, V.sc.img_h, chip_exact() ? "exact" : "smooth");
}

/* Back to scale.c, with the whole screen as one picture. */
static void chip_stop(void)
{
    if (!CHIP.on)
        return;
    wait_flip();
    drmModeAtomicReq *r = CHIP.panel_shown >= 0 ? drmModeAtomicAlloc() : NULL;
    if (r) {
        chip_set_plane(r, CHIP.panel_plane, &CHIP.o, 0, 0, 0, 0, 0, 0, 0);
        drmModeAtomicCommit(V.fd, r, 0, NULL);
        drmModeAtomicFree(r);
    }
    drmModeSetCrtc(V.fd, V.crtc_id, V.buf[V.back ^ 1].fb_id, 0, 0, &V.conn_id, 1, &V.mode);
    chip_free();
}

/* A buffer for the panel: with transparency, which create_buf's have not. */
static int chip_panel_buf(dumb_buf *b, int w, int h)
{
    uint32_t handles[4] = { 0 }, pitches[4] = { 0 }, offsets[4] = { 0 }, fb = 0;

    if (create_buf(b, w, h) < 0)
        goto failed;
    handles[0] = b->handle;
    pitches[0] = b->pitch;
    if (drmModeAddFB2(V.fd, w, h, DRM_FORMAT_ARGB8888, handles, pitches, offsets, &fb, 0) < 0)
        goto failed;
    drmModeRmFB(V.fd, b->fb_id);
    b->fb_id = fb;
    return 0;
failed:
    destroy_buf(b);
    return -1;
}

/* The panel (rs_set_overlay), if it changed: into the buffer that isn't shown. */
static void chip_panel(void)
{
    const rs_scaler *s = &V.sc;
    const int w = s->ov ? s->ov_w : 0, h = s->ov ? s->ov_h : 0;
    const size_t line = sizeof(uint32_t) * (size_t)w;

    if (!w || !h) {
        if (CHIP.panel_shown >= 0) {
            CHIP.panel_shown = -1;
            CHIP.panel_pending = 1;
        }
        return;
    }
    if (w == CHIP.pw && h == CHIP.ph && CHIP.panel_shown >= 0) {
        int y = 0;
        while (y < h && !memcmp(CHIP.copy + (size_t)y * w, s->ov + (size_t)y * s->ov_stride, line))
            y++;
        if (y == h)
            return;
    }
    dumb_buf *b = &CHIP.panel[CHIP.panel_back];         /* (the other one is on screen) */
    if (!b->map || (int)(b->pitch / 4) < w || b->size / b->pitch < (uint64_t)h) {
        destroy_buf(b);
        if (chip_panel_buf(b, w + 32, h + 32) < 0)
            return;
    }
    uint32_t *copy = realloc(CHIP.copy, line * (size_t)h);
    if (!copy)
        return;
    CHIP.copy = copy;
    for (int y = 0; y < h; y++) {
        memcpy(copy + (size_t)y * w, s->ov + (size_t)y * s->ov_stride, line);
        memcpy((uint8_t *)b->map + (size_t)y * b->pitch, copy + (size_t)y * w, line);
    }
    CHIP.pw = w;
    CHIP.ph = h;
    CHIP.panel_shown = CHIP.panel_back;
    CHIP.panel_back ^= 1;
    CHIP.panel_pending = 1;
}

/* A frame, with a palette (src) or in true colour (src32), when the last one is on screen
 * (wait_flip): 0, or -1 if it couldn't be shown this way. */
#ifndef CHIP_PIXEL              /* (what rs_expand takes: Quake's pixels have 16 bits) */
#define CHIP_PIXEL uint8_t
#endif
static int chip_present(const CHIP_PIXEL *src, const uint32_t *src32)
{
    if (!CHIP.on)
        return -1;
    dumb_buf *b = &CHIP.buf[CHIP.back];
    if (src)
        rs_expand(&V.sc, b->map, b->pitch, src, V.pal);
    else
        for (int y = 0; y < V.sc.src_h; y++)
            memcpy((uint8_t *)b->map + (size_t)y * b->pitch, src32 + (size_t)y * V.sc.src_w,
                   sizeof(uint32_t) * (size_t)V.sc.src_w);
    chip_panel();
    int e = chip_commit(b->fb_id, DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT);
    if (e < 0) {
        if (++CHIP.fails < 3 && e == -EBUSY)
            return 0;           /* (a frame dropped) */
        fprintf(stderr, "video: the display chip refused a frame (%s): the CPU scales from now on\n",
                strerror(-e));
        chip_stop();
        return -1;
    }
    CHIP.fails = 0;
    CHIP.panel_pending = 0;
    CHIP.back ^= 1;
    V.flip_pending = 1;
    return 0;
}

#endif
