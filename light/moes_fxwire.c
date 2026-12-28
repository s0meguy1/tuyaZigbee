/********************************************************************************************************
 * @file    moes_fxwire.c
 *
 * @brief   See moes_fxwire.h. No SDK, no ZCL, no hardware: tools/fxwire_hosttest
 *          compiles and runs THIS file.
 *
 * @date    2026
 *******************************************************************************************************/
#include "moes_fxwire.h"

#define MOES_FXW_HDR_LEN   2u   /* seq */
#define MOES_FXW_DP_HDR    4u   /* dp, type, len16 */

static unsigned int moes_fxWireFold(const unsigned char *p, unsigned int n)
{
	unsigned int v = 0;
	unsigned int i;

	/* Big-endian, at most four bytes - the same fold builds 27-35 used. A
	 * longer "value" is not something any known sender emits; its high bytes
	 * are ignored rather than wrapped. */
	if(n > 4u){
		p += n - 4u;
		n = 4u;
	}
	for(i = 0; i < n; i++){
		v = (v << 8) | p[i];
	}
	return v;
}

/* Check one value and put it into the frame. MOES_FXE_NONE, _UNKNOWN or _VALUE. */
static unsigned char moes_fxWireValue(moes_fxFrame_t *f, unsigned char dp, unsigned int v,
                                      unsigned char effectMax)
{
	unsigned int bit;
	unsigned int max = 0xFFFFu;
	unsigned int min = 0;

	switch(dp){
	case MOES_DP_EFFECT:      bit = MOES_FXF_EFFECT;      max = effectMax - 1u;          break;
	case MOES_DP_SPEED:       bit = MOES_FXF_SPEED;       max = 100u; min = 1u;          break;
	case MOES_DP_PHASE:       bit = MOES_FXF_PHASE;       max = 359u;                    break;
	case MOES_DP_HUE:         bit = MOES_FXF_HUE;         max = 0xFFFFFFFFu;             break;
	case MOES_DP_SAT:         bit = MOES_FXF_SAT;         max = 100u;                    break;
	case MOES_DP_INDEX:       bit = MOES_FXF_INDEX;       max = 255u;                    break;
	case MOES_DP_SPREAD:      bit = MOES_FXF_SPREAD;      max = 359u;                    break;
	case MOES_DP_LEVEL:       bit = MOES_FXF_LEVEL;       max = 255u;                    break;
	case MOES_DP_FADE:        bit = MOES_FXF_FADE;                                       break;
	case MOES_DP_DELAY:       bit = MOES_FXF_DELAY;                                      break;
	case MOES_DP_DURATION:    bit = MOES_FXF_DURATION;                                   break;
	case MOES_DP_TAKEOVER:    bit = MOES_FXF_TAKEOVER;    max = 1u;                      break;
	case MOES_DP_DENSITY:     bit = MOES_FXF_DENSITY;     max = 100u;                    break;
	case MOES_DP_CUE_RUN:     bit = MOES_FXF_CUE_RUN;     max = 4u;                      break;
	case MOES_DP_CUE_SAVE:    bit = MOES_FXF_CUE_SAVE;    max = MOES_FX_CUE_SLOTS - 1u;  break;
	case MOES_DP_CUE_RECALL:  bit = MOES_FXF_CUE_RECALL;  max = MOES_FX_CUE_SLOTS - 1u;  break;
	case MOES_DP_CUE_ERASE:   bit = MOES_FXF_CUE_ERASE;   max = MOES_FX_CUE_SLOTS - 1u;  break;
	case MOES_DP_STROBE:      bit = MOES_FXF_STROBE;      max = 0xFFFFFFFFu;             break;
	case MOES_DP_DIMMER:      bit = MOES_FXF_DIMMER;      max = 100u;                    break;
	case MOES_DP_SEED:        bit = MOES_FXF_SEED;        max = 0xFFFFFFFFu;             break;
	case MOES_DP_POSITION:    bit = MOES_FXF_POSITION;    max = MOES_FX_POSITION_MAX;    break;
	case MOES_DP_COLOUR_FADE: bit = MOES_FXF_COLOUR_FADE;                                break;
	case MOES_DP_STYLE:       bit = MOES_FXF_STYLE;       max = MOES_FX_STYLE_ALL;       break;
	default:
		return MOES_FXE_UNKNOWN;
	}
	if(v < min || v > max){
		return MOES_FXE_VALUE;
	}

	switch(dp){
	case MOES_DP_EFFECT:      f->effect = (unsigned char)v;       break;
	case MOES_DP_SPEED:       f->speed = (unsigned char)v;        break;
	case MOES_DP_PHASE:       f->phase = (unsigned short)v;       break;
	case MOES_DP_HUE:         f->hue = (v >= 360u) ? (unsigned short)MOES_FX_HUE_FOLLOW : (unsigned short)v; break;
	case MOES_DP_SAT:         f->sat = (unsigned char)v;          break;
	case MOES_DP_INDEX:       f->index = (unsigned char)v;        break;   /* 255 = none */
	case MOES_DP_SPREAD:      f->spread = (unsigned short)v;      break;
	case MOES_DP_LEVEL:       f->level = (unsigned char)v;        break;   /* 255 = follow */
	case MOES_DP_FADE:        f->fade = (unsigned short)v;        break;
	case MOES_DP_DELAY:       f->delay = (unsigned short)v;       break;
	case MOES_DP_DURATION:    f->duration = (unsigned short)v;    break;
	case MOES_DP_TAKEOVER:    f->takeover = (unsigned char)v;     break;
	case MOES_DP_DENSITY:     f->density = (unsigned char)v;      break;
	case MOES_DP_CUE_RUN:     f->cueRun = (unsigned char)v;       break;
	case MOES_DP_CUE_SAVE:    f->cueSave = (unsigned char)v;      break;
	case MOES_DP_CUE_RECALL:  f->cueRecall = (unsigned char)v;    break;
	case MOES_DP_CUE_ERASE:   f->cueErase = (unsigned char)v;     break;
	case MOES_DP_STROBE:
		f->strobeLevel = (unsigned char)(v >> 24);
		f->strobeSpeed = (unsigned char)(v >> 16);
		f->strobeMs = (unsigned short)v;
		if(f->strobeSpeed > 100u || f->strobeLevel > 254u){
			return MOES_FXE_VALUE;
		}
		break;
	case MOES_DP_DIMMER:      f->dimmer = (unsigned char)v;       break;
	case MOES_DP_SEED:        f->seed = v;                        break;
	case MOES_DP_POSITION:    f->position = v;                    break;
	case MOES_DP_COLOUR_FADE: f->colourFade = (unsigned short)v;  break;
	case MOES_DP_STYLE:       f->style = (unsigned char)v;        break;
	default:                                                      break;
	}
	f->present |= bit;
	return MOES_FXE_NONE;
}

