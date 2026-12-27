/********************************************************************************************************
 * @file    zcl_levelCb.c
 *
 * @brief   This is the source file for zcl_levelCb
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
#include "moes_dim.h"

#ifdef ZCL_LEVEL_CTRL

/**********************************************************************
 * Level control, build 45.
 *
 * Two values, and what each means:
 *
 *   CurrentLevel (the ZCL attribute)  while the lamp is lit, its brightness.
 *       While it is OFF, the brightness its next plain On comes back to. A
 *       fade to off puts that brightness back once the lamp is dark, so a wall
 *       switch works without anybody preloading a level. Up to build 44 such a
 *       fade left 0 behind, and a plain On then lit the lamp at 0.
 *   levelInfo.currentLevel256         what is on the LEDs, in 8.8. The render
 *       path reads it through tuyaLight_levelWiden().
 *
 * A lamp that is OFF always comes up from dark. Fading from the stored level
 * instead made a room come on bright and dim down to where it should have been.
 *
 * Where a fade is follows from its start, its end and the ticks left, never
 * from adding up steps, so it lands exactly and a late tick costs nothing.
 *********************************************************************/

/**********************************************************************
 * LOCAL CONSTANTS
 */
/* Build 38. See MOES_RAMP_TICK_MS in tuyaLightCtrl.h for why this is 20 ms
 * and not the decisecond it used to be. */
#define ZCL_LEVEL_CHANGE_INTERVAL		MOES_RAMP_TICK_MS

/**********************************************************************
 * TYPEDEFS
 */
typedef struct{
	u16	currentLevel256;	/* on the LEDs now; CurrentLevel << 8 when no fade runs */
	u16 from;				/* start and end of the fade: levels in 8.8 for a Move, */
	u16 to;					/* else the matching places on the eye's scale (moes_dim.h) */
	u16 stepsTotal;
	u16 stepsRemaining;		/* ticks left; 0 = no fade */
	u8	finalLevel;			/* CurrentLevel once the fade is over */
	u8	endsOff;			/* fades to black, then Off; finalLevel is what an On returns to */
	u8	byRate;				/* a Move: nobody named a level, so the one it reaches counts */
}zcl_levelInfo_t;

/**********************************************************************
 * LOCAL VARIABLES
 */
static zcl_levelInfo_t levelInfo;

static ev_timer_event_t *levelTimerEvt = NULL;

/**********************************************************************
 * FUNCTIONS
 */

/*********************************************************************
 * @fn      tuyaLight_levelSteps
 *
 * @brief   ZCL transition time (deciseconds) -> fade ticks.
 */
static u16 tuyaLight_levelSteps(u16 transitionTimeDs)
{
	u32 steps;

	/* 0 and 0xFFFF mean "now", which is one tick and not a decisecond of them:
	 * zigbee2mqtt sends 0 for an ordinary brightness set. */
	if((transitionTimeDs == 0) || (transitionTimeDs == 0xFFFF)){
		return 1;
	}

	/* The time comes from the network unchecked, and five ticks per decisecond
	 * overflow a u16 long before 0xFFFF deciseconds do. */
	steps = (u32)transitionTimeDs * MOES_RAMP_STEPS_PER_DS;
	return (u16)((steps > 0xFFFFu) ? 0xFFFFu : steps);
}

/*********************************************************************
 * @fn      tuyaLight_levelDs
 *
 * @brief   Fade ticks -> the ZCL RemainingTime attribute, in deciseconds.
 *          Rounded up, so it reads 0 only once the fade is over.
 */
static u16 tuyaLight_levelDs(u16 steps)
{
	return (u16)(((u32)steps + (MOES_RAMP_STEPS_PER_DS - 1)) / MOES_RAMP_STEPS_PER_DS);
}

/*********************************************************************
 * @fn      tuyaLight_levelWiden
 *
 * @brief   See tuyaLightCtrl.h.
 */
