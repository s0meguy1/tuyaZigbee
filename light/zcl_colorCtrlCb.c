/********************************************************************************************************
 * @file    zcl_colorCtrlCb.c
 *
 * @brief   This is the source file for zcl_colorCtrlCb
 *
 * @author  Zigbee Group
 * @date    2021
 *
 * @par     Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *			All rights reserved.
 *
 *          Licensed under the Apache License, Version 2.0 (the "License");
 *          you may not use this file except in compliance with the License.
 *          You may obtain a copy of the License at
 *
 *              http://www.apache.org/licenses/LICENSE-2.0
 *
 *          Unless required by applicable law or agreed to in writing, software
 *          distributed under the License is distributed on an "AS IS" BASIS,
 *          WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *          See the License for the specific language governing permissions and
 *          limitations under the License.
 *
 *******************************************************************************************************/

#if (__PROJECT_TL_DIMMABLE_LIGHT__)
/**********************************************************************
 * INCLUDES
 */
#include "tl_common.h"
#include "zb_api.h"
#include "zcl_include.h"
#include "tuyaLight.h"
#include "tuyaLightCtrl.h"
#include "light_effects.h"
#include "moes_color.h"

#ifdef ZCL_LIGHT_COLOR_CONTROL

#if !(COLOR_RGB_SUPPORT && COLOR_CCT_SUPPORT)
#error "this lamp has coloured and white LEDs: both colour modes must be on"
#endif

/**********************************************************************
 * Colour control, build 45.
 *
 * The lamp makes its colour with the coloured LEDs (hue and saturation) or with
 * the white ones (colour temperature); ColorMode says which. An x/y command is
 * turned into hue and saturation, so there are only these two ways to draw.
 *
 * Within one way a fade turns the hue or slides the saturation or temperature,
 * as the standard describes. From one way to the other, and to any x/y point,
 * there is no path to turn or slide along: the values change at once and the
 * LEDs crossfade from what they showed. Until build 44 such a change ignored
 * its transition time, or began with a jump to the colour the lamp had last
 * worn in the other mode.
 *
 * Where a fade is follows from its two ends and the ticks left, never from
 * adding up steps: that lost up to one step's rounding a tick, so a slow drift
 * of the whites (3 mireds in 10 s) stopped a third short.
 *********************************************************************/

/**********************************************************************
 * LOCAL CONSTANTS
 */
/* Build 38. See MOES_RAMP_TICK_MS in tuyaLightCtrl.h. */
#define ZCL_COLOR_CHANGE_INTERVAL		MOES_RAMP_TICK_MS

#define COLOR_TICKS_PER_SECOND			(10 * MOES_RAMP_STEPS_PER_DS)
#define COLOR_TURN						((s32)MOES_COLOR_TURN256)
#define COLOR_FULL						((s32)MOES_COLOR_FULL256)

/**********************************************************************
 * TYPEDEFS
 */
typedef struct{
	s32 from;		/* both ends in 8.8. A hue may run past the end of the circle: */
	s32 to;			/* that says which way round it goes */
	u16 total;
	u16 left;		/* ticks; 0 = at rest */
	u8	byRate;		/* a Move or a colour loop: nobody named the place it ends */
}colorRamp_t;

typedef struct{
	colorRamp_t hue;
	colorRamp_t sat;
	colorRamp_t ct;
	u16 hue256;		/* on the LEDs now, finer than the attributes */
	u16 sat256;
	u16 mixTotal;	/* the crossfade, in ticks */
	u16 mixLeft;
}zcl_colorInfo_t;

/**********************************************************************
 * LOCAL VARIABLES
 */
static zcl_colorInfo_t colorInfo;

/* What the lamp wore before a colour loop. */
static struct{
	u16 hue256;
	u16 sat256;
	u8	mode;
}colorLoopBack;

static ev_timer_event_t *colorTimerEvt = NULL;

/**********************************************************************
 * FUNCTIONS
 */

/*********************************************************************
 * @fn      tuyaLight_colorSteps
 *
 * @brief   ZCL transition time (deciseconds) -> fade ticks.
 */
