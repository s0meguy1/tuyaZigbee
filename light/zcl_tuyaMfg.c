/********************************************************************************************************
 * @file    zcl_tuyaMfg.c
 *
 * @brief   See zcl_tuyaMfg.h.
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
#include "light_effects.h"
#include "moes_fxwire.h"
#include "zcl_tuyaMfg.h"
#include "moes_bootmark.h"
#include "moes_health.h"
#include "moes_hub.h"

/* ---- ZCL attributes: read straight from the engine's state ---- */
static const zclAttrInfo_t tuyaFx_attrTbl[] = {
	{ ZCL_ATTRID_TUYA_FX_EFFECT, ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ | ACCESS_CONTROL_REPORTABLE, (u8*)&g_moesFx.effect },
	{ ZCL_ATTRID_TUYA_FX_SPEED,  ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ | ACCESS_CONTROL_REPORTABLE, (u8*)&g_moesFx.speed  },
	{ ZCL_ATTRID_TUYA_FX_PHASE,  ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ | ACCESS_CONTROL_REPORTABLE, (u8*)&g_moesFx.phase  },
	/* Build 24, and the rest from build 45. Read-only and NOT reportable: there
	 * for whoever asks, and no slot of the reporting table is spent on them. */
	{ ZCL_ATTRID_TUYA_DIAG_LAST_BOOT,    ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesBootMarkPrev },
	{ ZCL_ATTRID_TUYA_DIAG_UPTIME,       ZCL_DATA_TYPE_UINT32, ACCESS_CONTROL_READ, (u8*)&g_moesHealth.uptime },
	{ ZCL_ATTRID_TUYA_DIAG_STARTS,       ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_moesHealth.starts },
	{ ZCL_ATTRID_TUYA_DIAG_FAULTS,       ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_moesHealth.faults },
	{ ZCL_ATTRID_TUYA_DIAG_LAST_FAULT,   ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHealth.lastFault },
	{ ZCL_ATTRID_TUYA_DIAG_LAST_WIPE,    ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHealth.lastWipe },
	{ ZCL_ATTRID_TUYA_DIAG_JOINS,        ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_moesHealth.joins },
	{ ZCL_ATTRID_TUYA_DIAG_UNDELIVERED,  ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_moesHealth.undelivered },
	{ ZCL_ATTRID_TUYA_DIAG_CHANNEL_BUSY, ZCL_DATA_TYPE_UINT32, ACCESS_CONTROL_READ, (u8*)&g_sysDiags.macTxCcaFail },
	{ ZCL_ATTRID_TUYA_DIAG_TIMERS_FREE,  ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHealth.timersFree },
	{ ZCL_ATTRID_TUYA_DIAG_TIMERS_LEAST, ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHealth.timersFreeLeast },
	{ ZCL_ATTRID_TUYA_DIAG_PROGRAM_SUM,  ZCL_DATA_TYPE_UINT32, ACCESS_CONTROL_READ, (u8*)&g_moesHealth.programSum },
	{ ZCL_ATTRID_TUYA_DIAG_PROGRAM,      ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHealth.program },
	{ ZCL_ATTRID_TUYA_DIAG_CRYSTAL_TRIM, ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesCrystalTrim },
	{ ZCL_ATTRID_TUYA_DIAG_REFUSED_AS_OLD,   ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_sysDiags.nwkFCFailure },
	{ ZCL_ATTRID_TUYA_DIAG_ROUTE_SEARCHES,   ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_sysDiags.routeDiscInitiated },
	{ ZCL_ATTRID_TUYA_DIAG_NOT_ACKNOWLEDGED, ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_sysDiags.macTxUcastFail },
	{ ZCL_ATTRID_TUYA_DIAG_OUT_OF_BUFFERS,   ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_sysDiags.packetBufferAllocateFailures },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_SILENT,       ZCL_DATA_TYPE_UINT32, ACCESS_CONTROL_READ, (u8*)&g_moesHub.silent },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_UNANSWERED,   ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_moesHub.unanswered },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_WAY,          ZCL_DATA_TYPE_UINT16, ACCESS_CONTROL_READ, (u8*)&g_moesHub.way },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_BACK_AGAIN,   ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHub.backAgain },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_BACK_OTHER,   ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHub.backOther },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_BACK_FORGOT,  ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHub.backForgot },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_WAYS_LEFT,    ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHub.waysLeft },
	{ ZCL_ATTRID_TUYA_DIAG_HUB_RESTARTS,     ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ, (u8*)&g_moesHub.restarts },
	{ ZCL_ATTRID_TUYA_CURVE,                 ZCL_DATA_TYPE_UINT8,  ACCESS_CONTROL_READ | ACCESS_CONTROL_WRITE, (u8*)&g_moesCurve },
};
#define ZCL_TUYAFX_ATTR_NUM  (sizeof(tuyaFx_attrTbl) / sizeof(tuyaFx_attrTbl[0]))

