/********************************************************************************************************
 * @file    moes_hub.h
 *
 * @brief   A lamp the hub cannot reach repairs itself (build 47).
 *
 * WHY
 *
 * A lamp can be lit, obey its room and still never answer the hub: three did on
 * 2026-10-29, until their power was cut. The restart cleared what the lamp had
 * wrong in its memory. Two ways to get there are known from the network library:
 *
 *  - It sends straight to the hub whenever the hub is among its neighbours and
 *    says that it hears the lamp, however poor that link is, and whatever its
 *    route says. After three failures it stops, but the hub's next link report,
 *    every 15 s, starts it again.
 *  - It ignores every neighbour whose message counter is lower than the one it
 *    remembers. A hub that was set back to an older backup is ignored for hours.
 *
 * WHAT IT DOES
 *
 * Every 20 to 28 minutes it tells the hub whether it is on or off, and asks for an
 * acknowledgement: a round trip. By the way the hub's picture of the lamp stays
 * right. When no answer comes it asks again within seconds, and then
 *   1. sends by way of its best neighbours, one after the other. It stays away for
 *      12 hours from a way that failed by itself, or that was slow twice in a row;
 *      for 10 minutes if several failed, for then it was rather the hub;
 *   2. forgets its neighbours' counters and its route, looks for a new one, and
 *      announces itself. That takes a minute in all;
 *   3. goes on every 5 to 10 minutes, and restarts once it has been off for five:
 *      after 45 to 67 minutes if it still hears the hub (a message, or the link
 *      reports that reach a lamp near enough), else after 8 to 12 hours. A hub
 *      that is down so restarts nobody soon, and a lamp that hears nothing of it
 *      leaves its ways alone.
 * Whatever its start-up settings say, it stays off over such a restart.
 *
 * Rejoining the network is left out on purpose: it can give the lamp a new
 * address, and a restart cures at least as much.
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#if defined(__cplusplus)
extern "C" {
#endif

typedef struct{
	u32 silent;			/* s since the hub last acknowledged; since the start, if it never did */
	u16 unanswered;		/* questions that got no acknowledgement */
	u16 way;			/* how the last one went: 0x0000 straight, else the neighbour that passed it on, 0xFFFE no way known */
	/* How often the hub came back, and after what: */
	u8  backAgain;		/* the same question once more */
	u8  backOther;		/* another way */
	u8  backForgot;		/* forgetting counters and route */
	u8  waysLeft;		/* how often it left a way, because it failed or needed too many tries */
	u8  restarts;		/* how often it restarted for the hub: kept in the settings, by moes_health.c */
}moes_hub_t;

extern moes_hub_t g_moesHub;

/* On every pass of the main loop, and once a second (moes_healthTask()). */
void moes_hubTask(void);
void moes_hubSecond(void);

/* A message for the lamp arrived from this network address. `answer`: to one of
 * its own, which makes a question needless. */
void moes_hubHeard(u16 from, bool answer);

/* What became of a message of ours (af_dataCnf_cb_t). */
void moes_hubSent(void *arg);

#if defined(__cplusplus)
}
#endif
