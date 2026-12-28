/********************************************************************************************************
 * @file    moes_health.c
 *
 * @brief   See moes_health.h.
 *
 * @date    2026
 *******************************************************************************************************/

#if (__PROJECT_TL_DIMMABLE_LIGHT__)

#include "../common/comm_cfg.h"
#include "tl_common.h"
#include "zb_api.h"
#include "zcl_include.h"
#include "ota.h"
#include "moes_bootmark.h"
#include "moes_health.h"
#include "moes_hub.h"
#include "moes_nvheal.h"
#include "moes_nvitems.h"
#include "moes_rescue.h"
#include "version_cfg.h"

#if MOES_TS0505B

#define HEALTH_SAVE_S           1	/* after the start */
#define HEALTH_SAVE_LATER_S     60	/* in a row of faults: a start that gets this far, or ... */
#define HEALTH_UNSAVED_MAX      32	/* ... every 32nd */
#define HEALTH_CRASHES          4	/* so many starts in a row that ended in a fault: do without what can wait */
#define HEALTH_ANNOUNCE_S       3	/* after it is on the network; + up to 127 if the power came back, for the whole house */
#define HEALTH_ANNOUNCES        2	/* so often ... */
#define HEALTH_ANNOUNCE_AGAIN_S 20	/* ... this far apart: by then every neighbour has reported to it once */
#define HEALTH_CHECK_S          10	/* the program check begins */
#define HEALTH_CHECK_SLICE      128	/* bytes per pass of the main loop */

/* As in the SDK's ota.c, which keeps them to itself. */
#define APP_SIZE_OFFSET         0x18
#ifndef TL_IMAGE_START_FLAG
#define TL_IMAGE_START_FLAG     0x4b
#endif

#define HEALTH_BUILD            ((u8)((FILE_VERSION) >> 16))

/* As it lies in the settings: eight bytes, never another length (moes_nvitems.h). */
typedef struct{
	u16 starts;
	u16 faults;
	u8  lastFault;
	u8  lastWipe;
	u8  build;			/* the firmware that wrote it */
	u8  hubRestarts;	/* 0xFF = 0: until build 46 always */
}health_item_t;
typedef char health_item_is_8_bytes[(sizeof(health_item_t) == 8) ? 1 : -1];

extern ota_preamble_t tuyaLight_otaInfo;
extern u8 ev_timer_poolUsed(void);
extern u8 ev_timer_poolPeak(void);

moes_health_t g_moesHealth;
u8 g_moesCrystalTrim = 0;

static u32  s_tick;				/* when the last second was full */
static u8   s_saveAt;			/* s since the start, 0 = done */
static u8   s_announceIn;		/* s, 0 = not */
static u8   s_announces;		/* how many so far */
static bool s_announceSoon;		/* the hub waits for it */
static bool s_newBuild;
static u32  s_checkAt, s_checkEnd, s_checkSum;

static u16 health_add(u16 a, u16 b)
{
	return ((u32)a + b > 0xFFFF) ? 0xFFFF : (u16)(a + b);
}

void moes_healthInit(void)
{
	health_item_t item;
	u8 unsaved = moes_bootMarkUnsaved();
	u8 reason = g_moesBootMarkPrev;
	bool fault;

	if(moes_nvReadExact(MOES_NV_ITEM_HEALTH, sizeof(item), &item) != NV_SUCC){
		memset((u8 *)&item, 0, sizeof(item));
		/* Its first start with a firmware that keeps these numbers, and the one
		 * before had no way to say that it restarted for an update. Only the first:
		 * a lamp that dies before it can write this item is a lamp that crashes. */
		if((reason == MOES_RESTART_SILENT) && !unsaved && !moes_nvHealErased()){
			reason = g_moesBootMarkPrev = MOES_RESTART_UPDATE;
		}
	}
	fault = moes_bootMarkIsFault(reason);
	/* The same build can be installed again too, over a damaged one. Not after a
	 * fault: one message can cause it in the whole house, and again at every start. */
	s_newBuild = (item.build != HEALTH_BUILD);
	s_announceSoon = s_newBuild || (reason == MOES_RESTART_UPDATE) || (reason == MOES_RESTART_HUB);

	/* Every start that is not in the settings yet came after a fault: see below. */
	g_moesHealth.starts = health_add(item.starts, unsaved + 1);
	g_moesHealth.faults = health_add(item.faults, unsaved + (fault ? 1 : 0));
	g_moesHealth.lastFault = fault ? reason : item.lastFault;
	g_moesHealth.lastWipe = item.lastWipe;
	g_moesHub.restarts = (item.hubRestarts == 0xFF) ? 0 : item.hubRestarts;
	if((reason == MOES_RESTART_HUB) && (g_moesHub.restarts < 0xFE)){
		g_moesHub.restarts++;
	}
	if(moes_nvHealErased()){
		g_moesHealth.lastWipe = (reason == MOES_RESTART_GESTURE) ? MOES_WIPE_GESTURE :
								(reason == MOES_RESTART_LEAVE) ? MOES_WIPE_LEAVE : MOES_WIPE_FOREIGN;
	}

	/* One write for a start. Not in a row of faults, which would wear out the
	 * flash: there the starts are counted in a register, and written by the first
	 * one that lasts. */
	s_saveAt = (fault && moes_rescuePrevYoung() && (unsaved + 1 < HEALTH_UNSAVED_MAX)) ? HEALTH_SAVE_LATER_S
																					   : HEALTH_SAVE_S;
	s_tick = clock_time();
}

