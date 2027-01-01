/*
r_jobs.c -- Raspberry Quake: drawing on all cores

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

/*
What is seen, and where, is worked out as ever, by one core. But nothing is drawn then: it
is queued, and drawn by all of them.

  1. The surfaces whose texture has to be lit (R_DrawSurface), one after another.
  2. The world, in strips of 16 lines. What Quake's edge list gives is spans of pixels that
     never overlap, so the strips can be drawn in any order.
  3. Over it, strip by strip, what is drawn by depth: monsters, sprites, the gun, particles.
     Each strip has them in the order they were queued, so the picture is the same, pixel for
     pixel, whichever core draws what.

Whoever is done with a strip takes the next. The other cores start as soon as the world is
queued (R_StartDrawing), while this one still works out the monsters; then it helps
(R_FinishDrawing).

The threads are the scaler's (platform/scale.c): they have nothing to do at this time.
"r_threads 1" in the console draws on one core, to compare.

What a job needs is copied into the queue. id's drawing functions have their input and
their scratch in global variables: those are PER_CORE now, and set from the job. What jobs
only point to must stay until they are drawn: whoever is about to reuse it calls
R_FinishDrawing first (the surface cache, D_SCAlloc; a model to be loaded, Mod_Extradata).
*/

#include <sched.h>
#include <stdatomic.h>
#include "quakedef.h"
#include "r_local.h"
#include "d_local.h"
#include "scale.h"

#define STRIP_SHIFT		4
#define MAX_STRIPS		((MAXHEIGHT >> STRIP_SHIFT) + 1)

cvar_t	r_threads = {"r_threads", "0"};		// 0: all there are

PER_CORE int	strip_top, strip_bottom;
int				r_batch = 1;

typedef struct
{
	float		sdivzstepu, tdivzstepu, zistepu, sdivzstepv, tdivzstepv, zistepv;
	float		sdivzorigin, tdivzorigin, ziorigin;
	fixed16_t	sadjust, tadjust, bbextents, bbextentt;
	pixel_t		*cacheblock;
	int			cachewidth;
} gradients_t;

typedef struct
{
	drawkind_t	kind;
	int			color;
	gradients_t	g;
} spanjob_t;

typedef struct		// the spans of a job in one strip
{
	espan_t		*spans;
	int			job, next;
} spanpart_t;

typedef struct
{
	int			u, v, izi, pix, color;
} drawparticle_t;

typedef struct
{
	enum { OP_ALIAS, OP_SPRITE, OP_PARTICLES } kind;
	int				top, bottom;		// lines (bottom not included)
	affinetridesc_t	tris;				// OP_ALIAS
	byte			*colormap;
	int				numverts;
	gradients_t		g;					// OP_SPRITE
	sspan_t			*spans;
	int				first, count;		// OP_PARTICLES (count: OP_SPRITE's as well)
} drawop_t;

// lists that grow, and keep their memory
#define LIST(type)	struct { type *p; int num, max; }
#define NEW(list)	(((list).num == (list).max ? R_Grow ((void **)&(list).p, &(list).max, sizeof(*(list).p)) : (void)0), \
						&(list).p[(list).num++])

static void R_Grow (void **p, int *max, size_t size);

static LIST(drawsurf_t)		surfs;
static LIST(spanjob_t)		jobs;
static LIST(spanpart_t)		parts;
static LIST(drawop_t)		ops;
static LIST(drawparticle_t)	parts3d;

static struct { int first, last; }	strips[MAX_STRIPS];	// into parts, -1: none
static int			first_strip, end_strip;

static qboolean		started;							// the others are at it
static int			threads;
static atomic_int	next_surf, surfs_done, next_strip, next_over, over_ready;
static atomic_uchar	strip_done[MAX_STRIPS];

// memory for this batch: never moved, all given back at once
#define CHUNK	(1 << 20)
typedef struct chunk_s { struct chunk_s *next; size_t used, size; _Alignas(16) byte data[]; } chunk_t;
static chunk_t	*chunks, *chunk;

static void R_Grow (void **p, int *max, size_t size)
{
	*max = *max * 2 + 256;
	*p = realloc (*p, *max * size);
	if (!*p)
		Sys_Error ("R_Grow: out of memory");
}