static u16 tuyaLight_colorSteps(u16 transitionTimeDs)
{
	u32 steps;

	/* 0 and 0xFFFF ("not specified") mean at once, which is one tick. */
	if((transitionTimeDs == 0) || (transitionTimeDs == 0xFFFF)){
		return 1;
	}

#ifdef ZCL_LEVEL_CTRL
	/* Nobody can see the old colour. Without this a lamp comes on in the colour
	 * it wore last night and changes while it brightens. */
	if(tuyaLight_levelDark()){
		return 1;
	}
#endif

	steps = (u32)transitionTimeDs * MOES_RAMP_STEPS_PER_DS;
	return (u16)((steps > 0xFFFFu) ? 0xFFFFu : steps);
}

/*********************************************************************
 * @fn      tuyaLight_colorFine
 *
 * @brief   The fine value if it still is this attribute's, else the attribute:
 *          whoever writes the attribute directly is right.
 */
static u16 tuyaLight_colorFine(u16 fine, u8 attr)
{
	return (moes_colorByte(fine) == attr) ? fine : (u16)(((u16)attr) << 8);
}

static void tuyaLight_colorSetHue(s32 hue256)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	hue256 %= COLOR_TURN;
	if(hue256 < 0){
		hue256 += COLOR_TURN;
	}
	colorInfo.hue256 = (u16)hue256;
	pColor->currentHue = moes_colorByte(colorInfo.hue256);
}

static void tuyaLight_colorSetSat(s32 sat256)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	colorInfo.sat256 = (u16)sat256;
	pColor->currentSaturation = moes_colorByte(colorInfo.sat256);
}

static void tuyaLight_colorSetCt(s32 mireds256)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	pColor->colorTemperatureMireds = (u16)((mireds256 + 128) >> 8);
}

/*********************************************************************
 * @fn      tuyaLight_rampAt
 *
 * @brief   Where a ramp is now. Exactly `to` when no ticks are left.
 */
static s32 tuyaLight_rampAt(const colorRamp_t *ramp)
{
	s32 span = ramp->to - ramp->from;
	u32 size = (u32)((span < 0) ? -span : span);
	u32 done = (u32)(ramp->total - ramp->left);
	u32 at;

	if(!ramp->total){
		return ramp->to;
	}

	/* In two parts, so that no product leaves 32 bits: a slow slide over the
	 * whole range of whites would. */
	at = (size / ramp->total) * done + ((size % ramp->total) * done) / ramp->total;
	return (span < 0) ? (ramp->from - (s32)at) : (ramp->from + (s32)at);
}

static void tuyaLight_rampSet(colorRamp_t *ramp, s32 from, s32 to, u32 ticks, bool byRate)
{
	if(ticks > 0xFFFFu){ ticks = 0xFFFFu; }
	if(ticks == 0){ ticks = 1; }

	ramp->from = from;
	ramp->to = to;
	ramp->total = (u16)ticks;
	ramp->left = (u16)ticks;
	ramp->byRate = byRate;
}

/* Ticks for a Move over `span` (8.8) at `rate` whole units a second, not 0. */
static u32 tuyaLight_rampTicks(s32 span, u32 rate)
{
	return ((u32)((span < 0) ? -span : span) * COLOR_TICKS_PER_SECOND) / (rate << 8);
}

/* Where a ramp is heading, for a step that counts from there: two quick taps
 * are two steps. */
static s32 tuyaLight_rampGoal(const colorRamp_t *ramp, s32 now)
{
	return (ramp->left && !ramp->byRate) ? ramp->to : now;
}

static bool tuyaLight_colorBusy(void)
{
	return colorInfo.hue.left || colorInfo.sat.left || colorInfo.ct.left || colorInfo.mixLeft;
}

/*********************************************************************
 * @fn      tuyaLight_colorInit
 *
 * @brief   Bring the fine values in line with the attributes, unless a fade is
 *          using them. For boot and the end of a show.
 *
 *          colorCapabilities stays as tuyaLightEpCfg.c has it. The single-mode
 *          code that was here overwrote it at every boot, and the lamp then
 *          interviewed without colour temperature.
 */
void tuyaLight_colorInit(void)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	if(!tuyaLight_colorBusy()){
		colorInfo.hue256 = tuyaLight_colorFine(colorInfo.hue256, pColor->currentHue);
		colorInfo.sat256 = tuyaLight_colorFine(colorInfo.sat256, pColor->currentSaturation);
	}
}

/*********************************************************************
 * @fn      tuyaLight_updateColor
 *
 * @brief   Draw the lamp's own colour at its own brightness.
 */
