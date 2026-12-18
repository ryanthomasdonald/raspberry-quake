/*
 * lha.h - unpack LHA/LZH archives (the installers of mid-90s DOS games:
 * the Quake CD's RESOURCE.1 is one, behind a self-extractor stub).
 *
 * Level 0, 1 and 2 headers; -lh0- (stored) and -lh5-/-lh6-/-lh7-
 * (LZSS + static Huffman, 8/32/64 KiB window) members; CRC-16 checked.
 * A self-extracting archive is found by scanning for its first header.
 */
#ifndef RQUAKE_LHA_H
#define RQUAKE_LHA_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char name[256];             /* '/'-separated path, as stored */
    char method[6];             /* "-lh5-" */
    uint32_t packed, size;
    uint16_t crc;
    const uint8_t *data;        /* the packed bytes, inside the archive */
} lha_member;

/* Calls fn for each member of the archive in buf (len bytes); fn returns
 * nonzero to stop. Returns the number of members, or -1 if there's no
 * archive or a header is damaged. */
int lha_list(const uint8_t *buf, size_t len,
             int (*fn)(void *ctx, const lha_member *m), void *ctx);

/* Unpack a member into out (m->size bytes). 0, or -1: unknown method,
 * damaged data or a CRC mismatch. */
int lha_extract(const lha_member *m, uint8_t *out);

/* CRC-16 (the ARC/LHA polynomial, 0xA001 reflected), for the tests. */
uint16_t lha_crc16(uint16_t crc, const uint8_t *p, size_t n);

#endif