static void moes_fxFrameClear(moes_fxFrame_t *f)
{
	unsigned char *p = (unsigned char *)f;
	unsigned int i;

	for(i = 0; i < sizeof(*f); i++){
		p[i] = 0;
	}
}

moes_fxWireStatus_e moes_fxWireParse(const unsigned char *payload, unsigned int len,
                                     unsigned char effectMax, moes_fxFrame_t *out,
                                     moes_fxCueLoadFn cueFn, void *cueCtx, moes_fxError_t *err)
{
	unsigned int off = MOES_FXW_HDR_LEN;
	moes_fxFrame_t f;
	unsigned int dps = 0;
	unsigned int loads = 0;

	if(!payload || !out || !err){
		return MOES_FXW_MALFORMED;
	}
	err->reason = MOES_FXE_MALFORMED;
	err->dp = 0;
	err->detail = 0;

	/* The seq plus at least one complete datapoint header. */
	if(len < MOES_FXW_HDR_LEN + MOES_FXW_DP_HDR){
		return MOES_FXW_MALFORMED;
	}
	moes_fxFrameClear(&f);

	while(off < len){
		unsigned char dp;
		unsigned int vlen;
		const unsigned char *val;

		if(off + MOES_FXW_DP_HDR > len){
			return MOES_FXW_MALFORMED;
		}
		dp = payload[off];
		/* payload[off + 1] is the type: every sender gets it right, and the
		 * length says all there is to know. */
		vlen = ((unsigned int)payload[off + 2] << 8) | payload[off + 3];
		err->dp = dp;
		/* Compared in unsigned int, never after a 16-bit truncation: the
		 * length is attacker-controlled and 0xFFFF + 6 used to wrap. */
		if(off + MOES_FXW_DP_HDR + vlen > len){
			return MOES_FXW_MALFORMED;
		}
		val = payload + off + MOES_FXW_DP_HDR;
		off += MOES_FXW_DP_HDR + vlen;

		if(dp == MOES_DP_CUE_LOAD || dp == MOES_DP_CUE_LOAD16){
			unsigned int head = (dp == MOES_DP_CUE_LOAD) ? 1u : 2u;   /* the start index */
			unsigned int n = (vlen > head) ? (vlen - head) / MOES_FX_CUE_WIRE_LEN : 0;
			unsigned int start, i;

			err->reason = MOES_FXE_VALUE;
			if(n == 0 || n > 255u || (vlen - head) != n * MOES_FX_CUE_WIRE_LEN){
				return MOES_FXW_INVALID;
			}
			start = moes_fxWireFold(val, head);
			val += head;
			if(start + n > MOES_FX_CUE_MAX){
				return MOES_FXW_INVALID;
			}
			for(i = 0; i < n; i++){
				if(!moes_fxCueValid(val + i * MOES_FX_CUE_WIRE_LEN, effectMax)){
					err->reason = MOES_FXE_CUE;
					err->detail = (unsigned short)(start + i);
					return MOES_FXW_INVALID;
				}
			}
			if(!cueFn || !cueFn(cueCtx, (unsigned short)start, val, (unsigned char)n)){
				return MOES_FXW_INVALID;
			}
			err->reason = MOES_FXE_MALFORMED;
			loads++;
			continue;
		}

		if(vlen == 0){
			return MOES_FXW_MALFORMED;
		}
		err->reason = moes_fxWireValue(&f, dp, moes_fxWireFold(val, vlen), effectMax);
		if(err->reason != MOES_FXE_NONE){
			return MOES_FXW_INVALID;
		}
		err->reason = MOES_FXE_MALFORMED;
		dps++;
	}

	/* Build 43: saving and recalling in one frame has no defined order, so
	 * neither happens rather than one of them silently winning. Build 50: the
	 * same for emptying a slot. */
	if(((f.present & MOES_FXF_CUE_SAVE) != 0) + ((f.present & MOES_FXF_CUE_RECALL) != 0) +
	   ((f.present & MOES_FXF_CUE_ERASE) != 0) > 1){
		err->reason = MOES_FXE_VALUE;
		err->dp = (f.present & MOES_FXF_CUE_SAVE) ? MOES_DP_CUE_SAVE : MOES_DP_CUE_ERASE;
		return MOES_FXW_INVALID;
	}
	if(dps == 0 && loads == 0){
		return MOES_FXW_MALFORMED;
	}

	*out = f;
	err->reason = MOES_FXE_NONE;
	err->dp = 0;
	return dps ? MOES_FXW_OK : MOES_FXW_EMPTY;
}

