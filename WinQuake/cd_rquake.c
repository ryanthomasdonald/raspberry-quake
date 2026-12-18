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
// cd_rquake.c -- Raspberry Quake CD music (replaces cd_linux.c).
//
// No CD drive: the music comes from the user's disc image, the BIN/CUE
// the game itself was unpacked from (rquake-cd). Its audio tracks are
// already 44.1 kHz 16-bit stereo, the output's own format, so they are
// played straight from the BIN: a reader thread keeps a three-second buffer
// filled, and the audio thread mixes it in (CDAudio_Mix, called from
// snd_rquake.c) at the "bgmvolume" level. Track numbers are the disc's,
// as Quake asks for them (each map names its track; track 1 is data).
//
// The image: RQUAKE_CD (a .cue file; the launcher finds it), or -cdimage
// FILE.cue on the command line.

#include <pthread.h>
#include <stdint.h>
#include <time.h>

#include "quakedef.h"
#include "disc.h"

#define	CD_RING		131072			// frames buffered ahead (3 s; a power
										// of two, so the counters wrap cleanly)
#define	CD_CHUNK	4096			// frames per read

static struct
{
	pthread_mutex_t	lock;
	pthread_cond_t	wake;
	pthread_t		thread;
	int				thread_up, quit;

	dt_disc			disc;
	int				have_disc;

	// the ring (frames), filled by the reader, emptied by CDAudio_Mix
	int16_t			*buf;
	unsigned		r, w;

	// what's asked for (game thread), under lock
	int				playing, paused, looping, track;
	unsigned		generation;		// bumped on every play/stop
	int				vol_q8;			// bgmvolume, 0..128 (-6 dB at most)

	// stats: the reader's CPU time and the audio it produced
	double			cpu, audio;
} CD = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

static qboolean	enabled = true;
static float	old_bgmvolume = -1;

