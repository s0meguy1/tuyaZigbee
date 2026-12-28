/********************************************************************************************************
 * @file    moes_hub.c
 *
 * @brief   See moes_hub.h.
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
#include "moes_bootmark.h"
#include "moes_health.h"
#include "moes_hub.h"

#if MOES_TS0505B

#define HUB                 0x0000	/* a coordinator's address, always */
#define NOBODY              0xFFFE

#define ASK_FIRST_S         20		/* after the start, + up to 127 */
#define ASK_EVERY_S         1200	/* + up to 511 */
#define ASK_AGAIN_S         3		/* + up to 7 */
#define ASK_START_S         30		/* + up to 127, while there is no sign of the hub since the start: the power came back first */
#define ASK_FORGOT_S        18		/* + up to 7: by then all neighbours have reported their links again */
#define ASK_LOST_S          300		/* + up to 255, once it has tried everything */
#define ASK_HEARD_S         1		/* + up to 63, once it hears the hub again: the whole house does */
#define ASK_WAIT_S          30		/* the stack itself gives up after eight */
#define SLOW_S              3		/* it sends every two seconds: the first two got lost */
#define CROSSED_S           5		/* a command may have crossed our report */

#define WAYS_AVOIDED        4
#define AVOID_S             (12 * 3600UL)
#define AVOID_SHORT_S       600		/* several ways failed at once: rather the hub than the ways */
#define AVOID_TICK_US       (5 * 1000)

#define RESTART_HEARD_S     (45 * 60UL)	/* + up to half of it */
#define RESTART_DEAF_S      (8 * 3600UL)
#define HEARD_LATELY_S      (20 * 60)	/* else it is gone again */
#define LINKS_GONE_S        60		/* after 45 s of silence the library forgets how well it heard a neighbour */
#define RESTART_DARK_S      300		/* nobody is about to switch it on again */

#define NUMBER_EVERY        512		/* messages between two numbers in the flash */
#define NUMBER_JUMP         1024	/* the library takes the last of two numbers further apart than this for damaged */
#define NUMBER_JUMPS        4

/* What it does after the first, second ... question in a row without an answer. */
enum{ LADDER_AGAIN, LADDER_WAY1, LADDER_WAY2, LADDER_WAY3, LADDER_FORGET, LADDER_STEPS };

enum{ NEWS_NONE, NEWS_ANSWERED, NEWS_MISSED };

/* MOES-DANGER: in the network library, but not in its headers. Nothing notices if
 * another version of it changes them. DANGER_ZONES.md, 8. */
extern tl_zb_normal_neighbor_entry_t *nwkValidNeighborToFwd(u16 dst);
extern nwk_routingTabEntry_t *nwkRoutingTabEntryDstFind(u16 dst);
extern nwk_routingTabEntry_t *nwkRoutingTabEntryCreate(u16 dst);
extern void nwkRoutingTabEntryDstDel(u16 dst);

moes_hub_t g_moesHub = {.way = NOBODY};

static struct{
	u32  avoidTick;
	u32  lost;			/* s since the first question without an answer, 0 = all is well */
	u32  heardFor;		/* s since the hub was first heard after that, 0 = not yet */
	u32  avoidFor;		/* s left */
	u16  avoid[WAYS_AVOIDED];
	u16  relay;			/* the neighbour to use instead */
	u16  suspect;		/* a way that failed once */
	u16  askedVia;
	u16  next;			/* s until the next question */
	u16  darkFor;		/* s */
	u16  heardAgo;		/* s since the hub's last sign of life, while it does not answer */
	u8   avoids;
	bool again;			/* several ways failed at once the last time as well */
	u8   spread;		/* of the restarts */
	u8   missed;		/* in a row; from LADDER_STEPS on it goes round */
	u8   step;			/* the last one taken, LADDER_* */
	u8   waiting;		/* s since the question */
	u8   apsCnt;
	u8   told;			/* what the last report said */
	u8   toldAgo;		/* s */
	u8   news;			/* NEWS_*, from inside the stack: acted upon in the main loop */
	bool asking;
	bool answered;		/* at least once since the start */
}s = {.relay = NOBODY, .suspect = NOBODY, .next = 0xFFFF, .toldAgo = 0xFF};

