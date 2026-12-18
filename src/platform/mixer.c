/*
 * mixer.c - the software mixer behind audio.h. No I/O, so it can be unit
 * tested on any machine (src/tests/test_mixer.c).
 *
 * Levels: a sample is (s - 128), -128..127, times the voice volume (0..127),
 * times the effects master level RA_SFX_GAIN_Q8 (-3 dB). At full volume one
 * sound therefore peaks at 127 * 128 * 0.707 = 11494, about -9 dBFS, which
 * leaves headroom for overlapping loud sounds plus music; beyond that the
 * sum clamps at full scale, as the original mixer did.
 */
#include "audio.h"

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

typedef struct {
    const uint8_t *data;
    uint32_t len;           /* samples */
    uint64_t pos;           /* 32.32 fixed point position in samples */
    uint64_t step;          /* 32.32 fixed point source samples per frame */
    int lvol, rvol;         /* 0..127 */
    int handle;             /* 0 = free */
} voice;

static struct {
    pthread_mutex_t lock;
    voice v[RA_MAX_VOICES];
    int next_handle;
    _Atomic(ra_source_fn) source;
} M = { .lock = PTHREAD_MUTEX_INITIALIZER, .next_handle = 1 };

static int clampvol(int v)
{
    return v < 0 ? 0 : v > 127 ? 127 : v;
}

void ra_mixer_reset(void)
{
    pthread_mutex_lock(&M.lock);
    memset(M.v, 0, sizeof(M.v));
    pthread_mutex_unlock(&M.lock);
}

static voice *find(int handle)
{
    if (handle <= 0)
        return NULL;
    for (int i = 0; i < RA_MAX_VOICES; i++)
        if (M.v[i].handle == handle)
            return &M.v[i];
    return NULL;
}

int ra_play(const uint8_t *samples, uint32_t len, int rate, int lvol,
            int rvol)
{
    if (!samples || len == 0 || rate <= 0)
        return 0;
    pthread_mutex_lock(&M.lock);
    voice *slot = NULL;
    for (int i = 0; i < RA_MAX_VOICES; i++)
        if (!M.v[i].handle) {
            slot = &M.v[i];
            break;
        }
    int h = 0;
    if (slot) {
        h = M.next_handle++;
        if (M.next_handle <= 0)          /* wrapped: keep handles > 0 */
            M.next_handle = 1;
        slot->data = samples;
        slot->len = len;
        slot->pos = 0;
        slot->step = ((uint64_t)rate << 32) / RA_OUT_RATE;
        slot->lvol = clampvol(lvol);
        slot->rvol = clampvol(rvol);
        slot->handle = h;
    }
    pthread_mutex_unlock(&M.lock);
    return h;
}

void ra_stop(int handle)
{
    pthread_mutex_lock(&M.lock);
    voice *v = find(handle);
    if (v)
        v->handle = 0;
    pthread_mutex_unlock(&M.lock);
}

int ra_playing(int handle)
{
    pthread_mutex_lock(&M.lock);
    int r = find(handle) != NULL;
    pthread_mutex_unlock(&M.lock);
    return r;
}

void ra_set_volume(int handle, int lvol, int rvol)
{
    pthread_mutex_lock(&M.lock);
    voice *v = find(handle);
    if (v) {
        v->lvol = clampvol(lvol);
        v->rvol = clampvol(rvol);
    }
    pthread_mutex_unlock(&M.lock);
}

void ra_set_source(ra_source_fn fn)
{
    atomic_store(&M.source, fn);
}

static inline int16_t sat16(int32_t x)
{
    return x > 32767 ? 32767 : x < -32768 ? -32768 : (int16_t)x;
}

void ra_mix(int16_t *out, int frames)
{
    static int32_t acc[2 * 4096];
    while (frames > 0) {
        int n = frames > 4096 ? 4096 : frames;
        memset(acc, 0, sizeof(int32_t) * 2 * (size_t)n);

        pthread_mutex_lock(&M.lock);
        for (int i = 0; i < RA_MAX_VOICES; i++) {
            voice *v = &M.v[i];
            if (!v->handle)
                continue;
            for (int f = 0; f < n; f++) {
                uint32_t idx = (uint32_t)(v->pos >> 32);
                if (idx >= v->len) {
                    v->handle = 0;          /* finished */
                    break;
                }
                /* linear interpolation between this sample and the next */
                int32_t s0 = (int32_t)v->data[idx] - 128;
                int32_t s1 = idx + 1 < v->len
                           ? (int32_t)v->data[idx + 1] - 128 : s0;
                uint32_t frac = (uint32_t)(v->pos >> 16) & 0xffff;
                int32_t s = s0 + (((s1 - s0) * (int32_t)frac) >> 16);
                acc[2 * f]     += s * v->lvol;
                acc[2 * f + 1] += s * v->rvol;
                v->pos += v->step;
            }
        }
        pthread_mutex_unlock(&M.lock);

        for (int f = 0; f < 2 * n; f++)         /* effects master level */
            acc[f] = (acc[f] * RA_SFX_GAIN_Q8) >> 8;

        ra_source_fn src = atomic_load(&M.source);
        if (src)
            src(acc, n);

        for (int f = 0; f < 2 * n; f++)
            out[f] = sat16(acc[f]);
        out += 2 * n;
        frames -= n;
    }
}
