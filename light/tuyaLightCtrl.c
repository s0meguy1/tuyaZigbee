/********************************************************************************************************
 * @file    tuyaLightCtrl.c
 *
 * @brief   5-channel extended-colour output stage for the Moes TS0505B
 * (RGBCW). Replaces the upstream RGB-xor-CCT control layer: both colour
 * modes live side by side and the ZCL colourMode attribute decides which
 * drives the output. A colour is mixed from the coloured LEDs and the two
 * white ones (moes_color.c), which are far stronger. Pins, active levels and
 * PWM frequency are the board's, from device_config/light_ts0505b.h. The
 * effect engine writes to the same output stage.
 *
 * @date    2026 (original: Zigbee Group / doctor64, Apache-2.0)
 *******************************************************************************************************/

#if (__PROJECT_TL_DIMMABLE_LIGHT__)

/**********************************************************************
 * INCLUDES
 */
#include "../common/comm_cfg.h"
#include "tl_common.h"
#include "zcl_include.h"
#include "tuyaLight.h"
#include "tuyaLightCtrl.h"
#include "moes_dim.h"
#include "moes_flashcfg.h"
#include "light_effects.h"
#include "moes_color.h"


/**********************************************************************
 * LOCAL CONSTANTS
 */
#define PWM_FULL_DUTYCYCLE				100
#define PMW_MAX_TICK		            (PWM_CLOCK_SOURCE / MOES_PWM_FREQUENCY_DEFAULT)

/**********************************************************************
 * TYPEDEFS
 */


/**********************************************************************
 * GLOBAL VARIABLES
 */

/* runtime channel config, filled from the factory JSON in hwLight_init */
typedef struct {
	u32 gpio;
	u8  pwmChannel;
	u16 pwmMux;
	u8  activeLow;
} moes_chan_t;

static moes_chan_t moes_chan[MOES_CHANNELS];   /* index: 0=R 1=G 2=B 3=CW 4=WW */
static u16 moes_pwmMaxTick = PMW_MAX_TICK;
/* What the five LEDs run at now: after the curve, before the active level. */
static u16 moes_drive[MOES_CHANNELS];
/* A crossfade: what the LEDs ran at when it began, the lamp's brightness of that
 * moment, and how much of it still shows (0 = none, 4096 = nothing else). */
static u16 moes_mixFrom[MOES_CHANNELS];
static u16 moes_mixBright;
static u16 moes_mixShare;
/* Set while light_fresh() stops a running effect: it draws the lamp itself, so
 * the light_adjust() at the end of lightFx_stop() has nothing to do. */
static bool lightFreshStopFx = FALSE;

/**********************************************************************
 * FUNCTIONS
 */

extern void tuyaLight_updateLevel(void);
extern void tuyaLight_updateColor(void);

static u16 light_level256(u8 level);

extern void tuyaLight_levelInit(void);
extern void tuyaLight_colorInit(void);

/*********************************************************************
 * @fn      pwmSetDuty
 *
 * @brief   dutycycle is 0..10000 (level 0..255 * PWM_FULL_DUTYCYCLE-ish);
 * 			kept compatible with the upstream callers which pass
 * 			gammaValue * PWM_FULL_DUTYCYCLE where gammaValue is 0..255.
 */
void pwmSetDuty(u8 ch, u16 dutycycle)
{
	u32 cmp_tick = ((u32)dutycycle * moes_pwmMaxTick) / (ZCL_LEVEL_ATTR_MAX_LEVEL * PWM_FULL_DUTYCYCLE);
	drv_pwm_cfg(ch, (u16)cmp_tick, (u16)moes_pwmMaxTick);
}

void pwmInit(u8 ch, u16 dutycycle)
{
	pwmSetDuty(ch, dutycycle);
}

/*********************************************************************
 * @fn      moes_chanInit
 *
 * @brief   Resolve one channel from the factory JSON pin number, with
 *          compiled-default fallback.
 */
