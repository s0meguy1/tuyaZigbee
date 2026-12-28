#!/usr/bin/env python3
"""Light shows on the pretend lamp: the real engine, message handler and flash.

    python3 test_show.py                        this build
    LAMP_SO=<b44>/lamp.so ...                    an older one, for comparison
"""
import ctypes
import random
import unittest
import zlib

from lamp import EVEN, ONOFF, TUYA, Lamp, close, enum, val

DARK = (0.0,) * 5
KEEP, KEEP16 = 0xFF, 0xFFFF
(STEADY, RAINBOW, PULSE, CANDLE, TWINKLE, FIRE, STROBE, WAVE, LIGHTNING, CHASE, COLOR_STEP, SNOW, BURST, EXPLODE,
 SOLID) = range(15)
TOP = 0.9961                 # level 254 of 255
(EFFECT, SPEED, PHASE, HUE, SAT, INDEX, SPREAD, SHOWLEVEL, FADE, DELAY, DURATION, TAKEOVER, DENSITY, CUE_LOAD, CUE_RUN,
 CUE_COUNT, CUE_SAVE, CUE_RECALL, CUE_SLOTS, OVERLAY, DIMMER, SEED, CUE_CRC, SLOT_CRCS, POSITION, COLOUR_FADE, STYLE,
 ERROR, CUE_LOAD16, CUE_ERASE) = range(0x6E, 0x8C)
KEEP_COLOUR, BRIGHT = 1, 2
(NONE, MALFORMED, UNKNOWN, VALUE, CUE, INCOMPLETE, SLOT_EMPTY, FLASH, BUSY) = range(9)


def step(t, effect=KEEP, speed=0, hue=KEEP16, sat=KEEP, level=KEEP, fade=0):
    return t.to_bytes(2, "big") + bytes([effect, speed]) + hue.to_bytes(2, "big") + bytes([sat, level, fade])


def put(t, dp, value):
    return t.to_bytes(2, "big") + bytes([0xFE, dp]) + value.to_bytes(4, "big") + b"\0"


def draw(t, first, last, least, most, number, time100, speed=0):
    return t.to_bytes(2, "big") + bytes([0xFD, first, last, least << 4 | most, number, time100, speed])


def strobe(ms, speed=0, level=0):
    return val(OVERLAY, level << 24 | speed << 16 | ms)


def restart(t):
    """The clock starts again at t: what follows counts from there."""
    return t.to_bytes(2, "big") + bytes([0xFC, 0]) + bytes(5)


def go_on(t, slot):
    """The show goes on with another stored list."""
    return t.to_bytes(2, "big") + bytes([0xFC, 1, 0, 0, 0, slot, 0])


def upload(lamp, steps, group=0):
    if len(steps) > 255:
        for i in range(0, len(steps), 7):
            lamp.tuya((CUE_LOAD16, 0, i.to_bytes(2, "big") + b"".join(steps[i:i + 7])), group=group)
        return
    for i in range(0, len(steps), 6):
        lamp.tuya((CUE_LOAD, 0, bytes([i]) + b"".join(steps[i:i + 6])), group=group)


def reports(lamp, since=0):
    """Datapoints this lamp sent, as a list of {id: value}, one per frame."""
    out = []
    for ms, cluster, d in lamp.sent:
        if cluster != TUYA or ms < since or d[2] != 2 or not d[0] & 1:
            continue
        p, i = {}, 5
        while i < len(d):
            n = d[i + 2] << 8 | d[i + 3]
            raw = d[i + 4:i + 4 + n]
            p[d[i]] = raw if d[i + 1] == 0 else int.from_bytes(raw, "big")
            i += 4 + n
        out.append(p)
    return out


def ask(lamp):
    """Everything a lamp says about its show."""
    n = len(reports(lamp))
    lamp.command(TUYA, 3)
    got = {}
    for r in reports(lamp)[n:]:
        got.update(r)
    return got


def ready(index=None, level=200, mireds=300, **kw):
    lamp = Lamp(**kw)
    lamp.power_on()
    lamp.run(2500)
    lamp.ct(mireds)
    lamp.level(level)
    if index is not None:
        lamp.tuya(val(INDEX, index), group=9)
    lamp.run(1500)
    lamp.forget()
    return lamp


def flashes(frames, least=0.02):
    """Times the lamp went from dark to lit."""
    out, was = [], 1
    for t, v in frames:
        if was < least <= max(v):
            out.append(t)
        was = max(v)
    return out


def curve(frames, start, end, every=20):
    """The LEDs at regular moments, start inclusive."""
    out, i, last = [], 0, frames[0][1]
    for t in range(start, end, every):
        while i < len(frames) and frames[i][0] <= t:
            last = frames[i][1]
            i += 1
        out.append(last)
    return out


class Case(unittest.TestCase):
    def assertShows(self, lamp, leds, tol=0.002, msg=""):
        self.assertTrue(close(lamp.leds, leds, tol), "%s LEDs %s, expected %s, %r" % (
            msg, ["%.4f" % v for v in lamp.leds], ["%.4f" % v for v in leds], lamp.state))

    def assertSame(self, a, b, tol=0.002, msg=""):
        for i, (x, y) in enumerate(zip(a, b)):
            self.assertTrue(close(x, y, tol), "%s frame %d: %s against %s" % (msg, i, x, y))

    def assertNoJump(self, frames, most):
        for (_, a), (t, b) in zip(frames, frames[1:]):
            self.assertLess(max(abs(x - y) for x, y in zip(a, b)), most, "jump at %d ms: %s -> %s" % (t, a, b))


