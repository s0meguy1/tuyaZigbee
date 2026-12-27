/********************************************************************************************************
 * @file    moes_color.c
 *
 * @brief   Pure colour-space maths. No SDK, no ZCL, no hardware - so
 *          tools/color_hosttest compiles and runs THIS file, not a copy of it.
 *
 * @date    2026
 *******************************************************************************************************/
#include "moes_color.h"

/*********************************************************************
 * @fn      moes_hsvToRgb256
 *
 * @brief   See moes_color.h.
 *
 *          Build 45. The u8 version this replaces was written for a saturation
 *          of 0..255 and fed one of 0..254, and cut the hue to whole degrees
 *          and the way through a sixth to 236/256. So pure red carried a trace
 *          of green, pure blue 7 % of it (both measured at the PWM), and a slow
 *          colour fade moved in 254 steps.
 */
void moes_hsvToRgb256(unsigned int hue256, unsigned int sat256, unsigned int level256,
                      unsigned short rgb256[3])
{
	/* unsigned int is 32 bits on the chip and on the host. The largest products
	 * are 65280 * 65024 and 65024 * 65024, both below 2^32. */
	unsigned int pos = (hue256 % MOES_COLOR_TURN256) * 6u;
	unsigned int in = pos % MOES_COLOR_TURN256;       /* how far into this sixth of the circle */
	unsigned int weak, falling, rising;

	if(sat256 > MOES_COLOR_FULL256){
		sat256 = MOES_COLOR_FULL256;
	}

	weak    = level256 - (level256 * sat256) / MOES_COLOR_FULL256;
	falling = level256 - (level256 * ((sat256 * in) / MOES_COLOR_TURN256)) / MOES_COLOR_FULL256;
	rising  = level256 - (level256 * ((sat256 * (MOES_COLOR_TURN256 - in)) / MOES_COLOR_TURN256)) / MOES_COLOR_FULL256;

	switch(pos / MOES_COLOR_TURN256){
	case 0:  rgb256[0] = level256; rgb256[1] = rising;   rgb256[2] = weak;     break;
	case 1:  rgb256[0] = falling;  rgb256[1] = level256; rgb256[2] = weak;     break;
	case 2:  rgb256[0] = weak;     rgb256[1] = level256; rgb256[2] = rising;   break;
	case 3:  rgb256[0] = weak;     rgb256[1] = falling;  rgb256[2] = level256; break;
	case 4:  rgb256[0] = rising;   rgb256[1] = weak;     rgb256[2] = level256; break;
	default: rgb256[0] = level256; rgb256[1] = weak;     rgb256[2] = falling;  break;
	}
}

/* The LEDs, measured on the bench lamp (2026-12-26, two light sensors), with the
 * colours that LEDs of these kinds have by data sheet and the maker's own white
 * balance for this lamp (its board block at 0xF8000: gmwr 100, gmwg 70, gmwb 75).
 * In units of red, green and blue light that make white when equal:
 *
 *   coloured LEDs    full power is 1.0 of red, 1 / 0.70 of green, 1 / 0.75 of blue
 *   cool white       1 : 1 : 1, and 22 of each at full power
 *   warm white       1 : 0.570 : 0.144 (2700 K), 26 of the red at full power
 *
 * The two whites are figured from the straight part of their curve. The supply
 * gives out at a quarter of their power, so a pale colour at full brightness
 * comes out a little stronger in tint than asked for. */
#define WARM_G      584u     /* 0.570, in 1/1024 like the rest unless it says otherwise */
#define WARM_B      147u     /* 0.144 */
#define WARM_HUE256 5400u    /* where that lies on the hue circle, 30 degrees */

static unsigned int moes_less(unsigned int a, unsigned int b)
{
	return (a > b) ? (a - b) : 0u;
}

static unsigned int moes_least(unsigned int a, unsigned int b)
{
	return (a < b) ? a : b;
}

/*********************************************************************
 * @fn      moes_colourShares
 *
 * @brief   See moes_color.h. The white LEDs do what they can, shared between
 *          warm and cool so that the coloured LED with the most left to do has
 *          as little of it as possible: that one decides how far the whole mix
 *          can be turned up. The answer moves smoothly with the colour.
 */
