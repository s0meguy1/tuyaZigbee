/**
 * zigbee2mqtt external converter - Moes ZB-TDD6-RCW-4 (TS0505B / _TZ3210_b8jdosxo)
 *
 * Does two things the built-in definition cannot:
 *   1. `ota: true`, without which z2m refuses these lights any OTA at all
 *      (dist/extension/otaUpdate.js bails on `if (!device.definition?.ota)`).
 *   2. Exposes the custom firmware's on-device light-show engine, which is
 *      implemented and running on the chip but unreachable from Home
 *      Assistant because nothing in the stock ZCL surface addresses it.
 *
 * SUPERSEDES the three earlier drafts in this directory. Keep exactly one
 * external converter matching this fingerprint - two definitions claiming the
 * same device is not a supported configuration.
 *
 * BUILD 36 (2026-09-02). Everything from build 27 still works exactly as it
 * did; the additions were written against the wish list of the first real
 * show, which found itself rationing a ~1.55 frame/s transport:
 *
 *   light_show_cue       ONE frame carrying several parameters plus an
 *                        optional delay, applied atomically on every member.
 *                        `{"light_show_cue":{"effect":"explode","level":254,
 *                        "delay":400}}` arms an explosion 400 ms ahead.
 *   light_show_cue_list  up to 32 timed entries uploaded to the chip, then
 *   light_show_cue_run   started with one frame and played at 50 fps locally.
 *   light_show_cue_save / _recall / _slots   (build 43) shows stored in flash
 *                        on the chip, four slots; slot 0 reloads at power-up.
 *   light_show_index     a persisted per-fixture index (set once, unicast!),
 *   light_show_spread    plus degrees of phase per index step, so one group
 *                        broadcast of pulse/strobe/chase/rainbow/wave runs
 *                        across the house in order. Phase itself now works.
 *   light_show_level     show brightness independent of the fixture's own
 *                        level (255 = follow it, the default). Sparks from a
 *                        dark fixture without a flare; 0 = blackout.
 *   light_show_takeover  'release' (default, a ZCL command stops the show) or
 *                        'hold' (the show survives; OFF blacks it out, ON
 *                        brings it back, level/colour update underneath).
 *   light_show_duration  ms before an effect stops itself (0 = forever).
 *   light_show_density   burst texture, percent of one-second slots.
 *   'solid'              a new effect: the show colour at the show level.
 *
 *   Colour is now SHOW state. light_show_hue/saturation no longer recolour an
 *   idle fixture (build 27-35 wrote the ZCL attributes, which turned an
 *   occupied kitchen blue during a pre-show); they are staged until an effect
 *   runs, apply live to a running one, and STOP returns the fixture to its own
 *   colour on every path. hue 360 = follow the fixture's colour.
 *
 * BUILD 45 (2026-12-26). The controls marked "build 45" appear only on lamps
 * that run it, and a group write that uses one is refused while the group still
 * holds an older lamp: those refuse the whole frame, so half a room would react.
 *
 *   light_show_strobe    white flicker laid over whatever the show draws, for so
 *                        many ms: {"light_show_strobe":{"ms":800}}.
 *   light_show_dimmer    percent, scales everything a show draws.
 *   light_show_color_fade ms that every change of the show colour takes.
 *   light_show_style     'keep_color': chase, color_step, snow and wave stay on
 *                        the show colour. 'bright': show colours use the white
 *                        LEDs too, which are far stronger than the coloured ones.
 *   light_show_cue_run   'join' / 'join_loop': as run / loop for a lamp that is
 *                        not running its list, nothing for one that is. With
 *                        `position` (ms) in the same light_show_cue a lamp that
 *                        missed the start comes in where the others are.
 *   light_show_cue_list  64 entries. An entry may also name phase, spread,
 *                        duration, takeover, density, strobe, color_fade and
 *                        style, or be a draw: {"t":12000,"draw":{"first":6,
 *                        "last":18,"min":1,"max":2,"ms":900}} makes one or two
 *                        of the lamps with index 6 to 18 flicker, chosen by the
 *                        lamps themselves from `seed` in the starting cue.
 *   light_show_cue_crc, light_show_slot_crcs   checksums of the loaded and the
 *                        stored lists: compare instead of counting entries.
 *   light_show_error     why the lamp refused the last frame.
 *   health               {"health":""} to .../get fills the key `health`: why and
 *                        how often it restarted, uptime, lost messages, free
 *                        timers, whether its program is intact. From build 47 also
 *                        when the hub last answered it, and what it did about it
 *                        when it did not (light/moes_hub.h).
 *
 *   State is REAL: every value is reported by the chip after a unicast write
 *   and on `/get`. Group writes are deliberately not reported (nineteen
 *   fixtures answering every cue would eat the show's airtime), so after a
 *   group write the published state is optimistic, as before.
 *
 * BUILD 50 (2026-12-27). Long shows. As with build 45, what is new is refused
 * for a group that still holds an older lamp; everything an older lamp can do
 * goes out in the same bytes as before, to it and to a new one.
 *
 *   light_show_cue_list  900 entries, and t up to a day (86,400,000 ms). t is
 *                        still the time from the start of the show. On the wire
 *                        it has two bytes, 65.5 s, so in a longer list this
 *                        converter puts in entries that start the lamp's clock
 *                        again, where they are needed. They count towards the
 *                        900 and are in light_show_cue_count and _crc. In a loop
 *                        the last entry's t is the loop length, as ever. With an
 *                        entry at least every 65.5 s one list reaches 16 hours; a
 *                        longer show takes a second one, see next_slot.
 *                        900 entries are 129 messages: send them well before the
 *                        show, and compare the checksum afterwards.
 *   next_slot            in the last entry of a list: the show goes on with the
 *                        list in that flash slot, at this t, without a message:
 *                        {"t":600000,"next_slot":5}. The entries of that list
 *                        count from there. Started with "loop" the show repeats
 *                        the list that has no next_slot, or goes round all of them
 *                        if the last one goes on to the first. The draws of a list
 *                        count from 0 again and so would pick the same lamps in
 *                        the same order as the first list's: give the first draw
 *                        of each range a `number` to go on from.
 *   light_show_cue_save / _recall   slots 0-15 instead of 0-3.
 *   light_show_cue_erase empties a slot; also `cue_erase` in light_show_cue. One
 *                        message can save, recall or erase, not two of them.
 *   position             in light_show_cue: up to a day as well.
 *   light_show_slot_crcs has 16 values, the first four where they always were.
 *
 * --------------------------------------------------------------------------
 * WHY NOT THE STOCK `effect` EXPOSE
 *
 * The built-in light extend already exposes a ZCL `effect` (blink, breathe,
 * okay, channel_change, finish_effect, stop_effect, colorloop,
 * stop_colorloop). Those map to genIdentify.triggerEffect and
 * lightingColorCtrl.colorLoopSet, and none of them reaches the firmware's
 * engine. (colorLoopSet in particular lands on a do-nothing stub, so that
 * option silently does nothing on this firmware.) These controls are
 * therefore named light_show* rather than effect* - reusing the name would
 * collide in both the exposes list and the toZigbee key lookup.
 *
 * --------------------------------------------------------------------------
 * WIRE FORMAT - verified against both ends, not assumed
 *
 * Firmware (light/zcl_tuyaMfg.c, light/moes_fxwire.c) registers cluster
 * 0xEF00 with MANUFACTURER_CODE_NONE and accepts commands 0x00/0x01, parsing:
 *     seq u16, then repeated: dp u8, type u8, len u16 BIG endian, data[len]
 * reading each value big-endian from up to 4 bytes. A frame is atomic: one
 * bad value rejects the whole frame. Command 0x03 (dataQuery) is answered
 * with a dataReport (0x02) carrying every datapoint.
 *
 * herdsman defines 0xEF00 as `manuSpecificTuya` with manufacturerCode
 * undefined, so it emits plain (non manufacturer-specific) frames - which is
 * exactly what the firmware's MANUFACTURER_CODE_NONE registration requires.
 * A dataRequest carries a whole list of datapoints in one frame; the compact
 * 1/2-byte values built here are folded by the firmware exactly like
 * herdsman's 4-byte ones, and the firmware's reports use the same widths
 * (convertBufferToNumber folds any length).
 *
 * Datapoints (light/moes_fxwire.h):
 *     0x6E effect     enum  0..14, 0 = stop     0x75 level    0..254, 255 follow
 *     0x6F speed      1..100                    0x76 fade     ms (same frame)
 *     0x70 phase      0..359                    0x77 delay    ms (whole frame)
 *     0x71 hue        0..359, >=360 follow      0x78 duration ms, 0 forever
 *     0x72 saturation 0..100                    0x79 takeover 0 release/1 hold
 *     0x73 index      0..254, 255 none (NV)     0x7A density  0 auto, 1..100
 *     0x74 spread     0..359                    0x7B cue_load raw, 0x7C cue_run
 *                                               0x7D cue_count (report only)
 *     0x7E cue_save, 0x7F cue_recall  slot      0x80 cue_slots (report only)
 *          0-3, from build 50 0-15
 *   build 45:
 *     0x81 strobe     [level][speed][ms u16]    0x85 slot_crcs  u32 each (report only)
 *     0x82 dimmer     0..100 %                  0x86 position   ms, with cue_run
 *     0x83 seed       u32                       0x87 color_fade ms
 *     0x84 cue_crc    u32 (report only)         0x88 style      bits
 *                                               0x89 error      (report only)
 *   build 50:
 *     0x8A cue_load16 raw, start of two bytes   0x8B cue_erase  slot 0-15
 * and three reports have another width: cue_count 2 bytes instead of 1, cue_slots
 * 2 instead of 1, error 4 instead of 3 (the last one is the high half of its
 * number). slot_crcs has 16 values instead of 4. Both widths are read here: a
 * house has both kinds of lamp while it is being updated.
 *
 * On a light still running STOCK firmware these controls do nothing at all -
 * the stock app ignores these datapoint ids - so one definition safely covers
 * the fleet mid-migration.
 *
 * --------------------------------------------------------------------------
 * Install: data/external_converters/ (z2m >= 2.0 auto-loads every file in
 * that directory; the old `external_converters:` YAML key is ignored).
 * z2m loads it at its start, or at once when it is saved through its own page
 * or the topic bridge/request/converter/save.
 */

