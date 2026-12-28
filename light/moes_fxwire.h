/********************************************************************************************************
 * @file    moes_fxwire.h
 *
 * @brief   Light-show wire format on the Tuya manufacturer cluster (0xEF00),
 *          deliberately free of SDK, ZCL and hardware dependencies so the exact
 *          parser and report encoder the firmware runs execute on the host
 *          (tools/fxwire_hosttest). Build 36.
 *
 * A Tuya datapoint frame is
 *
 *     seq u16 BE, then one or more of: dp u8, type u8, len u16 BE, data[len]
 *
 * zigbee-herdsman's writeListTuyaDataPointValues() emits exactly that, and its
 * sendDataPoints() will carry SEVERAL datapoints in ONE frame. Build 27-35 read
 * only the first. Build 36 reads them all and applies the frame as a unit, so a
 * single group broadcast can say "in 400 ms, start explode at speed 100, hue 30,
 * level 254" and every member schedules the same moment. That is what turns a
 * cue from three or four frames on a ~1.55 frame/s transport into one.
 *
 * DATAPOINTS (0x6E-0x72 unchanged since build 27; 0x73+ new in build 36)
 *
 *   0x6E effect     enum   0..MOES_EF_MAX-1, 0 = stop (releases the output AND
 *                          aborts a running cue list)
 *   0x6F speed      value  1..100
 *   0x70 phase      value  0..359 degrees, this fixture's own timeline offset
 *   0x71 hue        value  0..359 degrees; >= 360 = follow the fixture's colour
 *   0x72 saturation value  0..100 percent
 *   0x73 index      value  0..254 fixture index, 255 = none. PERSISTED in NV.
 *   0x74 spread     value  0..359 degrees of extra phase per index step
 *   0x75 level      value  0..254 show brightness; 255 = follow the fixture
 *   0x76 fade       value  ms, ramp for a level carried in the same frame
 *   0x77 delay      value  ms, defer THIS WHOLE FRAME (0 = now)
 *   0x78 duration   value  ms an effect runs before stopping itself, 0 = forever
 *   0x79 takeover   enum   0 = a ZCL command stops the effect, 1 = it persists
 *   0x7A density    value  0 = auto (from speed), 1..100 percent of burst slots
 *   0x7B cue_load   raw    [start u8][entry x N], entry = MOES_FX_CUE_WIRE_LEN
 *                          bytes, applied at once (never deferred)
 *   0x7C cue_run    enum   0 = abort + stop, 1 = run once, 2 = loop; build 45:
 *                          3, 4 = the same for a lamp that is not running its
 *                          list, and nothing at all for one that is (join late)
 *   0x7D cue_count  value  report only
 *   0x7E cue_save   value  0..15, up to build 48 0..3 (build 43): store the
 *                          complete RAM cue list in flash slot n; survives power
 *                          cuts
 *   0x7F cue_recall value  the same slots (build 43): load flash slot n into the
 *                          RAM cue list (stops a running list). Combine with
 *                          cue_run in one frame to recall and start a stored show
 *                          together. save and recall in the same frame is rejected.
 *   0x80 cue_slots  bitmap report only (build 43): bit n = slot n holds a show;
 *                          two bytes from build 50
 *
 *   Build 45. The four marked * go back to their defaults when a show ends.
 *   0x81 strobe     value  [level u8][speed u8][ms u16]: strobe white for ms over
 *                          whatever the show draws; the list runs on underneath.
 *                          speed 0 = the lamp picks one, level* 0 = as set before
 *                          (254), ms 0 = end a running one
 *   0x82 dimmer*    value  0..100, scales everything a show draws. 0 = invisible.
 *                          Cue entries cannot change it
 *   0x83 seed       value  u32, what the draws in a cue list are made from; the
 *                          same on every lamp, new for every run
 *   0x84 cue_crc    value  report only: CRC-32 of the loaded cue list's entries
 *   0x85 slot_crcs  raw    report only: the same for the stored shows, u32 each,
 *                          4 of them, from build 50 all 16
 *   0x86 position   value  ms into the show, with cue_run: start there. Up to
 *                          65535, from build 50 up to a day
 *   0x87 colour_fade* value ms every change of hue or saturation takes, 0 = none
 *   0x88 style*     bitmap MOES_FX_STYLE_*
 *   0x89 error      raw    report only: why the last frame was refused,
 *                          [reason u8][datapoint u8][detail u8], MOES_FXE_*;
 *                          from build 50 a fourth byte, the high half of detail
 *
 *   Build 50: 900 entries instead of 64, 16 slots instead of 4, and shows of any
 *   length (see the "clock" kind of cue entry below).
 *   0x8A cue_load16 raw    [start u16 BE][entry x N]: 0x7B for the entries it
 *                          cannot count to
 *   0x8B cue_erase  value  0..15: empty flash slot n. Not together with save or
 *                          recall
 *
 * A frame is atomic: one bad value rejects the whole frame and nothing in it is
 * applied, so a show can never half-land. Unknown datapoint ids are rejected
 * too - a converter newer than the firmware fails loudly rather than partially.
 * So never send a new datapoint to a group that still has an older build in it.
 *
 * Everything the chip sends back (dataReport, command 0x02, same layout) uses
 * the same datapoint ids, so zigbee2mqtt's tuya.fz.datapoints decodes it with
 * one table.
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define MOES_DP_EFFECT      0x6E
#define MOES_DP_SPEED       0x6F
#define MOES_DP_PHASE       0x70
#define MOES_DP_HUE         0x71
#define MOES_DP_SAT         0x72
#define MOES_DP_INDEX       0x73
#define MOES_DP_SPREAD      0x74
#define MOES_DP_LEVEL       0x75
#define MOES_DP_FADE        0x76
#define MOES_DP_DELAY       0x77
#define MOES_DP_DURATION    0x78
#define MOES_DP_TAKEOVER    0x79
#define MOES_DP_DENSITY     0x7A
#define MOES_DP_CUE_LOAD    0x7B
#define MOES_DP_CUE_RUN     0x7C
#define MOES_DP_CUE_COUNT   0x7D
/* Build 43: stored shows. */
#define MOES_DP_CUE_SAVE    0x7E
#define MOES_DP_CUE_RECALL  0x7F
#define MOES_DP_CUE_SLOTS   0x80
#define MOES_FX_CUE_SLOTS   16u  /* build 50; 4 before */
/* Build 45. */
#define MOES_DP_STROBE      0x81
#define MOES_DP_DIMMER      0x82
#define MOES_DP_SEED        0x83
#define MOES_DP_CUE_CRC     0x84
#define MOES_DP_SLOT_CRCS   0x85
#define MOES_DP_POSITION    0x86
#define MOES_DP_COLOUR_FADE 0x87
#define MOES_DP_STYLE       0x88
#define MOES_DP_ERROR       0x89
/* Build 50. */
#define MOES_DP_CUE_LOAD16  0x8A
#define MOES_DP_CUE_ERASE   0x8B