void tuyaLight_updateColor(void)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();

	light_mixShare(colorInfo.mixLeft, colorInfo.mixTotal);

	/* Each of the two switches the other kind of LED off. */
	if(pColor->colorMode == ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS){
		hwLight_colorUpdate_colorTemperature(pColor->colorTemperatureMireds, pLevel->curLevel);
	}else{
		hwLight_colorUpdate_hueSat256(tuyaLight_colorFine(colorInfo.hue256, pColor->currentHue),
									  tuyaLight_colorFine(colorInfo.sat256, pColor->currentSaturation),
									  pLevel->curLevel);
	}
}

/*********************************************************************
 * @fn      tuyaLight_colorTick
 *
 * @brief   Move everything that is fading on by one tick, and draw once.
 */
static void tuyaLight_colorTick(void)
{
	/* A hue that turns until somebody stops it is nothing to store, and must not
	 * put off storing the rest: the lamp stores a second after the last change. */
	bool turns = colorInfo.hue.left && colorInfo.hue.byRate &&
				 !colorInfo.sat.left && !colorInfo.ct.left && !colorInfo.mixLeft;
	bool changed = gLightCtx.lightAttrsChanged;

	if(colorInfo.hue.left){
		colorInfo.hue.left--;
		tuyaLight_colorSetHue(tuyaLight_rampAt(&colorInfo.hue));
		if(!colorInfo.hue.left && colorInfo.hue.byRate){
			/* Once round, which is where it began. */
			colorInfo.hue.left = colorInfo.hue.total;
		}
	}
	if(colorInfo.sat.left){
		colorInfo.sat.left--;
		tuyaLight_colorSetSat(tuyaLight_rampAt(&colorInfo.sat));
	}
	if(colorInfo.ct.left){
		colorInfo.ct.left--;
		tuyaLight_colorSetCt(tuyaLight_rampAt(&colorInfo.ct));
	}
	if(colorInfo.mixLeft){
		colorInfo.mixLeft--;
	}

	light_fresh();
	if(turns){
		gLightCtx.lightAttrsChanged = changed;
	}
}

/*********************************************************************
 * @fn      tuyaLight_colorTimerEvtCb
 *
 * @brief
 *
 * @param   arg
 *
 * @return  0: timer continue on; -1: timer will be canceled
 */
static s32 tuyaLight_colorTimerEvtCb(void *arg)
{
	if(tuyaLight_colorBusy()){
		tuyaLight_colorTick();
	}

	if(tuyaLight_colorBusy()){
		return 0;
	}

	colorTimerEvt = NULL;
	return -1;
}

/*********************************************************************
 * @fn      tuyaLight_colorTimerStop
 */
static void tuyaLight_colorTimerStop(void)
{
	if(colorTimerEvt){
		TL_ZB_TIMER_CANCEL(&colorTimerEvt);
	}
}

/*********************************************************************
 * @fn      tuyaLight_colorSettle
 *
 * @brief   Every fade is where it was going. A Move stays where it got to.
 */
static void tuyaLight_colorSettle(void)
{
	if(colorInfo.hue.left && !colorInfo.hue.byRate){
		tuyaLight_colorSetHue(colorInfo.hue.to);
	}
	if(colorInfo.sat.left && !colorInfo.sat.byRate){
		tuyaLight_colorSetSat(colorInfo.sat.to);
	}
	if(colorInfo.ct.left && !colorInfo.ct.byRate){
		tuyaLight_colorSetCt(colorInfo.ct.to);
	}
	colorInfo.hue.left = 0;
	colorInfo.sat.left = 0;
	colorInfo.ct.left = 0;
	colorInfo.mixLeft = 0;
}

/*********************************************************************
 * @fn      tuyaLight_colorBegin
 *
 * @brief   The colour is about to change, and will be made the way `mode` says.
 *
 * @param   jumps   there is no way to turn or slide to the new colour
 *
 * @return  the ticks its hue, saturation or temperature may take. 1 when a
 *          crossfade does the fading, or when the change is immediate.
 */