static u8 count(u8 n)
{
	return (n < 0xFF) ? n + 1 : n;
}

static u8 isOn(void)
{
	zcl_onOffAttr_t *pOnOff = zcl_onoffAttrGet();

	return pOnOff->onOff ? 1 : 0;
}

/* ---- ways to the hub ---- */

/* The one a message would take now. The same choice as nwk_fwdPacket() makes. */
static u16 wayNow(void)
{
	nwk_routingTabEntry_t *r;

	if(nwkValidNeighborToFwd(HUB)){
		return HUB;
	}
	r = nwkRoutingTabEntryDstFind(HUB);
	return (r && ((r->status == NWK_ROUTE_STATE_ACTIVE) || (r->status == NWK_ROUTE_STATE_VALIDATION_UNDERWAY)))
			? r->nextHopAddr : NOBODY;
}

static bool wayAvoided(u16 addr)
{
	u8 i;

	for(i = 0; i < s.avoids; i++){
		if(s.avoid[i] == addr){
			return TRUE;
		}
	}
	return FALSE;
}

/* Has this neighbour reported its links lately? The library takes its lqi away
 * after 45 s of silence. */
static bool wayAlive(u16 addr)
{
	tl_zb_normal_neighbor_entry_t *e = (addr != NOBODY) ? nwk_neTblGetByShortAddr(addr) : NULL;

	return e && e->lqi;
}

/* The neighbour with the best link, those first that say they hear us. */
static u16 wayFind(void)
{
	tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead;
	u16 best = NOBODY, bestScore = 0, score, addr;
	u8 n;

	for(n = 0; e && (n < TL_ZB_NEIGHBOR_TABLE_SIZE); n++, e = (tl_zb_normal_neighbor_entry_t *)e->activeNext){
		if(!e->used || !e->lqi || (e->deviceType != NWK_DEVICE_TYPE_ROUTER)){	/* no lqi: see wayAlive() */
			continue;
		}
		addr = tl_zbshortAddrByIdx(e->addrmapIdx);
		if(wayAvoided(addr)){
			continue;
		}
		score = 1 + e->lqi;
		if(e->outgoingCost && (e->outgoingCost < NWK_NEIGHBOR_SEND_OUTGOING_THRESHOLD)){
			score += 256;
		}
		if(score > bestScore){
			bestScore = score;
			best = addr;
		}
	}
	return best;
}

/* As the hub's own route request leaves the entry, so that the next message is
 * preceded by a route record: the hub then answers by the same way. */
static void wayTake(u16 relay)
{
	nwk_routingTabEntry_t *r = nwkRoutingTabEntryDstFind(HUB);

	if(!r){
		r = nwkRoutingTabEntryCreate(HUB);
	}
	if(r){
		r->nextHopAddr = relay;
		r->status = NWK_ROUTE_STATE_ACTIVE;
		r->manyToOne = 1;
		r->routeRecordRequired = 1;
		r->transFail = 0;
	}
}

/* The library goes back to an avoided way when the hub next reports its links, or
 * searches for routes. Undo that. */
static void wayKeep(void)
{
	tl_zb_normal_neighbor_entry_t *e;
	nwk_routingTabEntry_t *r;

	if(wayAvoided(HUB) && ((e = nwk_neTblGetByShortAddr(HUB)) != NULL)){
		e->outgoingCost = 0;		/* "it does not hear us": then the route counts */
	}
	r = nwkRoutingTabEntryDstFind(HUB);
	if(r && (r->status == NWK_ROUTE_STATE_ACTIVE) && wayAvoided(r->nextHopAddr) &&
	   wayAlive(s.relay)){			/* it may have lost its power meanwhile */
		wayTake(s.relay);
	}
}

