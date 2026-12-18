/*
 * stats.c - see stats.h.
 */
#define _GNU_SOURCE
#include "stats.h"
#include "audio.h"
#include "music.h"
#include "video.h"
#include "scale.h"

#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ font */

/* "Bespoke 5x5" by the project's author: ASCII 32..90, 5 bytes a glyph
 * (one per row, top to bottom), the 5 columns in bits 7..3. Narrow marks
 * are left-aligned in their cell. '%' is rebuilt (the original's bottom
 * row used bits outside the 5 columns). */
static const uint8_t FONT[59 * 5] = {
    0x00, 0x00, 0x00, 0x00, 0x00,  /* ' ' */
    0x80, 0x80, 0x80, 0x00, 0x80,  /* '!' */
    0xA0, 0xA0, 0x00, 0x00, 0x00,  /* '"' */
    0x50, 0xF8, 0x50, 0xF8, 0x50,  /* '#' */
    0x20, 0x78, 0x20, 0x1E, 0x04,  /* '$' (unused here) */
    0x88, 0x10, 0x20, 0x40, 0x88,  /* '%' (rebuilt) */
    0x60, 0x90, 0x60, 0x90, 0x68,  /* '&' */
    0x80, 0x80, 0x00, 0x00, 0x00,  /* ''' */
    0x40, 0x80, 0x80, 0x80, 0x40,  /* '(' */
    0x80, 0x40, 0x40, 0x40, 0x80,  /* ')' */
    0x50, 0x20, 0x50, 0x00, 0x00,  /* '*' */
    0x00, 0x20, 0x70, 0x20, 0x00,  /* '+' */
    0x00, 0x00, 0x00, 0x80, 0x80,  /* ',' */
    0x00, 0x00, 0xF8, 0x00, 0x00,  /* '-' */
    0x00, 0x00, 0x00, 0x00, 0x80,  /* '.' */
    0x08, 0x10, 0x20, 0x40, 0x80,  /* '/' */
    0xF8, 0x88, 0x88, 0x88, 0xF8,  /* '0' */
    0x20, 0xE0, 0x20, 0x20, 0xF8,  /* '1' */
    0xF8, 0x08, 0xF8, 0x80, 0xF8,  /* '2' */
    0xF8, 0x08, 0xF8, 0x08, 0xF8,  /* '3' */
    0x88, 0x88, 0xF8, 0x08, 0x08,  /* '4' */
    0xF8, 0x80, 0xF8, 0x08, 0xF8,  /* '5' */
    0xF8, 0x80, 0xF8, 0x88, 0xF8,  /* '6' */
    0xF8, 0x08, 0x10, 0x20, 0x20,  /* '7' */
    0xF8, 0x88, 0xF8, 0x88, 0xF8,  /* '8' */
    0xF8, 0x88, 0xF8, 0x08, 0xF8,  /* '9' */
    0x00, 0x80, 0x00, 0x80, 0x00,  /* ':' */
    0x00, 0x80, 0x00, 0x80, 0x80,  /* ';' */
    0x20, 0x40, 0x80, 0x40, 0x20,  /* '<' */
    0x00, 0xF8, 0x00, 0xF8, 0x00,  /* '=' */
    0x80, 0x40, 0x20, 0x40, 0x80,  /* '>' */
    0x70, 0x88, 0x30, 0x00, 0x20,  /* '?' */
    0x70, 0x88, 0xB8, 0x80, 0x70,  /* '@' */
    0xF8, 0x88, 0xF8, 0x88, 0x88,  /* 'A' */
    0xF0, 0x88, 0xF0, 0x88, 0xF0,  /* 'B' */
    0xF8, 0x80, 0x80, 0x80, 0xF8,  /* 'C' */
    0xF0, 0x88, 0x88, 0x88, 0xF0,  /* 'D' */
    0xF8, 0x80, 0xF8, 0x80, 0xF8,  /* 'E' */
    0xF8, 0x80, 0xF0, 0x80, 0x80,  /* 'F' */
    0xF8, 0x80, 0xB8, 0x88, 0xF8,  /* 'G' */
    0x88, 0x88, 0xF8, 0x88, 0x88,  /* 'H' */
    0xF8, 0x20, 0x20, 0x20, 0xF8,  /* 'I' */
    0x18, 0x08, 0x08, 0x88, 0xF8,  /* 'J' */
    0x88, 0x90, 0xE0, 0x90, 0x88,  /* 'K' */
    0x80, 0x80, 0x80, 0x80, 0xF8,  /* 'L' */
    0x88, 0xD8, 0xA8, 0x88, 0x88,  /* 'M' */
    0x88, 0xC8, 0xA8, 0x98, 0x88,  /* 'N' */
    0x70, 0x88, 0x88, 0x88, 0x70,  /* 'O' */
    0xF8, 0x88, 0xF8, 0x80, 0x80,  /* 'P' */
    0x70, 0x88, 0x88, 0x98, 0x78,  /* 'Q' */
    0xF8, 0x88, 0xF8, 0x90, 0x88,  /* 'R' */
    0x78, 0x80, 0x70, 0x08, 0xF0,  /* 'S' */
    0xF8, 0x20, 0x20, 0x20, 0x20,  /* 'T' */
    0x88, 0x88, 0x88, 0x88, 0x70,  /* 'U' */
    0x88, 0x88, 0x88, 0x50, 0x20,  /* 'V' */
    0x88, 0x88, 0xA8, 0xD8, 0x88,  /* 'W' */
    0x88, 0x50, 0x20, 0x50, 0x88,  /* 'X' */
    0x88, 0x50, 0x20, 0x20, 0x20,  /* 'Y' */
    0xF8, 0x10, 0x20, 0x40, 0xF8,  /* 'Z' */
};