u16 tuyaLight_levelWiden(u8 level)
{
	s32 diff = (s32)levelInfo.currentLevel256 - (((s32)level) << 8);

	if(diff < 0){
		diff = -diff;
	}

	/* Within one level, the wide value IS this level with the fraction a fade
	 * is on. Inclusive at exactly one: near black the wide value goes to 0
	 * while the attribute never reads below 1. Further apart, something wrote
	 * the attribute directly; believe the attribute. */
	if(diff <= 256){
		return levelInfo.currentLevel256;
	}

	return ((u16)level) << 8;
}

/*********************************************************************
 * @fn      tuyaLight_levelDark
 *
 * @brief   Nothing of this lamp can be seen yet: it is OFF, or it has only just
 *          started to come up from dark. A colour that arrives now is the
 *          colour it comes on in, not one to fade to in front of people.
 */
bool tuyaLight_levelDark(void)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	return !pOnOff->onOff ||
		   (levelInfo.stepsRemaining && (levelInfo.from == 0) && (levelInfo.to != 0) &&
			(levelInfo.currentLevel256 < 256u));
}

bool tuyaLight_levelGoingOff(void)
{
	return levelInfo.stepsRemaining && levelInfo.endsOff;
}

/*********************************************************************
 * @fn      tuyaLight_levelIntended
 *
 * @brief   The brightness this lamp is meant to have: where a fade is heading,
 *          or what it returns to while it fades to off.
 */
static u8 tuyaLight_levelIntended(void)
{
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();
	u8 level = pLevel->curLevel;

	if(levelInfo.stepsRemaining && (levelInfo.endsOff || !levelInfo.byRate)){
		level = levelInfo.finalLevel;
	}
	return (level < ZCL_LEVEL_ATTR_MIN_LEVEL) ? ZCL_LEVEL_ATTR_MIN_LEVEL : level;
}

/*********************************************************************
 * @fn      tuyaLight_levelPlace
 *
 * @brief   A level (8.8) as a place on the scale on which a fade moves evenly,
 *          and back. Each brightness curve has its own; both stay below 10 310,
 *          so that a place times 65 535 ticks fits an s32.
 */
static u16 tuyaLight_levelPlace(u16 level256)
{
	return (u16)(light_even() ? moes_dimEvenPlace256(level256) >> 3 : moes_dimSee256(level256));
}

static u16 tuyaLight_levelOfPlace(u16 place)
{
	return (u16)(light_even() ? moes_dimEvenLevel256((u32)place << 3) : moes_dimUnsee256(place));
}

/*********************************************************************
 * @fn      tuyaLight_levelAt
 *
 * @brief   Where the fade is now, in 8.8.
 *
 *          A Move travels evenly through the levels, because its rate is the
 *          command. Every other fade travels evenly through what the eye sees,
 *          so it looks the same all the way, whether it starts dark, ends dark
 *          or neither. This is about WHEN a fade passes a level, never about
 *          what a level looks like: level 127 renders the same whether a fade
 *          passes through it or stays there.
 */
static u16 tuyaLight_levelAt(void)
{
	s32 done = (s32)levelInfo.stepsTotal - (s32)levelInfo.stepsRemaining;
	s32 at;

	/* A Move spans 65 024 in at most 12 700 ticks, the eye's scale 10 309 in at
	 * most 65 535: both products are far inside an s32. */
	at = (s32)levelInfo.from +
		 (((s32)levelInfo.to - (s32)levelInfo.from) * done) / (s32)levelInfo.stepsTotal;

	return levelInfo.byRate ? (u16)at : tuyaLight_levelOfPlace((u16)at);
}

/*********************************************************************
 * @fn      tuyaLight_LevelTimerStop
 */
static void tuyaLight_LevelTimerStop(void)
{
	if(levelTimerEvt){
		TL_ZB_TIMER_CANCEL(&levelTimerEvt);
	}
}

/*********************************************************************
 * @fn      tuyaLight_levelRest
 *
 * @brief   No fade; the level is `level`. Draws nothing, and leaves the timer
 *          alone: the timer's own callback comes through here.
 */
