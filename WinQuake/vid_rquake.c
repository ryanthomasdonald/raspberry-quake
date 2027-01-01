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
// vid_rquake.c -- Raspberry Quake video and input (replaces vid_svgalib.c):
// the software renderer's 8-bit frame goes to src/platform's DRM/KMS
// output (scaled, or 1:1 in the "native" test-bed fit), keyboard and mouse
// come from evdev.
//
// Video modes: the resolutions in vid_modes[] that fit on the screen, 4:3 and
// of the screen's own shape, chosen with vid_mode (saved in config.cfg) or Options > Video Options.
// The display itself always stays at its own native mode; only the
// game's frame changes size.

#include <linux/input-event-codes.h>

#include "quakedef.h"
#include "d_local.h"
#include "input.h"
#include "platform/input.h"
#include "slow_rquake.h"
#include "stats.h"
#include "video.h"

unsigned short	d_8to16table[256];
unsigned	d_8to24table[256];

typedef struct
{
	int		width, height;
} vmode_t;

// (MAXWIDTH x MAXHEIGHT in r_shared.h is 1920x1200. config.cfg has their numbers: new
// ones go to the end)
static vmode_t	vid_modes[] =
{
	{ 320, 200 },		// 0: id's default: 4:3 with tall pixels
	{ 320, 240 },
	{ 400, 300 },
	{ 512, 384 },
	{ 640, 400 },		// 4: 4:3 with tall pixels
	{ 640, 480 },
	{ 800, 600 },
	{ 1024, 768 },
	{ 1280, 960 },
	{ 1440, 1080 },
	{ 1600, 1200 },
	{ 960, 540 },		// 11: wide ones from here on
	{ 960, 600 },
	{ 1280, 720 },
	{ 1280, 800 },
	{ 1600, 900 },
	{ 1600, 1000 },
	{ 1920, 1080 },
	{ 1920, 1200 },
};
#define	FIRST_WIDE		11
#define	NUM_MODES	(int)(sizeof(vid_modes) / sizeof(vid_modes[0]))
#define	DEFAULT_MODE	6		// 800x600: an exact 2x (1600x1200) on 1920x1200

static int		num_usable;		// modes that fit on this screen
static int		current_mode = -1;
static byte		*vid_surfcache;
static int		VID_highhunkmark;
static byte		vid_current_palette[768];
static rv_info	display;
static int		video_up;

cvar_t	vid_mode = {"vid_mode", "6", true};
cvar_t	_vid_default_mode = {"_vid_default_mode", "6", true};
// vsync: on from RQUAKE_VSYNC; "vid_vsync 0" in the console for
// benchmarks (timedemo is otherwise capped at the screen's refresh rate)
cvar_t	vid_vsync = {"vid_vsync", "1"};
static float	vsync_set = -1;
// 32: what is lit has any brightness of its texture's colours. 8: of the 256 colours
// the nearest, in 64 steps, as id's Quake
cvar_t	vid_colors = {"vid_colors", "32", true};
static float	colors_set = -1;
unsigned		vid_dotcolors[RS_COLOURS];		// each dot_t as 0xffRRGGBB
static byte		vid_becomes[3][256];			// bonus and pain flashes, gamma

// (menu.c's drawing helpers, which it doesn't declare in a header)
void M_DrawPic (int x, int y, qpic_t *pic);
void M_Print (int cx, int cy, char *str);
void M_PrintWhite (int cx, int cy, char *str);
void M_DrawCharacter (int cx, int line, int num);
void M_Menu_Options_f (void);

void	(*vid_menudrawfn)(void);
void	(*vid_menukeyfn)(int key);
static void VID_MenuDraw (void);
static void VID_MenuKey (int key);

