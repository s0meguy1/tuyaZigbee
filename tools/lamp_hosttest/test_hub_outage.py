#!/usr/bin/env python3
"""The hub is down, deaf, or there for a moment only (light/moes_hub.h). From the review of build 47."""
import unittest

from test_hub import (GOOD, H, HUB, MIN, NOT_HEARD, S, SILENT, SWALLOWED, UNANSWERED, WORKS, Lamp, ctypes, num, path,
                      questions, started, until_dead, ways)

SEEDS = range(1, 13)


def heard(lamp):
    lamp.command(0x0004, 0x02, b"\x00", group=77)       # for a group it is not in: anything at all


def works(lamp, *how):
    for i, w in enumerate(how):
        (ctypes.c_uint8 * 8).in_dll(lamp.lib, "sim_nearWorks")[i] = w


def outage(lamp, seconds):
    """The hub is away from the lamp's next question on."""
    n = lamp._int("sim_sentLen")
    while not questions(lamp, n):
        lamp._int("sim_hubDown", 1)
        lamp.skim(S)
        if not questions(lamp, n):
            lamp._int("sim_hubDown", 0)
    lamp.skim(seconds * S)
    lamp._int("sim_hubDown", 0)


class Restarting(unittest.TestCase):
    def test_heard_once_and_gone_again(self):
        """A hub that is there for a moment and then stays away restarts nobody soon."""
        for seed in SEEDS:
            lamp = started(seed=seed)
            lamp._int("sim_hubDown", 1)
            lamp.skim(1 * H)
            heard(lamp)
            self.assertIsNone(until_dead(lamp, 5), "seed %d" % seed)

    def test_its_link_reports_are_enough(self):
        """In a dark room its next message may be hours away. A lamp that hears the hub itself need not wait for it."""
        for seed in SEEDS:
            lamp = started(seed=seed)
            lamp.skim(5 * MIN)
            lamp._int("sim_ill", 1)                     # only a restart helps
            n = lamp._int("sim_sentLen")
            while not questions(lamp, n):
                lamp.skim(10 * S)
            after = until_dead(lamp, 5)
            self.assertTrue(after and 45 * MIN <= after <= 71 * MIN, "seed %d: %s" % (seed, after))

    def test_what_is_left_of_a_dead_hub_does_not_count(self):
        """For 45 s after its last report the library still says how well it heard the hub."""
        for seed in SEEDS:
            lamp = started(seed=seed)
            lamp._int("sim_real", 1)
            lamp.skim(5 * MIN)
            n = lamp._int("sim_sentLen")
            while not questions(lamp, n):
                lamp.skim(S)
            lamp._int("sim_hubDown", 1)
            self.assertIsNone(until_dead(lamp, 7), "seed %d" % seed)


