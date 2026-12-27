#!/usr/bin/env python3
"""On, off, brightness, colour, blinks, scenes and power cuts, on the pretend lamp.

The rule behind most of this: a lamp that says ON is lit at the brightness and
colour it names, a lamp that says OFF is dark, and nothing on the way there
flashes, jumps or goes black.
"""
import random
import unittest

from lamp import (EVEN, BASIC, COLOUR, GROUPS, IDENTIFY, LEVEL, ONOFF, SCENES, Lamp, close, enum, u16, val)

DARK = (0.0,) * 5


def lit_lamp(level=200, mireds=300, **kw):
    lamp = Lamp(**kw)
    lamp.power_on()
    lamp.run(2500)
    lamp.ct(mireds)
    lamp.level(level)
    lamp.run(1500)
    lamp.forget()
    return lamp


_reference = None


def drawn(state, curve=None):
    """What the LEDs of a lamp at rest in this state must show. `curve`: its attribute 0x20 (build 48)."""
    global _reference
    if not state.onOff:
        return DARK
    if _reference is None:
        _reference = Lamp()
        _reference.power_on()
        _reference.run(100)
    r = _reference
    if curve is not None:
        r.write(0xEF00, 0x20, 0x20, curve)
    r.on()
    if state.colorMode == 2:
        r.ct(state.mireds)
    elif state.colorMode == 0:
        r.hs(state.hue, state.sat)
    else:
        r.command(COLOUR, 0x07, u16(state.x) + u16(state.y) + u16(0))
    r.level(max(state.level, 2))
    if state.level < 2:
        r.level(1, onoff=False)
    r.run(50)
    return r.leds


def total(v):
    return sum(v)


class Case(unittest.TestCase):
    def assertShows(self, lamp, leds, tol=0.0015, msg=None):
        self.assertTrue(close(lamp.leds, leds, tol),
                        "%s: LEDs %s, expected %s, %r" % (msg or "", ["%.4f" % v for v in lamp.leds],
                                                          ["%.4f" % v for v in leds], lamp.state))

    def assertHonest(self, lamp, msg=None):
        """At rest, the LEDs are what the attributes say. A colour is kept finer
        than the 8 bits of its attributes, hence the slack."""
        s = lamp.state
        self.assertShows(lamp, drawn(s), 0.0015 if s.colorMode == 2 or not s.onOff else 0.014, msg)

    def assertRises(self, frames, slack=0.0003):
        for (t0, a), (t1, b) in zip(frames, frames[1:]):
            self.assertGreaterEqual(total(b) + slack, total(a), "darker at %d ms" % t1)

    def assertFalls(self, frames, slack=0.0003):
        for (t0, a), (t1, b) in zip(frames, frames[1:]):
            self.assertLessEqual(total(b), total(a) + slack, "brighter at %d ms" % t1)

    def assertNoJump(self, frames, most):
        for (t0, a), (t1, b) in zip(frames, frames[1:]):
            self.assertLess(max(abs(x - y) for x, y in zip(a, b)), most, "jump at %d ms: %s -> %s" % (t1, a, b))


class Blink(Case):
    """Wish 1: a lamp that says ON must be lit."""

    def test_join_blink_on_a_lit_lamp(self):
        lamp = lit_lamp()
        before = lamp.leds
        lamp.commissioned()
        lamp.run(5000)
        self.assertEqual(lamp.state.onOff, 1)
        self.assertTrue(any(v == DARK for _, v in lamp.frames), "it never blinked")
        self.assertShows(lamp, before)

    def test_join_blink_on_a_dark_lamp(self):
        lamp = lit_lamp()
        lamp.off()
        lamp.run(100)
        lamp.forget()
        lamp.commissioned()
        lamp.run(5000)
        self.assertTrue(any(total(v) > 0.1 for _, v in lamp.frames), "it never blinked")
        self.assertShows(lamp, DARK)
        self.assertEqual(lamp.state.onOff, 0)

    def test_every_moment_a_command_can_hit_a_blink(self):
        for name, cmd in (("off", lambda l: l.off()), ("on", lambda l: l.on()),
                          ("toggle", lambda l: l.toggle()), ("level", lambda l: l.level(90, 3)),
                          ("colour", lambda l: l.hs(85, 254, 3)), ("to off", lambda l: l.level(0, 3))):
            for start_on in (True, False):
                for wait in range(0, 1100, 90):
                    lamp = lit_lamp()
                    if not start_on:
                        lamp.off()
                        lamp.run(50)
                    lamp.commissioned()
                    lamp.run(wait)
                    cmd(lamp)
                    lamp.run(4000)
                    self.assertFalse(lamp.state.blinking)
                    self.assertHonest(lamp, "%s at %d ms, start %s" % (name, wait, start_on))

    def test_identify_blink_and_its_end(self):
        lamp = lit_lamp()
        before = lamp.leds
        lamp.command(IDENTIFY, 0x40, bytes([0x00, 0x00]))      # what zigbee2mqtt sends for "effect: blink"
        lamp.run(6000)
        self.assertTrue(any(v == DARK for _, v in lamp.frames))
        self.assertShows(lamp, before)
        lamp.command(IDENTIFY, 0x00, u16(3))                     # identify for 3 s
        lamp.run(8000)
        self.assertShows(lamp, before)
        self.assertFalse(lamp.state.blinking)