static void tuyaLight_levelRest(u8 level)
{
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();

	levelInfo.stepsRemaining = 0;
	levelInfo.endsOff = FALSE;
	levelInfo.byRate = FALSE;
	levelInfo.currentLevel256 = ((u16)level) << 8;
	pLevel->curLevel = level;
	pLevel->remainingTime = 0;
}

/*********************************************************************
 * @fn      tuyaLight_levelTick
 *
 * @brief   Move the fade on by one tick and draw it.
 */
static void tuyaLight_levelTick(void)
{
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();
	u16 want;

	if(--levelInfo.stepsRemaining == 0){
		bool off = levelInfo.endsOff;

		tuyaLight_levelRest(levelInfo.finalLevel);
		if(off){
			tuyaLight_onoffByLevel(ZCL_CMD_ONOFF_OFF);
		}else{
			light_fresh();
		}
		return;
	}

	want = tuyaLight_levelAt();
	levelInfo.currentLevel256 = want;

	/* Never below 1: a lamp that is lit does not have level 0. */
	want = (want + 128u) >> 8;
	pLevel->curLevel = (want < ZCL_LEVEL_ATTR_MIN_LEVEL) ? ZCL_LEVEL_ATTR_MIN_LEVEL : (u8)want;
	pLevel->remainingTime = tuyaLight_levelDs(levelInfo.stepsRemaining);

	light_fresh();
}

/*********************************************************************
 * @fn      tuyaLight_levelTimerEvtCb
 *
 * @brief   timer event to process the level command
 *
 * @param	arg
 *
 * @return  0: timer continue on; -1: timer will be canceled
 */
static s32 tuyaLight_levelTimerEvtCb(void * arg)
{
	if(levelInfo.stepsRemaining){
		tuyaLight_levelTick();
	}

	if(levelInfo.stepsRemaining){
		return 0;
	}

	levelTimerEvt = NULL;
	return -1;
}

/*********************************************************************
 * @fn      tuyaLight_levelFade
 *
 * @brief   Start a fade from what is on the LEDs now. Its first tick happens
 *          here, so a fade of one tick is an immediate change.
 *
 * @param	target256	where the light goes, 8.8
 * @param	finalLevel	CurrentLevel once it is there
 */
static void tuyaLight_levelFade(u16 target256, u8 finalLevel, u16 steps, bool endsOff, bool byRate)
{
	levelInfo.from = byRate ? levelInfo.currentLevel256 : tuyaLight_levelPlace(levelInfo.currentLevel256);
	levelInfo.to = byRate ? target256 : tuyaLight_levelPlace(target256);
	levelInfo.finalLevel = finalLevel;
	levelInfo.endsOff = endsOff;
	levelInfo.byRate = byRate;

	tuyaLight_LevelTimerStop();
	if(steps > 1){
		levelTimerEvt = TL_ZB_TIMER_SCHEDULE(tuyaLight_levelTimerEvtCb, NULL, ZCL_LEVEL_CHANGE_INTERVAL);
		if(!levelTimerEvt){
			/* No timer is free: be there now rather than never. */
			steps = 1;
		}
	}
	levelInfo.stepsTotal = steps;
	levelInfo.stepsRemaining = steps;

	tuyaLight_levelTick();
}

/*********************************************************************
 * @fn      tuyaLight_levelGoOn
 *
 * @brief   Lit, at `level`. A lamp that was off comes up from dark.
 */
static void tuyaLight_levelGoOn(u8 level, u16 steps)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if(!pOnOff->onOff){
		levelInfo.currentLevel256 = 0;
	}

	/* The first tick comes before the On, while the lamp is still off, so the
	 * stored brightness is never on the LEDs, not even for a moment. */
	tuyaLight_levelFade(((u16)level) << 8, level, steps, FALSE, FALSE);
	tuyaLight_onoffByLevel(ZCL_CMD_ONOFF_ON);
}

/*********************************************************************
 * @fn      tuyaLight_levelGoOff
 *
 * @brief   Dark, then Off. `keep` is the brightness an On comes back to.
 */