/* the degree sign, in the same style (a small ring, left-aligned) */
#define DEG '\x01'
static const uint8_t DEGREE[5] = { 0x40, 0xA0, 0x40, 0x00, 0x00 };

static const uint8_t *glyph(char c)
{
    if (c == DEG)
        return DEGREE;
    c = (char)toupper((unsigned char)c);
    if (c < 32 || c > 90)
        c = ' ';
    return FONT + (c - 32) * 5;
}

/* Advance-free width: narrow marks use their real width, space 3. */
static int glyph_w(char c)
{
    if (c == ' ')
        return 3;
    if (c == DEG || strchr(".:;!,'", c)) {
        const uint8_t *g = glyph(c);
        int w = 1;
        for (int r = 0; r < 5; r++)
            for (int col = 4; col >= 0; col--)
                if (g[r] & (0x80 >> col)) {
                    if (col + 1 > w)
                        w = col + 1;
                    break;
                }
        return w;
    }
    return 5;
}

int rst_text_width(const char *s)
{
    int w = 0;
    for (; *s; s++)
        w += glyph_w(*s) + 1;
    return w ? w - 1 : 0;
}

/* ----------------------------------------------------------------- panel */

#define PAD 2           /* font pixels around the text */
#define LINE_H 7        /* 5 + 2 */
#define GAP 6           /* least space between a label and its value */
#define BACKDROP RS_OV_BACKDROP  /* black at 62.5%: the scaler's fast path */
#define LABEL 0xaaaaaau

/* Text at screen pixel (sx, sy), `sc` screen pixels per font pixel. */
static void put_text(uint32_t *buf, int bw, int bh, int sx, int sy, int sc, const char *s,
                     uint32_t colour)
{
    for (; *s; s++) {
        const uint8_t *g = glyph(*s);
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 5; c++)
                if (g[r] & (0x80 >> c))
                    for (int yy = 0; yy < sc; yy++)
                        for (int xx = 0; xx < sc; xx++) {
                            int x = sx + c * sc + xx, y = sy + r * sc + yy;
                            if (x < bw && y < bh)
                                buf[y * bw + x] = 0xff000000u | colour;
                        }
        sx += (glyph_w(*s) + 1) * sc;
    }
}