bool moes_healthCrashing(void)
{
	return moes_bootMarkIsFault(g_moesBootMarkPrev) && (moes_bootMarkUnsaved() >= HEALTH_CRASHES);
}

bool moes_healthNewBuild(void)
{
	return s_newBuild;
}

static void health_save(void)
{
	health_item_t item;

	item.starts = g_moesHealth.starts;
	item.faults = g_moesHealth.faults;
	item.lastFault = g_moesHealth.lastFault;
	item.lastWipe = g_moesHealth.lastWipe;
	item.build = HEALTH_BUILD;
	item.hubRestarts = g_moesHub.restarts;
	nv_flashWriteNew(1, NV_MODULE_APP, MOES_NV_ITEM_HEALTH, sizeof(item), (u8 *)&item);
	moes_bootMarkSaved();
}

/* The hub offers an update only to a lamp with a lower version than the file's.
 * So this lamp can get the build it was made with once more. */
static void health_damaged(void)
{
	g_moesHealth.program = MOES_PROGRAM_DAMAGED;
	tuyaLight_otaInfo.fileVer = FILE_VERSION - 1;
	zcl_attr_currFileVer = FILE_VERSION - 1;
}

/* A slice of the program at a time, the way the bootloader checks an image. */
static void health_check(void)
{
	u8 data[HEALTH_CHECK_SLICE];
	u32 stored, n;

	if(!s_checkEnd){
		flash_read(APP_IMAGE_ADDR + APP_SIZE_OFFSET, sizeof(n), (u8 *)&n);
		if((n <= HEALTH_CHECK_SLICE) || (n > FLASH_OTA_IMAGE_MAX_SIZE)){
			health_damaged();
			return;
		}
		s_checkEnd = n - sizeof(stored);
		s_checkSum = 0xffffffff;
	}

	n = s_checkEnd - s_checkAt;
	if(n > HEALTH_CHECK_SLICE){
		n = HEALTH_CHECK_SLICE;
	}
	flash_read(APP_IMAGE_ADDR + s_checkAt, n, data);
	if(s_checkAt == 0){
		data[FLASH_TLNK_FLAG_OFFSET] = TL_IMAGE_START_FLAG;
	}
	s_checkSum = xcrc32(data, n, s_checkSum);
	s_checkAt += n;

	if(s_checkAt >= s_checkEnd){
		flash_read(APP_IMAGE_ADDR + s_checkEnd, sizeof(stored), (u8 *)&stored);
		g_moesHealth.programSum = s_checkSum;
		if(stored == s_checkSum){
			g_moesHealth.program = MOES_PROGRAM_RIGHT;
		}else{
			health_damaged();
		}
	}
}

void moes_healthTask(void)
{
	u8 used;

	if(clock_time_exceed(s_tick, 1000 * 1000)){
		s_tick += 1000 * 1000 * 16;
		g_moesHealth.uptime++;

		used = ev_timer_poolUsed();
		g_moesHealth.timersFree = (used < TIMER_EVENT_NUM) ? TIMER_EVENT_NUM - used : 0;
		used = ev_timer_poolPeak();
		g_moesHealth.timersFreeLeast = (used < TIMER_EVENT_NUM) ? TIMER_EVENT_NUM - used : 0;

		if(s_saveAt && (g_moesHealth.uptime >= s_saveAt)){
			s_saveAt = 0;
			health_save();
		}
		if(s_announceIn && (--s_announceIn == 0)){
			zb_zdoSendDevAnnance();
			/* Nobody acknowledges a broadcast, and the hub waits two minutes for one that
			 * is lost after an update. */
			if(++s_announces < HEALTH_ANNOUNCES){
				s_announceIn = HEALTH_ANNOUNCE_AGAIN_S;
			}
		}
		moes_hubSecond();
	}

	if((g_moesHealth.program == MOES_PROGRAM_UNCHECKED) && (g_moesHealth.uptime >= HEALTH_CHECK_S)){
		health_check();
	}
}

void moes_healthOnNetwork(void)
{
	if(!s_announces && !s_announceIn){
		s_announceIn = HEALTH_ANNOUNCE_S + (s_announceSoon ? 0 : (zb_random() & 127));
	}
}

void moes_healthJoined(void)
{
	g_moesHealth.joins = health_add(g_moesHealth.joins, 1);
}

void moes_healthSent(void *arg)
{
	if(((apsdeDataConf_t *)arg)->status != APS_STATUS_SUCCESS){
		g_moesHealth.undelivered = health_add(g_moesHealth.undelivered, 1);
	}
	moes_hubSent(arg);
}

#endif  /* MOES_TS0505B */
#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