static u16 tuyaLight_colorBegin(u8 mode, u16 transitionTimeDs, bool jumps)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();
	bool white = (mode == ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS);
	u16 steps = tuyaLight_colorSteps(transitionTimeDs);

	if(white != (pColor->colorMode == ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS)){
		jumps = TRUE;
	}
	/* A show that lets go of the LEDs: fade away from its last picture. */
	if(lightFx_active() && !lightFx_holdsOutput()){
		jumps = TRUE;
	}

	/* Whatever was moving is no longer wanted. */
	if(white){
		colorInfo.hue.left = 0;
		colorInfo.sat.left = 0;
	}else{
		colorInfo.ct.left = 0;
		tuyaLight_colorSetHue(tuyaLight_colorFine(colorInfo.hue256, pColor->currentHue));
		tuyaLight_colorSetSat(tuyaLight_colorFine(colorInfo.sat256, pColor->currentSaturation));
	}
	if(pColor->colorLoopActive){
		pColor->colorLoopActive = FALSE;
		colorInfo.hue.left = 0;
	}

	pColor->colorMode = mode;
	pColor->enhancedColorMode = mode;

	if(steps == 1){
		colorInfo.mixLeft = 0;
	}else if(jumps){
		light_mixStart();
		colorInfo.mixTotal = steps;
		colorInfo.mixLeft = steps;
		steps = 1;
	}
	return steps;
}

/*********************************************************************
 * @fn      tuyaLight_colorLoopEnd
 *
 * @brief   A loop only passes: the lamp has the colour again that it had before.
 */
static void tuyaLight_colorLoopEnd(u16 transitionTimeDs)
{
	(void)tuyaLight_colorBegin(colorLoopBack.mode, transitionTimeDs, TRUE);
	tuyaLight_colorSetHue(colorLoopBack.hue256);
	tuyaLight_colorSetSat(colorLoopBack.sat256);
}

/*********************************************************************
 * @fn      tuyaLight_colorTransitionCancel
 *
 * @brief   See tuyaLightCtrl.h.
 */
void tuyaLight_colorTransitionCancel(void)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	if(pColor->colorLoopActive){
		tuyaLight_colorLoopEnd(0);
		gLightCtx.lightAttrsChanged = TRUE;
	}
	if(tuyaLight_colorBusy()){
		tuyaLight_colorSettle();
		gLightCtx.lightAttrsChanged = TRUE;
	}
	tuyaLight_colorTimerStop();
}

/*********************************************************************
 * @fn      tuyaLight_colorGo
 *
 * @brief   Everything is set: the first tick happens here, so a change that
 *          takes no time is done when this returns.
 */
static void tuyaLight_colorGo(void)
{
	tuyaLight_colorTick();

	if(!tuyaLight_colorBusy()){
		tuyaLight_colorTimerStop();
	}else if(!colorTimerEvt){
		colorTimerEvt = TL_ZB_TIMER_SCHEDULE(tuyaLight_colorTimerEvtCb, NULL, ZCL_COLOR_CHANGE_INTERVAL);
		if(!colorTimerEvt){
			/* No timer is free: be there now rather than never. */
			tuyaLight_colorSettle();
			light_fresh();
		}
	}
}

/*********************************************************************
 * @fn      tuyaLight_hueTo
 *
 * @brief   Turn the hue to a place on the circle.
 */
static void tuyaLight_hueTo(u16 hue256, u8 direction, u16 steps)
{
	s32 way = (s32)hue256 - (s32)colorInfo.hue256;

	switch(direction){
		case COLOR_CTRL_DIRECTION_SHORTEST_DISTANCE:
			if(way > COLOR_TURN / 2){
				way -= COLOR_TURN;
			}else if(way < -COLOR_TURN / 2){
				way += COLOR_TURN;
			}
			break;
		case COLOR_CTRL_DIRECTION_LONGEST_DISTANCE:
			if((way > 0) && (way < COLOR_TURN / 2)){
				way -= COLOR_TURN;
			}else if((way < 0) && (way > -COLOR_TURN / 2)){
				way += COLOR_TURN;
			}
			break;
		case COLOR_CTRL_DIRECTION_UP:
			if(way < 0){
				way += COLOR_TURN;
			}
			break;
		case COLOR_CTRL_DIRECTION_DOWN:
			if(way > 0){
				way -= COLOR_TURN;
			}
			break;
		default:
			break;
	}

	tuyaLight_rampSet(&colorInfo.hue, colorInfo.hue256, (s32)colorInfo.hue256 + way, steps, FALSE);
}

static void tuyaLight_satTo(u8 saturation, u16 steps)
{
	s32 to = ((s32)saturation) << 8;

	tuyaLight_rampSet(&colorInfo.sat, colorInfo.sat256, (to > COLOR_FULL) ? COLOR_FULL : to, steps, FALSE);
}

/* The last step of the byte scale is the first colour again: stay just before
 * it, so that a lamp told 254 also says 254. */
