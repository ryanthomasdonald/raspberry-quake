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
// sys_rquake.c -- Raspberry Quake system layer (from sys_linux.c): files,
// time, errors and the main loop. No terminal handling: the program runs
// on the Pi's text console with its output going to a log.

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include "quakedef.h"
#include "audio.h"
#include "bootrw.h"
#include "stats.h"
#include "video.h"

qboolean	isDedicated;

// stopped by a signal (SIGTERM from the launcher, Ctrl-C on a PC)
static volatile sig_atomic_t	quit_signal;

/*
===============================================================================

General routines

===============================================================================
*/

void Sys_DebugNumber (int y, int val)
{
}

void Sys_Printf (char *fmt, ...)
{
	va_list		argptr;
	char		text[2048];
	unsigned char	*p;

	va_start (argptr, fmt);
	vsnprintf (text, sizeof(text), fmt, argptr);
	va_end (argptr);

	// Quake's console text uses the high bit for its coloured font
	for (p = (unsigned char *)text; *p; p++)
	{
		*p &= 0x7f;
		if ((*p < 32) && *p != 10 && *p != 13 && *p != 9)
			*p = '.';
	}
	fputs (text, stdout);
	fflush (stdout);
}

#ifdef __EMSCRIPTEN__
/*
================
The browser build: the page's controls, and how it hears of the end.

The page (web/index.html, the portfolio site) starts main once the game's
files are in the file system; main sets the frame callback and returns.
rquake_web_pause: the window minimized (1) or back (0). rquake_web_stop:
the window closed: config.cfg is written, the frame callback, sound, music
and GL context end (the module can then be dropped). Quitting from
Quake's own menu calls Module.rquakeQuit() (the page closes the window);
a fatal error, Module.rquakeError(message).
================
*/
void CDAudio_Pause (void);
void CDAudio_Resume (void);

EMSCRIPTEN_KEEPALIVE
void rquake_web_pause (int paused)
{
	if (paused)
		emscripten_pause_main_loop ();
	else
		emscripten_resume_main_loop ();
	rv_web_pause (paused);
	ra_web_pause (paused);
	if (paused)
		CDAudio_Pause ();
	else
		CDAudio_Resume ();
}

// a console command, as typed (tests; a page's own buttons):
// Module.ccall('rquake_web_command', null, ['string'], ['map e1m1'])
EMSCRIPTEN_KEEPALIVE
void rquake_web_command (const char *text)
{
	Cbuf_AddText ((char *)text);
	Cbuf_AddText ("\n");
}

EMSCRIPTEN_KEEPALIVE
void rquake_web_stop (void)
{
	emscripten_cancel_main_loop ();
	Host_Shutdown ();		// (writes config.cfg; sound, music, video off)
}
#endif

void Sys_Quit (void)
{
	Host_Shutdown ();
	fflush (stdout);
#ifdef __EMSCRIPTEN__
	// no process to end: stop the frames, tell the page, and unwind
	emscripten_cancel_main_loop ();
	EM_ASM({ if (Module['rquakeQuit']) Module['rquakeQuit'](); });
	emscripten_exit_with_live_runtime ();
#endif
	exit (0);
}

void Sys_Init (void)
{
}

void Sys_Error (char *error, ...)
{
	va_list		argptr;
	char		string[1024];
	static int	inerror;

	va_start (argptr, error);
	vsnprintf (string, sizeof(string), error, argptr);
	va_end (argptr);
	fprintf (stderr, "Error: %s\n", string);
	fflush (stderr);

	if (!inerror)		// (an error while shutting down: just leave)
	{
		inerror = 1;
		Host_Shutdown ();
	}
#ifdef __EMSCRIPTEN__
	emscripten_cancel_main_loop ();
	EM_ASM({
		var m = UTF8ToString($0);
		if (Module['rquakeError']) Module['rquakeError'](m);
	}, string);
	emscripten_exit_with_live_runtime ();
#endif
	exit (1);
}

void Sys_Warn (char *warning, ...)
{
	va_list		argptr;
	char		string[1024];

	va_start (argptr, warning);
	vsnprintf (string, sizeof(string), warning, argptr);
	va_end (argptr);
	fprintf (stderr, "Warning: %s", string);
}

