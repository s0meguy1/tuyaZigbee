#!/usr/bin/env python3
"""The even brightness scale (build 48): how much light a level gives, and that nothing changes for a lamp not set to it.

The light is worked out from the drives of the LEDs with what was measured on the bench lamp (moes-firmware/bench/photo.py
sweep, 2026-12-26), not with the table in the firmware.
"""
import unittest

from lamp import LEVEL, Lamp, close, enum, u16, val
from test_light import DARK, Case, lit_lamp
from test_show import CUE_RUN, EFFECT, PULSE, SHOWLEVEL, SOLID, STEADY, TAKEOVER, step, upload

TUYA = 0xEF00
CURVE = 0x0020
# drive and light of the white LEDs in percent of full, mean of cool and warm
DRIVE = [0, .1, .2, .3, .5, .75, 1, 1.5, 2, 3, 4, 6, 8, 11, 15, 20, 26, 33, 42, 55, 75, 100, 200]
LIGHT = [0, .385, .775, 1.10, 1.72, 2.485, 3.25, 4.675, 6.05, 8.935, 11.965, 18.155, 24.11, 33.13, 45.215, 60.425, 75.86, 85.53, 89.08,
         92.9, 96.85, 100, 107]


def white_light(leds):
    d = 100 * (leds[3] + leds[4])
    for a, b, y, z in zip(DRIVE, DRIVE[1:], LIGHT, LIGHT[1:]):
        if d <= b:
            return (y + (z - y) * (d - a) / (b - a)) / 100


def wanted(level):
    """The root of the light grows evenly from 0.9 % at 1 to all of it at 254."""
    return (.0949 + .9051 * (level - 1) / 253) ** 2


def even(lamp, value=1):
    return lamp.write(TUYA, CURVE, 0x20, bytes([value]))


def even_lamp(**kw):
    lamp = lit_lamp(**kw)
    assert even(lamp) == 0
    lamp.run(100)
    lamp.forget()
    return lamp


class Scale(Case):
    def test_whites(self):
        for mireds in (153, 201, 245, 300, 420, 500):
            lamp = even_lamp(mireds=mireds)
            warm = (mireds - 153) / 347
            last = 0
            for level in range(1, 255):
                lamp.level(level, onoff=False)
                lamp.run(40)
                self.assertEqual(lamp.leds[:3], (0, 0, 0))
                light = white_light(lamp.leds)
                self.assertGreater(light, last, "level %d is not brighter than the one below" % level)
                self.assertAlmostEqual(light, wanted(level), delta=0.002 + 0.03 * wanted(level), msg="level %d, %d mireds" % (level, mireds))
                self.assertAlmostEqual(lamp.leds[4] / (lamp.leds[3] + lamp.leds[4]), warm, delta=0.03 if level < 12 else 0.012,
                                       msg="the tint of level %d, %d mireds" % (level, mireds))
                last = light

    def test_colours(self):
        for hue, sat in ((0, 254), (85, 254), (170, 254), (21, 229), (200, 120), (30, 60), (0, 0)):
            lamp = even_lamp()
            lamp.hs(hue, sat)
            lamp.level(254)
            lamp.run(1000)
            full = lamp.leds
            for level in list(range(1, 254, 11)) + [250, 253]:
                lamp.level(level, onoff=False)
                lamp.run(40)
                for led in range(3):
                    self.assertAlmostEqual(lamp.leds[led], full[led] * wanted(level), delta=0.0006 + 0.01 * full[led] * wanted(level))
                if full[3] + full[4]:
                    want = white_light(full) * wanted(level)
                    self.assertAlmostEqual(white_light(lamp.leds), want, delta=0.002 + 0.035 * want, msg="%d/%d at %d" % (hue, sat, level))

    def test_full_is_as_bright_as_ever(self):
        for colour in (lambda l: l.ct(245), lambda l: l.ct(500), lambda l: l.hs(21, 229), lambda l: l.hs(20, 90)):
            lamps = [lit_lamp(), even_lamp()]
            for lamp in lamps:
                colour(lamp)
                lamp.level(254)
                lamp.run(1000)
            self.assertTrue(close(lamps[0].leds, lamps[1].leds, 0.012), (lamps[0].leds, lamps[1].leds))

    def test_what_the_slider_means(self):
        """Home Assistant's percent, and the light."""
        lamp = even_lamp(mireds=245)
        for percent, least, most in ((1, .008, .012), (5, .017, .022), (10, .030, .036), (25, .095, .11), (50, .28, .32), (75, .58, .63), (100, .99, 1.01)):
            lamp.level(round(percent * 254 / 100))
            lamp.run(100)
            self.assertTrue(least <= white_light(lamp.leds) <= most, "%d %%: %.4f" % (percent, white_light(lamp.leds)))