class OnOffLevel(Case):
    """Wish 3."""

    def test_an_off_lamp_comes_up_from_dark(self):
        lamp = lit_lamp(level=254)
        lamp.off()
        lamp.run(500)
        for level in (3, 40, 254):
            lamp.forget()
            lamp.level(level, 10)
            lamp.run(1300)
            self.assertRises(lamp.frames)
            self.assertLess(total(lamp.at(lamp.frames[0][0] + 100)), 0.02)
            self.assertHonest(lamp)
            self.assertEqual(lamp.state.level, level)
            lamp.level(0, 5)
            lamp.run(800)
            self.assertShows(lamp, DARK)

    def test_a_plain_on_returns_to_the_last_brightness(self):
        lamp = lit_lamp(level=123)
        before = lamp.leds
        for how in (lambda: lamp.level(0, 10), lambda: lamp.off(), lambda: lamp.level(0, 0),
                    lambda: lamp.toggle(), lambda: lamp.move(200, up=False, onoff=True),
                    lambda: lamp.step(200, 3, up=False, onoff=True), lambda: lamp.command(ONOFF, 0x40, b"\0\0")):
            how()
            lamp.run(3000)
            self.assertShows(lamp, DARK)
            self.assertEqual(lamp.state.onOff, 0)
            lamp.on()
            lamp.run(50)
            self.assertShows(lamp, before)
            self.assertEqual(lamp.state.level, 123)

    def test_a_level_sent_to_an_off_lamp_is_kept_for_the_next_on(self):
        lamp = lit_lamp(level=200)
        lamp.level(0, 10)
        lamp.run(1500)
        lamp.forget()
        lamp.level(60, onoff=False)
        lamp.run(500)
        self.assertEqual(lamp.frames[-1][1], DARK)
        self.assertEqual(len(lamp.frames), 1, "something showed")
        lamp.on()
        lamp.run(50)
        self.assertEqual(lamp.state.level, 60)
        self.assertHonest(lamp)

    def test_a_dimmer_held_on_an_off_lamp_changes_nothing(self):
        lamp = lit_lamp(level=100)
        lamp.off()
        lamp.run(100)
        for up in (True, False):
            lamp.move(80, up=up)
            lamp.run(1000)
            lamp.stop()
            lamp.step(50, 5, up=up)
            lamp.run(1000)
        self.assertEqual(lamp.state.level, 100)
        self.assertShows(lamp, DARK)

    def test_hold_up_with_onoff_starts_dark(self):
        lamp = lit_lamp(level=254)
        lamp.off()
        lamp.run(100)
        lamp.forget()
        lamp.move(50, up=True, onoff=True)
        lamp.run(2000)
        lamp.stop()
        lamp.run(100)
        self.assertRises(lamp.frames)
        self.assertLess(total(lamp.at(lamp.frames[0][0] + 60)), 0.05)
        self.assertAlmostEqual(lamp.state.level, 100, delta=3)
        self.assertHonest(lamp)

    def test_the_switch_while_it_fades_to_off(self):
        for press in ("on", "toggle"):
            lamp = lit_lamp(level=180)
            before = lamp.leds
            lamp.level(0, 20)
            lamp.run(1200)
            self.assertLess(lamp.light, 0.4 * total(before))
            getattr(lamp, press)()
            lamp.run(3000)
            self.assertEqual(lamp.state.onOff, 1)
            self.assertShows(lamp, before, msg=press)

    def test_stop_on_the_way_to_off_stays_on(self):
        lamp = lit_lamp(level=180)
        lamp.level(0, 20)
        lamp.run(800)
        lamp.stop()
        lamp.run(2000)
        self.assertEqual(lamp.state.onOff, 1)
        self.assertGreater(lamp.light, 0.05)
        self.assertHonest(lamp)

    def test_two_quick_taps_are_two_steps(self):
        lamp = lit_lamp(level=100)
        lamp.step(25, 5)
        lamp.run(100)
        lamp.step(25, 5)
        lamp.run(1000)
        self.assertEqual(lamp.state.level, 150)
        lamp.step(25, 5, up=False)
        lamp.run(60)
        lamp.step(25, 5, up=False)
        lamp.run(60)
        lamp.step(25, 5, up=False)
        lamp.run(1000)
        self.assertEqual(lamp.state.level, 75)
        self.assertHonest(lamp)

    @unittest.skipIf(EVEN, "measures the stock curve")
    def test_level_one_with_onoff_is_off(self):
        lamp = lit_lamp(level=100)
        lamp.level(1, 0)
        lamp.run(100)
        self.assertEqual(lamp.state.onOff, 0)
        lamp.on()
        lamp.level(1, onoff=False)
        lamp.run(100)
        self.assertEqual((lamp.state.onOff, lamp.state.level), (1, 1))
        self.assertGreater(lamp.light, 0.005)

    @unittest.skipIf(EVEN, "measures the stock curve")
    def test_a_fade_takes_the_time_it_was_given(self):
        lamp = lit_lamp(level=20)
        for level, ds in ((250, 10), (30, 25), (200, 50), (0, 20), (180, 10)):
            lamp.forget()
            t = lamp.now
            lamp.level(level, ds)
            lamp.run(ds * 100 + 500)
            self.assertAlmostEqual(lamp.frames[-1][0] - t, ds * 100, delta=45)
            self.assertNoJump(lamp.frames, 0.25 if ds == 10 else 0.12)
            self.assertHonest(lamp)

    def test_a_new_level_in_the_middle_of_a_fade_does_not_jump(self):
        lamp = lit_lamp(level=30)
        lamp.level(250, 20)
        lamp.run(900)
        before = lamp.leds
        lamp.forget()
        lamp.level(60, 20)
        self.assertTrue(close(lamp.leds, before, 0.03))
        lamp.run(2500)
        self.assertNoJump(lamp.frames, 0.05)
        self.assertEqual(lamp.state.level, 60)

    def test_remaining_time_counts_down_in_tenths_of_a_second(self):
        lamp = lit_lamp(level=254)
        lamp.level(100, 50)
        self.assertEqual(lamp.state.remainLevel, 50)
        lamp.run(105)
        self.assertEqual(lamp.state.remainLevel, 49)
        lamp.run(2500)
        self.assertAlmostEqual(lamp.state.remainLevel, 24, delta=1)
        lamp.run(2300)
        self.assertGreaterEqual(lamp.state.remainLevel, 1, "0 before it was there")
        lamp.run(200)
        self.assertEqual((lamp.state.remainLevel, lamp.state.level), (0, 100))

    def test_a_long_fade_is_drawn_often_enough_to_look_smooth(self):
        lamp = lit_lamp(level=254)
        lamp.level(1, 50, onoff=False)
        lamp.run(5200)
        self.assertGreater(len(lamp.frames), 240)
        self.assertEqual((lamp.state.onOff, lamp.state.level), (1, 1))
        lamp.forget()
        lamp.level(64, 50)
        lamp.run(5200)
        self.assertGreater(len(lamp.frames), 200)
        self.assertEqual(lamp.state.level, 64)

    def test_no_transition_time_means_now(self):
        for ds in (0, 0xFFFF):
            lamp = lit_lamp(level=10)
            lamp.level(200, ds)
            self.assertEqual((lamp.state.level, lamp.state.remainLevel), (200, 0))
            self.assertHonest(lamp)

    def test_up_from_the_very_bottom(self):
        """A lamp last left at 1, or by an old build at 0: it must come on and stay on."""
        for start in (1, 0):
            for how in (lambda l: l.level(5, 10), lambda l: l.step(4, 10, onoff=True)):
                lamp = lit_lamp(level=100)
                lamp.off()
                lamp.level(start, onoff=False)
                lamp.run(100)
                lamp.forget()
                how(lamp)
                lamp.run(1500)
                self.assertEqual((lamp.state.onOff, lamp.state.level), (1, 5))
                self.assertRises(lamp.frames)
                self.assertHonest(lamp)

    def test_step_and_move_stop_at_the_ends(self):
        lamp = lit_lamp(level=200)
        lamp.step(200, 10)
        lamp.run(1200)
        self.assertEqual(lamp.state.level, 254)
        lamp.step(255, 10, up=False)
        lamp.run(1200)
        self.assertEqual((lamp.state.onOff, lamp.state.level), (1, 1))
        lamp.move(100)
        lamp.run(4000)
        self.assertEqual((lamp.state.level, lamp.state.remainLevel), (254, 0))
        lamp.move(100, up=False)
        lamp.run(4000)
        self.assertEqual((lamp.state.onOff, lamp.state.level, lamp.state.remainLevel), (1, 1, 0))
        self.assertHonest(lamp)
        lamp.move(100)
        lamp.run(4000)
        lamp.step(255, 5, up=False, onoff=True)
        lamp.run(700)
        self.assertEqual(lamp.state.onOff, 0)
        self.assertShows(lamp, DARK)

    def test_a_move_without_a_speed(self):
        lamp = lit_lamp(level=254)
        lamp.move(0, up=False)          # a zero rate would hang the chip's divider
        lamp.run(50)
        self.assertEqual((lamp.state.level, lamp.state.remainLevel), (1, 0))
        self.assertHonest(lamp)

    def test_a_plain_on_ends_a_countdown(self):
        lamp = lit_lamp(level=90)
        lamp.command(ONOFF, 0x42, bytes([0]) + u16(20) + u16(30))
        lamp.run(500)
        self.assertGreater(lamp.state.onTime, 0)
        lamp.on()
        lamp.run(5000)
        self.assertEqual((lamp.state.onOff, lamp.state.onTime), (1, 0))
        self.assertHonest(lamp)

    def test_soft_switch_setting(self):
        lamp = lit_lamp(level=160)
        before = lamp.leds
        self.assertEqual(lamp.write(LEVEL, 0x0010, 0x21, u16(5)), 0)
        lamp.off()
        lamp.run(200)
        self.assertGreater(lamp.light, 0.01)
        lamp.run(500)
        self.assertShows(lamp, DARK)
        lamp.forget()
        lamp.on()
        lamp.run(700)
        self.assertRises(lamp.frames)
        self.assertGreater(len(lamp.frames), 15)
        self.assertShows(lamp, before)
        lamp.cycle(3000)
        self.assertEqual(lamp.read(LEVEL, 0x0010), u16(5), "forgotten by a power cut")

    def test_light_for_a_while(self):
        lamp = lit_lamp(level=90)
        lamp.off()
        lamp.run(100)
        lamp.command(ONOFF, 0x42, bytes([0]) + u16(30) + u16(0))      # on for 3 s
        lamp.run(2500)
        self.assertEqual(lamp.state.onOff, 1)
        self.assertHonest(lamp)
        lamp.run(1500)
        self.assertEqual(lamp.state.onOff, 0)
        self.assertShows(lamp, DARK)

    def test_light_for_a_while_through_a_show(self):
        lamp = lit_lamp(level=90)
        lamp.off()
        lamp.command(ONOFF, 0x42, bytes([0]) + u16(60) + u16(0))      # on for 6 s
        lamp.run(1000)
        lamp.tuya(enum(0x6E, 1))                                          # a rainbow
        lamp.run(1000)
        lamp.tuya(enum(0x6E, 0))
        lamp.run(1000)
        self.assertEqual(lamp.state.onOff, 1)
        self.assertHonest(lamp)
        lamp.run(4000)
        self.assertEqual(lamp.state.onOff, 0, "the show made it forget its timer")
        self.assertShows(lamp, DARK)

    def test_no_timer_is_free(self):
        """Every timer in use. The SDK restarts the lamp for that; if it ever does
        not, a fade arrives at once instead of never."""
        lamp = lit_lamp(level=50)
        lib = lamp.lib
        lamp.expect_faults = True
        lamp._int("sim_exceptionsHarmless", 1)
        taken = 0
        while lib.sim_timerTake():
            taken += 1
        self.assertGreater(taken, 5)
        lamp.level(200, 30)
        lamp.run(50)
        self.assertEqual(lamp.state.level, 200)
        self.assertHonest(lamp)
        lamp.hs(170, 254, 30)
        lamp.run(50)
        self.assertEqual((lamp.state.hue, lamp.state.sat), (170, 254))
        self.assertHonest(lamp)
        lamp.level(0, 30)
        lamp.run(50)
        self.assertEqual(lamp.state.onOff, 0)
        self.assertShows(lamp, DARK)


