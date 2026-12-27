/* Executes the REAL light/moes_color.c - not a reimplementation of it.
 *
 * Build 20 made XY colour commands actually reach the LEDs by converting CIE
 * xy into the HSV pair the output stage renders. That conversion is integer
 * arithmetic with a matrix, a divide by y, and clamps: precisely the kind of
 * code that is easy to get subtly wrong and painful to debug on a ceiling
 * fixture. These checks pin it down on the host instead. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../light/moes_color.h"

static int failures;

#define XY(v) ((unsigned short)((v) * 65536.0))

/* ZCL hue is 0..0xFE across 0..360 degrees. */
#define DEG(h) ((int)(((long)(h) * 360) / MOES_COLOR_HUE_MAX))

static void check(const char *what, int cond)
{
    if (!cond) { printf("  FAIL: %s\n", what); failures++; }
}

/* Hue is circular: 358 degrees and 2 degrees are 4 apart, not 356. */
static int hue_delta_deg(int a, int b)
{
    int d = a - b;
    if (d < 0) d = -d;
    return (d > 180) ? (360 - d) : d;
}

static void expect_hue(const char *name, double x, double y,
                       int wantDeg, int tolDeg, int minSat)
{
    unsigned char hue = 0xAA, sat = 0xAA;
    int gotDeg, delta;

    moes_xyToHueSat(XY(x), XY(y), &hue, &sat);
    gotDeg = DEG(hue);
    delta  = hue_delta_deg(gotDeg, wantDeg);

    printf("  %-22s xy=(%.4f,%.4f) -> hue=%3u (%3d deg) sat=%3u\n",
           name, x, y, hue, gotDeg, sat);
    check(name, delta <= tolDeg);
    if (sat < minSat) { printf("  FAIL: %s saturation %u < %d\n", name, sat, minSat); failures++; }
}