static bool moes_chanInit(moes_chan_t *ch, u8 modulePin, u8 activeLevel,
						  u32 defGpio, u8 defPwmCh, u16 defMux, u8 defActiveLow){
	moes_pinmap_t map;
	if(moes_pinmapLookup(modulePin, &map)){
		ch->gpio = map.gpio;
		ch->pwmChannel = map.pwmChannel;
		ch->pwmMux = map.pwmMux;
		ch->activeLow = (activeLevel == 0);
		return TRUE;
	}
	ch->gpio = defGpio;
	ch->pwmChannel = defPwmCh;
	ch->pwmMux = defMux;
	ch->activeLow = defActiveLow;
	return FALSE;
}

/* Stock's brightness curve.
 *
 * The factory config block at 0xF8000 carries brightmin:1 and brightmax:100,
 * and stock maps the ZCL level linearly into that percent span before driving
 * PWM. We previously squared the level instead, described in a comment as
 * "matches perceived brightness, as stock/upstream" - the perceptual claim is
 * true, but the claim about stock is not, and the difference is severe at the
 * bottom of the range where a downlight actually lives:
 *
 *     level  ours (squared)   stock (linear)
 *       51        4%              21%          5x, plainly visible
 *      191       56%              75%          1.3x, not visible
 *
 * Measured on hardware against stock fixtures in the same fixture group: a
 * converted bulb at level 117 renders identically to stock bulbs at level 51,
 * and 117 is exactly the level our squared curve needed to reach stock's 21%.
 * Both the matching and the mismatching case were confirmed by eye.
 *
 * The constants are compiled in rather than parsed. The config block is
 * byte-identical across every unit examined, down to its crc, so there is
 * nothing per-unit to read, and moes_flashCfgLoad() deliberately keeps a JSON
 * parser off the boot path.
 *
 * Zero must stay zero: brightmin is a dimming floor for a lit channel, not an
 * output floor, and hwLight_onOffUpdate() drives Off through this path.
 *
 * Build 38: the curve itself now lives in moes_dim.c, so tools/
 * level_curve_hosttest executes the real function rather than a copy, and it
 * is evaluated in 8.8 instead of through whole percents. The SHAPE is
 * unchanged - the same linear brightmin..brightmax ramp - but it is evaluated
 * exactly where the old code rounded twice, so 256 inputs no longer collapse
 * onto 101 outputs. Rendered duty moves by at most 3/255 of full scale at any
 * one level, which is under the visible threshold at a steady brightness and
 * is a move toward the design intent, not away from it. Do NOT make it
 * perceptual; see above for what that cost last time.
 */

/*********************************************************************
 * @fn      pwmSetDuty256
 *
 * @brief   The single remaining quantizer: wide duty -> hardware compare
 *          ticks. moes_pwmMaxTick is 12000 on this part (48 MHz system clock,
 *          4 kHz PWM), so the output stage resolves ~12000 steps where the u8
 *          chain resolved 101.
 */
static void pwmSetDuty256(u8 ch, u32 v256)
{
	u32 cmp_tick = moes_dimCmpTick(v256, moes_pwmMaxTick);
	drv_pwm_cfg(ch, (u16)cmp_tick, (u16)moes_pwmMaxTick);
}

/*********************************************************************
 * @fn      moes_outDrive
 *
 * @brief   The one place that writes the LEDs. Each value is a drive in 8.8,
 *          0..MOES_DIM_MAX256, with the brightness curve already in it.
 *          Active-low channels are turned round here, in the wide domain, so
 *          that costs no precision.
 */
void moes_outDrive(const u16 drive[MOES_CHANNELS])
{
	for(u8 i = 0; i < MOES_CHANNELS; i++){
		moes_drive[i] = drive[i];
		pwmSetDuty256(moes_chan[i].pwmChannel, moes_dimInvert256(drive[i], moes_chan[i].activeLow));
	}
}