/* style bits */
#define MOES_FX_STYLE_KEEP_COLOUR  0x01u  /* chase, color_step, snow and wave stay on the show's colour */
#define MOES_FX_STYLE_BRIGHT       0x02u  /* show colours from all five LEDs, as bright as they get */
#define MOES_FX_STYLE_ALL          0x03u

/* Why a frame was refused. */
#define MOES_FXE_NONE        0u
#define MOES_FXE_MALFORMED   1u
#define MOES_FXE_UNKNOWN     2u   /* a datapoint this build does not know */
#define MOES_FXE_VALUE       3u   /* a value out of range */
#define MOES_FXE_CUE         4u   /* a bad cue entry; detail = its number */
#define MOES_FXE_INCOMPLETE  5u   /* no list, or one with a gap; detail = first missing entry */
#define MOES_FXE_SLOT_EMPTY  6u   /* detail = slot */
#define MOES_FXE_FLASH       7u   /* a stored show could not be written or read; detail = slot */
#define MOES_FXE_BUSY        8u   /* no timer free */

/* Tuya datapoint payload types. */
#define MOES_DPT_RAW        0
#define MOES_DPT_BOOL       1
#define MOES_DPT_VALUE      2
#define MOES_DPT_STRING     3
#define MOES_DPT_ENUM       4
#define MOES_DPT_BITMAP     5

