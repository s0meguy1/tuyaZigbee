/********************************************************************************************************
 * @file    light_effects.c
 *
 * @brief   See light_effects.h.
 *
 * Rendering is all integer math. An effect fills in how hard each of the five
 * LEDs is driven (tuyaLightCtrl.h), so the brightness curve and the active-level
 * map apply to shows exactly as they do to normal control. The timing is in moes_fxrate.c, the colours in moes_color.c and the
 * message format in moes_fxwire.c; all three run on the host as they are, and
 * tools/lamp_hosttest runs this file too, inside a pretend lamp.
 *
 * @date    2026
 *******************************************************************************************************/

#if (__PROJECT_TL_DIMMABLE_LIGHT__)

#include "../common/comm_cfg.h"
#include "tl_common.h"
#include "zb_api.h"
#include "zcl_include.h"
#include "tuyaLight.h"
#include "tuyaLightCtrl.h"
#include "moes_dim.h"
#include "moes_flashcfg.h"
#include "moes_fxrate.h"
#include "moes_fxwire.h"
#include "moes_color.h"
#include "moes_nvheal.h"
#include "moes_nvitems.h"
#include "moes_shows.h"
#include "light_effects.h"

/* moes_fxrate.h deliberately does not include the device config, so the tick it
 * assumes when bounding the strobe period is pinned to the real one here - same
 * arrangement tuyaLightCtrl.c uses for the ZCL colour constants. */
typedef char moes_fxTickMustMatch[(MOES_EFFECT_TICK_MS == MOES_FX_TICK_MS) ? 1 : -1];

moes_fx_t g_moesFx;

static ev_timer_event_t *fxTimer = NULL;

/* ------------------------------------------------------------------ */
/* Wall clock.
 *
 * Builds 24-35 advanced the timeline by MOES_EFFECT_TICK_MS per timer callback.
 * The SDK's ev_timer reloads a periodic timer only when its callback runs, so
 * every late callback (routing traffic, an NV write, a report) pushed the
 * whole timeline back by the lateness, on that fixture only. Measured on two
 * porch fixtures: a half-period start stagger had decayed to unison within
 * about five seconds. The engine now counts real system-timer ticks, with the
 * sub-millisecond remainder carried, so a late frame is simply a late frame
 * and the next one lands where it should.
 *
 * Every time below is a value of fxClkMs, and only differences mean anything. */
static u32 fxClkLast;   /* clock_time() at the last update */
static u32 fxClkRem;    /* ticks not yet accounted for in fxClkMs */
static u32 fxClkMs;     /* ms, advances only while the engine timer runs */

static void fxClockUpdate(void)
{
	u32 now = clock_time();
	u32 d = now - fxClkLast;   /* u32 wrap-safe as long as ticks stay under 268 s apart */
	u32 perMs = (u32)S_TIMER_CLOCK_1US * 1000u;

	fxClkLast = now;
	d += fxClkRem;
	fxClkMs += d / perMs;
	fxClkRem = d % perMs;
}

/* ------------------------------------------------------------------ */
/* Run state */
static u32  fxStartMs;     /* when the effect (re)started */
static u32  fxSeed;        /* this lamp's own randomness for burst, new per start */
static bool fxBlackout;    /* takeover policy 1: an OFF landed since the start */
static bool fxShowOn;      /* something has run since the last fxShowOver() */

/* Level fade, from an 8.8 level */
static bool fxFading;
static u16  fxFadeFrom;
static u8   fxFadeTo;
static u32  fxFadeStartMs;
static u16  fxFadeMs;

/* Colour fade, from a colour in 8.8 to whatever is set now */
static bool fxColourFading;
static u16  fxColourFromHue;
static u16  fxColourFromSat;
static u32  fxColourStartMs;
static u16  fxColourMs;

/* The white strobe over it all */
static u16  fxStrobeMs;    /* 0 = none */
static u8   fxStrobeSpeed;
static u32  fxStrobeStartMs;

/* The cue list, kept in wire layout, which is also how it is stored. */
static u8   fxList[MOES_FX_CUE_MAX * MOES_FX_CUE_WIRE_LEN];
static u8   fxListHas[(MOES_FX_CUE_MAX + 7u) / 8u];   /* bit i set once entry i has arrived */
static bool fxListClosed;                     /* it was run, saved or read from flash: a part
                                               * that arrives now belongs to the next list */
static u16  fxCueNext;
static u32  fxCueStartMs;                     /* when the clock of the list was last at zero */

static u16  fxCueSlots;                       /* bit n = slot n holds a show */
static u32  fxSlotCrc[MOES_FX_CUE_SLOTS];

/* ------------------------------------------------------------------ */

static bool fxBusy(void)
{
	return (g_moesFx.effect != MOES_EF_STEADY) || (g_moesFx.cueRun != 0) || (fxStrobeMs != 0);
}

static void fxPassingSettingsReset(void)
{
	g_moesFx.dimmer = 100;
	g_moesFx.style = 0;
	g_moesFx.strobeLevel = 254;
	g_moesFx.colourFade = 0;
}

/* Once nothing runs any more, the settings that belong to one show go, and there
 * is nothing left to keep dark. */
static void fxShowOver(void)
{
	if(fxShowOn && !fxBusy()){
		fxShowOn = FALSE;
		fxBlackout = FALSE;
		fxPassingSettingsReset();
	}
}

/* True when the show level is something other than "follow the fixture".
 * Own-colour effects (fire, explode, ...) scale by the show level only then, so
 * that with nothing set they still render at full from any state, as the show
 * relies on. */
