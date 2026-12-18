/*
 * audio_alsa.c - audio.h backend for the device, using alsa-lib.
 *
 * Output: the Raspberry Pi 4's 3.5 mm jack (ALSA card "Headphones",
 * driver snd-bcm2835, enabled by dtparam=audio=on), or on the Pi 5, which
 * has no jack, HDMI or a USB sound card. Settings:
 *   RQUAKE_AUDIO=0          no sound
 *   RQUAKE_AUDIO_CARD=name  another card by name or number, e.g. "vc4hdmi0",
 *                          or "auto" / "usb" / "hdmi" (see cardpick.h)
 *   RQUAKE_AUDIO_DEVICE=dev any ALSA device string instead (e.g. "null")
 *   RQUAKE_AUDIO_HW_DB=dB   the jack's hardware level (default 0, the max)
 *   RQUAKE_AUDIO_LATENCY_MS output buffering (default 60)
 *
 * Why alsa-lib and not tinyalsa: with tinyalsa, snd-bcm2835 accepted audio
 * about 70x faster than real time and the jack stayed silent (see
 * docs/DEVELOPMENT.md). With the same card, kernel and firmware, alsa-lib's
 * aplay and speaker-test play correctly, so the device is driven the same
 * way they drive it.
 *
 * The jack is a PWM output that hard-clips just above digital full scale
 * at 0 dB of hardware gain; its "PCM" control goes up to +4 dB, which
 * distorts badly. The hardware gain is therefore pinned at RQUAKE_AUDIO_HW_DB
 * (never above 0 dB) and all mixing headroom is digital.
 */
#define _GNU_SOURCE
#include "audio.h"
#include "cardpick.h"

#include <alsa/asoundlib.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHUNK_FRAMES 512        /* mixed and written per loop (~11.6 ms) */

static struct {
    snd_pcm_t *pcm;
    char name[64];
    unsigned long long frames;  /* written to the device */
    int peak;                   /* loudest sample sent */
    int errors;                 /* underruns / write errors recovered */
    pthread_t thread;
    atomic_int running;         /* stop flag shared with the audio thread */
} A;

/* Wait up to 3 s for an ALSA card to appear (the launcher loads the
 * driver just before starting us). Returns its index, or -1. */
static int wait_for_card(const char *card)
{
    for (int i = 0; i < 30; i++) {
        int idx = snd_card_get_index(card);
        if (idx >= 0)
            return idx;
        usleep(100 * 1000);
    }
    return -1;
}

static void list_cards(void)
{
    int card = -1, any = 0;
    while (snd_card_next(&card) == 0 && card >= 0) {
        char *name = NULL, *longname = NULL;
        snd_card_get_name(card, &name);
        snd_card_get_longname(card, &longname);
        fprintf(stderr, "audio:   card %d: %s (%s)\n", card,
                name ? name : "?", longname ? longname : "?");
        free(name);
        free(longname);
        any = 1;
    }
    if (!any)
        fprintf(stderr, "audio:   (none: no sound driver is loaded)\n");
}

/* Pin the hardware volume. bcm2835 headphones: simple control "PCM",
 * -102.39..+4.00 dB. Other cards are left alone. */
static void set_hw_volume(int card)
{
    snd_mixer_t *m = NULL;
    char hw[16];
    snprintf(hw, sizeof(hw), "hw:%d", card);
    if (snd_mixer_open(&m, 0) < 0)
        return;
    if (snd_mixer_attach(m, hw) < 0 ||
        snd_mixer_selem_register(m, NULL, NULL) < 0 ||
        snd_mixer_load(m) < 0) {
        snd_mixer_close(m);
        return;
    }
    snd_mixer_selem_id_t *sid;
    snd_mixer_selem_id_alloca(&sid);
    snd_mixer_selem_id_set_name(sid, "PCM");
    snd_mixer_elem_t *e = snd_mixer_find_selem(m, sid);
    long lo, hi;
    if (e && snd_mixer_selem_has_playback_volume(e) &&
        snd_mixer_selem_get_playback_dB_range(e, &lo, &hi) == 0 &&
        lo == -10239 && hi == 400) {
        const char *env = getenv("RQUAKE_AUDIO_HW_DB");
        long v = (long)((env && *env ? atof(env) : 0.0) * 100);
        if (v > 0)
            v = 0;      /* never above 0 dB: the jack clips */
        if (v < lo)
            v = lo;
        snd_mixer_selem_set_playback_dB_all(e, v, 0);
        if (snd_mixer_selem_has_playback_switch(e))
            snd_mixer_selem_set_playback_switch_all(e, 1);
        fprintf(stderr, "audio: hardware volume %.2f dB\n", v / 100.0);
    }
    snd_mixer_close(m);
}

