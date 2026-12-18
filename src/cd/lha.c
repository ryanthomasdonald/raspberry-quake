/*
 * lha.c - LHA/LZH archives (see lha.h).
 *
 * The -lh5-/-lh6-/-lh7- format (Haruhiko Okumura's ar002, as used by
 * LHA 2.x): blocks of LZSS symbols coded with three static Huffman
 * tables (literals and lengths, distance bit counts, and the table that
 * codes the first table's code lengths). Written from the format's
 * description; codes are canonical, so each table is decoded through a
 * flat 16-bit lookup (code lengths are at most 16).
 */
#include "lha.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ CRC */

uint16_t lha_crc16(uint16_t crc, const uint8_t *p, size_t n)
{
    static uint16_t table[256];
    if (!table[1])
        for (int i = 0; i < 256; i++) {
            uint16_t c = (uint16_t)i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? (uint16_t)((c >> 1) ^ 0xA001) : (uint16_t)(c >> 1);
            table[i] = c;
        }
    while (n--)
        crc = (uint16_t)(table[(crc ^ *p++) & 0xff] ^ (crc >> 8));
    return crc;
}

/* -------------------------------------------------------------- headers */

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static int is_method(const uint8_t *m)
{
    return m[0] == '-' && m[1] == 'l' && (m[2] == 'h' || m[2] == 'z') &&
           m[4] == '-';
}

/* Append an extended header's file or directory name. */
static void ext_name(lha_member *m, char *dir, size_t dirn, const uint8_t *e, int len)
{
    if (len <= 0)
        return;
    if (e[0] == 0x01) {                         /* file name */
        int n = len - 1 < 255 ? len - 1 : 255;
        memcpy(m->name, e + 1, (size_t)n);
        m->name[n] = 0;
    } else if (e[0] == 0x02) {                  /* directory, 0xFF separated */
        size_t k = 0;
        for (int i = 1; i < len && k + 2 < dirn; i++)
            dir[k++] = e[i] == 0xFF ? '/' : (char)e[i];
        if (k && dir[k - 1] != '/')
            dir[k++] = '/';
        dir[k] = 0;
    }
}

/* Parse the header at p. Fills m and returns the offset of the next one,
 * or 0 at the archive's end, or -1 when damaged. */
static long parse(const uint8_t *buf, size_t len, size_t p, lha_member *m)
{
    memset(m, 0, sizeof(*m));
    if (p >= len || buf[p] == 0)
        return 0;
    if (p + 22 > len)
        return -1;
    const uint8_t *h = buf + p;
    int level = h[20];
    if (!is_method(h + 2))
        return -1;
    memcpy(m->method, h + 2, 5);
    m->size = le32(h + 11);
    char dir[256] = "";
    size_t data;
    uint32_t packed = le32(h + 7);

    if (level == 0 || level == 1) {
        size_t hs = (size_t)h[0] + 2;
        if (p + hs > len)
            return -1;
        uint8_t sum = 0;
        for (size_t i = 2; i < hs; i++)
            sum = (uint8_t)(sum + h[i]);
        if (sum != h[1])
            return -1;
        int nl = h[21];
        if (22 + nl + 2 > (int)hs)
            return -1;
        int n = nl < 255 ? nl : 255;
        memcpy(m->name, h + 22, (size_t)n);
        m->name[n] = 0;
        m->crc = le16(h + 22 + nl);
        data = p + hs;
        if (level == 1) {                       /* extended headers follow */
            size_t next = le16(h + hs - 2), q = data;
            while (next) {
                if (q + next > len)
                    return -1;
                ext_name(m, dir, sizeof(dir), buf + q, (int)next - 2);
                packed -= (uint32_t)next;       /* (counted in "packed") */
                q += next;
                next = le16(buf + q - 2);
            }
            data = q;
        }
    } else if (level == 2) {
        size_t hs = le16(h);
        if (hs < 26 || p + hs > len)
            return -1;
        m->crc = le16(h + 21);
        size_t next = le16(h + 24), q = p + 26;
        while (next && q + next <= p + hs) {
            ext_name(m, dir, sizeof(dir), buf + q, (int)next - 2);
            q += next;
            next = le16(buf + q - 2);
        }
        data = p + hs;
    } else
        return -1;

    for (char *c = m->name; *c; c++)            /* DOS paths */
        if (*c == '\\' || (unsigned char)*c == 0xFF)
            *c = '/';
    if (dir[0]) {
        char full[512];
        snprintf(full, sizeof(full), "%s%s", dir, m->name);
        memcpy(m->name, full, sizeof(m->name));
    }
    if (data + packed > len)
        return -1;
    m->packed = packed;
    m->data = buf + data;
    return (long)(data + packed);
}