/* ---- deferred frames (build 36) ----
 *
 * A frame carrying a delay is parsed now and applied delay ms later. A group
 * broadcast reaches every member within a few milliseconds, so members that
 * each schedule "receipt + delay" land together far more tightly than frames
 * that each start on arrival, and a cue can be armed slightly ahead of the
 * moment it is needed.
 *
 * Build 45: two places, one for a frame that starts or stops a show and one for
 * a frame of settings. A newer frame of the same sort replaces a waiting one,
 * delayed or not, and a start or stop that is not delayed drops both. Until
 * build 44 there was one place and any frame emptied it, so a colour sent to a
 * room, or a dimmer, cancelled the show it was waiting to start. */
#define FX_WAIT_SETTINGS  0
#define FX_WAIT_SHOW      1
typedef struct {
	moes_fxFrame_t frame;
	ev_timer_event_t *timer;
} tuyaFx_wait_t;
static tuyaFx_wait_t tuyaFx_wait[2];

/* Why the last frame was refused. Until the next one this lamp accepts, if that
 * was sent to it alone: most are group frames, and somebody has to come and ask. */
static moes_fxError_t tuyaFx_error;

/* ---- reports (build 36) ----
 *
 * Reports are a UNICAST feature. A frame addressed to this fixture arms them;
 * a group frame disarms them. A show is driven by group broadcasts, and
 * nineteen fixtures each answering every broadcast would be nineteen unicasts
 * fighting the next cue for airtime, on a transport already measured at
 * ~1.55 frames/s. Reports carry a random 150-1000 ms delay and coalesce, so a
 * burst of unicast writes from the UI costs one report. A dataQuery is always
 * answered to whoever asked: at once if it came to this lamp alone, within two
 * seconds if it went to a group (build 45).
 *
 * Build 45 has a second report, with what the first has no room for. It goes out
 * with every answer to a query, and else only when something in it is new. The
 * same goes for the third, of build 50, with the checksums of the stored shows. */
static bool tuyaFx_reportsArmed = FALSE;
static u16  tuyaFx_reportAddr = 0x0000;
static u8   tuyaFx_reportEp = 1;
static u16  tuyaFx_reportSeq = 0;
static ev_timer_event_t *tuyaFx_reportTimer = NULL;
static bool tuyaFx_report2Due = FALSE;
static bool tuyaFx_report3Due = FALSE;

static void tuyaFx_send(u8 *buf, u32 len)
{
	epInfo_t dst;

	if(!len){
		return;
	}

	TL_SETSTRUCTCONTENT(dst, 0);
	dst.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;
	dst.dstAddr.shortAddr = tuyaFx_reportAddr;
	dst.dstEp = tuyaFx_reportEp;
	dst.profileId = HA_PROFILE_ID;

	/* SERVER-TO-CLIENT direction, and this is not a free choice.
	 *
	 * zigbee-herdsman splits a cluster's commands into `commands` (what a
	 * gateway sends to a device) and `commandsResponse` (what a device sends
	 * back), and it picks the table using the frame's direction bit. For
	 * manuSpecificTuya, dataRequest(0x00) and dataQuery(0x03) are in `commands`
	 * while dataResponse(0x01), dataReport(0x02) and the status reports are in
	 * `commandsResponse`. A report sent with the client-to-server bit therefore
	 * makes herdsman look for command 0x02 in the wrong table, fail to match,
	 * and hand zigbee2mqtt an undecoded `raw` frame - which no fromZigbee
	 * converter can act on, so the report is silently lost.
	 *
	 * Build 36 shipped with the wrong bit and the payload was perfect; the
	 * fixture answered every query and nothing was ever published. Caught on
	 * the first field canary, fixed in build 37, and pinned by a source
	 * contract in tools/build19_hosttest.
	 *
	 * Cluster-specific, no manufacturer code (see zcl_tuyaMfg_register), no
	 * default response wanted. */
	zcl_sendCmd(TUYA_LIGHT_ENDPOINT, &dst, ZCL_CLUSTER_TUYA_EFFECT, MOES_TUYA_CMD_DATA_REPORT,
				TRUE, ZCL_FRAME_SERVER_CLIENT_DIR, TRUE, MANUFACTURER_CODE_NONE, ZCL_SEQ_NUM,
				(u16)len, buf);
}