class AsBefore(Case):
    """What the shows in the house rest on, and must not lose."""

    def test_an_effect_starts_and_stops(self):
        lamp = ready()
        before = lamp.leds
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254))
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))
        lamp.tuya(enum(EFFECT, STEADY))
        self.assertShows(lamp, before)
        lamp.run(2500)
        self.assertEqual(lamp.state.timers, ready().state.timers)

    def test_a_change_to_a_running_effect_does_not_restart_it(self):
        lamp, twin = ready(), ready()
        for l in (lamp, twin):
            l.tuya(enum(EFFECT, PULSE), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
            l.run(1000)
        lamp.tuya(val(HUE, 240), group=9)
        for l in (lamp, twin):
            l.run(500)
        self.assertAlmostEqual(lamp.leds[2], twin.leds[0], delta=0.002)
        self.assertEqual((lamp.leds[0], twin.leds[2]), (0, 0))

    def test_a_colour_sent_to_a_running_list_lasts_until_a_step_names_one(self):
        lamp = ready()
        upload(lamp, [step(0, SOLID, 50, 0, 100, 254), step(500, level=128), step(1000, hue=0), step(9000)])
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        lamp.run(200)
        lamp.tuya(val(HUE, 240), group=9)
        self.assertShows(lamp, (0, 0, TOP, 0, 0), 0.02)
        lamp.run(500)
        self.assertGreater(lamp.leds[2], 0.45)       # the step at 500 ms names none
        self.assertEqual(lamp.leds[0], 0)
        lamp.run(500)
        self.assertGreater(lamp.leds[0], 0.45)
        self.assertEqual(lamp.leds[2], 0)

    def test_every_lamp_has_its_own_randomness(self):
        for effect in (BURST, TWINKLE, FIRE, LIGHTNING):
            seen = set()
            for seed in range(1, 6):
                lamp = ready(seed=seed)
                lamp.tuya(enum(EFFECT, effect), val(SPEED, 80), val(DENSITY, 50), val(HUE, 0), val(SAT, 100), group=9)
                lamp.run(8000)
                seen.add(tuple(curve(lamp.frames, lamp.now - 7000, lamp.now)))
            self.assertEqual(len(seen), 5, "effect %d" % effect)

    def test_a_stored_show_survives_a_power_cut(self):
        lamp = ready()
        show = [step(0, SOLID, 50, 0, 100, 254), step(1000, hue=120), step(2000, STEADY)]
        upload(lamp, show)
        lamp.tuya(val(CUE_SAVE, 0))
        lamp.run(100)
        lamp.cycle(3000)
        lamp.tuya(enum(CUE_RUN, 1), group=9)        # slot 0 is loaded already
        lamp.run(500)
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))
        lamp.run(1000)
        self.assertShows(lamp, (0, TOP, 0, 0, 0), 0.02)
        lamp.run(1000)
        self.assertEqual((lamp.state.effect, lamp.state.cueRun), (0, 0))

    @unittest.skipIf(EVEN, "measures the stock curve")
    def test_takeover(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        lamp.level(100)                              # released: an ordinary command ends it
        self.assertEqual(lamp.state.effect, 0)
        lamp.tuya(enum(EFFECT, SOLID), enum(TAKEOVER, 1), group=9)
        lamp.level(50)
        lamp.ct(400)
        lamp.run(100)
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))
        lamp.off()
        lamp.run(100)
        self.assertShows(lamp, DARK)
        lamp.on()
        lamp.run(1500)
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))
        lamp.tuya(enum(EFFECT, STEADY), group=9)
        lamp.run(50)
        self.assertEqual((lamp.state.level, lamp.state.mireds), (50, 400))
        self.assertGreater(lamp.leds[4], 0.1)

    def test_a_delay_holds_the_whole_frame(self):
        lamp = ready()
        before = lamp.leds
        lamp.tuya(val(DELAY, 1500), enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        lamp.run(1480)
        self.assertShows(lamp, before)
        lamp.run(40)
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))

    def test_a_duration_ends_in_the_lamps_own_light(self):
        lamp = ready()
        before = lamp.leds
        lamp.tuya(enum(EFFECT, STROBE), val(DURATION, 2000), val(SPEED, 100), group=9)
        lamp.run(1900)
        self.assertEqual(lamp.state.effect, STROBE)
        lamp.run(200)
        self.assertShows(lamp, before)

    def test_a_level_fades(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        lamp.run(100)
        lamp.forget()
        lamp.tuya(val(SHOWLEVEL, 0), val(FADE, 2000), group=9)
        lamp.run(2100)
        self.assertNoJump(lamp.frames, 0.021)
        self.assertShows(lamp, DARK)

    def test_a_loop_keeps_its_length(self):
        lamp = ready()
        upload(lamp, [step(0, SOLID, 50, 0, 100, 254), step(100, level=0), step(1000)])
        lamp.tuya(enum(CUE_RUN, 2), group=9)
        lamp.run(60050)
        at = flashes(lamp.frames)
        self.assertEqual(len(at), 60)
        self.assertLessEqual(max(abs((t - at[0]) - 1000 * i) for i, t in enumerate(at)), 20)

    def test_a_chase_runs_round_the_room(self):
        # one light passing, by phase = index x spread: the higher index is ahead in time
        lamps = [ready(index=i) for i in range(4)]
        peak = {}
        for i, lamp in enumerate(lamps):
            lamp.tuya(enum(EFFECT, PULSE), val(SPREAD, 45), val(SPEED, 50), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
            lamp.run(2000)
            top = max(v[0] for _, v in lamp.frames[1:])
            peak[i] = [t for t, v in lamp.frames[1:] if v[0] == top][0]
        for i in range(3):
            self.assertAlmostEqual((peak[i] - peak[i + 1]) % 2000, 500, delta=40)


class Overlay(Case):
    def test_a_strobe_over_a_running_list(self):
        show = [step(0, SOLID, 50, 0, 100, 200), step(700, hue=120), step(1400, PULSE, 90, 240, 100, 254), step(4000, STEADY)]
        lamp, twin = ready(), ready()
        for l in (lamp, twin):
            upload(l, show)
            l.tuya(enum(CUE_RUN, 1), group=9)
            l.run(500)
        start = lamp.now
        lamp.tuya(strobe(1500, 80), group=9)
        for l in (lamp, twin):
            l.run(4000)
        during = curve(lamp.frames, start, start + 1500)
        self.assertEqual({tuple(round(x, 3) for x in v) for v in during}, {DARK, (0, 0, 0, 0.996, 0)})
        self.assertGreater(during[0][3], 0.99, "it starts lit")
        at = [t for t in flashes(lamp.frames) if start <= t < start + 1500]
        period = [b - a for a, b in zip(at, at[1:])]
        self.assertGreater(len(period), 8)
        self.assertLess(max(period), 160)
        self.assertSame(curve(lamp.frames, start + 1520, start + 4000), curve(twin.frames, start + 1520, start + 4000),
                        msg="after the strobe the list is where it would have been:")

    def test_a_strobe_on_a_lamp_at_rest(self):
        for lit in (True, False):
            lamp = ready()
            if not lit:
                lamp.off()
                lamp.run(500)
            lamp.run(2000)
            before = lamp.leds
            timers, writes = lamp.state.timers, lamp._int("sim_writes")
            lamp.forget()
            lamp.tuya(strobe(1000, 60, 128), group=9)
            lamp.run(900)
            self.assertGreater(len(flashes(lamp.frames)), 3)
            self.assertAlmostEqual(max(v[3] for _, v in lamp.frames[1:]), 0.507, delta=0.003)
            lamp.run(200)
            self.assertShows(lamp, before)
            lamp.run(2500)
            self.assertEqual((lamp.state.timers, lamp._int("sim_writes")), (timers, writes), "a timer or a flash write left over")

    def test_the_lamp_picks_a_speed(self):
        rates = set()
        for seed in range(1, 9):
            lamp = ready(seed=seed)
            lamp.tuya(strobe(5000), group=9)
            lamp.run(5000)
            rates.add(len(flashes(lamp.frames)))
            self.assertTrue(30 <= len(flashes(lamp.frames)) <= 61, flashes(lamp.frames))
        self.assertGreater(len(rates), 4)

    @unittest.skipIf(EVEN, "measures the stock curve")
    def test_a_strobe_can_be_ended(self):
        lamp = ready()
        before = lamp.leds
        lamp.tuya(strobe(60000, 100), group=9)
        lamp.run(300)
        lamp.tuya(strobe(0), group=9)
        lamp.run(40)
        self.assertShows(lamp, before)
        lamp.tuya(strobe(60000, 100), group=9)
        lamp.run(300)
        lamp.level(77)                                # any ordinary command ends it too
        lamp.run(100)
        self.assertEqual(lamp.state.level, 77)
        self.assertGreater(min(lamp.leds[3:]), 0.05)

    def test_a_lamp_somebody_switched_off_stays_dark(self):
        lamp = ready()
        upload(lamp, [step(0, SOLID, 50, 0, 100, 254)] + [step(500 * i, SOLID, hue=i) for i in range(1, 12)])
        lamp.tuya(enum(CUE_RUN, 2), enum(TAKEOVER, 1), group=9)
        lamp.run(700)
        lamp.off()
        lamp.run(50)
        lamp.forget()
        lamp.tuya(strobe(1000, 80), group=9)
        lamp.run(9000)                                # many steps that start an effect
        self.assertEqual([v for _, v in lamp.frames if max(v)], [])
        lamp.on()
        lamp.run(100)
        self.assertGreater(lamp.light, 0.9)
        lamp.off()
        lamp.run(50)
        lamp.tuya(enum(CUE_RUN, 2), group=9)          # started again by somebody
        lamp.run(50)
        self.assertGreater(lamp.light, 0.9)


class WhoHasTheLeds(Case):
    """A lamp that says OFF is dark and one that says ON shows its light, whatever
    show runs, has run or is between two steps."""

    DRAWS = [draw(1000 * i, 0, 18, 1, 1, i, 5, 60) for i in range(1, 8)]

    def test_a_command_ends_a_list_that_is_between_two_steps(self):
        for command, dark in ((lambda l: l.off(), True), (lambda l: l.level(0, 10), True), (lambda l: l.toggle(), True),
                              (lambda l: l.level(90, 10), False), (lambda l: l.ct(400, 10), False), (lambda l: l.on(), False)):
            lamp = ready(index=0)
            upload(lamp, [draw(1000 * i, 0, 0, 1, 1, i, 5, 60) for i in range(1, 8)])
            lamp.tuya(enum(CUE_RUN, 1), group=9)
            lamp.run(1800)                                # the first strobe is over
            self.assertGreater(len(flashes(lamp.frames)), 1)
            command(lamp)
            lamp.run(1100)
            after = lamp.leds
            lamp.forget()
            lamp.run(9000)
            self.assertEqual(lamp.state.cueRun, 0)
            self.assertEqual({v for _, v in lamp.frames}, {after}, "the list went on")
            self.assertEqual(max(after) == 0, dark)

    def test_a_stop_of_a_fade_that_does_not_run_leaves_a_list_alone(self):
        lamp = ready(index=0)
        upload(lamp, [draw(1000 * i, 0, 0, 1, 1, i, 5, 60) for i in range(1, 8)])
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        lamp.run(1800)
        lamp.stop()
        self.assertEqual(lamp.state.cueRun, 1)

    def test_a_list_that_starts_in_a_fade_or_a_blink(self):
        for start, end in ((lambda l: l.level(20, 50), 20), (lambda l: l.ct(450, 50), 200), (lambda l: l.commissioned(), 200),
                           (lambda l: l.level(0, 50), 0)):
            lamp = ready(index=0)
            upload(lamp, [step(5000, SOLID, 50, 0, 100, 254)])
            start(lamp)
            lamp.run(300)
            lamp.tuya(enum(CUE_RUN, 1), group=9)
            lamp.run(40)
            other = ready(index=0, level=max(end, 2), mireds=lamp.state.mireds)
            if not end:
                other.off()
                other.run(40)
            self.assertShows(lamp, other.leds, msg="state %r" % lamp.state)
            self.assertEqual(lamp.state.onOff, int(end > 0))
            lamp.run(6000)
            self.assertGreater(lamp.leds[0], 0.9)

    def test_every_way_to_switch_off_works_under_hold(self):
        ways = (lambda l: l.off(), lambda l: l.level(0), lambda l: l.level(0, 10), lambda l: l.level(1, 10),
                lambda l: l.command(ONOFF, 0x40, b"\0\0"))
        for lit in (True, False):
            for n, way in enumerate(ways + ((lambda l: l.toggle(), lambda l: l.move(255, up=False, onoff=True)) if lit else ())):
                for wait in range(0, 1000, 130):          # a step lands before, in and after a fade
                    lamp = ready()
                    if not lit:
                        lamp.off()
                    upload(lamp, [step(0, EXPLODE, 100, level=40)] + [step(700 * i, SOLID, 50, 90 * i, 100, 254) for i in range(1, 5)])
                    lamp.tuya(enum(CUE_RUN, 2), enum(TAKEOVER, 1), group=9)
                    lamp.run(1000 + wait)
                    self.assertGreater(lamp.light, 0.1)
                    way(lamp)
                    lamp.run(1300)
                    lamp.forget()
                    lamp.run(6000)
                    self.assertEqual([v for _, v in lamp.frames if max(v)], [], "way %d, lit %s, wait %d" % (n, lit, wait))
                    self.assertEqual(lamp.state.onOff, 0)
                    lamp.level(120, 10)
                    lamp.run(1500)
                    self.assertGreater(lamp.light, 0.1, "way %d: does not come back" % n)

    def test_an_effect_somebody_asks_for_is_seen_although_the_lamp_was_going_out(self):
        for points in ((enum(EFFECT, SOLID),), (enum(CUE_RUN, 1),)):
            lamp = ready()
            upload(lamp, [step(0, SOLID, 50, 0, 100, 254)])
            lamp.tuya(enum(EFFECT, SOLID), enum(TAKEOVER, 1), val(HUE, 120), val(SHOWLEVEL, 254), group=9)
            lamp.run(500)
            lamp.level(0, 20)
            lamp.run(500)
            lamp.tuya(*points, val(HUE, 0), group=9)
            lamp.run(3000)
            self.assertGreater(lamp.light, 0.9)

    def test_switched_off_stays_off_when_hold_ends(self):
        lamp = ready()
        upload(lamp, [step(0, SOLID, 50, 0, 100, 254), put(2000, TAKEOVER, 0), step(3000, SOLID, 50, 120), step(9000, STEADY)])
        lamp.tuya(enum(CUE_RUN, 1), enum(TAKEOVER, 1), group=9)
        lamp.run(500)
        lamp.off()
        lamp.run(50)
        lamp.forget()
        lamp.run(12000)
        self.assertEqual([v for _, v in lamp.frames if max(v)], [])
        lamp.tuya(strobe(500, 80), group=9)               # nothing runs any more: this one is seen
        lamp.run(400)
        self.assertGreater(max(max(v) for _, v in lamp.frames), 0.9)


    def test_a_strobe_runs_its_full_time_over_a_stop(self):
        for ending in ([step(0, SOLID, 50, 0, 100, 254), step(500, STEADY), step(4000)],            # a step that stops the effect
                       [put(0, DURATION, 500), step(0, SOLID, 50, 0, 100, 254), step(4000)]):       # an effect that ends by itself
            lamp = ready()
            before = lamp.leds
            upload(lamp, ending)
            lamp.tuya(enum(CUE_RUN, 1), group=9)
            lamp.run(300)
            lamp.tuya(strobe(1500, 100), group=9)
            lamp.forget()
            lamp.run(1450)
            seen = flashes(lamp.frames)
            self.assertGreater(seen[-1] - seen[0], 1300, "%s" % seen)
            self.assertTrue(all(v[3] > 0.9 or max(v) == 0 for _, v in lamp.frames[1:]), "something else shone through")
            lamp.run(200)
            self.assertShows(lamp, before)

    def test_joining_after_a_strobe_does_not_flash(self):
        lamp = ready(index=0)
        before = lamp.leds
        upload(lamp, [draw(1000, 0, 0, 1, 1, 0, 9, 60), draw(2000, 0, 0, 1, 1, 1, 5, 60), step(9000)])
        lamp.forget()
        lamp.tuya(enum(CUE_RUN, 3), val(POSITION, 4000), group=9)
        lamp.run(3000)
        self.assertEqual({v for _, v in lamp.frames}, {before})
        # one that another replaced does not come back either: it would still run, the later one is over
        lamp = ready(index=0)
        upload(lamp, [draw(1000, 0, 0, 1, 1, 0, 90, 60), draw(2000, 0, 0, 1, 1, 1, 5, 60), step(9000)])
        lamp.forget()
        lamp.tuya(enum(CUE_RUN, 3), val(POSITION, 4000), group=9)
        lamp.run(3000)
        self.assertEqual({v for _, v in lamp.frames}, {before})


class Dimmer(Case):
    SHOW = [step(0, SOLID, 50, 0, 100, 254), step(500, EXPLODE, 100), step(1500, SOLID, 50, 120, 100, 200), step(2500, STEADY)]

    def run_show(self, *first):
        lamp = ready()
        upload(lamp, self.SHOW)
        lamp.tuya(*first, enum(CUE_RUN, 1), group=9)
        start = lamp.now
        lamp.run(2480)
        return lamp, curve(lamp.frames, start, start + 2480)

    @unittest.skipIf(EVEN, "measures the stock curve")
    def test_it_scales_everything_and_no_step_undoes_it(self):
        _, full = self.run_show()
        for percent in (70, 20, 1):
            lamp, dim = self.run_show(val(DIMMER, percent))
            self.assertSame(dim, [tuple(x * percent * percent / 10000 for x in v) for v in full], 0.0005)
            lamp.run(200)
            self.assertGreater(lamp.light, 0.7, "the lamp's own light is not dimmed")

    def test_nought_is_a_show_in_the_dark(self):
        lamp, dim = self.run_show(val(DIMMER, 0))
        self.assertEqual(set(dim), {DARK})
        self.assertEqual(ask(lamp)[DIMMER], 0)

    def test_it_ends_with_the_show(self):
        lamp, _ = self.run_show(val(DIMMER, 10), val(STYLE, 3), val(COLOUR_FADE, 700))
        lamp.run(200)
        now = ask(lamp)
        self.assertEqual((now[DIMMER], now[STYLE], now[COLOUR_FADE]), (100, 0, 0))
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))

    def test_a_stop_takes_it_away_however_it_was_set(self):
        for stop in (enum(EFFECT, STEADY), enum(CUE_RUN, 0)):
            lamp = ready()
            lamp.tuya(val(DIMMER, 20), val(STYLE, 3), val(COLOUR_FADE, 5000), strobe(0, level=40), group=9)   # nothing runs
            lamp.run(100)
            lamp.tuya(stop, group=9)
            got = ask(lamp)
            self.assertEqual((got[DIMMER], got[STYLE], got[COLOUR_FADE]), (100, 0, 0))
            lamp.tuya(strobe(500, 100), group=9)
            lamp.run(300)
            self.assertAlmostEqual(max(max(v) for _, v in lamp.frames[1:]), TOP, delta=0.001)

    def test_what_comes_with_a_stop_is_for_the_next_show(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(SHOWLEVEL, 254), val(HUE, 0), val(DIMMER, 90), group=9)
        lamp.run(100)
        lamp.tuya(enum(EFFECT, STEADY), val(DIMMER, 50), group=9)
        self.assertEqual(ask(lamp)[DIMMER], 50)
        lamp.tuya(enum(EFFECT, SOLID), group=9)
        lamp.run(100)
        self.assertShows(lamp, (TOP / 4, 0, 0, 0, 0))

    def test_stop_the_list_and_show_this(self):
        lamp = ready()
        upload(lamp, [step(500 * i, SOLID, 50, 60 * i, 100, 254) for i in range(6)])
        lamp.tuya(enum(CUE_RUN, 2), group=9)
        lamp.run(700)
        lamp.tuya(enum(CUE_RUN, 0), enum(EFFECT, SOLID), val(HUE, 240), group=9)
        lamp.run(5000)
        self.assertShows(lamp, (0, 0, TOP, 0, 0))

    def test_it_can_change_while_a_show_runs(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        lamp.tuya(val(DIMMER, 50), group=9)
        self.assertShows(lamp, (TOP / 4, 0, 0, 0, 0))
        lamp.tuya(val(DIMMER, 100), group=9)
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))


