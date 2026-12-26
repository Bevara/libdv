/*
 * DV decoding for dec_dv.c and dmx_dv.c, over libdv.
 *
 * libdv's headers and GPAC's are kept in separate files: both define their own
 * basic types and macros.
 */
#ifndef _DV_DECODE_H_
#define _DV_DECODE_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 12 DIF sequences of 150 blocks of 80 bytes in 625/50, 10 in 525/60 */
#define DV_FRAME_SIZE_625 144000
#define DV_FRAME_SIZE_525 120000
#define DV_FRAME_SIZE_MAX DV_FRAME_SIZE_625

/* the most samples a frame carries, per channel (48 kHz, 625/50) */
#define DV_MAX_SAMPLES 1944

typedef struct
{
	int is_625;           /* 625/50 (PAL) or 525/60 (NTSC) */
	unsigned int width, height;
	unsigned int fps_num, fps_den;
	unsigned int frame_size;
	int wide;             /* 16:9 picture */
	unsigned int sar_num, sar_den;
	unsigned int sample_rate; /* 0 when the frame carries no sound */
	int interlaced;
	int pro;              /* 50 or 100 Mb/s: for dvcpro.h, not for libdv */
} dv_frame_info;

/* what of a frame is needed to know its size */
#define DV_START_SIZE 480

/* true if a DV frame starts at data, of which there are at least 80 bytes;
 * *size receives the size of that frame, and needs DV_START_SIZE bytes */
int dv_is_frame_start(const unsigned char *data, unsigned int *size);

/* reads the format of a whole frame: 0 if it is not a DV frame */
int dv_read_info(const unsigned char *frame, size_t size, dv_frame_info *info);

typedef struct dv_dec dv_dec;

dv_dec *dv_dec_open(void);
void dv_dec_close(dv_dec *dec);

/* decodes the picture of a frame to planar YUV 4:2:0: a luma plane of stride
 * width, then U and V planes of stride width/2. 0 if the frame is invalid. */
int dv_dec_video(dv_dec *dec, const unsigned char *frame, size_t size, const dv_frame_info *info, unsigned char *yuv);

/* decodes the sound of a frame to interleaved 16-bit stereo, at most
 * 2 * DV_MAX_SAMPLES values. Returns the number of samples per channel, 0 if
 * the frame carries none that can be read. */
unsigned int dv_dec_audio(dv_dec *dec, const unsigned char *frame, size_t size, short *pcm);

#ifdef __cplusplus
}
#endif

#endif