/*********************************************************************
 * @fn      moes_driveColour
 *
 * @brief   One colour at a brightness, hue, saturation and level all in 8.8,
 *          with all five LEDs: as bright as the lamp can make that colour.
 *
 *          Build 45: the curve belongs to the brightness, not to each LED. It
 *          lifts whatever is lit to at least 1 % of full power, and on its own
 *          LED that turned a hint of green in a dim red into a third of it.
 *          Now a colour keeps its tint at every brightness.
 */
void moes_driveColour(u16 drive[MOES_CHANNELS], u16 hue256, u16 sat256, u16 level256)
{
	u32 bright = moes_dimBright256(level256);
	u16 share[MOES_CHANNELS];

	moes_colourShares(hue256, sat256, share);
	for(u8 i = 0; i < MOES_CHANNELS; i++){
		drive[i] = (u16)(((u32)share[i] * bright) / MOES_DIM_MAX256);
	}
}

/*********************************************************************
 * @fn      moes_driveRgb
 *
 * @brief   The same with the three coloured LEDs alone, equally strong for white.
 *          How shows have always been drawn, and still are unless they ask for
 *          the other: their looks were balanced by eye against each other.
 */
void moes_driveRgb(u16 drive[MOES_CHANNELS], u16 hue256, u16 sat256, u16 level256)
{
	u32 bright = moes_dimBright256(level256);
	u16 rgb[3];

	moes_hsvToRgb256(hue256, sat256, MOES_DIM_MAX256, rgb);
	for(u8 i = 0; i < 3; i++){
		drive[i] = (u16)(((u32)rgb[i] * bright) / MOES_DIM_MAX256);
	}
	drive[3] = 0;
	drive[4] = 0;
}

/*********************************************************************
 * @fn      moes_driveMix
 *
 * @brief   Five LEDs, each at a level of its own (0..255). For the show effects
 *          that mix coloured and white LEDs.
 */
void moes_driveMix(u16 drive[MOES_CHANNELS], u8 r, u8 g, u8 b, u8 cw, u8 ww)
{
	drive[0] = (u16)moes_dimCurve256((u32)r << 8);
	drive[1] = (u16)moes_dimCurve256((u32)g << 8);
	drive[2] = (u16)moes_dimCurve256((u32)b << 8);
	drive[3] = (u16)moes_dimCurve256((u32)cw << 8);
	drive[4] = (u16)moes_dimCurve256((u32)ww << 8);
}

/*********************************************************************
 * @fn      moes_outSet
 *
 * @brief   Five levels, 0..255, straight to the LEDs. All zero is black.
 */
void moes_outSet(u8 r, u8 g, u8 b, u8 cw, u8 ww)
{
	u16 drive[MOES_CHANNELS];

	moes_driveMix(drive, r, g, b, cw, ww);
	moes_outDrive(drive);
}

/*********************************************************************
 * The even brightness scale. See tuyaLightCtrl.h and moes_dim.c.
 */
u8 g_moesCurve = MOES_CURVE_DEFAULT;
static u8 lightCurve = MOES_CURVE_DEFAULT;

bool light_even(void)
{
	return lightCurve == MOES_CURVE_EVEN;
}

void light_curveSet(u8 curve)
{
	if(curve > MOES_CURVE_EVEN){
		curve = lightCurve;					/* no such thing: as it was */
	}
	g_moesCurve = curve;
	if(curve != lightCurve){
		/* A fade is planned on the old scale: be where it was going first. */
		tuyaLight_levelTransitionCancel();
		tuyaLight_colorTransitionCancel();
		lightCurve = curve;
	}
}

/* The light of the lamp's own colours at a level, as a drive of a coloured LED. */
static u32 light_bright256(u16 level256)
{
	return light_even() ? moes_dimEven256(level256) : moes_dimBright256(level256);
}

