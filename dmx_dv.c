/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / raw DV demultiplexer filter.
 *
 *  A raw DV file (.dv, .dif) is what comes out of a camcorder's FireWire port:
 *  frames one after the other, all of the same size, each holding the picture
 *  and the sound of 1/25 s or 1001/30000 s. There is no file header, so the
 *  format is read from the frames.
 *
 *  Every frame is sent on two pids: as video, and as sound by reference, the
 *  sound being scattered over the whole frame (dec_dv.c takes each out).
 *  The input is cut as it comes: an hour of DV is 13 GB.
 */

#include <emscripten/emscripten.h>
#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include "dv_decode.h"
#include "dv_filters.h"

/* frames looked at for sound before deciding there is none: a capture often
 * starts with a few that have not locked yet */
#define DV_PROBE_FRAMES 12

typedef struct
{
	GF_FilterPid *ipid, *v_opid, *a_opid;
	u8 *buf;
	u32 size, alloc;
	dv_frame_info info;
	Bool started, lost;
	u32 nb_frames;
	u32 nb_playing;
} GF_DVDmxCtx;

static GF_Err dvdmx_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_DVDmxCtx *ctx = gf_filter_get_udta(filter);
	if (is_remove)
	{
		if (ctx->v_opid)
			gf_filter_pid_remove(ctx->v_opid);
		if (ctx->a_opid)
			gf_filter_pid_remove(ctx->a_opid);
		ctx->v_opid = ctx->a_opid = ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	ctx->ipid = pid;
	/* the output pids are created once the first frames have been read */
	return GF_OK;
}

static void dvdmx_create_pids(GF_Filter *filter, GF_DVDmxCtx *ctx)
{
	const GF_PropertyValue *p = gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_DOWN_SIZE);
	GF_Fraction64 dur;

	dur.num = 0;
	dur.den = ctx->info.fps_num;
	if (p)
		dur.num = p->value.longuint / ctx->info.frame_size * ctx->info.fps_den;

	ctx->v_opid = gf_filter_pid_new(filter);
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_CODECID, &PROP_UINT(ctx->info.pro ? DV_CODEC_PRO : DV_CODEC_VIDEO));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_ID, &PROP_UINT(1));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_CLOCK_ID, &PROP_UINT(1));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(ctx->info.fps_num));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_WIDTH, &PROP_UINT(ctx->info.width));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_HEIGHT, &PROP_UINT(ctx->info.height));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_FPS, &PROP_FRAC_INT(ctx->info.fps_num, ctx->info.fps_den));
	gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_SAR, &PROP_FRAC_INT(ctx->info.sar_num, ctx->info.sar_den));
	if (dur.num)
		gf_filter_pid_set_property(ctx->v_opid, GF_PROP_PID_DURATION, &PROP_FRAC64(dur));

	if (!ctx->info.sample_rate)
		return;
	ctx->a_opid = gf_filter_pid_new(filter);
	gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_CODECID, &PROP_UINT(DV_CODEC_AUDIO));
	gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_ID, &PROP_UINT(2));
	gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_CLOCK_ID, &PROP_UINT(1));
	gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(ctx->info.fps_num));
	gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(ctx->info.sample_rate));
	gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(2));
	if (dur.num)
		gf_filter_pid_set_property(ctx->a_opid, GF_PROP_PID_DURATION, &PROP_FRAC64(dur));
}

