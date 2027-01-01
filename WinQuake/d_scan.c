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
// d_scan.c
//
// Portable C scan-level rasterization code, all pixel depths.

#include "quakedef.h"
#include "r_local.h"
#include "d_local.h"

PER_CORE unsigned char	*r_turb_pbase;
PER_CORE dot_t			*r_turb_pdest;
PER_CORE fixed16_t		r_turb_s, r_turb_t, r_turb_sstep, r_turb_tstep;
PER_CORE int				*r_turb_turb;
PER_CORE int				r_turb_spancount;

void D_DrawTurbulent8Span (void);


/*
=============
D_WarpScreen

// this performs a slight compression of the screen at the same time as
// the sine warp, to keep the edges from wrapping
=============
*/
// RQUAKE: the waves were 3 pixels high and 128 long on any screen, made
// for 320x200; now they are that many 320ths of the width
static int	warp_turb[MAXWIDTH > MAXHEIGHT ? MAXWIDTH : MAXHEIGHT];
static dot_t	*warp_rows[MAXHEIGHT + AMP2*2*(MAXWIDTH/320 + 1)];
static int	warp_columns[MAXWIDTH + AMP2*2*(MAXWIDTH/320 + 1)];

static void D_WarpLines (int from, int to)
{
	int			u, v;
	const int	width = scr_vrect.width, *turb = warp_turb;

	for (v=from ; v<to ; v++)
	{
		dot_t	*dest = vid.buffer + (scr_vrect.y + v) * vid.rowbytes + scr_vrect.x;
		int		*col = &warp_columns[turb[v]];
		dot_t	**row = &warp_rows[v];

		for (u=0 ; u<width ; u++)
			dest[u] = row[turb[u]][col[u]];
	}
}

void D_WarpScreen (void)
{
	int		w, h, u, v, amp;
	float	scale, phase;

	w = r_refdef.vrect.width;
	h = r_refdef.vrect.height;
	scale = vid.width / 320.0;
	if (scale < 1)
		scale = 1;
	amp = (int)(AMP2 * 2 * scale);

	for (v=0 ; v<scr_vrect.height+amp ; v++)
		warp_rows[v] = d_viewbuffer + screenwidth *
				(r_refdef.vrect.y + v * h / (scr_vrect.height + amp));

	for (u=0 ; u<scr_vrect.width+amp ; u++)
		warp_columns[u] = r_refdef.vrect.x + u * w / (scr_vrect.width + amp);

	phase = (int)(cl.time*SPEED*scale) % (int)(CYCLE*scale);
	for (u=0 ; u<scr_vrect.width || u<scr_vrect.height ; u++)
		warp_turb[u] = (int)(AMP2 * scale * (1 + sin ((u + phase) * (2*M_PI) / (CYCLE*scale))));

	R_WarpLines (D_WarpLines, scr_vrect.height);
}


#if	!id386

/*
=============
D_DrawTurbulent8Span
=============
*/
void D_DrawTurbulent8Span (void)
{
	int					sturb, tturb, count = r_turb_spancount;
	fixed16_t			s = r_turb_s, t = r_turb_t;		// (RQUAKE: local, as in D_DrawSpans8)
	const fixed16_t		sstep = r_turb_sstep, tstep = r_turb_tstep;
	const int			*turb = r_turb_turb;
	const unsigned char	*pbase = r_turb_pbase;
	dot_t				*pdest = r_turb_pdest;

	do
	{
		sturb = ((s + turb[(t>>16)&(CYCLE-1)])>>16)&63;
		tturb = ((t + turb[(s>>16)&(CYCLE-1)])>>16)&63;
		*pdest++ = DOT_UNLIT (*(pbase + (tturb<<6) + sturb));
		s += sstep;
		t += tstep;
	} while (--count > 0);

	r_turb_s = s;
	r_turb_t = t;
	r_turb_pdest = pdest;
	r_turb_spancount = 0;
}

#endif	// !id386