class Draws(Case):
    """The house: porch 0-5, kitchen and foyer 6-18."""

    def show(self):
        steps = [step(0, SOLID, 50, 0, 100, 60)]
        for n in range(8):
            steps.append(draw(1000 + 1000 * n, 0, 5, 1, 1, n, 5))
            steps.append(draw(1000 + 1000 * n, 6, 18, 1, 2, n, 5))
        return steps + [step(10000, STEADY)]

    def picks(self, seed, lamps):
        out = []
        for lamp in lamps:
            lamp.forget()
            lamp.tuya(val(SEED, seed), enum(CUE_RUN, 1), group=9)
        start = lamps[0].now
        for lamp in lamps:
            lamp.run(10500)
        for n in range(8):
            now = set()
            for i, lamp in enumerate(lamps):
                during = curve(lamp.frames, start + 1000 + 1000 * n + 40, start + 1500 + 1000 * n)
                if any(v[3] for v in during):
                    self.assertFalse(any(v[0] for v in during), "a strobe and the list at once")
                    now.add(i)
                between = curve(lamp.frames, start + 1540 + 1000 * n, start + 2000 + 1000 * n)
                self.assertEqual({v[3] for v in between}, {0}, "still strobing between two draws")
            out.append(now)
        return out

    def test_exact_numbers_without_a_message(self):
        lamps = [ready(index=i, seed=i + 1) for i in range(19)]
        for lamp in lamps:
            upload(lamp, self.show(), group=9)
        shows = []
        for seed in (1, 2, 0xFFFFFFFF, 123456789):
            picks = self.picks(seed, lamps)
            shows.append(picks)
            self.assertFalse([1 for lamp in lamps for _, c, _ in lamp.sent if c == TUYA], "a lamp said something")
            for a, b in zip(picks, picks[1:]):
                self.assertFalse(a & b, "the same lamp twice running")
            for now in picks:
                self.assertEqual(len([i for i in now if i < 6]), 1)
                self.assertIn(len([i for i in now if i >= 6]), (1, 2))
        self.assertEqual(len({str(s) for s in shows}), 4, "every seed is another show")
        self.assertEqual(shows[0], self.picks(1, lamps), "the same seed is the same show")

    def test_a_lamp_without_a_number_takes_no_part(self):
        lamp = ready()
        upload(lamp, [step(0, SOLID, 50, 0, 100, 60)] + [draw(100 * n, 0, 5, 6, 6, n, 5) for n in range(1, 20)] + [step(5000, STEADY)])
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        lamp.run(4900)
        self.assertEqual({v[3] for _, v in lamp.frames[1:]}, {0})