static int lines_width(const rst_line *l, int n)
{
    int fw = 0;
    for (int i = 0; i < n; i++) {
        int need = rst_text_width(l[i].label) + GAP + rst_text_width(l[i].value);
        if (need > fw)
            fw = need;
    }
    return fw;
}

void rst_render(uint32_t *buf, int max_w, int max_h, const rst_line *lines, int n,
                const rst_line *small, int nsmall, int min_w, int *w, int *h)
{
    /* inner width in screen pixels: the wider of the two sections */
    int iw = lines_width(lines, n) * RST_SCALE;
    if (nsmall && lines_width(small, nsmall) * RST_SCALE_SMALL > iw)
        iw = lines_width(small, nsmall) * RST_SCALE_SMALL;
    if (min_w - 2 * PAD * RST_SCALE > iw)
        iw = min_w - 2 * PAD * RST_SCALE;
    int x0 = PAD * RST_SCALE, x1 = x0 + iw;
    int big_h = (n * LINE_H - 2) * RST_SCALE;
    /* (a line's gap between the sections) */
    int small_y = PAD * RST_SCALE + big_h + LINE_H * RST_SCALE_SMALL;
    int pw = iw + 2 * PAD * RST_SCALE;
    int ph = nsmall ? small_y + (nsmall * LINE_H - 2) * RST_SCALE_SMALL + PAD * RST_SCALE
                    : big_h + 2 * PAD * RST_SCALE;
    if (pw > max_w)
        pw = max_w;
    if (ph > max_h)
        ph = max_h;
    for (int i = 0; i < pw * ph; i++)
        buf[i] = BACKDROP;
    for (int i = 0; i < n; i++) {
        int y = (PAD + i * LINE_H) * RST_SCALE;
        put_text(buf, pw, ph, x0, y, RST_SCALE, lines[i].label, LABEL);
        put_text(buf, pw, ph, x1 - rst_text_width(lines[i].value) * RST_SCALE, y, RST_SCALE,
                 lines[i].value, lines[i].colour);
    }
    for (int i = 0; i < nsmall; i++) {
        int y = small_y + i * LINE_H * RST_SCALE_SMALL;
        put_text(buf, pw, ph, x0, y, RST_SCALE_SMALL, small[i].label, LABEL);
        put_text(buf, pw, ph, x1 - rst_text_width(small[i].value) * RST_SCALE_SMALL, y,
                 RST_SCALE_SMALL, small[i].value, small[i].colour);
    }
    *w = pw;
    *h = ph;
}

/* --------------------------------------------------------------- parsing */

int rst_parse_stat(const char *text, uint64_t *idle, int max)
{
    int n = 0;
    for (const char *p = text; p && *p && n < max; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        unsigned long long v[5] = { 0 };
        int core;
        if (strncmp(p, "cpu", 3) != 0 || !isdigit((unsigned char)p[3]))
            continue;
        if (sscanf(p, "cpu%d %llu %llu %llu %llu %llu", &core, &v[0], &v[1], &v[2], &v[3],
                   &v[4]) < 6)
            continue;
        idle[n++] = v[3] + v[4];                /* idle + iowait */
    }
    return n;
}

int rst_parse_meminfo(const char *text, long *total_kb, long *avail_kb)
{
    const char *t = strstr(text, "MemTotal:"), *a = strstr(text, "MemAvailable:");
    if (!t || !a)
        return -1;
    *total_kb = strtol(t + 9, NULL, 10);
    *avail_kb = strtol(a + 13, NULL, 10);
    return 0;
}

static int read_file(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    size_t k = fread(buf, 1, n - 1, f);
    fclose(f);
    buf[k] = 0;
    return (int)k;
}

static long read_long(const char *path, int base)
{
    char b[64];
    if (read_file(path, b, sizeof(b)) <= 0)
        return -1;
    return strtol(b, NULL, base);
}

/* ---------------------------------------------------- the sampling thread */