/*
===============================================================================

Files

===============================================================================
*/

// the thread that writes files, and what is written right away: one at a time
static void Sys_Writable (int on)
{
	static pthread_mutex_t	lock = PTHREAD_MUTEX_INITIALIZER;

	pthread_mutex_lock (&lock);
	rb_writable (on);
	pthread_mutex_unlock (&lock);
}

int Sys_FileTime (char *path)
{
	struct stat	buf;

	Sys_FinishWrite (path);
	if (stat (path, &buf) == -1)
		return -1;
	return buf.st_mtime;
}

void Sys_mkdir (char *path)
{
	struct stat	st;

	if (stat (path, &st) == 0)
		return;
	Sys_Writable (1);
	mkdir (path, 0777);
	Sys_Writable (0);
}

int Sys_FileOpenRead (char *path, int *handle)
{
	int			h;
	struct stat	fileinfo;

	Sys_FinishWrite (path);
	h = open (path, O_RDONLY, 0666);
	*handle = h;
	if (h == -1)
		return -1;
	if (fstat (h, &fileinfo) == -1)
		Sys_Error ("Error fstating %s", path);
	return fileinfo.st_size;
}

// handles opened for writing: the boot partition is writable while any is
#define	MAX_WRITE_HANDLES	64
static int	write_handles[MAX_WRITE_HANDLES];
static int	num_write_handles;

int Sys_FileOpenWrite (char *path)
{
	int     handle;

	Sys_Writable (1);
	handle = open (path, O_RDWR | O_CREAT | O_TRUNC, 0666);
	if (handle == -1)
	{
		Sys_Writable (0);
		Sys_Error ("Error opening %s: %s", path, strerror (errno));
	}
	if (num_write_handles < MAX_WRITE_HANDLES)
		write_handles[num_write_handles++] = handle;
	return handle;
}

int Sys_FileWrite (int handle, void *src, int count)
{
	return write (handle, src, count);
}

void Sys_FileClose (int handle)
{
	int		i;

	for (i = 0; i < num_write_handles; i++)
		if (write_handles[i] == handle)
		{
			fsync (handle);
			close (handle);
			write_handles[i] = write_handles[--num_write_handles];
			Sys_Writable (0);
			return;
		}
	close (handle);
}

void Sys_FileSeek (int handle, int position)
{
	lseek (handle, position, SEEK_SET);
}

int Sys_FileRead (int handle, void *dest, int count)
{
	return read (handle, dest, count);
}

// Sys_FOpenWrite / Sys_FCloseWrite: see sys.h
#define	MAX_FWRITES	8
static struct
{
	FILE	*f;
	char	path[MAX_OSPATH];
	char	*data;		// what was written so far
	size_t	size;
} fwrites[MAX_FWRITES];

// The file at last: under another name, onto the card, and only then in its place
static int Sys_WriteWhole (const char *path, const char *data, size_t size)
{
	char	tmp[MAX_OSPATH + 8];
	size_t	at;
	ssize_t	n;
	int		h, ok = 0;

	snprintf (tmp, sizeof(tmp), "%s.tmp", path);
	Sys_Writable (1);
	h = open (tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (h != -1)
	{
		for (at = 0; at < size; at += n)
		{
			n = write (h, data + at, size - at);
			if (n <= 0)
				break;
		}
		ok = at == size && fsync (h) == 0;
		ok &= close (h) == 0;
		ok = ok && rename (tmp, path) == 0;
		if (!ok)
			unlink (tmp);
	}
	Sys_Writable (0);
	return ok;
}

#ifndef __EMSCRIPTEN__
/*
The card takes a tenth of a second for a savegame, and the game doesn't wait for
it: a thread writes the files, one after the other. Who reads one of them again waits until it is
there (Sys_FinishWrite), and so does the end of the program.
*/
typedef struct lwrite_s
{
	struct lwrite_s	*next;
	char			path[MAX_OSPATH];
	char			*data;
	size_t			size;
} lwrite_t;

static struct
{
	pthread_mutex_t	lock;
	pthread_cond_t	more, done;
	lwrite_t		*first;		// stays in it until it is written
	int				up;
	char			failed[MAX_OSPATH];
} later = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER};

