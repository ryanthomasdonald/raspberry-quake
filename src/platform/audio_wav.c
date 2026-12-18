/*
 * audio_wav.c - host-only stand-in for audio_alsa.c.
 *
 * Runs the same mixer on a thread paced in real time and records the
 * output to RQUAKE_FAKE_AUDIO_OUT (a 44.1 kHz 16-bit stereo WAV file), so
 * the whole sound path can be checked and listened to on a PC. Without
 * that variable the game runs silent.
 */
#define _GNU_SOURCE
#include "audio.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PERIOD_FRAMES 512

static struct {
    FILE *f;
    pthread_t thread;
    atomic_int running;     /* stop flag shared with the audio thread */
    uint32_t frames;
} W;

static void put16(FILE *f, uint16_t v) { fputc(v & 255, f); fputc(v >> 8, f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xffff); put16(f, v >> 16); }

static void write_header(void)
{
    uint32_t bytes = W.frames * 4;
    fseek(W.f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, W.f); put32(W.f, 36 + bytes);
    fwrite("WAVEfmt ", 1, 8, W.f); put32(W.f, 16);
    put16(W.f, 1); put16(W.f, 2); put32(W.f, RA_OUT_RATE);
    put32(W.f, RA_OUT_RATE * 4); put16(W.f, 4); put16(W.f, 16);
    fwrite("data", 1, 4, W.f); put32(W.f, bytes);
    fseek(W.f, 0, SEEK_END);
}

static void *wav_thread(void *arg)
{
    (void)arg;
    static int16_t buf[PERIOD_FRAMES * 2];
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (atomic_load(&W.running)) {
        ra_mix(buf, PERIOD_FRAMES);
        fwrite(buf, sizeof(int16_t), PERIOD_FRAMES * 2, W.f); /* LE host */
        W.frames += PERIOD_FRAMES;
        next.tv_nsec += (long)PERIOD_FRAMES * 1000000000L / RA_OUT_RATE;
        while (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    return NULL;
}

int ra_init(void)
{
    const char *path = getenv("RQUAKE_FAKE_AUDIO_OUT");
    if (!path || !*path)
        return -1;
    W.f = fopen(path, "wb");
    if (!W.f)
        return -1;
    write_header();
    ra_mixer_reset();
    atomic_store(&W.running, 1);
    if (pthread_create(&W.thread, NULL, wav_thread, NULL) != 0) {
        fclose(W.f);
        W.f = NULL;
        return -1;
    }
    fprintf(stderr, "audio: recording to %s\n", path);
    return 0;
}

void ra_shutdown(void)
{
    if (!W.f)
        return;
    atomic_store(&W.running, 0);
    pthread_join(W.thread, NULL);
    write_header();
    fclose(W.f);
    W.f = NULL;
}

int ra_underruns(void)
{
    return 0;   /* a file never underruns */
}