#define MAXCORES 8

static struct {
    pthread_mutex_t lock;
    pthread_t thread;
    int running, started;
    /* latest readings (-1: unavailable) */
    long temp_mc, mhz, max_mhz, throttled;
    int cores, load[MAXCORES];
    long mem_total_kb, mem_avail_kb;
    double synth_load;          /* share of one core, 0..1 */
    int underruns, underruns_new;
    /* previous counters */
    uint64_t idle[MAXCORES];
    double idle_at;
    double synth_cpu, synth_audio;
} S = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* Throttling flags: the Pi firmware's GET_THROTTLED property (bit 0
 * under-voltage, 1 ARM clock capped, 2 throttled, 3 soft temperature
 * limit; bits 16-19: the same, at some point since boot), asked through
 * /dev/vcio, the firmware mailbox `vcgencmd get_throttled` also uses (the
 * Pi kernel has no sysfs file for it). Asked with 0, which leaves the
 * since-boot bits alone. -1 when there is no Pi firmware (other boards). */
#define VCIO_PROPERTY _IOWR(100, 0, char *)
#define GET_THROTTLED 0x00030046u

static long read_throttled(void)
{
    static int fd = -2;
    if (fd == -2)
        fd = open("/dev/vcio", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    /* size, request; tag, value size, request/response, value; end tag */
    uint32_t b[7] = { sizeof(b), 0, GET_THROTTLED, 4, 0, 0, 0 };
    if (ioctl(fd, VCIO_PROPERTY, b) < 0 || b[1] != 0x80000000u || !(b[4] & 0x80000000u))
        return -1;
    return (long)b[5];
}

static void sample(void)
{
    char buf[4096];
    long temp = read_long("/sys/class/thermal/thermal_zone0/temp", 10);
    long khz = read_long("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 10);
    long maxkhz = read_long("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", 10);
    long thr = read_throttled();
    uint64_t idle[MAXCORES];
    double at = rst_now();
    int cores = read_file("/proc/stat", buf, sizeof(buf)) > 0
                    ? rst_parse_stat(buf, idle, MAXCORES) : 0;
    long mt = -1, ma = -1;
    if (read_file("/proc/meminfo", buf, sizeof(buf)) > 0)
        rst_parse_meminfo(buf, &mt, &ma);
    double cpu, audio;
    rm_load(&cpu, &audio);
    int under = ra_underruns();

    pthread_mutex_lock(&S.lock);
    S.temp_mc = temp;
    S.mhz = khz > 0 ? khz / 1000 : -1;
    S.max_mhz = maxkhz > 0 ? maxkhz / 1000 : -1;
    S.throttled = thr;
    /* Load = wall time minus idle time. Not /proc/stat's busy columns:
     * with tick-based accounting those are snapshots every 4 ms of what
     * each core happens to run, and DOOM's short bursts locked to the
     * display's vsync can fall between the snapshots for long stretches
     * (0% while the game is busy). With the tickless kernel, idle time is
     * measured exactly, from when cores actually sleep and wake. */
    double hz = (double)sysconf(_SC_CLK_TCK), wall = (at - S.idle_at) * hz;
    for (int i = 0; i < cores; i++) {
        double d = (double)(idle[i] - S.idle[i]);
        int load = S.cores == cores && wall > 0 ? (int)(100.0 * (1.0 - d / wall) + 0.5) : 0;
        S.load[i] = load < 0 ? 0 : load > 100 ? 100 : load;
        S.idle[i] = idle[i];
    }
    S.idle_at = at;
    S.cores = cores;
    S.mem_total_kb = mt;
    S.mem_avail_kb = ma;
    S.synth_load = audio > S.synth_audio ? (cpu - S.synth_cpu) / (audio - S.synth_audio) : 0;
    S.synth_cpu = cpu;
    S.synth_audio = audio;
    S.underruns_new = under - S.underruns;
    S.underruns = under;
    pthread_mutex_unlock(&S.lock);
}

static void *sampler(void *arg)
{
    (void)arg;
    while (__atomic_load_n(&S.running, __ATOMIC_RELAXED)) {
        sample();
        for (int i = 0; i < 10 && __atomic_load_n(&S.running, __ATOMIC_RELAXED); i++)
            usleep(100000);
    }
    return NULL;
}

/* -------------------------------------------------------------- frames */

static struct {
    int level, refresh_hz;      /* (refresh_hz: the frame rate aimed for) */
    double win_start, last_frame;
    int frames;
    double sum_interval, worst, logic, display;
    rv_timing t0;
    /* the panel */
    uint32_t *panel;
    int pw, ph, min_w, dirty, have, nlines;
    rst_line lines[15];
    rst_line video[RST_MAX_VIDEO];      /* the small lines at the foot */
    int nvideo;
    double game_cpu;            /* DOOM's thread's CPU time at the window's start */
    int skip;                   /* rst_loading: leave the next frame out */
    char simple[4][24];         /* the simple level's lines */
    int have_simple;
    double log_at;
} F;

int rst_level_from_env(void)
{
    const char *e = getenv("RQUAKE_STATS");
    if (e && *e) {
        if (!strcasecmp(e, "verbose") || !strcmp(e, "2"))
            return RST_VERBOSE;
        if (!strcasecmp(e, "simple") || !strcmp(e, "1"))
            return RST_SIMPLE;
        return RST_OFF;
    }
    e = getenv("RQUAKE_SHOW_FPS");
    return e && atoi(e) ? RST_SIMPLE : RST_OFF;
}

/* CPU time of the calling thread (DOOM's: rst_start and rst_frame run on
 * it), from the scheduler's exact runtime, not tick samples. */
static double thread_cpu(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

double rst_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

int rst_level(void)
{
    return F.level;
}

void rst_start(int level, int target_fps)
{
    F.level = level;
    F.refresh_hz = target_fps > 0 ? target_fps : 60;
    if (level == RST_OFF)
        return;
    if (level == RST_VERBOSE)
        F.panel = calloc((size_t)640 * 640, sizeof(uint32_t));
    F.win_start = F.last_frame = F.log_at = rst_now();
    F.game_cpu = thread_cpu();
    rv_get_timing(&F.t0);
    sample();                           /* baselines for the deltas */
    S.running = 1;
    S.started = pthread_create(&S.thread, NULL, sampler, NULL) == 0;
}

void rst_stop(void)
{
    if (S.started) {
        __atomic_store_n(&S.running, 0, __ATOMIC_RELAXED);
        pthread_join(S.thread, NULL);
        S.started = 0;
    }
    free(F.panel);
    F.panel = NULL;
}

void rst_add_logic(double s)
{
    F.logic += s;
}

void rst_add_display(double s)
{
    F.display += s;
}

#define WHITE 0xffffffu
#define YELLOW 0xffd23cu
#define RED 0xff4b3cu

static void line(int i, const char *label, uint32_t colour, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void line(int i, const char *label, uint32_t colour, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(F.lines[i].value, sizeof(F.lines[i].value), fmt, ap);
    va_end(ap);
    F.lines[i].label = label;
    F.lines[i].colour = colour;
}

/* A second's measurements -> the panel's lines. */
static void second_done(double now)
{
    rv_timing t;
    rv_get_timing(&t);
    int n = F.frames ? F.frames : 1;
    double span = now - F.win_start;
    double period = 1.0 / F.refresh_hz;
    double fps = F.frames / span, avg = F.sum_interval / n * 1000, worst = F.worst * 1000;
    double scale = (t.scale - F.t0.scale) / n * 1000;
    double wait_p = (t.wait_present - F.t0.wait_present) / n * 1000;
    double wait_r = (t.wait_ready - F.t0.wait_ready) / n * 1000;
    /* (buffered: the scaling runs beside the drawing, on the presenter,
     * so it isn't part of the display time) */
    double render = F.display / n * 1000 - (t.buffered ? 0 : scale) - wait_p;
    if (render < 0)
        render = 0;
    /* the scaler's helper threads (bands 2..n), as a share of one core,
     * so GAME (DOOM's own thread) plus HELPERS is everything DOOM uses */
    double helpers = (t.helper_cpu - F.t0.helper_cpu) / span;
    F.t0 = t;
    /* DOOM's thread's share of one core: the game's headroom (frames
     * start dropping near 100%), whichever core it runs on */
    double cpu = thread_cpu(), game = (cpu - F.game_cpu) / span;
    F.game_cpu = cpu;

    pthread_mutex_lock(&S.lock);
    int i = 0;
    line(i++, "FPS", fps < F.refresh_hz * 0.8 ? RED : fps < F.refresh_hz - 1.5 ? YELLOW : WHITE,
         "%.0f", fps);
    line(i++, "FRAME", WHITE, "%.1f MS", avg);
    line(i++, "WORST", worst > period * 2500 ? RED : worst > period * 1500 ? YELLOW : WHITE,
         "%.1f MS", worst);
    line(i++, "RENDER", WHITE, "%.1f MS", render);
    line(i++, "SCALE", WHITE, "%.1f MS", scale);
    line(i++, "VSYNC", WHITE, "%.1f MS", wait_r + wait_p);
    line(i++, "GAME", game >= 0.95 ? RED : game >= 0.8 ? YELLOW : WHITE, "%.0f%%", game * 100);
    if (t.bands > 1)
        line(i++, "HELPERS", WHITE, "%dX %.0f%%", t.bands - 1, helpers * 100);
    else
        line(i++, "HELPERS", LABEL, "OFF");
    /* current/maximum clock. Below the maximum is normal (the governor
     * saves power when there's little to do); yellow only when the
     * firmware caps or throttles it (as THROTTLE says) */
    if (S.mhz > 0 && S.max_mhz > 0)
        line(i++, "CPU", S.throttled > 0 && (S.throttled & 0xe) ? YELLOW : WHITE, "%ld/%ld MHZ",
             S.mhz, S.max_mhz);
    else if (S.mhz > 0)
        line(i++, "CPU", WHITE, "%ld MHZ", S.mhz);
    else
        line(i++, "CPU", LABEL, "N/A");
    if (S.temp_mc >= 0)
        line(i++, "TEMP", S.temp_mc >= 80000 ? RED : S.temp_mc >= 70000 ? YELLOW : WHITE,
             "%ld" "\x01" "C", (S.temp_mc + 500) / 1000);
    else
        line(i++, "TEMP", LABEL, "N/A");
    {
        char b[32] = "";
        size_t k = 0;
        int hot = 0;
        for (int c = 0; c < S.cores && k < sizeof(b); c++) {
            k += (size_t)snprintf(b + k, sizeof(b) - k, c ? " %d" : "%d", S.load[c]);
            hot |= S.load[c] >= 90;
        }
        if (S.cores)
            line(i++, "CORES", hot ? YELLOW : WHITE, "%s%%", b);
        else
            line(i++, "CORES", LABEL, "N/A");
    }
    if (S.mem_total_kb > 0) {
        long used = (S.mem_total_kb - S.mem_avail_kb) / 1024, tot = S.mem_total_kb / 1024;
        line(i++, "RAM", S.mem_avail_kb * 10 < S.mem_total_kb ? YELLOW : WHITE, "%ld/%ldMB",
             used, tot);
    } else
        line(i++, "RAM", LABEL, "N/A");
    line(i++, "MUSIC", S.synth_load >= 0.8 ? RED : S.synth_load >= 0.5 ? YELLOW : WHITE,
         "%.1f%%", S.synth_load * 100);
    if (S.underruns_new > 0)
        line(i++, "AUDIO", RED, "%d DROPS", S.underruns_new);
    else if (S.underruns > 0)
        line(i++, "AUDIO", YELLOW, "OK (%d)", S.underruns);
    else
        line(i++, "AUDIO", WHITE, "OK");
    if (S.throttled < 0)
        line(i++, "THROTTLE", LABEL, "N/A");
    else if (S.throttled & 0x1)
        line(i++, "THROTTLE", RED, "UNDERVOLT");
    else if (S.throttled & 0x4)
        line(i++, "THROTTLE", RED, "THROTTLED");
    else if (S.throttled & 0xa)
        line(i++, "THROTTLE", YELLOW, "CAPPED");
    else if (S.throttled & 0xf0000)
        line(i++, "THROTTLE", YELLOW, "EARLIER");
    else
        line(i++, "THROTTLE", WHITE, "OK");
    long temp_mc = S.temp_mc;
    pthread_mutex_unlock(&S.lock);

    F.nlines = i;
    F.dirty = 1;
    /* the simple level's four lines (DOOM's HUD font: no degree sign) */
    snprintf(F.simple[0], sizeof(F.simple[0]), "FPS %.0f", fps);
    snprintf(F.simple[1], sizeof(F.simple[1]), "FRAME %.1f MS", avg);
    snprintf(F.simple[2], sizeof(F.simple[2]), "GAME %.0f%%", game * 100);
    if (temp_mc >= 0)
        snprintf(F.simple[3], sizeof(F.simple[3]), "TEMP %ldC", (temp_mc + 500) / 1000);
    else
        snprintf(F.simple[3], sizeof(F.simple[3]), "TEMP N/A");
    F.have_simple = 1;
    if (now - F.log_at >= 10) {           /* for comparing builds in the log */
        F.log_at = now;
        printf("stats:");
        for (int k = 0; k < i; k++) {
            printf(" %s=", F.lines[k].label);
            for (const char *c = F.lines[k].value; *c; c++)
                if (*c != DEG)
                    putchar(*c == ' ' ? '_' : *c);
        }
        printf("\n");
        fflush(stdout);
    }
    F.win_start = now;
    F.frames = 0;
    F.sum_interval = F.worst = F.logic = F.display = 0;
}

void rst_set_video(const rst_line *lines, int n)
{
    if (n > RST_MAX_VIDEO)
        n = RST_MAX_VIDEO;
    pthread_mutex_lock(&S.lock);
    for (int i = 0; i < n; i++)
        F.video[i] = lines[i];
    F.nvideo = n;
    F.min_w = 0;                        /* (it may get narrower) */
    F.dirty = 1;
    pthread_mutex_unlock(&S.lock);
}

void rst_loading(void)
{
    F.skip = 1;
}

void rst_frame(void)
{
    if (F.level == RST_OFF)
        return;
    double now = rst_now(), dt = now - F.last_frame;
    F.last_frame = now;
    if (F.skip) {
        /* the frame after a level load: left out, time and all */
        F.skip = 0;
        F.win_start += dt;
        return;
    }
    F.frames++;
    F.sum_interval += dt;
    if (dt > F.worst)
        F.worst = dt;
    if (now - F.win_start >= 1.0)
        second_done(now);
}

const uint32_t *rst_panel(int *w, int *h)
{
    if (F.level != RST_VERBOSE || !F.panel)
        return NULL;
    if (F.dirty) {
        pthread_mutex_lock(&S.lock);
        rst_render(F.panel, 640, 640, F.lines, F.nlines, F.video, F.nvideo, F.min_w,
                   &F.pw, &F.ph);
        pthread_mutex_unlock(&S.lock);
        /* never narrower than before: no jitter as numbers change */
        if (F.pw > F.min_w)
            F.min_w = F.pw;
        F.dirty = 0;
        F.have = 1;
    }
    if (!F.have)
        return NULL;
    *w = F.pw;
    *h = F.ph;
    return F.panel;
}

int rst_simple_lines(const char **lines)
{
    if (F.level == RST_OFF || !F.have_simple)
        return 0;
    for (int i = 0; i < 4; i++)
        lines[i] = F.simple[i];
    return 4;
}