static void *Sys_WriteThread (void *unused)
{
	lwrite_t	*w;
	int			ok;

	(void)unused;
	pthread_mutex_lock (&later.lock);
	while (1)
	{
		while (!(w = later.first))
			pthread_cond_wait (&later.more, &later.lock);
		pthread_mutex_unlock (&later.lock);
		ok = Sys_WriteWhole (w->path, w->data, w->size);
		pthread_mutex_lock (&later.lock);
		if (!ok)
			memcpy (later.failed, w->path, sizeof(later.failed));
		later.first = w->next;
		free (w->data);
		free (w);
		pthread_cond_broadcast (&later.done);
	}
	return NULL;
}

// Waits until this file is written; or all of them, without a name
void Sys_FinishWrite (const char *path)
{
	lwrite_t	*w;

	pthread_mutex_lock (&later.lock);
	while (1)
	{
		for (w = later.first; w; w = w->next)
			if (!path || !strcasecmp (w->path, path))
				break;
		if (!w)
			break;
		pthread_cond_wait (&later.done, &later.lock);
	}
	pthread_mutex_unlock (&later.lock);
}

static void Sys_FinishAll (void)
{
	Sys_FinishWrite (NULL);
}

// What the thread couldn't write (once a frame)
static void Sys_CheckWrites (void)
{
	char	path[MAX_OSPATH];

	pthread_mutex_lock (&later.lock);
	memcpy (path, later.failed, sizeof(path));
	later.failed[0] = 0;
	pthread_mutex_unlock (&later.lock);
	if (path[0])
		Con_Printf ("Couldn't write %s\n", path);
}

// data is the thread's from here on. 0: it can't
static int Sys_WriteLater (const char *path, char *data, size_t size)
{
	lwrite_t	*w = calloc (1, sizeof(*w)), **last;
	pthread_t	thread;

	if (!w)
		return 0;
	snprintf (w->path, sizeof(w->path), "%s", path);
	w->data = data;
	w->size = size;
	pthread_mutex_lock (&later.lock);
	if (!later.up && pthread_create (&thread, NULL, Sys_WriteThread, NULL) == 0)
	{
		pthread_detach (thread);
		atexit (Sys_FinishAll);
		later.up = 1;
	}
	if (later.up)
	{
		for (last = &later.first; *last; last = &(*last)->next)
			;
		*last = w;
		pthread_cond_signal (&later.more);
	}
	pthread_mutex_unlock (&later.lock);
	if (!later.up)
		free (w);
	return later.up;
}
#else
void Sys_FinishWrite (const char *path)
{
	(void)path;
}

static void Sys_CheckWrites (void)
{
}

static int Sys_WriteLater (const char *path, char *data, size_t size)
{
	(void)path, (void)data, (void)size;
	return 0;
}
#endif

FILE *Sys_FOpenWrite (char *path, char *mode)
{
	int		i;

	(void)mode;
	for (i = 0; i < MAX_FWRITES; i++)
		if (!fwrites[i].f)
			break;
	if (i == MAX_FWRITES)
		return NULL;
	fwrites[i].data = NULL;
	fwrites[i].size = 0;
	fwrites[i].f = open_memstream (&fwrites[i].data, &fwrites[i].size);
	snprintf (fwrites[i].path, sizeof(fwrites[i].path), "%s", path);
	return fwrites[i].f;
}

void Sys_FCloseWrite (FILE *f)
{
	int		i, ok;

	for (i = 0; i < MAX_FWRITES; i++)
		if (fwrites[i].f == f)
			break;
	if (i == MAX_FWRITES)
	{
		fclose (f);
		return;
	}
	ok = !ferror (f);
	ok &= fclose (f) == 0;
	fwrites[i].f = NULL;
	if (!ok || !Sys_WriteLater (fwrites[i].path, fwrites[i].data, fwrites[i].size))
	{
		if (!ok || !Sys_WriteWhole (fwrites[i].path, fwrites[i].data, fwrites[i].size))
			Con_Printf ("Couldn't write %s\n", fwrites[i].path);
		free (fwrites[i].data);
	}
#ifdef __EMSCRIPTEN__
	// the browser keeps what Quake saves (config.cfg, savegames, demos)
	// in IndexedDB: web/rquake-web.js
	EM_ASM({
		if (Module['rquakeStoreFile']) Module['rquakeStoreFile'](UTF8ToString($0));
	}, fwrites[i].path);
#endif
}

