/********************************************************************************************************
 * @file    light_effects.h
 *
 * @brief   On-device light-show engine.
 *
 * An effect takes over the 5-channel output stage and renders frames at
 * 50 fps until stopped (effect 0 returns the light to its ZCL attributes).
 * Effects are started/stopped through the Tuya manufacturer cluster
 * (cluster 0xEF00, see zcl_tuyaMfg.c and moes_fxwire.h) which zigbee2mqtt
 * drives from a small external converter, and can be broadcast to a Zigbee
 * group so the whole fleet runs one show.
 *
 * BUILD 36 - choreography moves onto the chip. Written against the field
 * notes and wish list of 2026-09-02, after the first real show was built on
 * build 35 and ran into a ~1.55 frame/s transport:
 *
 *   * The timeline runs on the system clock, not on a count of timer
 *     callbacks. A late callback no longer slows the effect, so two fixtures
 *     started together stay together and a phase offset holds.
 *   * PHASE is applied: a real offset into every periodic effect's period.
 *     Plus a persisted fixture INDEX and a broadcast SPREAD (degrees per index
 *     step), so one group frame lays a chase or a wave across the house.
 *   * A frame can carry several datapoints and a DELAY, so "in 400 ms start
 *     explode at level 254" is one atomic broadcast every member schedules
 *     for the same instant.
 *   * A CUE LIST of up to 32 timed entries runs autonomously: a 33-second
 *     show costs one trigger frame instead of thirty-six.
 *   * Show HUE/SATURATION/LEVEL live in the engine, not in the ZCL attributes.
 *     They can be staged while a fixture is dark (nothing shows until an
 *     effect runs), an explicit level renders sparks at full from an OFF
 *     fixture without a visible flare first, a level 0 is a blackout the
 *     effect survives, and STOP always returns to the fixture's own ZCL state
 *     - both stop paths now agree.
 *   * TAKEOVER policy: 0 (default) = any ZCL command takes the output back,
 *     as before; 1 = the effect persists, level/colour commands update the
 *     fixture's own state underneath it, OFF blacks it out and ON restores.
 *   * DURATION self-stops an effect; DENSITY controls burst texture on its
 *     own; a SOLID effect renders a steady show colour from the engine.
 *   * The state is readable: the chip answers a dataQuery with every value
 *     and reports after any unicast change (never after group frames, so a
 *     show does not trigger nineteen replies).
 *
 * BUILD 45, from the wish list of 2026-12-26:
 *
 *   * A white STROBE that lies over whatever the show draws. The cue list runs on
 *     underneath and is where it should be when the strobe ends.
 *   * DRAWS: "of lamps 6 to 18, one or two strobe now", worked out by every lamp
 *     for itself from a seed sent with the start.
 *   * A DIMMER over the whole show that no cue can change; at 0 it runs unseen.
 *   * 64 cues, and cues that set phase, spread, density, duration, takeover,
 *     style, colour fade or start a strobe.
 *   * A lamp that missed the start JOINS at the right second.
 *   * Colours fade, effects can stay on the show's colour, and white can come
 *     from the white LEDs (four times the light of red, green and blue together).
 *   * Fades, pulses and hues move in fine steps, and everything is timed from the
 *     moment a cue was meant for, not from the tick that found it.
 *   * Under takeover "hold" a lamp switched OFF stays dark until it is switched
 *     on. Before, the next cue that started an effect lit it again.
 *
 * BUILD 50, room for bigger shows:
 *
 *   * 900 cues in a list instead of 64, and sixteen stored lists instead of four,
 *     in a part of the flash that nothing used (moes_shows.h).
 *   * No end at 65.5 seconds: a cue can start the list's clock anew.
 *   * A list can go on to another stored one by itself. All lamps of a room do so
 *     in the same tick, with no message from the hub.
 *
 * @date    2026
 *******************************************************************************************************/

#pragma once

#include "moes_fxwire.h"