static GF_Err dvdmx_send(GF_DVDmxCtx *ctx, const u8 *frame)
{
	GF_FilterPacket *v_pck, *a_pck = NULL;
	u64 cts = (u64) ctx->nb_frames * ctx->info.fps_den;
	u8 *output;

	v_pck = gf_filter_pck_new_alloc(ctx->v_opid, ctx->info.frame_size, &output);
	if (!v_pck)
		return GF_OUT_OF_MEM;
	memcpy(output, frame, ctx->info.frame_size);
	if (ctx->a_opid)
	{
		a_pck = gf_filter_pck_new_ref(ctx->a_opid, 0, 0, v_pck);
		if (!a_pck)
		{
			gf_filter_pck_discard(v_pck);
			return GF_OUT_OF_MEM;
		}
		gf_filter_pck_set_cts(a_pck, cts);
		gf_filter_pck_set_duration(a_pck, ctx->info.fps_den);
		gf_filter_pck_set_sap(a_pck, GF_FILTER_SAP_1);
		gf_filter_pck_set_framing(a_pck, GF_TRUE, GF_TRUE);
	}
	gf_filter_pck_set_cts(v_pck, cts);
	gf_filter_pck_set_duration(v_pck, ctx->info.fps_den);
	gf_filter_pck_set_sap(v_pck, GF_FILTER_SAP_1);
	gf_filter_pck_set_framing(v_pck, GF_TRUE, GF_TRUE);

	gf_filter_pck_send(v_pck);
	if (a_pck)
		gf_filter_pck_send(a_pck);
	ctx->nb_frames++;
	return GF_OK;
}

/* drops what precedes the next frame header */
static u32 dvdmx_sync(GF_DVDmxCtx *ctx, u32 pos)
{
	u32 frame_size;
	while (pos + DV_START_SIZE <= ctx->size)
	{
		if (dv_is_frame_start(ctx->buf + pos, &frame_size)
			&& (!ctx->started || (frame_size == ctx->info.frame_size)))
		{
			ctx->lost = GF_FALSE;
			return pos;
		}
		if (!ctx->lost)
		{
			ctx->lost = GF_TRUE;
			GF_LOG(GF_LOG_WARNING, GF_LOG_CONTAINER, ("[DVDmx] No frame header after frame %u, looking for the next one\n", ctx->nb_frames));
		}
		pos++;
	}
	return pos;
}

/* Reads the format in the frames at hand. GF_FALSE: more data is needed. */
static Bool dvdmx_probe(GF_Filter *filter, GF_DVDmxCtx *ctx, u32 pos, Bool eos)
{
	dv_frame_info info;
	u32 i;

	memset(&ctx->info, 0, sizeof(ctx->info));
	for (i = 0; i < DV_PROBE_FRAMES; i++)
	{
		u32 frame_size;
		if ((pos + DV_START_SIZE > ctx->size) || !dv_is_frame_start(ctx->buf + pos, &frame_size))
			break;
		if (pos + frame_size > ctx->size)
			break;
		if (!dv_read_info(ctx->buf + pos, frame_size, &info))
			break;
		if (!ctx->info.frame_size)
			ctx->info = info;
		ctx->info.sample_rate = info.sample_rate;
		if (info.sample_rate)
			break;
		pos += frame_size;
	}
	if (!ctx->info.frame_size)
		return GF_FALSE;
	if (!ctx->info.sample_rate && (i < DV_PROBE_FRAMES) && !eos)
		return GF_FALSE;
	dvdmx_create_pids(filter, ctx);
	ctx->started = GF_TRUE;
	return GF_TRUE;
}