int main(void)
{
    unsigned char hue, sat;
    unsigned long x, y;

    printf("=== primaries map to the right hue ===\n");
    /* sRGB primaries, CIE 1931. Tolerance is generous because the output stage
     * only has 8-bit hue and the matrix runs in per-mille fixed point. */
    expect_hue("sRGB red",    0.6400, 0.3300,   0, 20, 200);
    expect_hue("sRGB green",  0.3000, 0.6000, 120, 20, 200);
    expect_hue("sRGB blue",   0.1500, 0.0600, 240, 20, 200);
    /* The exact value Home Assistant sent when the user picked red (19:15:47). */
    expect_hue("HA red pick", 0.7347, 0.2653,   0, 20, 200);

    printf("=== D65 white is nearly unsaturated ===\n");
    moes_xyToHueSat(XY(0.3127), XY(0.3290), &hue, &sat);
    printf("  D65 white              -> hue=%3u sat=%3u\n", hue, sat);
    check("D65 white must be low saturation", sat < 40);

    printf("=== degenerate inputs must not divide by zero or wrap ===\n");
    moes_xyToHueSat(0, 0, &hue, &sat);
    printf("  x=0 y=0                -> hue=%3u sat=%3u\n", hue, sat);
    check("x=0,y=0 -> achromatic", hue == 0 && sat == 0);

    moes_xyToHueSat(XY(0.5), 0, &hue, &sat);
    printf("  y=0                    -> hue=%3u sat=%3u\n", hue, sat);
    check("y=0 -> achromatic", hue == 0 && sat == 0);

    moes_xyToHueSat(0xFFFF, 0xFFFF, &hue, &sat);
    printf("  x=y=0xFFFF             -> hue=%3u sat=%3u\n", hue, sat);
    check("x=y=max stays in range", hue <= MOES_COLOR_HUE_MAX && sat <= MOES_COLOR_SAT_MAX);

    printf("=== exhaustive sweep: outputs always in ZCL range ===\n");
    /* Every command that can arrive over the air, at 257-step resolution.
     * Guards against overflow in the matrix and a hue that wraps past 0xFE. */
    for (x = 0; x <= 0xFFFF; x += 257) {
        for (y = 0; y <= 0xFFFF; y += 257) {
            hue = 0xFF; sat = 0xFF;
            moes_xyToHueSat((unsigned short)x, (unsigned short)y, &hue, &sat);
            if (hue > MOES_COLOR_HUE_MAX || sat > MOES_COLOR_SAT_MAX) {
                printf("  FAIL: xy=(%lu,%lu) -> hue=%u sat=%u out of range\n", x, y, hue, sat);
                failures++;
                goto done;
            }
        }
    }
    printf("  65536 combinations, all within 0..%u\n", MOES_COLOR_HUE_MAX);
done:

    printf("=== show colour units: degrees/percent -> ZCL (build 27) ===\n");
    {
        unsigned int d;
        unsigned char prev;
        int nonmono = 0;

        printf("    0deg -> %u   120deg -> %u   240deg -> %u   359deg -> %u\n",
               moes_hueDegToZcl(0), moes_hueDegToZcl(120),
               moes_hueDegToZcl(240), moes_hueDegToZcl(359));
        printf("    0%% -> %u    50%% -> %u    100%% -> %u\n",
               moes_satPctToZcl(0), moes_satPctToZcl(50), moes_satPctToZcl(100));

        /* The wheel must close: 360 is the same colour as 0, not a wrap to
         * 0xFE, or a show ramping hue through a full turn would jump. */
        if (moes_hueDegToZcl(360) != moes_hueDegToZcl(0)) {
            printf("  FAIL: 360deg does not wrap onto 0deg\n"); failures++;
        }
        if (moes_hueDegToZcl(0) != 0) { printf("  FAIL: 0deg is not 0\n"); failures++; }
        if (moes_satPctToZcl(0) != 0) { printf("  FAIL: 0%% is not 0\n"); failures++; }
        if (moes_satPctToZcl(100) != MOES_COLOR_SAT_MAX) {
            printf("  FAIL: 100%% is not full saturation\n"); failures++;
        }
        if (moes_satPctToZcl(200) != moes_satPctToZcl(100)) {
            printf("  FAIL: saturation does not clamp\n"); failures++;
        }

        /* Monotonic and in range across every reachable input. */
        prev = moes_hueDegToZcl(0);
        for (d = 1; d < 360; d++) {
            unsigned char h2 = moes_hueDegToZcl((unsigned short)d);
            if (h2 < prev) { nonmono++; }
            if (h2 > MOES_COLOR_HUE_MAX) {
                printf("  FAIL: %udeg -> %u out of range\n", d, h2); failures++; break;
            }
            prev = h2;
        }
        printf("    degrees 0..359, non-monotonic steps: %d\n", nonmono);
        if (nonmono) { printf("  FAIL: hue mapping is not monotonic\n"); failures++; }

        for (d = 0; d <= 100; d++) {
            if (moes_satPctToZcl((unsigned char)d) > MOES_COLOR_SAT_MAX) {
                printf("  FAIL: %u%% out of range\n", d); failures++; break;
            }
        }
    }

    printf("=== hue, saturation, level -> red, green, blue (build 45) ===\n");
    {
        unsigned short rgb[3], next[3];
        unsigned int h, l, i;
        /* The three primaries: one LED at the level asked for, the others at
         * exactly nothing. Until build 44 blue came with 7 % of green. */
        static const struct { unsigned int hue; int led; } pure[] =
            {{0, 0}, {MOES_COLOR_TURN256 / 3u, 1}, {(MOES_COLOR_TURN256 * 2u) / 3u, 2}, {MOES_COLOR_TURN256, 0}};

        for (i = 0; i < 4; i++) {
            for (l = 0; l <= 65280u; l += 1280u) {
                moes_hsvToRgb256(pure[i].hue, MOES_COLOR_FULL256, l, rgb);
                for (h = 0; h < 3; h++) {
                    /* a third of the circle is not a whole number of steps, so
                     * a neighbour may be off by one of 65280 parts per 254 */
                    unsigned int want = ((int)h == pure[i].led) ? l : 0u;
                    int off = (int)rgb[h] - (int)want;
                    if (off < 0) { off = -off; }
                    if (off > (int)(l / 10000u) + 1) {
                        printf("  FAIL: hue %u level %u: led %u is %u\n", pure[i].hue, l, h, rgb[h]); failures++;
                    }
                }
            }
        }

        /* No saturation: all three at the level. */
        moes_hsvToRgb256(12345u, 0u, 40000u, rgb);
        check("no saturation is white", rgb[0] == 40000 && rgb[1] == 40000 && rgb[2] == 40000);

        /* Once round the circle in the smallest steps: no LED ever jumps, the
         * strongest is always the level, and more than full saturation is full. */
        moes_hsvToRgb256(0u, MOES_COLOR_FULL256, 65280u, rgb);
        for (h = 1; h <= MOES_COLOR_TURN256; h++) {
            unsigned int top = 0;
            moes_hsvToRgb256(h, MOES_COLOR_FULL256 + 500u, 65280u, next);
            for (i = 0; i < 3; i++) {
                int d = (int)next[i] - (int)rgb[i];
                if (d < 0) { d = -d; }
                if (d > 12) { printf("  FAIL: jump of %d at hue %u\n", d, h); failures++; }
                if (next[i] > top) { top = next[i]; }
                rgb[i] = next[i];
            }
            if (top != 65280u) { printf("  FAIL: hue %u: strongest is %u\n", h, top); failures++; }
            if (failures) { break; }
        }
        printf("  65024 hues, no jump\n");
    }

    printf("=== x/y in 8.8 agrees with the byte version and closes the circle ===\n");
    for (x = 3000; x <= 48000; x += 750) {
        for (y = 3000; y + x <= 65535; y += 750) {
            unsigned short h16, s16;
            moes_xyToHueSat256((unsigned short)x, (unsigned short)y, &h16, &s16);
            moes_xyToHueSat((unsigned short)x, (unsigned short)y, &hue, &sat);
            if (h16 >= MOES_COLOR_TURN256 || s16 > MOES_COLOR_FULL256 ||
                hue != moes_colorByte(h16) || sat != moes_colorByte(s16)) {
                printf("  FAIL: xy=(%lu,%lu) -> %u %u\n", x, y, h16, s16); failures++; goto out;
            }
        }
    }
out:

    printf("=== Home Assistant's colour wheel arrives as it was picked (build 45) ===\n");
    {
        /* hue and saturation in HA -> the x/y it sends -> the red, green and blue
         * light it stands for (its own colour module, HA 2026.12) */
        static const struct { double x, y; int r, g, b; } wheel[] = {
            { 0.701, 0.299, 255, 0, 0 },     { 0.611, 0.375, 255, 128, 0 },   { 0.444, 0.517, 255, 255, 0 },
            { 0.172, 0.747, 0, 255, 0 },     { 0.151, 0.343, 0, 255, 255 },   { 0.136, 0.040, 0, 0, 255 },
            { 0.385, 0.155, 255, 0, 255 },   { 0.524, 0.313, 255, 128, 128 }, { 0.466, 0.384, 255, 191, 128 },
            { 0.550, 0.392, 255, 159, 64 },  { 0.229, 0.266, 153, 204, 255 }, { 0.275, 0.151, 178, 102, 255 },
            { 0.323, 0.329, 255, 255, 255 },
        };
        unsigned int i;
        for (i = 0; i < sizeof(wheel) / sizeof(wheel[0]); i++) {
            unsigned short h16, s16, rgb[3];
            int want[3] = { wheel[i].r, wheel[i].g, wheel[i].b }, c, worst = 0;
            moes_xyToHueSat256(XY(wheel[i].x), XY(wheel[i].y), &h16, &s16);
            moes_hsvToRgb256(h16, s16, 65280u, rgb);
            for (c = 0; c < 3; c++) {
                /* the picker's numbers are for a screen: undo its gamma */
                double v = want[c] / 255.0, light = (v <= 0.04045) ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
                int off = abs((int)(light * 1000.0) - (int)(rgb[c] * 1000u / 65280u));
                if (off > worst) worst = off;
            }
            if (worst > 20) {        /* 2 %: x and y come in thousandths */
                printf("  FAIL: %d,%d,%d comes out as %u,%u,%u\n", want[0], want[1], want[2], rgb[0], rgb[1], rgb[2]);
                failures++;
            }
        }
    }

    printf("=== the five LEDs of a colour: the right tint, as bright as it gets (build 45) ===\n");
    {
        /* What each LED adds at full power, in red, green and blue light. */
        static const double led[5][3] = { { 1, 0, 0 }, { 0, 1 / 0.70, 0 }, { 0, 0, 1 / 0.75 }, { 22, 22, 22 }, { 26, 26 * 0.570, 26 * 0.144 } };
        unsigned short was[5] = { 0 }, share[5];
        unsigned int h, st, i, c;
        double worst = 0, least = 100, gainMax = 0, missed = 0;
        int jump = 0;

        for (st = 0; st <= 254u; st += 2u) {
            for (h = 0; h < 254u * 256u; h += 256u) {
                unsigned short rgb[3];
                double sum[3] = { 0, 0, 0 }, t[3], top, plain, gain, cap, best = 1, x;
                double sat = st / 254.0;
                moes_hsvToRgb256(h, st << 8, 65280u, rgb);
                moes_colourShares(h, st << 8, share);
                for (i = 0; i < 5u; i++)
                    for (c = 0; c < 3u; c++) sum[c] += led[i][c] * share[i] / 65280.0;
                for (c = 0; c < 3u; c++) t[c] = rgb[c] / 65280.0;
                top = fmax(sum[0], fmax(sum[1], sum[2]));
                for (c = 0; c < 3u; c++) worst = fmax(worst, fabs(sum[c] / top - t[c]));

                /* against the coloured LEDs alone, also as bright as they get */
                plain = fmax(t[0], fmax(t[1] * 0.70, t[2] * 0.75));
                gain = top * plain;
                least = fmin(least, gain);
                gainMax = fmax(gainMax, gain);

                /* and against the best mix there is, by trying every amount of warm white */
                for (x = 0; x <= 1.0; x += 0.001) {
                    double y = fmin(t[0] - x, fmin(t[1] - 0.570 * x, t[2] - 0.144 * x));
                    if (y < 0) break;
                    best = fmin(best, fmax(fmax(t[0] - x - y, 0.70 * (t[1] - 0.570 * x - y)),
                                           fmax(0.75 * (t[2] - 0.144 * x - y), x / 26 + y / 22)));
                }
                cap = plain * sat / (8 - 7 * sat);
                if (share[3] + share[4] < 65000u)      /* full white is full: no helping it along with colour */
                    missed = fmax(missed, 1 - top * fmax(best, cap));
            }
        }
        for (st = 0; st < 65024u; st += 1000u) {        /* in the finest steps there are */
            for (h = 0; h < 65024u; h++) {
                moes_colourShares(h, st, share);
                for (i = 0; i < 5u; i++) {
                    int d = abs((int)share[i] - (int)was[i]);
                    if (h && d > jump) jump = d;
                    was[i] = share[i];
                }
            }
        }
        printf("  tint off by at most %.2f %%, %.2f to %.1f times the light, %.1f %% short of the best at worst, largest step %.2f %%\n",
               worst * 100, least, gainMax, missed * 100, jump / 652.8);
        check("the mix has the colour asked for", worst < 0.005);
        check("no other mix of that colour is brighter", missed < 0.015);
        check("never less light than from the coloured LEDs alone", least > 0.995);
        check("no jump on the way round the circle", jump < 200);

        moes_colourShares(0, MOES_COLOR_FULL256, share);
        check("pure red is the red LED alone, full", share[0] == 65280u && !share[1] && !share[2] && !share[3] && !share[4]);
        moes_colourShares(MOES_COLOR_TURN256 * 2u / 3u + 1u, MOES_COLOR_FULL256, share);
        check("pure blue is the blue LED", share[2] == 65280u && share[0] < 16u && !share[1] && !share[3] && !share[4]);
        moes_colourShares(12345, 0, share);
        check("white is the cool white LEDs", share[3] == 65280u && !share[0] && !share[1] && !share[2] && !share[4]);
        moes_colourShares(MOES_COLOR_TURN256 + 5u, 0xFFFFu, share);
        check("out of range wraps and clamps", share[0] == 65280u);

        for (i = 0; i <= 65280u; i += 255u) {
            unsigned short h16, s16;
            moes_whiteToHueSat256(i, &h16, &s16);
            moes_colourShares(h16, s16, share);
            {   /* the same warm part of it; all of the power up to about 300 mireds */
                double all = share[3] + share[4];
                if (fabs(share[4] / all - i / 65280.0) > 0.004 || (i < 18000u && all < 64000.0) || share[0] + share[1] + share[2] > 700) {
                    printf("  FAIL: white with %u warm came back as %u warm, %u cool\n", i, share[4], share[3]);
                    failures++; break;
                }
            }
        }
    }

    if (failures) { printf("\n%d FAILING check(s)\n", failures); return 1; }
    printf("\nall colour conversion checks passed (real moes_color.c)\n");
    return 0;
}