/* Tuya cluster command ids. */
#define MOES_TUYA_CMD_DATA_REQUEST   0x00
#define MOES_TUYA_CMD_DATA_RESPONSE  0x01
#define MOES_TUYA_CMD_DATA_REPORT    0x02
#define MOES_TUYA_CMD_DATA_QUERY     0x03

/* Sentinels. "Follow" means take the value from the fixture's own ZCL state. */
#define MOES_FX_HUE_FOLLOW   0xFFFFu   /* wire: any hue >= 360 */
#define MOES_FX_HUE_WIRE_FOLLOW 360u   /* what a report says for follow */
#define MOES_FX_LEVEL_FOLLOW 0xFFu
#define MOES_FX_INDEX_NONE   0xFFu
#define MOES_FX_KEEP8        0xFFu     /* cue entry: leave this parameter alone */
#define MOES_FX_KEEP16       0xFFFFu

/* Which datapoints a parsed frame carries. */
#define MOES_FXF_EFFECT     (1u << 0)
#define MOES_FXF_SPEED      (1u << 1)
#define MOES_FXF_PHASE      (1u << 2)
#define MOES_FXF_HUE        (1u << 3)
#define MOES_FXF_SAT        (1u << 4)
#define MOES_FXF_INDEX      (1u << 5)
#define MOES_FXF_SPREAD     (1u << 6)
#define MOES_FXF_LEVEL      (1u << 7)
#define MOES_FXF_FADE       (1u << 8)
#define MOES_FXF_DELAY      (1u << 9)
#define MOES_FXF_DURATION   (1u << 10)
#define MOES_FXF_TAKEOVER   (1u << 11)
#define MOES_FXF_DENSITY    (1u << 12)
#define MOES_FXF_CUE_RUN    (1u << 13)
#define MOES_FXF_CUE_SAVE   (1u << 14)
#define MOES_FXF_CUE_RECALL (1u << 15)
#define MOES_FXF_STROBE     (1u << 16)
#define MOES_FXF_DIMMER     (1u << 17)
#define MOES_FXF_SEED       (1u << 18)
#define MOES_FXF_POSITION   (1u << 19)
#define MOES_FXF_COLOUR_FADE (1u << 20)
#define MOES_FXF_STYLE      (1u << 21)
#define MOES_FXF_CUE_ERASE  (1u << 22)

/* What starts, stops or replaces a show, as opposed to a setting. */
#define MOES_FXF_ACTIONS    (MOES_FXF_EFFECT | MOES_FXF_CUE_RUN | MOES_FXF_CUE_RECALL)
/* What a cue entry of the "set" kind may carry. */
#define MOES_FXF_CUE_SETS   (MOES_FXF_SPEED | MOES_FXF_PHASE | MOES_FXF_HUE | MOES_FXF_SAT | MOES_FXF_SPREAD | \
                             MOES_FXF_LEVEL | MOES_FXF_DURATION | MOES_FXF_TAKEOVER | MOES_FXF_DENSITY | \
                             MOES_FXF_STROBE | MOES_FXF_COLOUR_FADE | MOES_FXF_STYLE)

/* The longest a show can be entered at: a day. */
#define MOES_FX_POSITION_MAX  86400000u