class Ways(unittest.TestCase):
    def test_a_short_outage_costs_no_good_way(self):
        """Several ways failed one after the other: it was the hub."""
        left = {}
        for seconds in (15, 20, 25, 30, 45, 60, 90):
            for seed in SEEDS:
                lamp = started(seed=seed)
                lamp.skim(5 * MIN)
                outage(lamp, seconds)
                lamp.skim(90 * MIN)
                if path(lamp)[-1] != HUB:
                    left[seconds] = left.get(seconds, 0) + 1
        self.assertEqual(left, {}, "seconds the hub was away: lamps of %d that still avoid it after 90 min" % len(SEEDS))

    def test_a_hub_that_only_sends(self):
        """It hears nothing for half an hour, but is heard. Afterwards the lamps use their good ways again."""
        left = 0
        for seed in SEEDS:
            lamp = started(seed=seed)
            lamp.skim(seed * 2 * MIN)
            works(lamp, NOT_HEARD, SWALLOWED, SWALLOWED, SWALLOWED)
            for minute in range(30):
                lamp.skim(MIN)
                heard(lamp)
            works(lamp, WORKS, WORKS, WORKS, WORKS)
            lamp.skim(90 * MIN)
            left += path(lamp)[-1] != HUB
        self.assertEqual(left, 0, "of %d lamps" % len(SEEDS))

    def test_two_bad_ways_stay_left(self):
        """The straight way and the best relay swallow messages for good: it must not fall back to them all the time."""
        for seed in SEEDS:
            lamp = started([(HUB, 200, 1, SWALLOWED), (0x1111, 180, 1, SWALLOWED)] + GOOD[2:], seed=seed, on=True)
            lamp.skim(24 * H)
            self.assertLess(num(lamp, UNANSWERED), 25, "seed %d" % seed)

    def test_a_relay_without_power(self):
        """The neighbour it uses instead of the hub is switched off. When the hub's own route request then gives the
        library another way, that one is better than the dead one, even if it was left before."""
        lamp = started([(HUB, 200, 1, SWALLOWED)] + GOOD[1:], seed=3, on=True, route=0x3333)
        lamp.skim(1 * H)
        relay = path(lamp)[-1]
        self.assertEqual(relay, 0x1111)
        for name in ("sim_nearLqi", "sim_nearOut", "sim_nearWorks"):
            (ctypes.c_uint8 * 8).in_dll(lamp.lib, name)[1] = 0
        lamp.skim(MIN)
        lamp.lib.nwkRoutingTabEntryDstFind.restype = ctypes.c_void_p
        route = ctypes.cast(lamp.lib.nwkRoutingTabEntryDstFind(HUB), ctypes.POINTER(ctypes.c_uint16))
        self.assertEqual(tuple(route[:2]), (HUB, relay))
        route[1] = HUB                                  # what the hub's request leaves in the entry
        lamp.run(200)
        self.assertNotEqual(route[1], relay)


class Many(unittest.TestCase):
    def test_the_power_comes_back_before_the_hub(self):
        """Then the whole house asks in vain: not in quick succession."""
        asked = 0
        for seed in SEEDS:
            lamp = Lamp(seed=seed)
            lamp.expect_faults = True
            lamp.power_on()
            ways(lamp, *GOOD, route=0x1111)
            lamp._int("sim_hubDown", 1)
            lamp.off()
            lamp.skim(5 * MIN)
            asked += len(questions(lamp))
            lamp._int("sim_hubDown", 0)
            heard(lamp)
            n = lamp._int("sim_sentLen")
            lamp.skim(75 * S)
            self.assertTrue(questions(lamp, n), "seed %d" % seed)
            self.assertLess(num(lamp, SILENT), 75)
        self.assertLess(asked, 3 * len(SEEDS))

    def test_a_silent_hub_is_not_searched_by_the_whole_house(self):
        """One search and one announcement for an outage, not one every half hour."""
        for seed in SEEDS:
            lamp = started(seed=seed, on=True)
            lamp.skim(5 * MIN)                          # its announcement after the start
            n = lamp._int("sim_announces")
            lamp._int("sim_hubDown", 1)
            lamp.skim(6 * H)
            self.assertLessEqual(lamp._int("sim_announces") - n, 1, "seed %d" % seed)

    def test_set_back_during_a_long_outage(self):
        """... but it goes on forgetting the counters: that is what brings it back when the hub was set back."""
        for seed in SEEDS:
            lamp = started(seed=seed, on=True)
            lamp._int("sim_hubDown", 1)
            lamp.skim(3 * H)
            lamp._int("sim_countersBack", 1)
            lamp._int("sim_hubDown", 0)
            lamp.skim(45 * MIN)
            self.assertEqual(lamp._int("sim_countersBack"), 0, "seed %d" % seed)

    def test_a_fault_in_the_whole_house(self):
        """One message makes all lamps restart: they do not announce themselves in the same second."""
        at = []
        for seed in SEEDS:
            lamp = started(seed=seed)
            lamp.skim(5 * MIN)
            lamp.lib.sim_fault(7)
            lamp.reboot()
            begin, n = lamp.now, lamp._int("sim_announces")
            while lamp._int("sim_announces") == n and lamp.now - begin < 140 * S:
                lamp.run(100)
            at.append((lamp.now - begin) // S)
        self.assertGreater(len(set(at)), 6, "seconds after the start: %s" % at)


if __name__ == "__main__":
    unittest.main()
