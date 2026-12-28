/* Executes the real light/moes_fxwire.c, not a host-side reimplementation.
 *
 * The frames below are built the way zigbee-herdsman builds them
 * (writeListTuyaDataPointValues: dp, type, len16 BE, data; sendDataPointValue
 * sends 4-byte big-endian values, sendDataPointEnum 1 byte) so a mismatch
 * between what z2m emits and what the chip reads shows up here, not on the
 * ceiling. */
#include <stdio.h>
#include <string.h>

#include "../../light/moes_fxwire.h"

#define EF_MAX 15   /* MOES_EF_MAX in build 36: 0..14 */

static int failures;

static void check(const char *what, int condition)
{
	if(!condition){
		printf("  FAIL: %s\n", what);
		failures++;
	}
}

/* --- frame builder, mirrors herdsman --- */
static unsigned char frame[256];
static unsigned int flen;

static void fstart(unsigned short seq)
{
	flen = 0;
	frame[flen++] = (unsigned char)(seq >> 8);
	frame[flen++] = (unsigned char)seq;
}

static void fdp(unsigned char dp, unsigned char type, const unsigned char *data, unsigned int n)
{
	frame[flen++] = dp;
	frame[flen++] = type;
	frame[flen++] = (unsigned char)(n >> 8);
	frame[flen++] = (unsigned char)n;
	memcpy(frame + flen, data, n);
	flen += n;
}

static void fvalue(unsigned char dp, unsigned int v)   /* sendDataPointValue: 4 bytes BE */
{
	unsigned char d[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v };
	fdp(dp, MOES_DPT_VALUE, d, 4);
}

static void fenum(unsigned char dp, unsigned char v)   /* sendDataPointEnum: 1 byte */
{
	fdp(dp, MOES_DPT_ENUM, &v, 1);
}

/* --- cue-load capture --- */
static unsigned short cueStart;
static unsigned char cueN, cueCalls;
static unsigned char cueBytes[MOES_FX_CUE_MAX * MOES_FX_CUE_WIRE_LEN];
static int cueAccept = 1;

static int cueFn(void *ctx, unsigned short start, const unsigned char *entries, unsigned char n)
{
	(void)ctx;
	cueCalls++;
	cueStart = start;
	cueN = n;
	memcpy(cueBytes, entries, (size_t)n * MOES_FX_CUE_WIRE_LEN);
	return cueAccept;
}

static void cueEntry(unsigned char *w, unsigned short t, unsigned char effect, unsigned char speed,
                     unsigned short hue, unsigned char sat, unsigned char level, unsigned char fade)
{
	w[0] = (unsigned char)(t >> 8); w[1] = (unsigned char)t;
	w[2] = effect; w[3] = speed;
	w[4] = (unsigned char)(hue >> 8); w[5] = (unsigned char)hue;
	w[6] = sat; w[7] = level; w[8] = fade;
}

