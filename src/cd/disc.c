/*
 * disc.c - CUE sheets, raw CD sectors and ISO 9660 (see disc.h).
 */
#define _GNU_SOURCE
#include "disc.h"

#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static void set_err(char *err, size_t n, const char *fmt, const char *a)
{
    if (err && n)
        snprintf(err, n, fmt, a ? a : "");
}

/* dir/name, or the same name in another case (a CUE written on Windows
 * names "Quake.bin", the card holds "QUAKE.BIN"): the path found, 0/-1. */
static int resolve(const char *dir, const char *name, char *out, size_t n)
{
    struct stat st;
    snprintf(out, n, "%s/%s", dir, name);
    if (stat(out, &st) == 0)
        return 0;
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    DIR *dh = opendir(dir);
    if (!dh)
        return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(dh)))
        if (strcasecmp(e->d_name, base) == 0) {
            snprintf(out, n, "%s/%s", dir, e->d_name);
            found = 0;
            break;
        }
    closedir(dh);
    return found;
}

int dt_open(dt_disc *d, const char *cue_path, char *err, size_t errlen)
{
    memset(d, 0, sizeof(*d));
    FILE *f = fopen(cue_path, "r");
    if (!f) {
        set_err(err, errlen, "can't open %s", cue_path);
        return -1;
    }
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", cue_path);
    char *slash = strrchr(dir, '/');
    if (slash)
        *slash = 0;
    else
        snprintf(dir, sizeof(dir), ".");

    char line[1024], file[512] = "";
    int swap = 0, have_file = 0;
    dt_track *t = NULL;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (isspace((unsigned char)*p))
            p++;
        if (strncasecmp(p, "FILE", 4) == 0 && isspace((unsigned char)p[4])) {
            p += 5;
            while (isspace((unsigned char)*p))
                p++;
            char name[512];
            size_t k = 0;
            if (*p == '"') {
                for (p++; *p && *p != '"' && k + 1 < sizeof(name); p++)
                    name[k++] = *p;
                if (*p == '"')
                    p++;
            } else {
                for (; *p && !isspace((unsigned char)*p) && k + 1 < sizeof(name); p++)
                    name[k++] = *p;
            }
            name[k] = 0;
            while (isspace((unsigned char)*p))
                p++;
            if (strncasecmp(p, "WAVE", 4) == 0 || strncasecmp(p, "MP3", 3) == 0 ||
                strncasecmp(p, "AIFF", 4) == 0) {
                set_err(err, errlen, "%s: WAVE/MP3/AIFF tracks are not supported "
                        "(use a BIN/CUE image)", name);
                fclose(f);
                return -1;
            }
            swap = strncasecmp(p, "MOTOROLA", 8) == 0;
            for (char *q = name; *q; q++)       /* (Windows separators) */
                if (*q == '\\')
                    *q = '/';
            if (resolve(dir, name, file, sizeof(file)) < 0) {
                set_err(err, errlen, "the CUE names %s, which isn't next to it", name);
                fclose(f);
                return -1;
            }
            have_file = 1;
        } else if (strncasecmp(p, "TRACK", 5) == 0) {
            int num;
            char mode[32];
            if (sscanf(p + 5, "%d %31s", &num, mode) != 2 || !have_file)
                continue;
            if (d->ntracks == DT_MAX_TRACKS)
                break;
            t = &d->track[d->ntracks++];
            t->number = num;
            t->swap = swap;
            snprintf(t->path, sizeof(t->path), "%s", file);
            if (strcasecmp(mode, "AUDIO") == 0)
                t->mode = DT_AUDIO;
            else if (strcasecmp(mode, "MODE1/2048") == 0)
                t->mode = DT_MODE1_2048;
            else if (strcasecmp(mode, "MODE2/2352") == 0)
                t->mode = DT_MODE2_2352;
            else
                t->mode = DT_MODE1_2352;
            t->offset = -1;
        } else if (strncasecmp(p, "INDEX", 5) == 0 && t) {
            int idx, mm, ss, ff;
            if (sscanf(p + 5, "%d %d:%d:%d", &idx, &mm, &ss, &ff) == 4 && idx == 1)
                t->offset = ((long long)mm * 60 * 75 + ss * 75 + ff) *
                            dt_sector_size(t);
        }
    }
    fclose(f);
    if (d->ntracks == 0) {
        set_err(err, errlen, "%s has no tracks", cue_path);
        return -1;
    }
    /* lengths: to the next track in the same file, else the file's end */
    for (int i = 0; i < d->ntracks; i++) {
        dt_track *a = &d->track[i];
        if (a->offset < 0)
            a->offset = 0;
        long long end;
        if (i + 1 < d->ntracks && strcmp(d->track[i + 1].path, a->path) == 0 &&
            d->track[i + 1].offset >= 0)
            end = d->track[i + 1].offset;
        else {
            struct stat st;
            end = stat(a->path, &st) == 0 ? (long long)st.st_size : a->offset;
        }
        a->sectors = end > a->offset ? (end - a->offset) / dt_sector_size(a) : 0;
    }
    return 0;
}

