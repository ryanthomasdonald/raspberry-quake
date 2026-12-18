/*
 * disc.h - a CD image described by a CUE sheet (BIN/CUE, as ripping tools
 * write them): its tracks, the data track's 2048-byte sectors, the files
 * of its ISO 9660 filesystem, and its audio tracks as raw CD audio
 * (16-bit little-endian stereo, 44100 Hz).
 *
 * Handles one BIN for the whole disc or one per track, MODE1/2352,
 * MODE1/2048 and MODE2/2352 data tracks, and AUDIO tracks (BINARY: little
 * endian, as rippers write them; MOTOROLA: big endian, swapped on read).
 *
 * No dependencies beyond the C library: used by rquake-cd (which unpacks
 * the game) and by Quake itself (which plays the music tracks).
 */
#ifndef RQUAKE_DISC_H
#define RQUAKE_DISC_H

#include <stdint.h>
#include <stdio.h>

#define DT_MAX_TRACKS 99

typedef enum { DT_AUDIO, DT_MODE1_2352, DT_MODE1_2048, DT_MODE2_2352 } dt_mode;

typedef struct {
    int number;                 /* 1..99, as the CUE numbers them */
    dt_mode mode;
    int swap;                   /* audio stored big endian (MOTOROLA) */
    char path[512];             /* the file holding it */
    long long offset;           /* byte offset of INDEX 01 in that file */
    long long sectors;          /* up to the next track (or the file's end) */
} dt_track;

typedef struct {
    int ntracks;
    dt_track track[DT_MAX_TRACKS];
    /* the data track's open file and the filesystem's root directory */
    FILE *data;
    const dt_track *dtrack;
    uint32_t root_lba, root_size;
    char volume[33];            /* the ISO volume label */
} dt_disc;

/* Read a CUE sheet. Returns 0, or -1 with a reason in err. */
int dt_open(dt_disc *d, const char *cue_path, char *err, size_t errlen);
void dt_close(dt_disc *d);

/* The track numbered n (1-based), or NULL. */
const dt_track *dt_track_by_number(const dt_disc *d, int n);
/* Seconds of audio in a track. */
double dt_track_seconds(const dt_track *t);
static inline int dt_sector_size(const dt_track *t)
{
    return t->mode == DT_MODE1_2048 ? 2048 : 2352;
}

/* The first data track's filesystem: 0 when it has one (fills volume). */
int dt_iso_open(dt_disc *d);
/* Read `count` 2048-byte sectors from the data track at lba. 0 or -1. */
int dt_read_sectors(dt_disc *d, uint32_t lba, uint32_t count, uint8_t *out);
/* Look up a path ("QUAKE/RESOURCE.1": / separated, case ignored, ISO's
 * ";1" ignored). Fills the file's first sector and size; 0 or -1. */
int dt_iso_find(dt_disc *d, const char *path, uint32_t *lba, uint32_t *size);
/* List a directory ("" = root): calls fn per entry (name without ";1",
 * is_dir). Stops when fn returns nonzero. 0, or -1 if not found. */
int dt_iso_list(dt_disc *d, const char *path,
                int (*fn)(void *ctx, const char *name, int is_dir,
                          uint32_t lba, uint32_t size), void *ctx);
/* A whole file into memory (malloc'd); NULL on failure. */
uint8_t *dt_iso_load(dt_disc *d, const char *path, uint32_t *size);

/* Audio: an open reader on one track, frame = 4 bytes (L, R, 16-bit). */
typedef struct {
    FILE *f;
    long long start, frames, pos;   /* pos in frames from the track's start */
    int swap;
} dt_audio;
int  dt_audio_open(dt_audio *a, const dt_track *t);
/* Up to n frames into out (interleaved L, R); returns frames read. */
int  dt_audio_read(dt_audio *a, int16_t *out, int n);
void dt_audio_rewind(dt_audio *a);
void dt_audio_close(dt_audio *a);

#endif
