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
// cd_web.c -- Raspberry Quake's CD music in a browser (the web build's
// cd_rquake.c): the real CD audio, straight from the disc image, as on
// the Pi. The image (BIN/CUE) sits on the server next to the game; a
// browser can't load 650 MB, so the track a map asks for is streamed from
// the BIN with HTTP Range requests, a second at a time, a few seconds
// ahead. The samples are the CD's own (44.1 kHz 16-bit stereo, the
// output's format) and go through the game's mixer like the Pi's
// (snd_rquake.c calls CDAudio_Mix), at the same -6 dB.
//
// The page says where the image is and where each audio track starts in
// it (web/package.sh puts them in manifest.json, from rquake-cd's reading
// of the CUE):
//   Module.rquakeDisc = { base: ".../disc/",
//                         tracks: { "2": { file: "QUAKE106.bin", offset: <bytes>,
//                                          frames: <n> }, ... } }
// (one BIN for the whole disc or one per track; "bigEndian": true for an
// image ripped big endian, as the Pi's MOTOROLA)
// Unset: no music.

#include <emscripten.h>
#include <stdint.h>

#include "quakedef.h"

#define	CHUNK	8192			// frames copied per call

static qboolean	enabled = true, initialized = false;
static int		playing, paused, track_now, looping_now;
static int		vol_q8 = 128;	// bgmvolume, 0..128 (-6 dB at most, as the Pi)
static float	old_bgmvolume = -1;
static int16_t	chunk[CHUNK * 2];

EM_JS(int, web_cd_init, (void), {
	var D = Module['rquakeDisc'];
	if (!D || D.base === undefined || !D.tracks)
		return -1;
	var RATE = 44100, AHEAD = 4 * RATE, STEP = RATE;	/* frames */
	var C = { gen: 0, queue: [], qpos: 0, queued: 0, fetching: false,
			  track: null, pos: 0, looping: false, ended: true, failed: false };
	C.has = function (n) { return !!D.tracks[n]; };
	C.start = function (n, looping) {
		C.gen++;
		C.queue = []; C.qpos = 0; C.queued = 0;
		C.track = D.tracks[n]; C.pos = 0; C.looping = looping;
		C.ended = !C.track; C.fetching = false;
		C.refill();
	};
	C.stop = function () {
		C.gen++;
		C.queue = []; C.qpos = 0; C.queued = 0; C.ended = true; C.fetching = false;
	};
	/* keep AHEAD frames fetched: one second per Range request */
	C.refill = function () {
		if (C.fetching || C.ended || C.failed || C.queued >= AHEAD)
			return;
		var t = C.track, gen = C.gen;
		var n = Math.min(STEP, t.frames - C.pos);
		var from = t.offset + C.pos * 4, to = from + n * 4 - 1;
		C.fetching = true;
		fetch(D.base + t.file, { headers: { Range: 'bytes=' + from + '-' + to } }).then(function (r) {
			/* only the bytes asked for: a server that ignores Range would
			 * send the whole image */
			if (r.status !== 206)
				throw new Error('the server ignores Range requests (' + r.status + ')');
			return r.arrayBuffer();
		}).then(function (buf) {
			if (gen !== C.gen)
				return;			/* asked for something else meanwhile */
			C.fetching = false;
			var s = new Int16Array(buf, 0, buf.byteLength >> 1);	/* little endian */
			if (t.bigEndian)
				for (var i = 0; i < s.length; i++)
					s[i] = ((s[i] & 0xff) << 8) | ((s[i] >> 8) & 0xff);
			C.queue.push(s);
			C.queued += s.length >> 1;
			C.pos += s.length >> 1;
			if (C.pos >= t.frames) {
				if (C.looping)
					C.pos = 0;
				else
					C.ended = true;
			}
			C.refill();
		}).catch(function (e) {
			if (gen !== C.gen)
				return;
			C.fetching = false;
			C.failed = true;
			console.warn('rquake: CD music: ' + e);
		});
	};
	/* up to n frames into out (int16 L, R); returns frames copied */
	C.take = function (out, n) {
		var got = 0;
		while (got < n && C.queue.length) {
			var b = C.queue[0];
			var k = Math.min(n - got, (b.length >> 1) - C.qpos);
			HEAP16.set(b.subarray(C.qpos * 2, (C.qpos + k) * 2), (out >> 1) + got * 2);
			got += k;
			C.qpos += k;
			if (C.qpos * 2 >= b.length) {
				C.queue.shift();
				C.qpos = 0;
			}
		}
		C.queued -= got;
		C.refill();
		return got;
	};
	Module['rquakeCD'] = C;
	return 0;
});

