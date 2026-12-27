/********************************************************************************************************
 * @file    moes_dim.h
 *
 * @brief   Pure dimming/output arithmetic, deliberately free of SDK, ZCL and
 *          hardware dependencies so the same code the firmware runs can be
 *          executed and checked on the host (tools/level_curve_hosttest).
 *
 *          Build 38. The render chain used to quantize three separate times -
 *          the colour-temperature split, the brightness curve and the PWM
 *          duty were all u8 or integer-percent - which left 78 distinct PWM
 *          values out of the ~12000 the hardware can produce, and collapsed
 *          ZCL levels 3,4,5,6 onto a single output. Everything here works in
 *          the wide 8.8 domain so the quantization happens once, at the
 *          hardware compare register.
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* The wide output domain: an 0..255 output level carried in 8.8 fixed point,
 * so 0..65280. Deliberately NOT 65535: full scale must stay an exact whole
 * number of u8 units so the u8 wrappers round-trip. */
#define MOES_DIM_MAX256         (255u * 256u)

/* Stock's brightness curve, as percentages of full duty.
 *
 * These are the factory config block's brightmin/brightmax at 0xF8000. The
 * shape is LINEAR and must stay linear: see the long comment in
 * tuyaLightCtrl.c for the hardware measurements behind that, and section 3 of
 * AI_BUILD38_FADE_BRIEF.md for why changing it would break every stored scene
 * and the match against the remaining stock fixtures. Only the precision of
 * the arithmetic changed in build 38, never the shape. */
#define MOES_BRIGHT_MIN_PCT     1
#define MOES_BRIGHT_MAX_PCT     100

/*
 * The brightness curve in the wide domain.
 *
 * This is the exact real-valued function the old integer-percent code
 * approximated: out = 2.55 + 0.99*v for a lit channel, zero for zero. The old
 * code rounded through whole percents and so produced only 101 distinct
 * outputs for 256 inputs; this differs from it by at most 3/255 of full scale
 * and is monotone non-decreasing over the whole domain.
 *
 * Zero must stay zero: brightmin is a dimming floor for a LIT channel, not an
 * output floor, and the Off path drives this same function.
 */
unsigned int moes_dimCurve256(unsigned int v256);

/* Active-level inversion, in the wide domain so it does not re-quantize. */
unsigned int moes_dimInvert256(unsigned int v256, unsigned char activeLow);

/* Build 42: extinction tail. Identity for level256 >= 256; below one whole ZCL
 * level, scales a curved channel value by level256/256 so the level-1 rendering
 * ramps to exactly zero. See moes_dim.c. */
unsigned int moes_dimTail256(unsigned int curve256, unsigned int level256);

/* Build 45: how hard a single lit LED is driven at a level, curve and tail
 * together. 0 for 0. */
unsigned int moes_dimBright256(unsigned int level256);

/*
 * Fades that look even (build 45).
 *
 * Perceived brightness goes roughly as the cube root of light, so a fade looks
 * even when it moves evenly through the cube root of the level. moes_dimSee256()
 * gives the place of a level (8.8) on that scale, 0..10309, and
 * moes_dimUnsee256() the level at a place. A level that goes there and back
 * returns as itself or a hair below, never above.
 */
unsigned int moes_dimSee256(unsigned int level256);
unsigned int moes_dimUnsee256(unsigned int place);

/*
 * The even brightness scale (build 48, see moes_dim.c), for lamps set to it.
 *
 * moes_dimEven256() is the light a level (8.8) stands for: 0..MOES_DIM_MAX256,
 * which is what the lamp gives at full. moes_dimEvenPlace256() is its place on
 * the scale on which a fade looks even, 0..65408, moes_dimEvenLevel256() the
 * level at a place. The coloured LEDs give light in
 * proportion to their drive. The white ones do not: moes_dimWhiteLight256() is
 * the light they give at a drive, cool and warm added up, 0..2 x MOES_DIM_MAX256,
 * and moes_dimWhiteDrive256() the drive for a light. moes_dimStock256() is the
 * level of the stock curve that drives a LED this hard.
 */
#define MOES_DIM_LIGHT_MAX256   69980u      /* both white LEDs flat out: 7 % more than one */
unsigned int moes_dimEven256(unsigned int level256);
unsigned int moes_dimEvenPlace256(unsigned int level256);
unsigned int moes_dimEvenLevel256(unsigned int place);
unsigned int moes_dimWhiteLight256(unsigned int drive256);
unsigned int moes_dimWhiteDrive256(unsigned int light256);
unsigned int moes_dimStock256(unsigned int drive256);

/* Wide duty -> PWM compare ticks. The single remaining quantizer. */
unsigned int moes_dimCmpTick(unsigned int v256, unsigned int pwmMaxTick);

/*
 * Colour temperature -> cool/warm channel split, in the wide domain.
 *
 * Linear interpolation between the physical mired endpoints, exactly as the
 * u8 version did, but carrying the 8.8 level so a dim fade does not collapse
 * both channels onto single digits.
 */
void moes_dimSplitCW256(unsigned short mireds, unsigned short minMireds, unsigned short maxMireds,
                        unsigned short level256, unsigned short *C256, unsigned short *W256);

#ifdef __cplusplus
}
#endif