static bool fxLevelExplicit(void)
{
	return fxFading || (g_moesFx.level != MOES_FX_LEVEL_FOLLOW);
}

static bool fxOwnWhite(void);

/* The level the show renders at, in 8.8, on the stock curve. */
static u16 fxLevel(u32 now, bool floorFollow)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();
	u16 v;

	if(fxFading){
		return (u16)moes_fxFade(fxFadeFrom, (u16)fxFadeTo << 8, now - fxFadeStartMs, fxFadeMs);
	}
	if(g_moesFx.level != MOES_FX_LEVEL_FOLLOW){
		return (u16)g_moesFx.level << 8;
	}
	v = pOnOff->onOff ? tuyaLight_levelWiden(pLevel->curLevel) : 0;
	/* The build-25 floor for the colour-following effects, level 32 of the lamp,
	 * kept in follow mode only so that nothing changes for a show that sets no
	 * level. */
	if(floorFollow && v < 0x2000u){
		v = 0x2000u;
	}
	return light_stockOf256(v, (g_moesFx.style & MOES_FX_STYLE_BRIGHT) && fxOwnWhite());
}

/* TRUE while the show follows a fixture that is white. */
static bool fxOwnWhite(void)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	return g_moesFx.hue == MOES_FX_HUE_FOLLOW && pColor->colorMode == ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS;
}

/* What the show's colour is set to, in 8.8. When it follows the fixture, that is
 * the fixture's own ZCL colour: white in colour-temperature mode, where the hue
 * attribute is stale. With the bright style, the tint that white has. */
static void fxColourSet(u16 *h, u16 *s)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	if(g_moesFx.hue != MOES_FX_HUE_FOLLOW){
		*h = (u16)(((u32)g_moesFx.hue * MOES_COLOR_TURN256) / 360u);
		*s = (u16)(((u32)g_moesFx.sat * MOES_COLOR_FULL256) / 100u);
	}else if(!fxOwnWhite()){
		*h = (u16)pColor->currentHue << 8;
		*s = (u16)pColor->currentSaturation << 8;
	}else if(g_moesFx.style & MOES_FX_STYLE_BRIGHT){
		u16 cool, warm;
		temperatureToCW256(pColor->colorTemperatureMireds, MOES_DIM_MAX256, &cool, &warm);
		moes_whiteToHueSat256(warm, h, s);
	}else{
		*h = 0;
		*s = 0;
	}
}

/* The show's colour as it is to be drawn now. */
static void fxColourNow(u32 now, u16 *h, u16 *s)
{
	u32 k = now - fxColourStartMs;
	u16 from, to;

	fxColourSet(h, s);
	if(!fxColourFading){
		return;
	}
	/* White has no hue of its own: it takes the other colour's, so that a fade
	 * from or to white does not wander round the circle. */
	to = *s ? *h : fxColourFromHue;
	from = fxColourFromSat ? fxColourFromHue : to;
	*h = (u16)moes_fxFadeTurn(from, to, MOES_COLOR_TURN256, k, fxColourMs);
	*s = (u16)moes_fxFade(fxColourFromSat, *s, k, fxColourMs);
}

/* Call before hue or saturation change. With a colour fade set, and something
 * to be seen, the change starts from the colour on the LEDs now. */
static void fxColourChange(u32 now)
{
	u16 h, s;

	if(!g_moesFx.colourFade || g_moesFx.effect == MOES_EF_STEADY){
		fxColourFading = FALSE;
		return;
	}
	fxColourNow(now, &h, &s);
	fxColourFromHue = h;
	fxColourFromSat = s;
	fxColourStartMs = now;
	fxColourMs = g_moesFx.colourFade;
	fxColourFading = TRUE;
}

static void fxSetLevel(u8 level, u16 fadeMs, u32 now)
{
	if(level == MOES_FX_LEVEL_FOLLOW || fadeMs == 0){
		fxFading = FALSE;
		g_moesFx.level = level;
		return;
	}
	/* From wherever the show is now - unfloored, so a fade-in from a dark
	 * fixture starts at black. A fade set while nothing runs simply plays from
	 * the moment an effect starts: the clock stands still until then. */
	fxFadeFrom = fxLevel(now, FALSE);
	fxFadeTo = level;
	fxFadeStartMs = now;
	fxFadeMs = fadeMs;
	fxFading = TRUE;
}

/* ------------------------------------------------------------------ */
/* Renderers. They fill in the five drives; 0 is dark. */

/* A colour: from the coloured LEDs alone, as ever, or with the bright style from
 * all five, as the lamp does its own colours. */
static void fxColour(u16 drive[MOES_CHANNELS], u16 h, u16 s, u16 level256)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	if(!(g_moesFx.style & MOES_FX_STYLE_BRIGHT)){
		moes_driveRgb(drive, h, s, level256);
	}else if(fxOwnWhite() && !fxColourFading){
		moes_driveWhite(drive, pColor->colorTemperatureMireds, level256);
	}else{
		moes_driveColour(drive, h, s, level256);
	}
}

/* Timeline with the fixture's phase applied: t plus the phase's share of the
 * effect's own period. Every periodic renderer goes through this, which is
 * what makes one group broadcast a chase. */
static u32 fxPhased(u32 t, u32 period)
{
	u32 ph = moes_fxEffectivePhase(g_moesFx.phase, g_moesFx.index, g_moesFx.spread);
	return t + moes_fxPhaseOffsetMs(period, ph);
}

/* Where in its period an effect is, 0..65535. slowMs = its length at speed 50. */
static u32 fxPlace(u32 t, u32 slowMs)
{
	u32 p = moes_fxPeriodMs(slowMs, g_moesFx.speed);
	return moes_fxShare(fxPhased(t, p) % p, p, 65535u);
}