u16 light_stockOf256(u16 level256, bool white)
{
	u32 light;

	if(!light_even()){
		return level256;
	}
	light = moes_dimEven256(level256);
	return (u16)moes_dimStock256(white ? moes_dimWhiteDrive256(light) : light);
}

/* Give a set of drives num / den of its light. */
static void light_scale(u16 drive[MOES_CHANNELS], u32 num, u32 den)
{
	u32 white = (u32)drive[3] + drive[4];
	u32 whiteTo = 0;
	bool even = light_even();

	if(even){
		/* The white LEDs give less light for more power the brighter they are.
		 * The two share one supply, so it is their sum that counts. */
		u32 half = ((moes_dimWhiteLight256(white) / 2u) * num) / den;

		whiteTo = moes_dimWhiteDrive256((half > MOES_DIM_LIGHT_MAX256 / 2u) ? MOES_DIM_LIGHT_MAX256 : half * 2u);
	}
	for(u8 i = 0; i < MOES_CHANNELS; i++){
		u32 to = drive[i];

		if((i < 3) || !even){
			to = (to * num) / den;
		}else if(to){
			/* Not zero, so neither is `white`: a division by zero hangs this CPU. */
			to = (whiteTo > 0xFFFFu) ? (to * (whiteTo / 2u)) / ((white + 1u) / 2u) : (to * whiteTo) / white;
		}
		drive[i] = (u16)((to > MOES_DIM_MAX256) ? MOES_DIM_MAX256 : to);
	}
}

/*********************************************************************
 * @fn      light_mixStart
 *
 * @brief   See tuyaLightCtrl.h.
 */
void light_mixStart(void)
{
	u8 level = 0;

#ifdef ZCL_LEVEL_CTRL
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();
	level = pLevel->curLevel;
#endif
	memcpy((u8 *)moes_mixFrom, (u8 *)moes_drive, sizeof(moes_mixFrom));
	moes_mixBright = (u16)light_bright256(light_level256(level));
}

void light_mixShare(u16 left, u16 total)
{
	moes_mixShare = total ? (u16)(((u32)left << 12) / total) : 0;
}

/*********************************************************************
 * @fn      light_outOwn
 *
 * @brief   The lamp's own colour to the LEDs, with what is left of the colour it
 *          is fading away from. That one follows the brightness too, so a lamp
 *          can change colour and brightness at the same time.
 *
 * @param   bright   the brightness `drive` was made for, on the curve
 */
static void light_outOwn(u16 drive[MOES_CHANNELS], u32 bright)
{
	if(moes_mixShare && moes_mixBright){
		u16 from[MOES_CHANNELS];

		memcpy((u8 *)from, (u8 *)moes_mixFrom, sizeof(from));
		light_scale(from, bright, moes_mixBright);
		for(u8 i = 0; i < MOES_CHANNELS; i++){
			s32 now = (s32)drive[i];

			drive[i] = (u16)(now + (((s32)from[i] - now) * (s32)moes_mixShare) / 4096);
		}
	}
	moes_outDrive(drive);
}

/*********************************************************************
 * @fn      hwLight_init
 */