class Setting(Case):
    def test_nothing_changes_until_it_is_set(self):
        lamp = lit_lamp(level=100)
        self.assertEqual(lamp.read(TUYA, CURVE), b"\0")
        before = lamp.leds
        self.assertEqual(even(lamp, 0), 0)
        lamp.run(100)
        self.assertEqual(lamp.leds, before)

    def test_it_shows_at_once_and_goes_back(self):
        lamp = lit_lamp(level=60, mireds=245)
        before, bright = lamp.leds, white_light(lamp.leds)
        self.assertGreater(bright, 0.5)
        even(lamp)
        lamp.run(40)
        self.assertAlmostEqual(white_light(lamp.leds), wanted(60), delta=0.005)
        self.assertEqual(lamp.state.level, 60)
        even(lamp, 0)
        lamp.run(40)
        self.assertEqual(lamp.leds, before)

    def test_other_values_change_nothing(self):
        lamp = even_lamp(level=60)
        before = lamp.leds
        for v in (2, 7, 255):
            even(lamp, v)
            lamp.run(40)
            self.assertEqual(lamp.leds, before)
            self.assertEqual(lamp.read(TUYA, CURVE), b"\1")

    def test_every_kind_of_write(self):
        """Undivided and without a response: zigbee2mqtt sends neither, others may."""
        for cmd in (0x03, 0x05):
            lamp = lit_lamp(level=60)
            lamp.receive(TUYA, bytes([0x10, 9, cmd]) + u16(CURVE) + b"\x20\x01")
            lamp.run(100)
            self.assertAlmostEqual(white_light(lamp.leds), wanted(60), delta=0.005)
            lamp.cycle(2000)
            self.assertEqual(lamp.read(TUYA, CURVE), b"\x01")

    def test_a_power_cut_right_after(self):
        lamp = lit_lamp(level=60)
        even(lamp)
        lamp.cycle(3000)
        self.assertEqual(lamp.read(TUYA, CURVE), b"\1")
        self.assertAlmostEqual(white_light(lamp.leds), wanted(60), delta=0.005)
        self.assertEqual(lamp.leds, lamp.at(lamp.now), "")
        lamp.reboot(3000)
        self.assertEqual(lamp.read(TUYA, CURVE), b"\1")

    def test_an_off_lamp_stays_dark(self):
        lamp = lit_lamp(level=60)
        lamp.off()
        lamp.run(100)
        lamp.forget()
        even(lamp)
        lamp.run(500)
        self.assertEqual(max(sum(v) for _, v in lamp.frames), 0)
        lamp.on()
        lamp.run(500)
        self.assertAlmostEqual(white_light(lamp.leds), wanted(60), delta=0.005)

    def test_in_the_middle_of_a_fade(self):
        for ds, ms in ((30, 1000), (30, 40), (600, 5000)):
            lamp = lit_lamp(level=20)
            lamp.level(250, ds)
            lamp.run(ms)
            even(lamp)
            lamp.run(100)
            self.assertEqual(lamp.state.level, 250)
            self.assertAlmostEqual(white_light(lamp.leds), wanted(250), delta=0.01)
        lamp = lit_lamp(level=200)
        lamp.level(0, 30)
        lamp.run(1000)
        even(lamp)
        lamp.run(100)
        self.assertShows(lamp, DARK)
        self.assertEqual(lamp.state.onOff, 0)