/*
================
Display lines for the verbose stats panel (as Raspberry DOOM's)
================
*/
static void VID_StatsLines (void)
{
	rst_line	l[RST_MAX_VIDEO];
	rv_timing	t;
	int			n = 0;
	const unsigned	white = 0xffffff, grey = 0xaaaaaa, yellow = 0xffd23c;
	rv_info		*info = &display;

#define LINE(lab, col, ...) \
	(l[n].label = lab, l[n].colour = col, \
	 snprintf (l[n].value, sizeof(l[n].value), __VA_ARGS__), n++)
	rv_get_timing (&t);
	rv_get_info (info);
	LINE ("MONITOR", info->monitor[0] ? white : grey, "%s",
		  info->monitor[0] ? info->monitor : "UNKNOWN");
	if (ri_mouse_hz ())
		LINE ("MOUSE", white, "%d HZ", ri_mouse_hz ());
	LINE ("OUTPUT", white, "%s", info->connector);
	LINE ("MODE", info->preferred ? white : yellow, "%dX%d %d.%02dHZ",
		  info->phys_w, info->phys_h, info->refresh_mhz / 1000,
		  info->refresh_mhz % 1000 / 10);
	LINE ("GAME", white, "%dX%d, 2D %dX", vid.width, vid.height, draw_scale);
	LINE ("COLORS", white, vid_colors.value == 8 ? "CLASSIC" : "32-BIT");
	if (info->img_w == (int)vid.width && info->img_h == (int)vid.height)
		LINE ("FIT", white, "1:1 NATIVE");
	else
		LINE ("FIT", white, "%s %s", info->img_w * 3 == info->img_h * 4 ? "4:3" : "WIDE",
			  info->filtered ? "BLENDED" : "INTEGER");
	LINE ("IMAGE", white, "%dX%d AT %d,%d", info->img_w, info->img_h,
		  info->off_x, info->off_y);
	LINE ("PRESENT", white, "%s, %s", info->hardware ? "HARDWARE" : t.buffered ? "BUFFERED" : "DIRECT",
		  info->vsync ? "VSYNC" : "NO VSYNC");
#undef LINE
	rst_set_video (l, n);
	Con_DPrintf ("video: %dx%d on %dx%d (%s), image %dx%d at %d,%d\n",
				 vid.width, vid.height, info->phys_w, info->phys_h,
				 info->connector, info->img_w, info->img_h,
				 info->off_x, info->off_y);
}

/*
================
VID_ModeFits: the mode's image fits on the screen (1:1 in the native fit)
================
*/
static int VID_ModeFits (int m)
{
#ifdef __EMSCRIPTEN__
	return m < FIRST_WIDE;	// (the browser: the page's canvas is 4:3, the shader scales)
#else
	int		w = display.log_w, h = display.log_h;

	if (vid_modes[m].width > w || vid_modes[m].height > h)
		return 0;
	// (of the wide ones only the screen's shape, if it has one of theirs)
	if (m >= FIRST_WIDE && (w * 9 == h * 16 || w * 10 == h * 16))
		return vid_modes[m].width * h == vid_modes[m].height * w;
	return 1;
#endif
}

/*
================
VID_MakeColors

What every dot_t looks like. id's table (gfx/colormap.lmp) has, for 64 brightnesses,
which of the 256 colours is nearest to each colour times 2 - 2 * brightness / 63. Without
the last step, picking one of the 256, there are no bands. The colours that glow (the last
32) and what isn't lit at all are the same in both
================
*/
static void VID_MakeColors (void)
{
	const qboolean	classic = vid_colors.value == 8;
	int				light, i, c, share, rgb[3];
	const byte		*from, *row;
	static byte		glows[256];
	static qboolean	known;

	if (!host_basepal || !host_colormap)
		return;
	for (i=0 ; i<256 && !known ; i++)
	{
		glows[i] = true;
		for (light=0 ; light<VID_GRADES ; light++)
			if (host_colormap[light*256 + i] != host_colormap[i])
				glows[i] = false;
	}
	known = true;

	for (light=0 ; light<256 ; light++)
	{
		row = host_colormap + (light >> 2) * 256;
		// (the middle of four steps of brightness is one of id's)
		share = 507 - 2*light;
		if (share > 504)
			share = 504;
		if (share < 0)
			share = 0;
		for (i=0 ; i<256 ; i++)
		{
			from = host_basepal + 3*i;
			if (light == DOT_UNLIT (0))
				for (c=0 ; c<3 ; c++)
					rgb[c] = from[c];
			else if (classic || glows[i])
				for (c=0 ; c<3 ; c++)
					rgb[c] = host_basepal[3*row[i] + c];
			else
				for (c=0 ; c<3 ; c++)
				{
					rgb[c] = (from[c] * share + 126) / 252;
					if (rgb[c] > 255)
						rgb[c] = 255;
				}
			vid_dotcolors[i << 8 | light] = 0xff000000u | vid_becomes[0][rgb[0]] << 16
				| vid_becomes[1][rgb[1]] << 8 | vid_becomes[2][rgb[2]];
		}
	}
	colors_set = vid_colors.value;
	rv_set_colours (vid_dotcolors);
}

