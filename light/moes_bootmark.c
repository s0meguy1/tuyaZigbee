/********************************************************************************************************
 * @file    moes_bootmark.c
 *
 * @brief   See moes_bootmark.h.
 *
 * @date    2026
 *******************************************************************************************************/

#if (__PROJECT_TL_DIMMABLE_LIGHT__)

#include "../common/comm_cfg.h"
#include "tl_common.h"
#include "moes_bootmark.h"

#if MOES_TS0505B

#define MOES_REASON_REG     DEEP_ANA_REG1	/* 0x3b */
#define MOES_UNSAVED_REG    DEEP_ANA_REG0	/* 0x3a */
#define MOES_UNSAVED_MAX    0xFE

/* The SDK records the failing code here before invoking our handler
 * (proj/os/ev.c:33). It is not declared in any header. */
extern volatile u16 T_evtExcept[4];

u8 g_moesBootMarkPrev = 0;
static u8 s_unsaved = 0;

void moes_bootMarkInit(void)
{
	u8 unsaved = analog_read(MOES_UNSAVED_REG);

	g_moesBootMarkPrev = analog_read(MOES_REASON_REG);
	analog_write(MOES_REASON_REG, MOES_RESTART_POWER);

	if(unsaved){
		s_unsaved = unsaved - 1;
		if(g_moesBootMarkPrev == MOES_RESTART_POWER){
			g_moesBootMarkPrev = MOES_RESTART_SILENT;
		}
	}else{
		s_unsaved = 0;
	}

	/* This start counts among them until it is in the settings. */
	analog_write(MOES_UNSAVED_REG, 1 + ((s_unsaved < MOES_UNSAVED_MAX) ? s_unsaved + 1 : MOES_UNSAVED_MAX));
}

void moes_bootMarkSet(u8 code)
{
	analog_write(MOES_REASON_REG, code);
}

bool moes_bootMarkIsSet(void)
{
	return (analog_read(MOES_REASON_REG) != MOES_RESTART_POWER) ? TRUE : FALSE;
}

void moes_bootMarkException(void)
{
	u8 code = (u8)T_evtExcept[1];

	/* code + 1, so that 0 can mean the power. The SDK's codes end at 0x80. */
	analog_write(MOES_REASON_REG, (code >= MOES_RESTART_SILENT - 1) ? MOES_RESTART_SILENT - 1 : (u8)(code + 1));
}

bool moes_bootMarkIsFault(u8 code)
{
	return ((code != MOES_RESTART_POWER) && (code != MOES_RESTART_UPDATE) && (code != MOES_RESTART_HUB) &&
			(code != MOES_RESTART_GESTURE) && (code != MOES_RESTART_LEAVE)) ? TRUE : FALSE;
}

bool moes_bootMarkIsOwn(u8 code)
{
	return ((code != MOES_RESTART_POWER) && (code != MOES_RESTART_SILENT) &&
			(code != MOES_RESTART_GESTURE) && (code != MOES_RESTART_LEAVE)) ? TRUE : FALSE;
}

u8 moes_bootMarkUnsaved(void)
{
	return s_unsaved;
}

void moes_bootMarkSaved(void)
{
	s_unsaved = 0;
	analog_write(MOES_UNSAVED_REG, 1);
}

#endif  /* MOES_TS0505B */
#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
