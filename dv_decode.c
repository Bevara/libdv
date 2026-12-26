/*
 * DV decoding over libdv (LGPL-2.1-or-later).
 *
 * libdv reads the bitstream, the transform blocks and the sound. The picture is
 * assembled here: libdv's own renderers write RGB or packed 4:2:2, and the
 * player encodes planar 4:2:0.
 */
#include "dv_decode.h"
#include "dvcpro.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <libdv/dv.h>

/* in libdv, outside of its public header */
extern int dv_parse_video_segment(dv_videosegment_t *seg, unsigned int quality);
extern void dv_decode_video_segment(dv_decoder_t *dv, dv_videosegment_t *seg, unsigned int quality);
extern void dv_place_video_segment(dv_decoder_t *dv, dv_videosegment_t *seg);
extern void _dv_bitstream_new_buffer(bitstream_t *bs, uint8_t *buf, uint32_t len);

#define DIF_BLOCK 80
#define DIF_SEQUENCE (150 * DIF_BLOCK)

struct dv_dec
{
	dv_decoder_t *dv;
	bitstream_t bs;
	dv_videosegment_t seg;
	int16_t chan[4][DV_AUDIO_MAX_SAMPLES + 64];
};

int dv_is_frame_start(const unsigned char *d, unsigned int *size)
{
	/* header section, DIF sequence 0, block 0; the next byte holds the DSF
	 * bit (625/50) and a zero, then reserved ones */
	if ((d[0] & 0xE0) != 0x00 || (d[1] & 0xF0) != 0x00 || d[2] != 0x00 || (d[3] & 0x7F) != 0x3F)
		return 0;
	if (size)
	{
		DvcproInfo pro;
		*size = (d[3] & 0x80) ? DV_FRAME_SIZE_625 : DV_FRAME_SIZE_525;
		/* 50 and 100 Mb/s frames hold two or four parts of this size, which
		 * start alike but for their number */
		if (dvcpro_info(d, DV_START_SIZE, &pro))
		{
			if (d[1] & 0x08)
				return 0;
			*size = pro.frame_size;
		}
	}
	return 1;
}

/* the VAUX source control pack (0x61), which gives the display format */
static const unsigned char *vaux_source_control(const unsigned char *frame, unsigned int sequences)
{
	unsigned int s, b, p;
	for (s = 0; s < sequences; s++)
	{
		for (b = 3; b < 6; b++)
		{
			const unsigned char *block = frame + s * DIF_SEQUENCE + b * DIF_BLOCK;
			if ((block[0] & 0xE0) != 0x40)
				continue;
			for (p = 0; p < 15; p++)
			{
				if (block[3 + 5 * p] == 0x61)
					return block + 3 + 5 * p;
			}
		}
	}
	return NULL;
}

