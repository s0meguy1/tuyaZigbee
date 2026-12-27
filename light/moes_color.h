/********************************************************************************************************
 * @file    moes_color.h
 *
 * @brief   Pure colour-space maths, deliberately free of SDK, ZCL and hardware
 *          dependencies so the same code the firmware runs can be executed and
 *          checked on the host (tools/color_hosttest).
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* These mirror ZCL_COLOR_ATTR_HUE_MAX / ZCL_COLOR_ATTR_SATURATION_MAX. This
 * file must not include the ZCL headers - keeping it standalone is what makes
 * it host-testable - so tuyaLightCtrl.c asserts at compile time that the two
 * definitions still agree. */
#define MOES_COLOR_HUE_MAX      0xFE
#define MOES_COLOR_SAT_MAX      0xFE

/* The same two scales in 8.8 (build 45): once round the hue circle, where 254
 * is the same colour as 0 again, and full saturation. */
#define MOES_COLOR_TURN256      (254u * 256u)
#define MOES_COLOR_FULL256      (254u * 256u)

/* 8.8 -> the ZCL byte, rounded. */
static inline unsigned char moes_colorByte(unsigned int value256)
{
	return (unsigned char)((value256 + 128u) >> 8);
}

/*
 * Hue, saturation and level in 8.8 (level 0..65280) -> red, green, blue in 8.8.
 * The strongest of the three is exactly `level256`; at full saturation the
 * weakest is exactly 0. Hue wraps, saturation clamps.
 */
void moes_hsvToRgb256(unsigned int hue256, unsigned int sat256, unsigned int level256,
                      unsigned short rgb256[3]);

/*
 * How hard the five LEDs run for a colour at full brightness (build 45): red,
 * green, blue, cool white, warm white, each 0..65280.
 *
 * As bright as this lamp can make that colour. Whatever white there is in it
 * comes from the white LEDs, which give over five times the light of the coloured
 * ones at the same setting, and the mix is then turned up until one LED kind is
 * full. A pure red, green or blue has no white in it, so nothing to gain; the
 * paler a colour, the brighter it gets.
 */
#define MOES_COLOR_LEDS         5
void moes_colourShares(unsigned int hue256, unsigned int sat256, unsigned short share[MOES_COLOR_LEDS]);

/* The white LEDs' light as a hue and a saturation, with warm256 of 65280 parts
 * of the power on the warm ones. moes_colourShares() turns it back into that. */
void moes_whiteToHueSat256(unsigned int warm256, unsigned short *hue256, unsigned short *sat256);

/*
 * Human units -> ZCL units, for the light-show colour datapoints (build 27).
 *
 * Shows are authored in degrees and percent, ZCL stores hue and saturation as
 * 0..0xFE. Rounded, not truncated, so 360 degrees of input map evenly onto the
 * 255 steps available and adjacent degrees do not collapse onto one value.
 * Hue wraps (360 == 0); saturation clamps.
 */
unsigned char moes_hueDegToZcl(unsigned short degrees);
unsigned char moes_satPctToZcl(unsigned char percent);

/*
 * CIE 1931 xy chromaticity -> HSV hue/saturation, integer only.
 *
 * Build 45: through the "wide RGB" primaries that Home Assistant and zigbee2mqtt
 * use to make x and y out of a colour, which are close to what the LEDs in here
 * really are. It was sRGB, a smaller triangle: their orange came out nearly red.
 *
 * x and y are ZCL CurrentX/CurrentY (0..65535 == 0.0..1.0). Luminance is
 * deliberately NOT derived here: the output stage applies `level` separately,
 * so only chromaticity is converted. The second form rounds to ZCL bytes.
 */
void moes_xyToHueSat256(unsigned short x, unsigned short y,
                        unsigned short *hue256, unsigned short *sat256);
void moes_xyToHueSat(unsigned short x, unsigned short y,
                     unsigned char *hue, unsigned char *saturation);

#ifdef __cplusplus
}
#endif