class Lists(Case):
    def long_show(self, n=64):
        return [step(0, SOLID, 50, 0, 100, 254)] + [step(100 * i, hue=(i * 37) % 360) for i in range(1, n - 1)] + \
               [step(100 * (n - 1), STEADY)]

    def test_sixty_four_steps(self):
        lamp, short = ready(), ready()
        show = self.long_show()
        upload(lamp, show)
        self.assertEqual(ask(lamp)[CUE_COUNT], 64)
        self.assertEqual(ask(lamp)[CUE_CRC], zlib.crc32(b"".join(show)))
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        start = lamp.now
        lamp.run(6250)
        self.assertEqual(lamp.state.cueRun, 1)
        self.assertGreater(len({v for v in curve(lamp.frames, start + 50, start + 6250, 100)}), 55)
        lamp.run(100)
        self.assertEqual((lamp.state.cueRun, lamp.state.effect), (0, 0))

    def test_saved_and_back_in_every_length(self):
        rng = random.Random(4)
        for n in (1, 2, 31, 32, 33, 63, 64):
            lamp = ready()
            shows = []
            for slot in range(4):
                shows.append([step(100 * i, rng.choice([KEEP, SOLID, PULSE]), rng.randrange(101), rng.randrange(400)) for i in range(n)])
                upload(lamp, shows[slot])
                self.assertEqual(lamp.tuya(val(CUE_SAVE, slot)), 0)
            for again in range(2):
                now = ask(lamp)
                crcs = [zlib.crc32(b"".join(s)) for s in shows]
                self.assertEqual(now[CUE_SLOTS], 15)
                self.assertEqual(now[SLOT_CRCS], b"".join(c.to_bytes(4, "big") for c in crcs) + bytes(4 * 12))
                self.assertEqual(now[CUE_CRC], crcs[0 if again else 3])
                for slot in range(4):
                    self.assertEqual(lamp.tuya(val(CUE_RECALL, slot)), 0)
                    self.assertEqual((ask(lamp)[CUE_CRC], ask(lamp)[CUE_COUNT]), (crcs[slot], n))
                lamp.cycle(2500)

    def test_a_shorter_list_replaces_a_longer_one(self):
        lamp = ready()
        for n in (64, 5, 40, 32):
            show = self.long_show(n)
            upload(lamp, show)
            lamp.tuya(val(CUE_SAVE, 2))
            lamp.cycle(2500)
            self.assertEqual(lamp.tuya(val(CUE_RECALL, 2)), 0)
            self.assertEqual(ask(lamp)[CUE_CRC], zlib.crc32(b"".join(show)))

    def test_a_lost_part_is_noticed_whatever_was_there_before(self):
        """Four parts, one of them lost. The lamp must not fill the hole from an older list."""
        old, new = self.long_show(40), [step(100 * i, PULSE, 10, i) for i in range(24)]
        befores = {
            "nothing": lambda l: None,
            "power-up": lambda l: l.cycle(2500),
            "recall": lambda l: l.tuya(val(CUE_RECALL, 0)),
            "save": lambda l: (upload(l, old), l.tuya(val(CUE_SAVE, 1))),
            "a run": lambda l: (upload(l, old), l.tuya(enum(CUE_RUN, 2)), l.run(300)),
            "one that ran": lambda l: (upload(l, old), l.tuya(enum(CUE_RUN, 1)), l.run(9000)),
        }
        for name, before in befores.items():
            for lost in range(4):
                lamp = ready()
                if name != "nothing":
                    upload(lamp, old)
                    lamp.tuya(val(CUE_SAVE, 0))
                before(lamp)
                for part in range(4):
                    if part != lost:
                        lamp.tuya((CUE_LOAD, 0, bytes([6 * part]) + b"".join(new[6 * part:6 * part + 6])))
                self.assertEqual(ask(lamp)[CUE_CRC], 0 if lost < 3 else zlib.crc32(b"".join(new[:18])), "%s, part %d lost" % (name, lost))
                if lost < 3:
                    self.assertNotEqual(lamp.tuya(enum(CUE_RUN, 1)), 0)
                    self.assertEqual(ask(lamp)[ERROR], bytes([INCOMPLETE, 0, 6 * lost, 0]))
                    self.assertNotEqual(lamp.tuya(val(CUE_SAVE, 0)), 0)
                    self.assertEqual(ask(lamp)[SLOT_CRCS][:4], b"\0" * 4 if name == "nothing" else zlib.crc32(b"".join(old)).to_bytes(4, "big"))

    def test_joining_late_looks_like_the_others(self):
        show = [step(0, SOLID, 50, 0, 100, 254), step(1000, PULSE, 70, 120, 100, 254), step(2500, level=0, fade=10),
                step(4000, SOLID, 50, 200, 80, 30), step(4200, level=254, fade=30), step(8000, STROBE, 60, 0, 100),
                step(9000, RAINBOW, 80), step(12000, STEADY)]
        first = ready()
        upload(first, show)
        first.tuya(enum(CUE_RUN, 1), group=9)
        t0 = first.now
        first.run(12100)
        for at in (0, 1, 999, 1000, 1700, 3000, 4500, 8400, 10000, 11990):
            late = ready(seed=5)
            upload(late, show)
            late.tuya(val(POSITION, at), enum(CUE_RUN, 3), group=9)
            t1 = late.now
            late.run(12100 - at)
            # both are drawn in steps of 20 ms, but not the same ones: compare with a neighbour to spare
            for ms in range(40, 12000 - at, 130):
                now = late.at(t1 + ms)
                near = [first.at(t0 + at + ms + d) for d in (-20, -10, 0, 10, 20)]
                self.assertTrue(any(close(now, n, 0.03) for n in near), "joined at %d, %d ms later: %s, others %s" % (at, ms, now, near[2]))
            self.assertEqual((late.state.cueRun, late.state.effect), (0, 0))

    def test_joining_leaves_a_lamp_that_is_in_step_alone(self):
        for run, join in ((1, 3), (2, 4)):
            lamp, twin = ready(), ready()
            for l in (lamp, twin):
                upload(l, self.long_show(20))
                l.tuya(enum(CUE_RUN, run), val(DIMMER, 60), group=9)
                l.run(330)
            lamp.tuya(val(POSITION, 900), val(DIMMER, 10), enum(CUE_RUN, join), group=9)
            for l in (lamp, twin):
                l.run(1000)
            self.assertEqual(curve(lamp.frames, 4000, lamp.now), curve(twin.frames, 4000, twin.now))

    def test_joining_a_loop(self):
        show = [step(0, SOLID, 50, 0, 100, 254), step(1000, hue=120), step(2000, hue=240), step(3000)]
        lamp = ready()
        upload(lamp, show)
        lamp.tuya(val(POSITION, 3000 * 7 + 1500), enum(CUE_RUN, 4), group=9)
        lamp.run(100)
        self.assertGreater(lamp.leds[1], 0.9)
        lamp.run(500)
        self.assertGreater(lamp.leds[2], 0.9)
        lamp.run(1000)
        self.assertGreater(lamp.leds[0], 0.9)

    def test_only_a_start_or_a_stop_replaces_a_waiting_start(self):
        def waiting():
            lamp = ready()
            upload(lamp, [step(0, SOLID, 50, 0, 100, 254), step(5000, STEADY)])
            lamp.tuya(val(DELAY, 1000), enum(CUE_RUN, 1), group=9)
            lamp.run(300)
            return lamp
        for other in ([val(DIMMER, 90)], [val(HUE, 0)], [val(SPEED, 3)], [strobe(100, 50)], [val(DELAY, 5000), val(SPEED, 3)],
                      [val(INDEX, 4)], [val(CUE_SAVE, 1)]):
            lamp = waiting()
            lamp.tuya(*other, group=9)
            lamp.run(800)
            self.assertEqual(lamp.state.cueRun, 1, other)
            self.assertGreater(lamp.leds[0], 0.7)
        for other, runs in (([enum(EFFECT, STEADY)], 0), ([enum(CUE_RUN, 0)], 0), ([val(DELAY, 3000), enum(CUE_RUN, 1)], 0),
                            ([enum(EFFECT, PULSE)], 0)):
            lamp = waiting()
            lamp.tuya(*other, group=9)
            lamp.run(1500)
            self.assertEqual(lamp.state.cueRun, runs, other)

    def test_a_stop_also_drops_waiting_settings(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), group=9)
        lamp.tuya(val(DELAY, 500), strobe(5000, 60), group=9)
        lamp.run(100)
        lamp.tuya(enum(EFFECT, STEADY), group=9)
        lamp.run(1000)
        self.assertEqual({v[0] for t, v in lamp.frames if t > lamp.now - 900}, set())


