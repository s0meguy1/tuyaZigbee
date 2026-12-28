/********************************************************************************************************
 * @file    sim.c
 *
 * @brief   A pretend lamp: the real light, ZCL, scene, reporting, OTA, timer and
 *          settings code, compiled for the PC, on top of the few things in here:
 *          a clock, a flash chip, five PWM outputs, a radio that writes down what
 *          is sent, and the parts of the vendor library that only come as tc32
 *          code. Driven from Python, see lamp.py.
 *
 * One loaded copy of the library is one powered lamp. Everything outside the
 * flash (and, over a soft reset, the analog registers) is gone when it is
 * unloaded, exactly as on the chip.
 *
 * @date    2026
 *******************************************************************************************************/
#include <setjmp.h>

#include "zb_api.h"
#include "zcl_include.h"
#include "bdb.h"
#include "ota.h"
#include "gp.h"
#include "tuyaLight.h"
#include "tuyaLightCtrl.h"
#include "light_effects.h"
#include "zcl_tuyaMfg.h"

#define EXPORT __attribute__((visibility("default")))

extern void host_note(const char *text, unsigned int a, unsigned int b);
extern void *host_grow(void *list, int used, int *cap, unsigned long entry);
extern void *host_alloc(unsigned int size);
extern void host_free(void *p);
extern void host_abort(void);

/* ---- what Python sees ---- */
#define SIM_FLASH_SIZE   0x100000u
#define SIM_LEDS         5
#define SIM_SENT_DATA    160

typedef struct {
	u32 ms;                    /* since power on */
	u16 led[SIM_LEDS];         /* R G B CW WW, compare ticks */
} sim_frame_t;

typedef struct {
	u32 ms;
	u16 cluster;
	u16 addr;
	u8  addrMode;
	u8  ep;
	u16 len;
	u8  data[SIM_SENT_DATA];
	u16 way;                   /* the last try: 0 straight, else the neighbour it went over, 0xFFFE none */
	u8  tries;
} sim_sent_t;

typedef struct {
	u8  onOff, level, colorMode, hue, sat, effect, cueRun;
	u16 cueCount;
	u16 mireds, x, y, enhancedHue;
	u16 remainLevel, onTime;
	u8  timers, blinking, holds, spare;
} sim_state_t;

EXPORT u8  sim_flash[SIM_FLASH_SIZE];
EXPORT u8  sim_analog[256];
EXPORT u32 sim_seed = 1;
EXPORT int sim_dead;           /* 0 = runs, 1 = it reset itself, 2 = power cut in a flash operation */
EXPORT int sim_joined = 1;
EXPORT int sim_bound = 0;      /* TRUE: every cluster has a binding, reports go out */
EXPORT int sim_wiped;          /* times zb_factoryReset() ran */
EXPORT int sim_exceptions;
EXPORT int sim_lastException;
EXPORT int sim_exceptionsHarmless; /* count them, but do not let the lamp restart */
EXPORT int sim_flashFaults;    /* a write that needed a 1 where the flash held a 0 */
EXPORT int sim_flashForbidden; /* an erase or write outside app, staging, settings */
EXPORT int sim_flashStuck;     /* an address where one bit no longer comes back to 1 */
EXPORT int sim_erases;
EXPORT int sim_writes;         /* bytes */
EXPORT long sim_flashBudget = -1; /* flash operations until the power goes; -1 = never */
EXPORT long sim_flashOps;      /* and how many there have been */
EXPORT int sim_bufs;           /* message buffers in use */
EXPORT int sim_bufFaults;      /* freed twice, or never ours */
EXPORT int sim_bufFail;        /* let the next N allocations fail */
EXPORT int sim_bufGood;        /* ... after this many that do not */
EXPORT int sim_tasksLost;
EXPORT int sim_announces;      /* "here I am" to the whole network */
EXPORT int sim_undelivered;    /* let the next N messages of the lamp get lost */

EXPORT sim_frame_t *sim_trace;
EXPORT int sim_traceLen;
static int traceCap;
EXPORT sim_sent_t *sim_sent;
EXPORT int sim_sentLen;
static int sentCap;

/* ---- the chip's registers ---- */
u8 sim_regs[0x1000] __attribute__((aligned(4)));
static u64 ticks;              /* 16 per us */
static u32 nowMs;

static void clockSet(void)
{
	*(volatile u32 *)(sim_regs + 0x740) = (u32)ticks;
}

/* ---- leaving the lamp's code in the middle ---- */
static jmp_buf env;
static int inside;

static void die(int why)
{
	sim_dead = why;
	if(!inside){
		host_note("sim: reset outside the lamp's code\n", 0, 0);
		host_abort();
	}
	longjmp(env, 1);
}

void sim_reset(void){ die(1); }

/* ---- flash: a write clears bits, an erase sets a 4 KB sector ---- */
static void flashSpend(void)
{
	sim_flashOps++;
	if(sim_flashBudget < 0){
		return;
	}
	if(sim_flashBudget == 0){
		die(2);
	}
	sim_flashBudget--;
}

static void flashCheck(u32 addr, u32 len)
{
	int app = (addr >= 0x8000) && (addr + len <= 0xF7000 + 0x1000);
	int marks = (addr >= 0xFC000) && (addr + len <= 0xFE000);
	if(!app && !marks){
		sim_flashForbidden++;
		host_note("sim: write outside our flash areas, 0x%x + %u\n", addr, len);
	}
}

