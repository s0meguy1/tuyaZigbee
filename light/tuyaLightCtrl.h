/********************************************************************************************************
 * @file    tuyaLightCtrl.h
 *
 * @brief   This is the header file for tuyaLightCtrl
 *
 * @author  Zigbee Group
 * @date    2021
 *
 * @par     Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *			All rights reserved.
 *
 *          Licensed under the Apache License, Version 2.0 (the "License");
 *          you may not use this file except in compliance with the License.
 *          You may obtain a copy of the License at
 *
 *              http://www.apache.org/licenses/LICENSE-2.0
 *
 *          Unless required by applicable law or agreed to in writing, software
 *          distributed under the License is distributed on an "AS IS" BASIS,
 *          WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *          See the License for the specific language governing permissions and
 *          limitations under the License.
 *
 *******************************************************************************************************/

#ifndef _TUYA_LIGHT_CTRL_H_
#define _TUYA_LIGHT_CTRL_H_


/**********************************************************************
 * CONSTANT
 */

/* Build 38. The rate at which a ZCL level or colour transition is rendered.
 *
 * A transition used to advance once per decisecond, because the ZCL
 * RemainingTime attribute doubled as the loop counter. That made a 5 s fade
 * 50 output updates, which reads as visibly choppy - the observation that
 * started build 38. The ramps now run on their own tick and RemainingTime is
 * derived from it, so the attribute keeps its ZCL meaning (1/10 s) while the
 * output moves five times as often.
 *
 * 20 ms is not a guess: the light-show engine (MOES_EFFECT_TICK_MS) already
 * sustains exactly this rate through the same moes_outSet() -> 5x
 * drv_pwm_cfg() path, on this part, in the field. Do not raise it without
 * measuring, and note that a level ramp and a colour ramp run as two separate
 * timers out of a 24-entry TL_ZB_TIMER pool. */
#define MOES_RAMP_TICK_MS               20
#define MOES_RAMP_STEPS_PER_DS          (100 / MOES_RAMP_TICK_MS)


/**********************************************************************
 * FUNCTIONS
 */
void hwLight_init(void);
void hwLight_onOffUpdate(u8 onOff);

/* The lamp's own light: hue and saturation in 8.8 (moes_color.h), or a colour
 * temperature. Both draw at the live level (tuyaLight_levelWiden) and mix in
 * what is left of a crossfade. */
void hwLight_levelUpdate(u8 level);
void hwLight_colorUpdate_colorTemperature(u16 colorTemperatureMireds, u8 level);
void hwLight_colorUpdate_hueSat256(u16 hue256, u16 sat256, u8 level);

/* A colour the lamp cannot turn or slide to (white LEDs to coloured ones and
 * back, any x/y point) is crossfaded. light_mixStart() remembers what the LEDs
 * show now, a show's picture included; light_mixShare() says how much of the
 * way back to it is left, and is called before every drawing. */
void light_mixStart(void);
void light_mixShare(u16 left, u16 total);

/* Build 48. How much light a brightness stands for. Belongs to the lamp and is
 * kept in flash; a show's own levels always mean the stock curve.
 *
 *   STOCK   as the original lamps: a quarter of the scale gives three quarters
 *           of the light, level 1 a fifteenth
 *   EVEN    equal steps look equal, from a night light to full (moes_dim.c),
 *           and a white keeps its tint when it is dimmed
 */
enum{ MOES_CURVE_STOCK, MOES_CURVE_EVEN };
#ifndef MOES_CURVE_DEFAULT
#define MOES_CURVE_DEFAULT				MOES_CURVE_STOCK	/* of a lamp nobody has set */
#endif
extern u8 g_moesCurve;			/* the attribute; what the lamp goes by is light_even() */
void light_curveSet(u8 curve);
bool light_even(void);

/* The level of the stock curve that gives the light this lamp has at a level by
 * itself, both in 8.8. For shows that follow it. `white`: drawn with the white LEDs. */
u16 light_stockOf256(u16 level256, bool white);

/* The five LED channels: red, green, blue, cool white, warm white.
 *
 * A drive is what a channel runs at, 0..MOES_DIM_MAX256, with the brightness
 * curve in it. Make a set with moes_driveColour() (one colour, 8.8, as bright as
 * it gets), moes_driveRgb() (the same from the coloured LEDs alone),
 * moes_driveWhite() (a colour temperature) or moes_driveMix() (five levels,
 * 0..255) and hand it to moes_outDrive(), the only function that writes the LEDs.
 * moes_outSet() does both for five levels. */
#define MOES_CHANNELS					5
void moes_driveWhite(u16 drive[MOES_CHANNELS], u16 mireds, u16 level256);
void moes_driveColour(u16 drive[MOES_CHANNELS], u16 hue256, u16 sat256, u16 level256);
void moes_driveRgb(u16 drive[MOES_CHANNELS], u16 hue256, u16 sat256, u16 level256);
void moes_driveMix(u16 drive[MOES_CHANNELS], u8 r, u8 g, u8 b, u8 cw, u8 ww);
void moes_outDrive(const u16 drive[MOES_CHANNELS]);
void moes_outSet(u8 r, u8 g, u8 b, u8 cw, u8 ww);

void temperatureToCW256(u16 temperatureMireds, u16 level256, u16 *C256, u16 *W256);
void pwmSetDuty(u8 ch, u16 dutycycle);

/* Build 38. The live level in 8.8, for the render path.
 *
 * `level` is the u8 the caller is about to render. If the level module's wide
 * value is that same level it is returned, giving the render path the sub-level
 * precision a fade carries; otherwise something wrote the attribute directly,
 * and the attribute is returned. Defined in zcl_levelCb.c. */
u16 tuyaLight_levelWiden(u8 level);

/* TRUE while nothing of this lamp can be seen: off, or just coming up. */
bool tuyaLight_levelDark(void);

/* TRUE while it fades to off. The on/off attribute says "on" until it is there. */
bool tuyaLight_levelGoingOff(void);

/* Build 45. An On, Off or Toggle from outside, before it is applied. Settles a
 * fade that is under way (a lamp fading to off comes back at its old brightness)
 * and turns a Toggle into the On or Off it means. Returns TRUE if the lamp fades
 * there by itself (OnOffTransitionTime) and nothing is left to do. */
bool tuyaLight_levelOnOffCmd(u8 *cmd);

/* Fade to off and keep the brightness for the next On. Deciseconds. */
void tuyaLight_levelFadeOff(u16 transitionTime);

/* A scene: lit at `level`, or off with `level` for the next On. Deciseconds. */
void tuyaLight_levelScene(bool on, u8 level, u16 transitionTime);

void light_adjust(void);
void light_fresh(void);

/* A show is about to take the LEDs: end a running level or colour fade where it
 * was heading, without drawing. Every step of a fade calls light_fresh(), which
 * stops a show, so a fade left running killed a show started after it. Build 45
 * settles the fade at its end, so the lamp returns from the show to what was
 * asked for and not to wherever the fade happened to be. */
void tuyaLight_levelTransitionCancel(void);
void tuyaLight_colorTransitionCancel(void);

/* Blink `times` times, 0xFF = until stopped. light_blink_request() is the one to
 * use for a command from the network: it leaves a running show alone. */
void light_blink_request(u8 times, u16 ledOnTime, u16 ledOffTime);
void light_blink_start(u8 times, u16 ledOnTime, u16 ledOffTime);
void light_blink_stop(void);
void light_blink_cancel(void);

#endif	/* _TUYA_LIGHT_CTRL_H_ */