class Colour(Case):
    def test_white_to_colour_and_back_fades(self):
        lamp = lit_lamp(level=200)
        lamp.hs(170, 254, 20)
        lamp.run(2500)
        self.assertNoJump(lamp.frames, 0.02)
        self.assertGreater(len(lamp.frames), 60)
        self.assertHonest(lamp)
        lamp.forget()
        lamp.ct(400, 20)
        lamp.run(2500)
        self.assertNoJump(lamp.frames, 0.02)
        self.assertHonest(lamp)

    def test_every_colour_command_lands_exactly(self):
        for cmd in (lambda l: l.hs(33, 77, 7), lambda l: l.ehs(40000, 200, 7), lambda l: l.xy(0.2, 0.3, 7),
                    lambda l: l.xy(0.64, 0.33, 7), lambda l: l.ct(210, 7),
                    lambda l: l.command(COLOUR, 0x00, bytes([90, 0]) + u16(7)),        # hue only
                    lambda l: l.command(COLOUR, 0x03, bytes([120]) + u16(7))):         # saturation only
            for start in (lambda l: l.ct(300), lambda l: l.hs(200, 254), lambda l: l.xy(0.3, 0.6)):
                now, later = lit_lamp(), lit_lamp()
                for lamp in (now, later):
                    start(lamp)
                    lamp.run(200)
                cmd(later)
                later.run(1500)
                self.assertHonest(later)

    def test_a_slow_drift_of_white_moves_in_small_steps(self):
        lamp = lit_lamp(level=191, mireds=245)
        lamp.ct(248, 100)
        lamp.run(11000)
        self.assertEqual(lamp.state.mireds, 248)
        self.assertNoJump(lamp.frames, 0.004)
        self.assertGreaterEqual(len(lamp.frames), 4)
        self.assertHonest(lamp)

    def test_colour_and_brightness_fade_together(self):
        lamp = lit_lamp(level=200)
        lamp.hs(0, 254, 20)
        lamp.level(60, 20)
        lamp.run(2500)
        self.assertNoJump(lamp.frames, 0.03)
        self.assertEqual((lamp.state.level, lamp.state.hue), (60, 0))
        self.assertHonest(lamp)
        lamp.forget()
        lamp.ct(300, 20)
        lamp.level(0, 20)
        lamp.run(2500)
        self.assertShows(lamp, DARK)
        self.assertFalls(lamp.frames, 0.002)

    def test_a_colour_sent_to_an_off_lamp_is_the_one_it_comes_on_in(self):
        lamp = lit_lamp(level=200, mireds=300)
        lamp.off()
        lamp.run(100)
        lamp.forget()
        lamp.hs(170, 254, 20)
        lamp.run(500)
        self.assertEqual(len(lamp.frames), 1)
        lamp.level(200, 10)
        lamp.run(1500)
        self.assertTrue(all(v[3] == 0 and v[4] == 0 for _, v in lamp.frames), "white showed")
        self.assertHonest(lamp)

    def test_pure_colours_have_no_trace_of_another(self):
        lamp = lit_lamp(level=254)
        for hue, led in ((0, 0), (85, 1), (169, 2)):
            for level in (254, 60, 5):
                lamp.hs(hue, 254)
                lamp.level(level)
                lamp.run(100)
                others = [v for i, v in enumerate(lamp.leds) if i != led]
                self.assertLess(max(others), 0.02 * lamp.leds[led] + 1e-9, "hue %d level %d %s" % (hue, level, lamp.leds))

    def test_a_colour_keeps_its_tint_when_dimmed(self):
        lamp = lit_lamp(level=254)
        lamp.hs(20, 230)
        lamp.run(100)
        full = lamp.leds
        for level in (150, 60, 20, 5):
            lamp.level(level)
            lamp.run(100)
            now = lamp.leds
            for i in (0, 1, 2):
                self.assertAlmostEqual(now[i] / now[0], full[i] / full[0], delta=0.02)

    def test_the_colour_loop(self):
        lamp = lit_lamp(level=200, mireds=300)
        before = lamp.leds
        # update all, activate from the start hue, up, 5 s round, start 0
        lamp.command(COLOUR, 0x44, bytes([0x0F, 0x01, 0x01]) + u16(5) + u16(0) + b"\0\0")
        lamp.run(11000)
        for led in (0, 1, 2):
            self.assertGreater(max(v[led] for _, v in lamp.frames), 0.6)
        lamp.command(COLOUR, 0x44, bytes([0x01, 0x00, 0x00]) + u16(0) + u16(0) + b"\0\0")
        lamp.run(2500)
        self.assertShows(lamp, before)
        self.assertHonest(lamp)


    def test_a_show_ends_the_colour_loop(self):
        """The lamp is afterwards what it was before the loop, not the colour the loop was at."""
        for colour in (lambda l: l.ct(300), lambda l: l.hs(120, 200)):
            lamp = lit_lamp()
            colour(lamp)
            lamp.run(100)
            before = lamp.leds
            lamp.command(COLOUR, 0x44, bytes([0x0F, 0x02, 0x01]) + u16(5) + u16(0) + b"\0\0")
            lamp.run(1700)
            self.assertFalse(close(lamp.leds, before, 0.05))
            lamp.tuya(enum(0x6E, 14))
            lamp.run(300)
            lamp.tuya(enum(0x6E, 0))
            lamp.run(100)
            self.assertShows(lamp, before)
            self.assertHonest(lamp)