static void *audio_thread(void *arg)
{
    (void)arg;
    static int16_t buf[CHUNK_FRAMES * 2];
    while (atomic_load(&A.running)) {
        ra_mix(buf, CHUNK_FRAMES);
        for (int i = 0; i < CHUNK_FRAMES * 2; i++) {
            int v = buf[i] < 0 ? -buf[i] : buf[i];
            if (v > A.peak)
                A.peak = v;
        }
        const int16_t *p = buf;
        snd_pcm_uframes_t left = CHUNK_FRAMES;
        while (left > 0 && atomic_load(&A.running)) {
            snd_pcm_sframes_t n = snd_pcm_writei(A.pcm, p, left);
            if (n < 0) {
                /* underrun (EPIPE) or suspend: recover and carry on */
                if (__atomic_fetch_add(&A.errors, 1, __ATOMIC_RELAXED) < 5)
                    fprintf(stderr, "audio: %s\n", snd_strerror((int)n));
                if (snd_pcm_recover(A.pcm, (int)n, 1) < 0)
                    break;
                continue;
            }
            p += n * 2;
            left -= (snd_pcm_uframes_t)n;
            A.frames += (unsigned long long)n;
        }
    }
    return NULL;
}

#define MAX_CARDS 16

/* The registered sound cards: number, id and driver. */
static int scan_cards(cp_card *c, int max)
{
    int n = 0, card = -1;
    while (n < max && snd_card_next(&card) == 0 && card >= 0) {
        char hw[16];
        snd_ctl_t *ctl;
        snd_ctl_card_info_t *info;
        snd_ctl_card_info_alloca(&info);
        snprintf(hw, sizeof(hw), "hw:%d", card);
        if (snd_ctl_open(&ctl, hw, 0) < 0)
            continue;
        if (snd_ctl_card_info(ctl, info) == 0) {
            c[n].index = card;
            snprintf(c[n].id, sizeof(c[n].id), "%s", snd_ctl_card_info_get_id(info));
            snprintf(c[n].driver, sizeof(c[n].driver), "%s",
                     snd_ctl_card_info_get_driver(info));
            n++;
        }
        snd_ctl_close(ctl);
    }
    return n;
}

/* A USB device with an audio interface (class 01) is plugged in: its card
 * may still be on its way (the driver is loaded by mdev at boot). */
static int usb_audio_plugged(void)
{
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d)
        return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d))) {
        if (!strchr(e->d_name, ':'))
            continue;       /* interfaces are named like 1-1.2:1.0 */
        char path[300], cls[8] = "";
        snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/bInterfaceClass", e->d_name);
        FILE *f = fopen(path, "r");
        if (f) {
            if (fgets(cls, sizeof(cls), f) && strtol(cls, NULL, 16) == 1)
                found = 1;
            fclose(f);
        }
    }
    closedir(d);
    return found;
}

/* Open name as the output; 0 on success (A.pcm set). */
static int open_device(const char *name, int resample)
{
    snprintf(A.name, sizeof(A.name), "%s", name);
    int err = snd_pcm_open(&A.pcm, A.name, SND_PCM_STREAM_PLAYBACK, 0);
    if (err < 0) {
        fprintf(stderr, "audio: %s: %s\n", A.name, snd_strerror(err));
        A.pcm = NULL;
        return -1;
    }
    const char *l = getenv("RQUAKE_AUDIO_LATENCY_MS");
    unsigned latency_us = (unsigned)((l && *l ? atoi(l) : 60) * 1000);
    err = snd_pcm_set_params(A.pcm, SND_PCM_FORMAT_S16_LE,
                             SND_PCM_ACCESS_RW_INTERLEAVED, 2, RA_OUT_RATE,
                             resample, latency_us);
    if (err < 0) {
        fprintf(stderr, "audio: %s: %s\n", A.name, snd_strerror(err));
        snd_pcm_close(A.pcm);
        A.pcm = NULL;
        return -1;
    }
    return 0;
}

/* RQUAKE_AUDIO_CARD=auto/usb/hdmi: wait for the cards (up to 3 s; longer
 * for a USB sound card that is plugged in but not registered yet), then
 * try them in cardpick.h's order. An HDMI port refuses sound until its
 * screen is on, so a failed pass is retried for a few seconds. Returns
 * the card number opened, or -1. */