static void tuyaLight_levelGoOff(u8 keep, u16 steps)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if(pOnOff->onOff){
		tuyaLight_levelFade(0, keep, steps, TRUE, FALSE);
	}else{
		/* Off already, and still an Off: a show may be lighting this lamp. */
		tuyaLight_onoffByLevel(ZCL_CMD_ONOFF_OFF);
	}
}

/*********************************************************************
 * @fn      tuyaLight_levelScene
 *
 * @brief   See tuyaLightCtrl.h.
 */
void tuyaLight_levelScene(bool on, u8 level, u16 transitionTime)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();
	u16 steps = tuyaLight_levelSteps(transitionTime);

	if(level < ZCL_LEVEL_ATTR_MIN_LEVEL){ level = ZCL_LEVEL_ATTR_MIN_LEVEL; }
	if(level > ZCL_LEVEL_ATTR_MAX_LEVEL){ level = ZCL_LEVEL_ATTR_MAX_LEVEL; }

	if(on){
		tuyaLight_levelGoOn(level, steps);
	}else{
		if(!pOnOff->onOff){
			tuyaLight_LevelTimerStop();
			tuyaLight_levelRest(level);
		}
		tuyaLight_levelGoOff(level, steps);
	}
}

/*********************************************************************
 * @fn      tuyaLight_levelOnOffCmd
 *
 * @brief   See tuyaLightCtrl.h.
 */
bool tuyaLight_levelOnOffCmd(u8 *cmd)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();
	bool leaving = levelInfo.stepsRemaining && levelInfo.endsOff;
	u8 level = tuyaLight_levelIntended();

	/* A lamp that is fading to off still reads ON, but the person who presses
	 * the switch again sees it going out and wants it back. */
	if(*cmd == ZCL_CMD_ONOFF_TOGGLE){
		*cmd = (pOnOff->onOff && !leaving) ? ZCL_CMD_ONOFF_OFF : ZCL_CMD_ONOFF_ON;
	}

	if((*cmd == ZCL_CMD_ONOFF_ON) && pOnOff->onOff && !leaving){
		/* Lit already. A fade under way goes where it was told to. */
		return FALSE;
	}

	if(pLevel->onOffTransitionTime && ((*cmd == ZCL_CMD_ONOFF_ON) || pOnOff->onOff)){
		u16 steps = tuyaLight_levelSteps(pLevel->onOffTransitionTime);

		if(*cmd == ZCL_CMD_ONOFF_ON){
			tuyaLight_levelGoOn(level, steps);
		}else if(!leaving){
			tuyaLight_levelGoOff(level, steps);
		}
		return TRUE;
	}

	/* The switch works at once. A fade that was under way counts as finished. */
	if(levelInfo.stepsRemaining){
		tuyaLight_LevelTimerStop();
		tuyaLight_levelRest(level);
	}
	return FALSE;
}

/*********************************************************************
 * @fn      tuyaLight_levelFadeOff
 *
 * @brief   See tuyaLightCtrl.h.
 */
void tuyaLight_levelFadeOff(u16 transitionTime)
{
	tuyaLight_levelGoOff(tuyaLight_levelIntended(), tuyaLight_levelSteps(transitionTime));
}

/*********************************************************************
 * @fn      tuyaLight_levelInit
 *
 * @brief   Bring the wide level in line with the attribute, unless a fade is
 *          using it. For boot and the end of a show.
 */
void tuyaLight_levelInit(void)
{
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();

	if(levelInfo.stepsRemaining == 0){
		levelInfo.currentLevel256 = ((u16)pLevel->curLevel) << 8;
	}
}

/*********************************************************************
 * @fn      tuyaLight_updateLevel
 *
 * @brief
 *
 * @param   None
 *
 * @return  None
 */
void tuyaLight_updateLevel(void)
{
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();

	hwLight_levelUpdate(pLevel->curLevel);
}

/*********************************************************************
 * @fn      tuyaLight_levelTransitionCancel
 *
 * @brief   See tuyaLightCtrl.h.
 */