void flash_read(u32 addr, u32 len, u8 *buf)
{
	if(addr + len > SIM_FLASH_SIZE){ host_abort(); }
	memcpy(buf, sim_flash + addr, len);
}

void flash_write(u32 addr, u32 len, u8 *buf)
{
	if(addr + len > SIM_FLASH_SIZE){ host_abort(); }
	flashCheck(addr, len);
	if(len <= 4){
		flashSpend();              /* one program pulse: all of it or nothing */
	}
	for(u32 i = 0; i < len; i++){
		if(len > 4){ flashSpend(); }
		if(buf[i] & (u8)~sim_flash[addr + i]){
			sim_flashFaults++;
		}
		sim_flash[addr + i] &= buf[i];
		sim_writes++;
	}
}

bool flash_writeWithCheck(u32 addr, u32 len, u8 *buf)
{
	flash_write(addr, len, buf);
	return memcmp(sim_flash + addr, buf, len) == 0;
}

void flash_erase(u32 addr)
{
	addr &= ~0xFFFu;
	flashCheck(addr, 0x1000);
	flashSpend();
	memset(sim_flash + addr, 0xFF, 0x1000);
	if(sim_flashStuck && ((sim_flashStuck & ~0xFFF) == (int)addr)){ sim_flash[sim_flashStuck] &= (u8)~0x10; }
	sim_erases++;
}

unsigned char analog_read(unsigned char addr){ return sim_analog[addr]; }
void analog_write(unsigned char addr, unsigned char v){ sim_analog[addr] = v; }

/* ---- PWM ---- */
static u16 pwmCmp[6];
static u16 pwmMax[6];
static int pwmTouched;
EXPORT int sim_draws;          /* complete five-LED writes */

void drv_pwm_init(void){}
void drv_pwm_cfg(u8 id, u16 cmp, u16 max)
{
	if(id >= 6){ host_abort(); }
	pwmCmp[id] = cmp;
	pwmMax[id] = max;
	pwmTouched = 1;
	if(id == 0){ sim_draws++; }
}
void gpio_set_func(GPIO_PinTypeDef pin, GPIO_FuncTypeDef func){ (void)pin; (void)func; }
void led_init(void){}

static void traceAdd(void)
{
	static const u8 id[SIM_LEDS] = {4, 1, 3, 5, 0};
	sim_frame_t f;

	if(!pwmTouched && sim_traceLen){
		return;
	}
	pwmTouched = 0;
	f.ms = nowMs;
	for(int i = 0; i < SIM_LEDS; i++){
		int on = id[i] ? ((sim_regs[0x780] >> id[i]) & 1) : (sim_regs[0x781] & 1);
		f.led[i] = on ? pwmCmp[id[i]] : 0;
	}
	if(sim_traceLen && !memcmp(f.led, sim_trace[sim_traceLen - 1].led, sizeof(f.led))){
		return;
	}
	sim_trace = host_grow(sim_trace, sim_traceLen, &traceCap, sizeof(*sim_trace));
	sim_trace[sim_traceLen++] = f;
}

/* ---- small things of the SDK's drivers and OS ---- */
const char build_time_str[] = "\x0f" "20260101 000000";
u32 sysTimerPerUs = 16;
volatile u16 T_evtExcept[4];

u32 drv_disable_irq(void){ return 0; }
u32 drv_restore_irq(u32 en){ (void)en; return 0; }
void drv_wd_clear(void){}
void drv_hwTmr_init(u8 idx, u8 mode){ (void)idx; (void)mode; }
/* The timer interrupt: it goes on while the main loop is busy. */
static timerCb_t hwCb;
static void *hwArg;
static u32 hwMs, hwDue;
hw_timer_sts_t drv_hwTmr_set(u8 idx, u32 us, timerCb_t func, void *arg)
{
	(void)idx;
	hwCb = func;
	hwArg = arg;
	hwMs = us / 1000;
	hwDue = nowMs + hwMs;
	return HW_TIMER_SUCC;
}
static void hwTimer(void)
{
	if(hwCb && (nowMs >= hwDue)){
		hwDue += hwMs;
		hwCb(hwArg);
	}
}
void timer_start(TIMER_TypeDef t){ (void)t; }
void timer_stop(TIMER_TypeDef t){ (void)t; }

u32 drv_u32Rand(void)
{
	sim_seed = sim_seed * 1664525u + 1013904223u;
	return (sim_seed >> 16) | (sim_seed * 69069u << 16);
}

static sys_exception_cb_t exceptionCb;
void sys_exceptHandlerRegister(sys_exception_cb_t cb){ exceptionCb = cb; }
u8 sys_exceptionPost(u16 line, u8 evt)
{
	T_evtExcept[0] = line;
	T_evtExcept[1] = evt;
	sim_exceptions++;
	sim_lastException = (evt << 16) | line;
	if(exceptionCb && !sim_exceptionsHarmless){ exceptionCb(); }
	return 0;
}

static ev_poll_callback_t idleTask;
void ev_on_poll(ev_poll_e e, ev_poll_callback_t cb){ if(e == EV_POLL_IDLE){ idleTask = cb; } }