/* base plus something new between 0 and amp in every frame: flames, shimmer */
static u8 fxNoise(u8 base, u8 amp)
{
	return (u8)(base + ((zb_random() & 0xffu) * amp) / 255u);
}

static void fxRenderEffect(u16 drive[MOES_CHANNELS], u32 now)
{
	u32 t = now - fxStartMs;
	bool keep = (g_moesFx.style & MOES_FX_STYLE_KEEP_COLOUR) != 0;
	bool ownColour = FALSE;    /* ignores the show's colour, and its level unless one is set */
	u32 v = fxLevel(now, TRUE);
	u32 p, at;
	u16 h, s;

	fxColourNow(now, &h, &s);

	switch(g_moesFx.effect){
	case MOES_EF_SOLID:
		/* Build 36: the show colour at the show level, held. */
		fxColour(drive, h, s, v);
		break;

	case MOES_EF_PULSE:
		/* breathe on the show colour */
		fxColour(drive, h, s, (v * moes_fxHump(fxPlace(t, 4000))) / MOES_DIM_MAX256);
		break;

	case MOES_EF_STROBE:
		/* Hard flash, 1 Hz at speed 1 up to 12 Hz at speed 100. Mapped by
		 * FREQUENCY (moes_fxStrobePeriodMs) rather than by scaling a fade
		 * cycle. */
		p = moes_fxStrobePeriodMs(g_moesFx.speed);
		if((fxPhased(t, p) % p) < (p >> 1)){
			fxColour(drive, h, s, v);
		}
		break;

	case MOES_EF_BURST: {
		/* Mostly dark. Inside a burst slot, strobe; outside one, leave every
		 * channel at 0 so the fixture is genuinely OFF rather than dimmed. The
		 * burst/dark decision is a pure function of t, threshold and this run's
		 * seed - see moes_fxrate.h.
		 *
		 * Build 36: with an explicit density the strobe INSIDE a burst runs at
		 * the speed's own rate, so density and rate are independent controls.
		 * Density 0 keeps the build-25 mapping: speed picks the density and the
		 * flashes run flat out. */
		u8 thresh = g_moesFx.density ? moes_fxDensityThreshold(g_moesFx.density)
		                             : moes_fxBurstThreshold(g_moesFx.speed);
		p = moes_fxStrobePeriodMs(g_moesFx.density ? g_moesFx.speed : 100);
		/* Build 26: a fixed SHORT on-time, not the strobe's 50% duty. One tick
		 * reads as a spark, and is the floor - see MOES_FX_BURST_FLASH_MS. */
		if(moes_fxBurstActive(t, thresh, fxSeed) && (t % p) < MOES_FX_BURST_FLASH_MS){
			fxColour(drive, h, s, v);
		}
		break;
	}

	case MOES_EF_TWINKLE: {
		/* the show colour with random sparkles: an eighth of the frames are
		 * bright, the others between a quarter and a half */
		u32 r = zb_random();
		u32 sv = (v * (64u + ((r & 7u) ? ((r >> 3) & 0x3fu) : 255u))) >> 8;
		fxColour(drive, h, s, (sv > (254u << 8)) ? (254u << 8) : sv);
		break;
	}

	case MOES_EF_WAVE:
		at = moes_fxHump(fxPlace(t, 6000));
		if(keep){
			/* swells between a quarter and all of the level */
			fxColour(drive, h, s, v / 4u + ((v - v / 4u) * at) / MOES_DIM_MAX256);
		}else{
			/* the hue swings 85 degrees to either side */
			at = (at * 120u) / 255u;       /* 0..120 of 254 units, in 8.8 */
			fxColour(drive, (h + MOES_COLOR_TURN256 - (60u << 8) + at) % MOES_COLOR_TURN256, s, v);
		}
		break;

	case MOES_EF_CHASE:
		/* Group choreography on the phased timeline: broadcast the same command
		 * to an indexed group with a spread and the rooms chase. */
		at = fxPlace(t, 8000);
		if(keep){
			/* one light running past: bright at once, gone after a third */
			u32 left = (at < 21845u) ? (21845u - at) * 3u : 0;
			left = (left * left) >> 16;
			fxColour(drive, h, s, (v * left) >> 16);
		}else{
			ownColour = TRUE;
			moes_driveRgb(drive, (at * MOES_COLOR_TURN256) >> 16, MOES_COLOR_FULL256, 254u << 8);
		}
		break;

	case MOES_EF_RAINBOW:
		/* full hue wheel, 10 s at speed 50 */
		ownColour = TRUE;
		moes_driveRgb(drive, (fxPlace(t, 10000) * MOES_COLOR_TURN256) >> 16, MOES_COLOR_FULL256, 254u << 8);
		break;

	case MOES_EF_COLOR_STEP:
		/* 12 steps, of hue or, on one colour, of brightness */
		at = (fxPlace(t, 6000) * 12u) >> 16;
		if(keep){
			static const u8 stair[4] = {255, 90, 25, 90};
			fxColour(drive, h, s, (v * stair[at & 3u]) / 255u);
		}else{
			ownColour = TRUE;
			moes_driveRgb(drive, (at * MOES_COLOR_TURN256) / 12u, MOES_COLOR_FULL256, 254u << 8);
		}
		break;

	case MOES_EF_SNOW:
		/* shimmer */
		if(keep){
			fxColour(drive, h, s, (v * fxNoise(120, 100)) / 255u);
		}else{
			ownColour = TRUE;
			moes_driveMix(drive, 0, 0, 0, fxNoise(120, 100), fxNoise(40, 40));
		}
		break;

	case MOES_EF_CANDLE:
		/* warm white flicker */
		ownColour = TRUE;
		moes_driveMix(drive, 0, 0, 0, fxNoise(40, 30), fxNoise(150, 90));
		break;

	case MOES_EF_FIRE:
		/* red/orange flame noise */
		ownColour = TRUE;
		moes_driveMix(drive, fxNoise(200, 55), fxNoise(70, 45), 0, 0, fxNoise(30, 25));
		break;

	case MOES_EF_LIGHTNING: {
		/* mostly dark, random hard flashes on cool white */
		u32 strikeAt, dt;
		ownColour = TRUE;
		p = moes_fxPeriodMs(3000, g_moesFx.speed);
		strikeAt = zb_random() % (p * 3u / 4u);
		dt = fxPhased(t, p) % p;
		if(dt >= strikeAt && dt < strikeAt + 120u){
			moes_driveMix(drive, 0, 0, 0, (((dt - strikeAt) / 40u) & 1u) ? 255 : 40, 0);
		}
		break;
	}

	case MOES_EF_EXPLODE: {
		/* A golden bloom into full white, then held: the scene it exists for
		 * ends lit. Deliberately ignores the show's colour - unlike every other
		 * effect here, the colour IS the effect. Warm white carries the bloom,
		 * cool white comes late as the hard flash, and red and green tint the
		 * middle.
		 *
		 * Build 45: it ends on the two whites alone. The supply cannot feed all
		 * five: with red, green and blue on as well there is a third less light
		 * (bench, 2026-12-26: 11135 counts against 16356). */
		u32 dur = moes_fxExplodeRampMs(g_moesFx.speed);
		u32 k = (t >= dur) ? 255u : (t * 255u) / dur;
		u16 gold[3];
		ownColour = TRUE;
		moes_hsvToRgb256(MOES_COLOR_TURN256 / 8u, (255u - k) * (MOES_COLOR_FULL256 / 255u),
						 (k * (255u - k)) << 1, gold);
		moes_driveMix(drive, gold[0] >> 8, gold[1] >> 8, gold[2] >> 8, (k > 128u) ? (k - 128u) * 2u + 1u : 0, k);
		break;
	}

	default:
		break;
	}

	/* Own-colour effects ignore the fixture's level by design (an explosion
	 * must reach full from a dark room). An EXPLICIT show level is a master
	 * fader over them too, which is what "fire dying to a cut" needs. */
	if(ownColour && fxLevelExplicit()){
		u32 bright = moes_dimBright256(v);
		for(u8 i = 0; i < MOES_CHANNELS; i++){
			drive[i] = (u16)(((u32)drive[i] * bright) / MOES_DIM_MAX256);
		}
	}
}

