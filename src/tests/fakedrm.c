/*
 * fakedrm.c - a pretend display for the games' DRM code on a PC, in place of libdrm.
 *
 * The emulator's display can't enlarge pictures, the Pi's chip can. This one does it the way the
 * chip is told to: "Nearest Neighbor" repeats pixels, "Default" smooths (bilinear here, softer on
 * the Pi), with a second picture over the first. It is strict where the driver is: unknown
 * properties, planes and pictures, and a flip before the last one is done are refused.
 *
 * Link a game's VIDEO=drm build with this instead of -ldrm, and start it with
 *   ..._DRM_DEVICE=FILE     any file: the display's memory
 *   FAKEDRM_MODES=3840x2160,1920x1080   what the screen offers, its own mode first
 *   FAKEDRM_SHOT=N FAKEDRM_OUT=FILE     what is on the screen at its Nth frame, as a PPM; then
 *                                       SIGTERM
 *   FAKEDRM_REFUSE=N        from the Nth frame on, the driver says no to scaling
 *   FAKEDRM_NO_SCALE=1      it never could
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define MAX 64
enum { CRTC = 40, CONN = 41, ENC = 42, PRIMARY = 50, OVERLAY = 51, CURSOR = 52 };
enum { P_TYPE = 100, P_FB, P_CRTC, P_SX, P_SY, P_SW, P_SH, P_CX, P_CY, P_CW, P_CH, P_FILTER, P_END };
static const char *const NAMES[] = { "type", "FB_ID", "CRTC_ID", "SRC_X", "SRC_Y", "SRC_W", "SRC_H",
                                     "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H", "SCALING_FILTER" };

static struct { uint32_t handle, w, h, pitch, format; int used; } fbs[MAX];
static struct { uint64_t size, offset; uint32_t pitch; int used; } bos[MAX];
static struct plane { uint64_t v[P_END - P_TYPE]; } planes[3];
static drmModeModeInfo modes[8];
static int num_modes, mode_now = -1, fd_now = -1, atomic, universal, pending, frames, master_frames;
static uint64_t used_memory;

static int number(const char *name)
{
    const char *e = getenv(name);
    return e && *e ? atoi(e) : 0;
}

static void no(const char *what)
{
    fprintf(stderr, "fakedrm: WRONG: %s\n", what);
}

static uint8_t *memory(uint32_t handle)
{
    static uint8_t *map;
    static uint64_t size;
    if (size < used_memory) {
        if (map)
            munmap(map, size);
        map = mmap(NULL, used_memory, PROT_READ, MAP_SHARED, fd_now, 0);
        size = used_memory;
    }
    return map + bos[handle].offset;
}

/* One picture on the screen, x, y in 1/65536 of its pixels. */
static uint32_t sample(int fb, double x, double y, int smooth)
{
    const uint8_t *m = memory(fbs[fb].handle);
#define AT(X, Y) (((const uint32_t *)(const void *)(m + (size_t)(Y) * fbs[fb].pitch))[X])
    if (!smooth)
        return AT((int)x, (int)y);
    x -= 0.5; y -= 0.5;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    int x0 = (int)x, y0 = (int)y, x1 = x0 + 1, y1 = y0 + 1;
    if (x1 >= (int)fbs[fb].w) x1 = x0;
    if (y1 >= (int)fbs[fb].h) y1 = y0;
    double fx = x - x0, fy = y - y0;
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        double a = (AT(x0, y0) >> s & 255) * (1 - fx) + (AT(x1, y0) >> s & 255) * fx;
        double b = (AT(x0, y1) >> s & 255) * (1 - fx) + (AT(x1, y1) >> s & 255) * fx;
        out |= (uint32_t)(a * (1 - fy) + b * fy + 0.5) << s;
    }
    return out;
}