/* message buffers, with a check that each one is freed once */
#define SIM_BUFS 64
static u8 *bufs[SIM_BUFS];
u8 *ev_buf_allocate(u16 size)
{
	if(sim_bufFail){
		if(!sim_bufGood){ sim_bufFail--; return NULL; }
		sim_bufGood--;
	}
	for(int i = 0; i < SIM_BUFS; i++){
		if(!bufs[i]){
			bufs[i] = host_alloc(size);
			memset(bufs[i], 0xA5, size);
			sim_bufs++;
			return bufs[i];
		}
	}
	return NULL;
}
buf_sts_t ev_buf_free(u8 *p)
{
	for(int i = 0; i < SIM_BUFS; i++){
		if(p && bufs[i] == p){
			bufs[i] = NULL;
			sim_bufs--;
			host_free(p);
			return 0;
		}
	}
	sim_bufFaults++;
	return 1;
}

/* ---- the vendor's binary library ---- */
#define SIM_TASKS 32
static struct { tl_zb_callback_t cb; void *arg; } tasks[SIM_TASKS];
static int taskHead, taskTail;

u8 tl_zbTaskPost(tl_zb_callback_t func, void *arg)
{
	int next = (taskTail + 1) % SIM_TASKS;
	if(next == taskHead){ sim_tasksLost++; return 1; }
	tasks[taskTail].cb = func;
	tasks[taskTail].arg = arg;
	taskTail = next;
	return 0;
}

static void tasksRun(void)
{
	int stop = taskTail;
	while(taskHead != stop){
		tl_zb_callback_t cb = tasks[taskHead].cb;
		void *arg = tasks[taskHead].arg;
		taskHead = (taskHead + 1) % SIM_TASKS;
		cb(arg);
	}
}

zb_info_t g_zbInfo;
bdb_ctx_t g_bdbCtx;
sys_diagnostics_t g_sysDiags;
const u8 linkKeyDistributedMaster[16];
const u8 tcLinkKeyCentralDefault[16];
const u8 touchLinkKeyMaster[16];
const addrExt_t g_invalid_addr = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
u8 APS_GROUP_TABLE_SIZE = APS_GROUP_TABLE_NUM;
aps_group_tbl_ent_t aps_group_tbl[APS_GROUP_TABLE_NUM];
extern u8 aps_groupTblNvInit(void);

static bdb_appCb_t *bdbCb;

/* ---- the number on the lamp's own messages ----
 * As the library has it (disassembly of ss_zdoInit, bdb_outgoingFrameCountUpdate and
 * zdo_ssInfoUpdate): a start goes on 1024 after the stored number and stores that; later
 * a pass of the main loop stores it when it finds it at an exact multiple of 1024. */
ss_info_base_t ss_ib;
EXPORT int sim_frames;                /* messages the lamp sends in every pass */
EXPORT u32 sim_sentNumber;            /* the number on the last one */
static void numberLoad(void)
{
	u32 n = 0;

	ss_ib.outgoingFrameCounter = (nv_nwkFrameCountFromFlash(&n) == NV_SUCC) ? n : 0;
}
static void numberStart(void)
{
	ss_ib.outgoingFrameCounter += 1024;
	nv_nwkFrameCountSaveToFlash(ss_ib.outgoingFrameCounter);
}
static void numberPass(void)
{
	ss_ib.outgoingFrameCounter += sim_frames;
	if(sim_frames){ sim_sentNumber = ss_ib.outgoingFrameCounter; }
	if(!(ss_ib.outgoingFrameCounter & 0x3FF) && sim_joined){
		ss_ib.outgoingFrameCounter++;
		nv_nwkFrameCountSaveToFlash(ss_ib.outgoingFrameCounter);
	}
}

void zb_init(void)
{
	nv_init(FALSE);
	numberLoad();
	for(int i = 0; i < APS_GROUP_TABLE_NUM; i++){ aps_group_tbl[i].group_addr = 0xFFFF; }
	aps_groupTblNvInit();
	aps_init_group_num_set();
}
static zdo_appIndCb_t *zdoCb;
void zb_zdoCbRegister(zdo_appIndCb_t *cb){ zdoCb = cb; }
bool zb_isDeviceJoinedNwk(void){ return sim_joined ? TRUE : FALSE; }
/* The library's own order (zdo_selfLeaveProcessCb): the settings go first, all but
 * the frame counter, and then the application hears of it. */