static void wayAvoid(u16 addr)
{
	if((addr != NOBODY) && !wayAvoided(addr) && (s.avoids < WAYS_AVOIDED)){
		s.avoid[s.avoids++] = addr;
	}
}

/* Away from the one just used, and from the one before that failed as well. */
static void wayOther(void)
{
	wayAvoid(s.suspect);
	wayAvoid(s.askedVia);
	s.suspect = NOBODY;
	/* For long only if it was this one way. When several fail one after the other,
	 * or all have failed before, it was rather the hub, unless the same happens
	 * again as soon as the lamp has returned to them. */
	s.avoidFor = ((s.missed <= LADDER_STEPS) && ((s.avoids == 1) || s.again)) ? AVOID_S : AVOID_SHORT_S;
	g_moesHub.waysLeft = count(g_moesHub.waysLeft);
	s.relay = wayFind();
	if(s.relay != NOBODY){
		wayTake(s.relay);
	}
	wayKeep();
}

/* `search`: not again and again while the hub is down, for the whole house does. */
static void wayForget(bool search)
{
	nlme_routeDisc_req_t req;

	s.avoids = 0;
	s.avoidFor = 0;
	s.relay = NOBODY;
	s.suspect = NOBODY;
	tl_neighborFrameCntReset();
	nwkRoutingTabEntryDstDel(HUB);
	if(!search){
		return;
	}
	memset((u8 *)&req, 0, sizeof(req));
	req.dstAddr = HUB;
	req.dstAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
	zb_routeDiscReq(&req);
	zb_zdoSendDevAnnance();
}

/* ---- questions ---- */

/* An attribute report as zigbee2mqtt expects it from any lamp. */
static void ask(void)
{
	epInfo_t to;
	u8 on = isOn();
	u8 report[7] = {(ZCL_FRAME_SERVER_CLIENT_DIR << 3) | ZCL_FRAME_CONTROL_DISABLE_DEFAULT_RSP, 0, ZCL_CMD_REPORT,
					ZCL_ATTRID_ONOFF & 0xFF, ZCL_ATTRID_ONOFF >> 8, ZCL_DATA_TYPE_BOOLEAN, 0};

	report[1] = ZCL_SEQ_NUM;
	report[6] = on;
	memset((u8 *)&to, 0, sizeof(to));
	to.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;
	to.dstAddr.shortAddr = HUB;
	to.dstEp = 1;
	to.profileId = HA_PROFILE_ID;
	to.txOptions = APS_TX_OPT_ACK_TX;

	s.waiting = 0;
	s.told = on;
	s.toldAgo = 0;
	if(s.avoidFor){
		wayKeep();
	}
	s.askedVia = g_moesHub.way = wayNow();
	/* If it cannot even be sent, the wait runs out: just another miss. */
	s.asking = TRUE;
	af_dataSend(TUYA_LIGHT_ENDPOINT, &to, ZCL_CLUSTER_GEN_ON_OFF, sizeof(report), report, &s.apsCnt);
}

static void answered(void)
{
	bool poor = FALSE;

	if(s.asking){
		s.asking = FALSE;
		/* After three failures the library goes another way by itself, but only
		 * until the hub's next link report. */
		if(s.waiting > SLOW_S){
			poor = (s.suspect == s.askedVia) && (s.askedVia != NOBODY);
			s.suspect = s.askedVia;
		}else if(s.suspect == s.askedVia){
			s.suspect = NOBODY;
		}
	}
	if(s.missed){
		if(s.step == LADDER_AGAIN){
			g_moesHub.backAgain = count(g_moesHub.backAgain);
		}else if(s.step == LADDER_FORGET){
			g_moesHub.backForgot = count(g_moesHub.backForgot);
		}else{
			g_moesHub.backOther = count(g_moesHub.backOther);
		}
	}
	if(s.missed){
		s.again = (s.avoids > 1);
	}else if(!s.avoids){
		s.again = FALSE;
	}
	s.answered = TRUE;
	s.missed = 0;
	s.lost = 0;
	s.heardFor = 0;
	g_moesHub.silent = 0;
	s.next = ASK_EVERY_S + (zb_random() & 511);

	if(poor){
		wayOther();
		s.next = ASK_AGAIN_S + (zb_random() & 7);
	}
	g_moesHub.way = wayNow();
}