class Fades(Case):
    def test_up_from_dark_looks_even(self):
        for mireds in (153, 245):
            lamp = even_lamp(level=254, mireds=mireds)
            lamp.level(0, 0)
            lamp.run(200)
            lamp.forget()
            t0 = lamp.now
            lamp.level(254, 20)
            lamp.run(2200)
            self.assertRises(lamp.frames)
            for share in (.1, .25, .5, .75, .9):
                seen = white_light(lamp.at(t0 + 2000 * share)) ** .5
                self.assertAlmostEqual(seen, share, delta=0.05, msg="after %d %% of the time" % (100 * share))

    def test_down_to_black_without_a_cut(self):
        for level in (254, 100, 13, 3):
            lamp = even_lamp(level=level, mireds=245)
            lamp.level(0, 20)
            lamp.run(2300)
            self.assertFalls(lamp.frames)
            self.assertShows(lamp, DARK)
            lights = [white_light(v) for _, v in lamp.frames if sum(v)]
            self.assertLess(lights[-1], 0.001, "it ends with a cut from %.4f" % lights[-1])

    def test_a_colour_fade_and_a_level_fade_together(self):
        lamp = even_lamp(level=220, mireds=245)
        lamp.hs(0, 254, 20)
        lamp.level(40, 20)
        lamp.run(2400)
        whites = [white_light(v) for _, v in lamp.frames]
        self.assertTrue(all(b <= a + 0.004 for a, b in zip(whites, whites[1:])), "the white comes back on the way")
        self.assertTrue(close(lamp.leds, (wanted(40), 0, 0, 0, 0), 0.002), lamp.leds)

    def test_from_the_very_bottom_to_white(self):
        """The mix that is left behind was almost nothing: no division by it."""
        for ms in range(20, 400, 20):
            lamp = even_lamp(level=254, mireds=245)
            lamp.level(0, 0)
            lamp.run(100)
            lamp.level(254, 30)
            lamp.run(ms)
            lamp.hs(170, 200, 10)
            lamp.run(20)
            lamp.ct(500, 10)
            lamp.run(5000)
            self.assertEqual(lamp.dead, 0)
            self.assertTrue(close(lamp.leds, (0, 0, 0, 0, 1), 0.002), lamp.leds)


class Shows(Case):
    def test_a_level_in_a_show_means_what_it_always_did(self):
        for level in (3, 40, 200, 254):
            leds = []
            for lamp in (lit_lamp(level=60), even_lamp(level=60)):
                lamp.tuya(val(0x71, 240), val(0x72, 60), val(0x75, level), enum(0x6E, 14))
                lamp.run(200)
                leds.append(lamp.leds)
            self.assertEqual(leds[0], leds[1])

    def test_a_show_that_follows_the_lamp_is_as_bright_as_the_lamp(self):
        least = even_lamp(level=32)                 # no darker than that, with either curve
        least.hs(0, 254)
        least.run(1000)
        for level in (3, 20, 31, 32, 33, 40, 90, 160, 254):
            lamp = even_lamp(level=level)
            lamp.hs(0, 254)
            lamp.run(1000)
            before = lamp.leds
            lamp.tuya(enum(0x6E, 14))
            lamp.run(200)
            self.assertTrue(close(lamp.leds, before if level > 32 else least.leds, 0.004), (level, lamp.leds, before))
            lamp.tuya(enum(0x6E, 0))
            lamp.run(200)
            self.assertTrue(close(lamp.leds, before, 0.0005))

    def test_changed_in_a_pause_of_a_show(self):
        """A step that stops the effect: the show goes on, but the light is the lamp's own."""
        for hold in (0, 1):
            lamp = lit_lamp(level=60)
            upload(lamp, [step(0, SOLID, 50, 0, 100, 254), step(500, STEADY), step(6000, SOLID)])
            lamp.tuya(enum(TAKEOVER, hold), enum(CUE_RUN, 1))
            lamp.run(1500)
            self.assertFalse(close(lamp.leds, even_lamp(level=60).leds, 0.02))
            self.assertEqual(even(lamp), 0)
            lamp.run(100)
            self.assertAlmostEqual(white_light(lamp.leds), wanted(60), delta=0.005)

    def test_changed_under_a_running_show(self):
        lamp = lit_lamp(level=60)
        lamp.tuya(val(0x71, 0), val(0x72, 100), val(0x75, 100), enum(0x6E, 14))
        lamp.run(500)
        before = lamp.leds
        lamp.forget()
        even(lamp)
        lamp.run(500)
        self.assertEqual({v for _, v in lamp.frames} | {lamp.leds}, {before}, "the show flickered")
        lamp.tuya(enum(0x6E, 0))
        lamp.run(200)
        self.assertAlmostEqual(white_light(lamp.leds), wanted(60), delta=0.005)


if __name__ == "__main__":
    unittest.main()