static void leave(void *arg)
{
	nlme_leave_cnf_t cnf;

	(void)arg;
	nv_resetToFactoryNew();
	sim_joined = 0;
	memset(&cnf, 0, sizeof(cnf));
	cnf.status = SUCCESS;
	zdoCb->zdpLeaveCnfCb(&cnf);
}
void zb_factoryReset(void)
{
	sim_wiped++;
	if(sim_joined){ tl_zbTaskPost(leave, NULL); }
}
u8 zb_rejoinReq(u32 ch, u8 dur){ (void)ch; (void)dur; return 0; }
u32 zb_apsChannelMaskGet(void){ return 1u << 25; }
bool zb_bindingTblSearched(u16 cluster, u8 ep){ (void)cluster; (void)ep; return sim_bound ? TRUE : FALSE; }
u8 zb_getNwkAddrByExtAddr(addrExt_t e, u16 *a){ (void)e; *a = 0; return 0; }
static addrExt_t hubAddr = {0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A};
addrExt_t *tl_zbExtAddrPtrByShortAddr(u16 a){ return a ? NULL : &hubAddr; }
void tl_zbMacChannelSet(u8 c){ (void)c; }
/* The hub is asked for its long address before an update. It answers a little later. */
EXPORT int sim_hubAnswers = 1;
static zdo_callback ieeeCb;
static u32 ieeeDue;
zdo_status_t zb_zdoIeeeAddrReq(u16 d, zdo_ieee_addr_req_t *r, u8 *s, zdo_callback cb)
{
	(void)d; (void)r; (void)s;
	if(sim_hubAnswers){ ieeeCb = cb; ieeeDue = nowMs + 30; }
	return 0;
}
static void hubAnswer(void)
{
	zdo_zdpDataInd_t ind;
	zdo_ieee_addr_resp_t rsp;
	zdo_callback cb = ieeeCb;

	if(!cb || nowMs < ieeeDue){ return; }
	ieeeCb = NULL;
	memset(&ind, 0, sizeof(ind));
	memset(&rsp, 0, sizeof(rsp));
	rsp.status = ZDO_SUCCESS;
	memcpy(rsp.ieee_addr_remote, hubAddr, sizeof(hubAddr));
	ind.zpdu = (u8 *)&rsp;
	ind.length = sizeof(rsp);
	cb(&ind);
}
zdo_status_t zb_zdoMatchDescReq(u16 d, zdo_match_descriptor_req_t *r, u8 *s, zdo_callback cb){ (void)d; (void)r; (void)s; (void)cb; return 0; }
zdo_status_t zb_zdoNwkAddrReq(u16 d, zdo_nwk_addr_req_t *r, u8 *s, zdo_callback cb){ (void)d; (void)r; (void)s; (void)cb; return 0; }
static void announced(void);
u8 zb_zdoSendDevAnnance(void){ sim_announces++; announced(); return 0; }
bool zb_isDeviceFactoryNew(void){ return sim_joined ? FALSE : TRUE; }
EXPORT int sim_touchlink;      /* a remote held next to it may take it over */
EXPORT int sim_touchlinkLeast = 0xA0;    /* ... if it is heard at least this well */
void touchlink_lqiThresholdSet(u8 lqi){ sim_touchlinkLeast = lqi; }
u8 bdb_init(af_simple_descriptor_t *d, bdb_commissionSetting_t *s, bdb_appCb_t *cb, u8 repower)
{
	(void)d; (void)repower;
	sim_touchlink = s->touchlinkEnable;
	bdbCb = cb;
	if(sim_joined){ numberStart(); }
	return 0;
}
void bdb_zdoStartDevCnf(zdo_start_device_confirm_t *c){ (void)c; }
u8 bdb_networkSteerStart(void){ return 0; }
u8 bdb_preInstallCodeLoad(u8 *t, u8 k[]){ (void)t; (void)k; return 1; }
status_t bdb_defaultReportingCfg(u8 ep, u16 p, u16 c, u16 a, u16 mi, u16 ma, u8 *ch){ (void)ep; (void)p; (void)c; (void)a; (void)mi; (void)ma; (void)ch; return 0; }
void gp_init(u8 ep){ (void)ep; }
void localPermitJoinState(void){}
int aes_decrypt(unsigned char *k, unsigned char *d, unsigned char *r){ (void)k; memcpy(r, d, 16); return 0; }

/* ---- the ways to the hub ----
 * Without neighbours (the default) every message arrives. With them, one to the hub
 * goes as the library would send it (nwk_fwdPacket): straight, if the hub is a
 * neighbour that says it hears us well enough, else over the next hop of the route.
 * Each way works or it does not. */
#define SIM_NEAR 8
EXPORT int sim_near;                  /* how many neighbours */
EXPORT u16 sim_nearAddr[SIM_NEAR];
EXPORT u8  sim_nearLqi[SIM_NEAR];
EXPORT u8  sim_nearOut[SIM_NEAR];     /* what it says in its link reports: 1 good .. 7 poor, 0 does not hear us */
EXPORT u8  sim_nearWorks[SIM_NEAR];   /* 1 it does, 0 nobody confirms the frame, 2 it is confirmed and gets lost further on */
EXPORT int sim_routeTo = 0xFFFE;      /* the next hop that a route search finds */
EXPORT int sim_hubDown;
EXPORT int sim_countersBack;          /* the neighbours' message counters are lower than what the lamp remembers */
EXPORT int sim_ill;                   /* only a restart helps */
EXPORT int sim_mute;                  /* messages on this cluster do not arrive */
EXPORT int sim_searches;
/* The library as its disassembly shows it, instead of the simple model above: a frame
 * nobody confirms is repeated at once and not after 2 s, a silent neighbour loses its lqi
 * after 45 s, the hub asks for its routes, a search goes by the cost of the links. */
EXPORT int sim_real;
EXPORT int sim_mesh;                   /* the neighbours are lamps themselves: a search or the hub's request goes by cost, not by what their tables do now */
EXPORT int sim_hubDeaf;                /* the hub sends, and hears nothing */
EXPORT u8  sim_nearDead[SIM_NEAR];    /* no power: no link reports, no acknowledgement */
EXPORT u8  sim_nearHop[SIM_NEAR];     /* path cost from the hub to that neighbour, 0 for the hub itself */
EXPORT int sim_mtorrEvery;            /* ms, the hub's many-to-one route request */
EXPORT int sim_macTries, sim_macFails;/* tries of messages to the hub, and those nobody acknowledged */
EXPORT u32 *sim_floodAt; EXPORT int sim_floodLen; static int floodCap;     /* route searches that go through the house */
EXPORT u32 *sim_annAt;   EXPORT int sim_annLen;   static int annCap;       /* announcements */
static u8 nearAge[SIM_NEAR];
static u32 mtorrDue;
static void flood(void){ sim_floodAt = host_grow(sim_floodAt, sim_floodLen, &floodCap, sizeof(u32)); sim_floodAt[sim_floodLen++] = nowMs; }