const {crc32} = require('node:zlib');
const {definitions} = require('zigbee-herdsman-converters/devices/tuya');
const tuya = require('zigbee-herdsman-converters/lib/tuya');
const utils = require('zigbee-herdsman-converters/lib/utils');
const exposes = require('zigbee-herdsman-converters/lib/exposes');
const globalStore = require('zigbee-herdsman-converters/lib/store');
const tz = require('zigbee-herdsman-converters/converters/toZigbee');
const ea = exposes.access;

const builtin = definitions.find((d) => (d.whiteLabel || []).some((w) => w.model === 'ZB-TDD6-RCW-4'));
if (!builtin) {
    throw new Error('moes_ts0505b_light_show: built-in TS0505B_1 definition not found - z2m changed, review before using');
}

// Index IS the wire value; order must match moes_effect_e in
// light/light_effects.h. Do not reorder or insert.
const EFFECTS = [
    'stop',      //  0 MOES_EF_STEADY - hands the output stage back to normal ZCL control
    'rainbow',   //  1
    'pulse',     //  2
    'candle',    //  3
    'twinkle',   //  4
    'fire',      //  5
    'strobe',    //  6
    'wave',      //  7
    'lightning', //  8
    'chase',     //  9
    'color_step', // 10
    'snow',      // 11
    // 12. Chaotic short bursts of hard strobe with darkness between - a
    // "sparks / failing electronics" look rather than a decorative pattern.
    // light_show_speed (or light_show_density) sets how OFTEN bursts land;
    // every fixture draws its own random schedule, so a room scatters from one
    // group broadcast with no phase needed.
    'burst',
    // 13. One-shot bloom: a golden hue swelling into full bright white, then
    // HELD rather than looped - the explosion at the end of a countdown.
    // light_show_speed sets how violent it is (100 = near-instant flash,
    // 1 = slow swell). Unlike the other effects this ignores the current hue:
    // here the colour IS the effect. Send 'stop' to hand the output back.
    'explode',
    // 14. The show colour at the show level, held. Lights a dark fixture in a
    // chosen colour from one frame without touching its own state, or blacks
    // it out (level 0) and brings it back.
    'solid',
];

const DP = {
    EFFECT: 0x6e, SPEED: 0x6f, PHASE: 0x70, HUE: 0x71, SATURATION: 0x72,
    INDEX: 0x73, SPREAD: 0x74, LEVEL: 0x75, FADE: 0x76, DELAY: 0x77,
    DURATION: 0x78, TAKEOVER: 0x79, DENSITY: 0x7a, CUE_LOAD: 0x7b, CUE_RUN: 0x7c,
    CUE_COUNT: 0x7d,
    CUE_SAVE: 0x7e, CUE_RECALL: 0x7f, CUE_SLOTS: 0x80,   // build 43: stored shows
    STROBE: 0x81, DIMMER: 0x82, SEED: 0x83, CUE_CRC: 0x84, SLOT_CRCS: 0x85,   // build 45
    POSITION: 0x86, COLOR_FADE: 0x87, STYLE: 0x88, ERROR: 0x89,
    CUE_LOAD16: 0x8a, CUE_ERASE: 0x8b,                   // build 50
};

const HUE_FOLLOW = 360;      // wire value meaning "follow the fixture's colour"
const LEVEL_FOLLOW = 255;    // wire value meaning "follow the fixture's brightness"
const INDEX_NONE = 255;
const TAKEOVER = ['release', 'hold'];   // index IS the wire value
const CUE_RUN = ['stop', 'run', 'loop', 'join', 'join_loop']; // index IS the wire value; the last two: build 45
const STYLE = ['normal', 'keep_color', 'bright', 'keep_color_bright']; // index IS the wire value (two bits)
const CUE_MAX = 900;         // entries in one list, from build 50
const CUE_MAX_48 = 64;       // builds 45 to 48
const CUE_MAX_44 = 32;       // up to build 44
const CUE_SET = 0xfe;        // second kind of cue entry, build 45: set one datapoint
const CUE_DRAW = 0xfd;       // third kind, build 45: some lamps of a range strobe
const CUE_CLOCK = 0xfc;      // fourth kind, build 50: the clock starts again here, or the show goes on with a stored list
const CLOCK_ZERO = 0;
const CLOCK_NEXT = 1;
const CUE_WIRE_LEN = 9;
const CUE_PER_FRAME = 7;     // 7 * 9 + 1 = 64 raw + 4 dp header + 2 seq = 70 bytes: inside one unfragmented frame (build 43: was 6)
const CUE_SLOTS = 16;        // flash slots for stored shows on the chip, from build 50
const CUE_SLOTS_48 = 4;      // builds 43 to 48
const T_WIRE_MAX = 65535;    // ms that the two bytes of an entry's time can say
const SHOW_MAX = 86400000;   // ms, a day: the latest an entry can come, or a show be joined at (build 50)
const FRAME_MAX = 76;        // bytes of Tuya payload that still fit one group broadcast

const cueMax = (build) => (build < 45 ? CUE_MAX_44 : build < 50 ? CUE_MAX_48 : CUE_MAX);
const lastSlot = (build) => (build < 50 ? CUE_SLOTS_48 : CUE_SLOTS) - 1;
const lastMoment = (build) => (build < 50 ? T_WIRE_MAX : SHOW_MAX);

// --- value helpers -------------------------------------------------------

const num = (key, value, lo, hi) => {
    const n = Number(value);
    if (!Number.isFinite(n) || !Number.isInteger(n) || n < lo || n > hi) {
        throw new Error(`${key} must be an integer ${lo}-${hi}, got '${value}'`);
    }
    return n;
};

// Number() makes 0 of '', null and [], and slot 0 is the show that comes back at
// power-up: what empties a slot or goes on to one has to name it.
const slotNumber = (key, value) => {
    if (typeof value !== 'number' && (typeof value !== 'string' || value.trim() === '')) {
        throw new Error(`${key} must be an integer 0-${CUE_SLOTS - 1}, got '${value}'`);
    }
    return num(key, value, 0, CUE_SLOTS - 1);
};

const effectIndex = (value) => {
    const index = typeof value === 'string' ? EFFECTS.indexOf(value) : Number(value);
    if (!Number.isInteger(index) || index < 0 || index >= EFFECTS.length) {
        throw new Error(`unknown light_show '${value}'; one of: ${EFFECTS.join(', ')}`);
    }
    return index;
};

