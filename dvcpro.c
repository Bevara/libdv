/*
 *  DV at 50 and 100 Mb/s: DVCPRO50 (SMPTE ST 314) and DVCPRO HD (SMPTE ST 370).
 *
 *  After the DV decoder of FFmpeg (libavcodec/dvdec.c, dv.c, simple_idct.c):
 *  Copyright (c) 2002 Fabrice Bellard, Copyright (c) 2004 Roman Shaposhnik,
 *  Copyright (c) 2001 Michael Niedermayer, LGPL-2.1-or-later.
 *
 *  A frame is made of DIF sequences of 150 blocks of 80 bytes, in one, two or
 *  four channels. Five blocks make a video segment, which holds five
 *  macroblocks, taken far from each other in the picture. Each block of
 *  coefficients has its own few bytes; what does not fit goes to the room left
 *  by the others of its macroblock, then by those of the segment.
 */
#include "dvcpro.h"
#include "dvcpro_tables.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

#define DIF 80
#define MAX_BLOCKS 8                  /* of a macroblock */
#define MAX_WIDTH 1440
#define MAX_HEIGHT 1080

typedef struct
{
	u8 dsf, type;                     /* 625/50 or 525/60; what the frame says it is */
	u8 channels, sequences;
	u8 blocks;                        /* of a macroblock */
	u16 width, height;
	u16 fps_num, fps_den;
	u8 sar[2][2];                     /* 4:3, 16:9 */
} Format;

static const Format formats[] = {
	{0, 0x04, 2, 10, 6, 720, 480, 30000, 1001, {{8, 9}, {32, 27}}},
	{1, 0x04, 2, 12, 6, 720, 576, 25, 1, {{16, 15}, {64, 45}}},
	{0, 0x14, 4, 10, 8, 1280, 1080, 30000, 1001, {{3, 2}, {3, 2}}},
	{1, 0x14, 4, 12, 8, 1440, 1080, 25, 1, {{4, 3}, {4, 3}}},
	{0, 0x18, 2, 10, 8, 960, 720, 60000, 1001, {{4, 3}, {4, 3}}},
	{1, 0x18, 2, 12, 8, 960, 720, 50, 1, {{4, 3}, {4, 3}}},
};

typedef struct { int16_t level; u8 run, length; } Code;

typedef struct
{
	const u32 *factor;
	const u8 *scan;
	int pos;                          /* of the last coefficient read; 64 or more once done */
	u32 rest;                         /* the start of a code cut by the end of its room */
	int nrest;
	int halves;                       /* the two fields apart in the block */
} Block;

typedef struct { const u8 *p; int at, end; } Reader;    /* in bits; p goes on 4 bytes */
typedef struct { u8 *p; int at; } Writer;

struct Dvcpro
{
	const Format *f;
	Code codes[65536];                /* by the next 16 bits */
	u32 factor[2 * 4 * 16 * 64];
	u8 zigzag[64];
	u8 *plane[3];
	u8 *memory;
};

/* ------------------------------------------------------------------------- */

static const Format *format_of(const u8 *d, size_t size)
{
	size_t i;
	int type;
	if (size < 6 * DIF || (d[0] & 0xE0) || (d[1] & 0xF0) || d[2] || (d[3] & 0x7F) != 0x3F)
		return NULL;
	type = d[5 * DIF + 48 + 3] & 0x1F;
	for (i = 0; i < sizeof(formats) / sizeof(*formats); i++)
		if (formats[i].dsf == d[3] >> 7 && formats[i].type == type)
			return &formats[i];
	return NULL;
}

int dvcpro_info(const u8 *d, size_t size, DvcproInfo *info)
{
	const Format *f = format_of(d, size);
	const u8 *v = d + 5 * DIF + 48 + 5;    /* what the picture is */
	int wide = 0;
	if (!f)
		return 0;
	if (*v == 0x61)
		wide = (v[2] & 7) == 2 || (!(d[4] & 7) && (v[2] & 7) == 7);
	info->width = f->width;
	info->height = f->height;
	info->sar_num = f->sar[wide][0];
	info->sar_den = f->sar[wide][1];
	info->fps_num = f->fps_num;
	info->fps_den = f->fps_den;
	info->frame_size = (u32)f->channels * f->sequences * 150 * DIF;
	info->interlaced = f->height != 720 && !(f->height < 720 && *v == 0x61 && !(v[3] & 0x10));
	return 1;
}

