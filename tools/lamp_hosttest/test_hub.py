#!/usr/bin/env python3
"""Wish 4: a lamp the hub cannot reach repairs itself (light/moes_hub.h)."""
import ctypes
import struct
import unittest

from lamp import (LEVEL, ONOFF, TUYA, Lamp, Sent, enum, u16, val)
from test_health import FAULTS, POWER, REASON, STARTS, UPDATE, item, num
from test_ota import SMALL, Hub
from test_show import CUE_RUN, EFFECT, PULSE, SOLID, step, upload

SILENT, UNANSWERED, WAY, AGAIN, OTHER, FORGOT, LEFT, RESTARTS = range(0x16, 0x1E)
HUB_LOST = 0xE5
HUB, NOBODY = 0, 0xFFFE
S, MIN, H = 1000, 60000, 3600000
STARTUP = 0x4003


WORKS, NOT_HEARD, SWALLOWED = 1, 0, 2


def ways(lamp, *near, route=NOBODY):
    """Its neighbours: (address, lqi, cost it reports for hearing us, how the way over it works).
    `route`: the one the library would choose."""
    for i, (addr, lqi, out, works) in enumerate(near):
        (ctypes.c_uint16 * 8).in_dll(lamp.lib, "sim_nearAddr")[i] = addr
        (ctypes.c_uint8 * 8).in_dll(lamp.lib, "sim_nearLqi")[i] = lqi
        (ctypes.c_uint8 * 8).in_dll(lamp.lib, "sim_nearOut")[i] = out
        (ctypes.c_uint8 * 8).in_dll(lamp.lib, "sim_nearWorks")[i] = works
    lamp._int("sim_routeTo", route)
    lamp._int("sim_near", len(near))


GOOD = [(HUB, 200, 1, WORKS), (0x1111, 180, 1, WORKS), (0x2222, 150, 2, WORKS), (0x3333, 250, 0, WORKS)]


def questions(lamp, first=0):
    """Its messages to the hub about on or off: (ms, on, way of the last try, tries)."""
    n = lamp._int("sim_sentLen")
    out = []
    p = ctypes.POINTER(Sent).in_dll(lamp.lib, "sim_sent") if n else None
    for i in range(first, n):
        m = p[i]
        d = bytes(p[i].data[:p[i].len])
        if m.cluster == ONOFF and len(d) == 7 and d[0] == 0x18 and d[2:6] == b"\x0a\x00\x00\x10":
            assert (m.addr, m.addrMode, m.ep) == (0, 2, 1), (m.addr, m.addrMode, m.ep)
            out.append((m.ms, d[6], m.way, m.tries))
    return out


def numbers(lamp):
    """unanswered; back: again, over another way, after forgetting; ways left; restarts"""
    return tuple(num(lamp, a) for a in (UNANSWERED, AGAIN, OTHER, FORGOT, LEFT, RESTARTS))


def path(lamp, first=0):
    return [way for _, _, way, _ in questions(lamp, first)]


def started(near=GOOD, seed=1, on=False, route=0x1111, **kw):
    lamp = Lamp(seed=seed)
    lamp.expect_faults = True
    lamp.power_on()
    ways(lamp, *near, route=route)
    (lamp.on if on else lamp.off)()
    lamp.run(2000)
    return lamp


def until_dead(lamp, hours, hear=False, step=MIN):
    """Let time pass until it restarts. Returns after how many ms, or None. The hub is heard once a minute, or not."""
    begin = lamp.now
    while lamp.now - begin < hours * H:
        if hear:
            lamp.command(0x0004, 0x02, b"\x00", group=77)       # for a group it is not in: anything at all
        if lamp.skim(step):
            return lamp.now - begin
    return None