const enumIndex = (key, table, value) => {
    const index = typeof value === 'string' ? table.indexOf(value) : Number(value);
    if (!Number.isInteger(index) || index < 0 || index >= table.length) {
        throw new Error(`${key} must be one of ${table.join(', ')}, got '${value}'`);
    }
    return index;
};

// hue accepts 0-359, 'follow' or 360; level accepts 0-254, 'follow' or 255
const hueValue = (value) => (value === 'follow' ? HUE_FOLLOW : num('hue', value, 0, HUE_FOLLOW));
const levelValue = (value) => (value === 'follow' ? LEVEL_FOLLOW : num('level', value, 0, LEVEL_FOLLOW));

// Compact datapoint values. herdsman's sendDataPointValue always sends four
// bytes; the firmware folds any length, so u8 fields go as one byte and u16 as
// two. That is what lets a complete cue fit one group broadcast.
const dpEnum = (dp, v) => ({dp, datatype: tuya.dataTypes.enum, data: Buffer.from([v & 0xff])});
const dpRaw = (dp, buf) => ({dp, datatype: tuya.dataTypes.raw, data: buf});
const dpU8 = (dp, v) => ({dp, datatype: tuya.dataTypes.number, data: Buffer.from([v & 0xff])});
const dpU16 = (dp, v) => ({dp, datatype: tuya.dataTypes.number, data: Buffer.from([(v >> 8) & 0xff, v & 0xff])});
const dpU32 = (dp, v) => ({dp, datatype: tuya.dataTypes.number, data: Buffer.from([v >>> 24, (v >>> 16) & 0xff, (v >>> 8) & 0xff, v & 0xff])});

const frameBytes = (dpValues) => 2 + dpValues.reduce((n, d) => n + 4 + d.data.length, 0);

// The library exports only the one-datapoint senders (sendDataPointValue and
// friends); its multi-datapoint sender is internal. This is the same call it
// makes, with the same per-entity sequence counter, so the seq stream stays
// continuous with the library's own senders.
const send = async (entity, dpValues) => {
    if (frameBytes(dpValues) > FRAME_MAX) {
        throw new Error(`light show frame is ${frameBytes(dpValues)} bytes; more than ${FRAME_MAX} will not fit one group broadcast - split it`);
    }
    const seq = globalStore.getValue(entity, 'sequence', 0);
    globalStore.putValue(entity, 'sequence', (seq + 1) % 0xffff);
    await entity.command('manuSpecificTuya', 'dataRequest', {seq, dpValues}, {disableDefaultResponse: true});
};

// One field of a cue -> its datapoint plus the optimistic state it implies.
const CUE_FIELDS = {
    effect: (v) => {
        const i = effectIndex(v);
        return [dpEnum(DP.EFFECT, i), {light_show: EFFECTS[i]}];
    },
    speed: (v) => {
        const n = num('speed', v, 1, 100);
        return [dpU8(DP.SPEED, n), {light_show_speed: n}];
    },
    phase: (v) => {
        const n = num('phase', v, 0, 359);
        return [dpU16(DP.PHASE, n), {light_show_phase: n}];
    },
    spread: (v) => {
        const n = num('spread', v, 0, 359);
        return [dpU16(DP.SPREAD, n), {light_show_spread: n}];
    },
    hue: (v) => {
        const n = hueValue(v);
        return [dpU16(DP.HUE, n), {light_show_hue: n}];
    },
    saturation: (v) => {
        const n = num('saturation', v, 0, 100);
        return [dpU8(DP.SATURATION, n), {light_show_saturation: n}];
    },
    level: (v) => {
        const n = levelValue(v);
        return [dpU8(DP.LEVEL, n), {light_show_level: n}];
    },
    fade: (v) => {
        const n = num('fade', v, 0, 65535);
        return [dpU16(DP.FADE, n), {}];
    },
    delay: (v) => {
        const n = num('delay', v, 0, 65535);
        return [dpU16(DP.DELAY, n), {}];
    },
    duration: (v) => {
        const n = num('duration', v, 0, 65535);
        return [dpU16(DP.DURATION, n), {light_show_duration: n}];
    },
    takeover: (v) => {
        const i = enumIndex('takeover', TAKEOVER, v);
        return [dpEnum(DP.TAKEOVER, i), {light_show_takeover: TAKEOVER[i]}];
    },
    density: (v) => {
        const n = num('density', v, 0, 100);
        return [dpU8(DP.DENSITY, n), {light_show_density: n}];
    },
    cue_run: (v) => {
        const i = enumIndex('cue_run', CUE_RUN, v);
        return [dpEnum(DP.CUE_RUN, i), {light_show_cue_run: CUE_RUN[i]}];
    },
    // Build 43: stored shows. Save needs a complete uploaded list on the chip;
    // recall replaces the chip's list with a stored one (and stops a running list).
    cue_save: (v) => {
        const n = num('cue_save', v, 0, CUE_SLOTS - 1);
        return [dpU8(DP.CUE_SAVE, n), {}];
    },
    cue_recall: (v) => {
        const n = num('cue_recall', v, 0, CUE_SLOTS - 1);
        return [dpU8(DP.CUE_RECALL, n), {}];
    },
    cue_erase: (v) => [dpU8(DP.CUE_ERASE, slotNumber('cue_erase', v)), {}],   // build 50
    // Build 45.
    strobe: (v) => {
        const s = typeof v === 'object' && v !== null ? v : {ms: v};
        for (const k of Object.keys(s)) if (!['ms', 'speed', 'level'].includes(k)) throw new Error(`strobe: unknown field '${k}'; one of ms, speed, level`);
        const ms = num('strobe ms', s.ms, 0, 65535);
        const speed = s.speed === undefined || s.speed === 'random' ? 0 : num('strobe speed', s.speed, 1, 100);
        const level = s.level === undefined ? 0 : num('strobe level', s.level, 1, 254);
        return [dpU32(DP.STROBE, ((level << 24) | (speed << 16) | ms) >>> 0), {}];
    },
    dimmer: (v) => {
        const n = num('dimmer', v, 0, 100);
        return [dpU8(DP.DIMMER, n), {light_show_dimmer: n}];
    },
    seed: (v) => {
        const n = v === 'random' ? Math.floor(Math.random() * 0x100000000) : num('seed', v, 0, 0xffffffff);
        return [dpU32(DP.SEED, n), {}];
    },
    position: (v) => {
        const n = num('position', v, 0, SHOW_MAX);
        return [n > T_WIRE_MAX ? dpU32(DP.POSITION, n) : dpU16(DP.POSITION, n), {}];
    },
    color_fade: (v) => {
        const n = num('color_fade', v, 0, 65535);
        return [dpU16(DP.COLOR_FADE, n), {light_show_color_fade: n}];
    },
    style: (v) => {
        const i = enumIndex('style', STYLE, v);
        return [dpU8(DP.STYLE, i), {light_show_style: STYLE[i]}];
    },
};

// A lamp refuses a field that is newer than its build, or a value that is, and
// with it the whole frame. The build it takes; 0 = any.
const FIELDS_45 = ['strobe', 'dimmer', 'seed', 'position', 'color_fade', 'style'];
const fieldBuild = (field, value) => {
    if (field === 'cue_erase') return 50;
    if (field === 'position' && Number(value) > T_WIRE_MAX) return 50;
    if ((field === 'cue_save' || field === 'cue_recall') && Number(value) >= CUE_SLOTS_48) return 50;
    if (field === 'cue_run') return enumIndex('cue_run', CUE_RUN, value) > CUE_RUN.indexOf('loop') ? 45 : 0;
    return FIELDS_45.includes(field) ? 45 : 0;
};

// Refuse what the oldest lamp there does not know. If it knows the field and only
// not this value of it, the error names the value too.
const requireField = (entity, field, value, what) => {
    const build = fieldBuild(field, value);
    if (build) requireBuild(build, entity, build > fieldBuild(field, 0) ? `${what} ${value}` : what);
};

// What an entry of a cue list may name besides effect, speed, colour, level and
// fade: each becomes an entry of its own on the chip, just before them.
const CUE_ENTRY_SETS = ['phase', 'spread', 'duration', 'takeover', 'density', 'color_fade', 'style', 'strobe'];
const CUE_ENTRY_PLAIN = ['effect', 'speed', 'hue', 'saturation', 'level', 'fade'];