static void put_codes(Dvcpro *d)
{
	u32 at = 0, i, k;
	for (i = 0; i < sizeof(codes) / sizeof(*codes) + 64 + 256; i++)
	{
		size_t n = sizeof(codes) / sizeof(*codes);
		int len = i < n ? codes[i][0] : i < n + 64 ? 13 : 15;
		int run = i < n ? codes[i][1] : i < n + 64 ? (int)(i - n) : 0;
		int level = i < n ? codes[i][2] : i < n + 64 ? 0 : (int)(i - n - 64);
		int s;
		/* a bit of sign follows a level */
		for (s = 0; s < (level ? 2 : 1); s++)
		{
			Code c = {(int16_t)(s ? -level : level), (u8)(run + 1), (u8)(len + (level != 0))};
			for (k = 0; k < 1u << (16 - c.length) && at < 65536; k++)
				d->codes[at++] = c;
		}
	}
}

static void put_factors(Dvcpro *d)
{
	static const u8 quant_100[16] = {1, 1, 2, 3, 4, 5, 6, 7, 8, 16, 18, 20, 22, 24, 28, 52};
	static const u8 areas[4] = {6, 21, 43, 64};
	u32 *f = d->factor, c, q, i, t;
	if (d->f->blocks == 8)
	{
		for (t = 0; t < 2; t++)
		{
			const unsigned short *w = d->f->height == 720 ? (t ? weight_720_c : weight_720_y) : (t ? weight_1080_c : weight_1080_y);
			for (c = 0; c < 4; c++)
				for (q = 0; q < 16; q++)
					for (i = 0; i < 64; i++)
						*f++ = ((u32)quant_100[q] << (c + 9)) * w[i];
		}
		return;
	}
	/* blocks of a whole square, then those with their fields apart; both again,
	 * twice as coarse, for the last class of blocks */
	for (t = 0; t < 4; t++)
		for (q = 0; q < 22; q++)
			for (i = c = 0; c < 4; c++)
				for (; i < areas[c]; i++)
					*f++ = (u32)(t & 1 ? weight_248 : weight_88)[i] << (quant_shifts[q][c] + 1 + (t >> 1));
}

Dvcpro *dvcpro_open(void)
{
	Dvcpro *d = calloc(1, sizeof(*d));
	int s, i, n = 0;
	if (!d)
		return NULL;
	put_codes(d);
	for (s = 0; s < 15; s++)
		for (i = 0; i <= s; i++)
		{
			int down = s & 1 ? i : s - i, across = s - down;
			if (down < 8 && across < 8)
				d->zigzag[n++] = (u8)(8 * down + across);
		}
	return d;
}

void dvcpro_close(Dvcpro *d)
{
	if (!d)
		return;
	free(d->memory);
	free(d);
}

const u8 *dvcpro_plane(const Dvcpro *d, int plane) { return d->plane[plane]; }

/* ------------------------------------------------------------------ places */