static GF_Err dvdmx_process(GF_Filter *filter)
{
	GF_DVDmxCtx *ctx = gf_filter_get_udta(filter);
	GF_FilterPacket *pck;
	const u8 *data;
	u32 size, pos = 0;
	Bool eos = GF_FALSE;
	GF_Err e = GF_OK;

	if (!ctx->ipid)
		return GF_OK;
	if (ctx->started && gf_filter_pid_would_block(ctx->v_opid)
		&& (!ctx->a_opid || gf_filter_pid_would_block(ctx->a_opid)))
		return GF_OK;

	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (pck)
	{
		data = gf_filter_pck_get_data(pck, &size);
		if (data && size)
		{
			if (ctx->size + size > ctx->alloc)
			{
				ctx->alloc = ctx->size + size;
				ctx->buf = gf_realloc(ctx->buf, ctx->alloc);
				if (!ctx->buf)
				{
					ctx->size = ctx->alloc = 0;
					return GF_OUT_OF_MEM;
				}
			}
			memcpy(ctx->buf + ctx->size, data, size);
			ctx->size += size;
		}
		gf_filter_pid_drop_packet(ctx->ipid);
	}
	else
	{
		if (!gf_filter_pid_is_eos(ctx->ipid))
			return GF_OK;
		eos = GF_TRUE;
	}

	pos = dvdmx_sync(ctx, pos);
	if (!ctx->started && !dvdmx_probe(filter, ctx, pos, eos))
	{
		if (eos)
		{
			GF_LOG(GF_LOG_ERROR, GF_LOG_CONTAINER, ("[DVDmx] No DV frame found\n"));
			gf_filter_setup_failure(filter, GF_NON_COMPLIANT_BITSTREAM);
			return GF_NON_COMPLIANT_BITSTREAM;
		}
	}
	else
	{
		while (!e && (pos + ctx->info.frame_size <= ctx->size))
		{
			e = dvdmx_send(ctx, ctx->buf + pos);
			pos = dvdmx_sync(ctx, pos + ctx->info.frame_size);
		}
	}
	if (pos)
	{
		ctx->size -= pos;
		memmove(ctx->buf, ctx->buf + pos, ctx->size);
	}
	if (e)
		return e;
	if (eos)
	{
		if (ctx->v_opid)
			gf_filter_pid_set_eos(ctx->v_opid);
		if (ctx->a_opid)
			gf_filter_pid_set_eos(ctx->a_opid);
		return GF_EOS;
	}
	return GF_OK;
}

/* The file is read once, from start to end: one of the two outputs stopping
 * (not linked, say) must not stop the source under the other. */
static Bool dvdmx_process_event(GF_Filter *filter, const GF_FilterEvent *evt)
{
	GF_DVDmxCtx *ctx = gf_filter_get_udta(filter);
	switch (evt->base.type)
	{
	case GF_FEVT_PLAY:
		ctx->nb_playing++;
		gf_filter_post_process_task(filter);
		return GF_TRUE;
	case GF_FEVT_STOP:
		if (ctx->nb_playing)
			ctx->nb_playing--;
		return ctx->nb_playing ? GF_TRUE : GF_FALSE;
	default:
		return GF_FALSE;
	}
}

static void dvdmx_finalize(GF_Filter *filter)
{
	GF_DVDmxCtx *ctx = gf_filter_get_udta(filter);
	if (ctx->buf)
		gf_free(ctx->buf);
	ctx->buf = NULL;
}

static const char *dvdmx_probe_data(const u8 *data, u32 size, GF_FilterProbeScore *score)
{
	/* the header block, then the two subcode blocks that follow it */
	if ((size >= 240) && dv_is_frame_start(data, NULL)
		&& ((data[80] & 0xE0) == 0x20) && ((data[160] & 0xE0) == 0x20))
	{
		*score = GF_FPROBE_SUPPORTED;
		return "video/x-dv";
	}
	return NULL;
}

/* Both outputs in one bundle: that is how the resolver knows a demultiplexer,
 * whose outputs are to be linked one by one once they exist. With one bundle
 * each, it loads the chain of the first and leaves the second unlinked. */
static const GF_FilterCapability DVDmxCaps[] = {
	CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
	CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "dv|dif"),
	CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "video/x-dv|video/dv"),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, DV_CODEC_VIDEO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, DV_CODEC_PRO),
	CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, DV_CODEC_AUDIO),
};

GF_FilterRegister DVDmxRegister = {
	.name = "dvdmx",
	GF_FS_SET_DESCRIPTION("Raw DV demultiplexer")
	GF_FS_SET_HELP("This filter cuts raw DV files (.dv, .dif), as captured from a camcorder, into frames, and sends each of them as video and as sound.")
	.private_size = sizeof(GF_DVDmxCtx),
	SETCAPS(DVDmxCaps),
	.configure_pid = dvdmx_configure_pid,
	.process = dvdmx_process,
	.process_event = dvdmx_process_event,
	.finalize = dvdmx_finalize,
	.probe_data = dvdmx_probe_data,
	.hint_class_type = GF_FS_CLASS_DEMULTIPLEXER
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE dvdmx_register(GF_FilterSession *session)
{
	return &DVDmxRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_dvdmx(void) {
	gf_filter_auto_register("dvdmx", dvdmx_register);
}