// bitmap of 8 or 16 bits -> "0,2", or "none"
const slotsText = (v) => {
    const s = [];
    for (let i = 0; i < CUE_SLOTS; i++) if (Number(v) & (1 << i)) s.push(i);
    return s.length ? s.join(',') : 'none';
};

const hex8 = (n) => (n >>> 0).toString(16).padStart(8, '0');

const crcText = (v) => (v ? hex8(v) : 'none');

// One for each slot, in their order: 4 up to build 48, then 16.
const crcsText = (v) => {
    const b = Buffer.from(v);
    const crcs = [];
    for (let i = 0; i + 4 <= b.length; i += 4) crcs.push(crcText(b.readUInt32BE(i)));
    return crcs.join(',');
};

// Why a lamp refused a frame (MOES_FXE_* in light/moes_fxwire.h). The number that
// goes with it has a second byte from build 50 on, the high one.
const errorText = (v) => {
    const [reason, dp, low, high = 0] = v;
    const detail = low | (high << 8);
    const name = Object.keys(DP).find((k) => DP[k] === dp)?.toLowerCase() ?? `0x${dp.toString(16)}`;
    switch (reason) {
    case 0: return 'none';
    case 1: return 'message cut short';
    case 2: return `unknown setting ${name}`;
    case 3: return `value out of range: ${name}`;
    case 4: return `bad cue entry ${detail}`;
    case 5: return `cue list incomplete from entry ${detail}`;
    case 6: return `slot ${detail} is empty`;
    case 7: return `slot ${detail} could not be written or read`;
    case 8: return 'no timer free';
    default: return `error ${reason}`;
    }
};

// Cue-list entry -> 9 wire bytes:
//   t u16 | effect u8 | speed u8 | hue u16 | sat u8 | level u8 | fade u8 (100 ms)
// Missing fields mean "keep what is set". effect 'stop' releases the output.
const cuePlainBytes = (entry, i, t) => {
    const effect = entry.effect === undefined || entry.effect === 'keep' ? 0xff : effectIndex(entry.effect);
    const speed = entry.speed === undefined ? 0 : num(`cue ${i} speed`, entry.speed, 1, 100);
    const hue = entry.hue === undefined ? 0xffff : hueValue(entry.hue);
    const sat = entry.saturation === undefined ? 0xff : num(`cue ${i} saturation`, entry.saturation, 0, 100);
    const level = entry.level === undefined ? 0xff : num(`cue ${i} level`, entry.level, 0, 254);
    const fadeMs = entry.fade === undefined ? 0 : num(`cue ${i} fade`, entry.fade, 0, 25500);
    const fade = Math.round(fadeMs / 100);
    return [t >> 8, t & 0xff, effect, speed, hue >> 8, hue & 0xff, sat, level, fade];
};

// Build 45:  t u16 | 0xFE | datapoint u8 | value u32 | 0
const cueSetBytes = (field, value, t) => {
    const [dp] = CUE_FIELDS[field](value);
    const v = Buffer.concat([Buffer.alloc(4 - dp.data.length), dp.data]);
    return [t >> 8, t & 0xff, CUE_SET, dp.dp, ...v, 0];
};

// Build 45:  t u16 | 0xFD | first u8 | last u8 | min << 4 | max | number u8 | time u8 (100 ms) | speed u8
// The number tells a draw from the ones before it. Draws of one range count up by
// themselves; a lamp that was drawn is left out of the next draw of that range. The
// number has one byte: after the 256th draw of a range it starts again at 0.
const cueDrawBytes = (draw, i, t, drawn) => {
    for (const k of Object.keys(draw)) {
        if (!['first', 'last', 'min', 'max', 'count', 'ms', 'speed', 'number'].includes(k)) throw new Error(`cue ${i} draw: unknown field '${k}'`);
    }
    const first = num(`cue ${i} draw first`, draw.first, 0, 254);
    const last = num(`cue ${i} draw last`, draw.last, first, 254);
    const min = num(`cue ${i} draw min`, draw.min ?? draw.count, 0, 15);
    const max = num(`cue ${i} draw max`, draw.max ?? draw.count, Math.max(min, 1), Math.min(last - first + 1, 15));
    const time = Math.round(num(`cue ${i} draw ms`, draw.ms, 50, 25500) / 100);
    const speed = draw.speed === undefined || draw.speed === 'random' ? 0 : num(`cue ${i} draw speed`, draw.speed, 1, 100);
    const range = `${first}-${last}`;
    const number = draw.number === undefined ? drawn[range] ?? 0 : num(`cue ${i} draw number`, draw.number, 0, 255);
    drawn[range] = (number + 1) & 0xff;
    return [t >> 8, t & 0xff, CUE_DRAW, first, last, (min << 4) | max, number, time, speed];
};

// Build 50:  t u16 | 0xFC | what u8 | value u32 | 0
//   CLOCK_ZERO: the entries behind this one count their t from here. CLOCK_NEXT:
//   the show goes on with the list in flash slot `value`, which counts from here too.
const cueClockBytes = (what, value, t) => [t >> 8, t & 0xff, CUE_CLOCK, what, 0, 0, 0, value, 0];

// The whole list -> wire entries, the build it takes to play it, and what for.
const cueListWire = (list) => {
    const wire = [];
    const drawn = {};
    let before = 0;    // when the entry before this one comes ...
    let zero = 0;      // ... and when the lamp's clock last started, both from the start of the show
    let needs = 0;
    let what = '';
    const takes = (build, reason) => {
        if (build > needs) [needs, what] = [build, reason];
    };
    const restartClock = (at) => {
        wire.push(cueClockBytes(CLOCK_ZERO, 0, at - zero));
        zero = at;
        takes(50, `light_show_cue_list longer than ${T_WIRE_MAX} ms`);
    };
    list.forEach((entry, i) => {
        if (typeof entry !== 'object' || entry === null) throw new Error(`cue ${i} must be an object`);
        const at = num(`cue ${i} t`, entry.t ?? 0, 0, SHOW_MAX);
        if (at < before) throw new Error(`light_show_cue_list: entry ${i} (t=${at}) is earlier than entry ${i - 1} (t=${before}); entries must be in time order`);
        const fields = Object.keys(entry).filter((k) => k !== 't' && entry[k] !== undefined);
        for (const k of fields) {
            if (k !== 'draw' && k !== 'next_slot' && !CUE_ENTRY_SETS.includes(k) && !CUE_ENTRY_PLAIN.includes(k)) {
                throw new Error(`cue ${i}: unknown field '${k}'; one of t, ${[...CUE_ENTRY_PLAIN, ...CUE_ENTRY_SETS, 'draw', 'next_slot'].join(', ')}`);
            }
        }
        // Too far from the last start of the clock for the two bytes of t: start it
        // again with the entry before. If even that one is too far back there is
        // nothing to start it with, and it goes on in full steps.
        if (at - zero > T_WIRE_MAX && at - before <= T_WIRE_MAX) restartClock(before);
        while (at - zero > T_WIRE_MAX) restartClock(zero + T_WIRE_MAX);
        before = at;
        const t = at - zero;
        const sets = CUE_ENTRY_SETS.filter((k) => fields.includes(k));
        for (const k of sets) wire.push(cueSetBytes(k, entry[k], t));
        if (entry.draw !== undefined) wire.push(cueDrawBytes(entry.draw, i, t, drawn));
        if (sets.length || entry.draw !== undefined) takes(45, 'this light_show_cue_list');
        // An entry with nothing but a time marks the length of a loop.
        if (!fields.length || CUE_ENTRY_PLAIN.some((k) => fields.includes(k))) wire.push(cuePlainBytes(entry, i, t));
        if (entry.next_slot !== undefined) {
            if (i < list.length - 1) throw new Error(`cue ${i} next_slot: only the last entry can go on with another list, this one has ${list.length - 1 - i} behind it`);
            wire.push(cueClockBytes(CLOCK_NEXT, slotNumber(`cue ${i} next_slot`, entry.next_slot), t));
            takes(50, 'light_show_cue_list with next_slot');
        }
    });
    if (wire.length > CUE_MAX) throw new Error(`light_show_cue_list makes ${wire.length} entries on the chip; it holds ${CUE_MAX}`);
    if (wire.length > CUE_MAX_48) takes(50, `light_show_cue_list makes ${wire.length} entries on the chip; more than ${CUE_MAX_48}`);
    if (wire.length > CUE_MAX_44) takes(45, 'this light_show_cue_list');
    return {wire, needs, what};
};