static void tuyaFx_reportSend(void)
{
	u8 buf[MOES_FX_REPORT_MAX_LEN];
	moes_fxReport_t st;

	lightFx_report(&st);
	tuyaFx_send(buf, moes_fxWireReportBuild(buf, sizeof(buf), tuyaFx_reportSeq++, &st));

	if(tuyaFx_report2Due){
		moes_fxReport2_t more;

		tuyaFx_report2Due = FALSE;
		lightFx_report2(&more);
		more.error = tuyaFx_error;
		tuyaFx_send(buf, moes_fxWireReport2Build(buf, sizeof(buf), tuyaFx_reportSeq++, &more));
	}
	if(tuyaFx_report3Due){
		tuyaFx_report3Due = FALSE;
		tuyaFx_send(buf, moes_fxWireReport3Build(buf, sizeof(buf), tuyaFx_reportSeq++, lightFx_slotCrcs()));
	}
}

static s32 tuyaFx_reportTimerCb(void *arg)
{
	(void)arg;
	tuyaFx_reportTimer = NULL;
	tuyaFx_reportSend();
	return -1;
}

static void tuyaFx_reportSchedule(u32 within)
{
	if(tuyaFx_reportTimer){
		return;   /* coalesce */
	}
	tuyaFx_reportTimer = TL_ZB_TIMER_SCHEDULE(tuyaFx_reportTimerCb, NULL,
											  150u + (u32)zb_random() % (within - 150u));
}

void tuyaFx_stateChanged(void)
{
	if(tuyaFx_reportsArmed){
		tuyaFx_reportSchedule(1000);
	}
}

void tuyaFx_failed(u8 reason, u16 detail)
{
	tuyaFx_error.reason = reason;
	tuyaFx_error.dp = 0;
	tuyaFx_error.detail = detail;
	tuyaFx_report2Due = TRUE;
	if(reason == MOES_FXE_SLOT_EMPTY || reason == MOES_FXE_FLASH){
		tuyaFx_report3Due = TRUE;   /* a stored show may have turned out to be damaged */
	}
}

/* ---- frame application ---- */

static bool tuyaFx_apply(const moes_fxFrame_t *f)
{
	u16 detail;
	u8 reason = lightFx_applyFrame(f, &detail);

	if(reason != MOES_FXE_NONE){
		tuyaFx_failed(reason, detail);
	}
	return reason == MOES_FXE_NONE;
}

static s32 tuyaFx_waitTimerCb(void *arg)
{
	tuyaFx_wait_t *wait = (tuyaFx_wait_t *)arg;

	wait->timer = NULL;
	(void)tuyaFx_apply(&wait->frame);
	tuyaFx_stateChanged();
	return -1;
}

static void tuyaFx_waitCancel(u8 place)
{
	if(tuyaFx_wait[place].timer){
		TL_ZB_TIMER_CANCEL(&tuyaFx_wait[place].timer);
		tuyaFx_wait[place].timer = NULL;
	}
}

static int tuyaFx_cueLoadCb(void *ctx, u16 start, const u8 *entries, u8 n)
{
	(void)ctx;
	return lightFx_cueLoad(start, entries, n) ? 1 : 0;
}