static u16 tuyaLight_hueByte256(u8 hue)
{
	return (hue >= ZCL_COLOR_ATTR_HUE_MAX) ? (u16)(COLOR_TURN - 1) : (u16)(((u16)hue) << 8);
}

static u16 tuyaLight_hueEnhanced256(u16 enhancedHue)
{
	return (u16)(((u32)enhancedHue * MOES_COLOR_TURN256) >> 16);
}

/*********************************************************************
 * @fn      tuyaLight_moveToHueProcess
 */
static void tuyaLight_moveToHueProcess(zcl_colorCtrlMoveToHueCmd_t *cmd)
{
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, cmd->transitionTime, FALSE);

	tuyaLight_hueTo(tuyaLight_hueByte256(cmd->hue), cmd->direction, steps);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_moveHueProcess
 */
static void tuyaLight_moveHueProcess(zcl_colorCtrlMoveHueCmd_t *cmd)
{
	if(cmd->moveMode == COLOR_CTRL_MOVE_STOP){
		colorInfo.hue.left = 0;
		gLightCtx.lightAttrsChanged = TRUE;
		return;
	}
	if(!cmd->rate){
		return;
	}

	(void)tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, 0, FALSE);
	/* Round and round until it is stopped. */
	tuyaLight_rampSet(&colorInfo.hue, colorInfo.hue256,
					  (s32)colorInfo.hue256 + ((cmd->moveMode == COLOR_CTRL_MOVE_DOWN) ? -COLOR_TURN : COLOR_TURN),
					  tuyaLight_rampTicks(COLOR_TURN, cmd->rate), TRUE);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_stepHueProcess
 */
static void tuyaLight_stepHueProcess(zcl_colorCtrlStepHueCmd_t *cmd)
{
	s32 way = 0;
	u16 steps;

	if(colorInfo.hue.left && !colorInfo.hue.byRate){
		/* What is left of the turn it replaces. */
		way = colorInfo.hue.to - tuyaLight_rampAt(&colorInfo.hue);
	}
	way += (cmd->stepMode == COLOR_CTRL_STEP_MODE_DOWN) ? -(((s32)cmd->stepSize) << 8) : (((s32)cmd->stepSize) << 8);

	steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, cmd->transitionTime, FALSE);
	tuyaLight_rampSet(&colorInfo.hue, colorInfo.hue256, (s32)colorInfo.hue256 + way, steps, FALSE);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_moveToSaturationProcess
 */
static void tuyaLight_moveToSaturationProcess(zcl_colorCtrlMoveToSaturationCmd_t *cmd)
{
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, cmd->transitionTime, FALSE);

	tuyaLight_satTo(cmd->saturation, steps);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_moveSaturationProcess
 */
static void tuyaLight_moveSaturationProcess(zcl_colorCtrlMoveSaturationCmd_t *cmd)
{
	s32 to = (cmd->moveMode == COLOR_CTRL_MOVE_DOWN) ? 0 : COLOR_FULL;

	if(cmd->moveMode == COLOR_CTRL_MOVE_STOP){
		colorInfo.sat.left = 0;
		return;
	}
	if(!cmd->rate){
		return;
	}

	(void)tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, 0, FALSE);
	tuyaLight_rampSet(&colorInfo.sat, colorInfo.sat256, to,
					  tuyaLight_rampTicks(to - (s32)colorInfo.sat256, cmd->rate), TRUE);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_stepSaturationProcess
 */
static void tuyaLight_stepSaturationProcess(zcl_colorCtrlStepSaturationCmd_t *cmd)
{
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, cmd->transitionTime, FALSE);
	s32 to = tuyaLight_rampGoal(&colorInfo.sat, colorInfo.sat256);

	to += (cmd->stepMode == COLOR_CTRL_STEP_MODE_DOWN) ? -(((s32)cmd->stepSize) << 8) : (((s32)cmd->stepSize) << 8);
	if(to < 0){ to = 0; }
	if(to > COLOR_FULL){ to = COLOR_FULL; }

	tuyaLight_rampSet(&colorInfo.sat, colorInfo.sat256, to, steps, FALSE);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_moveToHueAndSaturationProcess
 */
