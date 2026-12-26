/*
 *  DV at 50 and 100 Mb/s: DVCPRO50 (SMPTE ST 314) and DVCPRO HD, or DV100
 *  (SMPTE ST 370), which libdv does not read. C library only.
 */
#ifndef DVCPRO_H
#define DVCPRO_H

#include <stddef.h>

typedef struct
{
	unsigned int width, height;       /* as stored: 1080 lines have 1280 or 1440 columns */
	unsigned int sar_num, sar_den;    /* the shape of a pixel */
	unsigned int fps_num, fps_den;
	unsigned int frame_size;          /* in bytes */
	int interlaced;
} DvcproInfo;

typedef struct Dvcpro Dvcpro;

/* Reads the format of a frame, from its first 480 bytes at least; 0 if it is
 * none of these. */
int dvcpro_info(const unsigned char *frame, size_t size, DvcproInfo *info);

Dvcpro *dvcpro_open(void);
void dvcpro_close(Dvcpro *d);

/* Decodes a whole frame. 0 on success; what cannot be read stays grey or
 * coarse. -1: not such a frame; -2: out of memory. */
int dvcpro_decode(Dvcpro *d, const unsigned char *frame, size_t size);

/* The picture, 4:2:2, 8 bits: plane 0 is the luminance, 1 Cb, 2 Cr, of width or
 * width / 2 columns, without padding. */
const unsigned char *dvcpro_plane(const Dvcpro *d, int plane);

#endif
