/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / DV decoder filters, video and audio.
 *
 *  DV (IEC 61834, SMPTE 314M) is the format of MiniDV and Digital8 camcorders
 *  and of DVCAM and DVCPRO tapes at 25 Mb/s: each frame is coded on its own,
 *  always on the same number of bytes, with its sound inside. DVCPRO50 and
 *  DVCPRO HD, of television, take two and four times as many.
 *
 *  Two chain links over libdv, and dvcpro.c for what it does not read, fed with
 *  whole frames:
 *   - dvdec, video: frames from dmx_dv.c (raw .dv), avidmx (AVI), isobmff
 *     (QuickTime) or mxfdmx (MXF), to planar YUV 4:2:0;
 *   - dvaudec, the sound of those frames, from dmx_dv.c and from type-1 AVI
 *     files. Type-2 AVI and QuickTime files have an ordinary PCM track too.
 */

#include <emscripten/emscripten.h>
#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include "dv_decode.h"
#include "dv_filters.h"
#include "dvcpro.h"

/* ------------------------------------------------------------------ video */

typedef struct
{
	GF_FilterPid *ipid, *opid;
	dv_dec *dec;
	Dvcpro *pro;      /* for 50 and 100 Mb/s */
	u32 width, height;
	u8 *last;         /* the last picture decoded, repeated over a bad frame */
	Bool has_last, sar_done;
	u32 nb_bad;
} GF_DVDecCtx;

static GF_Err dvdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	u32 width;
	GF_DVDecCtx *ctx = gf_filter_get_udta(filter);

	if (is_remove)
	{
		if (ctx->opid)
			gf_filter_pid_remove(ctx->opid);
		ctx->opid = ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	ctx->ipid = pid;

	/* the picture size is the container's: the encoder that follows is set up
	 * before the first frame */
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_HEIGHT);
	ctx->height = p ? p->value.uint : 0;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_WIDTH);
	ctx->width = p ? p->value.uint : 0;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_FPS);
	switch (ctx->height)
	{
	case 480:
	case 576:
		width = 720;
		break;
	case 720:
		width = 960;
		break;
	case 1080:
		/* 1440 columns at 50 Hz, 1280 at 60 */
		if ((ctx->width == 1280) || (ctx->width == 1440))
			width = ctx->width;
		else
			width = (p && p->value.frac.den && (p->value.frac.num % p->value.frac.den == 0) && (p->value.frac.num / p->value.frac.den % 25 == 0)) ? 1440 : 1280;
		break;
	default:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[DVDec] %u lines: DV has 480, 576, 720 or 1080\n", ctx->height));
		return GF_NOT_SUPPORTED;
	}

	if (!ctx->dec)
		ctx->dec = dv_dec_open();
	if (!ctx->dec)
		return GF_OUT_OF_MEM;
	if (!ctx->last)
		ctx->last = gf_malloc(1440 * 1080 * 3 / 2);
	if (!ctx->last)
		return GF_OUT_OF_MEM;

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);
	gf_filter_pid_copy_properties(ctx->opid, pid);
	/* containers may give the size of the display, 1920x1080 or 1280x720: what
	 * is stored is narrower, and the frames say the shape of its pixels */
	ctx->sar_done = (width == ctx->width) && gf_filter_pid_get_property(pid, GF_PROP_PID_SAR);
	if ((width != ctx->width) && ctx->width)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAR, &PROP_FRAC_INT((ctx->height == 1080) ? 1920 / 160 : 4, (ctx->height == 1080) ? width / 160 : 3));
	ctx->width = width;
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_YUV));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(ctx->width));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(ctx->height));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(ctx->width));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE_UV, &PROP_UINT(ctx->width / 2));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_BIT_DEPTH_Y, NULL); /* QuickTime's 24 bits per pixel */
	/* BT.601 in both line systems of standard definition, BT.709 above. The
	 * primaries are not recorded: 2, unspecified, unless a container gives
	 * them. */
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_MX, &PROP_UINT((ctx->height >= 720) ? 1 : 6));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_RANGE, &PROP_BOOL(GF_FALSE));
	if (!gf_filter_pid_get_property(pid, GF_PROP_PID_COLR_PRIMARIES))
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_PRIMARIES, &PROP_UINT(2));
	if (!gf_filter_pid_get_property(pid, GF_PROP_PID_COLR_TRANSFER))
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_TRANSFER, &PROP_UINT(2));
	return GF_OK;
}

/* Decodes a frame of 50 or 100 Mb/s to 4:2:0. A row of colour comes from two of
 * the picture, of the same field when there are two: the pairs are then lines 0
 * and 2, 1 and 3, 4 and 6... */