// --- toZigbee ------------------------------------------------------------

const lightShowSetResult = (entity, state) => utils.isGroup(entity) ? {state} : {};

const tzLightShow = {
    key: [
        'light_show', 'light_show_speed', 'light_show_phase', 'light_show_hue', 'light_show_saturation',
        'light_show_index', 'light_show_spread', 'light_show_level', 'light_show_takeover',
        'light_show_density', 'light_show_duration',
        'light_show_cue', 'light_show_cue_list', 'light_show_cue_run',
        'light_show_cue_save', 'light_show_cue_recall', 'light_show_cue_erase',
        'light_show_strobe', 'light_show_dimmer', 'light_show_color_fade', 'light_show_style',
        'light_show_cue_crc', 'light_show_slot_crcs', 'light_show_error',   // to ask for, not to set
    ],
    convertSet: async (entity, key, value, meta) => {
        if (key === 'light_show_cue') {
            if (typeof value !== 'object' || value === null || Array.isArray(value)) {
                throw new Error('light_show_cue must be an object, e.g. {"effect":"burst","level":254,"hue":220,"delay":300}');
            }
            const dpValues = [];
            let state = {};
            for (const [field, raw] of Object.entries(value)) {
                const pack = CUE_FIELDS[field];
                if (!pack) throw new Error(`light_show_cue: unknown field '${field}'; one of ${Object.keys(CUE_FIELDS).join(', ')}`);
                const [dp, st] = pack(raw);
                requireField(entity, field, raw, `light_show_cue with ${field}`);
                dpValues.push(dp);
                state = {...state, ...st};
            }
            if (!dpValues.length) throw new Error('light_show_cue is empty');
            // A lamp refuses the whole message: nothing says which should come first.
            const slots = ['cue_save', 'cue_recall', 'cue_erase'].filter((k) => k in value);
            if (slots.length > 1) throw new Error(`light_show_cue can save, recall or erase, only one of them in a message, got ${slots.join(' and ')}`);
            await send(entity, dpValues);
            return lightShowSetResult(entity, state);
        }

        if (key === 'light_show_cue_list') {
            if (!Array.isArray(value) || value.length === 0 || value.length > CUE_MAX) {
                throw new Error(`light_show_cue_list must be an array of 1-${CUE_MAX} entries`);
            }
            const {wire: entries, needs, what} = cueListWire(value);
            if (needs) requireBuild(needs, entity, what);
            // Frame 0 starts a new list on the chip (start index 0), the rest
            // append. Sent in order; the chip refuses to run a list with a gap.
            // A start of one byte counts to 255: a longer list has two in all its
            // frames (build 50), a shorter one goes out as it always did.
            const long = entries.length > 255;
            for (let start = 0; start < entries.length; start += CUE_PER_FRAME) {
                const chunk = entries.slice(start, start + CUE_PER_FRAME);
                const raw = Buffer.from([...(long ? [start >> 8, start & 0xff] : [start]), ...chunk.flat()]);
                await send(entity, [dpRaw(long ? DP.CUE_LOAD16 : DP.CUE_LOAD, raw)]);
            }
            return lightShowSetResult(entity, {
                light_show_cue_count: entries.length,
                light_show_cue_run: 'stop',
                ...(oldestBuild(entity) >= 45 ? {light_show_cue_crc: hex8(crc32(Buffer.from(entries.flat())))} : {}),
            });
        }

        if (key === 'light_show_cue_run') {
            const [dp, state] = CUE_FIELDS.cue_run(value);
            requireField(entity, 'cue_run', value, key);
            await send(entity, [dp]);
            return lightShowSetResult(entity, state);
        }

        if (key === 'light_show') {
            const [dp, state] = CUE_FIELDS.effect(value);
            await send(entity, [dp]);
            return lightShowSetResult(entity, state);
        }

        if (key === 'light_show_index') {
            // Per fixture, persisted on the chip. Sending it to a GROUP would
            // give every member the same index - refuse rather than let it.
            if (utils.isGroup(entity)) throw new Error('light_show_index is per fixture; publish it to a device topic, never a group');
            const n = value === 'none' ? INDEX_NONE : num('light_show_index', value, 0, INDEX_NONE);
            await send(entity, [dpU8(DP.INDEX, n)]);
            return lightShowSetResult(entity, {light_show_index: n});
        }

        const simple = {
            light_show_speed: 'speed', light_show_phase: 'phase', light_show_hue: 'hue',
            light_show_saturation: 'saturation', light_show_spread: 'spread', light_show_level: 'level',
            light_show_takeover: 'takeover', light_show_density: 'density', light_show_duration: 'duration',
            light_show_cue_save: 'cue_save', light_show_cue_recall: 'cue_recall', light_show_cue_erase: 'cue_erase',
            light_show_strobe: 'strobe', light_show_dimmer: 'dimmer',
            light_show_color_fade: 'color_fade', light_show_style: 'style',
        };
        const field = simple[key];
        if (field) {
            const [dp, state] = CUE_FIELDS[field](value);
            requireField(entity, field, value, key);
            await send(entity, [dp]);
            return lightShowSetResult(entity, state);
        }
    },
    convertGet: async (entity, key, meta) => {
        // One query answers with every datapoint (build 36); the fromZigbee
        // converter below publishes them all.
        await entity.command('manuSpecificTuya', 'dataQuery', {}, {disableDefaultResponse: true});
    },
};

// --- fromZigbee ----------------------------------------------------------
//
// tuya.fz.datapoints decodes dataReport/dataResponse frames through this table.
// The firmware reports after a unicast write, on a dataQuery, and when it
// changes state on its own (a duration ran out, a cue list finished) - but
// never in answer to a group frame.
const asIs = {from: (v) => v};
const tuyaDatapoints = [
    [DP.EFFECT, 'light_show', {from: (v) => EFFECTS[v] ?? v}],
    [DP.SPEED, 'light_show_speed', asIs],
    [DP.PHASE, 'light_show_phase', asIs],
    [DP.HUE, 'light_show_hue', asIs],
    [DP.SATURATION, 'light_show_saturation', asIs],
    [DP.INDEX, 'light_show_index', asIs],
    [DP.SPREAD, 'light_show_spread', asIs],
    [DP.LEVEL, 'light_show_level', asIs],
    [DP.TAKEOVER, 'light_show_takeover', {from: (v) => TAKEOVER[v] ?? v}],
    [DP.DURATION, 'light_show_duration', asIs],
    [DP.DENSITY, 'light_show_density', asIs],
    [DP.CUE_RUN, 'light_show_cue_run', {from: (v) => CUE_RUN[v] ?? v}],
    [DP.CUE_COUNT, 'light_show_cue_count', asIs],
    [DP.CUE_SLOTS, 'light_show_cue_slots', {from: (v) => slotsText(v)}],
    // build 45, in a report of their own
    [DP.DIMMER, 'light_show_dimmer', asIs],
    [DP.COLOR_FADE, 'light_show_color_fade', asIs],
    [DP.STYLE, 'light_show_style', {from: (v) => STYLE[v] ?? v}],
    [DP.CUE_CRC, 'light_show_cue_crc', {from: (v) => crcText(v)}],
    [DP.SLOT_CRCS, 'light_show_slot_crcs', {from: (v) => crcsText(v)}],
    [DP.ERROR, 'light_show_error', {from: (v) => errorText(v)}],
];