class Scenes(Case):
    def add_to_group(self, lamp, group=7):
        lamp.command(GROUPS, 0, u16(group) + b"\0")

    def test_store_and_recall(self):
        lamp = lit_lamp(level=140, mireds=350)
        self.add_to_group(lamp)
        lamp.command(SCENES, 4, u16(7) + b"\x01")                         # store
        white = lamp.leds
        lamp.hs(170, 254)
        lamp.level(30)
        lamp.run(100)
        lamp.command(SCENES, 5, u16(7) + b"\x01")                         # recall
        lamp.run(3000)
        self.assertShows(lamp, white)
        lamp.level(0, 5)
        lamp.run(1000)
        lamp.forget()
        lamp.command(SCENES, 5, u16(7) + b"\x01" + u16(10))
        lamp.run(3000)
        self.assertShows(lamp, white)
        self.assertRises(lamp.frames)

    def test_a_scene_that_is_off(self):
        lamp = lit_lamp(level=140)
        self.add_to_group(lamp)
        lamp.off()
        lamp.run(100)
        lamp.command(SCENES, 4, u16(7) + b"\x02")
        lamp.level(250)
        lamp.run(100)
        lamp.command(SCENES, 5, u16(7) + b"\x02")
        lamp.run(2000)
        self.assertEqual(lamp.state.onOff, 0)
        self.assertShows(lamp, DARK)

    def test_scenes_and_groups_survive_a_power_cut(self):
        lamp = lit_lamp(level=140, mireds=350)
        self.add_to_group(lamp)
        lamp.command(SCENES, 4, u16(7) + b"\x01")
        lamp.run(2000)
        white = lamp.leds
        lamp.level(20)
        lamp.run(2000)
        lamp.cycle(3000)
        self.assertEqual(lamp.state.level, 20)
        lamp.command(SCENES, 5, u16(7) + b"\x01")
        lamp.run(3000)
        self.assertShows(lamp, white)