void dt_close(dt_disc *d)
{
    if (d->data)
        fclose(d->data);
    d->data = NULL;
}

const dt_track *dt_track_by_number(const dt_disc *d, int n)
{
    for (int i = 0; i < d->ntracks; i++)
        if (d->track[i].number == n)
            return &d->track[i];
    return NULL;
}

double dt_track_seconds(const dt_track *t)
{
    return t->sectors / 75.0;
}

/* ------------------------------------------------------------ data track */

int dt_read_sectors(dt_disc *d, uint32_t lba, uint32_t count, uint8_t *out)
{
    const dt_track *t = d->dtrack;
    if (!t || !d->data)
        return -1;
    int ss = dt_sector_size(t);
    int skip = t->mode == DT_MODE1_2352 ? 16 : t->mode == DT_MODE2_2352 ? 24 : 0;
    if ((long long)lba + count > t->sectors)
        return -1;
    if (ss == 2048) {
        if (fseeko(d->data, t->offset + (long long)lba * 2048, SEEK_SET) != 0 ||
            fread(out, 2048, count, d->data) != count)
            return -1;
        return 0;
    }
    uint8_t raw[2352];
    if (fseeko(d->data, t->offset + (long long)lba * ss, SEEK_SET) != 0)
        return -1;
    for (uint32_t i = 0; i < count; i++) {
        if (fread(raw, ss, 1, d->data) != 1)
            return -1;
        memcpy(out + (size_t)i * 2048, raw + skip, 2048);
    }
    return 0;
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

int dt_iso_open(dt_disc *d)
{
    if (d->data)
        return 0;
    for (int i = 0; i < d->ntracks; i++)
        if (d->track[i].mode != DT_AUDIO) {
            d->dtrack = &d->track[i];
            break;
        }
    if (!d->dtrack || !(d->data = fopen(d->dtrack->path, "rb")))
        return -1;
    uint8_t pvd[2048];
    for (uint32_t s = 16; s < 32; s++) {
        if (dt_read_sectors(d, s, 1, pvd) < 0)
            break;
        if (memcmp(pvd + 1, "CD001", 5) != 0)
            break;
        if (pvd[0] == 1) {                      /* primary descriptor */
            d->root_lba = le32(pvd + 156 + 2);
            d->root_size = le32(pvd + 156 + 10);
            memcpy(d->volume, pvd + 40, 32);
            d->volume[32] = 0;
            for (int k = 31; k >= 0 && d->volume[k] == ' '; k--)
                d->volume[k] = 0;
            return 0;
        }
        if (pvd[0] == 255)
            break;
    }
    fclose(d->data);
    d->data = NULL;
    return -1;
}

/* An entry's name, without ";1" and a trailing dot. */
static void iso_name(const uint8_t *rec, char *out, size_t n)
{
    int len = rec[32];
    size_t k = 0;
    for (int i = 0; i < len && k + 1 < n; i++) {
        char c = (char)rec[33 + i];
        if (c == ';')
            break;
        out[k++] = c;
    }
    if (k && out[k - 1] == '.')
        k--;
    out[k] = 0;
}

typedef int (*entry_fn)(void *ctx, const char *name, int is_dir,
                        uint32_t lba, uint32_t size);

static int walk_dir(dt_disc *d, uint32_t lba, uint32_t size, entry_fn fn, void *ctx)
{
    uint8_t sec[2048];
    for (uint32_t off = 0; off < size; off += 2048) {
        if (dt_read_sectors(d, lba + off / 2048, 1, sec) < 0)
            return -1;
        for (int p = 0; p < 2048 && sec[p]; p += sec[p]) {
            const uint8_t *rec = sec + p;
            if (rec[0] < 34 || p + rec[0] > 2048)
                break;
            if (rec[32] == 1 && (rec[33] == 0 || rec[33] == 1))
                continue;                       /* "." and ".." */
            char name[256];
            iso_name(rec, name, sizeof(name));
            if (fn(ctx, name, (rec[25] & 2) != 0, le32(rec + 2), le32(rec + 10)))
                return 1;
        }
    }
    return 0;
}

typedef struct {
    const char *want;
    size_t len;
    int found, is_dir;
    uint32_t lba, size;
} find_ctx;

static int find_cb(void *c, const char *name, int is_dir, uint32_t lba, uint32_t size)
{
    find_ctx *f = c;
    if (strlen(name) == f->len && strncasecmp(name, f->want, f->len) == 0) {
        f->found = 1;
        f->is_dir = is_dir;
        f->lba = lba;
        f->size = size;
        return 1;
    }
    return 0;
}

static int lookup(dt_disc *d, const char *path, int *is_dir, uint32_t *lba, uint32_t *size)
{
    if (dt_iso_open(d) < 0)
        return -1;
    uint32_t l = d->root_lba, s = d->root_size;
    int dir = 1;
    const char *p = path;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        const char *e = strchr(p, '/');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (!dir)
            return -1;
        find_ctx f = { p, len, 0, 0, 0, 0 };
        if (walk_dir(d, l, s, find_cb, &f) < 0 || !f.found)
            return -1;
        l = f.lba;
        s = f.size;
        dir = f.is_dir;
        p += len;
    }
    *is_dir = dir;
    *lba = l;
    *size = s;
    return 0;
}

