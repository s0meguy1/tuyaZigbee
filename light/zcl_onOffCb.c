/********************************************************************************************************
 * @file    zcl_onOffCb.c
 *
 * @brief   This is the source file for zcl_onOffCb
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

/**********************************************************************
 * LOCAL CONSTANTS
 */
#define ZCL_ONOFF_TIMER_INTERVAL		100    //the timer interval to change the offWaitTime/onTime attribute of the ONOFF cluster

/**********************************************************************
 * LOCAL VARIABLES
 */
static ev_timer_event_t *onWithTimedOffTimerEvt = NULL;

/* Defined below the timed-off callback. A plain On must cancel an old timer
 * before it can consume stale OnTime/OffWaitTime state. */
static void tuyaLight_OnWithTimedOffTimerStop(void);

/**********************************************************************
 * FUNCTIONS
 */

/*********************************************************************
 * @fn      tuyaLight_onoff
 *
 * @brief
 *
 * @param   ZCL_CMD_ONOFF_ON / ZCL_ONOFF_STATUS_OFF
 *
 * @return  None
 */
static void tuyaLight_onoffApply(u8 cmd, bool cancelTimedOff)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	/* ZCL On (0x01) is a new manual intent, not a continuation of an older
	 * On-With-Timed-Off transaction. The two countdown attributes are runtime
	 * state only; clear them and remove the outstanding callback before the
	 * output update so that a stale timer can never turn this new On back off.
	 *
	 * On-With-Timed-Off itself deliberately passes FALSE below after it has
	 * installed its fresh values, preserving its max/min command semantics. */
	if(cancelTimedOff && cmd == ZCL_CMD_ONOFF_ON){
		pOnOff->onTime = 0;
		pOnOff->offWaitTime = 0;
		tuyaLight_OnWithTimedOffTimerStop();
	}

	if(cmd == ZCL_CMD_ONOFF_ON){
		pOnOff->globalSceneControl = TRUE;

		pOnOff->onOff = ZCL_ONOFF_STATUS_ON;
		if(pOnOff->onTime == 0){
			pOnOff->offWaitTime = 0;
		}
	}else if(cmd == ZCL_CMD_ONOFF_OFF){
		pOnOff->onOff = ZCL_ONOFF_STATUS_OFF;
		pOnOff->onTime = 0;
	}else{
		if(pOnOff->onOff == ZCL_ONOFF_STATUS_OFF){
			pOnOff->globalSceneControl = TRUE;

			pOnOff->onOff = ZCL_ONOFF_STATUS_ON;
			if(pOnOff->onTime == 0){
				pOnOff->offWaitTime = 0;
			}
		}else{
			pOnOff->onOff = ZCL_ONOFF_STATUS_OFF;
			pOnOff->onTime = 0;
		}
	}

	/* On and Off are answered at once, also in the middle of a blink. */
	light_blink_cancel();

	/* Build 36: under takeover policy 1 an OFF blacks a running effect out
	 * and an ON brings it back, instead of stopping it. light_fresh() then
	 * leaves the output with the engine. */
	lightFx_zclOnOff(pOnOff->onOff);

	light_fresh();

#ifdef ZCL_SCENE
	zcl_sceneAttr_t *pScene = zcl_sceneAttrGet();
	pScene->sceneValid = 0;
#endif
}

/* On, Off and Toggle from outside: the network, a button, the end of an
 * On-With-Timed-Off. */
void tuyaLight_onoff(u8 cmd)
{
#ifdef ZCL_LEVEL_CTRL
	/* The level code settles a fade that is under way, and knows what a Toggle
	 * means in the middle of one. */
	if(tuyaLight_levelOnOffCmd(&cmd)){
		return;
	}
#endif
	/* Only the literal plain On command cancels timed-off state;
	 * On-With-Timed-Off uses the private apply helper below. */
	tuyaLight_onoffApply(cmd, TRUE);
}

/* The level code switching the lamp as part of a level command. It must not come
 * back to itself through tuyaLight_levelOnOffCmd(). */
void tuyaLight_onoffByLevel(u8 cmd)
{
	tuyaLight_onoffApply(cmd, TRUE);
}

/*********************************************************************
 * @fn      tuyaLight_OnWithTimedOffTimerCb
 *
 * @brief   timer event to process the ON_WITH_TIMED_OFF command
 *
 * @param   arg
 *
 * @return  0: timer continue on; -1: timer will be canceled
 */
static s32 tuyaLight_OnWithTimedOffTimerCb(void *arg)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if((pOnOff->onOff == ZCL_ONOFF_STATUS_ON) && pOnOff->onTime){
		pOnOff->onTime--;
		if(pOnOff->onTime <= 0){
			pOnOff->offWaitTime = 0;
			tuyaLight_onoff(ZCL_CMD_ONOFF_OFF);
		}
	}

	if((pOnOff->onOff == ZCL_ONOFF_STATUS_OFF) && pOnOff->offWaitTime){
		pOnOff->offWaitTime--;
		if(pOnOff->offWaitTime <= 0){
			onWithTimedOffTimerEvt = NULL;
			return -1;
		}
	}

	if(pOnOff->onTime || pOnOff->offWaitTime){
		return 0;
	}else{
		onWithTimedOffTimerEvt = NULL;
		return -1;
	}
}