class Colours(Case):
    def test_a_colour_change_fades(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        lamp.tuya(val(COLOUR_FADE, 2000), group=9)
        lamp.run(50)
        lamp.forget()
        lamp.tuya(val(HUE, 240), group=9)
        lamp.run(2100)
        self.assertNoJump(lamp.frames, 0.025)
        self.assertEqual(max(v[1] for _, v in lamp.frames), 0, "the short way from red to blue is not over green")
        self.assertGreater(lamp.at(lamp.now - 1100)[0], 0.8)
        self.assertGreater(lamp.leds[2], 0.99)
        lamp.forget()
        lamp.tuya(val(SAT, 0), group=9)              # to white: the hue stays out of it
        lamp.run(1000)
        r, g, b = lamp.leds[:3]
        self.assertAlmostEqual(r, g, delta=0.02)
        self.assertAlmostEqual(r, 0.5, delta=0.02)
        lamp.run(1100)
        lamp.tuya(val(HUE, 120), val(SAT, 100), group=9)   # and from white straight to green
        lamp.run(1000)
        r, g, b = lamp.leds[:3]
        self.assertAlmostEqual(r, b, delta=0.02)
        self.assertGreater(g, 0.99)

    def test_a_colour_change_in_the_middle_of_one(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(COLOUR_FADE, 1000), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        rng = random.Random(1)
        lamp.run(50)
        lamp.forget()
        for _ in range(60):
            lamp.tuya(val(HUE, rng.randrange(360)), val(SAT, rng.randrange(101)), group=9)
            lamp.run(rng.randrange(20, 1300))
        self.assertNoJump(lamp.frames, 0.08)

    def test_steps_fade_colour_too(self):
        lamp = ready()
        upload(lamp, [put(0, COLOUR_FADE, 500), step(0, SOLID, 50, 0, 100, 254), step(1000, hue=120), step(2000, hue=0), step(3000, STEADY)])
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        lamp.run(900)
        lamp.forget()
        lamp.run(2000)
        self.assertNoJump(lamp.frames, 0.1)
        self.assertGreater(max(v[1] for _, v in lamp.frames), 0.99)

    def test_effects_that_keep_the_colour(self):
        for effect in (CHASE, COLOR_STEP, SNOW, WAVE):
            lamp = ready()
            lamp.tuya(enum(EFFECT, effect), val(STYLE, KEEP_COLOUR), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), val(SPEED, 80), group=9)
            lamp.run(100)
            lamp.forget()
            lamp.run(9000)
            red = [v[0] for _, v in lamp.frames]
            self.assertEqual({v[1:] for _, v in lamp.frames}, {(0, 0, 0, 0)}, "effect %d" % effect)
            self.assertGreater(max(red), 0.8)
            self.assertLess(min(red), 0.5)
            lamp.tuya(val(STYLE, 0), group=9)
            lamp.run(6000)
            self.assertGreater(max(sum(v[1:]) for _, v in lamp.frames), 0.5, "without the switch it is as it was")

    def test_a_chase_in_one_colour(self):
        lamps = [ready(index=i) for i in range(6)]
        for lamp in lamps:
            lamp.tuya(enum(EFFECT, CHASE), val(STYLE, KEEP_COLOUR), val(SPREAD, 60), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254),
                      val(SPEED, 100), group=9)
            lamp.run(4100)
        start = lamps[0].now - 4000
        lit = [len([1 for l in lamps if l.at(t)[0] > 0.2]) for t in range(start, start + 4000, 100)]
        self.assertTrue(all(1 <= n <= 2 for n in lit), lit)

    def test_white_from_the_white_leds(self):
        lamp = ready(mireds=300)
        own = lamp.leds
        lamp.tuya(enum(EFFECT, SOLID), val(SAT, 0), val(HUE, 0), val(SHOWLEVEL, 254), group=9)
        self.assertShows(lamp, (TOP, TOP, TOP, 0, 0))
        lamp.tuya(val(STYLE, BRIGHT), group=9)
        self.assertShows(lamp, (0, 0, 0, TOP, 0))
        lamp.tuya(val(HUE, 360), val(SHOWLEVEL, 255), group=9)     # as the lamp itself
        self.assertShows(lamp, own, 0.02)
        lamp.tuya(val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        self.assertShows(lamp, (TOP, 0, 0, 0, 0))

    def test_settings_a_step_can_make(self):
        lamp = ready(index=3)
        upload(lamp, [put(0, PHASE, 90), put(0, SPREAD, 20), put(0, DENSITY, 33), put(0, TAKEOVER, 1), step(0, SOLID, 50, 0, 100, 254),
                      put(200, DURATION, 700), put(300, STYLE, 2), put(5000, OVERLAY, 50 << 16 | 300)])
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        lamp.run(400)
        now = ask(lamp)
        self.assertEqual([now[k] for k in (PHASE, SPREAD, DENSITY, TAKEOVER, DURATION, STYLE)], [90, 20, 33, 1, 700, 2])
        lamp.run(500)
        self.assertEqual((lamp.state.effect, lamp.state.cueRun), (0, 1), "a duration ends the effect, not the list")
        lamp.forget()
        lamp.run(4500)
        self.assertGreater(len(flashes(lamp.frames)), 1)

    def test_an_explosion_ends_on_the_white_leds(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, EXPLODE), val(SPEED, 100), group=9)
        lamp.run(200)
        self.assertGreater(lamp.leds[0], 0.2)
        lamp.run(300)
        self.assertShows(lamp, (0, 0, 0, 1, 1))