int dt_iso_find(dt_disc *d, const char *path, uint32_t *lba, uint32_t *size)
{
    int dir;
    if (lookup(d, path, &dir, lba, size) < 0 || dir)
        return -1;
    return 0;
}

int dt_iso_list(dt_disc *d, const char *path, entry_fn fn, void *ctx)
{
    int dir;
    uint32_t lba, size;
    if (lookup(d, path, &dir, &lba, &size) < 0 || !dir)
        return -1;
    return walk_dir(d, lba, size, fn, ctx) < 0 ? -1 : 0;
}

uint8_t *dt_iso_load(dt_disc *d, const char *path, uint32_t *size)
{
    uint32_t lba, sz;
    if (dt_iso_find(d, path, &lba, &sz) < 0)
        return NULL;
    uint32_t secs = (sz + 2047) / 2048;
    uint8_t *buf = malloc((size_t)secs * 2048 + 1);
    if (!buf)
        return NULL;
    if (dt_read_sectors(d, lba, secs, buf) < 0) {
        free(buf);
        return NULL;
    }
    *size = sz;
    return buf;
}

/* ---------------------------------------------------------------- audio */

int dt_audio_open(dt_audio *a, const dt_track *t)
{
    memset(a, 0, sizeof(*a));
    if (!t || t->mode != DT_AUDIO || !(a->f = fopen(t->path, "rb")))
        return -1;
    a->start = t->offset;
    a->frames = t->sectors * 588;       /* 2352 / 4 */
    a->swap = t->swap;
    return fseeko(a->f, a->start, SEEK_SET) == 0 ? 0 : -1;
}

int dt_audio_read(dt_audio *a, int16_t *out, int n)
{
    if (!a->f)
        return 0;
    if (n > a->frames - a->pos)
        n = (int)(a->frames - a->pos);
    if (n <= 0)
        return 0;
    int got = (int)fread(out, 4, (size_t)n, a->f);
    if (got < 0)
        got = 0;
    a->pos += got;
    if (a->swap)
        for (int i = 0; i < got * 2; i++)
            out[i] = (int16_t)(((uint16_t)out[i] >> 8) | ((uint16_t)out[i] << 8));
    return got;
}

void dt_audio_rewind(dt_audio *a)
{
    if (a->f) {
        fseeko(a->f, a->start, SEEK_SET);
        a->pos = 0;
    }
}

void dt_audio_close(dt_audio *a)
{
    if (a->f)
        fclose(a->f);
    memset(a, 0, sizeof(*a));
}