void moes_colourShares(unsigned int hue256, unsigned int sat256, unsigned short share[MOES_COLOR_LEDS])
{
	unsigned short rgb[3];
	unsigned int led[MOES_COLOR_LEDS];
	unsigned int r, g, b, warm = 0, cool, limit, need, most;
	unsigned int i;

	if(sat256 > MOES_COLOR_FULL256){
		sat256 = MOES_COLOR_FULL256;
	}
	moes_hsvToRgb256(hue256, sat256, 65280u, rgb);
	r = rgb[0];
	g = rgb[1];
	b = rgb[2];

	if(r <= g && r <= b){
		cool = r;                                     /* red is all there is of warm white */
	}else{
		/* Warm white takes hardly any blue and half the green. So from here on
		 * green runs out before blue does ... */
		if(g > b){
			warm = ((g - b) * 38392u) >> 14;           /* / (WARM_G - WARM_B), in 1/16384 */
		}
		limit = (r > b) ? moes_least(((r - b) * 19130u) >> 14, (b * 7133u) >> 10) : 0;
		if(g > b && warm >= limit){
			/* ... and this is a colour that never gets there: blue is the limit,
			 * and warm white leaves the most of it. */
			warm = limit;
			cool = moes_less(b, (warm * WARM_B) >> 10);
		}else{
			/* Green is the limit. More warm and less cool white leaves less to do
			 * for the red LED and more for the blue one: make them even. */
			need = r - g;
			i = ((b > g) ? (b - g) : (g - b)) * 3u / 4u;
			need = (b > g) ? moes_less(need, i) : (need + i);
			need = (need * 21852u) >> 14;              /* / (1 - WARM_G + 0.75 x (WARM_G - WARM_B)) */
			if(need > warm){
				warm = need;
			}
			limit = moes_least(((r - g) * 38130u) >> 14, (g * 28728u) >> 14);   /* / (1 - WARM_G), / WARM_G */
			warm = moes_least(warm, limit);
			cool = moes_less(g, (warm * WARM_G) >> 10);
		}
	}

	/* What is left for the coloured LEDs, and the power each kind needs, in
	 * sixteenths so that a little white is not rounded away. */
	led[0] = moes_less(r, warm + cool) * 16u;
	led[1] = (moes_less(g, ((warm * WARM_G) >> 10) + cool) * 179u) >> 4;   /* x 0.70 */
	led[2] = moes_less(b, ((warm * WARM_B) >> 10) + cool) * 12u;           /* x 0.75 */
	led[3] = (cool * 745u) >> 10;                                          /* / 22 */
	led[4] = (warm * 630u) >> 10;                                          /* / 26 */

	/* Turned up until the first is full, with an end to it: colours close to one
	 * of the whites need next to nothing of the others, and would stand out from
	 * their neighbours like a flash. So at most 1 + 8 x (1 - s) / s times what the
	 * coloured LEDs could do alone. */
	most = r;
	if((g * 179u) >> 8 > most){ most = (g * 179u) >> 8; }
	if((b * 3u) >> 2 > most){ most = (b * 3u) >> 2; }
	most = (((sat256 << 15) / (8u * MOES_COLOR_FULL256 - 7u * sat256)) * most) >> 11;
	if(led[3] + led[4] > most){    /* the two whites share one supply */
		most = led[3] + led[4];
	}
	for(i = 0; i < 3u; i++){
		if(led[i] > most){
			most = led[i];
		}
	}
	while(most > 65535u){
		most >>= 1;
		for(i = 0; i < MOES_COLOR_LEDS; i++){
			led[i] >>= 1;
		}
	}
	for(i = 0; i < MOES_COLOR_LEDS; i++){
		share[i] = most ? (unsigned short)((led[i] * 65280u) / most) : 0;
	}
}

void moes_whiteToHueSat256(unsigned int warm256, unsigned short *hue256, unsigned short *sat256)
{
	/* red light from the warm and the cool ones */
	unsigned int warm = (warm256 * 1210u) >> 10;       /* 26 / 22 */
	unsigned int cool = moes_less(65280u, warm256);

	*hue256 = WARM_HUE256;
	/* what warm white lacks in blue is all the colour there is; >> 3 so that
	 * the product fits */
	*sat256 = (unsigned short)((((warm * (1024u - WARM_B)) >> 13) * MOES_COLOR_FULL256) / ((warm + cool) >> 3));
}