class PowerCut(Case):
    def startup(self, lamp, value):
        self.assertEqual(lamp.write(ONOFF, 0x4003, 0x30, bytes([value])), 0)

    def test_it_comes_back_as_it_was(self):
        for colour in (lambda l: l.ct(280), lambda l: l.hs(20, 200), lambda l: l.xy(0.2, 0.7)):
            for level, off in ((77, False), (200, True)):
                lamp = lit_lamp()
                self.startup(lamp, 0xFF)
                colour(lamp)
                lamp.level(level)
                lamp.run(100)
                if off:
                    lamp.level(0, 10)
                lamp.run(3000)
                # x and y are not stored: an x/y colour comes back as hue and saturation
                before = lamp.leds
                state = repr(lamp.state).split(" effect")[0].replace("colorMode=1", "colorMode=0")
                lamp.cycle(3000)
                self.assertShows(lamp, before, 0.005)
                self.assertEqual(repr(lamp.state).split(" effect")[0], state)
                lamp.on()
                lamp.run(100)
                self.assertEqual(lamp.state.level, level)
                self.assertHonest(lamp)

    def test_start_up_setting_is_kept_even_if_the_power_goes_at_once(self):
        lamp = lit_lamp()
        self.startup(lamp, 0x00)
        lamp.run(5)
        lamp.cycle(3000)
        self.assertEqual(lamp.state.onOff, 0)
        self.assertEqual(lamp.read(ONOFF, 0x4003), b"\x00")

    def test_nothing_is_written_while_nothing_changes(self):
        lamp = lit_lamp()
        lamp.run(3000)
        writes = lamp._int("sim_writes")
        for _ in range(10):
            lamp.on()
            lamp.level(200, 10)
            lamp.ct(300, 10)
            lamp.run(3000)
        self.assertEqual(lamp._int("sim_writes"), writes)

    def test_the_dimmest_level_is_kept(self):
        lamp = lit_lamp()
        self.startup(lamp, 0xFF)
        lamp.move(255, up=False)                          # held down: the end is level 1
        lamp.run(3000)
        self.assertEqual(lamp.state.level, 1)
        lamp.off()
        lamp.run(3000)
        writes = lamp._int("sim_writes")
        lamp.off()
        lamp.run(3000)
        self.assertEqual(lamp._int("sim_writes"), writes)
        lamp.cycle(3000)
        self.assertEqual(lamp.leds, DARK)
        lamp.on()
        lamp.run(100)
        self.assertLessEqual(lamp.state.level, 2)

    def test_switched_off_while_something_goes_on_for_ever(self):
        """A colour loop, a hue on the move or a show under "hold" must not put off saving."""
        def loop(lamp):
            lamp.command(COLOUR, 0x44, bytes([0x0F, 0x02, 0x01]) + u16(5) + u16(0) + b"\0\0")

        def turn(lamp):
            lamp.command(COLOUR, 0x01, bytes([1, 40]))

        def strobes(lamp):
            """A looped list of short white strobes, each of which ends in the lamp's own light."""
            steps = [(400 * i).to_bytes(2, "big") + bytes([0xFE, 0x81, 254, 100, 0, 100, 0]) for i in range(6)]
            steps.append((2400).to_bytes(2, "big") + bytes([0xFF, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0]))
            lamp.tuya((0x7B, 0, b"\0" + b"".join(steps)), enum(0x7C, 2), enum(0x79, 1))

        for start in (loop, turn, strobes):
            lamp = lit_lamp()
            self.startup(lamp, 0xFF)
            lamp.run(3000)
            start(lamp)
            lamp.run(4000)
            lamp.off()
            lamp.run(3000)
            lamp.cycle(3000)
            self.assertEqual((lamp.state.onOff, lamp.leds), (0, DARK), start.__name__)

    def test_what_goes_on_for_ever_does_not_wear_the_flash(self):
        lamp = lit_lamp()
        lamp.run(70000)                                   # the health record is written after a minute
        writes = lamp._int("sim_writes")
        lamp.command(COLOUR, 0x44, bytes([0x0F, 0x02, 0x01]) + u16(5) + u16(0) + b"\0\0")
        lamp.run(600000)
        self.assertEqual(lamp._int("sim_writes"), writes)

    def test_a_lamp_that_never_comes_to_rest_is_stored_once_a_minute(self):
        lamp = lit_lamp()
        self.startup(lamp, 0xFF)
        lamp.run(70000)
        erased = lamp._int("sim_erases")
        for n in range(400):                              # a brightness every half second, 200 s long
            lamp.level(20 + n % 200)
            lamp.run(500)
        self.assertLessEqual(lamp._int("sim_erases"), erased + 1)
        level = lamp.state.level
        lamp.cycle(3000)
        self.assertNotIn(lamp.state.level, (200, level))  # not the one from before, and not the last

    def test_a_hue_that_was_stopped_is_kept(self):
        for stop in (lambda l: l.command(COLOUR, 0x01, bytes([0, 0])), lambda l: l.command(COLOUR, 0x47)):
            lamp = lit_lamp()
            self.startup(lamp, 0xFF)
            lamp.hs(10, 254)
            lamp.run(3000)
            lamp.command(COLOUR, 0x01, bytes([1, 40]))
            lamp.run(3000)
            stop(lamp)
            lamp.run(3000)
            hue = lamp.state.hue
            self.assertGreater(hue, 100)
            lamp.cycle(3000)
            self.assertAlmostEqual(lamp.state.hue, hue, delta=1)

    def test_the_first_light_after_a_power_cut_is_the_right_one(self):
        lamp = lit_lamp(level=30, mireds=400)
        self.startup(lamp, 0xFF)
        lamp.run(3000)
        before = lamp.leds
        lamp.power_off()
        lamp.power_on()
        for _, v in lamp.frames:
            self.assertTrue(close(v, before, 0.001) or v == DARK, v)
        self.assertShows(lamp, before)