// --- health (build 45) ----------------------------------------------------
//
// Plain ZCL attributes on the same cluster (light/moes_health.h). They are not
// exposed: ask with {"health":""} on the lamp's /get topic, read `health` in its
// state. `at` says when it was asked, for the state is kept.
const RESTART = {0x00: 'power', 0xe0: 'no reason given', 0xe1: 'update', 0xe2: 'wiped with the switch', 0xe3: 'told to leave', 0xe4: 'stuck', 0xe5: 'hub did not answer'};
const restartText = (v) => RESTART[v] ?? `exception ${hex8(v - 1).slice(6)}`;
const HEALTH = {
    4: ['last_restart', restartText],
    5: ['uptime', (v) => v],
    6: ['restarts', (v) => v],
    7: ['faults', (v) => v],
    8: ['last_fault', (v) => (v ? restartText(v) : 'none')],
    9: ['last_wipe', (v) => ['none', 'with the switch', 'told to leave', 'foreign settings'][v] ?? v],
    10: ['rejoins', (v) => v],
    11: ['undelivered', (v) => v],
    12: ['channel_busy', (v) => v],
    13: ['timers_free', (v) => v],
    14: ['timers_free_least', (v) => v],
    15: ['program_checksum', hex8],
    16: ['program', (v) => ['not checked yet', 'intact', 'damaged'][v] ?? v],
    17: ['crystal_trim', (v) => ['default', 'stored', 'stored, but odd'][v] ?? v],
    18: ['refused_as_old', (v) => v],
    19: ['route_searches', (v) => v],
    20: ['not_acknowledged', (v) => v],
    21: ['out_of_buffers', (v) => v],
    22: ['hub_silent', (v) => v],
    23: ['hub_unanswered', (v) => v],
    24: ['hub_way', (v) => (v === 0 ? 'straight' : v === 0xfffe ? 'none known' : `over 0x${v.toString(16).padStart(4, '0')}`)],
    25: ['hub_back_by_itself', (v) => v],
    26: ['hub_back_another_way', (v) => v],
    27: ['hub_back_after_new_start', (v) => v],
    28: ['hub_ways_left', (v) => v],
    29: ['hub_restarts', (v) => v],
};

const tzHealth = {
    key: ['health'],
    convertGet: async (entity, key, meta) => {
        requireBuild(45, entity, 'health');
        // In parts, so that each answer fits one frame.
        await entity.read('manuSpecificTuya', [4, 5, 6, 7, 8, 9, 10, 11]);
        await entity.read('manuSpecificTuya', [12, 13, 14, 15, 16, 17, 18, 19, 20, 21]);
        if (oldestBuild(entity) >= 47) await entity.read('manuSpecificTuya', [22, 23, 24, 25, 26, 27, 28, 29]);
    },
};

const fzHealth = {
    cluster: 'manuSpecificTuya',
    type: ['attributeReport', 'readResponse'],
    convert: (model, msg, publish, options, meta) => {
        const part = {};
        for (const [id, value] of Object.entries(msg.data)) {
            const [name, from] = HEALTH[id] ?? [];
            if (name && value !== undefined && value !== null) part[name] = from(value);
        }
        const state = {};
        if (msg.data[ATTR_CURVE] !== undefined) state.brightness_curve = CURVES[msg.data[ATTR_CURVE]];
        if (Object.keys(part).length) {
            state.health = {...globalStore.getValue(msg.endpoint, 'health', {}), ...part, at: new Date().toISOString()};
            globalStore.putValue(msg.endpoint, 'health', state.health);
        }
        return Object.keys(state).length ? state : undefined;
    },
};

// --- brightness curve (build 48) --------------------------------------------
//
// How much light a brightness stands for, kept in the lamp. Written to a group it
// reaches the whole room at once; ask each lamp afterwards, for its answer to a
// group write is not looked at. A wiped lamp is back on "stock".
const CURVES = ['stock', 'even'];
const ATTR_CURVE = 0x20;

const tzCurve = {
    key: ['brightness_curve'],
    convertSet: async (entity, key, value, meta) => {
        requireBuild(48, entity, key);
        const curve = CURVES.indexOf(value);
        if (curve < 0) throw new Error(`${key} must be one of ${CURVES.join(', ')}, got '${value}'`);
        await entity.write('manuSpecificTuya', {[ATTR_CURVE]: {value: curve, type: 0x20}});
        return {state: {brightness_curve: value}};
    },
    convertGet: async (entity, key, meta) => {
        requireBuild(48, entity, key);
        await entity.read('manuSpecificTuya', [ATTR_CURVE]);
    },
};

// --- definition ----------------------------------------------------------

/*
 * The fingerprint matches on modelID + manufacturerName, which every fixture
 * in this fleet shares - there is no way to fingerprint one physical device.
 * A fleet mid-migration still has stock lights, and stock ignores these
 * datapoint ids, so a flat exposes list would hand every stock light controls
 * that silently do nothing.
 *
 * Discriminate at expose time instead. Measured across the live fleet:
 *
 *     stock      softwareBuildID null,          applicationVersion 101
 *     converted  softwareBuildID "v1.18s3.3",   applicationVersion 19
 *
 * so the presence of our version string is a clean separator. It is matched by
 * SHAPE, not by build number - z2m only refreshes softwareBuildID on interview,
 * so the stored value lags the running build (it read v1.18s3.3 while the
 * device was running build 20) and pinning an exact build would break on every
 * OTA. A device that has never been interviewed since conversion simply keeps
 * the plain light until its next interview, which is a safe way to be wrong.
 */
const CUSTOM_BUILD_ID = /^v\d+\.\d+s\d+\.\d+$/;
const MOES_MODEL_ID = 'TS0505B';
const MOES_MANUFACTURER = '_TZ3210_b8jdosxo';

const hasCustomFirmware = (device) => {
    // The dummy device carries no attributes and creates no real entity; show
    // the controls there so the definition still documents itself.
    if (utils.isDummyDevice(device)) return true;
    return CUSTOM_BUILD_ID.test(device?.softwareBuildID ?? '');
};

// "v1.45s3.3" -> 45. Refreshed by an interview, which z2m does after every update.
const buildNumber = (device) => utils.isDummyDevice(device) ? 99 : Number(/^v\d+\.(\d+)s/.exec(device?.softwareBuildID ?? '')?.[1] ?? 0);

const isCustomMoesDevice = (device) => device?.modelID === MOES_MODEL_ID &&
    device?.manufacturerName === MOES_MANUFACTURER && hasCustomFirmware(device);

const isCustomMoesEntity = (entity) => {
    const endpoints = utils.isGroup(entity) ? entity.members : [entity];
    return endpoints.some((endpoint) => isCustomMoesDevice(endpoint?.getDevice?.()));
};

// The oldest build among the lamps of this kind that a message would reach.
const oldestBuild = (entity) => {
    const devices = (utils.isGroup(entity) ? entity.members : [entity]).map((endpoint) => endpoint?.getDevice?.())
        .filter((d) => d?.modelID === MOES_MODEL_ID && d?.manufacturerName === MOES_MANUFACTURER);
    return devices.length ? Math.min(...devices.map(buildNumber)) : 0;
};

const requireBuild = (needed, entity, what) => {
    const build = oldestBuild(entity);
    if (build < needed) {
        throw new Error(`${what} needs firmware build ${needed}${utils.isGroup(entity) ? ' on every lamp of the group' : ''}; ${build ? `found build ${build}` : 'no lamp with it here'}`);
    }
};

/*
 * Build 43 note. Until 2026-09-17 this converter wrapped the standard on/off,
 * brightness, brightness_step and brightness_move converters with a floor of 13
 * and a one-second cap on rising transitions from a dim or off origin. That was
 * a guard against the bottom of the dimming range while the fade-to-off fault
 * was open. The bench photometry that closed it (bench_photometry/ in the
 * companion repo) showed levels 1-16 steady to 0.05%, and build 43 fades to
 * black instead of plateauing at the 1% floor, so the guards are gone: a
 * brightness of 1 is sent as 1, and a transition is honoured as given.
 */

/*
 * Build 44 note. From 2026-09-17 to the end of the build-44 rollout this converter
 * carried a temporary guard (wrapSafeRise) that shortened a rising transition from
 * an off origin, because builds 40-43 switched themselves off when a fade-up from an
 * off fixture passed through level 1. Build 44 fixed that in the firmware, so the
 * guard is gone: every brightness and transition is sent exactly as asked.
 */

const builtinBrightnessConverter = (builtin.toZigbee ?? []).find((converter) => converter.key?.includes('brightness'));
if (!builtinBrightnessConverter) {
    throw new Error('moes_ts0505b_light_show: built-in TS0505B_1 brightness converter not found - z2m changed, review before using');
}

const tzMoesBrightness = {
    ...builtinBrightnessConverter,
    convertSet: async (entity, key, value, meta) => isCustomMoesEntity(entity) ?
        await tz.light_onoff_brightness.convertSet(entity, key, value, meta) :
        await builtinBrightnessConverter.convertSet(entity, key, value, meta),
};

// exposes.composite has withFeature() only; add the whole list in one go.
exposes.Composite.prototype.withFeatures = function (features) {
    for (const f of features) this.withFeature(f);
    return this;
};

