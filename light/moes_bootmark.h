/********************************************************************************************************
 * @file    moes_bootmark.h
 *
 * @brief   Why the lamp restarted: two bytes that survive a restart.
 *
 * WHY THIS EXISTS
 *
 * Every reset in this firmware was silent. All 26 ZB_EXCEPTION_POST sites in the
 * SDK funnel into tuyaLightSysException(), which resets and records nothing, and
 * z2m cannot see a reset at all - during the 2026-08-30 reset loop the pilot
 * logged leave_count 0, network_address_changes 0 and zero errors while
 * rebooting every 15 s. An exception reset, a watchdog reset and a brownout were
 * therefore indistinguishable, which is precisely what produced three confident
 * wrong diagnoses on 2026-08-29 and cost most of a day.
 *
 * WHY ANALOG REGISTERS AND NOT NV
 *
 * sys_exceptionPost() is called synchronously from wherever the fault was
 * detected - including from inside the NV layer itself - so writing flash there
 * can leave a sector half written; and a reset loop would grind the sector at
 * hundreds of writes an hour.
 *
 * The always-on registers 0x3a, 0x3b and 0x3c keep their value over a restart
 * and are cleared by a power cut (pm.h; the first half measured on the bench on
 * 2026-12-26). 0x35 to 0x39 are not kept, and 0x3c belongs to the SDK.
 *   0x3b  the reason, written by whoever restarts the lamp
 *   0x3a  0 after a power cut. Otherwise 1 + the number of starts that are not
 *         in the settings yet (moes_health.c). That it is not 0 is how a restart
 *         that gave no reason, the watchdog's, is told from a power cut; until
 *         build 44 both read 0.
 *
 * HOW TO READ IT IN THE FIELD: attribute 0x0004 on cluster 0xEF00, beside the
 * other numbers of moes_health.h.
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#if defined(__cplusplus)
extern "C" {
#endif

/* 1 to 0xDF: an exception of the SDK, SYS_EXCEPTTION_* code (proj/os/ev.h) + 1. */
#define MOES_RESTART_POWER      0x00	/* the power came back */
#define MOES_RESTART_SILENT     0xE0	/* nobody said why: watchdog, programmer, or a dip too short to clear the chip */
#define MOES_RESTART_UPDATE     0xE1	/* new firmware installed */
#define MOES_RESTART_GESTURE    0xE2	/* wiped with the wall switch */
#define MOES_RESTART_LEAVE      0xE3	/* wiped because the network told it to leave */
#define MOES_RESTART_STUCK      0xE4	/* the main loop stood still for a minute (moes_liveness.c) */
#define MOES_RESTART_HUB        0xE5	/* the hub had not answered for long (moes_hub.c) */

/* Why this start happened. Lives here so the ZCL attribute table can point
 * straight at it. */
extern u8 g_moesBootMarkPrev;

/* Read both registers and get them ready for the next restart. MUST be the
 * first thing user_init() does, before anything can fault. */
void moes_bootMarkInit(void);

/* Record the exception currently being handled, then return; the caller resets.
 * Reads the SDK's own T_evtExcept[] rather than taking an argument, because the
 * registered handler signature carries no parameters. */
void moes_bootMarkException(void);

/* Say why the lamp is about to restart: one of the codes above, or
 * MOES_RESTART_POWER to take it back. One register write, fit for an IRQ. */
void moes_bootMarkSet(u8 code);

/* Has a reason been given for a restart that is still to come? */
bool moes_bootMarkIsSet(void);

/* Was it a fault, and not the power, an update, a wipe or the hub? */
bool moes_bootMarkIsFault(u8 code);

/* Did the lamp restart by itself, and with its settings: an update, a fault that
 * gave a reason, the hub? Then it goes on as it was. */
bool moes_bootMarkIsOwn(u8 code);

/* Starts since the last moes_bootMarkSaved() that ended in a fault, this one not
 * included. */
u8 moes_bootMarkUnsaved(void);
void moes_bootMarkSaved(void);

#if defined(__cplusplus)
}
#endif
