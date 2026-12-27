/********************************************************************************************************
 * @file    moes_dim.c
 *
 * @brief   See moes_dim.h. No SDK, ZCL or hardware dependencies - that is what
 *          makes tools/level_curve_hosttest able to execute the real firmware
 *          arithmetic instead of a copy of it.
 *
 *          Build 40: the curve deliberately keeps brightmin's 1% floor for a
 *          lit channel and does NOT ramp it out below one level. That floor is
 *          stock's own (factory block brightmin:1) and stock ran this hardware
 *          for nine months without the fade artefact. Going below it means
 *          sub-2.5 us on-times at 4 kHz, which the driver was observed not to
 *          hold cleanly.
 *
 * @date    2026
 *******************************************************************************************************/
#include "moes_dim.h"

/* 'unsigned int' rather than u32/unsigned long on purpose: it is 32 bits on
 * both the tc32 target and the host, so the host test exercises the same
 * overflow and truncation behaviour the firmware has. The widest intermediate
 * below is v256 * pwmMaxTick = 65280 * 65535, which is 4.28e9 and still fits. */

unsigned int moes_dimCurve256(unsigned int v256)
{
	if(v256 == 0u){
		return 0u;
	}

	if(v256 > MOES_DIM_MAX256){
		v256 = MOES_DIM_MAX256;
	}

	return (((unsigned int)MOES_BRIGHT_MIN_PCT * MOES_DIM_MAX256) +
	        ((unsigned int)(MOES_BRIGHT_MAX_PCT - MOES_BRIGHT_MIN_PCT) * v256)) /
	       (unsigned int)MOES_BRIGHT_MAX_PCT;
}

/* Build 42. The extinction tail.
 *
 * Measured with calibrated photometry on the bench fixture (2026-09-16,
 * MOES/bench_photometry/RESULTS_2026-09-16.md): light is linear in duty from
 * level 1 down to the brightmin floor, but the driver saturates above roughly a
 * third of the duty range, so the 1% floor is 5.7% of FULL light - 38% of the
 * perceived range. A with-on-off fade to off paces its 8.8 level to zero, the
 * curve above floors every non-zero channel at 1%, and the light therefore sits
 * on that plateau for 1-2 s and then cuts. That plateau-and-cut is the cliff.
 *
 * Build 41 ramped the floor out inside moes_dimCurve256() for channel values
 * below 256. Wrong place: the colour-temperature split hands the warm channel
 * less than one level's worth for ZCL levels 1-4, so steady levels 1-4 dimmed
 * (level 1 by 37%, measured). This scales the LEVEL-1 rendering instead, by the
 * sub-level fraction, and is applied by the render paths after the curve. No
 * steady state can ask for level256 < 256 (ZCL level 1 is the minimum), so
 * every whole level renders byte-for-byte as build 40 did.
 *
 * Build 41's fade recordings showed the driver following the tail
 * monotonically down to under 0.1% duty with no plateau, so the region below
 * the floor that build 40 avoided is fine on this hardware. */
unsigned int moes_dimTail256(unsigned int curve256, unsigned int level256)
{
	if(level256 >= 256u){
		return curve256;
	}
	return (curve256 * level256) / 256u;
}

unsigned int moes_dimBright256(unsigned int level256)
{
	if(level256 >= 256u){
		return moes_dimCurve256(level256);
	}
	return moes_dimTail256(moes_dimCurve256(256u), level256);
}

unsigned int moes_dimUnsee256(unsigned int place)
{
	/* place is 256 times the cube root of the level, so level = place^3 / 2^24.
	 * Shifted in two parts to stay inside 32 bits up to place 16383. */
	return (((place * place) >> 10) * place) >> 14;
}

unsigned int moes_dimSee256(unsigned int level256)
{
	unsigned int place = 0;
	unsigned int bit;

	/* The highest place whose level is not above this one. */
	for(bit = 8192u; bit; bit >>= 1){
		if(moes_dimUnsee256(place | bit) <= level256){
			place |= bit;
		}
	}
	return place;
}

/* Build 48. The even scale.
 *
 * On the stock curve a quarter of the brightness scale gives three quarters of
 * the light, and the lowest level a fifteenth of it (bench, 2026-12-26). Two
 * reasons: the supply cannot feed the white LEDs with more than about a quarter
 * of their power, and what an eye calls "half as bright" is a quarter of the
 * light. Here the root of the light grows evenly with the level, the rule of
 * the lighting trade, from a night light of 0.9 % at level 1 to full at 254.
 *
 * 0.9 % is a drive of 0.25 %, 30 ticks of 12 000. Lower is possible, but below
 * some 11 ticks a LED gets less than its share, and none at all below 3: two
 * lamps side by side would differ. The light of 30 ticks is steady to 0.1 %.
 *
 * Below level 1, where only a fade to or from black comes, the root goes on
 * evenly to nothing. */
