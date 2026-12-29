/*
 * audio.h - sound effect output: a small software mixer feeding a single
 * stereo 16-bit stream.
 *
 * Sounds are DOOM-style unsigned 8-bit mono samples at any rate (11025 Hz
 * for the IWADs). They are resampled with linear interpolation to the
 * output rate (44100 Hz, exactly 4x DOOM's rate) and mixed into 16-bit
 * stereo on a dedicated thread, so playback never stutters while the game
 * is busy (level loads, the screen melt).
 *
 * Backends: audio_alsa.c (the device, via alsa-lib) and audio_wav.c (host
 * testing: records the output to a WAV file). The mixer itself is in
 * mixer.c and has no I/O.
 */
#ifndef RQUAKE_AUDIO_H
#define RQUAKE_AUDIO_H

#include <stdint.h>

#define RA_OUT_RATE   44100
#define RA_MAX_VOICES 16
/* Sound effect master level, Q8 fixed point: 181/256 = -3.0 dB, so one
 * full-volume effect peaks at -9 dBFS. Leaves headroom when effects and
 * music are both at the top of their sliders, and balances effects
 * against the music (tuned by ear on a Pi 4 with an SC-55 soundfont). */
#define RA_SFX_GAIN_Q8 181

/* Open the output and start the mixing thread. Returns 0 on success,
 * -1 if there is no usable output (the game then runs silently). */
int  ra_init(void);
void ra_shutdown(void);
/* Output underruns (and other recovered write errors) so far (stats). */
int  ra_underruns(void);

/* Start a sound. samples: unsigned 8-bit mono, len bytes, at `rate` Hz.
 * The data must stay valid while it plays. lvol/rvol: 0..127.
 * Returns a handle (> 0), or 0 if no voice was available. */
int  ra_play(const uint8_t *samples, uint32_t len, int rate,
             int lvol, int rvol);
void ra_stop(int handle);
int  ra_playing(int handle);
void ra_set_volume(int handle, int lvol, int rvol);

/* A second sound source mixed in after the voices (the music synth).
 * It adds `frames` stereo frames to acc (interleaved L, R) at the same
 * scale as the voices: 32767 = full scale. Called on the audio thread,
 * outside the voice lock; NULL removes it. */
typedef void (*ra_source_fn)(int32_t *acc, int frames);
void ra_set_source(ra_source_fn fn);
#ifdef __EMSCRIPTEN__
/* The browser build (audio_web.c): the window minimized (1) or back (0). */
void ra_web_pause(int paused);
#endif

/* ---- mixer core (mixer.c), used by the backends and the tests ---- */
void ra_mixer_reset(void);
/* Mix `frames` stereo frames (interleaved L, R) into out. Locks
 * internally; safe to call from the audio thread while the game calls
 * ra_play() and friends. */
void ra_mix(int16_t *out, int frames);

#endif