/* Where the macroblock goes, in blocks of 8 pixels. */
static void place(const Format *f, int half, int chan, int seq, int slot, int m, int *bx, int *by)
{
	static const u8 off[5] = {2, 6, 8, 0, 4}, col_hd[5] = {36, 18, 54, 0, 72}, col_720[5] = {24, 12, 36, 0, 48}, col_sd[5] = {18, 9, 27, 0, 36};
	static const u8 start[10] = {0, 4, 9, 13, 18, 22, 27, 31, 36, 40}, serpent[6] = {0, 1, 2, 2, 1, 0};
	int blk, i, k, x, y;
	switch (f->width)
	{
	case 1440:
		if (!chan && seq == 11)
		{
			/* the last 8 lines, under the others */
			x = m * 27 + slot;
			y = 0;
			if (x >= 90)
			{
				x = (x - 90) * 2;
				y = 67;
			}
			break;
		}
		blk = (chan * 11 + seq) * 27 + slot;
		i = (4 * chan + blk + off[m]) % 11;
		k = blk / 11 % 27;
		x = col_hd[m] + (chan & 1) * 9 + k % 9;
		y = (i * 3 + k / 9) * 2 + (chan >> 1) + 1;
		break;
	case 1280:
		blk = (chan * 10 + seq) * 27 + slot;
		i = (4 * chan + seq / 5 + 2 * blk + off[m]) % 10;
		k = blk / 5 % 27;
		x = col_hd[m] + (chan & 1) * 9 + k % 9;
		y = (i * 3 + k / 9) * 2 + (chan >> 1) + 4;
		if (x >= 80)
		{
			x = remap[y][0] + ((x - 80) << (y > 59));
			y = remap[y][1];
		}
		break;
	case 960:
		blk = (chan * 10 + seq) * 27 + slot;
		i = (4 * chan + seq / 5 + 2 * blk + off[m]) % 10;
		k = blk / 5 % 27 + (i & 1) * 3;
		x = col_720[m] + k % 6 + 6 * (chan & 1);
		y = start[i] + k / 6 + 45 * (chan >> 1);
		/* the second half of the lists is half a picture lower */
		*bx = 2 * x;
		*by = half ? 2 * y - (2 * y > 17 ? 18 : -72) : 2 * y;
		return;
	default:
		*bx = 2 * (col_sd[m] + slot / 3);
		*by = serpent[slot % 6] + (((seq + off[m]) % f->sequences * 2) + chan) * 3;
		return;
	}
	*bx = 2 * x;
	*by = 2 * y;
}

/* ------------------------------------------------------------ coefficients */

static u32 next_16(const Reader *r)
{
	const u8 *p = r->p + (r->at >> 3);
	return ((u32)p[0] << 16 | (u32)p[1] << 8 | p[2]) >> (8 - (r->at & 7)) & 0xFFFF;
}

static void copy_rest(Writer *w, Reader *r)
{
	while (r->at < r->end)
	{
		int n = r->end - r->at < 8 ? r->end - r->at : 8;
		u32 v = next_16(r) >> 8 & (0xFF00 >> n) & 0xFF;
		w->p[w->at >> 3] |= (u8)(v >> (w->at & 7));
		w->p[(w->at >> 3) + 1] |= (u8)(v << (8 - (w->at & 7)));
		w->at += n;
		r->at += n;
	}
}

static void read_block(const Dvcpro *d, Reader *r, Block *b, int16_t *out)
{
	int had = b->nrest;
	u32 rest = b->rest;
	b->nrest = 0;
	for (;;)
	{
		u32 v = rest | next_16(r) >> had;
		const Code *c = &d->codes[v];
		int left = had + r->end - r->at;
		if (c->length > left)
		{
			b->nrest = left;
			b->rest = v & ~(0xFFFFu >> left);
			r->at = r->end;
			return;
		}
		r->at += c->length - had;
		rest = 0;
		had = 0;
		b->pos += c->run;
		if (b->pos >= 64)
			return;
		out[b->scan[b->pos]] = (int16_t)(((u32)c->level * b->factor[b->pos] + (1 << 13)) >> 14);
	}
}

/* --------------------------------------------------------------- transform */