void tuyaLight_levelTransitionCancel(void)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if(levelInfo.stepsRemaining){
		if(levelInfo.endsOff){
			pOnOff->onOff = ZCL_ONOFF_STATUS_OFF;
			pOnOff->onTime = 0;
			lightFx_zclOnOff(ZCL_ONOFF_STATUS_OFF);
		}
		tuyaLight_levelRest(tuyaLight_levelIntended());
		gLightCtx.lightAttrsChanged = TRUE;
	}
	tuyaLight_LevelTimerStop();
}

/*********************************************************************
 * @fn      tuyaLight_moveToLevelProcess
 *
 * @brief
 *
 * @param	cmdId
 * @param	cmd
 *
 * @return	None
 */
static void tuyaLight_moveToLevelProcess(u8 cmdId, moveToLvl_t *cmd)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();
	u16 steps = tuyaLight_levelSteps(cmd->transitionTime);
	u8 level = (cmd->level > ZCL_LEVEL_ATTR_MAX_LEVEL) ? ZCL_LEVEL_ATTR_MAX_LEVEL : cmd->level;

	if(cmdId == ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF){
		/* The level asked for decides, not the direction of travel: an ON from
		 * zigbee2mqtt often names a level at or below the stored one. */
		if(level > ZCL_LEVEL_ATTR_MIN_LEVEL){
			tuyaLight_levelGoOn(level, steps);
		}else{
			tuyaLight_levelGoOff(tuyaLight_levelIntended(), steps);
		}
		return;
	}

	if(level < ZCL_LEVEL_ATTR_MIN_LEVEL){
		level = ZCL_LEVEL_ATTR_MIN_LEVEL;
	}

	if(!pOnOff->onOff){
		/* Off: this is the brightness for the next On. The hallway's wall
		 * switch gets its day and night level this way. */
		tuyaLight_LevelTimerStop();
		tuyaLight_levelRest(level);
		light_fresh();
		return;
	}

	tuyaLight_levelFade(((u16)level) << 8, level, steps, FALSE, FALSE);
}

/*********************************************************************
 * @fn      tuyaLight_moveProcess
 *
 * @brief   Hold to dim. Runs until it is stopped or reaches the end.
 *
 * @param	cmdId
 * @param	cmd
 *
 * @return	None
 */
static void tuyaLight_moveProcess(u8 cmdId, move_t *cmd)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();
	bool withOnOff = (cmdId == ZCL_CMD_LEVEL_MOVE_WITH_ON_OFF);
	bool up = (cmd->moveMode == LEVEL_MOVE_UP);
	u8 keep = tuyaLight_levelIntended();
	u16 target256;
	u32 span;
	u32 steps;

	if(!pOnOff->onOff){
		if(!(up && withOnOff)){
			/* Off stays off, and so does the brightness its next On has. It
			 * used to move unseen, and the next On started from there. */
			light_fresh();
			return;
		}
		levelInfo.currentLevel256 = 0;
	}

	if(up){
		target256 = ((u16)ZCL_LEVEL_ATTR_MAX_LEVEL) << 8;
	}else{
		target256 = withOnOff ? 0 : (((u16)ZCL_LEVEL_ATTR_MIN_LEVEL) << 8);
	}

	span = (target256 > levelInfo.currentLevel256) ? (u32)(target256 - levelInfo.currentLevel256)
												   : (u32)(levelInfo.currentLevel256 - target256);

	/* The rate comes from the network unchecked, and this chip's divider hangs
	 * on zero: go there at once, as before. At 1 level a second the way is
	 * 12 700 ticks. */
	steps = cmd->rate ? (span * (10u * MOES_RAMP_STEPS_PER_DS)) / ((u32)cmd->rate << 8) : 1u;
	if(steps == 0){
		steps = 1;
	}

	if(up){
		tuyaLight_levelFade(target256, ZCL_LEVEL_ATTR_MAX_LEVEL, (u16)steps, FALSE, TRUE);
		if(withOnOff){
			tuyaLight_onoffByLevel(ZCL_CMD_ONOFF_ON);
		}
	}else if(withOnOff){
		tuyaLight_levelFade(target256, keep, (u16)steps, TRUE, TRUE);
	}else{
		tuyaLight_levelFade(target256, ZCL_LEVEL_ATTR_MIN_LEVEL, (u16)steps, FALSE, TRUE);
	}
}