static void tuyaLight_moveToHueAndSaturationProcess(zcl_colorCtrlMoveToHueAndSaturationCmd_t *cmd)
{
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, cmd->transitionTime, FALSE);

	tuyaLight_hueTo(tuyaLight_hueByte256(cmd->hue), COLOR_CTRL_DIRECTION_SHORTEST_DISTANCE, steps);
	tuyaLight_satTo(cmd->saturation, steps);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_moveToColorProcess
 *
 * @brief   A point in the x/y plane. The standard wants a straight line there,
 *          which is what a crossfade of the LEDs is.
 */
static void tuyaLight_moveToColorProcess(zcl_colorCtrlMoveToColorCmd_t *cmd)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();
	u16 hue256, sat256;

	STATIC_ASSERT(MOES_COLOR_HUE_MAX == ZCL_COLOR_ATTR_HUE_MAX);
	STATIC_ASSERT(MOES_COLOR_SAT_MAX == ZCL_COLOR_ATTR_SATURATION_MAX);

	(void)tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_X_Y, cmd->transitionTime, TRUE);

	/* Reportable ZCL state: z2m's tuyaLight converter reads CurrentX/CurrentY
	 * after a MoveToColor and configures reporting for both. */
	pColor->currentX = cmd->colorX;
	pColor->currentY = cmd->colorY;

	/* Build 20: the LEDs are drawn from hue and saturation, so leave the same
	 * colour there. */
	moes_xyToHueSat256(cmd->colorX, cmd->colorY, &hue256, &sat256);
	colorInfo.hue.left = 0;
	colorInfo.sat.left = 0;
	tuyaLight_colorSetHue(hue256);
	tuyaLight_colorSetSat(sat256);

	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_enhancedMoveToHueProcess
 */
static void tuyaLight_enhancedMoveToHueProcess(zcl_colorCtrlEnhancedMoveToHueCmd_t *cmd)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, cmd->transitionTime, FALSE);

	pColor->enhancedColorMode = ZCL_ENHANCED_COLOR_MODE_CURRENT_HUE_SATURATION;
	tuyaLight_hueTo(tuyaLight_hueEnhanced256(cmd->enhancedHue), cmd->direction, steps);
	tuyaLight_colorGo();
}

/* Build 20: EnhancedMoveHue and EnhancedStepHue are refused, not silently
 * accepted: see the dispatcher. */

/*********************************************************************
 * @fn      tuyaLight_enhancedMoveToHueAndSaturationProcess
 */
static void tuyaLight_enhancedMoveToHueAndSaturationProcess(zcl_colorCtrlEnhancedMoveToHueAndSaturationCmd_t *cmd)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, cmd->transitionTime, FALSE);

	pColor->enhancedColorMode = ZCL_ENHANCED_COLOR_MODE_CURRENT_HUE_SATURATION;
	tuyaLight_hueTo(tuyaLight_hueEnhanced256(cmd->enhancedHue), COLOR_CTRL_DIRECTION_SHORTEST_DISTANCE, steps);
	tuyaLight_satTo(cmd->saturation, steps);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_colorLoopSetProcess
 *
 * @brief   Round the hue circle until told otherwise. Build 45: until now this
 *          was accepted and did nothing, while zigbee2mqtt offers it as an
 *          effect. A white lamp has no hue to turn: it loops in full colour and
 *          is white again afterwards.
 */
static void tuyaLight_colorLoopSetProcess(zcl_colorCtrlColorLoopSetCmd_t *cmd)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();
	bool run = pColor->colorLoopActive;

	if(cmd->updateFlags.bits.direction){
		pColor->colorLoopDirection = cmd->direction;
	}

	if(cmd->updateFlags.bits.time){
		pColor->colorLoopTime = cmd->time;
	}

	if(cmd->updateFlags.bits.startHue){
		pColor->colorLoopStartEnhancedHue = cmd->startHue;
	}

	if(cmd->updateFlags.bits.action){
		if(cmd->action == COLOR_LOOP_SET_DEACTION){
			if(run){
				tuyaLight_colorLoopEnd(10);
				tuyaLight_colorGo();
			}
			return;
		}

		if(!run){
			u8 mode = pColor->colorMode;

			(void)tuyaLight_colorBegin(ZCL_COLOR_MODE_CURRENT_HUE_SATURATION, 0, FALSE);
			colorLoopBack.mode = mode;
			colorLoopBack.hue256 = colorInfo.hue256;
			colorLoopBack.sat256 = colorInfo.sat256;
			pColor->colorLoopStoredEnhancedHue = (u16)(((u32)colorInfo.hue256 << 16) / MOES_COLOR_TURN256);
			if(mode == ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS){
				tuyaLight_colorSetSat(COLOR_FULL);
			}
		}
		if(cmd->action == COLOR_LOOP_SET_ACTION_FROM_COLOR_LOOP_START_ENHANCED_HUE){
			tuyaLight_colorSetHue(tuyaLight_hueEnhanced256(pColor->colorLoopStartEnhancedHue));
		}
		run = TRUE;
	}

	if(run){
		/* Also after a change of only the direction or the time. */
		pColor->colorLoopActive = TRUE;
		pColor->enhancedColorMode = ZCL_ENHANCED_COLOR_MODE_CURRENT_HUE_SATURATION;
		tuyaLight_rampSet(&colorInfo.hue, colorInfo.hue256,
						  (s32)colorInfo.hue256 + (pColor->colorLoopDirection ? COLOR_TURN : -COLOR_TURN),
						  (pColor->colorLoopTime ? (u32)pColor->colorLoopTime : 1u) * COLOR_TICKS_PER_SECOND, TRUE);
		tuyaLight_colorGo();
	}
}