static u8 clip(int v) { return (u8)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void transform_row(int16_t *r)
{
	u32 a0, a1, a2, a3, b0, b1, b2, b3;
	int i;
	if (!(r[1] | r[2] | r[3] | r[4] | r[5] | r[6] | r[7]))
	{
		for (i = 7; i >= 0; i--)
			r[i] = (int16_t)(r[0] * 8);
		return;
	}
	a0 = 16383u * (u32)r[0] + (1 << 10);
	a1 = a0 + 8867u * (u32)r[2] - 16383u * (u32)r[4] - 21407u * (u32)r[6];
	a2 = a0 - 8867u * (u32)r[2] - 16383u * (u32)r[4] + 21407u * (u32)r[6];
	a3 = a0 - 21407u * (u32)r[2] + 16383u * (u32)r[4] - 8867u * (u32)r[6];
	a0 += 21407u * (u32)r[2] + 16383u * (u32)r[4] + 8867u * (u32)r[6];
	b0 = 22725u * (u32)r[1] + 19266u * (u32)r[3] + 12873u * (u32)r[5] + 4520u * (u32)r[7];
	b1 = 19266u * (u32)r[1] - 4520u * (u32)r[3] - 22725u * (u32)r[5] - 12873u * (u32)r[7];
	b2 = 12873u * (u32)r[1] - 22725u * (u32)r[3] + 4520u * (u32)r[5] + 19266u * (u32)r[7];
	b3 = 4520u * (u32)r[1] - 12873u * (u32)r[3] + 19266u * (u32)r[5] - 22725u * (u32)r[7];
	r[0] = (int16_t)((int)(a0 + b0) >> 11);
	r[7] = (int16_t)((int)(a0 - b0) >> 11);
	r[1] = (int16_t)((int)(a1 + b1) >> 11);
	r[6] = (int16_t)((int)(a1 - b1) >> 11);
	r[2] = (int16_t)((int)(a2 + b2) >> 11);
	r[5] = (int16_t)((int)(a2 - b2) >> 11);
	r[3] = (int16_t)((int)(a3 + b3) >> 11);
	r[4] = (int16_t)((int)(a3 - b3) >> 11);
}

/* Eight rows of eight pixels, line is the distance from one to the next. */
static void put_square(u8 *out, size_t line, int16_t *b)
{
	int i;
	for (i = 0; i < 8; i++)
		transform_row(b + 8 * i);
	for (i = 0; i < 8; i++, b++, out++)
	{
		u32 a0 = 16383u * (u32)(b[0] + 32), a1, a2, a3, b0, b1, b2, b3;
		a1 = a0 + 8867u * (u32)b[16] - 16383u * (u32)b[32] - 21407u * (u32)b[48];
		a2 = a0 - 8867u * (u32)b[16] - 16383u * (u32)b[32] + 21407u * (u32)b[48];
		a3 = a0 - 21407u * (u32)b[16] + 16383u * (u32)b[32] - 8867u * (u32)b[48];
		a0 += 21407u * (u32)b[16] + 16383u * (u32)b[32] + 8867u * (u32)b[48];
		b0 = 22725u * (u32)b[8] + 19266u * (u32)b[24] + 12873u * (u32)b[40] + 4520u * (u32)b[56];
		b1 = 19266u * (u32)b[8] - 4520u * (u32)b[24] - 22725u * (u32)b[40] - 12873u * (u32)b[56];
		b2 = 12873u * (u32)b[8] - 22725u * (u32)b[24] + 4520u * (u32)b[40] + 19266u * (u32)b[56];
		b3 = 4520u * (u32)b[8] - 12873u * (u32)b[24] + 19266u * (u32)b[40] - 22725u * (u32)b[56];
		out[0] = clip((int)(a0 + b0) >> 20);
		out[line] = clip((int)(a1 + b1) >> 20);
		out[2 * line] = clip((int)(a2 + b2) >> 20);
		out[3 * line] = clip((int)(a3 + b3) >> 20);
		out[4 * line] = clip((int)(a3 - b3) >> 20);
		out[5 * line] = clip((int)(a2 - b2) >> 20);
		out[6 * line] = clip((int)(a1 - b1) >> 20);
		out[7 * line] = clip((int)(a0 - b0) >> 20);
	}
}

/* Two fields of four rows, coded as their sum and their difference. */
static void put_halves(u8 *out, size_t line, int16_t *b)
{
	int i, k;
	for (k = 0; k < 64; k += 16)
		for (i = k; i < k + 8; i++)
		{
			int s = b[i], t = b[i + 8];
			b[i] = (int16_t)(s + t);
			b[i + 8] = (int16_t)(s - t);
		}
	for (i = 0; i < 8; i++)
		transform_row(b + 8 * i);
	for (i = 0; i < 16; i++)
	{
		const int16_t *c = b + i;
		u8 *o = out + (i & 7) + (i >> 3) * line;
		int c0 = (c[0] + c[32]) * 2048 + 65536, c2 = (c[0] - c[32]) * 2048 + 65536;
		int c1 = c[16] * 2676 + c[48] * 1108, c3 = c[16] * 1108 - c[48] * 2676;
		o[0] = clip((c0 + c1) >> 17);
		o[2 * line] = clip((c2 + c3) >> 17);
		o[4 * line] = clip((c2 - c3) >> 17);
		o[6 * line] = clip((c0 - c1) >> 17);
	}
}

/* ----------------------------------------------------------------- segment */

/* A macroblock of 100 Mb/s: a plane has "across" blocks side by side, on two
 * rows - or on one, twice as wide, in the last 8 lines of 1080. */
static void put_plane_100(u8 *out, size_t line, int16_t *b, int across, int fields, int last)
{
	int i, y;
	for (i = 0; i < 2 * across; i++, b += 64)
	{
		int lower = i / across, column = i % across;
		if (last && fields)
		{
			/* each field has four lines, on twice the width */
			u8 square[64];
			put_square(square, 8, b);
			for (y = 0; y < 8; y++)
				memcpy(out + 8 * (column + (y >> 2) * across) + (2 * (y & 3) + lower) * line, square + 8 * y, 8);
		}
		else if (last)
			put_square(out + 8 * i, line, b);
		else if (fields)
			put_square(out + 8 * column + lower * line, 2 * line, b);
		else
			put_square(out + 8 * column + 8 * lower * line, line, b);
	}
}

static void put_macroblock(Dvcpro *d, const Block *b, int16_t *c, int bx, int by, int fields)
{
	const Format *f = d->f;
	size_t w = f->width;
	int last = by == 134, i;
	u8 *y, *u, *v;
	if (bx < 0 || by < 0 || (bx + (last ? 4 : 2)) * 8 > f->width || (by + (last || f->blocks == 6 ? 1 : 2)) * 8 > f->height)
		return;
	y = d->plane[0] + by * 8 * w + bx * 8;
	u = d->plane[1] + by * 4 * w + bx * 4;
	v = d->plane[2] + by * 4 * w + bx * 4;
	if (f->blocks == 8)
	{
		put_plane_100(y, w, c, 2, fields, last);
		put_plane_100(v, w / 2, c + 4 * 64, 1, fields, last);
		put_plane_100(u, w / 2, c + 6 * 64, 1, fields, last);
		return;
	}
	/* at 50 Mb/s, the second and the fourth blocks only lend their room */
	for (i = 0; i < 4; i++)
	{
		static const int which[4] = {0, 2, 4, 5};
		u8 *to[4] = {y, y + 8, v, u};
		(b[which[i]].halves ? put_halves : put_square)(to[i], i < 2 ? w : w / 2, c + which[i] * 64);
	}
}

static void decode_segment(Dvcpro *d, const u8 *data, const int place_of[5][2])
{
	static const u8 room_50[8] = {14, 14, 14, 14, 10, 10}, room_100[8] = {10, 10, 10, 10, 10, 10, 8, 8};
	static const u8 quant_offset[4] = {6, 3, 0, 1};
	const int n = d->f->blocks;
	const u8 *room = n == 8 ? room_100 : room_50;
	u8 in[5 * DIF + 4], shared[5 * DIF + 8], own[DIF + 8];
	int16_t coefs[5 * MAX_BLOCKS][64];
	Block blocks[5 * MAX_BLOCKS];
	int fields[5], bad_mb[5] = {0, 0, 0, 0, 0}, bad = 0, again, m, j;

	memcpy(in, data, 5 * DIF);
	memset(in + 5 * DIF, 0, 4);
	/* the recorder marks what it could not read from the tape */
	for (m = 0; m < 5; m++)
		if (in[m * DIF + 3] >> 4 == 0x0E || in[m * DIF + 3] >> 4 != in[3] >> 4)
			bad = 1;

	/* a second time, without what overflows, when the first went wrong */
	for (again = 0; again < 2; again++)
	{
		Writer ws = {shared, 0};
		Reader r;
		memset(coefs, 0, sizeof(coefs));
		memset(shared, 0, sizeof(shared));
		for (m = 0; m < 5; m++)
		{
			const u8 *p = in + m * DIF;
			int quant = p[3] & 15;
			Writer wo = {own, 0};
			Block *b = blocks + m * n;
			memset(own, 0, sizeof(own));
			p += 4;
			fields[m] = 0;
			for (j = 0; j < n; j++, p += room[j - 1])
			{
				int16_t *c = coefs[m * n + j];
				int dc = (int)((u32)p[0] << 1 | p[1] >> 7), mode = p[1] >> 6 & 1, kind = p[1] >> 4 & 3;
				if (n == 8)
				{
					b[j].halves = 0;
					b[j].scan = d->zigzag;
					b[j].factor = d->factor + ((j >= 4) * 64 + kind * 16 + quant) * 64;
					if (!j)
						fields[m] = mode;
				}
				else
				{
					b[j].halves = mode;
					b[j].scan = mode ? scan_248 : d->zigzag;
					b[j].factor = d->factor + ((kind == 3) * 44 + mode * 22 + quant + quant_offset[kind]) * 64;
				}
				c[0] = (int16_t)((dc >= 256 ? dc - 512 : dc) * 4 + 1024);
				b[j].pos = 0;
				b[j].nrest = 0;
				b[j].rest = 0;
				r.p = p;
				r.at = 12;
				r.end = room[j] * 8;
				read_block(d, &r, &b[j], c);
				if (b[j].pos >= 64)
				{
					copy_rest(&wo, &r);
					if (b[j].pos < 127)
						bad = bad_mb[m] = 1;
				}
			}
			if (bad_mb[m])
				continue;
			r.p = own;
			r.at = 0;
			r.end = wo.at;
			for (j = 0; j < n; j++)
				if (b[j].pos < 64 && r.at < r.end)
				{
					read_block(d, &r, &b[j], coefs[m * n + j]);
					if (b[j].pos < 64)
						break;
					if (b[j].pos < 127)
						bad = bad_mb[m] = 1;
				}
			if (j == n)
				copy_rest(&ws, &r);
		}
		r.p = shared;
		r.at = 0;
		r.end = ws.at;
		for (j = 0; j < 5 * n; j++)
		{
			if (blocks[j].pos < 64 && r.at < r.end && !bad)
				read_block(d, &r, &blocks[j], coefs[j]);
			if (blocks[j].pos >= 64 && blocks[j].pos < 127)
				bad = 1;
		}
		if (!bad)
			break;
	}
	for (m = 0; m < 5; m++)
		put_macroblock(d, blocks + m * n, coefs[m * n], place_of[m][0], place_of[m][1], fields[m]);
}

int dvcpro_decode(Dvcpro *d, const u8 *data, size_t size)
{
	const Format *f = format_of(data, size);
	int chan, seq, slot, m, half;
	const u8 *p = data;
	if (!f || size < (size_t)f->channels * f->sequences * 150 * DIF)
		return -1;
	if (!d->memory && !(d->memory = malloc(MAX_WIDTH * MAX_HEIGHT * 2)))
		return -2;
	if (d->f != f)
	{
		size_t n = (size_t)f->width * f->height;
		d->f = f;
		d->plane[0] = d->memory;
		d->plane[1] = d->memory + n;
		d->plane[2] = d->memory + n + n / 2;
		put_factors(d);
		memset(d->memory, 128, 2 * n);
	}
	half = f->height == 720 && !(data[1] & 0x0C);
	for (chan = 0; chan < f->channels; chan++)
		for (seq = 0; seq < f->sequences; seq++)
		{
			/* the header, the codes of time, what describes the picture */
			p += 6 * DIF;
			for (slot = 0; slot < 27; slot++, p += 5 * DIF)
			{
				int to[5][2];
				/* the sound comes before every third segment */
				if (!(slot % 3))
					p += DIF;
				/* at 50 Hz, the pictures leave some of the sequences empty */
				if (f->dsf && ((f->height == 1080 && chan && seq == 11) || (f->height == 720 && seq > 9)))
					continue;
				for (m = 0; m < 5; m++)
					place(f, half, chan, seq, slot, m, &to[m][0], &to[m][1]);
				decode_segment(d, p, (const int (*)[2])to);
			}
		}
	return 0;
}