class Answers(Case):
    def refused(self, lamp, *points):
        since = lamp.now
        status = lamp.tuya(*points)
        lamp.run(1100)
        got = [r for r in reports(lamp, since) if ERROR in r]
        return status, tuple(got[-1][ERROR]) if got else None

    def test_every_reason(self):
        lamp = ready()
        INVALID = 0x87
        self.assertEqual(self.refused(lamp, val(SPEED, 101)), (INVALID, (VALUE, SPEED, 0, 0)))
        self.assertEqual(self.refused(lamp, val(0x6D, 1)), (INVALID, (UNKNOWN, 0x6D, 0, 0)))
        self.assertEqual(self.refused(lamp, (SPEED, 2, b"")), (0x80, (MALFORMED, SPEED, 0, 0)))
        self.assertEqual(self.refused(lamp, enum(CUE_RUN, 1)), (INVALID, (INCOMPLETE, 0, 0, 0)))
        self.assertEqual(self.refused(lamp, val(CUE_RECALL, 3)), (INVALID, (SLOT_EMPTY, 0, 3, 0)))
        self.assertEqual(self.refused(lamp, (CUE_LOAD, 0, b"\x07" + step(0) + step(0, 99))), (INVALID, (CUE, CUE_LOAD, 8, 0)))
        show = [step(100 * i, SOLID) for i in range(20)]
        lamp.tuya((CUE_LOAD, 0, b"\0" + b"".join(show[:6])))
        lamp.tuya((CUE_LOAD, 0, b"\x0c" + b"".join(show[12:18])))      # 6 to 11 got lost
        self.assertEqual(self.refused(lamp, enum(CUE_RUN, 1)), (INVALID, (INCOMPLETE, 0, 6, 0)))
        self.assertEqual(self.refused(lamp, val(CUE_SAVE, 0)), (INVALID, (INCOMPLETE, 0, 6, 0)))
        self.assertEqual(ask(lamp)[CUE_CRC], 0, "no checksum of a list with a hole")
        self.assertEqual(self.refused(lamp, val(SPEED, 50)), (0, (NONE, 0, 0, 0)), "and all is well again")
        since = lamp.now
        lamp.tuya(val(SPEED, 51))
        lamp.run(1100)
        self.assertEqual([ERROR in r for r in reports(lamp, since)], [False], "nothing new, no second report")

    def test_a_refused_frame_changes_nothing(self):
        lamp = ready()
        lamp.tuya(enum(EFFECT, SOLID), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), group=9)
        before = ask(lamp)
        leds = lamp.leds
        for bad in ([val(HUE, 100), val(SPEED, 101)], [val(HUE, 100), enum(CUE_RUN, 1)], [val(HUE, 100), val(CUE_RECALL, 1), enum(EFFECT, 1)],
                    [val(DIMMER, 5), val(CUE_SAVE, 1)]):
            self.assertNotEqual(lamp.tuya(*bad), 0)
            now = ask(lamp)
            now.pop(ERROR), before.pop(ERROR, None)
            self.assertEqual(now, before)
            self.assertShows(lamp, leds)

    def test_a_group_is_never_answered(self):
        lamp = ready()
        lamp.tuya(val(SPEED, 50))
        lamp.run(1100)
        n = len(reports(lamp))
        for points in ([val(SPEED, 101)], [enum(CUE_RUN, 1)], [enum(EFFECT, SOLID), val(DURATION, 300)], [val(DIMMER, 40)]):
            lamp.tuya(*points, group=9)
            lamp.run(2500)
        self.assertEqual(len(reports(lamp)), n)
        self.assertEqual(ask(lamp)[ERROR][0], INCOMPLETE, "but it can be asked")

    def test_a_group_that_is_asked_answers_one_by_one(self):
        times = set()
        for seed in range(1, 9):
            lamp = ready(seed=seed)
            since = lamp.now
            lamp.command(TUYA, 3, group=9)
            self.assertEqual(reports(lamp, since), [])
            lamp.run(2100)
            self.assertEqual(len(reports(lamp, since)), 3)
            times.add([ms for ms, c, d in lamp.sent if c == TUYA and d[2] == 2][-1] - since)
        self.assertGreater(len(times), 6)
        self.assertGreater(max(times) - min(times), 500)

    def test_the_end_of_a_show_is_told(self):
        lamp = ready()
        upload(lamp, [step(0, SOLID), step(2000, STEADY)])
        lamp.tuya(enum(CUE_RUN, 1))
        lamp.run(1500)
        since = lamp.now
        lamp.run(2000)
        self.assertEqual([(r[EFFECT], r[CUE_RUN]) for r in reports(lamp, since) if EFFECT in r], [(0, 0)])