/*********************************************************************
 * @fn      tuyaLight_stepProcess
 *
 * @brief   One tap brighter or dimmer. Counted from where a running fade is
 *          heading, so two quick taps are two steps.
 *
 * @param	cmdId
 * @param	cmd
 *
 * @return	None
 */
static void tuyaLight_stepProcess(u8 cmdId, step_t *cmd)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();
	bool withOnOff = (cmdId == ZCL_CMD_LEVEL_STEP_WITH_ON_OFF);
	bool up = (cmd->stepMode == LEVEL_STEP_UP);
	u16 steps = tuyaLight_levelSteps(cmd->transitionTime);
	u8 from = tuyaLight_levelIntended();
	s32 level = (s32)from + (up ? (s32)cmd->stepSize : -(s32)cmd->stepSize);

	if(!pOnOff->onOff && !(up && withOnOff)){
		light_fresh();
		return;
	}

	if(!up && withOnOff && (level <= (s32)ZCL_LEVEL_ATTR_MIN_LEVEL)){
		tuyaLight_levelGoOff(from, steps);
		return;
	}

	if(level < (s32)ZCL_LEVEL_ATTR_MIN_LEVEL){ level = (s32)ZCL_LEVEL_ATTR_MIN_LEVEL; }
	if(level > (s32)ZCL_LEVEL_ATTR_MAX_LEVEL){ level = (s32)ZCL_LEVEL_ATTR_MAX_LEVEL; }

	if(up && withOnOff){
		tuyaLight_levelGoOn((u8)level, steps);
	}else{
		tuyaLight_levelFade(((u16)level) << 8, (u8)level, steps, FALSE, FALSE);
	}
}

/*********************************************************************
 * @fn      tuyaLight_stopProcess
 *
 * @brief   Stay at what the LEDs show now. A lamp stopped on its way to off
 *          stays on. With no fade running there is nothing to stop, and a show
 *          is left alone.
 */
static void tuyaLight_stopProcess(void)
{
	zcl_levelAttr_t *pLevel = zcl_levelAttrGet();

	if(levelInfo.stepsRemaining){
		tuyaLight_LevelTimerStop();
		tuyaLight_levelRest(pLevel->curLevel);
		light_fresh();
	}
}

/*********************************************************************
 * @fn      tuyaLight_levelCb
 *
 * @brief   Handler for ZCL LEVEL command. This function will set LEVEL attribute first.
 *
 * @param	pAddrInfo
 * @param   cmd - level cluster command id
 * @param   cmdPayload
 *
 * @return  status_t
 */
status_t tuyaLight_levelCb(zclIncomingAddrInfo_t *pAddrInfo, u8 cmdId, void *cmdPayload)
{
	if(pAddrInfo->dstEp == TUYA_LIGHT_ENDPOINT){
		switch(cmdId){
			case ZCL_CMD_LEVEL_MOVE_TO_LEVEL:
			case ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF:
				tuyaLight_moveToLevelProcess(cmdId, (moveToLvl_t *)cmdPayload);
				break;
			case ZCL_CMD_LEVEL_MOVE:
			case ZCL_CMD_LEVEL_MOVE_WITH_ON_OFF:
				tuyaLight_moveProcess(cmdId, (move_t *)cmdPayload);
				break;
			case ZCL_CMD_LEVEL_STEP:
			case ZCL_CMD_LEVEL_STEP_WITH_ON_OFF:
				tuyaLight_stepProcess(cmdId, (step_t *)cmdPayload);
				break;
			case ZCL_CMD_LEVEL_STOP:
			case ZCL_CMD_LEVEL_STOP_WITH_ON_OFF:
				tuyaLight_stopProcess();
				break;
			default:
				break;
		}
	}

	return ZCL_STA_SUCCESS;
}

#endif	/* ZCL_LEVEL_CTRL */

#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