void Sys_DebugLog (char *file, char *fmt, ...)
{
	va_list	argptr;
	static char	data[1024];
	int		fd;

	va_start (argptr, fmt);
	vsnprintf (data, sizeof(data), fmt, argptr);
	va_end (argptr);
	fd = open (file, O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd >= 0)
	{
		write (fd, data, strlen (data));
		close (fd);
	}
}

/*
===============================================================================

Time, the rest

===============================================================================
*/

double Sys_FloatTime (void)
{
	struct timespec	ts;
	static time_t	secbase;

	clock_gettime (CLOCK_MONOTONIC, &ts);
	if (!secbase)
		secbase = ts.tv_sec;
	return (ts.tv_sec - secbase) + ts.tv_nsec / 1000000000.0;
}

char *Sys_ConsoleInput (void)
{
	return NULL;
}

void Sys_Sleep (void)
{
	usleep (1000);
}

void Sys_MakeCodeWriteable (unsigned long startaddr, unsigned long length)
{
}

void Sys_HighFPPrecision (void)
{
}

void Sys_LowFPPrecision (void)
{
}

void Sys_SetFPCW (void)
{
}

static void on_signal (int sig)
{
	quit_signal = 1;
}

/*
================
Sys_Frame: one frame (the Pi's loop runs it; the browser's frame
callback, requestAnimationFrame, in the web build)
================
*/
static double	oldtime;

static void Sys_Frame (void)
{
	double		time, newtime, t0;

	// RQUAKE: wait for the last frame to reach the screen first, so this
	// one is drawn just after a vblank and shown at the next
	rv_wait_ready ();

	newtime = Sys_FloatTime ();
	time = newtime - oldtime;
	if (time > sys_ticrate.value*2)
		oldtime = newtime;
	else
		oldtime += time;

	Sys_CheckWrites ();
	t0 = rst_now ();
	Host_Frame (time);
	rst_add_display (rst_now () - t0);
}

int main (int c, char **v)
{
	quakeparms_t	parms;
	int			j;

	signal (SIGFPE, SIG_IGN);
	signal (SIGPIPE, SIG_IGN);
	signal (SIGTERM, on_signal);
	signal (SIGINT, on_signal);
	setvbuf (stdout, NULL, _IOLBF, 0);

	memset (&parms, 0, sizeof(parms));
	COM_InitArgv (c, v);
	parms.argc = com_argc;
	parms.argv = com_argv;

	// RQUAKE: 128 MB of hunk by default (id's 8 MB fits 320x200 only: at
	// 1920x1200, with two bytes a pixel, the frame, the z-buffer and the
	// surface cache need far more)
	parms.memsize = 128*1024*1024;
	j = COM_CheckParm ("-mem");
	if (j && j + 1 < com_argc)
		parms.memsize = (int) (Q_atof (com_argv[j+1]) * 1024 * 1024);
	parms.membase = malloc (parms.memsize);
	if (!parms.membase)
		Sys_Error ("Not enough memory for a %d MB hunk", parms.memsize >> 20);
	parms.basedir = ".";

	printf ("Raspberry Quake -- WinQuake %4.2f, software renderer\n", VERSION);
	Host_Init (&parms);
	Sys_Init ();

	oldtime = Sys_FloatTime () - 0.1;
#ifdef __EMSCRIPTEN__
	// the browser owns the loop: a frame per frame callback; this
	// doesn't return (the stack unwinds, the page carries on)
	emscripten_set_main_loop (Sys_Frame, 0, 1);
#else
	while (!quit_signal)
		Sys_Frame ();
	// (tell the other players, as the menu's Quit does)
	CL_Disconnect ();
	Host_ShutdownServer (false);
	Sys_Quit ();
#endif
	return 0;
}