tl_zb_neighbor_entry_t g_zb_neighborTbl;
u8 TL_ZB_NEIGHBOR_TABLE_SIZE = SIM_NEAR;
u8 NWK_NEIGHBOR_SEND_OUTGOING_THRESHOLD = 5;
static nwk_routingTabEntry_t route = {.dstAddr = 0xFFFE, .nextHopAddr = 0xFFFE, .status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE};
static u32 linksDue;

u16 tl_zbshortAddrByIdx(u16 idx){ return sim_nearAddr[idx]; }
tl_zb_normal_neighbor_entry_t *nwk_neTblGetByShortAddr(u16 a)
{
	for(tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead; e; e = e->activeNext){
		if(sim_nearAddr[e->addrmapIdx] == a){ return e; }
	}
	return NULL;
}
tl_zb_normal_neighbor_entry_t *nwkValidNeighborToFwd(u16 a)
{
	tl_zb_normal_neighbor_entry_t *e = nwk_neTblGetByShortAddr(a);
	return (e && e->outgoingCost && (e->outgoingCost < NWK_NEIGHBOR_SEND_OUTGOING_THRESHOLD)) ? e : NULL;
}
nwk_routingTabEntry_t *nwkRoutingTabEntryDstFind(u16 a){ return (route.dstAddr == a) ? &route : NULL; }
nwk_routingTabEntry_t *nwkRoutingTabEntryCreate(u16 a)
{
	memset(&route, 0, sizeof(route));
	route.dstAddr = a;
	route.nextHopAddr = 0xFFFE;
	route.status = NWK_ROUTE_STATE_DISCOVERY_UNDERWAY;
	return &route;
}
void nwkRoutingTabEntryDstDel(u16 a)
{
	if((route.dstAddr == a) || (route.nextHopAddr == a)){
		nwkRoutingTabEntryCreate(0xFFFE);
		route.status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
	}
}
u8 tl_neighborFrameCntReset(void){ sim_countersBack = 0; return 0; }
static void announced(void){ sim_annAt = host_grow(sim_annAt, sim_annLen, &annCap, sizeof(u32)); sim_annAt[sim_annLen++] = nowMs; }
static u8 linkCost(int i)            /* as nwkRouteReqCmdHandler() counts it */
{
	tl_zb_normal_neighbor_entry_t *e = &g_zb_neighborTbl.neighborTbl[i];
	u8 lqiCost = (sim_nearLqi[i] > 150) ? 1 : (sim_nearLqi[i] > 100) ? 2 : (sim_nearLqi[i] > 60) ? 3 : 5;
	return !e->outgoingCost ? 7 : (e->outgoingCost > lqiCost) ? e->outgoingCost : lqiCost;
}
/* own: the lamp's own search. The hub answers, and it judges the straight way by what IT hears. */
static u16 bestWay(int own)
{
	int best = 255; u16 way = 0xFFFE;
	for(int i = 0; i < sim_near; i++){
		int c;
		if(sim_mesh){
			if(sim_nearDead[i]){ continue; }
			if(own && sim_hubDeaf){ continue; }
			c = !sim_nearAddr[i] ? (own ? sim_nearOut[i] : linkCost(i)) : sim_nearHop[i] + linkCost(i);
			if(own && !sim_nearAddr[i] && !sim_nearOut[i]){ continue; }
			if(c < best){ best = c; way = sim_nearAddr[i]; }
			continue;
		}
		if(sim_nearDead[i] || (sim_nearAddr[i] && (sim_nearWorks[i] != 1))){ continue; }
		if(!sim_nearAddr[i]){
			if(own && (sim_nearWorks[i] == 0)){ continue; }     /* the hub does not hear the request itself */
			c = own ? sim_nearOut[i] : linkCost(i);
		}else{ c = sim_nearHop[i] + linkCost(i); }
		if(c < best){ best = c; way = sim_nearAddr[i]; }
	}
	return way;
}
static void takeRoute(u16 way, int m2o)
{
	if(route.dstAddr != 0){ nwkRoutingTabEntryCreate(0); }
	route.nextHopAddr = way;
	route.status = NWK_ROUTE_STATE_ACTIVE;
	route.transFail = 0;
	if(m2o){ route.manyToOne = 1; route.routeRecordRequired = 1; }
}
static void search(void)
{
	sim_searches++;
	if(sim_real){
		u16 way = sim_hubDown ? 0xFFFE : bestWay(1);
		flood();
		if(way != 0xFFFE){ takeRoute(way, 0); }
		else if((route.dstAddr != 0) || (route.status != NWK_ROUTE_STATE_ACTIVE)){
			nwkRoutingTabEntryCreate(0);
			route.status = NWK_ROUTE_STATE_DISCOVERY_FAILED;
		}
		return;
	}
	nwkRoutingTabEntryCreate(0);
	if((sim_routeTo != 0xFFFE) && !sim_hubDown){
		route.nextHopAddr = (u16)sim_routeTo;
		route.status = NWK_ROUTE_STATE_ACTIVE;
	}
}
u8 zb_routeDiscReq(nlme_routeDisc_req_t *r)
{
	if((r->dstAddrMode != ZB_ADDR_16BIT_DEV_OR_BROADCAST) || r->dstAddr){ host_abort(); }
	search();
	return 0;
}