int lha_list(const uint8_t *buf, size_t len,
             int (*fn)(void *ctx, const lha_member *m), void *ctx)
{
    /* the first header (after a self-extractor, if any) */
    size_t start = (size_t)-1;
    for (size_t i = 0; i + 22 <= len; i++) {
        if (!is_method(buf + i + 2) || buf[i + 20] > 2)
            continue;
        lha_member m;
        if (parse(buf, len, i, &m) > 0) {
            start = i;
            break;
        }
    }
    if (start == (size_t)-1)
        return -1;
    int count = 0;
    size_t p = start;
    for (;;) {
        lha_member m;
        long next = parse(buf, len, p, &m);
        if (next == 0)
            break;
        if (next < 0)
            return -1;
        count++;
        if (fn && fn(ctx, &m))
            break;
        p = (size_t)next;
    }
    return count;
}

/* ---------------------------------------------------------- the decoder */

#define NC 510          /* literals (256) + lengths (3..256) */
#define NT 19           /* the code-length table's symbols */
#define TBIT 5
#define CBIT 9

typedef struct {
    uint8_t len[NC];
    uint16_t sym[1 << 16];      /* by the next 16 bits */
    uint8_t bits[1 << 16];      /* the code's length there */
} table;

typedef struct {
    const uint8_t *p, *end;
    uint32_t buf;               /* bits, MSB first */
    int n;                      /* valid bits in buf */
    int over;                   /* zero bits added past the end (look-ahead) */
} bits;

static void need(bits *b, int k)
{
    while (b->n < k) {
        uint32_t byte = 0;
        if (b->p < b->end)
            byte = *b->p++;
        else
            b->over += 8;
        b->buf |= byte << (24 - b->n);
        b->n += 8;
    }
}
static uint32_t peek(bits *b, int k)
{
    need(b, k);
    return b->buf >> (32 - k);
}
static void skip(bits *b, int k)
{
    if (k == 0)
        return;
    need(b, k);
    b->buf <<= k;
    b->n -= k;
}
static uint32_t get(bits *b, int k)
{
    if (k == 0)
        return 0;
    uint32_t v = peek(b, k);
    skip(b, k);
    return v;
}

/* Canonical codes from lengths: shorter codes first, by symbol within a
 * length. A table with every length 0 is the single-symbol case (filled
 * in by the caller). Returns -1 if the lengths are inconsistent. */
static int make_table(table *t, int n)
{
    int count[17] = { 0 };
    for (int i = 0; i < n; i++)
        if (t->len[i] > 16)
            return -1;
        else
            count[t->len[i]]++;
    count[0] = 0;
    uint32_t code = 0, next[17];
    for (int l = 1; l <= 16; l++) {
        next[l] = code;
        code = (code + (uint32_t)count[l]) << 1;
    }
    if (code != (1u << 17))     /* not a complete code (as ar002 rejects: the
                                 * single-symbol case comes as n == 0) */
        return -1;
    for (int s = 0; s < n; s++) {
        int l = t->len[s];
        if (!l)
            continue;
        uint32_t c = next[l]++, lo = c << (16 - l), hi = (c + 1) << (16 - l);
        for (uint32_t i = lo; i < hi; i++) {
            t->sym[i] = (uint16_t)s;
            t->bits[i] = (uint8_t)l;
        }
    }
    return 0;
}

static void single(table *t, int n, int sym)
{
    memset(t->len, 0, (size_t)n);
    for (int i = 0; i < (1 << 16); i++) {
        t->sym[i] = (uint16_t)sym;
        t->bits[i] = 0;
    }
}

static int decode(bits *b, const table *t)
{
    uint32_t v = peek(b, 16);
    skip(b, t->bits[v]);
    return t->sym[v];
}