static void shoot(void)
{
    const int W = modes[mode_now].hdisplay, H = modes[mode_now].vdisplay;
    const char *name = getenv("FAKEDRM_OUT");
    uint8_t *out = calloc((size_t)W * H, 3);

    for (int k = 0; k < 2; k++) {
#define G(p) ((int)planes[k].v[(p) - P_TYPE])
        const int fb = G(P_FB);
        if (!fb)
            continue;
        const double sx = planes[k].v[P_SW - P_TYPE] / 65536.0 / G(P_CW);
        const double sy = planes[k].v[P_SH - P_TYPE] / 65536.0 / G(P_CH);
        for (int y = 0; y < G(P_CH); y++)
            for (int x = 0; x < G(P_CW); x++) {
                uint32_t c = sample(fb, (x + 0.5) * sx, (y + 0.5) * sy, G(P_FILTER) == 0 && (sx != 1 || sy != 1));
                int X = x + G(P_CX), Y = y + G(P_CY);
                if (X < 0 || Y < 0 || X >= W || Y >= H)
                    continue;
                uint8_t *d = out + ((size_t)Y * W + X) * 3;
                int keep = fbs[fb].format == DRM_FORMAT_ARGB8888 ? 255 - (int)(c >> 24) : 0;
                for (int i = 0; i < 3; i++)
                    d[i] = (uint8_t)((c >> (16 - 8 * i) & 255) + (d[i] * keep + 127) / 255);
            }
    }
    FILE *f = fopen(name ? name : "fakedrm.ppm", "wb");
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", W, H);
        fwrite(out, 3, (size_t)W * H, f);
        fclose(f);
    }
    free(out);
    fprintf(stderr, "fakedrm: frame %d: %dx%d at %dx%d, %s, panel %s\n", frames,
            (int)(planes[0].v[P_SW - P_TYPE] >> 16), (int)(planes[0].v[P_SH - P_TYPE] >> 16),
            (int)planes[0].v[P_CW - P_TYPE], (int)planes[0].v[P_CH - P_TYPE],
            planes[0].v[P_FILTER - P_TYPE] ? "exact" : "smooth", planes[1].v[P_FB - P_TYPE] ? "on" : "off");
}

static void shown(void)
{
    frames++;
    if (number("FAKEDRM_SHOT") == frames) {
        shoot();
        raise(SIGTERM);
    }
}

/* ------------------------------------------------------------- the card */

drmVersionPtr drmGetVersion(int fd)
{
    drmVersionPtr v = calloc(1, sizeof(*v));
    fd_now = fd;
    v->name = strdup("fakedrm");
    return v;
}
void drmFreeVersion(drmVersionPtr v) { free(v->name); free(v); }

int drmGetCap(int fd, uint64_t cap, uint64_t *value)
{
    fd_now = fd;
    *value = cap == DRM_CAP_DUMB_BUFFER;
    return 0;
}

int drmSetClientCap(int fd, uint64_t cap, uint64_t value)
{
    (void)fd;
    if (cap == DRM_CLIENT_CAP_UNIVERSAL_PLANES)
        universal = (int)value;
    else if (cap == DRM_CLIENT_CAP_ATOMIC)
        atomic = universal = (int)value;
    return 0;
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
    if (request == DRM_IOCTL_MODE_CREATE_DUMB) {
        struct drm_mode_create_dumb *c = arg;
        for (uint32_t i = 1; i < MAX; i++)
            if (!bos[i].used) {
                c->handle = i;
                c->pitch = (c->width * c->bpp / 8 + 63) & ~63u;
                c->size = ((uint64_t)c->pitch * c->height + 4095) & ~4095ull;
                bos[i].used = 1;
                bos[i].pitch = c->pitch;
                bos[i].size = c->size;
                bos[i].offset = used_memory;
                used_memory += c->size;
                return ftruncate(fd, (off_t)used_memory);
            }
        no("out of buffers (a leak?)");
        errno = ENOMEM;
        return -1;
    }
    if (request == DRM_IOCTL_MODE_MAP_DUMB) {
        struct drm_mode_map_dumb *m = arg;
        m->offset = bos[m->handle].offset;
        return 0;
    }
    if (request == DRM_IOCTL_MODE_DESTROY_DUMB) {
        struct drm_mode_destroy_dumb *d = arg;
        if (!bos[d->handle].used)
            no("a buffer destroyed twice");
        bos[d->handle].used = 0;
        return 0;
    }
    errno = ENOTTY;
    return -1;
}