/*********************************************************************
 * @fn      tuyaLight_ctLimit
 *
 * @brief   Into the range of this lamp, and of the command if it names one.
 */
static s32 tuyaLight_ctLimit(s32 mireds256, u16 minMireds, u16 maxMireds)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	if(minMireds < pColor->colorTempPhysicalMinMireds){
		minMireds = pColor->colorTempPhysicalMinMireds;
	}
	if(!maxMireds || (maxMireds > pColor->colorTempPhysicalMaxMireds)){
		maxMireds = pColor->colorTempPhysicalMaxMireds;
	}

	if(mireds256 < (((s32)minMireds) << 8)){ mireds256 = ((s32)minMireds) << 8; }
	if(mireds256 > (((s32)maxMireds) << 8)){ mireds256 = ((s32)maxMireds) << 8; }
	return mireds256;
}

/* The temperature now, with the fraction a slide is on. */
static s32 tuyaLight_ctNow(void)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	return colorInfo.ct.left ? tuyaLight_rampAt(&colorInfo.ct) : (((s32)pColor->colorTemperatureMireds) << 8);
}

/*********************************************************************
 * @fn      tuyaLight_moveToColorTemperatureProcess
 */
static void tuyaLight_moveToColorTemperatureProcess(zcl_colorCtrlMoveToColorTemperatureCmd_t *cmd)
{
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS, cmd->transitionTime, FALSE);

	tuyaLight_rampSet(&colorInfo.ct, tuyaLight_ctNow(),
					  tuyaLight_ctLimit(((s32)cmd->colorTemperature) << 8, 0, 0), steps, FALSE);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_moveColorTemperatureProcess
 */
