/*
r_jobs.h -- Raspberry Quake: drawing on all cores (r_jobs.c)

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

typedef enum { DRAW_WALL, DRAW_WATER, DRAW_SKY, DRAW_SOLID } drawkind_t;

// the lines this core may draw on: a strip of the screen
extern PER_CORE int	strip_top, strip_bottom;		// (bottom not included)

// changes whenever everything queued has been drawn. What the surface cache gave out
// since (surfcache_t.batch) is still needed
extern int		r_batch;

void R_InitJobs (void);

// The world. In any order: no two of its spans touch the same pixel.
void R_QueueSurface (void);						// r_drawsurf is to be lit
void R_QueueSpans (drawkind_t kind, int color, espan_t *spans);
												// with the gradients (d_sdivzstepu...) as they are now
void R_StartDrawing (void);						// that's all of the world: the other cores begin

// Over it, in this order
void R_QueueAlias (finalvert_t *verts, int numverts, mtriangle_t *tris, int numtris,
				   qboolean copytris);			// r_affinetridesc, acolormap
void R_QueueSprite (sspan_t *spans, int count);
void R_QueueParticle (int u, int v, int izi, int pix, int color);

void R_FinishDrawing (void);					// all that was queued is on the screen after this
void R_WarpLines (void (*lines) (int from, int to), int height);