static void missed(void)
{
	bool first = (s.missed < LADDER_STEPS);		/* the first time through */

	s.asking = FALSE;
	if(g_moesHub.unanswered < 0xFFFF){
		g_moesHub.unanswered++;
	}
	if(!s.lost){
		s.lost = 1;
		s.heardFor = 0;
		s.spread = (u8)zb_random();
	}
	if(s.askedVia == NOBODY){
		s.askedVia = g_moesHub.way = wayNow();		/* found while the message waited */
	}

	/* A lost message, or the way? It asks once more, unless this way has failed
	 * before. A lamp that does not hear the hub leaves its ways alone after the
	 * first time: most likely the hub is down. */
	s.step = s.missed % LADDER_STEPS;
	if((s.step == LADDER_AGAIN) && (s.suspect == s.askedVia) && (s.askedVia != NOBODY)){
		s.step = LADDER_WAY1;
	}
	s.missed = s.step + (first ? 0 : LADDER_STEPS);
	s.missed = (s.missed < 2 * LADDER_STEPS - 1) ? s.missed + 1 : LADDER_STEPS;
	if(first){
		s.next = (s.answered || s.heardFor || wayAlive(HUB)) ? ASK_AGAIN_S + (zb_random() & 7) :
															   ASK_START_S + (zb_random() & 127);
	}else{
		s.next = (s.heardFor && (s.heardFor < 64)) ? ASK_HEARD_S + (zb_random() & 63) : ASK_LOST_S + (zb_random() & 255);
	}

	if(s.step == LADDER_FORGET){
		wayForget(first || s.heardFor);
		s.next += ASK_FORGOT_S - ASK_AGAIN_S;
	}else if((s.step == LADDER_AGAIN) || (!first && !s.heardFor)){
		s.step = LADDER_AGAIN;
		s.suspect = s.askedVia;
	}else{
		wayOther();
	}
}

/* ---- the last resort ---- */

static bool dark(void)
{
	return !isOn() && !gLightCtx.timerLedEvt && !lightFx_running();
}

/* Not all lamps at the same time. */
static bool longEnough(u32 seconds, u32 least)
{
	return seconds >= least + (least / 512) * s.spread;
}

static bool restartDue(void)
{
	/* One that has just failed to help is not repeated soon. */
	bool soon = s.answered || (g_moesBootMarkPrev != MOES_RESTART_HUB);

	return (s.darkFor >= RESTART_DARK_S) &&
		   (longEnough(s.lost, RESTART_DEAF_S) || (soon && longEnough(s.heardFor, RESTART_HEARD_S)));
}

/* A sign of life of the hub: does it hear us as well? */
static void hubLives(void)
{
	u16 soon;

	s.heardAgo = 0;
	if(s.lost && !s.heardFor){
		s.heardFor = 1;
		soon = ASK_HEARD_S + (zb_random() & 63);
		if(!s.asking && (s.next > soon)){
			s.next = soon;
		}
	}
}

/* ---- from outside ---- */

void moes_hubHeard(u16 from, bool answer)
{
	if(from == HUB){
		hubLives();
		if(answer){
			s.news = NEWS_ANSWERED;
		}
	}
}