const cueFeatures = (build) => [
    exposes.enum('effect', ea.SET, EFFECTS).withDescription('Effect to (re)start; "stop" releases the output and aborts a cue list.'),
    exposes.numeric('speed', ea.SET).withValueMin(1).withValueMax(100),
    exposes.numeric('phase', ea.SET).withValueMin(0).withValueMax(359).withUnit('°'),
    exposes.numeric('spread', ea.SET).withValueMin(0).withValueMax(359).withUnit('°'),
    exposes.numeric('hue', ea.SET).withValueMin(0).withValueMax(360).withUnit('°').withDescription('0-359; 360 = follow the fixture'),
    exposes.numeric('saturation', ea.SET).withValueMin(0).withValueMax(100).withUnit('%'),
    exposes.numeric('level', ea.SET).withValueMin(0).withValueMax(255).withDescription('0-254; 255 = follow the fixture'),
    exposes.numeric('fade', ea.SET).withValueMin(0).withValueMax(65535).withUnit('ms').withDescription('Ramp the level in this same cue over this long.'),
    exposes.numeric('delay', ea.SET).withValueMin(0).withValueMax(65535).withUnit('ms').withDescription('Apply this whole cue this long after receipt. Every member of a group lands it together.'),
    exposes.numeric('duration', ea.SET).withValueMin(0).withValueMax(65535).withUnit('ms'),
    exposes.enum('takeover', ea.SET, TAKEOVER),
    exposes.numeric('density', ea.SET).withValueMin(0).withValueMax(100).withUnit('%'),
    exposes.enum('cue_run', ea.SET, cueRunValues(build)),
    exposes.numeric('cue_save', ea.SET).withValueMin(0).withValueMax(lastSlot(build)).withDescription(`Store the chip's complete cue list in flash slot 0-${lastSlot(build)}.`),
    exposes.numeric('cue_recall', ea.SET).withValueMin(0).withValueMax(lastSlot(build)).withDescription(`Load flash slot 0-${lastSlot(build)} into the cue list; with cue_run in the same frame, recall and start a stored show together.`),
    ...(build < 50 ? [] : [
        exposes.numeric('cue_erase', ea.SET).withValueMin(0).withValueMax(lastSlot(build)).withDescription('Empty this flash slot. Not together with cue_save or cue_recall.'),
    ]),
    ...(build < 45 ? [] : [
        exposes.numeric('position', ea.SET).withValueMin(0).withValueMax(lastMoment(build)).withUnit('ms').withDescription('With cue_run: start this far into the list.'),
        exposes.numeric('seed', ea.SET).withValueMin(0).withValueMax(0xffffffff).withDescription('With cue_run: what the draws of the list are made from. The same for every lamp, a new one for every run.'),
        exposes.numeric('dimmer', ea.SET).withValueMin(0).withValueMax(100).withUnit('%'),
        exposes.numeric('color_fade', ea.SET).withValueMin(0).withValueMax(65535).withUnit('ms'),
        exposes.enum('style', ea.SET, STYLE),
    ]),
];

const cueRunValues = (build) => (build < 45 ? CUE_RUN.slice(0, 3) : CUE_RUN);

const strobeFeatures = (e) => e
    .withFeature(exposes.numeric('ms', ea.SET).withValueMin(0).withValueMax(65535).withUnit('ms').withDescription('For so long; 0 ends a running one.'))
    .withFeature(exposes.numeric('speed', ea.SET).withValueMin(1).withValueMax(100).withDescription('Omit to let every lamp pick its own.'))
    .withFeature(exposes.numeric('level', ea.SET).withValueMin(1).withValueMax(254).withDescription('Omit for the last one (254 at first).'));

const cueListEntry = (build) => {
    const e = exposes.composite('cue', 'cue', ea.SET)
    .withFeature(exposes.numeric('t', ea.SET).withValueMin(0).withValueMax(lastMoment(build)).withUnit('ms').withDescription('Time from the start of the sequence. Entries must be in time order; in loop mode the last entry\'s t is the loop length.'))
    .withFeature(exposes.enum('effect', ea.SET, EFFECTS).withDescription('Omit to keep the running effect; "stop" releases the output but the sequence carries on.'))
    .withFeature(exposes.numeric('speed', ea.SET).withValueMin(1).withValueMax(100))
    .withFeature(exposes.numeric('hue', ea.SET).withValueMin(0).withValueMax(360).withUnit('°'))
    .withFeature(exposes.numeric('saturation', ea.SET).withValueMin(0).withValueMax(100).withUnit('%'))
    .withFeature(exposes.numeric('level', ea.SET).withValueMin(0).withValueMax(254))
    .withFeature(exposes.numeric('fade', ea.SET).withValueMin(0).withValueMax(25500).withUnit('ms').withDescription('Ramp the level over this long (100 ms steps).'));
    if (build >= 45) {
        e.withFeature(exposes.numeric('phase', ea.SET).withValueMin(0).withValueMax(359).withUnit('°'))
        .withFeature(exposes.numeric('spread', ea.SET).withValueMin(0).withValueMax(359).withUnit('°'))
        .withFeature(exposes.numeric('duration', ea.SET).withValueMin(0).withValueMax(65535).withUnit('ms'))
        .withFeature(exposes.enum('takeover', ea.SET, TAKEOVER))
        .withFeature(exposes.numeric('density', ea.SET).withValueMin(0).withValueMax(100).withUnit('%'))
        .withFeature(exposes.numeric('color_fade', ea.SET).withValueMin(0).withValueMax(65535).withUnit('ms'))
        .withFeature(exposes.enum('style', ea.SET, STYLE));
    }
    if (build >= 50) {
        e.withFeature(exposes.numeric('next_slot', ea.SET).withValueMin(0).withValueMax(lastSlot(build))
            .withDescription('Last entry only: the show goes on with the list in this flash slot.'));
    }
    return e;
};

const definition = {...builtin};

// We are the specific model now, not the generic multi-white-label one.
delete definition.zigbeeModel;
delete definition.whiteLabel;