static void fxRender(void)
{
	u16 drive[MOES_CHANNELS] = {0, 0, 0, 0, 0};
	u32 now = fxClkMs;

	if(fxBlackout){
		/* somebody switched the lamp off: dark, whatever the show does, also
		 * when a step ends "hold" */
	}else if(fxStrobeMs){
		/* Cool white alone is the hardest flash this lamp has: all five LEDs
		 * together give a third less light. */
		u32 p = moes_fxStrobePeriodMs(fxStrobeSpeed);
		if(((now - fxStrobeStartMs) % p) < (p >> 1)){
			drive[3] = (u16)moes_dimBright256((u32)g_moesFx.strobeLevel << 8);
		}
	}else{
		fxRenderEffect(drive, now);
	}

	if(g_moesFx.dimmer < 100){
		/* Squared, because the light is not proportional to the power: a
		 * quarter of the power still gives three quarters of the light. This
		 * way 50 looks like half and 20 like a night version. */
		u32 share = ((u32)g_moesFx.dimmer * g_moesFx.dimmer * 65536u) / 10000u;
		for(u8 i = 0; i < MOES_CHANNELS; i++){
			drive[i] = (u16)(((u32)drive[i] * share) >> 16);
		}
	}
	moes_outDrive(drive);
}

/* ------------------------------------------------------------------ */

static s32 fxTick(void *arg);

/* Take the output from the lamp's own state. */
static bool fxTake(void)
{
	/* Build 25: starting an effect takes ownership of the output. Without this,
	 * a level/colour transition already in flight keeps stepping, and every step
	 * calls light_fresh(), which stops the effect we are starting right here -
	 * so an effect sent a second after a 3 s fade died ~100 ms later while the
	 * same effect sent after the fade finished survived. See tuyaLightCtrl.h. */
	tuyaLight_levelTransitionCancel();
	tuyaLight_colorTransitionCancel();
	light_blink_cancel();

	if(!fxTimer){
		/* Starting from idle: idle time is not counted (the delta could even
		 * have wrapped). */
		fxClkLast = clock_time();
		fxClkRem = 0;
		/* NULL when the 24-entry pool is full. Fail honestly: an effect that
		 * never moves looks like a working one that happens to be paused. */
		fxTimer = TL_ZB_TIMER_SCHEDULE(fxTick, NULL, MOES_EFFECT_TICK_MS);
	}
	if(!fxTimer){
		return FALSE;
	}
	fxShowOn = TRUE;
	return TRUE;
}

/* Start or restart an effect as of `at`. */
static bool fxStart(u8 effect, u32 at)
{
	if(!fxTake()){
		g_moesFx.effect = MOES_EF_STEADY;
		return FALSE;
	}
	g_moesFx.effect = effect;
	fxStartMs = at;
	fxSeed = ((u32)zb_random() << 16) ^ (u32)zb_random();
	return TRUE;
}