static int open_auto(const char *want)
{
    cp_card c[MAX_CARDS];
    int order[MAX_CARDS];
    int n = 0, k = 0;
    int usb_wait = usb_audio_plugged();
    for (int i = 0; i < 30; i++) {
        n = scan_cards(c, MAX_CARDS);
        k = cp_order(c, n, want, order, MAX_CARDS);
        int have_usb = k > 0 && cp_kind_of(&c[order[0]]) == CP_USB;
        if (k > 0 && (!usb_wait || have_usb))
            break;
        usleep(100 * 1000);
    }
    for (int pass = 0; pass < 10 && k > 0; pass++) {
        for (int j = 0; j < k; j++) {
            char dev[64];
            cp_device(&c[order[j]], dev, sizeof(dev));
            if (open_device(dev, cp_resample(&c[order[j]])) == 0) {
                fprintf(stderr, "audio: card %d \"%s\" (%s)\n", c[order[j]].index,
                        c[order[j]].id, c[order[j]].driver);
                return c[order[j]].index;
            }
        }
        usleep(300 * 1000);
        n = scan_cards(c, MAX_CARDS);
        k = cp_order(c, n, want, order, MAX_CARDS);
    }
    fprintf(stderr, "audio: no usable sound card for RQUAKE_AUDIO_CARD=%s; "
            "running silent. Cards present:\n", want);
    list_cards();
    return -1;
}

int ra_init(void)
{
    const char *e = getenv("RQUAKE_AUDIO");
    if (e && *e && atoi(e) == 0) {
        fprintf(stderr, "audio: disabled (RQUAKE_AUDIO=0)\n");
        return -1;
    }

    int card = -1;
    const char *dev = getenv("RQUAKE_AUDIO_DEVICE");
    const char *want = getenv("RQUAKE_AUDIO_CARD");
    if (!want || !*want)
        want = "Headphones";
    if (dev && *dev) {
        if (open_device(dev, 0) < 0) {
            fprintf(stderr, "audio: running silent\n");
            return -1;
        }
    } else if (!strcasecmp(want, "auto") || !strcasecmp(want, "usb") ||
               !strcasecmp(want, "hdmi")) {
        card = open_auto(want);
        if (card < 0)
            return -1;
    } else {
        card = wait_for_card(want);
        if (card < 0) {
            fprintf(stderr, "audio: no ALSA card \"%s\"; running silent. "
                    "Cards present:\n", want);
            list_cards();
            return -1;
        }
        /* the device this kind of card needs (the jack: hw:, directly) */
        cp_card c[MAX_CARDS];
        int n = scan_cards(c, MAX_CARDS), resample = 0;
        snprintf(A.name, sizeof(A.name), "hw:%d,0", card);
        char name[64];
        snprintf(name, sizeof(name), "%s", A.name);
        for (int i = 0; i < n; i++)
            if (c[i].index == card) {
                cp_device(&c[i], name, sizeof(name));
                resample = cp_resample(&c[i]);
            }
        if (open_device(name, resample) < 0) {
            fprintf(stderr, "audio: running silent\n");
            return -1;
        }
    }
    if (card >= 0)
        set_hw_volume(card);

    snd_pcm_uframes_t buffer = 0, period = 0;
    snd_pcm_get_params(A.pcm, &buffer, &period);

    ra_mixer_reset();
    atomic_store(&A.running, 1);
    if (pthread_create(&A.thread, NULL, audio_thread, NULL) != 0) {
        atomic_store(&A.running, 0);
        snd_pcm_close(A.pcm);
        A.pcm = NULL;
        return -1;
    }
    fprintf(stderr, "audio: %s, %d Hz stereo, buffer %lu frames "
            "(%.0f ms), period %lu\n", A.name, RA_OUT_RATE,
            (unsigned long)buffer, buffer * 1000.0 / RA_OUT_RATE,
            (unsigned long)period);
    return 0;
}

void ra_shutdown(void)
{
    if (!A.pcm)
        return;
    atomic_store(&A.running, 0);
    pthread_join(A.thread, NULL);
    /* One line that tells, after the fact, whether sound was clocked out
     * in real time: "played" should match how long the game ran. */
    fprintf(stderr, "audio: played %.1f s to %s, loudest sample %d "
            "(%.1f dBFS), %d underruns/errors\n",
            A.frames / (double)RA_OUT_RATE, A.name, A.peak,
            A.peak ? 20.0 * log10(A.peak / 32768.0) : -999.0, A.errors);
    snd_pcm_drop(A.pcm);
    snd_pcm_close(A.pcm);
    A.pcm = NULL;
}

int ra_underruns(void)
{
    return __atomic_load_n(&A.errors, __ATOMIC_RELAXED);
}