void VID_ShiftColors (byte becomes[3][256])
{
	memcpy (vid_becomes, becomes, sizeof(vid_becomes));
}

void VID_SetPalette (unsigned char *palette)
{
	int		i;

	if (palette != vid_current_palette)
		memcpy (vid_current_palette, palette, 768);
	for (i = 0; i < 256; i++)
		d_8to24table[i] = palette[i*3] << 16 | palette[i*3+1] << 8 | palette[i*3+2];
	VID_MakeColors ();
}

void VID_ShiftPalette (unsigned char *palette)
{
	VID_SetPalette (palette);
}

int VID_SetMode (int modenum, unsigned char *palette)
{
	int		bsize, zsize, tsize, w, h;

	// a wide mode saved on a screen of the other shape: this one's (1920x1200 for
	// 1920x1080: they are in pairs)
	if (modenum >= FIRST_WIDE && modenum < NUM_MODES && !VID_ModeFits (modenum))
		modenum = FIRST_WIDE + ((modenum - FIRST_WIDE) ^ 1);
	if (modenum < 0 || modenum >= NUM_MODES || !VID_ModeFits (modenum))
	{
		Con_Printf ("Video mode %d isn't available on this screen\n", modenum);
		if (current_mode >= 0)
			Cvar_SetValue ("vid_mode", (float)current_mode);
		return 0;
	}
	w = vid_modes[modenum].width;
	h = vid_modes[modenum].height;

	if (current_mode >= 0 && rv_resize (w, h, -1) < 0)
	{
		Con_Printf ("Couldn't switch to %dx%d\n", w, h);
		Cvar_SetValue ("vid_mode", (float)current_mode);
		return 0;
	}
	current_mode = modenum;
	Cvar_SetValue ("vid_mode", (float)modenum);

	vid.width = vid.conwidth = w;
	vid.height = vid.conheight = h;
	vid.rowbytes = vid.conrowbytes = w;
	// (the shape of a pixel: square, but for 320x200 and 640x400)
	vid.aspect = modenum >= FIRST_WIDE ? 1 : ((float)vid.height / (float)vid.width) * (320.0 / 240.0);
	vid.colormap = (pixel_t *) host_colormap;
	vid.fullbright = 256 - LittleLong (*((int *)vid.colormap + 2048));
	vid.numpages = 1;
	vid.maxwarpwidth = WARP_WIDTH;
	vid.maxwarpheight = WARP_HEIGHT;
	vid.direct = NULL;

	// the frame, z-buffer and surface cache, at the top of the hunk
	if (d_pzbuffer)
	{
		D_FlushCaches ();
		Hunk_FreeToHighMark (VID_highhunkmark);
		d_pzbuffer = NULL;
		vid_surfcache = NULL;
	}
	bsize = vid.rowbytes * vid.height * sizeof(dot_t);
	tsize = D_SurfaceCacheForRes (vid.width, vid.height);
	zsize = vid.width * vid.height * sizeof(*d_pzbuffer);
	VID_highhunkmark = Hunk_HighMark ();
	d_pzbuffer = Hunk_HighAllocName (bsize + tsize + zsize, "video");
	vid_surfcache = ((byte *)d_pzbuffer) + zsize;
	vid.conbuffer = vid.buffer = (dot_t *)(((byte *)d_pzbuffer) + zsize + tsize);
	D_InitCaches (vid_surfcache, tsize);

	// the 2D canvas (menus, HUD, console: scr_scale, draw.c) for this size
	Draw_UpdateScale ();

	VID_SetPalette (palette);
	vid.recalc_refdef = 1;		// force a surface cache flush
	VID_StatsLines ();
	return 1;
}