typedef struct {
	unsigned int   present;      /* MOES_FXF_* bits */
	unsigned int   seed;
	unsigned int   position;
	unsigned short strobeMs;
	unsigned char  strobeSpeed;  /* 1..100, 0 = the lamp picks one */
	unsigned char  strobeLevel;  /* 1..254, 0 = keep */
	unsigned short colourFade;
	unsigned char  dimmer;
	unsigned char  style;
	unsigned char  effect;
	unsigned char  speed;
	unsigned short phase;
	unsigned short spread;
	unsigned char  index;
	unsigned short hue;          /* 0..359 or MOES_FX_HUE_FOLLOW */
	unsigned char  sat;
	unsigned char  level;        /* 0..254 or MOES_FX_LEVEL_FOLLOW */
	unsigned short fade;
	unsigned short delay;
	unsigned short duration;
	unsigned char  takeover;
	unsigned char  density;
	unsigned char  cueRun;
	unsigned char  cueSave;      /* build 43: flash slot to store the list in */
	unsigned char  cueRecall;    /* build 43: flash slot to load the list from */
	unsigned char  cueErase;     /* build 50: flash slot to empty */
} moes_fxFrame_t;

/*
 * One cue-list entry, 9 bytes on the wire, all big-endian:
 *
 *     t u16 | effect u8 | speed u8 | hue u16 | sat u8 | level u8 | fade u8
 *
 * t is ms from the start of the sequence. effect 0xFF, speed 0, hue 0xFFFF,
 * sat 0xFF and level 0xFF mean "keep what is set". effect 0 releases the output
 * (the sequence carries on). fade is in 100 ms units and ramps the level. hue
 * >= 360 (other than 0xFFFF) means follow.
 *
 * Build 45, two more kinds, told apart by the effect byte. Older builds refuse
 * them, so a list that needs them never half-works there.
 *
 *     t u16 | 0xFE | dp u8 | value u32 | 0          set one datapoint
 *     t u16 | 0xFD | first u8 | last u8 | count u8 | number u8 | time u8 | speed u8
 *
 * The second is a draw: of the lamps with an index from first to last, between
 * count >> 4 and count & 15 strobe white for time x 100 ms. Every lamp works out
 * the same draw from the show's seed and the draw's number, so no message is
 * needed and the number of lamps is exact. See moes_fxDrawPicked().
 *
 * Build 50, one more. It moves the clock that t counts on, so that two bytes of
 * it do for a show of any length:
 *
 *     t u16 | 0xFC | what u8 | value u32 | 0
 *
 * what 0: the clock starts at zero here, at this entry's t, and the entries that
 * follow count from here. value must be 0. what 1: the show goes on with the list
 * in flash slot `value`, whose entries count from here as well. No message is
 * needed for either, so all lamps of a room stay together. An entry behind that
 * one is never reached. If the slot is empty the show ends there. A show that was
 * started as a loop repeats the list it is in when a list ends; one whose last
 * list goes on to the first goes round all of them.
 */
typedef struct {
	unsigned short tMs;
	unsigned char  effect;
	unsigned char  speed;
	unsigned short hue;
	unsigned char  sat;
	unsigned char  level;
	unsigned char  fade;
} moes_fxCue_t;

#define MOES_FX_CUE_WIRE_LEN  9u
#define MOES_FX_CUE_MAX       900u  /* build 50; 64 from build 45, 32 before */
#define MOES_FX_CUE_KIND_SET  0xFEu
#define MOES_FX_CUE_KIND_DRAW 0xFDu
#define MOES_FX_CUE_KIND_CLOCK 0xFCu
/* what a clock entry does */
#define MOES_FX_CLOCK_ZERO    0u
#define MOES_FX_CLOCK_NEXT    1u

typedef struct {
	unsigned char first, last;   /* lamp indices */
	unsigned char min, max;      /* how many of them */
	unsigned char number;        /* 0, 1, 2 ... in the course of a show */
	unsigned char time100;       /* strobe that long, in 100 ms */
	unsigned char speed;         /* 1..100, 0 = the lamp picks one */
} moes_fxDraw_t;

typedef struct {
	unsigned char reason;        /* MOES_FXE_* */
	unsigned char dp;            /* the datapoint it is about, 0 = none */
	unsigned short detail;
} moes_fxError_t;

typedef enum {
	MOES_FXW_OK = 0,
	MOES_FXW_MALFORMED,   /* structure does not parse: reject as malformed */
	MOES_FXW_INVALID,     /* parsed, but a value or id is not acceptable */
	MOES_FXW_EMPTY        /* parsed, nothing to apply (e.g. only a cue load) */
} moes_fxWireStatus_e;