static void *R_BatchAlloc (size_t size)
{
	void	*p;

	size = (size + 15) & ~15;
	while (chunk && chunk->used + size > chunk->size)
		chunk = chunk->next;
	if (!chunk)
	{
		size_t	want = size > CHUNK ? size : CHUNK;

		chunk = malloc (sizeof(*chunk) + want);
		if (!chunk)
			Sys_Error ("R_BatchAlloc: out of memory");
		chunk->size = want;
		chunk->used = 0;
		chunk->next = chunks;
		chunks = chunk;
	}
	p = chunk->data + chunk->used;
	chunk->used += size;
	return p;
}

static inline void R_GetGradients (gradients_t *g)
{
	g->sdivzstepu = d_sdivzstepu; g->tdivzstepu = d_tdivzstepu; g->zistepu = d_zistepu;
	g->sdivzstepv = d_sdivzstepv; g->tdivzstepv = d_tdivzstepv; g->zistepv = d_zistepv;
	g->sdivzorigin = d_sdivzorigin; g->tdivzorigin = d_tdivzorigin; g->ziorigin = d_ziorigin;
	g->sadjust = sadjust; g->tadjust = tadjust;
	g->bbextents = bbextents; g->bbextentt = bbextentt;
	g->cacheblock = cacheblock; g->cachewidth = cachewidth;
}

static inline void R_SetGradients (const gradients_t *g)
{
	d_sdivzstepu = g->sdivzstepu; d_tdivzstepu = g->tdivzstepu; d_zistepu = g->zistepu;
	d_sdivzstepv = g->sdivzstepv; d_tdivzstepv = g->tdivzstepv; d_zistepv = g->zistepv;
	d_sdivzorigin = g->sdivzorigin; d_tdivzorigin = g->tdivzorigin; d_ziorigin = g->ziorigin;
	sadjust = g->sadjust; tadjust = g->tadjust;
	bbextents = g->bbextents; bbextentt = g->bbextentt;
	cacheblock = g->cacheblock; cachewidth = g->cachewidth;
}

/*
===============================================================================

QUEUEING

===============================================================================
*/

static void R_EmptyQueue (void)
{
	int		i;

	surfs.num = jobs.num = parts.num = ops.num = parts3d.num = 0;
	for (i=0 ; i<MAX_STRIPS ; i++)
		strips[i].first = strips[i].last = -1;
	for (chunk = chunks ; chunk ; chunk = chunk->next)
		chunk->used = 0;
	chunk = chunks;
}

void R_InitJobs (void)
{
	int		i;

	Cvar_RegisterVariable (&r_threads);
	R_EmptyQueue ();
	for (i=0 ; i<256 ; i++)
		r_samecolors[i] = i;
}

void R_QueueSurface (void)
{
	*NEW(surfs) = r_drawsurf;
}

void R_QueueSpans (drawkind_t kind, int color, espan_t *spans)
{
	const int	n = jobs.num;
	spanjob_t	*job = NEW(jobs);
	spanpart_t	*part;
	espan_t		*last;
	int			strip;

	job->kind = kind;
	job->color = color;
	R_GetGradients (&job->g);

	// (they come from the bottom to the top)
	while (spans)
	{
		strip = spans->v >> STRIP_SHIFT;
		for (last = spans ; last->pnext && last->pnext->v >> STRIP_SHIFT == strip ; last = last->pnext)
			;
		part = NEW(parts);
		part->spans = spans;
		part->job = n;
		part->next = -1;
		if (strips[strip].last < 0)
			strips[strip].first = parts.num - 1;
		else
			parts.p[strips[strip].last].next = parts.num - 1;
		strips[strip].last = parts.num - 1;
		spans = last->pnext;
		last->pnext = NULL;
	}
}