void hwLight_init(void)
{
	moes_flashCfgLoad();

	moes_chanInit(&moes_chan[0], g_moesCfg.pin_r, g_moesCfg.lv_r, LED_R, PWM_R_CHANNEL, AS_PWM4, 0);
	moes_chanInit(&moes_chan[1], g_moesCfg.pin_g, g_moesCfg.lv_g, LED_G, PWM_G_CHANNEL, AS_PWM1, 0);
	moes_chanInit(&moes_chan[2], g_moesCfg.pin_b, g_moesCfg.lv_b, LED_B, PWM_B_CHANNEL, AS_PWM3, 0);
	moes_chanInit(&moes_chan[3], g_moesCfg.pin_c, g_moesCfg.lv_c, LED_CW, PWM_CW_CHANNEL, AS_PWM5, 0);
	moes_chanInit(&moes_chan[4], g_moesCfg.pin_w, g_moesCfg.lv_w, LED_WW, PWM_WW_CHANNEL, AS_PWM0, 0);

	if(g_moesCfg.valid && g_moesCfg.pwmhz){
		moes_pwmMaxTick = PWM_CLOCK_SOURCE / g_moesCfg.pwmhz;
		if(moes_pwmMaxTick < 0x400){  /* sanity: >= 1024 ticks */
			moes_pwmMaxTick = PMW_MAX_TICK;
		}
	}

	drv_pwm_init();

	for(u8 i = 0; i < 5; i++){
		gpio_set_func(moes_chan[i].gpio, moes_chan[i].pwmMux);
		pwmInit(moes_chan[i].pwmChannel, 0);
		drv_pwm_start(moes_chan[i].pwmChannel);
	}
}

/*********************************************************************
 * @fn      hwLight_onOffUpdate
 *
 * @brief   Make the LEDs dark, or show the lamp's own colour at its own level.
 *
 *          Build 45. Until build 44 "on" only started the PWM channels. "Off"
 *          had written a duty of zero, and starting a channel that runs at zero
 *          shows nothing, so whatever went dark and back through here alone
 *          stayed dark: after the join blink, or any identify blink, a lit lamp
 *          was black while it reported ON (bench lamp, all five duties 0 until
 *          the next On command). On now always draws.
 */
void hwLight_onOffUpdate(u8 onOff)
{
	if(!onOff){
		moes_outSet(0, 0, 0, 0, 0);
		return;
	}

	for(u8 i = 0; i < 5; i++){
		drv_pwm_start(moes_chan[i].pwmChannel);
	}

#if defined(ZCL_LEVEL_CTRL) && !defined(ZCL_LIGHT_COLOR_CONTROL)
	tuyaLight_updateLevel();
#else
	tuyaLight_updateColor();
#endif
}

/*********************************************************************
 * @fn      hwLight_levelUpdate
 *
 * @brief   Level alone (colour-mode unaware callers): route by the
 *          current colour mode so the right channels dim.
 */
void hwLight_levelUpdate(u8 level)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	/* Not reached on a colour light: light_draw() goes through
	 * tuyaLight_updateColor() when ZCL_LIGHT_COLOR_CONTROL is defined. */
	if(pColor->colorMode == ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS){
		hwLight_colorUpdate_colorTemperature(pColor->colorTemperatureMireds, level);
	}else{
		hwLight_colorUpdate_hueSat256((u16)pColor->currentHue << 8, (u16)pColor->currentSaturation << 8, level);
	}
}

/*********************************************************************
 * @fn      temperatureToCW256
 *
 * @brief   Build 38. Carries the 8.8 level into the cool/warm split.
 *
 *          The u8 version divided a u8 level into u8 C and W with integer
 *          division, which is where the bottom of a fade fell apart: at
 *          230 mireds, ZCL levels 3,4,5 and 6 all produced the same pair and
 *          therefore the same PWM output, so a fade-to-off ended in four
 *          visible jumps instead of a ramp.
 */
void temperatureToCW256(u16 temperatureMireds, u16 level256, u16 *C256, u16 *W256)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	moes_dimSplitCW256(temperatureMireds,
					   pColor->colorTempPhysicalMinMireds, pColor->colorTempPhysicalMaxMireds,
					   level256, C256, W256);
}

/*********************************************************************
 * @fn      moes_driveWhite
 *
 * @brief   The two white LEDs at a colour temperature and a brightness in 8.8.
 */