/* Called during parsing for every cue_load datapoint. Return non-zero to
 * accept, zero to reject the frame. `entries` points at n wire entries. */
typedef int (*moes_fxCueLoadFn)(void *ctx, unsigned short start,
                                const unsigned char *entries, unsigned char n);

/* Parse a dataRequest/dataResponse payload. `effectMax` is MOES_EF_MAX. On
 * MOES_FXW_OK or MOES_FXW_EMPTY `out` is fully populated; on any other status
 * nothing in `out` may be used and `err` says why. Cue loads are handed to
 * `cueFn` as they are met (NULL rejects them). */
moes_fxWireStatus_e moes_fxWireParse(const unsigned char *payload, unsigned int len,
                                     unsigned char effectMax, moes_fxFrame_t *out,
                                     moes_fxCueLoadFn cueFn, void *cueCtx, moes_fxError_t *err);

/* Decode one wire entry of the ordinary kind. */
void moes_fxCueDecode(const unsigned char *wire, moes_fxCue_t *out);

/* Decode a "set" entry into a frame with that one datapoint. 0 = it names one a
 * cue may not set, or a bad value. */
int moes_fxCueSet(const unsigned char *wire, unsigned char effectMax, moes_fxFrame_t *out);

/* Decode a draw. 0 = it makes no sense. */
int moes_fxCueDraw(const unsigned char *wire, moes_fxDraw_t *out);

/* Does this entry, a valid one, go on to another list? Then *slot says which. */
int moes_fxCueNext(const unsigned char *wire, unsigned char *slot);

/* How long a list runs, with every start of the clock in it: the time of its last
 * entry. 0 when it goes on to another list instead of ending. */
unsigned int moes_fxCueLength(const unsigned char *entries, unsigned int count);

/* Would the engine accept this entry? */
int moes_fxCueValid(const unsigned char *wire, unsigned char effectMax);

/* CRC-32 as in zlib, over n bytes. */
unsigned int moes_fxCrc32(const unsigned char *p, unsigned int n);

/* Everything a report carries. */
typedef struct {
	unsigned char  effect;
	unsigned char  speed;
	unsigned short hue;       /* MOES_FX_HUE_FOLLOW reports as 360 */
	unsigned char  sat;
	unsigned char  index;
	unsigned short spread;
	unsigned char  level;
	unsigned char  takeover;
	unsigned short duration;
	unsigned char  density;
	unsigned char  cueRun;
	unsigned short cueCount;
	unsigned short cueSlots;  /* bit n = flash slot n holds a show */
} moes_fxReport_t;

/* Worst-case encoded size of moes_fxWireReportBuild(). */
#define MOES_FX_REPORT_MAX_LEN  80u

/* Encode a dataReport payload (seq + datapoints). Returns the byte count, or 0
 * if `cap` is too small. Values are sent as compact 1- or 2-byte "value" types;
 * zigbee-herdsman folds any length big-endian. */
unsigned int moes_fxWireReportBuild(unsigned char *buf, unsigned int cap,
                                    unsigned short seq, const moes_fxReport_t *st);

/* Build 45: what did not fit into the first report. */
typedef struct {
	unsigned int   cueCrc;                      /* 0 = no complete list */
	unsigned short phase;                       /* in the first one up to build 48 */
	unsigned short colourFade;
	unsigned char  dimmer;
	unsigned char  style;
	moes_fxError_t error;
} moes_fxReport2_t;

unsigned int moes_fxWireReport2Build(unsigned char *buf, unsigned int cap,
                                     unsigned short seq, const moes_fxReport2_t *st);

/* Build 50: the checksums of the stored shows fill a report by themselves.
 * 0 = empty. */
unsigned int moes_fxWireReport3Build(unsigned char *buf, unsigned int cap, unsigned short seq,
                                     const unsigned int slotCrc[MOES_FX_CUE_SLOTS]);

#ifdef __cplusplus
}
#endif