/* ---- Tuya datapoint frame: [seq u16][dpid][type][len16BE][value]... ---- */
static status_t tuyaFx_frame(zclIncoming_t *pInMsg, bool unicast)
{
	/* What the second and the third report say of it. */
	const u32 inReport2 = MOES_FXF_DIMMER | MOES_FXF_STYLE | MOES_FXF_COLOUR_FADE | MOES_FXF_CUE_SAVE | MOES_FXF_CUE_RECALL |
						  MOES_FXF_CUE_ERASE;
	const u32 inReport3 = MOES_FXF_CUE_SAVE | MOES_FXF_CUE_ERASE;
	moes_fxFrame_t f;
	moes_fxError_t err;
	moes_fxWireStatus_e st;
	u8 place;

	/* The whole frame is parsed and validated before anything is applied, so a
	 * frame either lands entirely or not at all. Cue-list uploads are the one
	 * thing applied during parsing: they are data, not actions. */
	st = moes_fxWireParse(pInMsg->pData, pInMsg->dataLen, MOES_EF_MAX, &f, tuyaFx_cueLoadCb, NULL, &err);
	if(st == MOES_FXW_MALFORMED || st == MOES_FXW_INVALID){
		tuyaFx_error = err;
		tuyaFx_report2Due = TRUE;
		return (st == MOES_FXW_MALFORMED) ? ZCL_STA_MALFORMED_COMMAND : ZCL_STA_INVALID_VALUE;
	}
	if(unicast && tuyaFx_error.reason != MOES_FXE_NONE){
		tuyaFx_error = err;       /* none */
		tuyaFx_report2Due = TRUE;
	}
	if(st == MOES_FXW_EMPTY){
		/* Only uploads: nothing to defer or apply. */
		tuyaFx_report2Due = TRUE;
		return ZCL_STA_SUCCESS;
	}
	if(f.present & inReport2){
		tuyaFx_report2Due = TRUE;
	}
	if(f.present & inReport3){
		tuyaFx_report3Due = TRUE;
	}

	place = (f.present & MOES_FXF_ACTIONS) ? FX_WAIT_SHOW : FX_WAIT_SETTINGS;
	tuyaFx_waitCancel(place);

	if((f.present & MOES_FXF_DELAY) && f.delay){
		tuyaFx_wait[place].frame = f;
		tuyaFx_wait[place].timer = TL_ZB_TIMER_SCHEDULE(tuyaFx_waitTimerCb, &tuyaFx_wait[place], f.delay);
		if(!tuyaFx_wait[place].timer){
			tuyaFx_error.reason = MOES_FXE_BUSY;
			tuyaFx_report2Due = TRUE;
			return ZCL_STA_INSUFFICIENT_SPACE;
		}
		return ZCL_STA_SUCCESS;
	}
	if(place == FX_WAIT_SHOW){
		tuyaFx_waitCancel(FX_WAIT_SETTINGS);
	}
	return tuyaFx_apply(&f) ? ZCL_STA_SUCCESS : ZCL_STA_INVALID_VALUE;
}

static status_t tuyaMfg_cmdHandler(zclIncoming_t *pInMsg)
{
	bool unicast = (pInMsg->msg->indInfo.dst_addr_mode != APS_SHORT_GROUPADDR_NOEP);
	bool query = (pInMsg->hdr.cmd == MOES_TUYA_CMD_DATA_QUERY);
	status_t status = ZCL_STA_SUCCESS;

	if(!query && pInMsg->hdr.cmd != MOES_TUYA_CMD_DATA_REQUEST && pInMsg->hdr.cmd != MOES_TUYA_CMD_DATA_RESPONSE){
		return ZCL_STA_UNSUP_CLUSTER_COMMAND;
	}

	/* Arm or disarm reports by who sent this (see the note above), before the
	 * frame is applied: what it starts may want to report. A query leaves the
	 * arming alone. */
	if(!query){
		tuyaFx_reportsArmed = unicast;
	}
	if(unicast || query){
		tuyaFx_reportAddr = pInMsg->msg->indInfo.src_short_addr;
		tuyaFx_reportEp = pInMsg->msg->indInfo.src_ep;
	}

	if(query){
		/* "Report everything to whoever asked." */
		tuyaFx_report2Due = TRUE;
		tuyaFx_report3Due = TRUE;
		if(unicast){
			tuyaFx_reportSend();
		}else{
			tuyaFx_reportSchedule(2000);
		}
		return ZCL_STA_SUCCESS;
	}

	status = tuyaFx_frame(pInMsg, unicast);
	if(unicast){
		tuyaFx_reportSchedule(1000);
	}
	return status;
}

status_t zcl_tuyaMfg_register(u8 endpoint, u16 manuCode, u8 attrNum,
							  const zclAttrInfo_t attrTbl[], cluster_forAppCb_t cb){
	(void)attrNum; (void)attrTbl; (void)cb; (void)manuCode;
	/* MANUFACTURER_CODE_NONE, not the Tuya code: zigbee-herdsman defines
	 * cluster 0xEF00 with manufacturerCode undefined and therefore sends
	 * plain (non manufacturer-specific) cluster commands. zcl.c rejects the
	 * frame unless pCluster->manuCode equals the frame's manufacturer code. */
	return zcl_registerCluster(endpoint, ZCL_CLUSTER_TUYA_EFFECT,
							   MANUFACTURER_CODE_NONE,
							   ZCL_TUYAFX_ATTR_NUM, tuyaFx_attrTbl,
							   tuyaMfg_cmdHandler, NULL);
}

#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