EM_JS(int, web_cd_has, (int track), {
	var C = Module['rquakeCD'];
	return C && C.has(track) ? 1 : 0;
});

EM_JS(void, web_cd_start, (int track, int looping), {
	var C = Module['rquakeCD'];
	if (C)
		C.start(track, !!looping);
});

EM_JS(void, web_cd_stop, (void), {
	var C = Module['rquakeCD'];
	if (C)
		C.stop();
});

EM_JS(int, web_cd_take, (int16_t *out, int frames), {
	var C = Module['rquakeCD'];
	return C ? C.take(out, frames) : 0;
});

EM_JS(int, web_cd_finished, (void), {
	var C = Module['rquakeCD'];
	return !C || (C.ended && !C.queued && !C.fetching) ? 1 : 0;
});

EM_JS(void, web_cd_shutdown, (void), {
	var C = Module['rquakeCD'];
	if (C)
		C.stop();
	Module['rquakeCD'] = null;
});

// on the audio pump (snd_rquake.c's source): the music into the mix
void CDAudio_Mix (int32_t *acc, int frames)
{
	int		n, i;

	if (!initialized || !playing || paused)
		return;
	while (frames > 0)
	{
		n = web_cd_take (chunk, frames > CHUNK ? CHUNK : frames);
		if (n <= 0)
			break;		// (not fetched yet, or the end: silence)
		for (i = 0; i < n * 2; i++)
			acc[i] += (chunk[i] * vol_q8) >> 8;
		acc += n * 2;
		frames -= n;
	}
	if (web_cd_finished ())
		playing = 0;
}

void CDAudio_Play (byte track, qboolean looping)
{
	if (!initialized || !enabled)
		return;
	if (!web_cd_has (track))
	{
		Con_DPrintf ("CDAudio: no audio track %i on the disc\n", track);
		return;
	}
	track_now = track;
	looping_now = looping;
	paused = 0;
	playing = 1;
	web_cd_start (track, looping);
}

void CDAudio_Stop (void)
{
	if (!initialized)
		return;
	playing = 0;
	web_cd_stop ();
}

void CDAudio_Pause (void)
{
	paused = 1;
}

void CDAudio_Resume (void)
{
	paused = 0;
}

static void CD_f (void)
{
	char	*command;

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
		if (playing)
			Con_Printf ("Playing track %i%s%s\n", track_now,
						looping_now ? ", looping" : "", paused ? ", paused" : "");
		else
			Con_Printf ("CD music from the disc image: not playing\n");
	}
}

int CDAudio_Init (void)
{
	if (cls.state == ca_dedicated || COM_CheckParm ("-nocdaudio"))
		return -1;
	if (web_cd_init () < 0)
	{
		Con_Printf ("CD music: no disc image (Module.rquakeDisc)\n");
		return -1;
	}
	initialized = true;
	Cmd_AddCommand ("cd", CD_f);
	Con_Printf ("CD music: from the disc image\n");
	return 0;
}

void CDAudio_Update (void)
{
	if (bgmvolume.value == old_bgmvolume)
		return;
	old_bgmvolume = bgmvolume.value;
	if (bgmvolume.value < 0)
		Cvar_SetValue ("bgmvolume", 0);
	else if (bgmvolume.value > 1)
		Cvar_SetValue ("bgmvolume", 1);
	vol_q8 = (int)(bgmvolume.value * 128);	// (-6 dB: see snd_mix.c)
}

void CDAudio_Shutdown (void)
{
	if (!initialized)
		return;
	web_cd_shutdown ();
	initialized = false;
	playing = 0;
}

// (the stats panel's MUSIC line; no stats panel in the browser)
void rm_load (double *cpu_seconds, double *audio_seconds)
{
	*cpu_seconds = *audio_seconds = 0;
}