static Bool dvdec_pro(GF_DVDecCtx *ctx, const u8 *data, u32 size, const dv_frame_info *info)
{
	u32 y, x, c, w = info->width / 2;
	u8 *out;
	if (!ctx->pro)
		ctx->pro = dvcpro_open();
	if (!ctx->pro || dvcpro_decode(ctx->pro, data, size))
		return GF_FALSE;
	memcpy(ctx->last, dvcpro_plane(ctx->pro, 0), (size_t)info->width * info->height);
	out = ctx->last + info->width * info->height;
	for (c = 1; c < 3; c++)
	{
		for (y = 0; y < info->height / 2; y++, out += w)
		{
			const u8 *a = dvcpro_plane(ctx->pro, c) + (info->interlaced ? (y & ~1u) * 2 + (y & 1) : y * 2) * w;
			const u8 *b = a + (info->interlaced ? 2 : 1) * w;
			for (x = 0; x < w; x++)
				out[x] = (u8)((a[x] + b[x] + 1) >> 1);
		}
	}
	return GF_TRUE;
}

static GF_Err dvdec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck, *dst_pck;
	const u8 *data;
	u8 *output;
	u32 size, out_size;
	dv_frame_info info;
	GF_DVDecCtx *ctx = gf_filter_get_udta(filter);

	if (!ctx->ipid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}

	data = gf_filter_pck_get_data(pck, &size);
	out_size = ctx->width * ctx->height * 3 / 2;
	if (data && dv_read_info(data, size, &info) && (info.height == ctx->height) && (info.width == ctx->width)
		&& (info.pro ? dvdec_pro(ctx, data, size, &info) : dv_dec_video(ctx->dec, data, size, &info, ctx->last)))
	{
		ctx->has_last = GF_TRUE;
		if (!ctx->sar_done)
		{
			/* AVI has no place for it: the frame says it */
			gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAR, &PROP_FRAC_INT(info.sar_num, info.sar_den));
			ctx->sar_done = GF_TRUE;
		}
	}
	else
	{
		if (!ctx->nb_bad)
			GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[DVDec] Invalid or unsupported frame (%u bytes), keeping the previous picture\n", size));
		ctx->nb_bad++;
		if (!ctx->has_last)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OK;
		}
	}

	dst_pck = gf_filter_pck_new_alloc(ctx->opid, out_size, &output);
	if (!dst_pck)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OUT_OF_MEM;
	}
	memcpy(output, ctx->last, out_size);
	gf_filter_pck_merge_properties(pck, dst_pck);
	gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1); /* DV is intra only */
	gf_filter_pck_send(dst_pck);
	gf_filter_pid_drop_packet(ctx->ipid);
	return GF_OK;
}

static void dvdec_finalize(GF_Filter *filter)
{
	GF_DVDecCtx *ctx = gf_filter_get_udta(filter);
	dv_dec_close(ctx->dec);
	if (ctx->pro)
		dvcpro_close(ctx->pro);
	ctx->pro = NULL;
	if (ctx->last)
		gf_free(ctx->last);
	ctx->dec = NULL;
	ctx->last = NULL;
}

static const GF_FilterCapability DVDecCaps[] = {
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
	/* AVI: the usual code, in both cases, then DVCPRO and the codes of
	 * particular capture cards and editors. The frames say which DV it is. */
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, DV_CODEC_VIDEO),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('D', 'V', 'S', 'D')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', '2', '5')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('D', 'V', '2', '5')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'c', 's')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('D', 'V', 'C', 'S')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('C', 'D', 'V', 'C')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('c', 'd', 'v', 'c')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('p', 'd', 'v', 'c')),
	/* QuickTime: 525/60, 625/50, DVCPRO in 625/50; Avid */
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'c', ' ')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'c', 'p')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'p', 'p')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('A', 'V', 'd', 'v')),
	/* DVCPRO50, then DVCPRO HD in 1080 lines and 720. Not dvh1, which is now a
	 * code of HEVC with Dolby Vision. */
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, DV_CODEC_PRO),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', '5', 'n')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', '5', '0')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('D', 'V', '5', '0')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('A', 'V', 'd', '5')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('A', 'V', 'd', '1')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'h', '2')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'h', '3')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'h', '4')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'h', '5')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'h', '6')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'h', 'q')),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('d', 'v', 'h', 'p')),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister DVDecRegister = {
	.name = "dvdec",
	GF_FS_SET_DESCRIPTION("DV video decoder")
	GF_FS_SET_HELP("This filter decodes DV video, to YUV 4:2:0: MiniDV, Digital8, DVCAM and DVCPRO at 25 Mb/s through libdv, DVCPRO50 and DVCPRO HD (1080i, 720p) with a decoder of its own.")
	.private_size = sizeof(GF_DVDecCtx),
	SETCAPS(DVDecCaps),
	.configure_pid = dvdec_configure_pid,
	.process = dvdec_process,
	.finalize = dvdec_finalize,
};

/* ------------------------------------------------------------------ audio */

typedef struct
{
	GF_FilterPid *ipid, *opid;
	dv_dec *dec;
	u32 rate, timescale;
	Bool started;
	u64 cts;             /* in samples */
	s16 pcm[2 * DV_MAX_SAMPLES];
} GF_DVAudioCtx;