static double thread_cpu (void)
{
	struct timespec	t;

	clock_gettime (CLOCK_THREAD_CPUTIME_ID, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}

static void *CD_Reader (void *arg)
{
	dt_audio	a;
	int16_t		chunk[CD_CHUNK * 2];
	unsigned	seen = 0, gen;
	int			track, looping, n, i;
	double		t0;

	memset (&a, 0, sizeof(a));
	pthread_mutex_lock (&CD.lock);
	while (!CD.quit)
	{
		if (CD.generation != seen)		// a new track (or stop)
		{
			seen = CD.generation;
			track = CD.track;
			pthread_mutex_unlock (&CD.lock);
			dt_audio_close (&a);
			if (track > 0)
				dt_audio_open (&a, dt_track_by_number (&CD.disc, track));
			pthread_mutex_lock (&CD.lock);
			continue;
		}
		if (!CD.playing || !a.f || CD_RING - (CD.w - CD.r) < CD_CHUNK)
		{
			pthread_cond_wait (&CD.wake, &CD.lock);
			continue;
		}
		gen = CD.generation;
		looping = CD.looping;
		pthread_mutex_unlock (&CD.lock);

		t0 = thread_cpu ();
		n = dt_audio_read (&a, chunk, CD_CHUNK);
		if (n < CD_CHUNK && looping)		// (seamless loop)
		{
			dt_audio_rewind (&a);
			n += dt_audio_read (&a, chunk + n * 2, CD_CHUNK - n);
		}

		pthread_mutex_lock (&CD.lock);
		CD.cpu += thread_cpu () - t0;
		if (CD.generation != gen)
			continue;				// (asked for something else meanwhile)
		for (i = 0; i < n; i++)
		{
			unsigned	idx = (CD.w + i) % CD_RING;
			CD.buf[idx*2] = chunk[i*2];
			CD.buf[idx*2+1] = chunk[i*2+1];
		}
		CD.w += n;
		CD.audio += n / 44100.0;
		if (n == 0)					// the end of a track played once
			CD.playing = 0;
	}
	pthread_mutex_unlock (&CD.lock);
	dt_audio_close (&a);
	return NULL;
}

// on the audio thread (snd_rquake.c): add the music to acc
void CDAudio_Mix (int32_t *acc, int frames)
{
	int		i, n, vol;

	if (!CD.thread_up)
		return;
	pthread_mutex_lock (&CD.lock);
	if (CD.playing && !CD.paused)
	{
		n = CD.w - CD.r;
		if (n > frames)
			n = frames;
		vol = CD.vol_q8;
		for (i = 0; i < n; i++)
		{
			unsigned	idx = (CD.r + i) % CD_RING;
			acc[2*i] += (CD.buf[idx*2] * vol) >> 8;
			acc[2*i+1] += (CD.buf[idx*2+1] * vol) >> 8;
		}
		CD.r += n;
		pthread_cond_signal (&CD.wake);
	}
	pthread_mutex_unlock (&CD.lock);
}

// the stats panel's MUSIC line: the reader's share of a core
void rm_load (double *cpu_seconds, double *audio_seconds)
{
	pthread_mutex_lock (&CD.lock);
	*cpu_seconds = CD.cpu;
	*audio_seconds = CD.audio;
	pthread_mutex_unlock (&CD.lock);
}

static void CD_Ask (int playing, int track, int looping)
{
	pthread_mutex_lock (&CD.lock);
	CD.playing = playing;
	CD.paused = 0;
	CD.track = track;
	CD.looping = looping;
	CD.generation++;
	CD.r = CD.w = 0;
	pthread_cond_signal (&CD.wake);
	pthread_mutex_unlock (&CD.lock);
}

void CDAudio_Play (byte track, qboolean looping)
{
	const dt_track	*t;

	if (!CD.thread_up || !enabled)
		return;
	t = dt_track_by_number (&CD.disc, track);
	if (!t)
	{
		Con_DPrintf ("CDAudio: no track %i on the disc\n", track);
		return;
	}
	if (t->mode != DT_AUDIO)
	{
		Con_DPrintf ("CDAudio: track %i is not audio\n", track);
		return;
	}
	CD_Ask (1, track, looping);
}

void CDAudio_Stop (void)
{
	if (CD.thread_up)
		CD_Ask (0, 0, 0);
}

void CDAudio_Pause (void)
{
	pthread_mutex_lock (&CD.lock);
	CD.paused = 1;
	pthread_mutex_unlock (&CD.lock);
}

void CDAudio_Resume (void)
{
	pthread_mutex_lock (&CD.lock);
	CD.paused = 0;
	pthread_cond_signal (&CD.wake);
	pthread_mutex_unlock (&CD.lock);
}

static void CD_f (void)
{
	char	*command;
	int		i;

	if (Cmd_Argc () < 2)
		return;
	command = Cmd_Argv (1);

	if (Q_strcasecmp (command, "on") == 0)
		enabled = true;
	else if (Q_strcasecmp (command, "off") == 0)
	{
		CDAudio_Stop ();
		enabled = false;
	}
	else if (Q_strcasecmp (command, "play") == 0)
		CDAudio_Play ((byte)Q_atoi (Cmd_Argv (2)), false);
	else if (Q_strcasecmp (command, "loop") == 0)
		CDAudio_Play ((byte)Q_atoi (Cmd_Argv (2)), true);
	else if (Q_strcasecmp (command, "stop") == 0)
		CDAudio_Stop ();
	else if (Q_strcasecmp (command, "pause") == 0)
		CDAudio_Pause ();
	else if (Q_strcasecmp (command, "resume") == 0)
		CDAudio_Resume ();
	else if (Q_strcasecmp (command, "info") == 0)
	{
		if (!CD.have_disc)
		{
			Con_Printf ("No disc image\n");
			return;
		}
		Con_Printf ("%s: %u tracks\n", CD.disc.volume, CD.disc.ntracks);
		for (i = 0; i < CD.disc.ntracks; i++)
		{
			const dt_track	*t = &CD.disc.track[i];
			double			s = dt_track_seconds (t);
			Con_Printf ("  %2i %s %i:%02i\n", t->number,
						t->mode == DT_AUDIO ? "audio" : "data ",
						(int)s / 60, (int)s % 60);
		}
		if (CD.playing)
			Con_Printf ("Playing track %u%s%s\n", CD.track,
						CD.looping ? ", looping" : "", CD.paused ? ", paused" : "");
	}
}

int CDAudio_Init (void)
{
	char	*cue = getenv ("RQUAKE_CD");
	char	err[600];
	int		i;

	if (cls.state == ca_dedicated || COM_CheckParm ("-nocdaudio"))
		return -1;
	i = COM_CheckParm ("-cdimage");
	if (i && i + 1 < com_argc)
		cue = com_argv[i + 1];
	if (!cue || !*cue)
	{
		Con_Printf ("CD music: no disc image (RQUAKE_CD)\n");
		return -1;
	}
	if (dt_open (&CD.disc, cue, err, sizeof(err)) < 0)
	{
		Con_Printf ("CD music: %s\n", err);
		return -1;
	}
	CD.have_disc = 1;
	CD.buf = malloc (CD_RING * 4);
	if (!CD.buf)
		return -1;
	CD.vol_q8 = 128;
	if (pthread_create (&CD.thread, NULL, CD_Reader, NULL) != 0)
		return -1;
	CD.thread_up = 1;
	Cmd_AddCommand ("cd", CD_f);
	Con_Printf ("CD music: %i tracks from %s\n", CD.disc.ntracks, cue);
	return 0;
}

void CDAudio_Update (void)
{
	if (bgmvolume.value != old_bgmvolume)
	{
		old_bgmvolume = bgmvolume.value;
		if (bgmvolume.value < 0)
			Cvar_SetValue ("bgmvolume", 0);
		else if (bgmvolume.value > 1)
			Cvar_SetValue ("bgmvolume", 1);
		CD.vol_q8 = (int)(bgmvolume.value * 128);	// (-6 dB: see snd_mix.c)
	}
}

void CDAudio_Shutdown (void)
{
	if (!CD.thread_up)
		return;
	pthread_mutex_lock (&CD.lock);
	CD.quit = 1;
	pthread_cond_signal (&CD.wake);
	pthread_mutex_unlock (&CD.lock);
	pthread_join (CD.thread, NULL);
	CD.thread_up = 0;
	dt_close (&CD.disc);
}