void R_QueueAlias (finalvert_t *verts, int numverts, mtriangle_t *tris, int numtris, qboolean copytris)
{
	drawop_t	*op;
	int			i, k, v, top = MAXHEIGHT, bottom = -1;

	for (i=0 ; i<numtris ; i++)
		for (k=0 ; k<3 ; k++)
		{
			v = verts[tris[i].vertindex[k]].v[1];
			if (v < top)
				top = v;
			if (v > bottom)
				bottom = v;
		}
	if (bottom < top)
		return;

	op = NEW(ops);
	op->kind = OP_ALIAS;
	op->top = top;
	op->bottom = bottom + 1;
	op->tris = r_affinetridesc;
	op->tris.pfinalverts = memcpy (R_BatchAlloc (numverts * sizeof(*verts)), verts, numverts * sizeof(*verts));
	op->tris.ptriangles = copytris ? memcpy (R_BatchAlloc (numtris * sizeof(*tris)), tris, numtris * sizeof(*tris))
						: tris;
	op->tris.numtriangles = numtris;
	op->colormap = acolormap;
	op->numverts = numverts;
}

void R_QueueSprite (sspan_t *spans, int count)
{
	drawop_t	*op;

	if (count <= 0)
		return;
	op = NEW(ops);
	op->kind = OP_SPRITE;
	op->top = spans[0].v;
	op->bottom = spans[count-1].v + 1;
	op->spans = memcpy (R_BatchAlloc (count * sizeof(*spans)), spans, count * sizeof(*spans));
	op->count = count;
	R_GetGradients (&op->g);
}

void R_QueueParticle (int u, int v, int izi, int pix, int color)
{
	drawop_t		*op = ops.num ? &ops.p[ops.num-1] : NULL;
	const int		height = pix << d_y_aspect_shift;

	// (64 to a job, so that not every strip has to look at all of them)
	if (!op || op->kind != OP_PARTICLES || op->count == 64)
	{
		op = NEW(ops);
		op->kind = OP_PARTICLES;
		op->first = parts3d.num;
		op->count = 0;
		op->top = MAXHEIGHT;
		op->bottom = 0;
	}
	*NEW(parts3d) = (drawparticle_t){ u, v, izi, pix, color };
	op->count++;
	if (v < op->top)
		op->top = v;
	if (v + height > op->bottom)
		op->bottom = v + height;
}

/*
===============================================================================

DRAWING

===============================================================================
*/

static void R_WaitFor (atomic_int *what, int value)
{
	int		n;

	for (n=0 ; atomic_load_explicit (what, memory_order_acquire) < value ; n++)
	{
		if (n > 2000)
			sched_yield ();
#ifdef __aarch64__
		__asm__ volatile ("isb");	// (a short pause)
#endif
	}
}

static void R_WorldStrip (int strip)
{
	int		i;

	for (i = strips[strip].first ; i >= 0 ; i = parts.p[i].next)
	{
		const spanjob_t	*job = &jobs.p[parts.p[i].job];
		espan_t			*spans = parts.p[i].spans;

		R_SetGradients (&job->g);
		switch (job->kind)
		{
		case DRAW_WALL:		(*d_drawspans) (spans); break;
		case DRAW_WATER:	Turbulent8 (spans); break;
		case DRAW_SKY:		D_DrawSkyScans8 (spans); break;
		case DRAW_SOLID:	D_DrawSolidSpans (spans, job->color); break;
		}
		D_DrawZSpans (spans);
	}
}

static void R_ParticleStrip (const drawparticle_t *p, int count)
{
	for ( ; count ; count--, p++)
	{
		int		v = p->v, bottom = p->v + (p->pix << d_y_aspect_shift), i;
		short	*pz;
		dot_t	*pdest;

		if (v < strip_top)
			v = strip_top;
		if (bottom > strip_bottom)
			bottom = strip_bottom;
		for ( ; v < bottom ; v++)
		{
			pz = d_pzbuffer + d_zwidth * v + p->u;
			pdest = d_viewbuffer + d_scantable[v] + p->u;
			for (i=0 ; i<p->pix ; i++)
				if (pz[i] <= p->izi)
				{
					pz[i] = p->izi;
					pdest[i] = DOT_UNLIT (p->color);
				}
		}
	}
}