int dv_read_info(const unsigned char *frame, size_t size, dv_frame_info *info)
{
	static const unsigned int rates[3] = {48000, 44100, 32000};
	const unsigned char *pack;
	unsigned int frame_size, display;
	DvcproInfo pro;

	memset(info, 0, sizeof(*info));
	if (size < DV_START_SIZE || !dv_is_frame_start(frame, NULL))
		return 0;
	info->is_625 = frame[3] >> 7;
	frame_size = info->is_625 ? DV_FRAME_SIZE_625 : DV_FRAME_SIZE_525;
	if (size < frame_size)
		return 0;
	if (size >= 2 * (size_t) frame_size)
	{
		if (!dvcpro_info(frame, size, &pro) || size < pro.frame_size)
			return 0;
		info->pro = 1;
		info->frame_size = pro.frame_size;
		info->width = pro.width;
		info->height = pro.height;
		info->fps_num = pro.fps_num;
		info->fps_den = pro.fps_den;
		info->sar_num = pro.sar_num;
		info->sar_den = pro.sar_den;
		info->interlaced = pro.interlaced;
		/* in 720 lines the sound goes over several frames in another way */
		if (info->height == 720)
			return 1;
		goto sound;
	}
	info->frame_size = frame_size;
	info->interlaced = 1;
	info->width = 720;
	info->height = info->is_625 ? 576 : 480;
	info->fps_num = info->is_625 ? 25 : 30000;
	info->fps_den = info->is_625 ? 1 : 1001;

	pack = vaux_source_control(frame, info->is_625 ? 12 : 10);
	if (pack)
	{
		/* 2: 16:9. 7: 16:9 too in IEC 61834, reserved in SMPTE 314M */
		display = pack[2] & 0x07;
		info->wide = (display == 2) || ((display == 7) && !(frame[4] & 0x07));
	}
	if (info->is_625)
	{
		info->sar_num = info->wide ? 64 : 16;
		info->sar_den = info->wide ? 45 : 15;
	}
	else
	{
		info->sar_num = info->wide ? 32 : 8;
		info->sar_den = info->wide ? 27 : 9;
	}

sound:
	/* the AAUX source pack (0x50), in the fourth audio block of sequence 0 */
	pack = frame + (6 + 3 * 16) * DIF_BLOCK + 3;
	if (pack[0] == 0x50)
	{
		unsigned int smp = (pack[4] >> 3) & 0x07, qu = pack[4] & 0x07;
		if (smp < 3 && qu < 2)
			info->sample_rate = rates[smp];
	}
	return 1;
}

dv_dec *dv_dec_open(void)
{
	dv_dec *dec = (dv_dec *) calloc(1, sizeof(dv_dec));
	if (!dec)
		return NULL;
	dec->dv = dv_decoder_new(FALSE, FALSE, FALSE);
	if (!dec->dv)
	{
		free(dec);
		return NULL;
	}
	dec->dv->quality = DV_QUALITY_BEST;
	/* libdv mixes the two stereo pairs of a 32 kHz 12-bit recording; keep the
	 * first, the sound of the camera: the second is the one dubbed later, and
	 * is silent on most tapes */
	dec->dv->audio->arg_mixing_level = 16;
	dv_set_error_log(dec->dv, NULL);
	return dec;
}

void dv_dec_close(dv_dec *dec)
{
	if (!dec)
		return;
	dv_decoder_free(dec->dv);
	free(dec);
}

static inline unsigned char pixel(int v)
{
	v += 128;
	return (unsigned char) (v < 0 ? 0 : v > 255 ? 255 : v);
}

static void put_block(unsigned char *dst, unsigned int stride, const dv_coeff_t *c)
{
	int x, y;
	for (y = 0; y < 8; y++, dst += stride, c += 8)
	{
		for (x = 0; x < 8; x++)
			dst[x] = pixel(c[x]);
	}
}

/* One column of 4:1:1 chroma to 4:2:0: each sample covers four pixels of one
 * line, and must cover two pixels of two lines. The two lines are taken in the
 * same field, as 625/50 DV does: lines 0 and 2 make the first, 1 and 3 the
 * second. The lines of a block pair that way because its height is 8. */
static void put_chroma_411(unsigned char *dst, unsigned int stride, const dv_coeff_t *c, int columns)
{
	static const int lines[4][2] = {{0, 2}, {1, 3}, {4, 6}, {5, 7}};
	int x, y;
	for (y = 0; y < 4; y++, dst += stride)
	{
		const dv_coeff_t *a = c + 8 * lines[y][0];
		const dv_coeff_t *b = c + 8 * lines[y][1];
		for (x = 0; x < columns; x++)
		{
			int v = a[x] + b[x];
			dst[2 * x] = dst[2 * x + 1] = pixel((v + (v >= 0)) >> 1);
		}
	}
}

