/********************************************************************************************************
 * @file    moes_health.h
 *
 * @brief   What a lamp can tell about itself (build 45).
 *
 * Read-only attributes on cluster 0xEF00, from ZCL_ATTRID_TUYA_DIAG_LAST_BOOT
 * (0x0004, moes_bootmark.h) to 0x001D; from 0x0016 on they come from moes_hub.h:
 *
 *     {"read":{"cluster":"manuSpecificTuya","attributes":[4,5,6,7,8,9,10,11]}}
 *     {"read":{"cluster":"manuSpecificTuya","attributes":[12,13,14,15,16,17,18,19,20,21]}}
 *     {"read":{"cluster":"manuSpecificTuya","attributes":[22,23,24,25,26,27,28,29]}}
 *
 * The number of starts and faults and the last reasons are kept in the settings
 * and so go back to zero with them; the last wipe is written after it. The rest
 * counts from the last start.
 *
 * It also checks the program in flash against its own checksum. A lamp whose
 * program is damaged reports a file version one lower than it was built with, so
 * the hub will offer it the same build again.
 *
 * And it announces the lamp on the network after every start, which the network
 * library does not do for a lamp that knows its network: after an update at once
 * (zigbee2mqtt waits two minutes for that), after a power cut within two minutes,
 * and both times once more 20 seconds later, for nobody acknowledges a broadcast.
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#if defined(__cplusplus)
extern "C" {
#endif

/* Why the settings were last erased. */
#define MOES_WIPE_NONE        0	/* never, as far as this lamp knows */
#define MOES_WIPE_GESTURE     1	/* five quick power cycles */
#define MOES_WIPE_LEAVE       2	/* the network told it to leave */
#define MOES_WIPE_FOREIGN     3	/* unreadable, or not ours: also every lamp fresh from the original firmware */

#define MOES_PROGRAM_UNCHECKED  0
#define MOES_PROGRAM_RIGHT      1
#define MOES_PROGRAM_DAMAGED    2

typedef struct{
	u32 uptime;			/* s since the start */
	u32 programSum;		/* CRC of the program as it is in flash: the last four bytes of its image file */
	u16 starts;
	u16 faults;			/* how many of them after a fault (moes_bootMarkIsFault) */
	u16 joins;			/* times it joined a network, or came back to it, after the start */
	u16 undelivered;	/* messages of its own that did not get through */
	u8  lastFault;		/* the reason of the last start after a fault */
	u8  lastWipe;
	u8  timersFree;		/* of 24 */
	u8  timersFreeLeast;
	u8  program;		/* MOES_PROGRAM_* */
}moes_health_t;

extern moes_health_t g_moesHealth;

/* The stored frequency trim of the crystal (0xFE000), as rf_drv_cap() in the SDK
 * found it: 0 = none stored, 1 = used, 2 = used, but it looks odd. */
extern u8 g_moesCrystalTrim;

/* After the settings are readable and moes_rescueBootCheck() has run. */
void moes_healthInit(void);

/* Several starts in a row, this one's predecessor included, ended in a fault
 * within a minute. A start that lasts longer ends the row, and so does a power cut. */
bool moes_healthCrashing(void);

/* The start before this one was with another build, or left no record. */
bool moes_healthNewBuild(void);

/* On every pass of the main loop. */
void moes_healthTask(void);

/* It started with a network it is a member of. */
void moes_healthOnNetwork(void);

/* It has joined a network or come back to it, later than at the start. */
void moes_healthJoined(void);

/* What became of a message of ours (af_dataCnf_cb_t). */
void moes_healthSent(void *arg);

#if defined(__cplusplus)
}
#endif