int drmModeAddFB2(int fd, uint32_t w, uint32_t h, uint32_t format, const uint32_t handles[4],
                  const uint32_t pitches[4], const uint32_t offsets[4], uint32_t *id, uint32_t flags)
{
    (void)fd; (void)offsets; (void)flags;
    if (!bos[handles[0]].used || (uint64_t)pitches[0] * h > bos[handles[0]].size || pitches[0] < w * 4) {
        no("a picture larger than its buffer");
        return -EINVAL;
    }
    for (uint32_t i = 1; i < MAX; i++)
        if (!fbs[i].used) {
            fbs[i].used = 1;
            fbs[i].handle = handles[0];
            fbs[i].w = w;
            fbs[i].h = h;
            fbs[i].pitch = pitches[0];
            fbs[i].format = format;
            *id = i;
            return 0;
        }
    no("out of pictures (a leak?)");
    return -ENOMEM;
}

int drmModeRmFB(int fd, uint32_t id)
{
    (void)fd;
    if (!fbs[id].used)
        no("a picture removed twice");
    for (int k = 0; k < 2; k++)         /* (the real one turns the plane off) */
        if (planes[k].v[P_FB - P_TYPE] == id) {
            fprintf(stderr, "fakedrm: note: picture %u was still on the screen\n", id);
            planes[k].v[P_FB - P_TYPE] = 0;
        }
    fbs[id].used = 0;
    return 0;
}

/* ---------------------------------------------------- what is connected */

drmModeResPtr drmModeGetResources(int fd)
{
    drmModeResPtr r = calloc(1, sizeof(*r));
    (void)fd;
    if (!num_modes) {
        const char *e = getenv("FAKEDRM_MODES");
        int w, h, n;
        for (e = e && *e ? e : "1920x1200"; num_modes < 8 && sscanf(e, "%dx%d%n", &w, &h, &n) == 2;
             e += n, e += *e == ',') {
            drmModeModeInfo *m = &modes[num_modes];
            m->hdisplay = (uint16_t)w;
            m->vdisplay = (uint16_t)h;
            m->htotal = (uint16_t)(w + 160);
            m->vtotal = (uint16_t)(h + 40);
            m->vrefresh = 60;
            m->clock = (uint32_t)((long long)m->htotal * m->vtotal * 60 / 1000);
            m->type = num_modes++ ? 0 : DRM_MODE_TYPE_PREFERRED;
        }
    }
    r->count_crtcs = r->count_connectors = r->count_encoders = 1;
    r->crtcs = malloc(4); r->crtcs[0] = CRTC;
    r->connectors = malloc(4); r->connectors[0] = CONN;
    r->encoders = malloc(4); r->encoders[0] = ENC;
    return r;
}
void drmModeFreeResources(drmModeResPtr r) { free(r->crtcs); free(r->connectors); free(r->encoders); free(r); }

drmModeConnectorPtr drmModeGetConnector(int fd, uint32_t id)
{
    drmModeConnectorPtr c = calloc(1, sizeof(*c));
    (void)fd;
    c->connector_id = id;
    c->encoder_id = ENC;
    c->connector_type = DRM_MODE_CONNECTOR_HDMIA;
    c->connector_type_id = 1;
    c->connection = DRM_MODE_CONNECTED;
    c->count_modes = num_modes;
    c->modes = malloc(sizeof(modes));
    memcpy(c->modes, modes, sizeof(modes));
    c->count_encoders = 1;
    c->encoders = malloc(4);
    c->encoders[0] = ENC;
    return c;
}
void drmModeFreeConnector(drmModeConnectorPtr c) { free(c->modes); free(c->encoders); free(c); }

drmModeEncoderPtr drmModeGetEncoder(int fd, uint32_t id)
{
    drmModeEncoderPtr e = calloc(1, sizeof(*e));
    (void)fd;
    e->encoder_id = id;
    e->crtc_id = CRTC;
    e->possible_crtcs = 1;
    return e;
}
void drmModeFreeEncoder(drmModeEncoderPtr e) { free(e); }

drmModeCrtcPtr drmModeGetCrtc(int fd, uint32_t id)
{
    (void)fd; (void)id;
    return NULL;
}
void drmModeFreeCrtc(drmModeCrtcPtr c) { free(c); }