static void R_OverStrip (int strip)
{
	int		i;

	for (i=0 ; i<ops.num ; i++)
	{
		const drawop_t	*op = &ops.p[i];

		if (op->bottom <= strip_top || op->top >= strip_bottom)
			continue;
		switch (op->kind)
		{
		case OP_ALIAS:
			r_affinetridesc = op->tris;
			acolormap = op->colormap;
			if (op->tris.drawtype)
				D_PolysetDrawFinalVerts (op->tris.pfinalverts, op->numverts);
			D_PolysetDraw ();
			break;
		case OP_SPRITE:
			R_SetGradients (&op->g);
			D_SpriteDrawSpans (op->spans, op->count);
			break;
		case OP_PARTICLES:
			R_ParticleStrip (parts3d.p + op->first, op->count);
			break;
		}
	}
}

static inline void R_SetStrip (int strip)
{
	strip_top = strip << STRIP_SHIFT;
	strip_bottom = strip_top + (1 << STRIP_SHIFT);
}

// what each core does, until nothing is left
static void R_Work (int who)
{
	int		i;

	while ((i = atomic_fetch_add (&next_surf, 1)) < surfs.num)
	{
		r_drawsurf = surfs.p[i];
		R_DrawSurface ();
		atomic_fetch_add_explicit (&surfs_done, 1, memory_order_release);
	}
	R_WaitFor (&surfs_done, surfs.num);

	while ((i = atomic_fetch_add (&next_strip, 1)) < end_strip)
	{
		R_SetStrip (i);
		R_WorldStrip (i);
		atomic_store_explicit (&strip_done[i], 1, memory_order_release);
	}

	// (the first core may still be busy with the monsters)
	R_WaitFor (&over_ready, 1);
	if (!ops.num)
		return;
	while ((i = atomic_fetch_add (&next_over, 1)) < end_strip)
	{
		while (!atomic_load_explicit (&strip_done[i], memory_order_acquire))
			sched_yield ();
		R_SetStrip (i);
		R_OverStrip (i);
	}
}

void R_StartDrawing (void)
{
	int		i;

	if (started)
		return;
	started = true;
	threads = rs_job_threads ();
	if (r_threads.value >= 1 && r_threads.value < threads)
		threads = (int)r_threads.value;

	first_strip = r_refdef.vrect.y >> STRIP_SHIFT;
	end_strip = (r_refdef.vrectbottom + (1 << STRIP_SHIFT) - 1) >> STRIP_SHIFT;
	for (i=first_strip ; i<end_strip ; i++)
		atomic_store_explicit (&strip_done[i], 0, memory_order_relaxed);
	atomic_store (&next_surf, 0);
	atomic_store (&surfs_done, 0);
	atomic_store (&next_strip, first_strip);
	atomic_store (&next_over, first_strip);
	atomic_store (&over_ready, 0);
	if (threads > 1)
		rs_job_start (R_Work, threads);
}

void R_FinishDrawing (void)
{
	// what this core was about to queue: drawing uses the same variables
	gradients_t		g;
	drawsurf_t		surf = r_drawsurf;
	affinetridesc_t	tris = r_affinetridesc;
	byte			*colormap = acolormap;

	if (!started && !surfs.num && !jobs.num && !ops.num)
		return;
	R_GetGradients (&g);

	R_StartDrawing ();
	atomic_store_explicit (&over_ready, 1, memory_order_release);
	R_Work (0);
	if (threads > 1)
		rs_job_finish ();
	started = false;
	r_batch++;
	R_EmptyQueue ();

	R_SetGradients (&g);
	r_drawsurf = surf;
	r_affinetridesc = tris;
	acolormap = colormap;
}

/*
===============================================================================

UNDER WATER

===============================================================================
*/

static void			(*warp_lines) (int from, int to);
static int			warp_height;
static atomic_int	next_line;

static void R_WarpWork (int who)
{
	int		v;

	while ((v = atomic_fetch_add (&next_line, 32)) < warp_height)
		warp_lines (v, v + 32 < warp_height ? v + 32 : warp_height);
}

void R_WarpLines (void (*lines) (int from, int to), int height)
{
	int		n = rs_job_threads ();

	if (r_threads.value >= 1 && r_threads.value < n)
		n = (int)r_threads.value;
	warp_lines = lines;
	warp_height = height;
	atomic_store (&next_line, 0);
	if (n > 1)
		rs_job_start (R_WarpWork, n);
	R_WarpWork (0);
	if (n > 1)
		rs_job_finish ();
}