void moes_fxCueDecode(const unsigned char *w, moes_fxCue_t *out)
{
	out->tMs    = (unsigned short)(((unsigned short)w[0] << 8) | w[1]);
	out->effect = w[2];
	out->speed  = w[3];
	out->hue    = (unsigned short)(((unsigned short)w[4] << 8) | w[5]);
	out->sat    = w[6];
	out->level  = w[7];
	out->fade   = w[8];
}

int moes_fxCueSet(const unsigned char *w, unsigned char effectMax, moes_fxFrame_t *out)
{
	moes_fxFrameClear(out);
	return moes_fxWireValue(out, w[3], moes_fxWireFold(w + 4, 4), effectMax) == MOES_FXE_NONE &&
	       (out->present & MOES_FXF_CUE_SETS) != 0;
}

int moes_fxCueDraw(const unsigned char *w, moes_fxDraw_t *out)
{
	out->first   = w[3];
	out->last    = w[4];
	out->min     = w[5] >> 4;
	out->max     = w[5] & 15u;
	out->number  = w[6];
	out->time100 = w[7];
	out->speed   = w[8];
	return out->first <= out->last && out->last <= 254u && out->max != 0 && out->min <= out->max &&
	       out->max <= (unsigned int)out->last - out->first + 1u && out->time100 != 0 && out->speed <= 100u;
}