void moes_driveWhite(u16 drive[MOES_CHANNELS], u16 mireds, u16 level256)
{
	/* Build 42. Below one whole ZCL level - reached only by a fade to or from
	 * black - draw level 1 and scale that. Splitting the fraction itself hands
	 * the warm LEDs next to nothing, the curve's 1 % floor then holds the light
	 * at 5.7 % of full for the last second of the fade, and it ends in a cut.
	 * Measured, see moes_dim.c. */
	u16 whole256 = (level256 < 256u) ? 256u : level256;
	u16 C256 = 0;
	u16 W256 = 0;

	temperatureToCW256(mireds, whole256, &C256, &W256);
	drive[0] = 0;
	drive[1] = 0;
	drive[2] = 0;
	drive[3] = (u16)moes_dimTail256(moes_dimCurve256(C256), level256);
	drive[4] = (u16)moes_dimTail256(moes_dimCurve256(W256), level256);
}

/*********************************************************************
 * @fn      light_level256
 *
 * @brief   The level to draw at, in 8.8. Build 38: during a fade this carries
 *          the fraction, the difference between ~50 and ~250 different outputs
 *          over 5 seconds. tuyaLight_levelWiden() falls back to the plain value
 *          when the two are more than a level apart, so whoever writes curLevel
 *          directly cannot leave an old fraction on the LEDs.
 */
static u16 light_level256(u8 level)
{
	/* Upstream clamped every level below 0x0A up to 0x0A, so ZCL levels 1-9 all
	 * rendered identically at 10. Honour the ZCL minimum instead; level 0 is Off
	 * and is handled by the on/off path. */
	if(level < ZCL_LEVEL_ATTR_MIN_LEVEL){ level = ZCL_LEVEL_ATTR_MIN_LEVEL; }

#ifdef ZCL_LEVEL_CTRL
	return tuyaLight_levelWiden(level);
#else
	return ((u16)level) << 8;
#endif
}

/*********************************************************************
 * @fn      hwLight_colorUpdate_colorTemperature
 */
void hwLight_colorUpdate_colorTemperature(u16 colorTemperatureMireds, u8 level)
{
	u16 level256 = light_level256(level);
	u16 drive[MOES_CHANNELS];

	if(light_even()){
		/* one mix, turned down: the tint is the same at every brightness */
		drive[0] = drive[1] = drive[2] = 0;
		temperatureToCW256(colorTemperatureMireds, MOES_DIM_MAX256, &drive[3], &drive[4]);
		light_scale(drive, light_bright256(level256), MOES_DIM_MAX256);
	}else{
		moes_driveWhite(drive, colorTemperatureMireds, level256);
	}
	light_outOwn(drive, light_bright256(level256));
}

/*********************************************************************
 * @fn      hwLight_colorUpdate_hueSat256
 */
void hwLight_colorUpdate_hueSat256(u16 hue256, u16 sat256, u8 level)
{
	u16 level256 = light_level256(level);
	u16 drive[MOES_CHANNELS];

	if(light_even()){
		moes_colourShares(hue256, sat256, drive);
		light_scale(drive, light_bright256(level256), MOES_DIM_MAX256);
	}else{
		moes_driveColour(drive, hue256, sat256, level256);
	}
	light_outOwn(drive, light_bright256(level256));
}

/*********************************************************************
 * @fn      light_draw
 *
 * @brief   Draw what the LEDs should show now, shows aside: the phase of a
 *          blink while one runs, else the lamp's on/off state. An OFF lamp is
 *          written once, as black; its colour and level never reach the LEDs.
 */
static void light_draw(void)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	hwLight_onOffUpdate(gLightCtx.timerLedEvt ? gLightCtx.sta : pOnOff->onOff);
}

/*********************************************************************
 * @fn      light_adjust
 *
 * @brief   Put the LEDs back on the lamp's own state: at boot, and when a show
 *          has nothing to show. Build 45: this only draws. It used to go through
 *          the On command, which cancels a running On-With-Timed-Off, so a lamp
 *          on a timer stayed on for good when a show ended on it. And it is no
 *          command: a show that is between two steps goes on.
 */