#if defined(__cplusplus)
extern "C" {
#endif

typedef enum {
	MOES_EF_STEADY = 0,
	MOES_EF_RAINBOW = 1,
	MOES_EF_PULSE = 2,
	MOES_EF_CANDLE = 3,
	MOES_EF_TWINKLE = 4,
	MOES_EF_FIRE = 5,
	MOES_EF_STROBE = 6,
	MOES_EF_WAVE = 7,
	MOES_EF_LIGHTNING = 8,
	MOES_EF_CHASE = 9,
	MOES_EF_COLOR_STEP = 10,
	MOES_EF_SNOW = 11,
	/* Build 25. Chaotic short bursts of hard strobe with darkness between, for
	 * a "sparks / electronics failing" look. Speed (or, from build 36, the
	 * density datapoint) sets how often bursts land; every fixture draws its own
	 * seed per run, so a room scatters rather than flashing in unison. Runs
	 * entirely on the chip: one command starts it, one stops it. */
	MOES_EF_BURST = 12,
	/* Build 26. One-shot bloom: golden hue swelling into full bright white, then
	 * HELD rather than looped - the explosion at the end of the countdown. Speed
	 * sets how violent the bloom is. Send "stop" to hand the output back. */
	MOES_EF_EXPLODE = 13,
	/* Build 36. A steady frame of the show colour at the show level, owned by
	 * the engine. The way to light a dark fixture in a chosen colour from one
	 * frame without touching its ZCL state, or to black it out (level 0) and
	 * bring it back. */
	MOES_EF_SOLID = 14,
	MOES_EF_MAX
} moes_effect_e;

/* Everything a show can set. Reportable; persists in RAM until changed (the
 * index persists in NV). The first part is not reset by a stop: it is always
 * exactly what was last written. */
typedef struct {
	u8  effect;      /* moes_effect_e, MOES_EF_STEADY when idle */
	u8  speed;       /* 1..100, 50 default */
	u16 phase;       /* 0..359, this fixture's own timeline offset */
	u16 spread;      /* 0..359, degrees of extra phase per index step */
	u8  index;       /* 0..254, MOES_FX_INDEX_NONE when unassigned */
	u16 hue;         /* 0..359 or MOES_FX_HUE_FOLLOW */
	u8  sat;         /* 0..100 */
	u8  level;       /* 0..254 or MOES_FX_LEVEL_FOLLOW */
	u8  takeover;    /* 0 = a ZCL command stops the effect, 1 = it persists */
	u8  density;     /* 0 = from speed, else 1..100 percent of burst slots */
	u16 duration;    /* ms an effect runs before stopping itself, 0 = forever */
	u8  cueRun;      /* 0 idle, 1 running once, 2 looping */
	u16 cueCount;    /* entries loaded (contiguous from 0) */
	/* Build 45. These go back to their defaults when a show ends, so that none
	 * can spoil a later show that does not know them. */
	u8  dimmer;      /* 0..100 percent of the light, 100 default */
	u8  style;       /* MOES_FX_STYLE_*, 0 default */
	u8  strobeLevel; /* 1..254, 254 default */
	u16 colourFade;  /* ms a change of hue or saturation takes, 0 default */
	u32 seed;        /* what the draws are made from */
} moes_fx_t;

extern moes_fx_t g_moesFx;

/* Before stack_init(): a plain memset, no stack or NV dependency. */
void lightFx_init(void);

/* After stack_init() (nv_init() lives inside it): restore the fixture index. */
void lightFx_nvLoad(void);

/* After that, and once the light is on: it may take a moment. Finds the stored
 * shows and loads the one in slot 0. */
void lightFx_showsInit(bool crashing);

/* Hand the output back to the ZCL state. A running cue list carries on unless
 * abortSequence is set. */
void lightFx_stop(bool abortSequence);

/* A command is about to change the light. Under takeover policy 0 that ends the
 * show, also a list that is between two steps and shows nothing just now. */
void lightFx_giveWay(void);

/* True while an effect owns the output stage. */
bool lightFx_active(void);

/* True while a show runs: an effect, a strobe, or a cue list, also between two
 * steps that show nothing. */
bool lightFx_running(void);

/* True while an effect must survive a ZCL command (takeover policy 1). */
bool lightFx_holdsOutput(void);

/* Called by the on/off handler before it renders: under takeover policy 1 an
 * OFF blacks the effect out and an ON brings it back. */
void lightFx_zclOnOff(u8 onOff);

/* Apply a parsed datapoint frame now (delay is the caller's business). Returns
 * MOES_FXE_NONE, or why it was refused, with the detail in *detail. */
u8 lightFx_applyFrame(const moes_fxFrame_t *f, u16 *detail);

/* Cue list. Checked entries arrive in wire form (moes_fxwire.h), n at a time
 * from `start`; start 0 begins a new list, and so does any other part once the
 * list has been run, saved or recalled. A list runs only once every entry from 0
 * to the highest loaded has arrived. */
bool lightFx_cueLoad(u16 start, const u8 *wire, u8 n);

/* Fill the reports with the current state. The second one leaves the error to
 * the caller. */
void lightFx_report(moes_fxReport_t *out);
void lightFx_report2(moes_fxReport2_t *out);

/* The checksums of the stored shows, MOES_FX_CUE_SLOTS of them, 0 = empty. */
const u32 *lightFx_slotCrcs(void);

/* Implemented by zcl_tuyaMfg.c. The engine changed state on its own (a
 * duration ran out, a cue list finished) - report it if anyone is listening. */
void tuyaFx_stateChanged(void);

/* Also there: a show could not go on, MOES_FXE_* and its detail. */
void tuyaFx_failed(u8 reason, u16 detail);

#if defined(__cplusplus)
}
#endif