int moes_fxCueNext(const unsigned char *w, unsigned char *slot)
{
	if(w[2] != MOES_FX_CUE_KIND_CLOCK || w[3] != MOES_FX_CLOCK_NEXT){
		return 0;
	}
	*slot = w[7];
	return 1;
}

unsigned int moes_fxCueLength(const unsigned char *w, unsigned int count)
{
	unsigned int zero = 0;   /* when the clock last started */
	unsigned int t = 0;
	unsigned char slot;

	for(; count--; w += MOES_FX_CUE_WIRE_LEN){
		t = moes_fxWireFold(w, 2);
		if(moes_fxCueNext(w, &slot)){
			return 0;
		}
		if(w[2] == MOES_FX_CUE_KIND_CLOCK){
			zero += t;
			t = 0;
		}
	}
	return zero + t;
}

int moes_fxCueValid(const unsigned char *w, unsigned char effectMax)
{
	if(w[2] == MOES_FX_CUE_KIND_CLOCK){
		unsigned int value = moes_fxWireFold(w + 4, 4);
		return w[8] == 0 && ((w[3] == MOES_FX_CLOCK_ZERO && value == 0) ||
		                     (w[3] == MOES_FX_CLOCK_NEXT && value < MOES_FX_CUE_SLOTS));
	}
	if(w[2] == MOES_FX_CUE_KIND_SET){
		moes_fxFrame_t f;
		return moes_fxCueSet(w, effectMax, &f);
	}
	if(w[2] == MOES_FX_CUE_KIND_DRAW){
		moes_fxDraw_t d;
		return moes_fxCueDraw(w, &d);
	}
	return (w[2] == MOES_FX_KEEP8 || w[2] < effectMax) && w[3] <= 100u &&
	       (w[6] == MOES_FX_KEEP8 || w[6] <= 100u);
}

/* Four bits at a time: a long list is 8 kB, and a lamp works out its checksum
 * between two frames of a show. */
unsigned int moes_fxCrc32(const unsigned char *p, unsigned int n)
{
	static const unsigned int step[16] = {
		0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
		0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
	};
	unsigned int crc = 0xFFFFFFFFu;

	while(n--){
		crc ^= *p++;
		crc = (crc >> 4) ^ step[crc & 15u];
		crc = (crc >> 4) ^ step[crc & 15u];
	}
	return ~crc;
}

/* ---- report encoder ---- */

static unsigned int moes_fxWirePut(unsigned char *buf, unsigned int cap, unsigned int off,
                                   unsigned char dp, unsigned char type,
                                   unsigned int value, unsigned char width)
{
	unsigned int i;

	if(off + MOES_FXW_DP_HDR + width > cap){
		return 0;
	}
	buf[off++] = dp;
	buf[off++] = type;
	buf[off++] = 0;
	buf[off++] = width;
	for(i = 0; i < width; i++){
		buf[off++] = (unsigned char)(value >> (8u * (width - 1u - i)));
	}
	return off;
}