void VID_Init (unsigned char *palette)
{
	rv_config	cfg;
	int			i, m, chosen;
	char		*e;

	if (video_up)
		return;

	Cvar_RegisterVariable (&vid_mode);
	Cvar_RegisterVariable (&_vid_default_mode);
	Cvar_RegisterVariable (&vid_vsync);
	Cvar_RegisterVariable (&vid_colors);
	for (i = 0; i < 256; i++)
		vid_becomes[0][i] = vid_becomes[1][i] = vid_becomes[2][i] = i;

	// the starting mode: -mode N, RQUAKE_VIDMODE, or 800x600 (config.cfg's
	// vid_mode then takes over, once it has been read)
	m = DEFAULT_MODE;
	if ((e = getenv ("RQUAKE_VIDMODE")) && *e)
		m = atoi (e);
	if (COM_CheckParm ("-mode") && COM_CheckParm ("-mode") + 1 < com_argc)
		m = Q_atoi (com_argv[COM_CheckParm ("-mode") + 1]);
	if (m < 0 || m >= NUM_MODES)
		m = DEFAULT_MODE;
	chosen = ((e = getenv ("RQUAKE_VIDMODE")) && *e) || COM_CheckParm ("-mode");

	// (RQUAKE_FIT: 4:3 at the screen's full height by default; "native"
	// is the 1:1 performance test bed)
	rv_default_config (&cfg, vid_modes[m].width, vid_modes[m].height);
	if (rv_init (&cfg) < 0)
		Sys_Error ("VID_Init: could not open a display");
	video_up = 1;
	rv_get_info (&display);
	Cvar_SetValue ("vid_vsync", (float)display.vsync);
	vsync_set = vid_vsync.value;

	num_usable = 0;
	for (i = 0; i < NUM_MODES; i++)
		if (VID_ModeFits (i))
			num_usable++;
	if (!VID_ModeFits (m))	// (a small screen: the largest that fits)
	{
		for (m = NUM_MODES - 1; m > 0 && !VID_ModeFits (m); m--)
			;
		rv_resize (vid_modes[m].width, vid_modes[m].height, -1);
	}
	// nothing chosen: all of the screen, at an exact 2x
	for (i = FIRST_WIDE; i < NUM_MODES && !chosen; i++)
		if (vid_modes[i].width * 2 == display.log_w && vid_modes[i].height * 2 == display.log_h
			&& rv_resize (vid_modes[i].width, vid_modes[i].height, -1) == 0)
			m = i;
	current_mode = -1;
	VID_SetMode (m, palette);
	current_mode = m;
	Cvar_SetValue ("vid_mode", (float)m);

	vid_menudrawfn = VID_MenuDraw;
	vid_menukeyfn = VID_MenuKey;

	rst_start (rst_level_from_env (), display.refresh_hz);
	VID_StatsLines ();
	Con_Printf ("Display: %s %dx%d@%dHz%s%s\n", display.connector,
				display.phys_w, display.phys_h, display.refresh_hz,
				display.monitor[0] ? ", " : "", display.monitor);
}

void VID_Shutdown (void)
{
	if (!video_up)
		return;
	Slow_Write ();
	rst_stop ();
	rv_set_overlay (NULL, 0, 0);
	rv_shutdown ();
	video_up = 0;
}

/*
================
The simple stats level: four lines in Quake's own font, top right
================
*/
static void VID_DrawSimpleStats (void)
{
	const char	*lines[4];
	int			n, i, x, len;

	n = rst_simple_lines (lines);
	for (i = 0; i < n; i++)
	{
		len = strlen (lines[i]);
		x = vid.conwidth - 8 * len - 8;
		if (x < 0)
			x = 0;
		Draw_String (x, 8 + i * 10, (char *)lines[i]);
	}
}