Object.assign(definition, {
    fingerprint: [{modelID: 'TS0505B', manufacturerName: '_TZ3210_b8jdosxo'}],
    model: 'ZB-TDD6-RCW-4',
    vendor: 'Moes',
    description: 'RGB+CCT 6W Smart Downlight',
    ota: true,

    // `extend` is deliberately left untouched. z2m's processExtensions MERGES
    // a definition's own toZigbee/fromZigbee/exposes with those contributed by
    // extend, so the light's on/off, brightness and colour behaviour is
    // inherited intact. An earlier draft assigned `exposes` from
    // `builtin.exposes` - which is undefined on a modern extend-based
    // definition - and would have replaced every light control with just these.
    toZigbee: [tzMoesBrightness, ...(builtin.toZigbee ?? []).filter((converter) => converter !== builtinBrightnessConverter), tzLightShow, tzHealth, tzCurve],
    fromZigbee: [...(builtin.fromZigbee ?? []), tuya.fz.datapoints, fzHealth],
    // turnsOffAtBrightness1: Zigbee's Level Control rule says a with-on/off move whose
    // target is the minimum (level 1) switches the light OFF, and this firmware follows it.
    // zigbee2mqtt replays the REMEMBERED brightness on a plain turn-on whenever a transition
    // applies (every fixture here has the 1 s default), so a room parked at level 1 by a
    // remote hold would never come back on from its wall switch. With this flag the library
    // sends 2 instead of 1 in both the explicit and the remembered path (2026-09-19).
    meta: {...(builtin.meta ?? {}), tuyaDatapoints, turnsOffAtBrightness1: true},

    // A function rather than an array, so the controls appear only on fixtures
    // actually running the custom firmware. z2m composes this with the exposes
    // contributed by `extend`, so the light itself is unaffected either way.
    exposes: (device, options) => !hasCustomFirmware(device) ? [] : [
        ...(buildNumber(device) < 48 ? [] : [
            exposes.enum('brightness_curve', ea.ALL, CURVES).withCategory('config')
                .withDescription('How much light a brightness stands for. "stock": as the original lamps, where a quarter of the slider already gives ' +
                    'three quarters of the light. "even": equal steps look equal, from a night light of about 1 % to full, and a white keeps its tint when it ' +
                    'is dimmed. Set all lamps of a room alike.'),
        ]),
        exposes.enum('light_show', ea.ALL, EFFECTS)
            .withDescription(
                'On-device light show (custom firmware only; does nothing on stock). ' +
                'Renders on the chip, so it is not limited by the coordinator\'s command rate. ' +
                'Select "stop" to hand the output back to normal on/off/brightness/colour control. ' +
                '"burst" is deliberately mostly-dark: short chaotic strobe bursts with darkness between; ' +
                '"explode" blooms gold into full white and then holds it; "solid" holds the show colour at the show level. ' +
                'Re-sending a running effect restarts it from its first frame. ' +
                'From build 36 the value is a real device report after unicast writes and on /get; after a group write it is what was asked for.'),
        exposes.numeric('light_show_speed', ea.ALL).withValueMin(1).withValueMax(100)
            .withDescription('Light show speed, 1-100 (firmware default 50). Applies live to a running show without restarting it.'),
        exposes.numeric('light_show_hue', ea.ALL).withValueMin(0).withValueMax(360).withUnit('°')
            .withDescription(
                'Show colour for the colour-following effects (pulse, twinkle, strobe, wave, burst, solid), in degrees; ' +
                '360 = follow the fixture\'s own colour (the default). Since build 36 this is SHOW state: it never recolours an idle fixture, ' +
                'it can be staged while the fixture is dark, it applies live to a running show, and "stop" returns the fixture to its own colour. ' +
                'Own-colour effects (rainbow, candle, fire, lightning, chase, color_step, snow, explode) ignore it.'),
        exposes.numeric('light_show_saturation', ea.ALL).withValueMin(0).withValueMax(100).withUnit('%')
            .withDescription('Show saturation for the colour-following effects, 0-100% (default 100). Show state, like light_show_hue.'),
        exposes.numeric('light_show_level', ea.ALL).withValueMin(0).withValueMax(255)
            .withDescription(
                'Show brightness 0-254, independent of the fixture\'s own level; 255 = follow the fixture (default). ' +
                'With an explicit level an effect renders at full from an OFF fixture, no flare needed, and 0 is a blackout the effect survives. ' +
                'An explicit level also scales the own-colour effects (fire, explode, ...), which otherwise render at full.'),
        exposes.numeric('light_show_phase', ea.ALL).withValueMin(0).withValueMax(359).withUnit('°')
            .withDescription(
                'This fixture\'s own timeline offset into the effect\'s period (works from build 36: 180° on a 4 s pulse is 2 s). ' +
                'Applies to the periodic effects (pulse, strobe, rainbow, wave, chase, color_step); the random ones scatter on their own.'),
        exposes.numeric('light_show_index', ea.ALL).withValueMin(0).withValueMax(255)
            .withDescription(
                'Fixture index 0-254 in spatial order, 255 = none. PERSISTED on the chip: set it once per fixture at commissioning, ' +
                'on the device topic only (never a group). Effective phase = phase + index x spread.'),
        exposes.numeric('light_show_spread', ea.ALL).withValueMin(0).withValueMax(359).withUnit('°')
            .withDescription(
                'Degrees of extra phase per index step. With 19 fixtures indexed 0-18, spread 19 lays a full wheel across the house, ' +
                'so ONE group broadcast of pulse/strobe/chase/rainbow runs in order from fixture 0. 0 (default) = index has no effect.'),
        exposes.enum('light_show_takeover', ea.ALL, TAKEOVER)
            .withDescription(
                '"release" (default): any on/off, level, colour or scene command stops a running show, as before. ' +
                '"hold": the show keeps the output; level/colour commands update the fixture\'s own state underneath it ' +
                '(seen live where the show follows the fixture), OFF blacks the show out and ON brings it back.'),
        exposes.numeric('light_show_duration', ea.ALL).withValueMin(0).withValueMax(65535).withUnit('ms')
            .withDescription('An effect stops itself after this long (0 = runs until stopped). Persists until changed.'),
        exposes.numeric('light_show_density', ea.ALL).withValueMin(0).withValueMax(100).withUnit('%')
            .withDescription(
                'burst only: percent of one-second slots that contain sparks, independent of speed; speed then sets the flash rate inside a burst. ' +
                '0 (default) = the build-25 behaviour, where speed picks the density (3-35%) and sparks flash flat out.'),
        exposes.composite('light_show_cue', 'light_show_cue', ea.SET)
            .withDescription(
                'ONE Zigbee frame carrying any combination of the controls above plus an optional delay, applied atomically ' +
                '(parameters first, then the effect, then cue_run). {"effect":"burst","hue":220,"level":254} lights sparks on a dark room in one frame; ' +
                'add "delay":400 and every member of the group starts them 400 ms after receipt, together. A new cue replaces a pending delayed one.')
            .withFeatures(cueFeatures(buildNumber(device))),
        exposes.list('light_show_cue_list', ea.SET, cueListEntry(buildNumber(device)))
            .withDescription(
                `Upload a sequence of up to ${cueMax(buildNumber(device))} timed entries to the chip (7 per frame, so 32 entries cost 5 frames - do it before the show). ` +
                'Then light_show_cue_run "run" plays the whole thing at 50 fps locally: one frame for the show. ' +
                'Omitted fields keep their value; effect "stop" releases the output while the sequence continues. ' +
                'Held in RAM until light_show_cue_save stores it in a flash slot (build 43): stored shows survive power cuts, slot 0 comes back by itself at power-up, ' +
                'and light_show_cue_recall brings any slot back without an upload.'),
        exposes.enum('light_show_cue_run', ea.ALL, cueRunValues(buildNumber(device)))
            .withDescription('"run" plays the uploaded list once, "loop" repeats it (the last entry\'s t is the loop length), "stop" aborts it and stops the effect.' +
                (buildNumber(device) < 45 ? '' : ' "join" and "join_loop" do the same on a lamp that is not running its list, and nothing on one that is.')),
        exposes.numeric('light_show_cue_count', ea.STATE)
            .withDescription('Entries the chip holds (device report).'),
        exposes.numeric('light_show_cue_save', ea.SET).withValueMin(0).withValueMax(lastSlot(buildNumber(device)))
            .withDescription(`Build 43. Store the uploaded, complete cue list in flash slot 0-${lastSlot(buildNumber(device))} on the chip. Survives power cuts; slot 0 is reloaded at power-up.`),
        exposes.numeric('light_show_cue_recall', ea.SET).withValueMin(0).withValueMax(lastSlot(buildNumber(device)))
            .withDescription(`Build 43. Load a stored show from flash slot 0-${lastSlot(buildNumber(device))} into the cue list, replacing it. In a light_show_cue frame with cue_run, one broadcast recalls and starts a stored show on a whole group.`),
        exposes.text('light_show_cue_slots', ea.STATE)
            .withDescription('Flash slots holding a stored show (device report), e.g. "0,2".'),
        ...(buildNumber(device) < 45 ? [] : [
            strobeFeatures(exposes.composite('light_show_strobe', 'light_show_strobe', ea.SET))
                .withDescription('White flicker over whatever the show draws; the show runs on underneath.'),
            exposes.numeric('light_show_dimmer', ea.ALL).withValueMin(0).withValueMax(100).withUnit('%')
                .withDescription('Scales everything a show draws. Back to 100 when the show ends.'),
            exposes.numeric('light_show_color_fade', ea.ALL).withValueMin(0).withValueMax(65535).withUnit('ms')
                .withDescription('Every change of the show colour takes this long. Back to 0 when the show ends.'),
            exposes.enum('light_show_style', ea.ALL, STYLE)
                .withDescription('"keep_color": chase, color_step, snow and wave stay on the show colour. "bright": show colours use the white LEDs too. Back to "normal" when the show ends.'),
            exposes.text('light_show_cue_crc', ea.STATE_GET).withCategory('diagnostic')
                .withDescription('CRC-32 of the loaded cue list, "none" without a complete one (device report).'),
            exposes.text('light_show_slot_crcs', ea.STATE_GET).withCategory('diagnostic')
                .withDescription(buildNumber(device) < 50 ? 'The same for the four stored shows.' : 'The same for the stored shows, in the order of their slots.'),
            exposes.text('light_show_error', ea.STATE_GET).withCategory('diagnostic')
                .withDescription('Why the lamp refused the last message, "none" if it did not. A lamp never answers a group: ask it with /get.'),
        ]),
    ],
});

module.exports = definition;