unsigned char moes_hueDegToZcl(unsigned short degrees)
{
	unsigned int d = degrees % 360u;   /* 360 wraps to 0, like a colour wheel */

	/* +180 rounds to nearest without floating point. */
	return (unsigned char)(((d * MOES_COLOR_HUE_MAX) + 180u) / 360u);
}

unsigned char moes_satPctToZcl(unsigned char percent)
{
	unsigned int p = (percent > 100u) ? 100u : percent;

	return (unsigned char)(((p * MOES_COLOR_SAT_MAX) + 50u) / 100u);
}

/*********************************************************************
 * @fn      moes_xyToHueSat256
 *
 * @brief   CIE 1931 xy -> linear RGB -> HSV, integer only.
 *
 *          Build 20. Both firmware render paths send every colour through hue
 *          and saturation, so an XY command has to leave those behind, or it
 *          moves attributes and nothing else.
 *
 *          Build 45: 1/4096 instead of 1/1000, hue and saturation in 8.8, and
 *          other primaries, see moes_color.h.
 */
void moes_xyToHueSat256(unsigned short x, unsigned short y,
                        unsigned short *hue256, unsigned short *sat256)
{
	int z = 65536 - (int)x - (int)y;
	int X, Z, r, g, b, mx, mn, span;
	unsigned int base, turn;
	int toward;

	*hue256 = 0;
	*sat256 = 0;

	/* y == 0 is not a realisable chromaticity - the tristimulus values would
	 * be infinite. Treat it as unsaturated white instead of dividing by zero. */
	if(y == 0){
		return;
	}

	/* Luminance is 1; X and Z in 1/4096. Bounded at 20, so the products below
	 * stay under 1.1e9. */
	X = (int)(((unsigned int)x * 4096u) / y);
	Z = (z > 0) ? (int)(((unsigned int)z * 4096u) / y) : 0;
	if(X > 20 * 4096){ X = 20 * 4096; }
	if(Z > 20 * 4096){ Z = 20 * 4096; }

	/* "Wide RGB" matrix, coefficients in 1/4096. */
	r = (  6785 * X -  1453 * 4096 -  1045 * Z) / 4096;
	g = ( -2897 * X +  6781 * 4096 +   148 * Z) / 4096;
	b = (   212 * X -   497 * 4096 +  4143 * Z) / 4096;

	if(r < 0){ r = 0; }
	if(g < 0){ g = 0; }
	if(b < 0){ b = 0; }

	mx = r;
	if(g > mx){ mx = g; }
	if(b > mx){ mx = b; }

	/* Below 2^16, so that a difference times 65024 fits. */
	while(mx > 65535){
		mx >>= 1; r >>= 1; g >>= 1; b >>= 1;
	}
	if(mx <= 0){
		return;
	}

	mn = r;
	if(g < mn){ mn = g; }
	if(b < mn){ mn = b; }
	span = mx - mn;
	*sat256 = (unsigned short)(((unsigned int)span * MOES_COLOR_FULL256) / (unsigned int)mx);
	if(span == 0){
		return;                       /* achromatic: hue is undefined */
	}

	/* From the strongest primary, towards one neighbour or the other. */
	if(mx == r){
		base = 0u;
		toward = g - b;
	}else if(mx == g){
		base = MOES_COLOR_TURN256 / 3u;
		toward = b - r;
	}else{
		base = (MOES_COLOR_TURN256 * 2u) / 3u;
		toward = r - g;
	}
	if(toward < 0){
		base += MOES_COLOR_TURN256;
		turn = ((unsigned int)(-toward) * MOES_COLOR_TURN256) / (6u * (unsigned int)span);
		base -= turn;
	}else{
		turn = ((unsigned int)toward * MOES_COLOR_TURN256) / (6u * (unsigned int)span);
		base += turn;
	}
	*hue256 = (unsigned short)(base % MOES_COLOR_TURN256);
}

void moes_xyToHueSat(unsigned short x, unsigned short y,
                     unsigned char *hue, unsigned char *saturation)
{
	unsigned short h, s;

	moes_xyToHueSat256(x, y, &h, &s);
	*hue = moes_colorByte(h);
	*saturation = moes_colorByte(s);
}