void VID_Update (vrect_t *rects)
{
	static int	frames, mouse_hz;	// as the stats panel says
	int		w, h;

	if (!video_up)
		return;
	if (rst_level () == RST_SIMPLE)
		VID_DrawSimpleStats ();
	else if (rst_level () == RST_VERBOSE)
	{
		const uint32_t	*panel = rst_panel (&w, &h);
		rv_set_overlay (panel, w, h);
	}
	Slow_Enter (SLOW_SCREEN);
	rv_present (vid.buffer);
	Slow_Frame ();
	rst_frame ();

	// (the mouse's rate is measured, and never quite the same)
	if (++frames % 32 == 0 && abs (ri_mouse_hz () - mouse_hz) * 5 > mouse_hz)
	{
		mouse_hz = ri_mouse_hz ();
		VID_StatsLines ();
	}

	if (vid_vsync.value != vsync_set)
	{
		vsync_set = vid_vsync.value;
		rv_set_vsync (vsync_set != 0);
		VID_StatsLines ();
	}
	if (vid_colors.value != colors_set)
	{
		VID_MakeColors ();
		VID_StatsLines ();
	}
	if ((int)vid_mode.value != current_mode)
	{
		VID_SetMode ((int)vid_mode.value, vid_current_palette);
		rst_loading ();		// (the mode change isn't a stutter)
	}
}

void D_BeginDirectRect (int x, int y, byte *pbitmap, int width, int height)
{
}

void D_EndDirectRect (int x, int y, int width, int height)
{
}

void VID_HandlePause (qboolean pause)
{
}


/*
===============================================================================

The Video Modes menu (Options > Video Options)

===============================================================================
*/

static int	vid_menu_cursor = -1;		// index into vid_modes

static void VID_MenuDraw (void)
{
	qpic_t	*p;
	int		i, x, row[2] = {0, 0}, wide, y;
	char	text[64];

	p = Draw_CachePic ("gfx/vidmodes.lmp");
	M_DrawPic ((320 - p->width) / 2, 4, p);

	if (vid_menu_cursor < 0 || !VID_ModeFits (vid_menu_cursor))
		vid_menu_cursor = current_mode;

	y = 36;
	M_Print (16, y, "        Screen:");
	sprintf (text, "%dx%d %dHz", display.phys_w, display.phys_h, display.refresh_hz);
	M_PrintWhite (16 + 16 * 8, y, text);
	y += 12;

	// two columns: 4:3, and the screen's own shape
	M_Print (32, y, "4:3");
	for (i = FIRST_WIDE; i < NUM_MODES && !VID_ModeFits (i); i++)
		;
	if (i < NUM_MODES)
		M_Print (192, y, "Widescreen");
	y += 12;
	for (i = 0; i < NUM_MODES; i++)
	{
		if (!VID_ModeFits (i))
			continue;
		wide = i >= FIRST_WIDE;
		x = wide ? 192 : 32;
		sprintf (text, "%4d x %-4d%s", vid_modes[i].width, vid_modes[i].height,
				 !wide && vid_modes[i].height * 4 != vid_modes[i].width * 3 ? " tall" : "");
		if (i == current_mode)
			M_PrintWhite (x, y + row[wide] * 8, text);
		else
			M_Print (x, y + row[wide] * 8, text);
		if (i == vid_menu_cursor)
			M_DrawCharacter (x - 16, y + row[wide] * 8, 12 + ((int)(realtime * 4) & 1));
		row[wide]++;
	}
	y += (row[0] > row[1] ? row[0] : row[1]) * 8 + 4;
	// the 2D scale (scr_scale): menus, status bar, console, messages
	if (scr_scale.value <= 0)
		sprintf (text, "Auto (%dx)", draw_scale);
	else
		sprintf (text, "%dx", draw_scale);
	M_Print (16, y, "  Menus & HUD:");
	M_PrintWhite (16 + 15 * 8, y, text);
	y += 8;
	M_Print (16, y, "       Colors:");
	M_PrintWhite (16 + 15 * 8, y, vid_colors.value == 8 ? "Classic (256)" : "32-bit");
	y += 12;
	M_Print (16, y, "Enter: switch to the mode");
	// how the current mode is put on the screen
	if (display.img_w == (int)vid.width && display.img_h == (int)vid.height)
		sprintf (text, "Shown 1:1");
	else
		sprintf (text, "Shown at %dx%d, %s", display.img_w, display.img_h,
				 display.filtered ? "smoothed" : "exact");
	M_Print (16, y + 8, text);
	M_Print (16, y + 16, "Left/Right: HUD size   C: colors");
}