class PowerCut(Case):
    def test_at_every_step_of_saving_a_show(self):
        """The old show or the new one, never something else, and all the other settings."""
        old, new = [step(100 * i, SOLID, hue=i) for i in range(40)], [step(50 * i, PULSE, hue=i) for i in range(64)]
        crc = {zlib.crc32(b"".join(s)) for s in (old, new)}
        lamp = ready(index=11, level=123, mireds=222)
        for slot in range(4):
            upload(lamp, old)
            lamp.tuya(val(CUE_SAVE, slot))
        lamp.run(2000)
        lamp.power_off()
        flash = lamp.flash
        # how long is it: count the operations of an undisturbed save, on nearly full pages
        ends = set()
        budget = 0
        while True:
            l = Lamp(flash)
            l.power_on()
            l.run(3000)
            upload(l, new)
            before = l._int("sim_flashOps")
            l._int("sim_flashBudget", budget, ctypes.c_long)
            l.expect_faults = True
            l.tuya(val(CUE_SAVE, 1))
            done = not l.dead
            l.power_off()
            l.expect_faults = False
            l.power_on()
            l.run(3000)
            now = ask(l)
            crcs = [int.from_bytes(now[SLOT_CRCS][4 * i:4 * i + 4], "big") for i in range(4)]
            self.assertIn(crcs[1], crc, "cut after %d operations" % budget)
            self.assertEqual([crcs[i] for i in (0, 2, 3)], [zlib.crc32(b"".join(old))] * 3, budget)
            self.assertEqual((now[INDEX], l.state.level, l.state.mireds), (11, 123, 222), budget)
            ends.add(crcs[1])
            l.power_off()
            if done:
                break
            budget += 1
        self.assertGreater(budget, 5)
        self.assertEqual(ends, crc)