/*********************************************************************
 * @fn      tuyaLight_OnWithTimedOffTimerStop
 *
 * @brief   force to stop the OnWithTimedOff timer
 *
 * @param
 *
 * @return
 */
static void tuyaLight_OnWithTimedOffTimerStop(void)
{
	if(onWithTimedOffTimerEvt){
		TL_ZB_TIMER_CANCEL(&onWithTimedOffTimerEvt);
	}
}

/*********************************************************************
 * @fn      tuyaLight_onoff_onWithTimedOffProcess
 *
 * @brief
 *
 * @param   cmd
 *
 * @return  None
 */
static void tuyaLight_onoff_onWithTimedOffProcess(zcl_onoff_onWithTimeOffCmd_t *cmd)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if(cmd->onOffCtrl.bits.acceptOnlyWhenOn && (pOnOff->onOff == ZCL_ONOFF_STATUS_OFF)){
		return;
	}

	if(pOnOff->offWaitTime && (pOnOff->onOff == ZCL_ONOFF_STATUS_OFF)){
		pOnOff->offWaitTime = min2(pOnOff->offWaitTime, cmd->offWaitTime);
	}else{
#ifdef ZCL_LEVEL_CTRL
		/* Before the times are set: an On cancels the ones it finds. */
		u8 on = ZCL_CMD_ONOFF_ON;
		(void)tuyaLight_levelOnOffCmd(&on);
#endif
		pOnOff->onTime = max2(pOnOff->onTime, cmd->onTime);
		pOnOff->offWaitTime = cmd->offWaitTime;
		/* Do not route through the public plain-On entry: that would erase the
		 * just-installed timed-off values and defeat this command. */
		tuyaLight_onoffApply(ZCL_CMD_ONOFF_ON, FALSE);
	}

	if((pOnOff->onTime < 0xFFFF) && (pOnOff->offWaitTime < 0xFFFF)){
		if(pOnOff->onTime || pOnOff->offWaitTime){
			tuyaLight_OnWithTimedOffTimerStop();
			onWithTimedOffTimerEvt = TL_ZB_TIMER_SCHEDULE(tuyaLight_OnWithTimedOffTimerCb, NULL, ZCL_ONOFF_TIMER_INTERVAL);
		}
	}
}

/*********************************************************************
 * @fn      tuyaLight_onoff_offWithEffectProcess
 *
 * @brief   Off, the way some remotes send it. The standard's effects differ in
 *          how they fade; here all of them are its default fade of 0.8 s,
 *          except the variant that asks for none.
 *
 * @param   cmd
 *
 * @return  None
 */
static void tuyaLight_onoff_offWithEffectProcess(zcl_onoff_offWithEffectCmd_t *cmd)
{
#ifdef ZCL_LEVEL_CTRL
	if(!((cmd->effectId == 0) && (cmd->effectVariant == 1))){
		tuyaLight_levelFadeOff(8);
		return;
	}
#endif
	tuyaLight_onoff(ZCL_CMD_ONOFF_OFF);
}

/*********************************************************************
 * @fn      tuyaLight_onOffCb
 *
 * @brief   Handler for ZCL ONOFF command. This function will set ONOFF attribute first.
 *
 * @param	pAddrInfo
 * @param   cmdId - onoff cluster command id
 * @param	cmdPayload
 *
 * @return  status_t
 */
status_t tuyaLight_onOffCb(zclIncomingAddrInfo_t *pAddrInfo, u8 cmdId, void *cmdPayload)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	if(pAddrInfo->dstEp == TUYA_LIGHT_ENDPOINT){
		switch(cmdId){
			case ZCL_CMD_ONOFF_ON:
			case ZCL_CMD_ONOFF_OFF:
			case ZCL_CMD_ONOFF_TOGGLE:
				tuyaLight_onoff(cmdId);
				break;
			case ZCL_CMD_OFF_WITH_EFFECT:
				/* The "global scene" of the standard is what the lamp looked
				 * like before. It keeps its colour and brightness while it is
				 * off anyway, so the recall below is a plain On. */
				pOnOff->globalSceneControl = FALSE;
				tuyaLight_onoff_offWithEffectProcess((zcl_onoff_offWithEffectCmd_t *)cmdPayload);
				break;
			case ZCL_CMD_ON_WITH_RECALL_GLOBAL_SCENE:
				if(pOnOff->globalSceneControl == FALSE){
					tuyaLight_onoff(ZCL_CMD_ONOFF_ON);
				}
				break;
			case ZCL_CMD_ON_WITH_TIMED_OFF:
				tuyaLight_onoff_onWithTimedOffProcess((zcl_onoff_onWithTimeOffCmd_t *)cmdPayload);
				break;
			default:
				break;
		}
	}

	return ZCL_STA_SUCCESS;
}

#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