#define EVEN_NIGHT		6205u			/* root of the light at level 1, 256 = one unit of the 8 bits */
#define EVEN_FULL		65408u			/* and at 254: squared, that is MOES_DIM_MAX256 */
#define EVEN_LEVELS		(253u * 256u)

unsigned int moes_dimEvenPlace256(unsigned int level256)
{
	if(level256 >= EVEN_LEVELS + 256u){
		return EVEN_FULL;
	}
	if(level256 < 256u){
		return (EVEN_NIGHT * level256) / 256u;
	}
	return EVEN_NIGHT + ((EVEN_FULL - EVEN_NIGHT) * (level256 - 256u)) / EVEN_LEVELS;
}

unsigned int moes_dimEvenLevel256(unsigned int place)
{
	if(place >= EVEN_FULL){
		return EVEN_LEVELS + 256u;
	}
	if(place < EVEN_NIGHT){
		return (place * 256u) / EVEN_NIGHT;
	}
	return 256u + ((place - EVEN_NIGHT) * EVEN_LEVELS) / (EVEN_FULL - EVEN_NIGHT);
}

unsigned int moes_dimEven256(unsigned int level256)
{
	unsigned int place = moes_dimEvenPlace256(level256);

	return (place * place) >> 16;
}

/* The white LEDs: drive and light, cool and warm added up. Measured on the bench
 * lamp with a BH1750 (2026-12-26, bench/photo.py sweep and low; mean of cool and
 * warm, which agree to 1 %). In between it is as good as straight. */
static const unsigned int whiteDrive[] = {0, 163, 13056, 16973, 21542, 27418, 35904, 48960, MOES_DIM_MAX256, 2u * MOES_DIM_MAX256};
static const unsigned int whiteLight[] = {0, 588, 39429, 49521, 55814, 58164, 60645, 63224, MOES_DIM_MAX256, MOES_DIM_LIGHT_MAX256};
#define WHITE_POINTS	(sizeof(whiteDrive) / sizeof(whiteDrive[0]))

static unsigned int moes_dimLookup(const unsigned int from[], const unsigned int to[], unsigned int x)
{
	unsigned int i = 1;

	if(x >= from[WHITE_POINTS - 1u]){
		return to[WHITE_POINTS - 1u];
	}
	while(x > from[i]){
		i++;
	}
	/* The longest stretch is 65280 by 4700, the steepest 12893 by 38841. */
	return to[i - 1u] + ((x - from[i - 1u]) * (to[i] - to[i - 1u])) / (from[i] - from[i - 1u]);
}

unsigned int moes_dimWhiteLight256(unsigned int drive256)
{
	return moes_dimLookup(whiteDrive, whiteLight, drive256);
}

unsigned int moes_dimWhiteDrive256(unsigned int light256)
{
	return moes_dimLookup(whiteLight, whiteDrive, light256);
}

unsigned int moes_dimStock256(unsigned int drive256)
{
	unsigned int low = 0, high = MOES_DIM_MAX256, mid;

	/* The highest level that does not drive it harder. */
	while(low < high){
		mid = (low + high + 1u) / 2u;
		if(moes_dimBright256(mid) <= drive256){
			low = mid;
		}else{
			high = mid - 1u;
		}
	}
	return low;
}

unsigned int moes_dimInvert256(unsigned int v256, unsigned char activeLow)
{
	if(v256 > MOES_DIM_MAX256){
		v256 = MOES_DIM_MAX256;
	}

	return activeLow ? (MOES_DIM_MAX256 - v256) : v256;
}

unsigned int moes_dimCmpTick(unsigned int v256, unsigned int pwmMaxTick)
{
	if(v256 > MOES_DIM_MAX256){
		v256 = MOES_DIM_MAX256;
	}

	return (v256 * pwmMaxTick) / MOES_DIM_MAX256;
}

void moes_dimSplitCW256(unsigned short mireds, unsigned short minMireds, unsigned short maxMireds,
                        unsigned short level256, unsigned short *C256, unsigned short *W256)
{
	unsigned int span;
	unsigned int w;

	if(mireds < minMireds){
		mireds = minMireds;
	}
	if(mireds > maxMireds){
		mireds = maxMireds;
	}

	span = (unsigned int)maxMireds - (unsigned int)minMireds;

	/* A zero span would be a divide by zero. On this part the integer division
	 * routine polls the hardware divider's status bit and never checks for a
	 * zero divisor, so that is a CPU hang, not a wrong answer. The endpoints
	 * come from ZCL attributes; guard them. */
	if(span == 0u){
		w = 0u;
	}else{
		w = ((unsigned int)(mireds - minMireds) * (unsigned int)level256) / span;
	}

	*W256 = (unsigned short)w;
	*C256 = (unsigned short)((unsigned int)level256 - w);
}