class Anything(Case):
    def test_random_frames(self):
        """No crash, no leak, and one stop always gives the lamp back."""
        for run in range(60):
            rng = random.Random(run)
            lamp = ready(index=rng.randrange(19), seed=run + 1)
            idle, own = lamp.state.timers, lamp.leds
            for _ in range(40):
                what = rng.randrange(8)
                if what == 0:
                    upload(lamp, [rng.choice([step(rng.randrange(3000), rng.choice([KEEP] + list(range(15))), rng.randrange(101), rng.randrange(400),
                                                   rng.randrange(101), rng.randrange(256), rng.randrange(20)),
                                              put(rng.randrange(3000), rng.choice([STYLE, COLOUR_FADE, TAKEOVER, DENSITY]), rng.randrange(2)),
                                              restart(rng.randrange(3000)), go_on(rng.randrange(3000), rng.randrange(4)),
                                              draw(rng.randrange(3000), 0, 18, 3, 9, rng.randrange(256), rng.randrange(1, 9))])
                                  for _ in range(rng.randrange(1, 65))])
                elif what == 1:
                    lamp.receive(TUYA, bytes([0x11, 1, 0]) + bytes(rng.randrange(256) for _ in range(rng.randrange(40))), group=9)
                else:
                    points = []
                    for dp, top in rng.sample([(EFFECT, 14), (SPEED, 100), (PHASE, 359), (HUE, 400), (SAT, 100), (SPREAD, 359), (SHOWLEVEL, 255),
                                               (FADE, 3000), (DELAY, 900), (DURATION, 4000), (TAKEOVER, 1), (DENSITY, 100), (CUE_RUN, 4),
                                               (CUE_SAVE, 3), (CUE_RECALL, 3), (CUE_ERASE, 3), (OVERLAY, 0x64640FFF), (DIMMER, 100), (SEED, 0xFFFFFFFF),
                                               (POSITION, 5000), (COLOUR_FADE, 2000), (STYLE, 3)], rng.randrange(1, 6)):
                        points.append(val(dp, rng.randint(1 if dp == SPEED else 0, top)))
                    lamp.tuya(*points, group=rng.choice([0, 9]))
                if rng.randrange(6) == 0:
                    rng.choice([lamp.on, lamp.off, lambda: lamp.level(rng.randrange(2, 255), 5), lambda: lamp.ct(rng.randrange(153, 500), 5)])()
                lamp.run(rng.randrange(700))
            lamp.tuya(enum(EFFECT, STEADY), group=9)
            lamp.ct(300)
            lamp.level(200)
            lamp.run(3000)
            self.assertShows(lamp, own, msg="run %d" % run)
            self.assertEqual(lamp.state.timers, idle, "run %d: %r" % (run, lamp.state))


if __name__ == "__main__":
    unittest.main()