void light_adjust(void)
{
	if(lightFreshStopFx){
		return;
	}

#ifdef ZCL_LEVEL_CTRL
	tuyaLight_levelInit();
#endif
#ifdef ZCL_LIGHT_COLOR_CONTROL
	tuyaLight_colorInit();
#endif
	light_draw();
}

/*********************************************************************
 * @fn      light_fresh
 *
 * @brief   A command, or a step of the fade it started, has changed the lamp:
 *          show it, and store it when things have come to rest.
 *
 *          It takes the LEDs back from a show, unless the show was told to hold
 *          them (takeover, build 36). Then the show reads the new values on its
 *          next frame where it follows them, and the lamp lands on them when the
 *          show ends.
 */
void light_fresh(void)
{
	if(!lightFx_holdsOutput()){
		lightFreshStopFx = TRUE;
		lightFx_giveWay();
		lightFreshStopFx = FALSE;

		light_draw();
	}

	gLightCtx.lightAttrsChanged = TRUE;
}

/*********************************************************************
 * Blinks (join, leave, identify).
 *
 * Build 45. A blink is an overlay: it decides whether the LEDs are dark or lit
 * right now and changes nothing else. gLightCtx.oriSta says which of the two
 * came first and nothing more; when a blink ends, the lamp is drawn from its
 * on/off state at THAT moment, which may have changed meanwhile.
 *
 * moes-ota/test-blink-bug.sh compiles these functions and hwLight_onOffUpdate()
 * against a pretend LED: keep their signatures.
 */
s32 light_blink_TimerEvtCb(void *arg)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	/* Back at the first phase: one blink is done. 0xFF runs until stopped. */
	if((gLightCtx.sta == gLightCtx.oriSta) && (gLightCtx.times != 0xFF)){
		gLightCtx.times--;
		if(gLightCtx.times == 0){
			gLightCtx.timerLedEvt = NULL;
			hwLight_onOffUpdate(pOnOff->onOff);
			return -1;
		}
	}

	gLightCtx.sta = !gLightCtx.sta;
	hwLight_onOffUpdate(gLightCtx.sta);

	return gLightCtx.sta ? gLightCtx.ledOnTime : gLightCtx.ledOffTime;
}

void light_blink_start(u8 times, u16 ledOnTime, u16 ledOffTime)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if(times == 0){
		return;
	}
	if(gLightCtx.timerLedEvt){
		TL_ZB_TIMER_CANCEL(&gLightCtx.timerLedEvt);
	}

	gLightCtx.oriSta = pOnOff->onOff ? 1 : 0;
	gLightCtx.sta = !gLightCtx.oriSta;
	gLightCtx.times = times;
	gLightCtx.ledOnTime = ledOnTime;
	gLightCtx.ledOffTime = ledOffTime;

	gLightCtx.timerLedEvt = TL_ZB_TIMER_SCHEDULE(light_blink_TimerEvtCb, NULL,
												 gLightCtx.sta ? ledOnTime : ledOffTime);

	/* Without a timer nothing would end the blink: show the real state. */
	hwLight_onOffUpdate(gLightCtx.timerLedEvt ? gLightCtx.sta : pOnOff->onOff);
}

void light_blink_stop(void)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if(gLightCtx.timerLedEvt){
		TL_ZB_TIMER_CANCEL(&gLightCtx.timerLedEvt);
		hwLight_onOffUpdate(pOnOff->onOff);
	}
}

/* End a blink without drawing: the caller is about to. */
void light_blink_cancel(void)
{
	if(gLightCtx.timerLedEvt){
		TL_ZB_TIMER_CANCEL(&gLightCtx.timerLedEvt);
	}
}

/* A blink asked for from outside. A running show keeps the LEDs. */
void light_blink_request(u8 times, u16 ledOnTime, u16 ledOffTime)
{
	if(!lightFx_active()){
		light_blink_start(times, ledOnTime, ledOffTime);
	}
}

#endif	/* __PROJECT_TL_DIMMABLE_LIGHT__ */