void moes_hubSent(void *arg)
{
	apsdeDataConf_t *cnf = (apsdeDataConf_t *)arg;

	if(s.asking && (cnf->apsCnt == s.apsCnt) && (cnf->clusterId == ZCL_CLUSTER_GEN_ON_OFF) &&
	   (cnf->dstAddrMode == APS_SHORT_DSTADDR_WITHEP) && (cnf->dstAddr.addr_short == HUB)){
		s.news = (cnf->status == APS_STATUS_SUCCESS) ? NEWS_ANSWERED : NEWS_MISSED;
	}
}

/* ---- the number on our own messages ----
 *
 * Every neighbour, the hub too, ignores a message whose number is not higher than the
 * last one it had from this lamp. So a start must never go on below the number the lamp
 * had before. The library starts 1024 after the one in the flash, and stores it when a
 * pass of the main loop finds it at an exact multiple of 1024 (zdo_ssInfoUpdate). When
 * two messages went out in that pass, it is past it, and nothing is stored for another
 * 1024: a restart in that time began up to 1023 too low. The lamp did as it was told, but
 * nobody heard it, for just under two minutes on the bench: then moes_hubTask had found another
 * way to the hub. That hit one lamp in fifty at each of the updates of 2026-12-26 and 27
 * (build 52).
 *
 * So the lamp stores it too, by the distance and not by the exact number. The first start
 * with a new build jumps ahead, before its first message: the build before may have been
 * one that missed some. */
static void numberKeep(void)
{
	static u32 stored;
	u32 now = ss_ib.outgoingFrameCounter;

	if(!stored){
		for(u8 i = 0; moes_healthNewBuild() && (i < NUMBER_JUMPS); i++){
			now += NUMBER_JUMP;
			nv_nwkFrameCountSaveToFlash(now);
		}
		ss_ib.outgoingFrameCounter = now;
	}else if(now - stored >= NUMBER_EVERY){
		nv_nwkFrameCountSaveToFlash(now);
	}else{
		return;
	}
	stored = now;
}

void moes_hubTask(void)
{
	u8 news = s.news;

	numberKeep();
	s.news = NEWS_NONE;
	if(news == NEWS_ANSWERED){
		answered();
	}else if((news == NEWS_MISSED) && s.asking){
		missed();
	}

	if(s.avoidFor && clock_time_exceed(s.avoidTick, AVOID_TICK_US)){
		s.avoidTick = clock_time();
		wayKeep();
	}
}

void moes_hubSecond(void)
{
	if(!zb_isDeviceJoinedNwk()){
		s.next = 0xFFFF;
		s.asking = FALSE;
		s.missed = 0;
		s.lost = 0;
		return;
	}
	if(s.next == 0xFFFF){			/* it is on the network now */
		s.next = ASK_FIRST_S + (zb_random() & 127);
	}

	g_moesHub.silent++;
	s.darkFor = !dark() ? 0 : (s.darkFor < 0xFFFF) ? s.darkFor + 1 : s.darkFor;
	if(s.avoidFor && (--s.avoidFor == 0)){
		s.avoids = 0;
	}
	if(s.lost){
		s.lost++;
		if((s.lost > LINKS_GONE_S) && wayAlive(HUB)){
			hubLives();				/* it still reports its links. Its messages may be hours apart */
		}
		if(s.heardAgo < HEARD_LATELY_S){
			s.heardAgo++;
			if(s.heardFor){
				s.heardFor++;
			}
		}else{
			s.heardFor = 0;
		}
		if(restartDue()){
			moes_bootMarkSet(MOES_RESTART_HUB);
			SYSTEM_RESET();
		}
	}

	if(s.asking){
		if(++s.waiting >= ASK_WAIT_S){
			missed();
		}
		return;
	}
	if(s.toldAgo < CROSSED_S){
		s.toldAgo++;
		if((s.told != isOn()) && (s.next > CROSSED_S)){
			s.next = CROSSED_S;
		}
	}
	if(--s.next == 0){
		if(tuyaLight_levelGoingOff()){
			s.next = 1;				/* it still says "on", and the hub knows better */
		}else{
			ask();
		}
	}
}

#endif  /* MOES_TS0505B */
#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