/* The neighbours report their links every 15 s, and the hub asks for its routes. */
static void linksReal(void)
{
	if(sim_mtorrEvery && !sim_hubDown && (nowMs >= mtorrDue)){
		u16 way = bestWay(0);
		mtorrDue = nowMs + sim_mtorrEvery;
		if(way != 0xFFFE){ takeRoute(way, 1); }
	}
	if(nowMs < linksDue){ return; }
	linksDue = nowMs + 15000;
	g_zb_neighborTbl.activeHead = &g_zb_neighborTbl.neighborTbl[0];
	for(int i = 0; i < sim_near; i++){
		tl_zb_normal_neighbor_entry_t *e = &g_zb_neighborTbl.neighborTbl[i];
		int quiet = sim_nearDead[i] || (!sim_nearAddr[i] && sim_hubDown);
		e->used = 1;
		e->addrmapIdx = i;
		e->deviceType = sim_nearAddr[i] ? NWK_DEVICE_TYPE_ROUTER : NWK_DEVICE_TYPE_COORDINATOR;
		e->activeNext = (i + 1 < sim_near) ? e + 1 : NULL;
		if(!quiet){ nearAge[i] = 0; e->lqi = sim_nearLqi[i]; e->outgoingCost = sim_nearOut[i]; }
		else if(nearAge[i] < 3){ if(++nearAge[i] == 3){ e->lqi = 0; e->outgoingCost = 0; e->transFailure = 0; } }
	}
}
static void links(void)
{
	if(sim_real){ if(sim_near){ linksReal(); } return; }
	if(!sim_near || (nowMs < linksDue)){ return; }
	linksDue = nowMs + 15000;
	g_zb_neighborTbl.activeHead = &g_zb_neighborTbl.neighborTbl[0];
	for(int i = 0; i < sim_near; i++){
		tl_zb_normal_neighbor_entry_t *e = &g_zb_neighborTbl.neighborTbl[i];
		e->used = 1;
		e->addrmapIdx = i;
		e->deviceType = sim_nearAddr[i] ? NWK_DEVICE_TYPE_ROUTER : NWK_DEVICE_TYPE_COORDINATOR;
		if(sim_nearAddr[i] || !sim_hubDown){ e->outgoingCost = sim_nearOut[i]; e->lqi = sim_nearLqi[i]; }
		else{ e->lqi = 0; }                   /* the library waits for the third report that does not come */
		e->activeNext = (i + 1 < sim_near) ? e + 1 : NULL;
	}
	if(route.dstAddr != 0){ search(); }
}

static u16 wayToHub(void)
{
	if(nwkValidNeighborToFwd(0)){ return 0; }
	if((route.dstAddr == 0) && (route.status == NWK_ROUTE_STATE_ACTIVE)){ return route.nextHopAddr; }
	return 0xFFFE;
}

EXPORT int sim_wayNow(void){ return wayToHub(); }
EXPORT void sim_routeSet(int way){ if(!nwkValidNeighborToFwd(0)){ takeRoute(way, 0); } }
static int wayWorks(u16 way)
{
	if(sim_real){
		for(int i = 0; i < sim_near; i++){
			if((sim_nearAddr[i] == way) && sim_nearDead[i]){ return 0; }
		}
	}
	if(sim_hubDown){ return way ? 2 : 0; }
	if(sim_countersBack || sim_ill){ return 2; }
	for(int i = 0; i < sim_near; i++){
		if(sim_nearAddr[i] == way){ return sim_nearWorks[i]; }
	}
	return 0;
}

/* The endpoint hears what became of each message: a few ms later that it arrived.
 * If nothing comes back the stack sends it four times, every two seconds, and each
 * time the way it finds best then. */
#define SIM_MSGS 64
#define SIM_TRIES 4
#define SIM_RETRY_MS 2000
static struct { apsdeDataConf_t cnf; u32 due; int sent; u8 tries; bool used, lost; } msgs[SIM_MSGS];
static u8 apsCounter = 200;
static int straightFailed;

static void attemptReal(int i)
{
	u16 way = wayToHub();
	int works;
	tl_zb_normal_neighbor_entry_t *e;

	if(way == 0xFFFE){
		search();
		way = wayToHub();
		if(way == 0xFFFE){                    /* it waits 10 s for a route, and is given up: aps_nwk_data_confirm_cb(0xD0) */
			sim_sent[msgs[i].sent].way = way;
			sim_sent[msgs[i].sent].tries = msgs[i].tries = SIM_TRIES;
			msgs[i].cnf.status = 0xD0;
			msgs[i].due = nowMs + 10500;
			return;
		}
	}
	works = wayWorks(way);
	sim_macTries++;
	e = nwk_neTblGetByShortAddr(way);
	sim_sent[msgs[i].sent].way = way;
	sim_sent[msgs[i].sent].tries = ++msgs[i].tries;
	if(works == 0){                           /* MAC 0xE9: tl_zbMacMcpsDataConfirmHandler(), and the next try at once */
		sim_macFails++;
		if(e && (e->transFailure++ >= 2)){ e->outgoingCost = 0; }
		if((route.dstAddr == 0) && (route.status == NWK_ROUTE_STATE_ACTIVE) && (route.transFail++ >= 2)){
			route.transFail = 0;
			route.status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
		}
		msgs[i].cnf.status = 0xE9;
		msgs[i].due = nowMs + 25;
		return;
	}
	if(e){ e->transFailure = 0; }
	if(route.dstAddr == 0){ route.transFail = 0; }
	if((works == 1) && !msgs[i].lost){ msgs[i].cnf.status = APS_STATUS_SUCCESS; msgs[i].due = nowMs + 60; }
	else{ msgs[i].cnf.status = APS_STATUS_NO_ACK; msgs[i].due = nowMs + SIM_RETRY_MS; }
}

