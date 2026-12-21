/*
 * rquake-cd - the user's Quake CD image (BIN/CUE) in, a playable game out.
 *
 *   rquake-cd info CUE           what's on the disc (tracks, game data)
 *   rquake-cd install CUE DIR    unpack the game into DIR/id1/, then
 *                                write DIR/id1/rquake-cd.txt (the mark of
 *                                a complete install: see below)
 *   rquake-cd find DIR           print the first .cue in DIR (exit 1: none)
 *   rquake-cd tracks CUE         the audio tracks as JSON (file, byte
 *                                offset, frames, big endian): the web
 *                                package's manifest (web/package.sh)
 *
 * The id Software CD keeps the game inside RESOURCE.1, a self-extracting
 * LHA archive its DOS installer unpacks; other discs (and rebuilt images)
 * may hold ID1/PAK0.PAK as a plain file. Both are handled. Files are
 * written to a temporary name and renamed into place once complete and
 * checked (the archive's CRC), so pulling the power mid-way leaves no
 * half-written pak behind. rquake-cd.txt is written last, once every pak
 * is in place: without it (power cut between pak0 and pak1, say) the
 * launcher installs again at the next start.
 *
 * The music needs no unpacking: Quake plays the audio tracks straight
 * from the BIN (cd_rquake.c).
 */