drmModePlaneResPtr drmModeGetPlaneResources(int fd)
{
    drmModePlaneResPtr r = calloc(1, sizeof(*r));
    (void)fd;
    r->count_planes = universal ? 3 : 1;
    r->planes = malloc(12);
    for (uint32_t i = 0; i < r->count_planes; i++)
        r->planes[i] = universal ? (uint32_t[]){ CURSOR, PRIMARY, OVERLAY }[i] : OVERLAY;
    return r;
}
void drmModeFreePlaneResources(drmModePlaneResPtr r) { free(r->planes); free(r); }

drmModePlanePtr drmModeGetPlane(int fd, uint32_t id)
{
    drmModePlanePtr p = calloc(1, sizeof(*p));
    (void)fd;
    p->plane_id = id;
    p->possible_crtcs = 1;
    p->crtc_id = id == PRIMARY ? CRTC : 0;
    p->count_formats = 2;
    p->formats = malloc(8);
    p->formats[0] = DRM_FORMAT_XRGB8888;
    p->formats[1] = DRM_FORMAT_ARGB8888;
    return p;
}
void drmModeFreePlane(drmModePlanePtr p) { free(p->formats); free(p); }

drmModeObjectPropertiesPtr drmModeObjectGetProperties(int fd, uint32_t id, uint32_t type)
{
    drmModeObjectPropertiesPtr p = calloc(1, sizeof(*p));
    (void)fd;
    if (type != DRM_MODE_OBJECT_PLANE)
        return p;
    p->props = calloc(P_END - P_TYPE, 4);
    p->prop_values = calloc(P_END - P_TYPE, 8);
    for (uint32_t i = 0; i < P_END - P_TYPE; i++)
        if (atomic || i == 0) {
            p->props[p->count_props] = P_TYPE + i;
            p->prop_values[p->count_props++] = i ? 0 : id == PRIMARY ? DRM_PLANE_TYPE_PRIMARY
                                             : id == OVERLAY ? DRM_PLANE_TYPE_OVERLAY : DRM_PLANE_TYPE_CURSOR;
        }
    return p;
}
void drmModeFreeObjectProperties(drmModeObjectPropertiesPtr p) { free(p->props); free(p->prop_values); free(p); }

drmModePropertyPtr drmModeGetProperty(int fd, uint32_t id)
{
    drmModePropertyPtr p = calloc(1, sizeof(*p));
    (void)fd;
    p->prop_id = id;
    snprintf(p->name, sizeof(p->name), "%s", NAMES[id - P_TYPE]);
    if (id == P_FILTER) {
        p->count_enums = 2;
        p->enums = calloc(2, sizeof(*p->enums));
        strcpy(p->enums[0].name, "Default");
        p->enums[1].value = 1;
        strcpy(p->enums[1].name, "Nearest Neighbor");
    }
    return p;
}
void drmModeFreeProperty(drmModePropertyPtr p) { free(p->enums); free(p); }
drmModePropertyBlobPtr drmModeGetPropertyBlob(int fd, uint32_t id) { (void)fd; (void)id; return NULL; }
void drmModeFreePropertyBlob(drmModePropertyBlobPtr p) { (void)p; }

/* --------------------------------------------------- showing something */

static void whole(uint32_t fb)
{
    uint64_t *v = planes[0].v;
    memset(planes, 0, sizeof(planes[0]));
    v[P_FB - P_TYPE] = fb;
    v[P_CRTC - P_TYPE] = CRTC;
    v[P_SW - P_TYPE] = (uint64_t)fbs[fb].w << 16;
    v[P_SH - P_TYPE] = (uint64_t)fbs[fb].h << 16;
    v[P_CW - P_TYPE] = fbs[fb].w;
    v[P_CH - P_TYPE] = fbs[fb].h;
}

int drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conns, int count,
                   drmModeModeInfoPtr mode)
{
    (void)fd; (void)crtc; (void)x; (void)y; (void)conns; (void)count;
    for (int i = 0; i < num_modes; i++)
        if (mode->hdisplay == modes[i].hdisplay && mode->vdisplay == modes[i].vdisplay) {
            if (mode_now != i)
                fprintf(stderr, "fakedrm: the screen is in %dx%d\n", mode->hdisplay, mode->vdisplay);
            mode_now = i;
        }
    if (!fbs[fb].used || fbs[fb].w != mode->hdisplay || fbs[fb].h != mode->vdisplay) {
        no("a whole screen from a picture of another size");
        return -EINVAL;
    }
    if (planes[1].v[P_FB - P_TYPE])
        fprintf(stderr, "fakedrm: note: the panel is left on\n");
    whole(fb);
    return 0;
}

static int ring(int fd)
{
    /* (the display's "file" can always be read, so poll() returns at once) */
    (void)fd;
    if (pending) {
        no("a flip before the last one was done");
        return -EBUSY;
    }
    pending = 1;
    return 0;
}

int drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void *data)
{
    (void)crtc; (void)flags; (void)data;
    if (!fbs[fb].used)
        return -EINVAL;
    int e = ring(fd);
    if (!e) {
        whole(fb);
        master_frames++;
    }
    return e;
}

int drmHandleEvent(int fd, drmEventContextPtr ev)
{
    if (pending) {
        pending = 0;
        shown();
        ev->page_flip_handler(fd, 0, 0, 0, NULL);
    }
    return 0;
}

struct _drmModeAtomicReq { int n; struct { uint32_t object, prop; uint64_t v; } a[MAX]; };
drmModeAtomicReqPtr drmModeAtomicAlloc(void) { return calloc(1, sizeof(struct _drmModeAtomicReq)); }
void drmModeAtomicFree(drmModeAtomicReqPtr r) { free(r); }

int drmModeAtomicAddProperty(drmModeAtomicReqPtr r, uint32_t object, uint32_t prop, uint64_t v)
{
    if (r->n == MAX)
        return -ENOMEM;
    r->a[r->n].object = object;
    r->a[r->n].prop = prop;
    r->a[r->n].v = v;
    return ++r->n;
}

int drmModeAtomicCommit(int fd, const drmModeAtomicReqPtr r, uint32_t flags, void *data)
{
    struct plane want[3];
    const int refuse = number("FAKEDRM_REFUSE");
    (void)data;

    memcpy(want, planes, sizeof(want));
    if (!atomic)
        return -EINVAL;
    for (int i = 0; i < r->n; i++) {
        int k = (int)r->a[i].object - PRIMARY;
        if (k < 0 || k > 1 || r->a[i].prop <= P_TYPE || r->a[i].prop >= P_END) {
            no("a plane or property that isn't there");
            return -ENOENT;
        }
        want[k].v[r->a[i].prop - P_TYPE] = r->a[i].v;
    }
    for (int k = 0; k < 2; k++) {
        const uint64_t *v = want[k].v;
        const uint64_t fb = v[P_FB - P_TYPE], w = v[P_SW - P_TYPE], h = v[P_SH - P_TYPE];
        if (!fb != !v[P_CRTC - P_TYPE]) {
            no("a plane with a picture but no screen, or the other way round");
            return -EINVAL;
        }
        if (!fb)
            continue;
        if (fb >= MAX || !fbs[fb].used || w > (uint64_t)fbs[fb].w << 16 || h > (uint64_t)fbs[fb].h << 16) {
            no("more of a picture than there is");
            return -ENOSPC;
        }
        if ((w >> 16 != v[P_CW - P_TYPE] || h >> 16 != v[P_CH - P_TYPE]) &&
            (number("FAKEDRM_NO_SCALE") || (refuse && frames >= refuse)))
            return -EINVAL;
    }
    if (flags & DRM_MODE_ATOMIC_TEST_ONLY)
        return 0;
    if (flags & DRM_MODE_PAGE_FLIP_EVENT) {
        int e = ring(fd);
        if (e)
            return e;
    }
    memcpy(planes, want, sizeof(want));
    return 0;
}

/* (unused here, but Half-Life's asks) */
int drmPrimeFDToHandle(int fd, int prime, uint32_t *handle)
{
    (void)fd; (void)prime; (void)handle;
    return -EINVAL;
}