int main(void)
{
	moes_fxFrame_t f;
	moes_fxError_t err;
	moes_fxWireStatus_e st;
	moes_fxWireStatus_e pst;

	printf("=== a build-27 single-datapoint frame still parses exactly as before ===\n");
	{
		fstart(7); fenum(MOES_DP_EFFECT, 12);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("effect enum frame is OK", st == MOES_FXW_OK);
		check("only the effect bit is present", f.present == MOES_FXF_EFFECT);
		check("effect is burst (12)", f.effect == 12);

		fstart(8); fvalue(MOES_DP_SPEED, 73);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("4-byte value frame is OK", st == MOES_FXW_OK && f.present == MOES_FXF_SPEED && f.speed == 73);

		fstart(9); fvalue(MOES_DP_HUE, 220);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("hue 220 explicit", st == MOES_FXW_OK && f.hue == 220);
	}

	printf("=== several datapoints in one frame land as one atomic unit ===\n");
	{
		fstart(10);
		fvalue(MOES_DP_DELAY, 400);
		fvalue(MOES_DP_LEVEL, 254);
		fvalue(MOES_DP_HUE, 30);
		fvalue(MOES_DP_SAT, 100);
		fvalue(MOES_DP_SPEED, 100);
		fenum(MOES_DP_EFFECT, 13);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("six-datapoint frame is OK", st == MOES_FXW_OK);
		check("all six bits present", f.present == (MOES_FXF_DELAY | MOES_FXF_LEVEL | MOES_FXF_HUE | MOES_FXF_SAT | MOES_FXF_SPEED | MOES_FXF_EFFECT));
		check("delay 400", f.delay == 400);
		check("level 254", f.level == 254);
		check("effect explode (13)", f.effect == 13);
		printf("  %u bytes on the wire for a complete armed cue\n", flen);
		check("a complete cue fits one unfragmented frame", flen <= 80);
	}

	printf("=== one bad value rejects the whole frame ===\n");
	{
		fstart(11);
		fenum(MOES_DP_EFFECT, 2);
		fvalue(MOES_DP_SPEED, 101);   /* out of range */
		memset(&f, 0xAA, sizeof f);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("speed 101 rejects as INVALID", st == MOES_FXW_INVALID);

		fstart(12); fenum(MOES_DP_EFFECT, EF_MAX);
		check("effect == MOES_EF_MAX rejects", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);
		fstart(13); fenum(MOES_DP_EFFECT, EF_MAX - 1);
		check("effect == MOES_EF_MAX-1 (solid) accepts", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_OK);

		fstart(14); fvalue(0x50, 1);   /* unknown id */
		check("unknown datapoint rejects (a newer converter fails loudly)", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);

		fstart(15); fvalue(MOES_DP_TAKEOVER, 2);
		check("takeover 2 rejects", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);
		fstart(16); fvalue(MOES_DP_CUE_RUN, 5);
		check("cue_run 5 rejects (3 and 4 join, build 45)", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);
		fstart(17); fvalue(MOES_DP_DENSITY, 101);
		check("density 101 rejects", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);
		fstart(18); fvalue(MOES_DP_INDEX, 256);
		check("index 256 rejects", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);
		fstart(19); fvalue(MOES_DP_INDEX, 255);
		check("index 255 (none) accepts", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_OK && f.index == 255);
	}

	printf("=== sentinels ===\n");
	{
		fstart(20); fvalue(MOES_DP_HUE, 360);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("hue 360 means follow", st == MOES_FXW_OK && f.hue == MOES_FX_HUE_FOLLOW);
		fstart(21); fvalue(MOES_DP_HUE, 359);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("hue 359 is explicit", st == MOES_FXW_OK && f.hue == 359);
		fstart(22); fvalue(MOES_DP_LEVEL, 255);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("level 255 means follow", st == MOES_FXW_OK && f.level == MOES_FX_LEVEL_FOLLOW);
		fstart(23); fvalue(MOES_DP_LEVEL, 0);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("level 0 is an explicit blackout, not follow", st == MOES_FXW_OK && f.level == 0);
	}

	printf("=== malformed structure is rejected without reading past the end ===\n");
	{
		fstart(24);
		check("seq only is malformed", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_MALFORMED);
		fstart(25); fvalue(MOES_DP_SPEED, 50);
		check("a truncated value is malformed", moes_fxWireParse(frame, flen - 1, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_MALFORMED);
		/* The build-26 overflow: len16 0xFFFF must not wrap the bound. */
		fstart(26);
		frame[flen++] = MOES_DP_SPEED; frame[flen++] = MOES_DPT_VALUE; frame[flen++] = 0xFF; frame[flen++] = 0xFF;
		frame[flen++] = 50;
		check("len 0xFFFF is malformed, not a 4-byte read past the ASDU", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_MALFORMED);
		fstart(27);
		frame[flen++] = MOES_DP_SPEED; frame[flen++] = MOES_DPT_VALUE; frame[flen++] = 0; frame[flen++] = 0;
		check("a zero-length value is malformed", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_MALFORMED);
		check("NULL payload is malformed", moes_fxWireParse(NULL, 10, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_MALFORMED);
	}

	printf("=== cue-list upload ===\n");
	{
		unsigned char raw[1 + 3 * MOES_FX_CUE_WIRE_LEN];
		moes_fxCue_t c;

		raw[0] = 5;   /* start index */
		cueEntry(raw + 1, 0, 12, 80, 220, 100, 254, 0);
		cueEntry(raw + 1 + 9, 1450, 0xFF, 0, 0xFFFF, 0xFF, 0xFF, 0);
		cueEntry(raw + 1 + 18, 33500, 0, 0, 400, 0xFF, 0, 20);
		cueCalls = 0;
		fstart(28); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, raw, sizeof raw);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("a frame of only cue loads is EMPTY (nothing to apply)", st == MOES_FXW_EMPTY);
		check("the load callback ran once", cueCalls == 1);
		check("start index 5", cueStart == 5);
		check("three entries", cueN == 3);
		moes_fxCueDecode(cueBytes, &c);
		check("entry 0 decodes: t 0, burst, speed 80, hue 220, sat 100, level 254", c.tMs == 0 && c.effect == 12 && c.speed == 80 && c.hue == 220 && c.sat == 100 && c.level == 254 && c.fade == 0);
		moes_fxCueDecode(cueBytes + 9, &c);
		check("entry 1 decodes as keep-everything at 1450 ms", c.tMs == 1450 && c.effect == MOES_FX_KEEP8 && c.speed == 0 && c.hue == MOES_FX_KEEP16 && c.sat == MOES_FX_KEEP8 && c.level == MOES_FX_KEEP8);
		moes_fxCueDecode(cueBytes + 18, &c);
		check("entry 2 decodes: t 33500, stop, hue 400 (follow), level 0, fade 2 s", c.tMs == 33500 && c.effect == 0 && c.hue == 400 && c.level == 0 && c.fade == 20);
		printf("  three entries + header = %u bytes on the wire\n", flen);

		/* load + run in one frame: the load is applied during the parse, the
		 * run comes back in the frame */
		fstart(29); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, raw, sizeof raw); fenum(MOES_DP_CUE_RUN, 1);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("load + run is OK with cue_run present", st == MOES_FXW_OK && (f.present & MOES_FXF_CUE_RUN) && f.cueRun == 1);

		raw[0] = 255;
		fstart(30); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, raw, sizeof raw);
		check("a one-byte start goes up to 255", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_EMPTY && cueStart == 255);
		raw[0] = 0;
		fstart(31); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, raw, sizeof raw - 1);
		check("a load that is not whole entries is INVALID", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);
		cueAccept = 0;
		fstart(32); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, raw, sizeof raw);
		check("a load the engine refuses rejects the frame", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID);
		cueAccept = 1;
		fstart(33); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, raw, sizeof raw);
		check("a load with no callback rejects the frame", moes_fxWireParse(frame, flen, EF_MAX, &f, NULL, NULL, &err) == MOES_FXW_INVALID);
		{
			/* Six entries per frame is what the converter sends: prove it fits. */
			unsigned char big[1 + 6 * MOES_FX_CUE_WIRE_LEN];
			memset(big, 0, sizeof big);
			fstart(34); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, big, sizeof big);
			printf("  six entries per upload frame = %u bytes on the wire\n", flen);
			check("six entries per frame stay under the group-broadcast payload", flen <= 80);
			check("six entries parse", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_EMPTY && cueN == 6);
		}
	}

	printf("=== report encodes every field and decodes with the same table ===\n");
	{
		unsigned char buf[MOES_FX_REPORT_MAX_LEN];
		moes_fxReport_t st0 = { 12, 80, MOES_FX_HUE_FOLLOW, 100, 7, 19, 254, 1, 5000, 35, 2, 900, 0x8005 };
		moes_fxFrame_t back;
		unsigned int n = moes_fxWireReportBuild(buf, sizeof buf, 0x1234, &st0);
		const unsigned int only = 2u * (4u + 2u);   /* cue_count and cue_slots, the two in it that nobody may write */

		printf("  full report = %u bytes\n", n);
		check("report builds", n > 0);
		check("report fits an unfragmented unicast (<= 80 bytes of ZCL payload)", n <= 80);
		check("seq is first, big-endian", buf[0] == 0x12 && buf[1] == 0x34);
		/* Everything but the last two is a datapoint the parser knows, so the
		 * report must parse back through the same code path with the same values. */
		st = moes_fxWireParse(buf, n - only, EF_MAX, &back, cueFn, NULL, &err);
		check("report parses back", st == MOES_FXW_OK);
		check("effect round-trips", back.effect == 12);
		check("speed round-trips", back.speed == 80);
		check("follow hue reports as 360 and parses back as follow", back.hue == MOES_FX_HUE_FOLLOW);
		check("index round-trips", back.index == 7);
		check("spread round-trips", back.spread == 19);
		check("level round-trips", back.level == 254);
		check("takeover round-trips", back.takeover == 1);
		check("duration round-trips", back.duration == 5000);
		check("density round-trips", back.density == 35);
		check("cue_run round-trips", back.cueRun == 2);
		check("cue_count, two bytes since build 50",
			  buf[n - 12] == MOES_DP_CUE_COUNT && buf[n - 10] == 0 && buf[n - 9] == 2 && ((buf[n - 8] << 8) | buf[n - 7]) == 900);
		check("and cue_slots, the same", buf[n - 6] == MOES_DP_CUE_SLOTS && buf[n - 5] == MOES_DPT_BITMAP &&
			  buf[n - 4] == 0 && buf[n - 3] == 2 && ((buf[n - 2] << 8) | buf[n - 1]) == 0x8005);
		check("too small a buffer yields 0, never a truncated report", moes_fxWireReportBuild(buf, 40, 0, &st0) == 0);
		st0.hue = 220;
		n = moes_fxWireReportBuild(buf, sizeof buf, 1, &st0);
		st = moes_fxWireParse(buf, n - only, EF_MAX, &back, cueFn, NULL, &err);
		check("explicit hue round-trips", st == MOES_FXW_OK && back.hue == 220);
	}

	printf("=== build 43: stored shows - save/recall datapoints ===\n");
	{
		fstart(40); fvalue(MOES_DP_CUE_SAVE, 2);
		pst = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("cue_save 2 parses OK", pst == MOES_FXW_OK && f.present == MOES_FXF_CUE_SAVE && f.cueSave == 2);

		fstart(41); fvalue(MOES_DP_CUE_RECALL, 1); fenum(MOES_DP_CUE_RUN, 1);
		pst = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("recall + run in one frame parses OK", pst == MOES_FXW_OK && f.present == (MOES_FXF_CUE_RECALL | MOES_FXF_CUE_RUN) && f.cueRecall == 1 && f.cueRun == 1);
		check("recall + run fits one group frame", flen <= 76);

		fstart(42); fvalue(MOES_DP_CUE_SAVE, 16);
		pst = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("slot 16 is INVALID (sixteen slots, 0..15)", pst == MOES_FXW_INVALID);

		fstart(43); fvalue(MOES_DP_CUE_SAVE, 0); fvalue(MOES_DP_CUE_RECALL, 1);
		pst = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("save and recall together are INVALID", pst == MOES_FXW_INVALID);
	}

	printf("=== build 45: new datapoints, their limits, and why a frame was refused ===\n");
	{
		static const struct { unsigned char dp; unsigned int ok, bad; } limit[] = {
			{ MOES_DP_DIMMER, 100, 101 }, { MOES_DP_POSITION, 86400000, 86400001 }, { MOES_DP_CUE_ERASE, 15, 16 }, { MOES_DP_COLOUR_FADE, 65535, 65536 },
			{ MOES_DP_STYLE, 3, 4 }, { MOES_DP_CUE_RUN, 4, 5 }, { MOES_DP_STROBE, 0xFE640FA0u, 0xFE650FA0u },
			{ MOES_DP_STROBE, 0, 0xFF320FA0u }, { MOES_DP_SPEED, 1, 0 }, { MOES_DP_SPREAD, 359, 360 },
		};
		static const unsigned char reportOnly[] = { MOES_DP_CUE_COUNT, MOES_DP_CUE_SLOTS, MOES_DP_CUE_CRC, MOES_DP_SLOT_CRCS, MOES_DP_ERROR, 0x6D, 0x8C };
		unsigned int i;

		for(i = 0; i < sizeof limit / sizeof limit[0]; i++){
			fstart(50); fvalue(limit[i].dp, limit[i].ok);
			st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
			check("the largest good value is accepted, with no error", st == MOES_FXW_OK && err.reason == MOES_FXE_NONE && err.dp == 0);
			fstart(51); fenum(MOES_DP_EFFECT, 2); fvalue(limit[i].dp, limit[i].bad);
			st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
			check("one beyond is refused, and the error names the datapoint",
				  st == MOES_FXW_INVALID && err.reason == MOES_FXE_VALUE && err.dp == limit[i].dp);
		}
		for(i = 0; i < sizeof reportOnly; i++){
			fstart(52); fvalue(reportOnly[i], 0);
			st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
			check("an id nobody may write is refused as unknown", st == MOES_FXW_INVALID && err.reason == MOES_FXE_UNKNOWN && err.dp == reportOnly[i]);
		}

		fstart(53); fvalue(MOES_DP_STROBE, 0xC8501388u); fvalue(MOES_DP_SEED, 0xDEADBEEFu); fvalue(MOES_DP_DIMMER, 20);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("strobe is level, speed, ms", st == MOES_FXW_OK && f.strobeLevel == 200 && f.strobeSpeed == 80 && f.strobeMs == 5000);
		check("all 32 bits of a seed arrive", f.seed == 0xDEADBEEFu && f.dimmer == 20);
		check("none of them is an action", (f.present & MOES_FXF_ACTIONS) == 0);

		fstart(54); fvalue(MOES_DP_SPEED, 50);
		st = moes_fxWireParse(frame, flen - 1, EF_MAX, &f, cueFn, NULL, &err);
		check("a cut frame says malformed", st == MOES_FXW_MALFORMED && err.reason == MOES_FXE_MALFORMED);
		fstart(55); fvalue(MOES_DP_CUE_SAVE, 0); fvalue(MOES_DP_CUE_RECALL, 1);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("save with recall names cue_save", st == MOES_FXW_INVALID && err.reason == MOES_FXE_VALUE && err.dp == MOES_DP_CUE_SAVE);

		/* a complete start of a stored show, everything new included */
		fstart(56); fvalue(MOES_DP_DELAY, 1500); fvalue(MOES_DP_SEED, 12345); fvalue(MOES_DP_DIMMER, 20);
		fvalue(MOES_DP_CUE_RECALL, 0); fvalue(MOES_DP_POSITION, 0); fenum(MOES_DP_TAKEOVER, 1); fenum(MOES_DP_CUE_RUN, 1);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("a whole start fits one group frame", st == MOES_FXW_OK && flen <= 76);
	}

	printf("=== build 45: list entries that set a datapoint or draw lamps ===\n");
	{
		static const unsigned char settable[] = {
			MOES_DP_SPEED, MOES_DP_PHASE, MOES_DP_HUE, MOES_DP_SAT, MOES_DP_SPREAD, MOES_DP_LEVEL, MOES_DP_DURATION,
			MOES_DP_TAKEOVER, MOES_DP_DENSITY, MOES_DP_STROBE, MOES_DP_COLOUR_FADE, MOES_DP_STYLE,
		};
		unsigned char w[MOES_FX_CUE_WIRE_LEN] = { 0x12, 0x34, MOES_FX_CUE_KIND_SET, 0, 0, 0, 0, 1, 0 };
		unsigned char raw[1 + 2 * MOES_FX_CUE_WIRE_LEN];
		moes_fxDraw_t d;
		unsigned int dp, i, known;

		for(dp = 0; dp < 256u; dp++){
			for(known = i = 0; i < sizeof settable; i++){ known |= (settable[i] == dp); }
			w[3] = (unsigned char)dp;
			if((moes_fxCueValid(w, EF_MAX) != 0) != (known != 0)){
				printf("  datapoint 0x%02X\n", dp);
				check("a list may set exactly the listed datapoints", 0);
			}
		}
		w[3] = MOES_DP_SPREAD; w[6] = 0x01; w[7] = 0x67;
		check("the value is four bytes, big-endian", moes_fxCueSet(w, EF_MAX, &f) && f.present == MOES_FXF_SPREAD && f.spread == 359);
		w[7] = 0x68;
		check("a value out of range spoils the entry", !moes_fxCueValid(w, EF_MAX));

		w[2] = MOES_FX_CUE_KIND_DRAW; w[3] = 6; w[4] = 18; w[5] = 0x12; w[6] = 7; w[7] = 9; w[8] = 0;
		check("a draw decodes", moes_fxCueDraw(w, &d) && d.first == 6 && d.last == 18 && d.min == 1 && d.max == 2 &&
			  d.number == 7 && d.time100 == 9 && d.speed == 0);
		w[5] = 0x21; check("no draw with more at least than at most", !moes_fxCueValid(w, EF_MAX));
		w[5] = 0x00; check("no draw of nobody", !moes_fxCueValid(w, EF_MAX));
		w[5] = 0x0F; check("no draw of more lamps than there are", !moes_fxCueValid(w, EF_MAX));
		w[5] = 0x0D; check("all of them is fine", moes_fxCueValid(w, EF_MAX));
		w[7] = 0;    check("no draw of no time", !moes_fxCueValid(w, EF_MAX));
		w[7] = 9; w[8] = 101; check("no draw at speed 101", !moes_fxCueValid(w, EF_MAX));
		w[8] = 100; w[3] = 19; check("no draw from a range that is upside down", !moes_fxCueValid(w, EF_MAX));
		w[3] = 0; w[4] = 255; check("no draw of 255, which is no index", !moes_fxCueValid(w, EF_MAX));

		raw[0] = 10;
		cueEntry(raw + 1, 0, 12, 80, 220, 100, 254, 0);
		cueEntry(raw + 10, 100, 12, 101, 220, 100, 254, 0);
		cueCalls = 0;
		fstart(60); fdp(MOES_DP_CUE_LOAD, MOES_DPT_RAW, raw, sizeof raw);
		st = moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err);
		check("a bad entry refuses the upload before anything is stored", st == MOES_FXW_INVALID && cueCalls == 0);
		check("and the error names it", err.reason == MOES_FXE_CUE && err.dp == MOES_DP_CUE_LOAD && err.detail == 11);
	}

	printf("=== build 50: long lists, erasing, and the clock ===\n");
	{
		unsigned char raw[2 + 7 * MOES_FX_CUE_WIRE_LEN], w[MOES_FX_CUE_WIRE_LEN];
		unsigned char slot = 99;
		unsigned int i;
		static const struct { unsigned char w[MOES_FX_CUE_WIRE_LEN]; int ok, next; } clock[] = {
			{ { 0xFF, 0xFF, 0xFC, 0, 0, 0, 0, 0, 0 }, 1, 0 }, { { 0, 0, 0xFC, 1, 0, 0, 0, 0, 0 }, 1, 1 }, { { 0, 0, 0xFC, 1, 0, 0, 0, 15, 0 }, 1, 1 },
			{ { 0, 0, 0xFC, 1, 0, 0, 0, 16, 0 }, 0, 1 }, { { 0, 0, 0xFC, 1, 1, 0, 0, 1, 0 }, 0, 1 }, { { 0, 0, 0xFC, 0, 0, 0, 0, 1, 0 }, 0, 0 },
			{ { 0, 0, 0xFC, 2, 0, 0, 0, 0, 0 }, 0, 0 }, { { 0, 0, 0xFC, 0, 0, 0, 0, 0, 1 }, 0, 0 }, { { 0, 0, 0xFB, 0, 0, 0, 0, 0, 0 }, 0, 0 },
		};

		memset(raw, 0, sizeof raw);
		raw[0] = 893 >> 8; raw[1] = 893 & 255;
		fstart(70); fdp(MOES_DP_CUE_LOAD16, MOES_DPT_RAW, raw, sizeof raw);
		printf("  seven entries with a two-byte start = %u bytes on the wire\n", flen);
		check("seven entries stay under the group-broadcast payload", flen <= 76);
		check("up to entry 899", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_EMPTY && cueStart == 893 && cueN == 7);
		cueCalls = 0;
		raw[1]++;
		fstart(71); fdp(MOES_DP_CUE_LOAD16, MOES_DPT_RAW, raw, sizeof raw);
		check("and no further", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID && cueCalls == 0 && err.dp == MOES_DP_CUE_LOAD16);
		raw[0] = raw[1] = 0xFF;
		fstart(72); fdp(MOES_DP_CUE_LOAD16, MOES_DPT_RAW, raw, sizeof raw);
		check("nor round the end of the count", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID && cueCalls == 0);
		raw[0] = raw[1] = 0;
		for(i = 0; i < 1 + MOES_FX_CUE_WIRE_LEN; i++){
			fstart(73); fdp(MOES_DP_CUE_LOAD16, MOES_DPT_RAW, raw, i);
			if(moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_EMPTY || cueCalls){ check("no part of an entry", 0); }
		}
		raw[0] = 700 >> 8; raw[1] = 700 & 255;
		cueEntry(raw + 2 + 9, 0, 99, 1, 0, 0, 0, 0);
		fstart(74); fdp(MOES_DP_CUE_LOAD16, MOES_DPT_RAW, raw, sizeof raw);
		check("a bad entry is named with all of its number", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_INVALID &&
			  err.reason == MOES_FXE_CUE && err.dp == MOES_DP_CUE_LOAD16 && err.detail == 701);

		fstart(75); fvalue(MOES_DP_CUE_ERASE, 7);
		check("an erase", moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_OK && f.present == MOES_FXF_CUE_ERASE && f.cueErase == 7);
		for(i = 1; i < 8; i++){
			fstart(76);
			if(i & 1){ fvalue(MOES_DP_CUE_ERASE, 1); }
			if(i & 2){ fvalue(MOES_DP_CUE_SAVE, 1); }
			if(i & 4){ fvalue(MOES_DP_CUE_RECALL, 1); }
			check("one of save, recall and erase, never two",
				  (moes_fxWireParse(frame, flen, EF_MAX, &f, cueFn, NULL, &err) == MOES_FXW_OK) == (i == 1 || i == 2 || i == 4));
		}

		for(i = 0; i < sizeof clock / sizeof clock[0]; i++){
			slot = 99;
			if((moes_fxCueValid(clock[i].w, EF_MAX) != 0) != clock[i].ok || (moes_fxCueNext(clock[i].w, &slot) != 0) != clock[i].next ||
			   (clock[i].next && slot != clock[i].w[7])){
				printf("  clock entry %u\n", i);
				check("the clock entries", 0);
			}
		}
		{
			unsigned char list[4 * MOES_FX_CUE_WIRE_LEN];
			cueEntry(list, 0, 14, 50, 0, 100, 254, 0);
			memcpy(list + 9, clock[0].w, 9);                      /* 65535: zero */
			memcpy(list + 18, clock[0].w, 9);                     /* and once more */
			cueEntry(list + 27, 1000, 0, 0, 0xFFFF, 0xFF, 0xFF, 0);
			check("the length counts every start of the clock", moes_fxCueLength(list, 4) == 2 * 65535 + 1000);
			check("a list that ends with one", moes_fxCueLength(list, 3) == 2 * 65535);
			check("an ordinary one", moes_fxCueLength(list, 1) == 0 && moes_fxCueLength(list + 27, 1) == 1000 && moes_fxCueLength(list, 0) == 0);
			memcpy(list + 18, clock[1].w, 9);
			check("one that goes on has none", moes_fxCueLength(list, 4) == 0 && moes_fxCueLength(list, 3) == 0);
		}
		cueEntry(w, 5, 14, 50, 0, 100, 254, 0);
		check("an ordinary entry goes on nowhere", !moes_fxCueNext(w, &slot));
	}

	printf("=== build 45: checksum and the second report; build 50: the third ===\n");
	{
		moes_fxReport2_t r = { 0x01020304u, 90, 1500, 20, 3, { MOES_FXE_INCOMPLETE, 0, 700 } };
		static const unsigned int crcs[MOES_FX_CUE_SLOTS] = { 0x11121314u, 0, 0x31323334u, [15] = 0xF1F2F3F4u };
		static const unsigned char want[] = {
			0x12, 0x34,
			MOES_DP_CUE_CRC, 2, 0, 4, 1, 2, 3, 4,
			MOES_DP_DIMMER, 2, 0, 1, 20,
			MOES_DP_COLOUR_FADE, 2, 0, 2, 0x05, 0xDC,
			MOES_DP_STYLE, 5, 0, 1, 3,
			MOES_DP_ERROR, 0, 0, 4, MOES_FXE_INCOMPLETE, 0, 700 & 255, 700 >> 8,
			MOES_DP_PHASE, 2, 0, 2, 0, 90,
		};
		static const unsigned char want3[2 + 4 + 64] = {
			0x12, 0x35,
			MOES_DP_SLOT_CRCS, 0, 0, 64, 0x11, 0x12, 0x13, 0x14, 0, 0, 0, 0, 0x31, 0x32, 0x33, 0x34, [66] = 0xF1, 0xF2, 0xF3, 0xF4,
		};
		unsigned char buf[MOES_FX_REPORT_MAX_LEN];

		check("CRC-32 is the common one", moes_fxCrc32((const unsigned char *)"123456789", 9) == 0xCBF43926u);
		check("of nothing it is 0", moes_fxCrc32((const unsigned char *)"", 0) == 0);
		check("the second report, byte for byte",
			  moes_fxWireReport2Build(buf, sizeof buf, 0x1234, &r) == sizeof want && !memcmp(buf, want, sizeof want));
		check("it needs its whole length", moes_fxWireReport2Build(buf, sizeof want - 1, 0, &r) == 0 &&
			  moes_fxWireReport2Build(buf, sizeof want, 0, &r) == sizeof want);
		check("the third report, byte for byte",
			  moes_fxWireReport3Build(buf, sizeof buf, 0x1235, crcs) == sizeof want3 && !memcmp(buf, want3, sizeof want3));
		check("it needs its whole length too", moes_fxWireReport3Build(buf, sizeof want3 - 1, 0, crcs) == 0 &&
			  moes_fxWireReport3Build(buf, sizeof want3, 0, crcs) == sizeof want3);
	}

	if(failures){
		printf("\n%d FAILING check(s)\n", failures);
		return 1;
	}
	printf("\nall wire-format checks passed (real moes_fxwire.c)\n");
	return 0;
}