static void put_macroblock(dv_dec *dec, const dv_macroblock_t *mb, const dv_frame_info *info, unsigned char *yuv)
{
	unsigned int w = info->width, h = info->height, cw = w / 2;
	unsigned char *y = yuv + mb->y * w + mb->x;
	unsigned char *c[2];
	int i;

	/* the fifth block is Cr, the sixth Cb */
	c[0] = yuv + w * h + cw * h / 2 + (mb->y / 2) * cw + mb->x / 2;
	c[1] = yuv + w * h + (mb->y / 2) * cw + mb->x / 2;

	if (dec->dv->sampling == e_dv_sample_420)
	{
		put_block(y, w, mb->b[0].coeffs);
		put_block(y + 8, w, mb->b[1].coeffs);
		put_block(y + 8 * w, w, mb->b[2].coeffs);
		put_block(y + 8 * w + 8, w, mb->b[3].coeffs);
		for (i = 0; i < 2; i++)
			put_block(c[i], cw, mb->b[4 + i].coeffs);
	}
	else if (mb->x >= 704)
	{
		/* the last 16 columns: the four luma blocks make a square, and each
		 * half of the chroma blocks goes with one row of them */
		put_block(y, w, mb->b[0].coeffs);
		put_block(y + 8, w, mb->b[1].coeffs);
		put_block(y + 8 * w, w, mb->b[2].coeffs);
		put_block(y + 8 * w + 8, w, mb->b[3].coeffs);
		for (i = 0; i < 2; i++)
		{
			put_chroma_411(c[i], cw, mb->b[4 + i].coeffs, 4);
			put_chroma_411(c[i] + 4 * cw, cw, mb->b[4 + i].coeffs + 4, 4);
		}
	}
	else
	{
		for (i = 0; i < 4; i++)
			put_block(y + 8 * i, w, mb->b[i].coeffs);
		for (i = 0; i < 2; i++)
			put_chroma_411(c[i], cw, mb->b[4 + i].coeffs, 8);
	}
}

int dv_dec_video(dv_dec *dec, const unsigned char *frame, size_t size, const dv_frame_info *info, unsigned char *yuv)
{
	int s, v, m;
	const unsigned char *block = frame;

	if (info->pro || size < info->frame_size || dv_parse_header(dec->dv, frame) < 0)
		return 0;
	if (dec->dv->frame_size != info->frame_size)
		return 0;

	dec->seg.bs = &dec->bs;
	dec->seg.isPAL = info->is_625;
	for (s = 0; s < dec->dv->num_dif_seqs; s++)
	{
		block += 6 * DIF_BLOCK;
		for (v = 0; v < 27; v++)
		{
			/* an audio block comes before every third video segment */
			if (!(v % 3))
				block += DIF_BLOCK;
			memset(&dec->bs, 0, sizeof(dec->bs));
			_dv_bitstream_new_buffer(&dec->bs, (uint8_t *) block, 5 * DIF_BLOCK);
			dec->seg.i = s;
			dec->seg.k = v;
			dv_parse_video_segment(&dec->seg, dec->dv->quality);
			dv_decode_video_segment(dec->dv, &dec->seg, dec->dv->quality);
			dv_place_video_segment(dec->dv, &dec->seg);
			for (m = 0; m < 5; m++)
				put_macroblock(dec, &dec->seg.mb[m], info, yuv);
			block += 5 * DIF_BLOCK;
		}
	}
	return 1;
}

unsigned int dv_dec_audio(dv_dec *dec, const unsigned char *frame, size_t size, short *pcm)
{
	int16_t *out[4] = {dec->chan[0], dec->chan[1], dec->chan[2], dec->chan[3]};
	unsigned int i, count;
	dv_frame_info info;

	if (!dv_read_info(frame, size, &info) || !info.sample_rate)
		return 0;
	if (dv_parse_header(dec->dv, frame) < 0)
		return 0;
	if (!dv_decode_full_audio(dec->dv, frame, out))
		return 0;
	if (dec->dv->audio->samples_this_frame <= 0)
		return 0;
	count = (unsigned int) dec->dv->audio->samples_this_frame;
	if (count > DV_MAX_SAMPLES)
		count = DV_MAX_SAMPLES;
	for (i = 0; i < count; i++)
	{
		pcm[2 * i] = dec->chan[0][i];
		pcm[2 * i + 1] = dec->chan[1][i];
	}
	return count;
}