class Anything(Case):
    """Random commands at random moments; then peace. The LEDs must be what the
    lamp says, whatever happened before."""

    def test_random_commands(self):
        rnd = random.Random(45)

        def ds():
            return rnd.choice((0, 0, 1, 3, 10, 30))

        for run in range(400):
            lamp = lit_lamp(level=rnd.randint(2, 254), seed=run + 1)
            log = []
            commands = (
                ("on", lambda: lamp.on()), ("off", lambda: lamp.off()), ("toggle", lambda: lamp.toggle()),
                ("level", lambda: lamp.level(rnd.randint(0, 255), ds(), onoff=rnd.random() < .7)),
                ("move", lambda: lamp.move(rnd.choice((0, 1, 50, 255)), rnd.random() < .5, rnd.random() < .5)),
                ("step", lambda: lamp.step(rnd.randint(0, 255), ds(), rnd.random() < .5, rnd.random() < .5)),
                ("stop", lambda: lamp.stop(rnd.random() < .5)),
                ("ct", lambda: lamp.ct(rnd.randint(140, 510), ds())),
                ("hs", lambda: lamp.hs(rnd.randint(0, 254), rnd.randint(0, 254), ds())),
                ("ehs", lambda: lamp.ehs(rnd.randint(0, 65535), rnd.randint(0, 254), ds())),
                ("xy", lambda: lamp.xy(rnd.uniform(.1, .7), rnd.uniform(.05, .8), ds())),
                ("hue move", lambda: lamp.command(COLOUR, 0x01, bytes([rnd.choice((0, 1, 3)), rnd.randint(0, 255)]))),
                ("sat step", lambda: lamp.command(COLOUR, 0x05, bytes([rnd.choice((1, 3)), rnd.randint(0, 255), rnd.randint(0, 9)]))),
                ("ct move", lambda: lamp.command(COLOUR, 0x4B, bytes([rnd.choice((0, 1, 3))]) + u16(rnd.randint(0, 300)) + u16(150) + u16(500))),
                ("ct step", lambda: lamp.command(COLOUR, 0x4C, bytes([rnd.choice((1, 3))]) + u16(rnd.randint(0, 300)) + u16(ds()) + u16(150) + u16(500))),
                ("stop colour", lambda: lamp.command(COLOUR, 0x47)),
                ("loop", lambda: lamp.command(COLOUR, 0x44, bytes([0x0F, rnd.randint(0, 2), rnd.randint(0, 1)]) + u16(rnd.randint(0, 9)) + u16(0) + b"\0\0")),
                ("blink", lambda: lamp.commissioned()),
                ("identify", lambda: lamp.command(IDENTIFY, 0x40, bytes([rnd.choice((0, 1, 2, 0xFE, 0xFF)), 0]))),
                ("on for", lambda: lamp.command(ONOFF, 0x42, bytes([rnd.randint(0, 1)]) + u16(rnd.randint(0, 40)) + u16(0))),
                ("off with", lambda: lamp.command(ONOFF, 0x40, b"\0\0")),
                ("show", lambda: lamp.tuya(enum(0x6E, rnd.randint(0, 14)))),
                ("show stop", lambda: lamp.tuya(enum(0x6E, 0))),
            )
            for _ in range(rnd.randint(1, 12)):
                name, do = rnd.choice(commands)
                log.append("%d:%s" % (lamp.now, name))
                do()
                lamp.run(rnd.choice((0, 1, 5, 20, 90, 400, 1500)))
            # peace: end what runs for ever
            lamp.tuya(enum(0x6E, 0))
            lamp.command(COLOUR, 0x44, bytes([0x01, 0, 0]) + u16(0) + u16(0) + b"\0\0")
            lamp.command(COLOUR, 0x47)
            lamp.command(IDENTIFY, 0x40, bytes([0xFF, 0]))
            lamp.stop()
            lamp.run(20000)
            self.assertHonest(lamp, "run %d: %s" % (run, " ".join(log)))
            self.assertLessEqual(lamp.state.timers, 5, "timers left running: " + " ".join(log))
            state, leds = repr(lamp.state), lamp.leds
            self.assertEqual(lamp.write(ONOFF, 0x4003, 0x30, b"\xff"), 0)
            lamp.cycle(3000)
            self.assertHonest(lamp, "after a power cut, run %d" % run)
            self.assertTrue(close(lamp.leds, leds, 0.014), "run %d: %s, was %s\n%s" % (run, lamp.state, state, " ".join(log)))


if __name__ == "__main__":
    unittest.main(verbosity=1)