/* The code-length table (and the distance table): nn symbols, nbit bits
 * of count; `special` is the index after which a 2-bit run of zeros may
 * follow (3 for the code-length table, -1 for none). */
static int read_pt_len(bits *b, table *t, int nn, int nbit, int special)
{
    int n = (int)get(b, nbit);
    if (n == 0) {
        single(t, nn, (int)get(b, nbit));
        return 0;
    }
    if (n > nn)
        return -1;
    memset(t->len, 0, (size_t)nn);
    int i = 0;
    while (i < n) {
        int c = (int)peek(b, 3);
        if (c == 7) {
            skip(b, 3);
            while (get(b, 1))
                if (++c > 16)
                    return -1;
        } else
            skip(b, 3);
        t->len[i++] = (uint8_t)c;
        if (i == special) {
            int z = (int)get(b, 2);
            while (z-- > 0 && i < nn)
                t->len[i++] = 0;
        }
    }
    return make_table(t, nn);
}

static int read_c_len(bits *b, table *c, const table *pt)
{
    int n = (int)get(b, CBIT);
    if (n == 0) {
        single(c, NC, (int)get(b, CBIT));
        return 0;
    }
    if (n > NC)
        return -1;
    memset(c->len, 0, NC);
    int i = 0;
    while (i < n) {
        int k = decode(b, pt);
        if (k <= 2) {
            int run = k == 0 ? 1 : k == 1 ? (int)get(b, 4) + 3 : (int)get(b, CBIT) + 20;
            while (run-- > 0 && i < NC)
                c->len[i++] = 0;
        } else
            c->len[i++] = (uint8_t)(k - 2);
    }
    return make_table(c, NC);
}

static int unpack_lzh(const lha_member *m, uint8_t *out, int dicbit)
{
    int np = dicbit + 1, pbit = dicbit <= 13 ? 4 : 5;
    table *tc = malloc(sizeof(table)), *tpt = malloc(sizeof(table)),
          *tp = malloc(sizeof(table));
    int ok = tc && tpt && tp;
    bits b = { m->data, m->data + m->packed, 0, 0, 0 };
    uint32_t pos = 0, blocksize = 0;
    while (ok && pos < m->size) {
        if (blocksize == 0) {
            blocksize = get(&b, 16);
            if (read_pt_len(&b, tpt, NT, TBIT, 3) < 0 ||
                read_c_len(&b, tc, tpt) < 0 ||
                read_pt_len(&b, tp, np, pbit, -1) < 0) {
                ok = 0;
                break;
            }
        }
        blocksize--;
        int c = decode(&b, tc);
        if (c < 256) {
            out[pos++] = (uint8_t)c;
            continue;
        }
        uint32_t len = (uint32_t)(c - 256 + 3);
        int p = decode(&b, tp);
        uint32_t dist = p == 0 ? 0 : (1u << (p - 1)) + get(&b, p - 1);
        if (dist + 1 > pos) {           /* before the start of the file */
            ok = 0;
            break;
        }
        uint32_t from = pos - dist - 1;
        if (len > m->size - pos)
            len = m->size - pos;
        for (uint32_t i = 0; i < len; i++)      /* (may overlap: bytewise) */
            out[pos + i] = out[from + i];
        pos += len;
        if (b.over > b.n)       /* consumed bits past the packed data */
            ok = 0;
    }
    free(tc);
    free(tpt);
    free(tp);
    return ok && b.over <= b.n ? 0 : -1;
}

int lha_extract(const lha_member *m, uint8_t *out)
{
    int r;
    if (memcmp(m->method, "-lh0-", 5) == 0 || memcmp(m->method, "-lz4-", 5) == 0) {
        if (m->packed != m->size)
            return -1;
        memcpy(out, m->data, m->size);
        r = 0;
    } else if (memcmp(m->method, "-lh5-", 5) == 0)
        r = unpack_lzh(m, out, 13);
    else if (memcmp(m->method, "-lh6-", 5) == 0)
        r = unpack_lzh(m, out, 15);
    else if (memcmp(m->method, "-lh7-", 5) == 0)
        r = unpack_lzh(m, out, 16);
    else
        return -1;
    if (r < 0)
        return -1;
    return lha_crc16(0, out, m->size) == m->crc ? 0 : -1;
}