/*
=============
Turbulent8
=============
*/
void Turbulent8 (espan_t *pspan)
{
	int				count;
	fixed16_t		snext, tnext;
	float			sdivz, tdivz, zi, z, du, dv, spancountminus1;
	float			sdivz16stepu, tdivz16stepu, zi16stepu;
	
	r_turb_turb = sintable + ((int)(cl.time*SPEED)&(CYCLE-1));

	r_turb_sstep = 0;	// keep compiler happy
	r_turb_tstep = 0;	// ditto

	r_turb_pbase = (unsigned char *)cacheblock;

	sdivz16stepu = d_sdivzstepu * 16;
	tdivz16stepu = d_tdivzstepu * 16;
	zi16stepu = d_zistepu * 16;

	do
	{
		r_turb_pdest = d_viewbuffer + screenwidth * pspan->v + pspan->u;

		count = pspan->count;

	// calculate the initial s/z, t/z, 1/z, s, and t and clamp
		du = (float)pspan->u;
		dv = (float)pspan->v;

		sdivz = d_sdivzorigin + dv*d_sdivzstepv + du*d_sdivzstepu;
		tdivz = d_tdivzorigin + dv*d_tdivzstepv + du*d_tdivzstepu;
		zi = d_ziorigin + dv*d_zistepv + du*d_zistepu;
		z = (float)0x10000 / zi;	// prescale to 16.16 fixed-point

		r_turb_s = (int)(sdivz * z) + sadjust;
		if (r_turb_s > bbextents)
			r_turb_s = bbextents;
		else if (r_turb_s < 0)
			r_turb_s = 0;

		r_turb_t = (int)(tdivz * z) + tadjust;
		if (r_turb_t > bbextentt)
			r_turb_t = bbextentt;
		else if (r_turb_t < 0)
			r_turb_t = 0;

		do
		{
		// calculate s and t at the far end of the span
			if (count >= 16)
				r_turb_spancount = 16;
			else
				r_turb_spancount = count;

			count -= r_turb_spancount;

			if (count)
			{
			// calculate s/z, t/z, zi->fixed s and t at far end of span,
			// calculate s and t steps across span by shifting
				sdivz += sdivz16stepu;
				tdivz += tdivz16stepu;
				zi += zi16stepu;
				z = (float)0x10000 / zi;	// prescale to 16.16 fixed-point

				snext = (int)(sdivz * z) + sadjust;
				if (snext > bbextents)
					snext = bbextents;
				else if (snext < 16)
					snext = 16;	// prevent round-off error on <0 steps from
								//  from causing overstepping & running off the
								//  edge of the texture

				tnext = (int)(tdivz * z) + tadjust;
				if (tnext > bbextentt)
					tnext = bbextentt;
				else if (tnext < 16)
					tnext = 16;	// guard against round-off error on <0 steps

				r_turb_sstep = (snext - r_turb_s) >> 4;
				r_turb_tstep = (tnext - r_turb_t) >> 4;
			}
			else
			{
			// calculate s/z, t/z, zi->fixed s and t at last pixel in span (so
			// can't step off polygon), clamp, calculate s and t steps across
			// span by division, biasing steps low so we don't run off the
			// texture
				spancountminus1 = (float)(r_turb_spancount - 1);
				sdivz += d_sdivzstepu * spancountminus1;
				tdivz += d_tdivzstepu * spancountminus1;
				zi += d_zistepu * spancountminus1;
				z = (float)0x10000 / zi;	// prescale to 16.16 fixed-point
				snext = (int)(sdivz * z) + sadjust;
				if (snext > bbextents)
					snext = bbextents;
				else if (snext < 16)
					snext = 16;	// prevent round-off error on <0 steps from
								//  from causing overstepping & running off the
								//  edge of the texture

				tnext = (int)(tdivz * z) + tadjust;
				if (tnext > bbextentt)
					tnext = bbextentt;
				else if (tnext < 16)
					tnext = 16;	// guard against round-off error on <0 steps

				if (r_turb_spancount > 1)
				{
					r_turb_sstep = (snext - r_turb_s) / (r_turb_spancount - 1);
					r_turb_tstep = (tnext - r_turb_t) / (r_turb_spancount - 1);
				}
			}

			r_turb_s = r_turb_s & ((CYCLE<<16)-1);
			r_turb_t = r_turb_t & ((CYCLE<<16)-1);

			D_DrawTurbulent8Span ();

			r_turb_s = snext;
			r_turb_t = tnext;

		} while (count > 0);

	} while ((pspan = pspan->pnext) != NULL);
}


#if	!id386

