/*
 * music.h - what the stats panel asks of the music player: Raspberry
 * Quake's is the CD player (WinQuake/cd_rquake.c), which streams the disc
 * image's audio tracks.
 */
#ifndef RQUAKE_MUSIC_H
#define RQUAKE_MUSIC_H

/* The music's load so far: CPU seconds spent producing it, and seconds
 * of audio produced. Their ratio is the share of one core. */
void rm_load(double *cpu_seconds, double *audio_seconds);

#endif