class Asking(unittest.TestCase):
    def test_every_20_to_28_minutes(self):
        starts, gaps = set(), []
        for seed in range(1, 13):
            lamp = started(seed=seed, on=seed % 2)
            lamp.skim(3 * H)
            q = questions(lamp)
            self.assertTrue(20 * S <= q[0][0] <= 150 * S, q[0])
            self.assertEqual({on for _, on, _, _ in q}, {seed % 2})
            starts.add(q[0][0] // S)
            gaps += [b[0] - a[0] for a, b in zip(q, q[1:])]
            self.assertEqual(numbers(lamp), (0, 0, 0, 0, 0, 0))
            self.assertEqual(num(lamp, WAY), HUB)
            self.assertLess(num(lamp, SILENT), 1712)
        self.assertGreater(len(starts), 8, "a house that gets its power back does not ask all at once")
        self.assertGreaterEqual(min(gaps), 1199 * S)
        self.assertLessEqual(max(gaps), 1713 * S)
        self.assertGreater(max(gaps) - min(gaps), 200 * S)

    def test_silent_counts_seconds(self):
        lamp = started()
        lamp.run(10 * S)
        self.assertIn(num(lamp, SILENT), (11, 12))

    def test_it_does_not_contradict_the_hub(self):
        """Its report crosses a command of the hub: it says it again."""
        lamp = started(on=True)
        while not questions(lamp):
            lamp.run(100)
        n = lamp._int("sim_sentLen")
        lamp.off()
        lamp.run(20 * S)
        self.assertEqual([on for _, on, _, _ in questions(lamp, n)], [0])

    def test_not_in_the_middle_of_a_fade_to_off(self):
        lamp = started(on=True)
        first = None
        while not first:
            lamp.command(LEVEL, 4, bytes([0]) + u16(100))       # ten seconds to off, again and again
            lamp.run(12 * S)
            for t, on, _, _ in questions(lamp):
                self.assertEqual((lamp.state.onOff, on), (0, 0))
                first = t
            lamp.on()
            lamp.run(1)
        self.assertGreater(first, 0)

    def test_only_on_a_network(self):
        lamp = Lamp(joined=False)
        lamp.expect_faults = True
        lamp.power_on()
        lamp.skim(2 * H)
        self.assertEqual(questions(lamp), [])
        lamp._int("sim_joined", 1)
        lamp.skim(150 * S)
        self.assertEqual(len(questions(lamp)), 1)

    def test_an_update_answers_for_itself(self):
        lamp = started()
        hub = Hub(lamp, SMALL)
        lamp._int("sim_mute", ONOFF)        # an answer to a question could not get through
        lamp.skim(20 * MIN)
        self.assertGreater(num(lamp, UNANSWERED), 5)
        self.assertGreater(num(lamp, SILENT), 1000)
        hub.update()
        self.assertEqual(lamp.dead, 1)
        lamp.reboot(2000)
        self.assertEqual(num(lamp, REASON), UPDATE)


class Repairing(unittest.TestCase):
    def test_one_message_lost(self):
        lamp = started()
        lamp._int("sim_undelivered", 1)
        lamp.skim(5 * MIN)
        q = questions(lamp)
        self.assertEqual(len(q), 2)
        self.assertLess(q[1][0] - q[0][0], 20 * S)
        self.assertEqual(numbers(lamp), (1, 1, 0, 0, 0, 0))
        lamp.skim(3 * H)
        self.assertEqual(set(path(lamp)[2:]), {HUB})
        self.assertEqual(numbers(lamp), (1, 1, 0, 0, 0, 0))

    def test_a_poor_straight_way(self):
        """The hub is a neighbour and says that it hears us, but it does not. The library
        goes another way after three failures, and back again after 15 seconds."""
        lamp = started([(HUB, 60, 3, NOT_HEARD)] + GOOD[1:])
        lamp.skim(28 * MIN)
        self.assertEqual([q[2:] for q in questions(lamp)][:1], [(0x1111, 4)])
        lamp.skim(28 * MIN)
        self.assertEqual([q[2:] for q in questions(lamp)][:3], [(0x1111, 4), (0x1111, 4), (0x1111, 1)])
        n = len(questions(lamp))
        self.assertEqual(numbers(lamp), (0, 0, 0, 0, 1, 0))
        lamp.skim(11 * H)
        q = questions(lamp)[n:]
        self.assertGreater(len(q), 20)
        self.assertEqual({x[2:] for x in q}, {(0x1111, 1)})
        lamp.skim(3 * H)
        self.assertEqual((num(lamp, LEFT), num(lamp, FORGOT), num(lamp, RESTARTS)), (2, 0, 0))
        self.assertLessEqual(num(lamp, UNANSWERED), 2)
        self.assertEqual(num(lamp, WAY), 0x1111)

    def test_a_straight_way_that_swallows(self):
        for route in (0x1111, NOBODY):
            lamp = started([(HUB, 60, 3, SWALLOWED)] + GOOD[1:], route=route)
            lamp.skim(5 * MIN)
            q = questions(lamp)
            self.assertEqual(path(lamp), [HUB, HUB, 0x1111])
            self.assertLess(q[2][0] - q[0][0], 40 * S)
            self.assertEqual(numbers(lamp), (2, 0, 1, 0, 1, 0))
            self.assertEqual(num(lamp, WAY), 0x1111)
            # it stays with what works, whatever the hub reports, for twelve hours
            lamp.skim(11.5 * H)
            self.assertGreater(len(path(lamp)), 20)
            self.assertEqual(set(path(lamp)[2:]), {0x1111})
            # then it tries again, and knows what to do
            lamp.skim(2 * H)
            self.assertEqual(numbers(lamp), (4, 0, 2, 0, 2, 0))
            self.assertEqual(num(lamp, WAY), 0x1111)

    def test_the_straight_way_got_better(self):
        lamp = started([(HUB, 60, 3, SWALLOWED)] + GOOD[1:])
        lamp.skim(1 * H)
        ways(lamp, *GOOD, route=0x1111)
        lamp.skim(13 * H)
        self.assertEqual(numbers(lamp), (2, 0, 1, 0, 1, 0))
        self.assertEqual(num(lamp, WAY), HUB)

    def test_now_and_then_a_slow_answer(self):
        """Not twice in a row: no reason to leave."""
        lamp = started()
        near = [list(n) for n in GOOD]
        for i in range(12):
            near[0][3] = NOT_HEARD if i % 2 else WORKS
            ways(lamp, *near, route=0x1111)
            n = len(questions(lamp))
            while len(questions(lamp)) == n:
                lamp.skim(10 * S)
            lamp.skim(10 * S)
        self.assertGreater(sum(t > 2 for _, _, _, t in questions(lamp)), 3)
        self.assertEqual(num(lamp, LEFT), 0)

    def test_the_next_neighbours_are_no_good_either(self):
        for bad in (NOT_HEARD, SWALLOWED):
            lamp = started([(HUB, 60, 3, bad), (0x1111, 180, 1, bad), (0x2222, 150, 2, bad), (0x3333, 250, 0, WORKS)],
                           route=0x2222)
            lamp.skim(5 * MIN)
            q = questions(lamp)
            self.assertIn(path(lamp)[-1], (0x3333,))
            self.assertLessEqual(len(q), 5)
            self.assertLess(q[-1][0] - q[0][0], 80 * S)
            self.assertEqual(numbers(lamp)[1:4], (0, 1, 0))

    def test_a_route_that_leads_nowhere(self):
        """The hub is out of reach, and the neighbour of its route no longer passes anything on."""
        near = [(0x1111, 180, 1, SWALLOWED), (0x2222, 150, 2, WORKS), (0x3333, 120, 1, WORKS)]
        lamp = started(near, route=0x1111)
        lamp.skim(5 * MIN)
        self.assertEqual(path(lamp), [0x1111, 0x1111, 0x2222])
        lamp.lib.nwkRoutingTabEntryDstDel(0)          # the library finds its old route again
        lamp.skim(3 * H)
        self.assertEqual(set(path(lamp)[2:]), {0x2222})
        self.assertEqual(numbers(lamp), (2, 0, 1, 0, 1, 0))

    def test_no_way_known(self):
        lamp = started([(0x1111, 180, 1, WORKS), (0x2222, 150, 2, WORKS)], route=NOBODY)
        lamp.skim(5 * MIN)
        self.assertEqual(path(lamp), [NOBODY, NOBODY, 0x1111])
        self.assertEqual(num(lamp, WAY), 0x1111)

    def test_no_neighbours(self):
        lamp = started([(HUB, 60, 3, NOT_HEARD)], route=NOBODY, on=True)
        lamp.skim(6 * H)
        self.assertEqual(lamp.dead, 0)
        self.assertGreater(num(lamp, UNANSWERED), 30)

    def test_the_hub_was_set_back(self):
        """An older backup: its neighbours, too, drop everything it says as old."""
        lamp = started()
        lamp._int("sim_countersBack", 1)
        lamp.skim(5 * MIN)
        self.assertEqual(numbers(lamp), (5, 0, 0, 1, 3, 0))
        self.assertEqual(lamp._int("sim_announces"), 2 + 1)          # twice after its start, and this
        q = questions(lamp)
        self.assertEqual(len(q), 6)
        self.assertLess(q[-1][0] - q[0][0], 120 * S)
        self.assertEqual(num(lamp, WAY), HUB)
        lamp.skim(3 * H)
        self.assertEqual(set(path(lamp)[5:]), {HUB})


class HubAway(unittest.TestCase):
    def test_for_some_hours(self):
        lamp = started()
        lamp.skim(10 * MIN)
        lamp._int("sim_hubDown", 1)
        self.assertIsNone(until_dead(lamp, 7))
        lamp._int("sim_hubDown", 0)
        n = len(questions(lamp))
        lamp.command(0x0004, 0x02, b"\x00", group=77)         # the first that is heard of it
        lamp.skim(70 * S)
        self.assertEqual(len(path(lamp)[n:]), 1, "it asks at once")
        self.assertIn(num(lamp, UNANSWERED), range(45, 100))
        self.assertLess(num(lamp, SILENT), 70)
        lamp.skim(3 * H)
        self.assertEqual(lamp.dead, 0)
        self.assertEqual(set(path(lamp)[n + 1:]), {HUB}, "no way was at fault")
        self.assertEqual(num(lamp, RESTARTS), 0)

    def test_and_it_comes_back_in_silence(self):
        lamp = started()
        lamp._int("sim_hubDown", 1)
        self.assertIsNone(until_dead(lamp, 5))
        lamp._int("sim_hubDown", 0)
        lamp.skim(11 * MIN)
        self.assertLess(num(lamp, SILENT), 660)
        self.assertEqual(num(lamp, WAY), HUB)

    def test_it_does_not_ask_all_at_once_when_it_is_back(self):
        when = []
        for seed in range(1, 25):
            lamp = started(seed=seed)
            lamp._int("sim_hubDown", 1)
            lamp.skim(1 * H)
            lamp._int("sim_hubDown", 0)
            n = lamp._int("sim_sentLen")
            lamp.command(0x0004, 0x02, b"\x00", group=77)
            begin = lamp.now
            lamp.skim(70 * S)
            when.append((questions(lamp, n)[0][0] - begin) // S)
        self.assertGreater(len(set(when)), 12)
        self.assertLess(max(when), 66)

    def test_a_house_does_not_restart_at_once(self):
        after = []
        for seed in range(1, 25):
            lamp = started(seed=seed)
            lamp._int("sim_hubDown", 1)
            after.append(until_dead(lamp, 13) / H)
        self.assertGreater(min(after), 8)
        self.assertLess(max(after), 12.1)
        self.assertGreater(max(after) - min(after), 2)


class Restarting(unittest.TestCase):
    def test_soon_if_the_hub_is_heard(self):
        after = []
        for seed in range(1, 13):
            lamp = started(seed=seed)
            lamp.write(ONOFF, STARTUP, 0x30, b"\x01")     # comes on when the power does
            lamp.skim(5 * MIN)
            starts = num(lamp, STARTS)
            lamp._int("sim_ill", 1)
            lamp.forget()
            after.append(until_dead(lamp, 3, hear=True) / MIN)
            self.assertEqual(max(sum(v) for _, v in lamp.frames), 0)
            lamp.reboot(30 * S)
            self.assertEqual((num(lamp, REASON), num(lamp, FAULTS)), (HUB_LOST, 0))
            self.assertEqual((num(lamp, STARTS), num(lamp, RESTARTS)), (starts + 1, 1))
            self.assertEqual(lamp._int("sim_announces"), 2)
            self.assertEqual(max(sum(v) for _, v in lamp.frames), 0, "it stays off")
            self.assertEqual(lamp.read(ONOFF, STARTUP), b"\x01")
            ways(lamp, *GOOD, route=0x1111)
            lamp.skim(3 * H)
            self.assertEqual(numbers(lamp), (0, 0, 0, 0, 0, 1))
            lamp.cycle(2 * S)
            self.assertEqual((num(lamp, REASON), num(lamp, RESTARTS)), (POWER, 1))
            self.assertGreater(lamp.light, 0)
        self.assertGreater(min(after), 45)
        self.assertLess(max(after), 67 + 29 + 2)          # + the wait for the first question

    def test_a_restart_that_did_not_help_is_not_repeated_soon(self):
        lamp = started()
        lamp._int("sim_ill", 1)
        self.assertLess(until_dead(lamp, 3, hear=True), 2 * H)
        for n in (2, 3):
            lamp.reboot()
            ways(lamp, *GOOD, route=0x1111)
            lamp._int("sim_ill", 1)
            after = until_dead(lamp, 13, hear=True)
            self.assertTrue(8 * H < after < 12.2 * H, after / H)
        lamp.reboot(2 * S)
        self.assertEqual(num(lamp, RESTARTS), 3)

    def test_never_while_it_is_lit(self):
        lamp = started(on=True)
        lamp._int("sim_ill", 1)
        self.assertIsNone(until_dead(lamp, 14, hear=True))
        lamp.off()
        after = until_dead(lamp, 1, hear=True, step=10 * S)
        self.assertTrue(298 * S <= after <= 330 * S, after)

    def test_never_during_a_show(self):
        lamp = started()
        lamp._int("sim_ill", 1)
        self.assertEqual(lamp.tuya(enum(EFFECT, PULSE)), 0)     # the lamp is off, its show is not
        self.assertTrue(lamp.state.effect)
        self.assertIsNone(until_dead(lamp, 14, hear=True))

    def test_the_count_starts_at_none(self):
        """Build 45 and 46 left 0xFF there."""
        lamp = started()
        self.assertEqual(num(lamp, RESTARTS), 0)
        item(lamp, 45)
        lamp.cycle(2 * S)
        self.assertEqual(num(lamp, RESTARTS), 0)
        raw = struct.pack("<HHBBBB", 9, 0, 0, 0, 47, 0xFE)
        self.assertEqual(lamp.lib.nv_flashWriteNew(1, 6, 0x7B, 8, raw), 0)
        lamp.analog = bytes(256)
        lamp.power_off()
        analog = bytearray(256)
        analog[0x3a], analog[0x3b] = 1, HUB_LOST
        lamp.power_on(analog=bytes(analog))
        lamp.run(2 * S)
        self.assertEqual(num(lamp, RESTARTS), 0xFE, "and it stops before it would mean none again")


class OwnRestarts(unittest.TestCase):
    """The start-up settings are for the power."""

    def set_up(self, onoff, level, mireds):
        lamp = started()
        lamp.write(ONOFF, STARTUP, 0x30, bytes([onoff]))
        lamp.write(LEVEL, 0x4000, 0x20, bytes([level]))
        lamp.write(0x0300, 0x4010, 0x21, u16(mireds))
        lamp.run(62 * S)
        return lamp

    def settings(self, lamp):
        return (lamp.read(ONOFF, STARTUP)[0], lamp.read(LEVEL, 0x4000)[0],
                int.from_bytes(lamp.read(0x0300, 0x4010), "little"))

    def test_a_fault(self):
        for on in (0, 1):
            lamp = self.set_up(1 - on, 20, 400)
            lamp.level(200)
            lamp.ct(200)
            (lamp.on if on else lamp.off)()
            lamp.run(3 * S)
            lamp.lib.sim_fault(7)
            lamp.reboot(3 * S)
            s = lamp.state
            self.assertEqual((s.onOff, s.level, s.mireds), (on, 200, 200))
            self.assertEqual(self.settings(lamp), (1 - on, 20, 400))
            lamp.cycle(3 * S)
            s = lamp.state
            self.assertEqual((s.onOff, s.level, s.mireds), (1 - on, 20, 400))

    def test_an_update(self):
        lamp = self.set_up(1, 20, 400)
        lamp.level(120)
        lamp.off()
        lamp.run(3 * S)
        Hub(lamp, SMALL).update()
        lamp.reboot(3 * S)
        self.assertEqual((num(lamp, REASON), lamp.state.onOff, lamp.light), (UPDATE, 0, 0))
        self.assertEqual(self.settings(lamp), (1, 20, 400))

    def test_a_restart_nobody_explains(self):
        """It can be a power cut that was too short to clear the chip."""
        lamp = self.set_up(1, 20, 400)
        lamp.reboot(3 * S)
        self.assertEqual((lamp.state.onOff, lamp.state.level), (1, 20))


if __name__ == "__main__":
    unittest.main()