unsigned int moes_fxWireReportBuild(unsigned char *buf, unsigned int cap,
                                    unsigned short seq, const moes_fxReport_t *st)
{
	unsigned int off = 0;
	unsigned int hue = (st->hue == MOES_FX_HUE_FOLLOW) ? MOES_FX_HUE_WIRE_FOLLOW : st->hue;

	if(!buf || !st || cap < MOES_FXW_HDR_LEN){
		return 0;
	}
	buf[off++] = (unsigned char)(seq >> 8);
	buf[off++] = (unsigned char)seq;

	/* Each line is a datapoint. A zero return from the helper is "did not
	 * fit"; propagate it rather than emit a truncated report. */
#define MOES_FXW_EMIT(dp, type, v, w) \
	do { off = moes_fxWirePut(buf, cap, off, (dp), (type), (v), (w)); if(!off){ return 0; } } while(0)

	MOES_FXW_EMIT(MOES_DP_EFFECT,   MOES_DPT_ENUM,  st->effect,   1);
	MOES_FXW_EMIT(MOES_DP_SPEED,    MOES_DPT_VALUE, st->speed,    1);
	MOES_FXW_EMIT(MOES_DP_HUE,      MOES_DPT_VALUE, hue,          2);
	MOES_FXW_EMIT(MOES_DP_SAT,      MOES_DPT_VALUE, st->sat,      1);
	MOES_FXW_EMIT(MOES_DP_INDEX,    MOES_DPT_VALUE, st->index,    1);
	MOES_FXW_EMIT(MOES_DP_SPREAD,   MOES_DPT_VALUE, st->spread,   2);
	MOES_FXW_EMIT(MOES_DP_LEVEL,    MOES_DPT_VALUE, st->level,    1);
	MOES_FXW_EMIT(MOES_DP_TAKEOVER, MOES_DPT_ENUM,  st->takeover, 1);
	MOES_FXW_EMIT(MOES_DP_DURATION, MOES_DPT_VALUE, st->duration, 2);
	MOES_FXW_EMIT(MOES_DP_DENSITY,  MOES_DPT_VALUE, st->density,  1);
	MOES_FXW_EMIT(MOES_DP_CUE_RUN,  MOES_DPT_ENUM,  st->cueRun,   1);
	MOES_FXW_EMIT(MOES_DP_CUE_COUNT, MOES_DPT_VALUE, st->cueCount, 2);
	/* In this one because whoever is about to start a stored show writes some
	 * setting first, and learns from the answer that the show is there. */
	MOES_FXW_EMIT(MOES_DP_CUE_SLOTS, MOES_DPT_BITMAP, st->cueSlots, 2);

	return off;
}

unsigned int moes_fxWireReport2Build(unsigned char *buf, unsigned int cap,
                                     unsigned short seq, const moes_fxReport2_t *st)
{
	unsigned int off = 0;

	if(!buf || !st || cap < MOES_FXW_HDR_LEN){
		return 0;
	}
	buf[off++] = (unsigned char)(seq >> 8);
	buf[off++] = (unsigned char)seq;

	MOES_FXW_EMIT(MOES_DP_CUE_CRC, MOES_DPT_VALUE, st->cueCrc, 4);
	MOES_FXW_EMIT(MOES_DP_DIMMER, MOES_DPT_VALUE, st->dimmer, 1);
	MOES_FXW_EMIT(MOES_DP_COLOUR_FADE, MOES_DPT_VALUE, st->colourFade, 2);
	MOES_FXW_EMIT(MOES_DP_STYLE, MOES_DPT_BITMAP, st->style, 1);
	/* reason, datapoint and detail as one 4-byte field, the low half of detail
	 * first: where it was when it was all there was */
	MOES_FXW_EMIT(MOES_DP_ERROR, MOES_DPT_RAW,
	              ((unsigned int)st->error.reason << 24) | ((unsigned int)st->error.dp << 16) |
	              ((st->error.detail & 0xFFu) << 8) | (st->error.detail >> 8), 4);
	MOES_FXW_EMIT(MOES_DP_PHASE, MOES_DPT_VALUE, st->phase, 2);
#undef MOES_FXW_EMIT

	return off;
}

unsigned int moes_fxWireReport3Build(unsigned char *buf, unsigned int cap, unsigned short seq,
                                     const unsigned int slotCrc[MOES_FX_CUE_SLOTS])
{
	unsigned int off = 0;
	unsigned int i;

	if(!buf || !slotCrc || cap < MOES_FXW_HDR_LEN + MOES_FXW_DP_HDR + 4u * MOES_FX_CUE_SLOTS){
		return 0;
	}
	buf[off++] = (unsigned char)(seq >> 8);
	buf[off++] = (unsigned char)seq;
	buf[off++] = MOES_DP_SLOT_CRCS;
	buf[off++] = MOES_DPT_RAW;
	buf[off++] = 0;
	buf[off++] = 4u * MOES_FX_CUE_SLOTS;
	for(i = 0; i < 4u * MOES_FX_CUE_SLOTS; i++){
		buf[off++] = (unsigned char)(slotCrc[i / 4u] >> (24u - 8u * (i % 4u)));
	}
	return off;
}
