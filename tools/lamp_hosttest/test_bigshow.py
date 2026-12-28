#!/usr/bin/env python3
"""Build 50: lists of 900 steps, sixteen stored ones, shows longer than a minute, and shows that go on from one stored
list to the next. The real engine, message handler and flash store on the pretend lamp."""
import ctypes
import os
import random
import unittest
import zlib

from lamp import TUYA, Lamp, close, enum, val
from test_ota import Hub, app
from test_show import (CHASE, CUE, CUE_COUNT, CUE_CRC, CUE_ERASE, CUE_LOAD, CUE_LOAD16, CUE_RECALL, CUE_RUN, CUE_SAVE, CUE_SLOTS, Case,
                       DELAY, EFFECT, ERROR, HUE, INCOMPLETE, INDEX, KEEP, NONE, OVERLAY, POSITION, PULSE, RAINBOW, SAT, SHOWLEVEL,
                       SLOT_CRCS, SLOT_EMPTY, SOLID, SPEED, STEADY, STROBE, TAKEOVER, VALUE, ask, draw, go_on, put, ready, reports, restart,
                       step, upload)

MOST, SLOTS = 900, 16
STORE, PLACE, PLACES, SETTINGS = 0xB6000, 0x2000, 17, 0xD8000
APP_MODULE = 6


def crc(steps):
    return zlib.crc32(b"".join(steps))


def slot_crcs(lamp):
    raw = ask(lamp)[SLOT_CRCS]
    return [int.from_bytes(raw[i:i + 4], "big") for i in range(0, len(raw), 4)]


def store(lamp, slot, steps):
    upload(lamp, steps)
    assert lamp.tuya(val(CUE_SAVE, slot)) == 0


def some(n, seed=0, every=70):
    """A list of n steps that all differ."""
    rng = random.Random(seed * 1000 + n)
    return [step(every * i % 60000, rng.choice([KEEP, SOLID, PULSE]), rng.randrange(101), rng.randrange(400)) for i in range(n)]


def red(level=254):
    return step(0, SOLID, 50, 0, 100, level)


def wheel(lamp):
    """Which of red, green and blue a lamp shows."""
    return "RGB"[max(range(3), key=lambda i: lamp.leds[i])] if max(lamp.leds[:3]) > 0.3 else "-"


