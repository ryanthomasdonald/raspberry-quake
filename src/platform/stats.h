/*
 * stats.h - the in-game stats overlay (RQUAKE_STATS = off | simple | verbose).
 *
 * "simple" is four lines (FPS, frame time, GAME, temperature) drawn by the
 * engine in DOOM's own HUD font, top right, with no backdrop.
 * "verbose" is a panel in the top-right corner of the image, drawn after
 * scaling in perfectly square screen pixels (3x3 per font pixel, on every
 * screen and in every video mode) with a translucent backdrop: frame
 * times, where the time goes, the CPU's clock, load, temperature and
 * throttling, RAM, the music synth's load and the audio output's health.
 *
 * Costs nothing when off. Verbose: frame timings are a few clock reads
 * per frame; the system is sampled once a second on a background thread;
 * the panel is redrawn once a second and blended in while the scaler
 * builds each row (no screen read-back).
 *
 * The 5x5 font is the user's own design ("Bespoke 5x5", made for another
 * project of theirs and contributed to this one), plus a degree sign and
 * a rebuilt percent sign in the same style.
 */
#ifndef RQUAKE_STATS_H
#define RQUAKE_STATS_H

#include <stddef.h>
#include <stdint.h>

enum { RST_OFF = 0, RST_SIMPLE = 1, RST_VERBOSE = 2 };

/* RQUAKE_STATS=off|simple|verbose (the older RQUAKE_SHOW_FPS=1: simple). */
int rst_level_from_env(void);

/* Start collecting at `level` (verbose starts the sampling thread);
 * target_fps is the frame rate the game aims for (the display's refresh
 * rate when smooth, 35 when classic), for judging FPS and frame times. */
void rst_start(int level, int target_fps);
void rst_stop(void);
int  rst_level(void);

double rst_now(void);               /* monotonic seconds */
void rst_add_logic(double seconds);   /* game logic (tics) this frame */
void rst_add_display(double seconds); /* drawing + presenting this frame */
void rst_frame(void);               /* once per presented frame */
/* A level (or the intermission) is loading: the next presented frame
 * carries that one-off work, done while the picture stands still, so it
 * isn't counted in FPS or WORST (they're for stutter you can see). */
void rst_loading(void);

/* The simple level's lines (FPS, frame time, GAME, temperature), for the
 * engine to draw in its HUD font; returns 4, or 0 before the first second
 * has been measured. The strings stay valid until the next second. */
int rst_simple_lines(const char **lines);

/* The verbose panel (premultiplied 0xAARRGGBB, w x h screen pixels), or
 * NULL before the first second has been measured. */
const uint32_t *rst_panel(int *w, int *h);

/* ---- building blocks, exposed for the tests ---- */

/* Per-core idle time (idle + iowait, in clock ticks) from /proc/stat
 * ("cpuN ..." lines); returns the number of cores found (at most max).
 * Load is then wall time minus idle (see stats.c: why not busy time). */
int rst_parse_stat(const char *text, uint64_t *idle, int max);
/* MemTotal and MemAvailable (kB) from /proc/meminfo; 0 on success. */
int rst_parse_meminfo(const char *text, long *total_kb, long *avail_kb);

#define RST_SCALE 3     /* screen pixels per font pixel */
#define RST_SCALE_SMALL 2       /* ...in the video lines, below */

typedef struct {
    const char *label;
    char value[32];
    uint32_t colour;    /* the value's colour, 0xRRGGBB */
} rst_line;

/* The video lines at the panel's foot (the display, its mode, how the
 * game is scaled onto it: for diagnosing from a photo), smaller than the
 * rest. Copied; set once the display is up (and again if it changes). */
#define RST_MAX_VIDEO 14
void rst_set_video(const rst_line *lines, int n);

/* Width of text in font pixels (narrow characters are narrow). */
int rst_text_width(const char *s);
/* Draw the panel into buf (max_w x max_h screen pixels); returns its
 * size in *w, *h. min_w: the panel is at least this wide (screen pixels),
 * so it doesn't jitter as numbers change. `small` (nsmall lines, may be
 * 0) follow, at RST_SCALE_SMALL. */
void rst_render(uint32_t *buf, int max_w, int max_h, const rst_line *lines, int n,
                const rst_line *small, int nsmall, int min_w, int *w, int *h);

#endif