static void attempt(int i)
{
	bool ok = !msgs[i].lost;

	if(sim_real && sim_near && (msgs[i].cnf.dstAddrMode == APS_SHORT_DSTADDR_WITHEP) && !msgs[i].cnf.dstAddr.addr_short){
		attemptReal(i);
		return;
	}

	if(sim_near && (msgs[i].cnf.dstAddrMode == APS_SHORT_DSTADDR_WITHEP) && !msgs[i].cnf.dstAddr.addr_short){
		u16 way = wayToHub();
		int works;
		if(way == 0xFFFE){ search(); way = wayToHub(); }
		works = wayWorks(way);
		ok = ok && (works == 1);
		if(way == 0){
			straightFailed = works ? 0 : straightFailed + 1;
			if(straightFailed > 2){            /* until its next link report */
				straightFailed = 0;
				nwk_neTblGetByShortAddr(0)->outgoingCost = 0;
			}
		}
		sim_sent[msgs[i].sent].way = way;
	}
	sim_sent[msgs[i].sent].tries = ++msgs[i].tries;
	msgs[i].cnf.status = ok ? APS_STATUS_SUCCESS : APS_STATUS_NO_ACK;
	msgs[i].due = nowMs + ((ok || !sim_near) ? 5 : SIM_RETRY_MS);
}

static af_endpoint_descriptor_t *endpoint(u8 ep)
{
	af_endpoint_descriptor_t *e = af_epDescriptorGet();
	for(int i = 0; i < af_availableEpNumGet(); i++){
		if(e[i].ep == ep){ return &e[i]; }
	}
	return NULL;
}

static void confirms(void)
{
	for(int i = 0; i < SIM_MSGS; i++){
		if(!msgs[i].used || (nowMs < msgs[i].due)){ continue; }
		if((msgs[i].cnf.status != APS_STATUS_SUCCESS) && sim_near && (msgs[i].tries < SIM_TRIES)){
			attempt(i);
		}else{
			apsdeDataConf_t cnf = msgs[i].cnf;
			af_endpoint_descriptor_t *e = endpoint(cnf.srcEndpoint);
			msgs[i].used = FALSE;
			if(e && e->cb_cnf){ e->cb_cnf(&cnf); }
		}
	}
}

u8 af_dataSend(u8 srcEp, epInfo_t *dst, u16 cluster, u16 len, u8 *pld, u8 *cnt)
{
	sim_sent_t *m;
	int i = 0;

	if(cnt){ *cnt = ++apsCounter; }
	sim_sent = host_grow(sim_sent, sim_sentLen, &sentCap, sizeof(*sim_sent));
	m = &sim_sent[sim_sentLen++];
	memset(m, 0, sizeof(*m));
	m->ms = nowMs;
	m->cluster = cluster;
	m->addrMode = dst->dstAddrMode;
	m->addr = dst->dstAddr.shortAddr;
	m->ep = dst->dstEp;
	m->len = len;
	memcpy(m->data, pld, len > SIM_SENT_DATA ? SIM_SENT_DATA : len);

	while((i < SIM_MSGS) && msgs[i].used){ i++; }
	if(i == SIM_MSGS){ return 0; }
	memset(&msgs[i], 0, sizeof(msgs[i]));
	msgs[i].used = TRUE;
	msgs[i].sent = sim_sentLen - 1;
	msgs[i].lost = sim_undelivered || (sim_mute == cluster);
	msgs[i].cnf.srcEndpoint = srcEp;
	msgs[i].cnf.dstEndpoint = dst->dstEp;
	msgs[i].cnf.dstAddrMode = dst->dstAddrMode;
	msgs[i].cnf.dstAddr.addr_short = dst->dstAddr.shortAddr;
	msgs[i].cnf.clusterId = cluster;
	msgs[i].cnf.apsCnt = apsCounter;
	if(sim_undelivered){ sim_undelivered--; }
	attempt(i);
	return 0;
}

/* ---- running it ---- */
static void step(void)
{
	tasksRun();
	ev_timer_process();
	hubAnswer();
	confirms();
	links();
	if(idleTask){ idleTask(); }
	numberPass();
}

EXPORT int sim_boot(void)
{
	inside = 1;
	if(!setjmp(env)){
		ticks = 16u * 1000u * 20u;    /* the chip needs about 20 ms to get here */
		nowMs = 20;
		clockSet();
		user_init(FALSE);
		traceAdd();
	}
	inside = 0;
	return sim_dead;
}

/* Run for `ms`, looking around once a millisecond. */
EXPORT int sim_run(u32 ms)
{
	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		for(; ms; ms--){
			ticks += 16000u;
			nowMs++;
			clockSet();
			hwTimer();
			step();
			traceAdd();
		}
	}
	inside = 0;
	return sim_dead;
}

/* The same in steps of 100 ms, for hours in which nothing fades. */
EXPORT int sim_skim(u32 ms)
{
	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		for(ms /= 100; ms; ms--){
			ticks += 1600000u;
			nowMs += 100;
			clockSet();
			hwTimer();
			step();
			traceAdd();
		}
	}
	inside = 0;
	return sim_dead;
}