static void VID_MenuKey (int key)
{
	int		i;

	switch (key)
	{
	case K_ESCAPE:
		S_LocalSound ("misc/menu1.wav");
		M_Menu_Options_f ();
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		for (i = vid_menu_cursor - 1; i >= 0; i--)
			if (VID_ModeFits (i))
			{
				vid_menu_cursor = i;
				break;
			}
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		for (i = vid_menu_cursor + 1; i < NUM_MODES; i++)
			if (VID_ModeFits (i))
			{
				vid_menu_cursor = i;
				break;
			}
		break;

	case K_ENTER:
		S_LocalSound ("misc/menu1.wav");
		Cvar_SetValue ("vid_mode", (float)vid_menu_cursor);	// (VID_Update)
		break;

	case 'c':
		S_LocalSound ("misc/menu3.wav");
		Cvar_SetValue ("vid_colors", vid_colors.value == 8 ? 32 : 8);	// (VID_Update)
		break;

	case K_LEFTARROW:		// menus & HUD: Auto, 1x .. the largest
	case K_RIGHTARROW:
		{
			int	max = vid.width / 320, s = (int)scr_scale.value;
			if ((int)vid.height / 200 < max)
				max = vid.height / 200;
			if (max < 1)
				max = 1;
			if (s < 0 || s > max)
				s = 0;
			s += key == K_RIGHTARROW ? 1 : -1;	// (0 = Auto, after the largest)
			if (s > max)
				s = 0;
			if (s < 0)
				s = max;
			S_LocalSound ("misc/menu3.wav");
			Cvar_SetValue ("scr_scale", (float)s);	// (SCR_UpdateScreen)
		}
		break;
	}
}

/*
===============================================================================

Input: keyboard and mouse from evdev

===============================================================================
*/

cvar_t	m_filter = {"m_filter", "0"};
// RQUAKE: mouse look always on (as if the mouse-look key were held down):
// the mouse only turns and looks up and down, it never walks
cvar_t	freelook = {"freelook", "1", true};

static int		input_up;
static float	mouse_x, mouse_y, old_mouse_x, old_mouse_y;
static float	mx, my;		// since the last frame, in even shares (motion.h)

// Linux KEY_* code -> Quake key (0: none)
static int MapKey (int code)
{
	static const char	row1[] = "1234567890-=";	// KEY_1..KEY_EQUAL
	static const char	row2[] = "qwertyuiop[]";	// KEY_Q..KEY_RIGHTBRACE
	static const char	row3[] = "asdfghjkl;'`";	// KEY_A..KEY_GRAVE
	static const char	row4[] = "zxcvbnm,./";		// KEY_Z..KEY_SLASH

	if (code >= KEY_1 && code <= KEY_EQUAL)
		return row1[code - KEY_1];
	if (code >= KEY_Q && code <= KEY_RIGHTBRACE)
		return row2[code - KEY_Q];
	if (code >= KEY_A && code <= KEY_GRAVE)
		return row3[code - KEY_A];
	if (code >= KEY_Z && code <= KEY_SLASH)
		return row4[code - KEY_Z];
	if (code >= KEY_F1 && code <= KEY_F10)
		return K_F1 + code - KEY_F1;

	switch (code)
	{
	case KEY_ESC:			return K_ESCAPE;
	case KEY_BACKSPACE:		return K_BACKSPACE;
	case KEY_TAB:			return K_TAB;
	case KEY_ENTER:
	case KEY_KPENTER:		return K_ENTER;
	case KEY_SPACE:			return K_SPACE;
	case KEY_BACKSLASH:		return '\\';
	case KEY_102ND:			return '\\';
	case KEY_LEFTCTRL:
	case KEY_RIGHTCTRL:		return K_CTRL;
	case KEY_LEFTSHIFT:
	case KEY_RIGHTSHIFT:	return K_SHIFT;
	case KEY_LEFTALT:
	case KEY_RIGHTALT:		return K_ALT;
	case KEY_F11:			return K_F11;
	case KEY_F12:			return K_F12;
	case KEY_UP:
	case KEY_KP8:			return K_UPARROW;
	case KEY_DOWN:
	case KEY_KP2:			return K_DOWNARROW;
	case KEY_LEFT:
	case KEY_KP4:			return K_LEFTARROW;
	case KEY_RIGHT:
	case KEY_KP6:			return K_RIGHTARROW;
	case KEY_HOME:
	case KEY_KP7:			return K_HOME;
	case KEY_END:
	case KEY_KP1:			return K_END;
	case KEY_PAGEUP:
	case KEY_KP9:			return K_PGUP;
	case KEY_PAGEDOWN:
	case KEY_KP3:			return K_PGDN;
	case KEY_INSERT:
	case KEY_KP0:			return K_INS;
	case KEY_DELETE:
	case KEY_KPDOT:			return K_DEL;
	case KEY_PAUSE:			return K_PAUSE;
	case KEY_KPMINUS:		return '-';
	case KEY_KPPLUS:		return '+';
	case KEY_KPASTERISK:	return '*';
	case KEY_KPSLASH:		return '/';
	case KEY_KP5:			return '5';
	}
	return 0;
}