#define _GNU_SOURCE
#include "disc.h"
#include "lha.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static int write_file(const char *dir, const char *name, const uint8_t *data, size_t n)
{
    char path[1024], tmp[1100];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    snprintf(tmp, sizeof(tmp), "%s.part", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        fprintf(stderr, "rquake-cd: %s: %s\n", tmp, strerror(errno));
        return -1;
    }
    size_t w = fwrite(data, 1, n, f);
    int ok = w == n && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok &= fclose(f) == 0;
    if (!ok || rename(tmp, path) != 0) {
        fprintf(stderr, "rquake-cd: writing %s failed: %s\n", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* "ID1/PAK0.PAK" -> "pak0.pak" if it's in id1/, else NULL */
static const char *in_id1(const char *path, char *out, size_t n)
{
    const char *p = path;
    if (strncasecmp(p, "quake/", 6) == 0)
        p += 6;
    if (strncasecmp(p, "id1/", 4) != 0 || strchr(p + 4, '/') || !p[4])
        return NULL;
    size_t k = 0;
    for (p += 4; *p && k + 1 < n; p++)
        out[k++] = (char)tolower((unsigned char)*p);
    out[k] = 0;
    return out;
}

static int is_pak(const char *name)
{
    size_t l = strlen(name);
    return l > 4 && strcasecmp(name + l - 4, ".pak") == 0;
}

/* ------------------------------------------------------------- RESOURCE.1 */

typedef struct {
    const char *dir;            /* NULL: only list */
    int paks, errors;
    uint32_t bytes;
} unpack_ctx;

static int unpack_cb(void *c, const lha_member *m)
{
    unpack_ctx *u = c;
    char name[256];
    if (!in_id1(m->name, name, sizeof(name)) || !is_pak(name))
        return 0;
    u->paks++;
    u->bytes += m->size;
    if (!u->dir) {
        printf("  id1/%-10s %10u bytes (%s, packed %u)\n", name, m->size,
               m->method, m->packed);
        return 0;
    }
    printf("rquake-cd: unpacking id1/%s (%u MB)\n", name, (m->size + 524288) >> 20);
    fflush(stdout);
    uint8_t *out = malloc(m->size ? m->size : 1);
    if (!out || lha_extract(m, out) < 0) {
        fprintf(stderr, "rquake-cd: id1/%s: damaged (CRC mismatch)\n", name);
        u->errors++;
    } else if (write_file(u->dir, name, out, m->size) < 0)
        u->errors++;
    free(out);
    return 0;
}

/* Find RESOURCE.1 (in the root or one folder down). */
typedef struct { dt_disc *d; char path[300]; } res_ctx;
static int res_root_cb(void *c, const char *name, int is_dir, uint32_t lba, uint32_t size)
{
    res_ctx *r = c;
    if (!is_dir && strcasecmp(name, "RESOURCE.1") == 0) {
        snprintf(r->path, sizeof(r->path), "%s", name);
        return 1;
    }
    return 0;
}
typedef struct { dt_disc *d; char found[300]; } sub_ctx;
static int res_sub_cb(void *c, const char *name, int is_dir, uint32_t lba, uint32_t size)
{
    sub_ctx *s = c;
    if (!is_dir)
        return 0;
    char p[300];
    snprintf(p, sizeof(p), "%s/RESOURCE.1", name);
    uint32_t l, z;
    if (dt_iso_find(s->d, p, &l, &z) == 0) {
        snprintf(s->found, sizeof(s->found), "%s", p);
        return 1;
    }
    return 0;
}

static int find_resource(dt_disc *d, char *out, size_t n)
{
    res_ctx r = { d, "" };
    dt_iso_list(d, "", res_root_cb, &r);
    if (r.path[0]) {
        snprintf(out, n, "%s", r.path);
        return 0;
    }
    sub_ctx s = { d, "" };
    dt_iso_list(d, "", res_sub_cb, &s);
    if (s.found[0]) {
        snprintf(out, n, "%s", s.found);
        return 0;
    }
    return -1;
}

/* ------------------------------------------------ plain ID1/ on the disc */

typedef struct { dt_disc *d; const char *dir; const char *base; int paks, errors; } plain_ctx;
static int plain_cb(void *c, const char *name, int is_dir, uint32_t lba, uint32_t size)
{
    plain_ctx *p = c;
    if (is_dir || !is_pak(name))
        return 0;
    char lower[64], src[300];
    size_t k = 0;
    for (const char *q = name; *q && k + 1 < sizeof(lower); q++)
        lower[k++] = (char)tolower((unsigned char)*q);
    lower[k] = 0;
    p->paks++;
    if (!p->dir) {
        printf("  id1/%-10s %10u bytes (plain file)\n", lower, size);
        return 0;
    }
    snprintf(src, sizeof(src), "%s/%s", p->base, name);
    printf("rquake-cd: copying id1/%s (%u MB)\n", lower, (size + 524288) >> 20);
    fflush(stdout);
    uint32_t sz;
    uint8_t *data = dt_iso_load(p->d, src, &sz);
    if (!data || write_file(p->dir, lower, data, sz) < 0)
        p->errors++;
    free(data);
    return 0;
}

/* Returns paks found (or copied), -1 on errors. */
static int plain_id1(dt_disc *d, const char *dir)
{
    static const char *bases[] = { "ID1", "QUAKE/ID1" };
    for (size_t i = 0; i < sizeof(bases) / sizeof(*bases); i++) {
        plain_ctx p = { d, dir, bases[i], 0, 0 };
        if (dt_iso_list(d, bases[i], plain_cb, &p) == 0 && p.paks)
            return p.errors ? -1 : p.paks;
    }
    return 0;
}

/* -------------------------------------------------------------- commands */

static int open_disc(dt_disc *d, const char *cue)
{
    char err[600];
    if (dt_open(d, cue, err, sizeof(err)) < 0) {
        fprintf(stderr, "rquake-cd: %s\n", err);
        return -1;
    }
    if (dt_iso_open(d) < 0) {
        fprintf(stderr, "rquake-cd: %s: no data track with a filesystem\n", cue);
        return -1;
    }
    return 0;
}

static uint8_t *load_resource(dt_disc *d, uint32_t *size, char *path, size_t n)
{
    if (find_resource(d, path, n) < 0)
        return NULL;
    return dt_iso_load(d, path, size);
}

static int cmd_info(const char *cue)
{
    dt_disc d;
    if (open_disc(&d, cue) < 0)
        return 1;
    printf("disc: %s (%d tracks)\n", d.volume[0] ? d.volume : "(no label)", d.ntracks);
    int audio = 0;
    double secs = 0;
    for (int i = 0; i < d.ntracks; i++) {
        const dt_track *t = &d.track[i];
        double s = dt_track_seconds(t);
        printf("  track %02d  %-6s %3d:%02d\n", t->number,
               t->mode == DT_AUDIO ? "audio" : "data", (int)s / 60, (int)s % 60);
        if (t->mode == DT_AUDIO) {
            audio++;
            secs += s;
        }
    }
    printf("music: %d audio tracks, %d:%02d\n", audio, (int)secs / 60, (int)secs % 60);
    char rpath[300];
    uint32_t rsize;
    uint8_t *res = load_resource(&d, &rsize, rpath, sizeof(rpath));
    int paks = 0;
    if (res) {
        printf("game data: %s (LHA archive, %u bytes)\n", rpath, rsize);
        unpack_ctx u = { NULL, 0, 0, 0 };
        if (lha_list(res, rsize, unpack_cb, &u) < 0)
            printf("  (damaged archive)\n");
        paks = u.paks;
        free(res);
    } else {
        printf("game data: plain files\n");
        paks = plain_id1(&d, NULL);
    }
    dt_close(&d);
    if (paks <= 0) {
        printf("no Quake game data found on this disc\n");
        return 1;
    }
    return 0;
}

static int cmd_install(const char *cue, const char *gamedir)
{
    dt_disc d;
    if (open_disc(&d, cue) < 0)
        return 1;
    char id1[1024];
    snprintf(id1, sizeof(id1), "%s/id1", gamedir);
    mkdir(gamedir, 0755);
    mkdir(id1, 0755);
    char rpath[300];
    uint32_t rsize;
    int paks, errors;
    uint8_t *res = load_resource(&d, &rsize, rpath, sizeof(rpath));
    if (res) {
        unpack_ctx u = { id1, 0, 0, 0 };
        if (lha_list(res, rsize, unpack_cb, &u) < 0) {
            fprintf(stderr, "rquake-cd: %s is damaged\n", rpath);
            u.errors++;
        }
        paks = u.paks;
        errors = u.errors;
        free(res);
    } else {
        paks = plain_id1(&d, id1);
        errors = paks < 0;
    }
    dt_close(&d);
    if (errors) {
        fprintf(stderr, "rquake-cd: the game could not be unpacked\n");
        return 1;
    }
    if (paks <= 0) {
        fprintf(stderr, "rquake-cd: no Quake game data on this disc\n");
        return 1;
    }
    /* the mark of a complete install (the launcher checks for it) */
    char note[1024];
    int n = snprintf(note, sizeof(note),
                     "Unpacked by rquake-cd from %s: %d pak file%s.\n"
                     "Delete this file to unpack the game again at the next start.\n",
                     cue, paks, paks == 1 ? "" : "s");
    if (n < 0 || n >= (int)sizeof(note) ||
        write_file(id1, "rquake-cd.txt", (const uint8_t *)note, (size_t)n) < 0) {
        fprintf(stderr, "rquake-cd: could not write rquake-cd.txt\n");
        return 1;
    }
    printf("rquake-cd: done, %d pak file%s in %s\n", paks, paks == 1 ? "" : "s", id1);
    return 0;
}

/* The audio tracks as JSON, for the browser build (cd_web.c streams them
 * from the image with HTTP Range requests): each track's file (its name
 * next to the CUE), byte offset in it, length in frames (4 bytes each). */
static int cmd_tracks(const char *cue)
{
    dt_disc d;
    char err[600];
    if (dt_open(&d, cue, err, sizeof(err)) < 0) {
        fprintf(stderr, "rquake-cd: %s\n", err);
        return 1;
    }
    printf("{\n");
    int first = 1;
    for (int i = 0; i < d.ntracks; i++) {
        const dt_track *t = &d.track[i];
        if (t->mode != DT_AUDIO)
            continue;
        const char *name = strrchr(t->path, '/');
        name = name ? name + 1 : t->path;
        printf("%s  \"%d\": { \"file\": \"", first ? "" : ",\n", t->number);
        for (const char *c = name; *c; c++)     /* (JSON string) */
            if (*c == '"' || *c == '\\')
                printf("\\%c", *c);
            else
                putchar(*c);
        printf("\", \"offset\": %lld, \"frames\": %lld%s }",
               t->offset, t->sectors * 588, t->swap ? ", \"bigEndian\": true" : "");
        first = 0;
    }
    printf("\n}\n");
    dt_close(&d);
    return 0;
}

static int cmd_find(const char *dir)
{
    DIR *dh = opendir(dir);
    if (!dh)
        return 1;
    char best[512] = "";
    struct dirent *e;
    while ((e = readdir(dh))) {
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l < 5 || strcasecmp(e->d_name + l - 4, ".cue") != 0)
            continue;
        if (!best[0] || strcasecmp(e->d_name, best) < 0)   /* (first by name) */
            snprintf(best, sizeof(best), "%s", e->d_name);
    }
    closedir(dh);
    if (!best[0])
        return 1;
    printf("%s/%s\n", dir, best);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "info") == 0)
        return cmd_info(argv[2]);
    if (argc == 4 && strcmp(argv[1], "install") == 0)
        return cmd_install(argv[2], argv[3]);
    if (argc == 3 && strcmp(argv[1], "find") == 0)
        return cmd_find(argv[2]);
    if (argc == 3 && strcmp(argv[1], "tracks") == 0)
        return cmd_tracks(argv[2]);
    fprintf(stderr, "usage: rquake-cd info CUE\n"
                    "       rquake-cd install CUE GAMEDIR\n"
                    "       rquake-cd find DIR\n"
                    "       rquake-cd tracks CUE\n");
    return 2;
}
