/*
 * The codec ids the DV filters exchange. GPAC has none for DV, so the four
 * character codes are used as they are: "dvsd" is the one AVI files carry.
 */
#ifndef _DV_FILTERS_H_
#define _DV_FILTERS_H_

#define DV_CODEC_VIDEO GF_4CC('d', 'v', 's', 'd')

/* DVCPRO50 or DVCPRO HD, whose frames say which: "dv5p" of QuickTime files. Also
 * sent by mxfdmx. */
#define DV_CODEC_PRO GF_4CC('d', 'v', '5', 'p')

/* the sound inside DV frames: the packets are whole frames. avidmx uses this
 * code too, for type-1 AVI files. */
#define DV_CODEC_AUDIO GF_4CC('d', 'v', 'a', 'u')

#endif
