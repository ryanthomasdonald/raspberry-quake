/*
 * cardpick.h - which ALSA sound card(s) to try, in order (pure logic,
 * unit-tested in tests/test_cardpick.c; audio_alsa.c feeds it the cards
 * the kernel has registered).
 *
 * RQUAKE_AUDIO_CARD:
 *   (unset/empty)   "Headphones": the Pi 4's 3.5 mm jack
 *   auto            a USB sound card if one is plugged in, else HDMI
 *                   (vc4hdmi0, then vc4hdmi1: the first port that accepts
 *                   sound, i.e. has a TV or monitor with speakers on it),
 *                   else the Pi 4 jack. The Pi 5 default: it has no jack.
 *   usb             the first USB sound card only
 *   hdmi            the HDMI ports only
 *   <name or N>     that card (by id, e.g. "vc4hdmi1", or number)
 *
 * Each card is opened through the ALSA device its hardware needs
 * (cp_device): the Pi 4 jack directly (hw:), HDMI through alsa-lib's
 * "hdmi:" definition, because vc4's HDMI only takes IEC958 subframes,
 * and USB through "plughw:", which converts to the formats and rates a
 * USB DAC offers (many take only 48 kHz, or 24-bit samples).
 */
#ifndef RQUAKE_CARDPICK_H
#define RQUAKE_CARDPICK_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef enum { CP_OTHER, CP_JACK, CP_HDMI, CP_USB } cp_kind;

typedef struct {
    int index;          /* ALSA card number */
    char id[32];        /* card id, e.g. "Headphones", "vc4hdmi0", "Device" */
    char driver[32];    /* ctl driver name, e.g. "USB-Audio" */
} cp_card;

static inline cp_kind cp_kind_of(const cp_card *c)
{
    if (strcmp(c->driver, "USB-Audio") == 0)
        return CP_USB;
    if (strncmp(c->id, "vc4hdmi", 7) == 0)
        return CP_HDMI;
    if (strcmp(c->id, "Headphones") == 0)
        return CP_JACK;
    return CP_OTHER;
}

/* Fill order[] (room for max) with indexes into c[] to try, best first;
 * returns how many. */
static inline int cp_order(const cp_card *c, int n, const char *want,
                           int *order, int max)
{
    int k = 0;
    if (!want || !*want)
        want = "Headphones";

    if (!strcasecmp(want, "auto") || !strcasecmp(want, "usb") ||
        !strcasecmp(want, "hdmi")) {
        static const cp_kind AUTO[] = { CP_USB, CP_HDMI, CP_JACK };
        int auto_ = !strcasecmp(want, "auto");
        cp_kind only = !strcasecmp(want, "usb") ? CP_USB : CP_HDMI;
        for (int a = 0; a < (auto_ ? 3 : 1); a++) {
            cp_kind kind = auto_ ? AUTO[a] : only;
            /* within a kind, lower ids first: vc4hdmi0 before vc4hdmi1 */
            int used[64] = { 0 };
            for (;;) {
                int best = -1;
                for (int i = 0; i < n && i < 64; i++)
                    if (!used[i] && cp_kind_of(&c[i]) == kind &&
                        (best < 0 || strcmp(c[i].id, c[best].id) < 0 ||
                         (strcmp(c[i].id, c[best].id) == 0 &&
                          c[i].index < c[best].index)))
                        best = i;
                if (best < 0)
                    break;
                used[best] = 1;
                if (k < max)
                    order[k++] = best;
            }
        }
        return k;
    }

    /* a card by id, or by number */
    char *end;
    long num = strtol(want, &end, 10);
    int by_num = *end == '\0';
    for (int i = 0; i < n; i++)
        if ((by_num && c[i].index == num) || (!by_num && strcmp(c[i].id, want) == 0)) {
            if (k < max)
                order[k++] = i;
            break;
        }
    return k;
}

/* The ALSA device string to open card c with. */
static inline void cp_device(const cp_card *c, char *buf, size_t size)
{
    switch (cp_kind_of(c)) {
    case CP_HDMI:
        snprintf(buf, size, "hdmi:CARD=%d,DEV=0", c->index);
        break;
    case CP_USB:
        snprintf(buf, size, "plughw:%d,0", c->index);
        break;
    default:
        /* hw: talk to the card directly: no software mixing/resampling */
        snprintf(buf, size, "hw:%d,0", c->index);
        break;
    }
}

/* Whether the device may resample (snd_pcm_set_params' soft_resample):
 * only through plughw, for USB DACs without 44.1 kHz. */
static inline int cp_resample(const cp_card *c)
{
    return cp_kind_of(c) == CP_USB;
}

#endif
