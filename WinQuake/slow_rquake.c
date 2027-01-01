/*
slow_rquake.c -- Raspberry Quake: where the time goes, for each map, in a file

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
As Raspberry Half-Life has it. RQUAKE_SLOW_LOG=1 writes id1/slow-frames.txt: for each map and
size how many frames were slower than 60 a second allows, their average, and the slowest
ones with what they were spent on. Waiting for the screen doesn't count. It is written when
a level is loaded, and on quitting, never in play.
*/

#include "quakedef.h"
#include "slow_rquake.h"
#include "video.h"
#include <time.h>

#define TOO_SLOW	16.7	// ms
#define MAX_PLACES	64
#define MAX_WORST	6

typedef struct { double at, total, part[SLOW_PARTS]; } slowframe_t;

typedef struct
{
	char		name[48];
	int			frames, slow;
	double		total, part[SLOW_PARTS];
	slowframe_t	worst[MAX_WORST];		// the slowest first
} slowplace_t;

static const char	*const part_names[SLOW_PARTS] = { "game", "seeing", "drawing", "2d", "screen" };

static slowplace_t	places[MAX_PLACES];
static int			num_places, news;
static double		part[SLOW_PARTS], last, started, map_start;
static slowpart_t	now_in;
static int			on = -1, skip;

static double Slow_Now (void)
{
	struct timespec	t;

	clock_gettime (CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}

void Slow_Enter (slowpart_t p)
{
	double	t;

	if (on <= 0)
		return;
	t = Slow_Now ();
	part[now_in] += t - last;
	last = t;
	now_in = p;
}

static void Slow_Parts (FILE *f, const double *p, double by)
{
	int		i;

	for (i=0 ; i<SLOW_PARTS ; i++)
		if (p[i] / by >= 0.05)
			fprintf (f, " %s %.1f", part_names[i], p[i] / by);
	fprintf (f, "\n");
}

void Slow_Write (void)
{
	FILE	*f;
	int		i, k;

	if (on <= 0 || !news)
		return;
	news = 0;
	f = Sys_FOpenWrite (va ("%s/slow-frames.txt", com_gamedir), "w");
	if (!f)
		return;
	fprintf (f, "Raspberry Quake: where the time goes (ms a frame; 16.7 is 60 FPS)\n"
				"Running for %.1f minutes. (A new file each time the game starts.)\n\n",
			 (Slow_Now () - started) / 60e3);
	for (i=0 ; i<num_places ; i++)
	{
		const slowplace_t	*p = &places[i];

		fprintf (f, "%-26s %6d frames, %5d too slow, average %5.1f, worst %5.1f:", p->name, p->frames,
				 p->slow, p->total / p->frames, p->worst[0].total);
		Slow_Parts (f, p->part, p->frames);
	}
	fprintf (f, "\nThe slowest frames (seconds into the map, ms):\n");
	for (i=0 ; i<num_places ; i++)
		for (k=0 ; k<MAX_WORST && places[i].worst[k].total > TOO_SLOW ; k++)
		{
			fprintf (f, "%-26s %7.1f %6.1f:", places[i].name, places[i].worst[k].at, places[i].worst[k].total);
			Slow_Parts (f, places[i].worst[k].part, 1);
		}
	Sys_FCloseWrite (f);
}

// after each picture
void Slow_Frame (void)
{
	static model_t	*map;
	static int		width, height;
	char			name[48];
	const char		*e;
	slowplace_t		*p;
	slowframe_t		frame;
	static rv_timing	before;
	rv_timing		t;
	int				i, k;

	if (on < 0)
	{
		e = getenv ("RQUAKE_SLOW_LOG");
		on = e && *e && atoi (e) != 0;
		started = last = Slow_Now ();
		skip = 3;
	}
	if (!on)
		return;

	Slow_Enter (SLOW_GAME);
	// (waiting for the screen: before the game's part, and before the picture is shown)
	rv_get_timing (&t);
	part[SLOW_GAME] -= (t.wait_ready - before.wait_ready) * 1e3;
	part[SLOW_SCREEN] -= (t.wait_present - before.wait_present) * 1e3;
	before = t;

	if (cl.worldmodel != map || vid.width != width || vid.height != height)
	{
		if (cl.worldmodel != map)
		{
			if (!cls.demoplayback)
				Slow_Write ();
			map_start = last = Slow_Now ();
		}
		map = cl.worldmodel;
		width = vid.width;
		height = vid.height;
		skip = 3;	// (loading isn't playing)
	}
	if (skip > 0 || !map || cls.signon != SIGNONS)
	{
		skip--;
		memset (part, 0, sizeof(part));
		return;
	}

	frame.total = 0;
	for (i=0 ; i<SLOW_PARTS ; i++)
	{
		frame.part[i] = part[i] > 0 ? part[i] : 0;
		frame.total += frame.part[i];
	}
	frame.at = (last - map_start) * 1e-3;
	memset (part, 0, sizeof(part));

	COM_FileBase (map->name, name);
	snprintf (name + strlen (name), sizeof(name) - strlen (name), " %dx%d%s", width, height,
			  key_dest != key_game ? " menu" : cls.demoplayback ? " demo" : "");
	for (i=0 ; i<num_places && strcmp (places[i].name, name) ; i++)
		;
	if (i == MAX_PLACES)
		return;
	p = &places[i];
	if (i == num_places)
	{
		num_places++;
		strcpy (p->name, name);
	}
	p->frames++;
	p->slow += frame.total > TOO_SLOW;
	p->total += frame.total;
	for (i=0 ; i<SLOW_PARTS ; i++)
		p->part[i] += frame.part[i];
	for (k=0 ; k<MAX_WORST && p->worst[k].total >= frame.total ; k++)
		;
	if (k < MAX_WORST)
	{
		memmove (&p->worst[k+1], &p->worst[k], (MAX_WORST-1 - k) * sizeof(p->worst[0]));
		p->worst[k] = frame;
	}
	news = 1;
}