class LongLists(Case):
    def test_nine_hundred_steps(self):
        lamp = ready()
        hues = [(i * 120) % 360 for i in range(MOST)]
        show = [red()] + [step(70 * i, hue=hues[i]) for i in range(1, MOST - 1)] + [step(70 * (MOST - 1), STEADY)]
        upload(lamp, show)
        self.assertEqual((ask(lamp)[CUE_COUNT], ask(lamp)[CUE_CRC]), (MOST, crc(show)))
        own = ready().leds
        lamp.forget()
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        start = lamp.now
        lamp.run(70 * MOST + 100)
        for i in list(range(0, MOST - 1, 7)) + [255, 256, 257, MOST - 2]:
            v = lamp.at(start + 70 * i + 45)
            self.assertGreater(v[hues[i] // 120], 0.9, "step %d: %s" % (i, v))
        self.assertShows(lamp, own)
        self.assertEqual(lamp.state.cueRun, 0)

    def test_one_more_is_refused(self):
        lamp = ready()
        self.assertEqual(lamp.tuya((CUE_LOAD16, 0, (MOST - 1).to_bytes(2, "big") + step(0))), 0)
        for start, n in ((MOST, 1), (MOST - 1, 2), (65535, 1), (0xFFFF, 7)):
            self.assertNotEqual(lamp.tuya((CUE_LOAD16, 0, start.to_bytes(2, "big") + step(0) * n)), 0, (start, n))
        for raw in (b"", b"\0", b"\0\0", b"\0\0" + step(0)[:-1], b"\0" + step(0)):
            self.assertNotEqual(lamp.tuya((CUE_LOAD16, 0, raw)), 0, raw)

    def test_both_ways_to_upload_make_one_list(self):
        lamp = ready()
        show = some(300)
        for i in range(0, 252, 7):
            lamp.tuya((CUE_LOAD, 0, bytes([i]) + b"".join(show[i:i + 7])))
        for i in range(252, 300, 6):
            lamp.tuya((CUE_LOAD16, 0, i.to_bytes(2, "big") + b"".join(show[i:i + 6])))
        self.assertEqual(ask(lamp)[CUE_CRC], crc(show))

    def test_a_hole_anywhere_is_named(self):
        show = some(MOST)
        for lost in (0, 252, 259, 511, 700, 896):
            lamp = ready()
            upload(lamp, some(MOST, 5))                  # an older one: it must not fill the hole
            lamp.tuya(enum(CUE_RUN, 1))
            first = 7 * (lost // 7)
            for i in range(0, MOST, 7):
                if i != first:
                    lamp.tuya((CUE_LOAD16, 0, i.to_bytes(2, "big") + b"".join(show[i:i + 7])))
            if lost == 896:                              # the end is missing: a complete list, but not this one
                self.assertEqual(ask(lamp)[CUE_COUNT], 896)
                self.assertNotEqual(ask(lamp)[CUE_CRC], crc(show))
                continue
            self.assertNotEqual(lamp.tuya(enum(CUE_RUN, 1)), 0)
            got = ask(lamp)
            self.assertEqual((got[ERROR], got[CUE_CRC]), (bytes([INCOMPLETE, 0, first & 255, first >> 8]), 0))
            if first:
                lamp.tuya((CUE_LOAD16, 0, first.to_bytes(2, "big") + b"".join(show[first:first + 7])))
            else:                                        # the first part always begins a new list
                upload(lamp, show)
            self.assertEqual(ask(lamp)[CUE_CRC], crc(show))

    def test_a_bad_step_is_named(self):
        lamp = ready()
        self.assertNotEqual(lamp.tuya((CUE_LOAD16, 0, (700).to_bytes(2, "big") + step(0) + step(0, 99))), 0)
        self.assertEqual(ask(lamp)[ERROR], bytes([CUE, CUE_LOAD16, 701 & 255, 701 >> 8]))
        for bad in (bytes([0, 0, 0xFC, 0, 0, 0, 0, 1, 0]), bytes([0, 0, 0xFC, 2, 0, 0, 0, 0, 0]), go_on(0, SLOTS),
                    bytes([0, 0, 0xFC, 1, 0, 0, 1, 1, 0]), bytes([0, 0, 0xFC, 1, 0, 0, 0, 1, 1]), bytes([0, 0, 0xFB]) + bytes(6)):
            self.assertNotEqual(lamp.tuya((CUE_LOAD, 0, b"\0" + bad)), 0, bad.hex())
            self.assertEqual(ask(lamp)[ERROR][0], CUE)


class Store(Case):
    def test_all_sixteen_full(self):
        lamp = ready(index=3)
        shows = [some(MOST, slot) for slot in range(SLOTS)]
        for slot in range(SLOTS):
            store(lamp, slot, shows[slot])
        crcs = [crc(s) for s in shows]
        for again in range(2):
            self.assertEqual((slot_crcs(lamp), ask(lamp)[CUE_SLOTS]), (crcs, 0xFFFF))
            for slot in (15, 7, 0):
                self.assertEqual(lamp.tuya(val(CUE_RECALL, slot)), 0)
                self.assertEqual((ask(lamp)[CUE_CRC], ask(lamp)[CUE_COUNT]), (crcs[slot], MOST))
            lamp.cycle(2500)
            self.assertEqual(ask(lamp)[CUE_CRC], crcs[0], "slot 0 comes back by itself")
        # and each of them can be replaced, over and over, without a scratch on the others
        rng = random.Random(4)
        for turn in range(60):
            slot = rng.randrange(SLOTS)
            shows[slot] = some(1 + (turn * 97) % MOST, 100 + turn)
            store(lamp, slot, shows[slot])
            if turn % 6 == 5:
                self.assertEqual(slot_crcs(lamp), [crc(s) for s in shows])
                lamp.cycle(2500)                          # now it reads them all again
                self.assertEqual((slot_crcs(lamp), ask(lamp)[INDEX]), ([crc(s) for s in shows], 3))

    def test_every_length_that_could_matter(self):
        lamp = ready()
        for n in (1, 2, 24, 25, 28, 29, 30, 451, 452, 453, 480, 481, 899, 900, 3):     # ends of pages, of the first sector, of the place
            show = some(n)
            store(lamp, 9, show)
            lamp.tuya((CUE_LOAD, 0, b"\0" + step(0)))    # something else in the list
            self.assertEqual(lamp.tuya(val(CUE_RECALL, 9)), 0)
            self.assertEqual((ask(lamp)[CUE_CRC], ask(lamp)[CUE_COUNT]), (crc(show), n))
            lamp.cycle(2500)
            self.assertEqual(slot_crcs(lamp)[9], crc(show))

    def test_it_writes_nowhere_else(self):
        lamp = ready()
        for slot in range(SLOTS):
            store(lamp, slot, some(MOST, slot))
        lamp.run(5000)
        before = lamp.flash_now()
        for turn in range(40):
            store(lamp, turn % SLOTS, some(1 + turn * 22, turn))
            lamp.tuya(val(CUE_ERASE, (turn * 7) % SLOTS))
        after = lamp.flash_now()
        self.assertEqual(before[:STORE], after[:STORE])
        self.assertEqual(before[SETTINGS:], after[SETTINGS:], "stored shows are no settings any more")

    def test_places_take_turns(self):
        lamp = ready()
        seen = []
        for turn in range(2 * PLACES):
            before = lamp.flash_now()[STORE:SETTINGS]
            store(lamp, 4, some(10, turn))
            after = lamp.flash_now()[STORE:SETTINGS]
            seen.append([p for p in range(PLACES) if before[p * PLACE + 32:(p + 1) * PLACE] != after[p * PLACE + 32:(p + 1) * PLACE]][0])
        self.assertEqual(sorted(seen[:PLACES]), list(range(PLACES)), "one after the other, so that none wears out first")
        self.assertEqual(seen[:PLACES], seen[PLACES:])

    def test_emptying_a_slot(self):
        lamp = ready()
        shows = [some(20, s) for s in range(3)]
        for slot in range(3):
            store(lamp, slot, shows[slot])
        self.assertEqual(lamp.tuya(val(CUE_ERASE, 1)), 0)
        want = [crc(shows[0]), 0, crc(shows[2])] + [0] * 13
        self.assertEqual((slot_crcs(lamp), ask(lamp)[CUE_SLOTS]), (want, 0b101))
        self.assertNotEqual(lamp.tuya(val(CUE_RECALL, 1)), 0)
        self.assertEqual(ask(lamp)[ERROR], bytes([SLOT_EMPTY, 0, 1, 0]))
        self.assertEqual(lamp.tuya(val(CUE_ERASE, 1)), 0, "an empty one may be emptied")
        self.assertEqual(lamp.tuya(val(CUE_ERASE, 0), group=9), None)
        lamp.cycle(2500)
        want[0] = 0
        self.assertEqual((slot_crcs(lamp), ask(lamp)[CUE_COUNT]), (want, 0))
        for both in ([val(CUE_ERASE, 1), val(CUE_SAVE, 1)], [val(CUE_ERASE, 1), val(CUE_RECALL, 2)], [val(CUE_ERASE, SLOTS)],
                     [val(CUE_SAVE, SLOTS)], [val(CUE_RECALL, SLOTS)]):
            self.assertNotEqual(lamp.tuya(*both), 0)
            self.assertEqual(ask(lamp)[ERROR][0], VALUE)

    def test_a_damaged_show_is_not_there(self):
        lamp = ready()
        show = some(600)
        for slot in (0, 5):
            store(lamp, slot, show)
        lamp.power_off()
        flash = bytearray(lamp.flash)
        at = [i for i in range(PLACES) if flash[STORE + i * PLACE:STORE + i * PLACE + 4] == b"SHOW"]
        self.assertEqual(len(at), 2)
        for where in (32, 33 + 9 * 455, 31 + 9 * 600, 4, 8, 10, 12, 16):       # its first, middle and last byte, and the header
            hurt = bytearray(flash)
            hurt[STORE + at[1] * PLACE + where] ^= 0x10
            l = Lamp(hurt)
            l.power_on()
            l.run(2500)
            self.assertEqual(slot_crcs(l), [crc(show)] + [0] * 15, where)
            self.assertNotEqual(l.tuya(val(CUE_RECALL, 5)), 0)
            store(l, 5, show)                             # and can be stored again
            self.assertEqual(slot_crcs(l)[5], crc(show))
            l.power_off()

    def test_rubbish_in_the_flash_is_no_show(self):
        for fill in (b"\0", b"\xff", b"SHOW", None):
            lamp = ready()
            lamp.power_off()
            flash = bytearray(lamp.flash)
            size = SETTINGS - STORE
            flash[STORE:SETTINGS] = random.Random(3).randbytes(size) if fill is None else fill * (size // len(fill))
            l = Lamp(flash)
            l.power_on()
            l.run(2500)
            self.assertEqual((slot_crcs(l), ask(l)[CUE_SLOTS]), ([0] * SLOTS, 0))
            store(l, 0, some(MOST))
            l.cycle(2500)
            self.assertEqual(slot_crcs(l)[0], crc(some(MOST)))

    def test_flash_that_does_not_take_a_show(self):
        """A place with a bit that is stuck at 0 is passed over; the show lands in the next."""
        lamp = ready()
        show = some(300)
        lamp._int("sim_flashStuck", STORE + 2000)
        lamp.expect_faults = True
        store(lamp, 2, show)
        self.assertEqual(slot_crcs(lamp)[2], crc(show))
        self.assertNotEqual(lamp.flash_now()[STORE:STORE + 4], b"SHOW")
        lamp.cycle(2500)
        self.assertEqual(slot_crcs(lamp)[2], crc(show))

    def test_a_reset_empties_them(self):
        lamp = ready()
        for slot in (0, 3, 15):
            store(lamp, slot, some(50, slot))
        for _ in range(5):                                # five quick power cycles
            lamp.power_off()
            lamp.power_on()
            lamp.run(1000)
        lamp.run(5000)
        self.assertEqual(lamp._int("sim_wiped"), 1)
        lamp.reboot(3000)
        self.assertEqual((slot_crcs(lamp), ask(lamp)[CUE_COUNT]), ([0] * SLOTS, 0))
        lamp.cycle(3000)
        self.assertEqual(slot_crcs(lamp), [0] * SLOTS)


class FromBuild48(Case):
    """The four shows a lamp has among its settings move to their new place."""

    def old_lamp(self, records):
        lamp = ready(index=11, level=123, mireds=222)
        lamp.run(2000)
        for slot, n, room, seed in records:
            show = some(n, seed)
            data = bytes([n]) + b"".join(show) + bytes(9 * (room - n))
            self.assertEqual(len(data), 1 + 9 * room)
            self.assertEqual(lamp.lib.sim_nvWrite(APP_MODULE, 0x75 + slot, len(data), data), 0)
        lamp.power_off()
        return lamp.flash

    def check(self, lamp, want, msg=""):
        got = ask(lamp)
        self.assertEqual((slot_crcs(lamp), got[INDEX], lamp.state.level, lamp.state.mireds), (want + [0] * (SLOTS - 4), 11, 123, 222), msg)
        self.assertEqual(got[CUE_CRC], want[0], msg)

    def test_they_move_once(self):
        flash = self.old_lamp([(0, 41, 64, 1), (1, 10, 32, 2), (2, 64, 64, 3), (3, 32, 32, 4)])
        want = [crc(some(41, 1)), crc(some(10, 2)), crc(some(64, 3)), crc(some(32, 4))]
        lamp = Lamp(flash)
        lamp.power_on()
        self.assertGreater(lamp.light, 0.05, "the light comes first")
        lamp.run(2500)
        self.check(lamp, want)
        erases = lamp._int("sim_erases")
        lamp.cycle(2500)
        self.check(lamp, want)
        self.assertLess(lamp._int("sim_erases"), 2, "nothing left to move (%d erases before)" % erases)

    def test_what_an_old_build_stored_later_counts(self):
        """Back to build 48, another show stored there, and to this build again."""
        lamp = Lamp(self.old_lamp([(0, 41, 64, 1)]))
        lamp.power_on()
        lamp.run(2500)
        store(lamp, 1, some(700))
        show = some(20, 9)
        data = bytes([20]) + b"".join(show) + bytes(9 * 12)
        lamp.lib.sim_nvWrite(APP_MODULE, 0x75, len(data), data)
        lamp.cycle(2500)
        self.check(lamp, [crc(show), crc(some(700)), 0, 0])

    def test_of_two_lengths_the_long_one_counts(self):
        lamp = Lamp(self.old_lamp([(2, 40, 64, 1), (2, 5, 32, 2)]))
        lamp.power_on()
        lamp.run(2500)
        self.check(lamp, [0, 0, crc(some(40, 1)), 0])
        lamp.cycle(2500)
        self.check(lamp, [0, 0, crc(some(40, 1)), 0])

    def test_a_second_copy_does_not_come_back(self):
        """An old build that lost its power right after it had written a show over another left both."""
        lamp = ready(index=11, level=123, mireds=222)
        lamp.run(2000)
        for seed in (1, 2):
            before = lamp.flash_now()
            data = bytes([41]) + b"".join(some(41, seed)) + bytes(9 * 23)
            self.assertEqual(lamp.lib.sim_nvWrite(APP_MODULE, 0x75, len(data), data), 0)
        lamp.power_off()
        flash = bytearray(lamp.flash)
        marks = [i for i in range(SETTINGS, len(flash)) if before[i] == 0x7A and flash[i] == 0x50]
        self.assertEqual(len(marks), 1, "the first one is marked as replaced")
        flash[marks[0]] = 0x7A
        lamp = Lamp(flash)
        lamp.power_on()
        lamp.run(2500)
        self.check(lamp, [crc(some(41, 2)), 0, 0, 0])
        store(lamp, 0, some(700, 3))
        for _ in range(2):
            lamp.cycle(2500)
            self.check(lamp, [crc(some(700, 3)), 0, 0, 0])

    def test_a_power_cut_at_any_moment_of_it(self):
        flash = self.old_lamp([(0, 41, 64, 1), (2, 40, 64, 2), (2, 5, 32, 3), (3, 32, 32, 4)])
        want = [crc(some(41, 1)), 0, crc(some(40, 2)), crc(some(32, 4))]
        lamp = Lamp(flash)
        lamp.power_on()
        ops = lamp._int("sim_flashOps", kind=ctypes.c_long)
        lamp.power_off()
        rng = random.Random(1)
        cuts = set(rng.sample(range(ops), 260)) | set(range(ops - 60, ops + 1))
        for cut in sorted(cuts):
            lamp = Lamp(flash)
            lamp.expect_faults = True
            dead = lamp.power_on(budget=cut)
            self.assertEqual(bool(dead), cut < ops)
            lamp.power_off()
            lamp.expect_faults = False
            lamp.power_on()
            lamp.run(2500)
            self.check(lamp, want, "power gone after %d of %d flash operations" % (cut, ops))
            lamp.power_off()


class PowerCut(Case):
    """The old show or the new one, whenever the power goes, and the others untouched."""

    def cut(self, flash, act, check, cuts):
        lamp = Lamp(flash)
        lamp.power_on()
        lamp.run(2500)
        prepared = act(lamp, None)
        ops = lamp._int("sim_flashOps", kind=ctypes.c_long) - prepared
        lamp.power_off()
        seen = set()
        for at in sorted(cuts(ops)):
            lamp = Lamp(flash)
            lamp.power_on()
            lamp.run(2500)
            lamp.expect_faults = True
            act(lamp, at)
            self.assertEqual(bool(lamp.dead), at < ops)
            lamp.power_off()
            lamp.expect_faults = False
            lamp.power_on()
            lamp.run(2500)
            seen.add(check(lamp, "power gone after %d of %d flash operations" % (at, ops)))
            lamp.power_off()
        return seen

    def full(self):
        lamp = ready(index=11)
        shows = [some(MOST, slot) for slot in range(SLOTS)]
        for slot in range(SLOTS):
            store(lamp, slot, shows[slot])
        lamp.run(2000)
        lamp.power_off()
        return lamp.flash, [crc(s) for s in shows]

    def test_while_a_long_show_is_stored(self):
        flash, was = self.full()
        new = some(MOST, 77)

        def act(lamp, budget):
            upload(lamp, new)
            before = lamp._int("sim_flashOps", kind=ctypes.c_long)
            if budget is not None:
                lamp._int("sim_flashBudget", budget, ctypes.c_long)
            lamp.tuya(val(CUE_SAVE, 6))
            return before

        def check(lamp, msg):
            now = slot_crcs(lamp)
            self.assertEqual(now[:6] + now[7:], was[:6] + was[7:], msg)
            self.assertIn(now[6], (was[6], crc(new)), msg)
            self.assertEqual(ask(lamp)[INDEX], 11, msg)
            return now[6]

        # two sectors, 8100 bytes, then the header (one byte at a time) and the mark on the old one
        rng = random.Random(2)
        seen = self.cut(flash, act, check, lambda ops: {0, 1, 2, 3} | set(rng.sample(range(4, ops - 30), 60)) | set(range(ops - 30, ops + 1)))
        self.assertEqual(seen, {was[6], crc(new)})

    def test_while_a_slot_is_emptied(self):
        flash, was = self.full()

        def act(lamp, budget):
            before = lamp._int("sim_flashOps", kind=ctypes.c_long)
            if budget is not None:
                lamp._int("sim_flashBudget", budget, ctypes.c_long)
            lamp.tuya(val(CUE_ERASE, 6))
            return before

        def check(lamp, msg):
            now = slot_crcs(lamp)
            self.assertEqual(now[:6] + now[7:], was[:6] + was[7:], msg)
            self.assertIn(now[6], (was[6], 0), msg)
            return now[6]

        self.assertEqual(self.cut(flash, act, check, lambda ops: set(range(ops + 1))), {was[6], 0})


    def test_a_replaced_show_never_comes_back(self):
        """The power goes when the new show is there and the old one not yet marked, and again while the slot is
        emptied: the new one or nothing, never the old one."""
        lamp = ready()
        old, new = some(30, 1), some(40, 2)
        for turn in range(PLACES - 1):
            store(lamp, 6, some(3, turn))
        store(lamp, 6, old)                              # in the last place, so the new one lies before it and is met first
        lamp.power_off()
        flash = lamp.flash

        def save(budget):
            lamp = Lamp(flash)
            lamp.power_on()
            lamp.run(2500)
            upload(lamp, new)
            lamp.expect_faults = True
            before = lamp._int("sim_flashOps", kind=ctypes.c_long)
            lamp._int("sim_flashBudget", budget, ctypes.c_long)
            lamp.tuya(val(CUE_SAVE, 6))
            ops = lamp._int("sim_flashOps", kind=ctypes.c_long) - before
            lamp.power_off()
            return ops, lamp.flash
        whole = save(-1)[0]
        both = save(whole - 1)[1]                        # the last thing it does is to mark the old one
        places = [both[a:a + 24] for a in range(STORE, SETTINGS, PLACE) if both[a:a + 4] == b"SHOW"]
        self.assertEqual([p[20:] for p in places if p[20:] != bytes(4)], [b"\xff" * 4] * 2, "both are there")
        for ops in range(0, 6):
            lamp = Lamp(both)
            lamp.power_on()
            lamp.run(2500)
            self.assertEqual(slot_crcs(lamp)[6], crc(new))
            self.assertEqual(ask(lamp)[CUE_SLOTS], 1 << 6)
            lamp.expect_faults = True
            lamp._int("sim_flashBudget", ops, ctypes.c_long)
            lamp.tuya(val(CUE_ERASE, 6))
            lamp.power_off()
            lamp.expect_faults = False
            lamp.power_on()
            lamp.run(2500)
            self.assertIn(slot_crcs(lamp)[6], (crc(new), 0), "%d operations" % ops)
            lamp.power_off()


class Clock(Case):
    def test_five_minutes(self):
        """One colour every 10 s, the clock started anew every 40 s, once in the middle of nothing for two runs of it."""
        show, want = [red()], [(0, "R")]
        base = 0
        for t in range(10000, 300000, 10000):
            if t - base > 60000 or t % 40000 == 0:
                show.append(restart(t - 10000 - base))
                base = t - 10000
            hue = (t // 10000) % 3
            show.append(step(t - base, hue=120 * hue))
            want.append((t, "RGB"[hue]))
        show += [restart(65535), restart(65535), step(10000, STEADY)]
        end = base + 2 * 65535 + 10000
        lamp = ready()
        own = lamp.leds
        upload(lamp, show)
        lamp.tuya(enum(CUE_RUN, 1), group=9)
        start = lamp.now
        lamp.run(end - 100)
        for t, colour in want:
            for at in (t + 30, t + 9970):
                v = lamp.at(start + at)
                self.assertGreater(v["RGB".index(colour)], 0.9, "%d ms: %s" % (at, v))
        self.assertEqual(lamp.state.cueRun, 1)
        lamp.run(140)
        self.assertEqual(lamp.state.cueRun, 0)
        self.assertShows(lamp, own)

    def test_a_long_loop_keeps_its_length(self):
        # 100 s: red, and black from the 70th
        show = [red(), restart(50000), step(20000, level=0), step(50000)]
        lamp = ready()
        upload(lamp, show)
        lamp.tuya(enum(CUE_RUN, 2), group=9)
        start = lamp.now
        lamp.run(1000 * 1000)
        on = [t - start for (_, a), (t, b) in zip(lamp.frames, lamp.frames[1:]) if max(a) < 0.1 < b[0]]
        off = [t - start for (_, a), (t, b) in zip(lamp.frames, lamp.frames[1:]) if a[0] > 0.1 > max(b)]
        self.assertEqual((len(on), len(off)), (9, 10))
        for i, t in enumerate(on):
            self.assertAlmostEqual(t, 100000 * (i + 1), delta=21)
        for i, t in enumerate(off):
            self.assertAlmostEqual(t, 100000 * i + 70000, delta=21)

    def test_the_clock_may_be_the_last_step_of_a_loop(self):
        for show, length in (([red(), step(1000, level=0), restart(3000)], 3000),
                             ([red(), step(1000, level=0), restart(2000), step(0, hue=0), restart(1500)], 3500)):
            lamp = ready()
            upload(lamp, show)
            lamp.tuya(enum(CUE_RUN, 2), group=9)
            start = lamp.now
            lamp.run(10 * length + 500)
            on = [t - start for (_, a), (t, b) in zip(lamp.frames, lamp.frames[1:]) if max(a) < 0.1 < b[0]]
            self.assertEqual(len(on), 10)
            self.assertLessEqual(max(abs(t - length * (i + 1)) for i, t in enumerate(on)), 21)


class Chains(Case):
    def test_a_show_goes_on_by_itself(self):
        """Three lists in slots 4, 9 and 0; the lamps get no message after the start."""
        lamps = [ready(seed=s) for s in (1, 2)]
        for i, lamp in enumerate(lamps):
            store(lamp, 4, [red(), step(1000, hue=120), go_on(2000, 9)])
            filler = [step(100, KEEP)] * (0 if i else MOST - 3)            # one of them has long lists: that must not show
            store(lamp, 9, [step(0, hue=240)] + filler + [step(1500, hue=0), go_on(3000, 0)])
            store(lamp, 0, [step(0, hue=120), step(2000, STEADY)])
            lamp.tuya(val(DELAY, 100), val(CUE_RECALL, 4), enum(CUE_RUN, 1), group=9)
        start = lamps[0].now + 100
        own = ready().leds
        for lamp in lamps:
            lamp.run(7300)
            for at, colour in ((500, 0), (1500, 1), (2100, 2), (3400, 2), (3600, 0), (4900, 0), (5100, 1), (6900, 1)):
                v = lamp.at(start + at)
                self.assertGreater(v[colour], 0.9, "%d ms: %s" % (at, v))
            self.assertShows(lamp, own)
            self.assertEqual((lamp.state.cueRun, lamp.state.effect), (0, 0))
        changes = [[t for t, v in lamp.frames if t > start] for lamp in lamps]
        self.assertEqual(len(changes[0]), len(changes[1]))
        self.assertLessEqual(max(abs(a - b) for a, b in zip(*changes)), 20)

    def test_all_that_a_show_set_goes_with_it(self):
        lamp = ready(index=2)
        store(lamp, 1, [put(0, TAKEOVER, 1), step(0, SOLID, 50, 0, 100, 254), go_on(500, 2)])
        store(lamp, 2, [step(500, hue=240), draw(1000, 2, 2, 1, 1, 0, 9, 60), step(4000, STEADY)])
        lamp.tuya(val(CUE_RECALL, 1), enum(CUE_RUN, 1), val(0x82, 50), group=9)       # the dimmer too
        lamp.run(900)
        self.assertAlmostEqual(lamp.leds[0], 0.249, delta=0.01)
        lamp.level(50)                                    # "hold" still counts
        lamp.run(400)
        self.assertAlmostEqual(lamp.leds[2], 0.249, delta=0.01)
        lamp.run(1000)
        self.assertGreater(max(v[3] for t, v in lamp.frames if t > lamp.now - 900), 0.2, "the strobe of the second list")
        lamp.run(2500)
        self.assertEqual(lamp.state.cueRun, 0)

    def test_round_and_round(self):
        """Two lists that go on to each other are a loop, whichever way it was started."""
        for run in (1, 2):
            lamp = ready()
            store(lamp, 0, [red(), go_on(1000, 1)])
            store(lamp, 1, [step(0, hue=120), go_on(500, 0)])
            lamp.tuya(val(CUE_RECALL, 0), enum(CUE_RUN, run), group=9)
            start = lamp.now
            lamp.run(60100)
            on = [t - start for (_, a), (t, b) in zip(lamp.frames, lamp.frames[1:]) if a[0] < 0.1 < b[0]]
            self.assertLessEqual(max(abs(t - 1500 * (i + (on[0] > 100))) for i, t in enumerate(on)), 21, on[:5])
            self.assertEqual(lamp.state.cueRun, run)
            lamp.tuya(enum(CUE_RUN, 0), group=9)
            lamp.run(100)
            self.assertEqual((lamp.state.cueRun, lamp.state.effect), (0, 0))

    def test_a_loop_repeats_the_last_list(self):
        lamp = ready()
        store(lamp, 0, [red(), go_on(1000, 1)])
        store(lamp, 1, [step(0, hue=120), step(500, hue=240), step(1000)])
        lamp.tuya(val(CUE_RECALL, 0), enum(CUE_RUN, 2), group=9)
        start = lamp.now
        lamp.run(8900)
        for i in range(1, 8):
            self.assertGreater(lamp.at(start + 1000 * i + 250)[1], 0.9)
            self.assertGreater(lamp.at(start + 1000 * i + 750)[2], 0.9)

    def test_an_empty_slot_ends_the_show(self):
        lamp = ready()
        own = lamp.leds
        upload(lamp, [red(), go_on(1000, 5), step(1500, hue=120)])
        lamp.tuya(enum(CUE_RUN, 1))
        lamp.run(900)
        self.assertGreater(lamp.leds[0], 0.9)
        since = lamp.now
        lamp.run(300)
        self.assertShows(lamp, own)
        lamp.run(2000)
        self.assertEqual((lamp.state.cueRun, lamp.state.effect), (0, 0))
        got = {}
        for r in reports(lamp, since):
            got.update(r)
        self.assertEqual((got[CUE_RUN], got[ERROR]), (0, bytes([SLOT_EMPTY, 0, 5, 0])), "and it says so")
        self.assertShows(lamp, own)
        # at the very start it is the same
        upload(lamp, [red(), go_on(0, 5)])
        lamp.tuya(enum(CUE_RUN, 1))
        lamp.run(50)
        self.assertShows(lamp, own)
        self.assertEqual(ask(lamp)[ERROR], bytes([SLOT_EMPTY, 0, 5, 0]))

    def test_a_circle_that_lasts_no_time(self):
        """Nonsense, but the lamp must stay a lamp."""
        lamp = ready()
        own = lamp.leds
        store(lamp, 0, some(MOST - 1)[:1] * (MOST - 1) + [go_on(0, 1)])
        store(lamp, 1, [step(0)] * (MOST - 1) + [go_on(0, 0)])
        lamp.tuya(val(CUE_RECALL, 0), enum(CUE_RUN, 1), group=9)
        lamp.run(3000)
        self.assertEqual(ask(lamp)[CUE_RUN], 1)
        lamp.level(90)                                    # an ordinary command ends it
        lamp.run(200)
        self.assertEqual((lamp.state.cueRun, lamp.state.level), (0, 90))
        lamp.level(200)
        lamp.run(200)
        self.assertShows(lamp, own)

    def test_joining_late_looks_like_the_others(self):
        """Over three lists and two starts of the clock, at any moment."""
        parts = {4: [step(0, SOLID, 50, 0, 100, 254), step(1000, PULSE, 70, 120, 100, 254), restart(2000), step(500, level=0, fade=10),
                     go_on(3000, 9)],
                 9: [step(0, SOLID, 50, 200, 80, 30), step(200, level=254, fade=30), restart(3500), step(1000, STROBE, 60, 0, 100), go_on(2000, 1)],
                 1: [step(0, RAINBOW, 80), step(3000, SOLID, 50, 240, 100, 254), step(4000, STEADY)]}
        total = 5000 + 5500 + 4000

        def lamp(seed):
            l = ready(seed=seed)
            for slot, steps in parts.items():
                store(l, slot, steps)
            return l
        first = lamp(1)
        first.tuya(val(CUE_RECALL, 4), enum(CUE_RUN, 1), group=9)
        t0 = first.now
        first.run(total + 100)
        for at in (0, 1, 999, 1700, 2000, 2700, 4999, 5000, 5100, 6400, 8600, 10499, 10501, 12000, 13800, 14490):
            late = lamp(5)
            late.tuya(val(CUE_RECALL, 4), val(POSITION, at), enum(CUE_RUN, 3), group=9)
            t1 = late.now
            late.run(total + 100 - at)
            for ms in range(60, total - 40 - at, 130):
                now = late.at(t1 + ms)
                near = [first.at(t0 + at + ms + d) for d in (-20, -10, 0, 10, 20)]
                self.assertTrue(any(close(now, n, 0.03) for n in near), "joined at %d, %d ms later: %s, others %s" % (at, ms, now, near[2]))
            self.assertEqual((late.state.cueRun, late.state.effect), (0, 0))

    def test_joining_shows_nothing_of_the_past(self):
        lamp = ready()
        own = lamp.leds
        store(lamp, 1, [red(), go_on(10000, 2)])
        store(lamp, 2, [step(0, hue=120), go_on(10000, 3)])
        store(lamp, 3, [step(0, hue=240), step(60000, STEADY)])
        lamp.run(500)
        lamp.forget()
        start = lamp.now
        lamp.tuya(val(CUE_RECALL, 1), val(POSITION, 25000), enum(CUE_RUN, 3), group=9)
        lamp.run(500)
        seen = [v for t, v in lamp.frames]
        self.assertTrue(all(close(v, own) or v[2] > 0.9 for v in seen), seen)
        self.assertLess([t for t, v in lamp.frames if v[2] > 0.9][0] - start, 100)

    def test_joining_a_loop_after_hours(self):
        lamp = ready()
        # a loop of 100 s
        upload(lamp, [red(), restart(50000), step(10000, hue=120), step(20000, hue=240), step(50000)])
        for at, colour in ((3600000 * 23 + 30000, 0), (100000 * 7 + 65000, 1), (86400000 - 100000 + 80000, 2), (100000 * 3, 0)):
            lamp.tuya(enum(EFFECT, STEADY), group=9)
            lamp.tuya(val(POSITION, at), enum(CUE_RUN, 4), group=9)
            lamp.run(40)
            self.assertGreater(lamp.leds[colour], 0.9, at)
        # a first list that is over, and then a loop that went round many times
        store(lamp, 0, [red(), go_on(5000, 1)])
        store(lamp, 1, [step(0, hue=120), step(1000, hue=240), step(2000)])
        lamp.tuya(enum(EFFECT, STEADY), group=9)
        lamp.forget()
        lamp.tuya(val(CUE_RECALL, 0), val(POSITION, 5000 + 2000 * 5000 + 1500), enum(CUE_RUN, 4), group=9)
        lamp.run(100)
        self.assertGreater(lamp.leds[2], 0.9)
        self.assertNotEqual(lamp.tuya(val(POSITION, 86400001), enum(CUE_RUN, 1)), 0)

    def test_a_chain_across_the_lamps_own_commands(self):
        """Released by a command in the first list: the second must not start."""
        lamp = ready()
        store(lamp, 0, [red(), go_on(1000, 1)])
        store(lamp, 1, [step(0, SOLID, hue=120), step(5000, STEADY)])
        lamp.tuya(val(CUE_RECALL, 0), enum(CUE_RUN, 1), group=9)
        lamp.run(500)
        lamp.level(77)
        lamp.run(3000)
        self.assertEqual((lamp.state.cueRun, lamp.state.effect, lamp.state.level), (0, 0, 77))

    def test_switched_off_under_hold_stays_dark_into_the_next_list(self):
        lamp = ready()
        store(lamp, 0, [put(0, TAKEOVER, 1), red(), go_on(1000, 1)])
        store(lamp, 1, [step(0, SOLID, hue=120), step(5000, STEADY)])
        lamp.tuya(val(CUE_RECALL, 0), enum(CUE_RUN, 1), group=9)
        lamp.run(500)
        lamp.off()
        lamp.run(1200)
        lamp.forget()
        lamp.run(2000)
        self.assertEqual([v for _, v in lamp.frames if max(v)], [])
        lamp.on()
        lamp.run(100)
        self.assertGreater(lamp.leds[1], 0.9)


class Reports(Case):
    def test_they_fit_and_say_everything(self):
        lamp = ready(index=200)
        store(lamp, 15, some(MOST))
        n = lamp._int("sim_sentLen")
        lamp.command(TUYA, 3)
        sent = [d for _, c, d in lamp.sent_from(n) if c == TUYA]
        self.assertEqual(len(sent), 3)
        self.assertLessEqual(max(len(d) for d in sent), 79)
        self.assertEqual(len({d[3:5] for d in sent}), 3, "each has its own number")
        got = ask(lamp)
        self.assertEqual(set(got), {EFFECT, SPEED, 0x70, HUE, SAT, INDEX, 0x74, SHOWLEVEL, 0x78, TAKEOVER, 0x7A, CUE_RUN, CUE_COUNT, CUE_CRC, 0x82,
                                    0x87, 0x88, ERROR, CUE_SLOTS, SLOT_CRCS})
        self.assertEqual((got[CUE_COUNT], got[CUE_SLOTS], got[ERROR], got[INDEX]), (MOST, 0x8000, bytes([NONE, 0, 0, 0]), 200))

    def test_every_answer_says_which_slots_are_full(self):
        """The house writes a setting and takes the answer for proof that the show it is about to start is there."""
        lamp = ready()
        store(lamp, 2, some(5))
        lamp.run(1500)
        since = lamp.now
        lamp.tuya(val(SPEED, 77))
        lamp.run(1500)
        got = reports(lamp, since)
        self.assertEqual(len(got), 1)
        self.assertEqual((got[0][SPEED], got[0][CUE_SLOTS], got[0][CUE_COUNT]), (77, 1 << 2, 5))

    def test_the_third_comes_when_a_slot_changes(self):
        lamp = ready()
        upload(lamp, some(5))
        lamp.run(1200)
        for points, third in (([val(CUE_SAVE, 3)], True), ([val(CUE_RECALL, 3)], False), ([val(SPEED, 3)], False), ([val(CUE_ERASE, 3)], True),
                              ([val(CUE_RECALL, 3)], True)):
            since = lamp.now
            lamp.tuya(*points)
            lamp.run(1200)
            self.assertEqual(any(SLOT_CRCS in r for r in reports(lamp, since)), third, points)


class Crashing(Case):
    def loaded(self, lamp):
        """Did it load the show of slot 0, as a lamp does at the start?"""
        return ask(lamp)[CUE_COUNT] != 0

    def test_a_lamp_that_crashes_again_and_again_starts_without_shows(self):
        """Should a show ever be the cause, the lamp still can be reached and updated."""
        lamp = ready()
        store(lamp, 0, some(MOST))
        lamp.expect_faults = True
        had = []
        for _ in range(8):
            lamp.lib.sim_fault(1)                         # an exception: it restarts
            self.assertTrue(lamp.dead)
            lamp.reboot(300)
            had.append(self.loaded(lamp))
            self.assertEqual(slot_crcs(lamp)[0], crc(some(MOST)), "it does say that it has one")
        self.assertEqual(had, [True] * 4 + [False] * 4)
        lamp.level(100)                                   # and is a lamp all the while
        lamp.run(1000)
        self.assertEqual(lamp.state.level, 100)
        lamp.run(62000)                                   # this start lasts
        lamp.reboot(500)
        self.assertTrue(self.loaded(lamp))
        lamp.cycle(500)
        self.assertTrue(self.loaded(lamp))

    def test_the_store_works_all_the_same(self):
        """It knows where the shows are, though it has not read them."""
        lamp = ready()
        for slot in range(SLOTS):
            store(lamp, slot, some(100, slot))
        want = [crc(some(100, slot)) for slot in range(SLOTS)]
        lamp.expect_faults = True
        for _ in range(5):
            lamp.lib.sim_fault(1)
            lamp.reboot(300)
        self.assertFalse(self.loaded(lamp))
        self.assertEqual(slot_crcs(lamp), want)
        for slot, seed in ((5, 55), (6, 66), (5, 77)):
            store(lamp, slot, some(300, seed))
            want[slot] = crc(some(300, seed))
        lamp.tuya(val(CUE_ERASE, 7))
        want[7] = 0
        self.assertEqual(slot_crcs(lamp), want)
        lamp.tuya(val(CUE_RECALL, 1), enum(CUE_RUN, 1))    # and a show can be started like in any other
        lamp.run(100)
        self.assertEqual(ask(lamp)[CUE_CRC], want[1])
        lamp.run(62000)
        lamp.reboot(500)
        self.assertEqual(slot_crcs(lamp), want)

    def test_a_lamp_that_never_got_to_write_its_restarts_down(self):
        """Right after a conversion there is no count of them, and the watchdog gives no reason."""
        lamp = ready()
        store(lamp, 0, some(9))
        lamp.run(11000)
        self.assertEqual(lamp.lib.nv_flashSingleItemRemove(APP_MODULE, 0x7B, 8), 0)
        lamp.cycle(0)
        had = []
        for _ in range(7):
            lamp.reboot(0)
            had.append(self.loaded(lamp))
            self.assertLess(lamp.now, 1000)
        self.assertEqual(had, [True] * 3 + [False] * 4)

    def test_restarts_that_are_no_crashes_do_not_count(self):
        lamp = ready()
        store(lamp, 0, some(9))
        for _ in range(7):
            lamp.cycle(700)
            lamp.run(3000)
            self.assertTrue(self.loaded(lamp))


class Updates(Case):
    def test_an_update_leaves_them_alone(self):
        """The biggest image the build lets through, down to the last byte before the shows."""
        lamp = ready()
        shows = [some(MOST, s) for s in range(SLOTS)]
        for slot in range(SLOTS):
            store(lamp, slot, shows[slot])
        lamp.run(3000)
        before = lamp.flash_now()[STORE:SETTINGS]
        image = app(STORE - 0x70000 - 62)
        hub = Hub(lamp, image, air=2, up=2)
        self.assertIsNotNone(hub.update())
        self.assertEqual(hub.end, 0)
        self.assertEqual(lamp.flash_now()[STORE:SETTINGS], before)
        self.assertEqual(lamp.flash_now()[0x70000 + 16:0x70000 + len(image)], image[16:])

    def test_a_bigger_one_costs_only_the_shows(self):
        """The build refuses such an image. Should one be sent all the same, the lamp stays a lamp."""
        lamp = ready(index=11)
        for slot in range(SLOTS):
            store(lamp, slot, some(300, slot))
        hub = Hub(lamp, app(0x50000), air=2, up=2)
        self.assertIsNotNone(hub.update())
        self.assertEqual(hub.end, 0)
        lamp.power_off()
        self.assertEqual(lamp.flash[0x70000:0x70000 + 0x50000], app(0x50000))
        lamp.power_on()
        lamp.run(2500)
        left = slot_crcs(lamp)
        self.assertTrue(set(left) <= {0} | {crc(some(300, slot)) for slot in range(SLOTS)})
        self.assertEqual((sum(1 for c in left if c), ask(lamp)[INDEX]), (16 - 6, 11), "it reaches to the middle of the sixth")
        for slot in range(SLOTS):
            store(lamp, slot, some(MOST, slot))
        self.assertEqual(slot_crcs(lamp), [crc(some(MOST, slot)) for slot in range(SLOTS)])

    def test_a_show_goes_on_during_one(self):
        lamp = ready()
        store(lamp, 3, some(MOST))
        hub = Hub(lamp, app(60000), air=6, up=6)
        hub.notify()
        for turn in range(6):
            lamp.tuya(val(CUE_RECALL, 3), enum(CUE_RUN, 2), group=9)
            hub.run(700)
            store(lamp, 4 + turn, some(100 + turn))
            hub.run(300)
        hub.run(600000)
        self.assertEqual((hub.end, lamp.dead), (0, 1))
        self.assertEqual(lamp.flash_now()[0x70000 + 16:0x70000 + 60000], app(60000)[16:])


class Anything(Case):
    def test_random_shows(self):
        """Steps, clocks and jumps at random, stored, erased, recalled, entered anywhere, with power cuts: never a crash,
        and one stop gives the lamp back."""
        for run in range(int(os.environ.get("SHOW_RUNS", 40))):
            rng = random.Random(1000 + run)
            lamp = ready(index=rng.randrange(19), seed=run + 1)
            idle, own = lamp.state.timers, lamp.leds
            stored = {}
            for _ in range(30):
                what = rng.randrange(9)
                if what < 3:
                    steps = [rng.choice([step(rng.randrange(2000), rng.choice([KEEP] + list(range(15))), rng.randrange(101), rng.randrange(400),
                                              rng.randrange(101), rng.randrange(256), rng.randrange(20)),
                                         restart(rng.randrange(3000)), draw(rng.randrange(900), 0, 18, 3, 9, rng.randrange(256), rng.randrange(1, 9))])
                             for _ in range(rng.choice([1, 5, 60, 300, 900]))]
                    if rng.randrange(2):
                        steps[rng.randrange(len(steps))] = go_on(rng.randrange(1500), rng.randrange(SLOTS))
                    upload(lamp, steps)
                    if what:
                        slot = rng.randrange(SLOTS)
                        self.assertEqual(lamp.tuya(val(CUE_SAVE, slot)), 0)
                        stored[slot] = crc(steps)
                elif what == 3:
                    slot = rng.randrange(SLOTS)
                    lamp.tuya(val(CUE_ERASE, slot))
                    stored.pop(slot, None)
                elif what == 4 and rng.randrange(3) == 0:
                    lamp.cycle(rng.randrange(1500, 3000))
                    idle = lamp.state.timers              # one that watches for quick power cycles may be among them now
                else:
                    lamp.tuya(val(CUE_RECALL, rng.choice(list(stored) or [0])), enum(CUE_RUN, rng.randrange(1, 5)),
                              val(POSITION, rng.choice([0, 0, 500, 40000, 86400000])), group=rng.choice([0, 9]))
                lamp.run(rng.randrange(900))
            self.assertEqual({i: c for i, c in enumerate(slot_crcs(lamp)) if c}, stored, "run %d" % run)
            lamp.tuya(enum(EFFECT, STEADY), group=9)
            if run % 3 == 0:
                lamp.cycle(4000)
                idle = lamp.state.timers
                self.assertEqual({i: c for i, c in enumerate(slot_crcs(lamp)) if c}, stored, "run %d, after a power cut" % run)
            lamp.on()
            lamp.ct(300)
            lamp.level(200)
            lamp.run(3000)
            self.assertShows(lamp, own, msg="run %d" % run)
            self.assertLessEqual(lamp.state.timers, idle, "run %d: %r" % (run, lamp.state))


if __name__ == "__main__":
    unittest.main()