static void tuyaLight_moveColorTemperatureProcess(zcl_colorCtrlMoveColorTemperatureCmd_t *cmd)
{
	s32 from, to;

	if(cmd->moveMode == COLOR_CTRL_MOVE_STOP){
		colorInfo.ct.left = 0;
		return;
	}
	if(!cmd->rate){
		return;
	}

	(void)tuyaLight_colorBegin(ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS, 0, FALSE);
	from = tuyaLight_ctNow();
	to = tuyaLight_ctLimit((cmd->moveMode == COLOR_CTRL_MOVE_DOWN) ? 0 : (((s32)0xFFFF) << 8),
						   cmd->colorTempMinMireds, cmd->colorTempMaxMireds);
	tuyaLight_rampSet(&colorInfo.ct, from, to, tuyaLight_rampTicks(to - from, cmd->rate), TRUE);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_stepColorTemperatureProcess
 */
static void tuyaLight_stepColorTemperatureProcess(zcl_colorCtrlStepColorTemperatureCmd_t *cmd)
{
	u16 steps = tuyaLight_colorBegin(ZCL_COLOR_MODE_COLOR_TEMPERATURE_MIREDS, cmd->transitionTime, FALSE);
	s32 from = tuyaLight_ctNow();
	s32 to = tuyaLight_rampGoal(&colorInfo.ct, from);

	to += (cmd->stepMode == COLOR_CTRL_STEP_MODE_DOWN) ? -(((s32)cmd->stepSize) << 8) : (((s32)cmd->stepSize) << 8);
	tuyaLight_rampSet(&colorInfo.ct, from,
					  tuyaLight_ctLimit(to, cmd->colorTempMinMireds, cmd->colorTempMaxMireds), steps, FALSE);
	tuyaLight_colorGo();
}

/*********************************************************************
 * @fn      tuyaLight_stopMoveStepProcess
 *
 * @brief   Stay here. A crossfade has no "here" to stay at and runs out, and the
 *          standard leaves a colour loop alone.
 */
static void tuyaLight_stopMoveStepProcess(void)
{
	zcl_lightColorCtrlAttr_t *pColor = zcl_colorAttrGet();

	if(!pColor->colorLoopActive){
		colorInfo.hue.left = 0;
	}
	colorInfo.sat.left = 0;
	colorInfo.ct.left = 0;
	gLightCtx.lightAttrsChanged = TRUE;
}

/*********************************************************************
 * @fn      tuyaLight_colorCtrlCb
 *
 * @brief   Handler for ZCL COLOR CONTROL command. This function will set Color Control attribute first.
 *
 * @param   pAddrInfo
 * @param   cmdId - color cluster command id
 * @param   cmdPayload
 *
 * @return  status_t
 */
status_t tuyaLight_colorCtrlCb(zclIncomingAddrInfo_t *pAddrInfo, u8 cmdId, void *cmdPayload)
{
	if(pAddrInfo->dstEp == TUYA_LIGHT_ENDPOINT){
		switch(cmdId){
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_TO_HUE:
				tuyaLight_moveToHueProcess((zcl_colorCtrlMoveToHueCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_HUE:
				tuyaLight_moveHueProcess((zcl_colorCtrlMoveHueCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_STEP_HUE:
				tuyaLight_stepHueProcess((zcl_colorCtrlStepHueCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_TO_SATURATION:
				tuyaLight_moveToSaturationProcess((zcl_colorCtrlMoveToSaturationCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_SATURATION:
				tuyaLight_moveSaturationProcess((zcl_colorCtrlMoveSaturationCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_STEP_SATURATION:
				tuyaLight_stepSaturationProcess((zcl_colorCtrlStepSaturationCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_TO_HUE_AND_SATURATION:
				tuyaLight_moveToHueAndSaturationProcess((zcl_colorCtrlMoveToHueAndSaturationCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_TO_COLOR:
				tuyaLight_moveToColorProcess((zcl_colorCtrlMoveToColorCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_COLOR:
			case ZCL_CMD_LIGHT_COLOR_CONTROL_STEP_COLOR:
				/* Continuous/step XY never had an integrator or calibrated
				 * output path. Do not claim success or mutate CurrentX/Y; Build
				 * 19 supports exact MoveToColor state only. */
				return ZCL_STA_UNSUP_CLUSTER_COMMAND;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_ENHANCED_MOVE_TO_HUE:
				tuyaLight_enhancedMoveToHueProcess((zcl_colorCtrlEnhancedMoveToHueCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_ENHANCED_MOVE_HUE:
			case ZCL_CMD_LIGHT_COLOR_CONTROL_ENHANCED_STEP_HUE:
				/* Both handlers are stubs that mutate nothing and return
				 * success. Refuse them the same way Build 19 refuses
				 * MoveColor/StepColor rather than silently doing nothing. */
				return ZCL_STA_UNSUP_CLUSTER_COMMAND;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_ENHANCED_MOVE_TO_HUE_AND_SATURATION:
				tuyaLight_enhancedMoveToHueAndSaturationProcess((zcl_colorCtrlEnhancedMoveToHueAndSaturationCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_COLOR_LOOP_SET:
				tuyaLight_colorLoopSetProcess((zcl_colorCtrlColorLoopSetCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_TO_COLOR_TEMPERATURE:
				tuyaLight_moveToColorTemperatureProcess((zcl_colorCtrlMoveToColorTemperatureCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_MOVE_COLOR_TEMPERATURE:
				tuyaLight_moveColorTemperatureProcess((zcl_colorCtrlMoveColorTemperatureCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_STEP_COLOR_TEMPERATURE:
				tuyaLight_stepColorTemperatureProcess((zcl_colorCtrlStepColorTemperatureCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_LIGHT_COLOR_CONTROL_STOP_MOVE_STEP:
				tuyaLight_stopMoveStepProcess();
				break;
			default:
				break;
		}
	}

	return ZCL_STA_SUCCESS;
}

#endif	/* ZCL_LIGHT_COLOR_CONTROL */

#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