static void IN_StartInput (void)
{
	if (input_up)
		return;
	ri_init ();
	input_up = 1;
}

void Sys_SendKeyEvents (void)
{
	ri_event	ev;
	int			k;

	if (!input_up)
		IN_StartInput ();
	while (ri_poll (&ev))
	{
		switch (ev.type)
		{
		case RI_KEY_DOWN:
		case RI_KEY_REPEAT:		// (the console and menus use repeats)
			if ((k = MapKey (ev.code)))
				Key_Event (k, true);
			break;
		case RI_KEY_UP:
			if ((k = MapKey (ev.code)))
				Key_Event (k, false);
			break;
		case RI_MOUSE_BUTTON:
			k = ev.code == BTN_LEFT ? K_MOUSE1 : ev.code == BTN_RIGHT ? K_MOUSE2
			  : ev.code == BTN_MIDDLE ? K_MOUSE3 : 0;
			if (k)
				Key_Event (k, ev.value != 0);
			break;
		case RI_MOUSE_MOTION:	// (ri_motion, in IN_MouseMove)
			break;
		case RI_MOUSE_WHEEL:
			k = ev.value > 0 ? K_MWHEELUP : K_MWHEELDOWN;
			Key_Event (k, true);
			Key_Event (k, false);
			break;
		}
	}
}

void Force_CenterView_f (void)
{
	cl.viewangles[PITCH] = 0;
}

void IN_Init (void)
{
	Cvar_RegisterVariable (&m_filter);
	Cvar_RegisterVariable (&freelook);
	Cmd_AddCommand ("force_centerview", Force_CenterView_f);
	IN_StartInput ();
}

void IN_Shutdown (void)
{
	if (input_up)
		ri_shutdown ();
	input_up = 0;
}

void IN_Commands (void)
{
	// (buttons arrive as key events in Sys_SendKeyEvents)
}

void IN_MouseMove (usercmd_t *cmd)
{
	int		mlook = (in_mlook.state & 1) || freelook.value;

	ri_motion (&mx, &my);
	if (m_filter.value)
	{
		mouse_x = (mx + old_mouse_x) * 0.5;
		mouse_y = (my + old_mouse_y) * 0.5;
	}
	else
	{
		mouse_x = mx;
		mouse_y = my;
	}
	old_mouse_x = mx;
	old_mouse_y = my;

	mouse_x *= sensitivity.value;
	mouse_y *= sensitivity.value;

// add mouse X/Y movement to cmd
	if ( (in_strafe.state & 1) || (lookstrafe.value && mlook))
		cmd->sidemove += m_side.value * mouse_x;
	else
		cl.viewangles[YAW] -= m_yaw.value * mouse_x;

	if (mlook)
		V_StopPitchDrift ();

	if ( mlook && !(in_strafe.state & 1))
	{
		cl.viewangles[PITCH] += m_pitch.value * mouse_y;
		if (cl.viewangles[PITCH] > 80)
			cl.viewangles[PITCH] = 80;
		if (cl.viewangles[PITCH] < -70)
			cl.viewangles[PITCH] = -70;
	}
	else
	{
		if ((in_strafe.state & 1) && noclip_anglehack)
			cmd->upmove -= m_forward.value * mouse_y;
		else
			cmd->forwardmove -= m_forward.value * mouse_y;
	}
}

void IN_Move (usercmd_t *cmd)
{
	IN_MouseMove (cmd);
}

void IN_ClearStates (void)
{
	ri_motion (&mx, &my);	// (forgotten)
	old_mouse_x = old_mouse_y = 0;
}