/* Strobe white for ms from `at`, over whatever else runs. */
static bool fxStrobe(u16 ms, u8 speed, u32 at)
{
	if((fxClkMs - at) >= ms){
		/* Over by now, and so is the one it replaced: a lamp that joins late. */
		fxStrobeMs = 0;
		return TRUE;
	}
	if(!lightFx_active() && !fxTake()){
		return FALSE;
	}
	fxStrobeMs = ms;
	fxStrobeSpeed = speed ? speed : (u8)(60u + zb_random() % 41u);
	fxStrobeStartMs = at;
	return TRUE;
}

/* The settings in a frame or a "set" cue, as of `at`. */
static bool fxSettings(const moes_fxFrame_t *f, u32 at)
{
	if(f->present & MOES_FXF_SPREAD){      g_moesFx.spread = f->spread; }
	if(f->present & MOES_FXF_PHASE){       g_moesFx.phase = f->phase; }
	if(f->present & MOES_FXF_SPEED){       g_moesFx.speed = f->speed; }
	if(f->present & MOES_FXF_TAKEOVER){    g_moesFx.takeover = f->takeover; }
	if(f->present & MOES_FXF_DENSITY){     g_moesFx.density = f->density; }
	if(f->present & MOES_FXF_DURATION){    g_moesFx.duration = f->duration; }
	if(f->present & MOES_FXF_DIMMER){      g_moesFx.dimmer = f->dimmer; }
	if(f->present & MOES_FXF_SEED){        g_moesFx.seed = f->seed; }
	if(f->present & MOES_FXF_STYLE){       g_moesFx.style = f->style; }
	if(f->present & MOES_FXF_COLOUR_FADE){ g_moesFx.colourFade = f->colourFade; }
	if(f->present & (MOES_FXF_HUE | MOES_FXF_SAT)){
		fxColourChange(at);
		if(f->present & MOES_FXF_HUE){ g_moesFx.hue = f->hue; }
		if(f->present & MOES_FXF_SAT){ g_moesFx.sat = f->sat; }
	}
	if(f->present & MOES_FXF_LEVEL){
		fxSetLevel(f->level, (f->present & MOES_FXF_FADE) ? f->fade : 0, at);
	}
	if(f->present & MOES_FXF_STROBE){
		if(f->strobeLevel){
			g_moesFx.strobeLevel = f->strobeLevel;
		}
		if(f->strobeMs){
			return fxStrobe(f->strobeMs, f->strobeSpeed, at);
		}
		if(!f->strobeLevel && fxStrobeMs){
			fxStrobeMs = 1;   /* the next tick ends it, and gives the output back */
		}
	}
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* Cue list */

/* One entry, as of the moment it is meant for. */
static void fxCueApply(const u8 *wire, u32 at)
{
	moes_fxFrame_t f;
	moes_fxDraw_t d;
	moes_fxCue_t c;

	if(wire[2] == MOES_FX_CUE_KIND_SET){
		if(moes_fxCueSet(wire, MOES_EF_MAX, &f)){
			(void)fxSettings(&f, at);
		}
		return;
	}
	if(wire[2] == MOES_FX_CUE_KIND_DRAW){
		if(moes_fxCueDraw(wire, &d) &&
		   moes_fxDrawPicked(g_moesFx.seed, d.number, d.first, d.last, d.min, d.max, g_moesFx.index)){
			(void)fxStrobe((u16)d.time100 * 100u, d.speed, at);
		}
		return;
	}

	moes_fxCueDecode(wire, &c);
	if(c.speed){
		g_moesFx.speed = c.speed;
	}
	if(c.hue != MOES_FX_KEEP16 || c.sat != MOES_FX_KEEP8){
		fxColourChange(at);
	}
	if(c.hue != MOES_FX_KEEP16){
		g_moesFx.hue = (c.hue >= 360u) ? MOES_FX_HUE_FOLLOW : c.hue;
	}
	if(c.sat != MOES_FX_KEEP8){
		g_moesFx.sat = c.sat;
	}
	if(c.level != MOES_FX_KEEP8){
		fxSetLevel(c.level, (u16)c.fade * 100u, at);
	}
	if(c.effect == MOES_EF_STEADY){
		lightFx_stop(FALSE);
	}else if(c.effect != MOES_FX_KEEP8){
		(void)fxStart(c.effect, at);
	}
}

static u8 *fxCue(u16 entry)
{
	return fxList + (u32)entry * MOES_FX_CUE_WIRE_LEN;
}

/* Play the loaded list from its first entry, as of `start`. */
static void fxListStart(u32 start)
{
	if(g_moesFx.cueRun == 2){
		/* Entered late: leave out the rounds that are over. */
		u32 length = moes_fxCueLength(fxList, g_moesFx.cueCount);
		if(length){
			start += (fxClkMs - start) / length * length;
		}
	}
	fxCueNext = 0;
	fxCueStartMs = start;
}

static bool fxSlotLoad(u8 slot);

/* The show goes on with the list in this slot, as of `at`. */
static void fxListNext(u8 slot, u32 at)
{
	u8 run = g_moesFx.cueRun;

	if(fxSlotLoad(slot)){
		g_moesFx.cueRun = run;
		fxListStart(at);
		return;
	}
	lightFx_stop(TRUE);
	tuyaFx_failed(MOES_FXE_SLOT_EMPTY, slot);
	tuyaFx_stateChanged();
}

/* Everything that is due by now. FALSE: that was not all, and what could be drawn
 * now belongs to a moment that is over. */
static bool fxSequencerStep(void)
{
	bool changed = FALSE;

	while(g_moesFx.cueRun && fxCueNext < g_moesFx.cueCount){
		const u8 *wire = fxCue(fxCueNext);
		u32 t = ((u32)wire[0] << 8) | wire[1];
		u32 at = fxCueStartMs + t;
		u8 slot;

		if((fxClkMs - fxCueStartMs) < t){
			return TRUE;
		}
		if(moes_fxCueNext(wire, &slot)){
			/* A long list takes about a tick to load. So one at a time, also when
			 * two of them that last no time at all send the lamp back and forth. */
			if(changed){
				return FALSE;
			}
			changed = TRUE;
			fxListNext(slot, at);
			continue;
		}
		if(wire[2] == MOES_FX_CUE_KIND_CLOCK){
			fxCueStartMs = at;
		}else{
			/* As of the moment it was meant for, not of the tick that got here:
			 * so a list keeps its rhythm, and one joined in the middle looks like
			 * the others (build 45). */
			fxCueApply(wire, at);
		}
		fxCueNext++;

		if(fxCueNext >= g_moesFx.cueCount){
			if(g_moesFx.cueRun == 2){
				/* Loop: the last entry's time is the loop length. Advance the
				 * origin by exactly that, so a loop never drifts, and restart
				 * at most once per tick so a degenerate list cannot spin. */
				fxCueStartMs = at;
				fxCueNext = 0;
				return TRUE;
			}
			g_moesFx.cueRun = 0;
			tuyaFx_stateChanged();
		}
	}
	return TRUE;
}

/* The first entry that has not arrived; the count when the list is complete. */
static u16 fxListGap(void)
{
	u16 i = 0;

	while(i < g_moesFx.cueCount && (fxListHas[i / 8u] & (1u << (i % 8u)))){
		i++;
	}
	return i;
}

static bool fxListComplete(void)
{
	return g_moesFx.cueCount && fxListGap() == g_moesFx.cueCount;
}

static u32 fxListCrc(void)
{
	return moes_fxCrc32(fxList, (u32)g_moesFx.cueCount * MOES_FX_CUE_WIRE_LEN);
}

static void fxListClear(void)
{
	g_moesFx.cueRun = 0;
	g_moesFx.cueCount = 0;
	fxListClosed = FALSE;
	memset(fxListHas, 0, sizeof(fxListHas));
}

bool lightFx_cueLoad(u16 start, const u8 *wire, u8 n)
{
	u8 *place = fxCue(start);

	if(!wire || n == 0 || (u32)start + n > MOES_FX_CUE_MAX){
		return FALSE;
	}
	if(start && fxListClosed && start + n <= g_moesFx.cueCount &&
	   memcmp(place, wire, (u16)n * MOES_FX_CUE_WIRE_LEN) == 0){
		/* The hub sends a message again when it is not sure that it arrived. */
		return TRUE;
	}
	if(start == 0 || fxListClosed){
		/* A new list. Stop a running one first: its entries are about to
		 * change under it. When its first part got lost it still is a new one,
		 * with a hole at the start that keeps it from running: the entries of
		 * the list before must not fill it (build 45). */
		fxListClear();
	}
	memcpy(place, wire, (u16)n * MOES_FX_CUE_WIRE_LEN);
	for(u16 i = start; i < start + n; i++){
		fxListHas[i / 8u] |= (u8)(1u << (i % 8u));
	}
	if(start + n > g_moesFx.cueCount){
		g_moesFx.cueCount = (u16)(start + n);
	}
	return TRUE;
}

/* ---- Stored shows (moes_shows.c) ---- */

static void fxSlotNote(u8 slot, u32 crc)
{
	fxSlotCrc[slot] = crc;
	if(crc){
		fxCueSlots |= (u16)(1u << slot);
	}else{
		fxCueSlots &= (u16)~(1u << slot);
	}
}

/* Is the list something this firmware can play, `count` entries from the front? */
static bool fxListTake(u16 count)
{
	for(u16 i = 0; i < count; i++){
		if(!moes_fxCueValid(fxCue(i), MOES_EF_MAX)){
			return FALSE;
		}
	}
	if(count){
		memset(fxListHas, 0xFF, sizeof(fxListHas));
		fxListClosed = TRUE;
		g_moesFx.cueCount = count;
	}
	return count != 0;
}

/* Load a slot into the list, replacing it. A running list stops first, its
 * entries are about to change under it; the effect it started carries on until
 * something stops it, exactly as with an upload. */
static bool fxSlotLoad(u8 slot)
{
	u32 crc;

	fxListClear();
	if(!fxListTake(moes_showsLoad(slot, fxList, &crc))){
		fxSlotNote(slot, 0);     /* whoever asks shall hear that it is not there */
		return FALSE;
	}
	fxSlotNote(slot, crc);
	return TRUE;
}

static bool fxSlotSave(u8 slot)
{
	if(!moes_showsSave(slot, fxList, g_moesFx.cueCount)){
		return FALSE;
	}
	fxSlotNote(slot, fxListCrc());
	return TRUE;
}

/* Every copy of an old item. There can be a second one, from a lamp that lost its
 * power while it replaced a show: that one would be found at the next start. */
static void fxOldShowForget(u8 item, u16 len)
{
	for(u8 n = 0; n < MODULE_IDX_NUM(NV_MODULE_APP); n++){
		if(nv_flashSingleItemRemove(NV_MODULE_APP, item, len) != NV_SUCC){
			break;
		}
	}
}

/* Builds 43 to 48 kept four shows among the settings, each an item of a count and
 * 64 or 32 entries. Whatever is there now is later than what the slot holds: this
 * build writes none. It moves to its new place once, and only then goes. */
static void fxOldShowMove(u8 slot)
{
	static const u8 room[2] = {64, 32};      /* the long one counted when both were there */
	u8 item = (u8)(MOES_NV_ITEM_FX_CUE_SLOT0 + slot);
	/* Read it behind where it goes, with room to spare: the settings library copies
	 * a damaged item of twice the length in full before it looks at the checksum. */
	u8 *old = fxList + 64 * MOES_FX_CUE_WIRE_LEN;

	for(u8 i = 0; i < 2; i++){
		u16 len = (u16)(1u + room[i] * MOES_FX_CUE_WIRE_LEN);

		if(nv_flashReadNew(1, NV_MODULE_APP, item, len, old) != NV_SUCC || old[0] == 0 || old[0] > room[i]){
			continue;
		}
		fxListClear();
		g_moesFx.cueCount = old[0];
		memcpy(fxList, old + 1, (u16)old[0] * MOES_FX_CUE_WIRE_LEN);
		if(fxListTake(g_moesFx.cueCount) && fxSlotSave(slot)){
			/* The other one first: if the power goes in between, this one is still
			 * the one that is found. */
			fxOldShowForget(item, (u16)(1u + room[1 - i] * MOES_FX_CUE_WIRE_LEN));
			fxOldShowForget(item, len);
		}
		return;
	}
}

/* ------------------------------------------------------------------ */

static s32 fxTick(void *arg)
{
	bool lit = lightFx_active();

	(void)arg;

	fxClockUpdate();
	if(!fxSequencerStep()){
		return MOES_EFFECT_TICK_MS;    /* on its way to a later part of the show */
	}

	if(fxFading && (fxClkMs - fxFadeStartMs) >= fxFadeMs){
		fxFading = FALSE;
		g_moesFx.level = fxFadeTo;
	}
	if(fxColourFading && (fxClkMs - fxColourStartMs) >= fxColourMs){
		fxColourFading = FALSE;
	}
	if(fxStrobeMs && (fxClkMs - fxStrobeStartMs) >= fxStrobeMs){
		fxStrobeMs = 0;
	}
	if(g_moesFx.effect != MOES_EF_STEADY && g_moesFx.duration && (fxClkMs - fxStartMs) >= g_moesFx.duration){
		lightFx_stop(FALSE);
		tuyaFx_stateChanged();
	}
	if(lightFx_active()){
		fxRender();
	}else if(lit){
		light_adjust();   /* nothing of the show is to be seen any more */
	}

	if(!fxBusy()){
		/* Only the tick ever ends the timer, and only by returning -1 here:
		 * cancelling it from inside its own callback and then returning would
		 * free the entry twice. A stop from a command therefore costs one idle
		 * tick (20 ms) before the timer goes away. */
		fxShowOver();
		fxTimer = NULL;
		return -1;
	}
	return MOES_EFFECT_TICK_MS;
}

/* State stays "what was last written": a fade that is cut short lands on its
 * target rather than reverting to the value before it. */
static void fxFadeLand(void)
{
	if(fxFading){
		fxFading = FALSE;
		g_moesFx.level = fxFadeTo;
	}
}

void lightFx_stop(bool abortSequence)
{
	bool lit = lightFx_active();

	if(abortSequence){
		g_moesFx.cueRun = 0;
		fxStrobeMs = 0;       /* else it lies over the end of an effect too */
		fxBlackout = FALSE;
	}
	fxFadeLand();
	fxColourFading = FALSE;
	g_moesFx.effect = MOES_EF_STEADY;
	fxShowOver();
	if(lit && !lightFx_active()){
		/* return to the ZCL attribute state (a no-op when called from inside
		 * light_fresh(), which renders that state itself) */
		light_adjust();
	}
}

void lightFx_giveWay(void)
{
	if(!g_moesFx.takeover && fxBusy()){
		lightFx_stop(TRUE);
	}
}

bool lightFx_active(void)
{
	return g_moesFx.effect != MOES_EF_STEADY || fxStrobeMs != 0;
}

bool lightFx_running(void)
{
	return fxBusy();
}

bool lightFx_holdsOutput(void)
{
	return lightFx_active() && g_moesFx.takeover;
}

void lightFx_zclOnOff(u8 onOff)
{
	/* Whatever the takeover policy says at this moment: a step may have changed
	 * it while the lamp was fading to off. Under "release" the show is about to
	 * end, and this with it. */
	if(fxBusy()){
		fxBlackout = onOff ? FALSE : TRUE;
	}
}

static void fxSetIndex(u8 index)
{
	if(index != g_moesFx.index){
		g_moesFx.index = index;
		/* One byte, written only on change: a commissioning-time value, not a
		 * per-show one. After stack_init() by construction - this is a command
		 * handler, so the stack is up. */
		nv_flashWriteNew(1, NV_MODULE_APP, MOES_NV_ITEM_FX_INDEX, 1, &index);
	}
}

u8 lightFx_applyFrame(const moes_fxFrame_t *f, u16 *detail)
{
	u8 run = (f->present & MOES_FXF_CUE_RUN) ? f->cueRun : 0;
	bool effect = (f->present & MOES_FXF_EFFECT) && f->effect != MOES_EF_STEADY;
	bool stop = ((f->present & MOES_FXF_EFFECT) && !effect) || ((f->present & MOES_FXF_CUE_RUN) && !run);
	u32 at;

	*detail = 0;

	if(run >= 3 && g_moesFx.cueRun){
		return MOES_FXE_NONE;   /* "join in", and this lamp is in already */
	}

	/* What can be refused comes first, so that a refused frame changes nothing
	 * but the list. */
	if(f->present & MOES_FXF_CUE_RECALL){
		*detail = f->cueRecall;
		if(!(fxCueSlots & (1u << f->cueRecall))){
			return MOES_FXE_SLOT_EMPTY;
		}
		if(!fxSlotLoad(f->cueRecall)){
			return MOES_FXE_FLASH;
		}
	}
	if((run || (f->present & MOES_FXF_CUE_SAVE)) && !fxListComplete()){
		/* A lost upload frame. Running it would play garbage at the gap. */
		*detail = fxListGap();
		return MOES_FXE_INCOMPLETE;
	}
	if((f->present & MOES_FXF_CUE_SAVE) && !fxSlotSave(f->cueSave)){
		*detail = f->cueSave;
		return MOES_FXE_FLASH;
	}
	if(f->present & MOES_FXF_CUE_ERASE){
		if(!moes_showsErase(f->cueErase)){
			*detail = f->cueErase;
			return MOES_FXE_FLASH;
		}
		fxSlotNote(f->cueErase, 0);
	}
	if(run || (f->present & MOES_FXF_CUE_SAVE)){
		fxListClosed = TRUE;
	}
	*detail = 0;

	/* Then a stop, the settings, the effect and the list, so that a frame with
	 * all of them never shows anything in between. The stop is for what ran so
	 * far, and the rest of the frame for what comes: up to build 44 it came last
	 * and took away what the same frame had just started. */
	if(fxTimer){
		fxClockUpdate();
	}
	at = fxClkMs;
	if(f->present & MOES_FXF_INDEX){
		fxSetIndex(f->index);
	}
	if(stop){
		lightFx_stop(TRUE);
		/* Also when they were sent to a lamp at rest and no show ever ended. */
		fxPassingSettingsReset();
	}
	if(!fxSettings(f, at)){
		return MOES_FXE_BUSY;
	}
	if(effect){
		if(!fxStart(f->effect, at)){
			return MOES_FXE_BUSY;
		}
		/* Asked for by a person: an earlier OFF no longer counts. Only now,
		 * because a lamp in the middle of its fade to off has just been
		 * switched off by the start. */
		fxBlackout = FALSE;
	}
	if(run){
		if(!fxTake()){
			return MOES_FXE_BUSY;
		}
		fxBlackout = FALSE;
		g_moesFx.cueRun = (run == 2 || run == 4) ? 2 : 1;
		fxListStart(at - ((f->present & MOES_FXF_POSITION) ? f->position : 0));
		/* Entries due by now land now, not one tick later. */
		if(!fxSequencerStep()){
			return MOES_FXE_NONE;      /* the ticks go on from there */
		}
	}
	if(lightFx_active()){
		fxRender();
	}else if(run){
		/* Nothing to show yet. The start ended every fade and blink, so draw
		 * where they were heading. */
		light_adjust();
	}
	if(stop && !fxBusy()){
		fxFadeLand();
	}
	return MOES_FXE_NONE;
}

void lightFx_report(moes_fxReport_t *out)
{
	out->effect = g_moesFx.effect;
	out->speed = g_moesFx.speed;
	out->hue = g_moesFx.hue;
	out->sat = g_moesFx.sat;
	out->index = g_moesFx.index;
	out->spread = g_moesFx.spread;
	out->level = g_moesFx.level;
	out->takeover = g_moesFx.takeover;
	out->duration = g_moesFx.duration;
	out->density = g_moesFx.density;
	out->cueRun = g_moesFx.cueRun;
	out->cueCount = g_moesFx.cueCount;
	out->cueSlots = fxCueSlots;
}

void lightFx_report2(moes_fxReport2_t *out)
{
	out->cueCrc = fxListComplete() ? fxListCrc() : 0;
	out->phase = g_moesFx.phase;
	out->dimmer = g_moesFx.dimmer;
	out->style = g_moesFx.style;
	out->colourFade = g_moesFx.colourFade;
}

const u32 *lightFx_slotCrcs(void)
{
	return fxSlotCrc;
}

void lightFx_init(void)
{
	memset((u8 *)&g_moesFx, 0, sizeof(g_moesFx));
	g_moesFx.speed = 50;
	g_moesFx.index = MOES_FX_INDEX_NONE;
	g_moesFx.hue = MOES_FX_HUE_FOLLOW;
	g_moesFx.sat = 100;
	g_moesFx.level = MOES_FX_LEVEL_FOLLOW;
	fxPassingSettingsReset();
	fxListClear();
}

void lightFx_nvLoad(void)
{
	u8 v = MOES_FX_INDEX_NONE;

	if(moes_nvReadByteExact(MOES_NV_ITEM_FX_INDEX, &v) == NV_SUCC){
		g_moesFx.index = v;
	}
}

void lightFx_showsInit(bool crashing)
{
	moes_showsInit(moes_nvHealErased());
	if(crashing){
		/* None is read, let alone loaded, until someone asks for it. */
		for(u8 slot = 0; slot < MOES_FX_CUE_SLOTS; slot++){
			fxSlotNote(slot, moes_showsCrc(slot));
		}
		return;
	}
	for(u8 slot = 0; slot < MOES_FX_CUE_SLOTS_48; slot++){
		fxOldShowMove(slot);
	}
	/* See what is in the slots, and that it is in order. Slot 0 comes last,
	 * because that one stays loaded: it is the default show, and a cue_run after a
	 * power cut plays it without an upload. */
	for(u8 slot = MOES_FX_CUE_SLOTS; slot-- > 0; ){
		(void)fxSlotLoad(slot);
	}
}

#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
