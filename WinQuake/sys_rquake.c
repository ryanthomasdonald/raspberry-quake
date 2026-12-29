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
#include <signal.h>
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

int Sys_FileTime (char *path)
{
	struct stat	buf;

	if (stat (path, &buf) == -1)
		return -1;
	return buf.st_mtime;
}

void Sys_mkdir (char *path)
{
	struct stat	st;

	if (stat (path, &st) == 0)
		return;
	rb_writable (1);
	mkdir (path, 0777);
	rb_writable (0);
}

int Sys_FileOpenRead (char *path, int *handle)
{
	int			h;
	struct stat	fileinfo;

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

	rb_writable (1);
	handle = open (path, O_RDWR | O_CREAT | O_TRUNC, 0666);
	if (handle == -1)
	{
		rb_writable (0);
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
			rb_writable (0);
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
} fwrites[MAX_FWRITES];

FILE *Sys_FOpenWrite (char *path, char *mode)
{
	char	tmp[MAX_OSPATH + 8];
	FILE	*f;
	int		i;

	for (i = 0; i < MAX_FWRITES; i++)
		if (!fwrites[i].f)
			break;
	if (i == MAX_FWRITES)
		return NULL;
	snprintf (tmp, sizeof(tmp), "%s.tmp", path);
	rb_writable (1);
	f = fopen (tmp, mode);
	if (!f)
	{
		rb_writable (0);
		return NULL;
	}
	fwrites[i].f = f;
	snprintf (fwrites[i].path, sizeof(fwrites[i].path), "%s", path);
	return f;
}

void Sys_FCloseWrite (FILE *f)
{
	char	tmp[MAX_OSPATH + 8];
	int		i, ok;

	for (i = 0; i < MAX_FWRITES; i++)
		if (fwrites[i].f == f)
			break;
	if (i == MAX_FWRITES)
	{
		fclose (f);
		return;
	}
	ok = fflush (f) == 0 && fsync (fileno (f)) == 0;
	ok &= fclose (f) == 0;
	snprintf (tmp, sizeof(tmp), "%s.tmp", fwrites[i].path);
	if (!ok || rename (tmp, fwrites[i].path) != 0)
	{
		Con_Printf ("Couldn't write %s\n", fwrites[i].path);
		unlink (tmp);
	}
	fwrites[i].f = NULL;
	rb_writable (0);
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

	// RQUAKE: 64 MB of hunk by default (id's 8 MB fits 320x200 only: the
	// video modes up to 1280x960 need their z-buffer and surface cache)
	parms.memsize = 64*1024*1024;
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