/*
=============
D_DrawSpans8

RQUAKE: the same, to the pixel. But what doesn't change in a span is in local variables: a
pixel is a byte, which for the compiler could be part of anything, so it read the texture's
width again after each one.
=============
*/
void D_DrawSpans8 (espan_t *pspan)
{
	int					count, spancount;
	dot_t				*pdest;
	fixed16_t			s, t, snext, tnext, sstep, tstep;
	float				sdivz, tdivz, zi, z, du, dv, spancountminus1;
	const dot_t			*const pbase = (dot_t *)cacheblock;
	const int			width = cachewidth;
	const float			sdivzstepu = d_sdivzstepu, tdivzstepu = d_tdivzstepu, zistepu = d_zistepu;
	const float			sdivzstepv = d_sdivzstepv, tdivzstepv = d_tdivzstepv, zistepv = d_zistepv;
	const float			sdivzorigin = d_sdivzorigin, tdivzorigin = d_tdivzorigin, ziorigin = d_ziorigin;
	const float			sdivz8stepu = sdivzstepu * 8, tdivz8stepu = tdivzstepu * 8, zi8stepu = zistepu * 8;
	const fixed16_t		sadj = sadjust, tadj = tadjust, exts = bbextents, extt = bbextentt;

#define CLAMP(v, low, high)	((v) > (high) ? (high) : (v) < (low) ? (low) : (v))
#define TEXEL	pbase[(s >> 16) + (t >> 16) * width]

	do
	{
		pdest = d_viewbuffer + screenwidth * pspan->v + pspan->u;
		count = pspan->count;

	// calculate the initial s/z, t/z, 1/z, s, and t and clamp
		du = (float)pspan->u;
		dv = (float)pspan->v;

		sdivz = sdivzorigin + dv*sdivzstepv + du*sdivzstepu;
		tdivz = tdivzorigin + dv*tdivzstepv + du*tdivzstepu;
		zi = ziorigin + dv*zistepv + du*zistepu;
		z = (float)0x10000 / zi;	// prescale to 16.16 fixed-point

		s = (int)(sdivz * z) + sadj;
		s = CLAMP (s, 0, exts);
		t = (int)(tdivz * z) + tadj;
		t = CLAMP (t, 0, extt);

	// eight at a time, s and t exact at both ends. (At the far end 8 at least:
	// prevent round-off error on <0 steps from causing overstepping & running
	// off the edge of the texture)
		while (count > 8)
		{
			sdivz += sdivz8stepu;
			tdivz += tdivz8stepu;
			zi += zi8stepu;
			z = (float)0x10000 / zi;

			snext = (int)(sdivz * z) + sadj;
			snext = CLAMP (snext, 8, exts);
			tnext = (int)(tdivz * z) + tadj;
			tnext = CLAMP (tnext, 8, extt);

			sstep = (snext - s) >> 3;
			tstep = (tnext - t) >> 3;

			pdest[0] = TEXEL; s += sstep; t += tstep;
			pdest[1] = TEXEL; s += sstep; t += tstep;
			pdest[2] = TEXEL; s += sstep; t += tstep;
			pdest[3] = TEXEL; s += sstep; t += tstep;
			pdest[4] = TEXEL; s += sstep; t += tstep;
			pdest[5] = TEXEL; s += sstep; t += tstep;
			pdest[6] = TEXEL; s += sstep; t += tstep;
			pdest[7] = TEXEL;
			pdest += 8;
			count -= 8;

			s = snext;
			t = tnext;
		}

	// calculate s/z, t/z, zi->fixed s and t at last pixel in span (so
	// can't step off polygon), clamp, calculate s and t steps across
	// span by division, biasing steps low so we don't run off the
	// texture
		spancount = count;
		if (spancount > 1)
		{
			spancountminus1 = (float)(spancount - 1);
			sdivz += sdivzstepu * spancountminus1;
			tdivz += tdivzstepu * spancountminus1;
			zi += zistepu * spancountminus1;
			z = (float)0x10000 / zi;

			snext = (int)(sdivz * z) + sadj;
			snext = CLAMP (snext, 8, exts);
			tnext = (int)(tdivz * z) + tadj;
			tnext = CLAMP (tnext, 8, extt);

			sstep = (snext - s) / (spancount - 1);
			tstep = (tnext - t) / (spancount - 1);

			do
			{
				*pdest++ = TEXEL;
				s += sstep;
				t += tstep;
			} while (--spancount > 0);
		}
		else if (spancount == 1)
			*pdest = TEXEL;

	} while ((pspan = pspan->pnext) != NULL);
#undef CLAMP
#undef TEXEL
}

#endif


#if	!id386

/*
=============
D_DrawZSpans

RQUAKE: eight at a time
=============
*/
typedef int		int4_t __attribute__ ((vector_size (16)));
typedef short	short8_t __attribute__ ((vector_size (16)));
typedef unsigned	uint4_t __attribute__ ((vector_size (16)));

void D_DrawZSpans (espan_t *pspan)
{
	int			count;
	unsigned	izi, izistep;
	short		*pdest;
	double		zi;
	float		du, dv;
	uint4_t		lo, hi, step8;

// FIXME: check for clamping/range problems
// we count on FP exceptions being turned off to avoid range problems
	izistep = (int)(d_zistepu * 0x8000 * 0x10000);
	step8 = (uint4_t){ izistep, izistep, izistep, izistep } * 8;

	do
	{
		pdest = d_pzbuffer + (d_zwidth * pspan->v) + pspan->u;

		count = pspan->count;

	// calculate the initial 1/z
		du = (float)pspan->u;
		dv = (float)pspan->v;

		zi = d_ziorigin + dv*d_zistepv + du*d_zistepu;
	// we count on FP exceptions being turned off to avoid range problems
		izi = (int)(zi * 0x8000 * 0x10000);

		if (count >= 8)
		{
			lo = (uint4_t){ izi, izi + izistep, izi + izistep * 2, izi + izistep * 3 };
			hi = lo + (uint4_t){ izistep, izistep, izistep, izistep } * 4;
			do
			{
				// the upper half of each
				const short8_t	z = __builtin_shufflevector ((short8_t)lo, (short8_t)hi,
											1, 3, 5, 7, 9, 11, 13, 15);

				memcpy (pdest, &z, sizeof(z));
				lo += step8;
				hi += step8;
				pdest += 8;
				count -= 8;
			} while (count >= 8);
			izi = lo[0];
		}
		for ( ; count > 0 ; count--)
		{
			*pdest++ = (short)((int)izi >> 16);
			izi += izistep;
		}

	} while ((pspan = pspan->pnext) != NULL);
}

#endif