/* The main loop is busy with something else for `ms`: time passes, and only the
 * timer interrupt runs. */
EXPORT int sim_stall(u32 ms)
{
	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		for(; ms; ms--){
			ticks += 16000u;
			nowMs++;
			clockSet();
			hwTimer();
		}
	}
	inside = 0;
	return sim_dead;
}

/* Start the clock elsewhere: the chip's 32-bit tick wraps every 268 s. */
EXPORT void sim_ticksSet(u32 t){ ticks = t; }

EXPORT u32 sim_now(void){ return nowMs; }

/* A frame from the network, handed to the lamp the way the stack does. */
EXPORT int sim_receive(u16 cluster, int group, u16 src, u8 srcEp, const u8 *zcl, u16 len)
{
	apsdeDataInd_t *ind;

	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		clockSet();
		ind = (apsdeDataInd_t *)ev_buf_allocate(sizeof(apsdeDataInd_t) + len);
		if(ind){
			memset(ind, 0, sizeof(*ind));
			ind->indInfo.dst_addr_mode = group ? APS_SHORT_GROUPADDR_NOEP : APS_SHORT_DSTADDR_WITHEP;
			ind->indInfo.dst_addr = group ? (u16)group : 0x1234;
			ind->indInfo.dst_ep = TUYA_LIGHT_ENDPOINT;
			ind->indInfo.src_short_addr = src;
			ind->indInfo.src_ep = srcEp;
			ind->indInfo.profile_id = HA_PROFILE_ID;
			ind->indInfo.cluster_id = cluster;
			ind->indInfo.security_status = 1;
			ind->asduLen = len;
			memcpy(ind->asdu, zcl, len);
			endpoint(TUYA_LIGHT_ENDPOINT)->cb_rx(ind);
			tasksRun();
		}
		traceAdd();
	}
	inside = 0;
	return sim_dead;
}

/* What the network layer tells the application. */
EXPORT int sim_bdbInit(int joined)
{
	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		clockSet();
		bdbCb->bdbInitCb(BDB_INIT_STATUS_SUCCESS, (u8)joined);
		traceAdd();
	}
	inside = 0;
	return sim_dead;
}

EXPORT int sim_bdbCommission(int status)
{
	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		clockSet();
		bdbCb->bdbcommissioningCb((u8)status, NULL);
		traceAdd();
	}
	inside = 0;
	return sim_dead;
}

/* The hub removes the lamp from the network. */
EXPORT int sim_leave(void)
{
	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		clockSet();
		leave(NULL);
		traceAdd();
	}
	inside = 0;
	return sim_dead;
}

/* The SDK found something wrong and gives up. */
EXPORT int sim_fault(int code)
{
	if(sim_dead){ return sim_dead; }
	inside = 1;
	if(!setjmp(env)){
		sys_exceptionPost(1, (u8)code);
	}
	inside = 0;
	return sim_dead;
}

EXPORT void sim_forget(void)
{
	sim_traceLen = 0;
	sim_sentLen = 0;
	for(int i = 0; i < SIM_MSGS; i++){ msgs[i].sent = 0; }
	pwmTouched = 1;
	traceAdd();
}

static int timersUsed(void)
{
	/* The control block's type is private to ev_timer.c; the list head is its
	 * first field. */
	extern struct { ev_timer_event_t *timer_head; } ev_timer;
	int n = 0;
	for(ev_timer_event_t *e = ev_timer.timer_head; e && n < 60; e = e->next){ n++; }
	return n;
}

/* Occupy one timer of the pool for good. Returns 0 when none is left. */
static s32 idleTimer(void *arg){ (void)arg; return 0; }
EXPORT int sim_timerTake(void)
{
	extern ev_timer_event_t *ev_timer_freeGet(void);
	ev_timer_event_t *e = ev_timer_freeGet();
	if(!e){ return 0; }
	e->cb = idleTimer;
	ev_on_timer(e, 1000);
	return 1;
}

EXPORT int sim_fxIndex(void){ return g_moesFx.index; }

/* A setting as another build left it. */
EXPORT int sim_nvWrite(u8 module, u8 item, u16 len, u8 *data){ return nv_flashWriteNew(1, module, item, len, data); }

extern void moes_resetSkipNextBoot(void);
EXPORT void sim_skipNextBoot(void){ moes_resetSkipNextBoot(); }

EXPORT void sim_state(sim_state_t *s)
{
	zcl_onOffAttr_t *o = zcl_onoffAttrGet();
	zcl_levelAttr_t *l = zcl_levelAttrGet();
	zcl_lightColorCtrlAttr_t *c = zcl_colorAttrGet();

	memset(s, 0, sizeof(*s));
	s->onOff = o->onOff;
	s->onTime = o->onTime;
	s->level = l->curLevel;
	s->remainLevel = l->remainingTime;
	s->colorMode = c->colorMode;
	s->hue = c->currentHue;
	s->sat = c->currentSaturation;
	s->mireds = c->colorTemperatureMireds;
	s->x = c->currentX;
	s->y = c->currentY;
	s->effect = g_moesFx.effect;
	s->cueRun = g_moesFx.cueRun;
	s->cueCount = g_moesFx.cueCount;
	s->timers = (u8)timersUsed();
	s->blinking = gLightCtx.timerLedEvt ? 1 : 0;
	s->holds = lightFx_holdsOutput();
}
