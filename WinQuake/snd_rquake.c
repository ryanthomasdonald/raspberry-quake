/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// snd_rquake.c -- Raspberry Quake sound output (replaces snd_linux.c).
//
// Quake mixes its sounds itself (snd_dma.c, snd_mix.c) into a ring buffer
// that a 1996 sound card played by DMA, always a little ahead of where
// the card is reading. Here the "card" is src/platform's audio thread
// (ALSA on the Pi, a WAV file on a PC): its mixer calls rq_source() for
// every period, which takes the next frames out of the ring (clearing
// them, so a stalled game falls silent instead of looping), adds the CD
// music (cd_rquake.c), and moves the read position Quake asks about in
// SNDDMA_GetDMAPos.
//
// 16-bit stereo at 44100 Hz, the output's own rate: Quake resamples its
// 11025 Hz effects once, when it loads them.

#include <stdatomic.h>
#include <stdint.h>

#include "quakedef.h"
#include "audio.h"

#define	RING_FRAMES	16384			// 0.37 s; must be a power of two

extern volatile dma_t	*shm;
extern volatile dma_t	sn;

static int16_t		ring[RING_FRAMES * 2];
static atomic_uint	read_frames;	// frames taken out so far
static int			audio_up;

void CDAudio_Mix (int32_t *acc, int frames);	// cd_rquake.c

// on the audio thread: the next `frames` stereo frames into acc
static void rq_source (int32_t *acc, int frames)
{
	unsigned	pos = atomic_load (&read_frames);
	int			i, idx;

	for (i = 0; i < frames; i++)
	{
		idx = ((pos + i) & (RING_FRAMES - 1)) * 2;
		acc[2*i] += ring[idx];
		acc[2*i+1] += ring[idx+1];
		ring[idx] = ring[idx+1] = 0;
	}
	atomic_store (&read_frames, pos + frames);
	CDAudio_Mix (acc, frames);
}

qboolean SNDDMA_Init (void)
{
	if (ra_init () < 0)
	{
		Con_Printf ("No sound output found: playing silently\n");
		return false;
	}
	memset (ring, 0, sizeof(ring));
	atomic_store (&read_frames, 0);

	shm = &sn;
	shm->splitbuffer = 0;
	shm->samplebits = 16;
	shm->speed = RA_OUT_RATE;
	shm->channels = 2;
	shm->samples = RING_FRAMES * 2;		// (mono samples)
	shm->samplepos = 0;
	shm->submission_chunk = 1;
	shm->soundalive = true;
	shm->gamealive = true;
	shm->buffer = (unsigned char *)ring;

	ra_set_source (rq_source);
	audio_up = 1;
	return true;
}

int SNDDMA_GetDMAPos (void)
{
	if (!audio_up)
		return 0;
	shm->samplepos = (atomic_load (&read_frames) & (RING_FRAMES - 1)) * 2;
	return shm->samplepos;
}

void SNDDMA_Shutdown (void)
{
	if (!audio_up)
		return;
	ra_set_source (NULL);
	ra_shutdown ();
	audio_up = 0;
}

void SNDDMA_Submit (void)
{
}

// Is the audio output running? (cd_rquake.c: music needs it)
int SNDDMA_Running (void)
{
	return audio_up;
}