static GF_Err dvaudec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_DVAudioCtx *ctx = gf_filter_get_udta(filter);

	if (is_remove)
	{
		if (ctx->opid)
			gf_filter_pid_remove(ctx->opid);
		ctx->opid = ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	ctx->ipid = pid;

	p = gf_filter_pid_get_property(pid, GF_PROP_PID_SAMPLE_RATE);
	ctx->rate = p ? p->value.uint : 48000;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_TIMESCALE);
	ctx->timescale = p ? p->value.uint : 1000;

	if (!ctx->dec)
		ctx->dec = dv_dec_open();
	if (!ctx->dec)
		return GF_OUT_OF_MEM;

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);
	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(ctx->rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(ctx->rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(2));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT));
	return GF_OK;
}

/* Linear interpolation: for a tape recorded partly at 32 and partly at 48 kHz,
 * as the output keeps the rate it started with. */
static void dvaudec_resample(const s16 *in, u32 nb_in, s16 *out, u32 nb_out)
{
	u32 i, c;
	for (i = 0; i < nb_out; i++)
	{
		u64 at = ((u64) i * nb_in << 16) / nb_out;
		u32 k = (u32) (at >> 16), next = (k + 1 < nb_in) ? k + 1 : k;
		s32 f = (s32) (at & 0xFFFF) >> 1;
		for (c = 0; c < 2; c++)
			out[2 * i + c] = (s16) (in[2 * k + c] + (((in[2 * next + c] - in[2 * k + c]) * f) >> 15));
	}
}

static GF_Err dvaudec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck, *dst_pck;
	const u8 *data;
	u8 *output;
	u32 size, count = 0, nb_out;
	u64 cts, end;
	dv_frame_info info;
	GF_DVAudioCtx *ctx = gf_filter_get_udta(filter);

	if (!ctx->ipid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}

	cts = gf_filter_pck_get_cts(pck);
	if (cts == GF_FILTER_NO_TS)
		cts = 0;
	if (!ctx->started)
	{
		ctx->cts = gf_timestamp_rescale(cts, ctx->timescale, ctx->rate);
		ctx->started = GF_TRUE;
	}
	end = gf_timestamp_rescale(cts + gf_filter_pck_get_duration(pck), ctx->timescale, ctx->rate);

	memset(&info, 0, sizeof(info));
	data = gf_filter_pck_get_data(pck, &size);
	if (data && dv_read_info(data, size, &info))
		count = dv_dec_audio(ctx->dec, data, size, ctx->pcm);

	/* the number of samples varies from one frame to the next, and is taken as
	 * it is; a frame without sound is filled with silence, so that what follows
	 * stays with the picture */
	if (count && (info.sample_rate == ctx->rate))
		nb_out = count;
	else if (count)
		nb_out = (u32) ((u64) count * ctx->rate / info.sample_rate);
	else
		nb_out = (end > ctx->cts) ? (u32) (end - ctx->cts) : 0;
	if (nb_out > 4 * DV_MAX_SAMPLES)
		nb_out = 4 * DV_MAX_SAMPLES;

	if (nb_out)
	{
		dst_pck = gf_filter_pck_new_alloc(ctx->opid, nb_out * 4, &output);
		if (!dst_pck)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OUT_OF_MEM;
		}
		if (!count)
			memset(output, 0, nb_out * 4);
		else if (nb_out == count)
			memcpy(output, ctx->pcm, nb_out * 4);
		else
			dvaudec_resample(ctx->pcm, count, (s16 *) output, nb_out);
		gf_filter_pck_set_cts(dst_pck, ctx->cts);
		gf_filter_pck_set_duration(dst_pck, nb_out);
		gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1);
		gf_filter_pck_set_framing(dst_pck, GF_TRUE, GF_TRUE);
		gf_filter_pck_send(dst_pck);
		ctx->cts += nb_out;
	}
	gf_filter_pid_drop_packet(ctx->ipid);
	return GF_OK;
}

static void dvaudec_finalize(GF_Filter *filter)
{
	GF_DVAudioCtx *ctx = gf_filter_get_udta(filter);
	dv_dec_close(ctx->dec);
	ctx->dec = NULL;
}

static const GF_FilterCapability DVAudioDecCaps[] = {
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, DV_CODEC_AUDIO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister DVAudioDecRegister = {
	.name = "dvaudec",
	GF_FS_SET_DESCRIPTION("DV audio decoder")
	GF_FS_SET_HELP("This filter takes the sound out of DV frames, 16-bit or 12-bit, through libdv. Of the two stereo pairs of a 32 kHz 12-bit recording, the first is kept.")
	.private_size = sizeof(GF_DVAudioCtx),
	SETCAPS(DVAudioDecCaps),
	.configure_pid = dvaudec_configure_pid,
	.process = dvaudec_process,
	.finalize = dvaudec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE dvdec_register(GF_FilterSession *session)
{
	return &DVDecRegister;
}

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE dvaudec_register(GF_FilterSession *session)
{
	return &DVAudioDecRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_dvdec(void) {
	gf_filter_auto_register("dvdec", dvdec_register);
	gf_filter_auto_register("dvaudec", dvaudec_register);
}
