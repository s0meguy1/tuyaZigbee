#!/usr/bin/env python3
"""Power flickers, the reset gesture, and the settings when the power goes while
they are being written."""
import ctypes
import unittest

from lamp import (GROUPS, LEVEL, ONOFF, SCENES, Lamp, u16, enum, val)


def settled(**kw):
    """A lamp that has been in use: on a network, in two groups, with settings of its own."""
    lamp = Lamp(**kw)
    lamp.power_on()
    lamp.run(2500)
    for group in (3, 14):
        lamp.command(GROUPS, 0, u16(group) + b"\0")
    lamp.write(ONOFF, 0x4003, 0x30, b"\xff")
    lamp.tuya(val(0x73, 6))
    lamp.ct(245)
    lamp.level(120)
    lamp.run(65000)
    return lamp


def groups(lamp):
    for c, d in lamp.command(GROUPS, 2, b"\0"):
        if c == GROUPS:
            return sorted(int.from_bytes(d[5 + 2 * i:7 + 2 * i], "little") for i in range(d[4]))
    return None


class Gesture(unittest.TestCase):
    """Wish 2: five quick power cycles wipe a lamp, a storm does not."""

    def flicker(self, lamp, on_ms, times):
        for _ in range(times):
            lamp.power_off()
            lamp.power_on()
            lamp.run(on_ms)

    def wiped(self, lamp):
        lamp.run(5000)
        return lamp._int("sim_wiped")

    def test_five_quick_cycles_wipe(self):
        for on_ms in (600, 1000, 1700):
            lamp = settled()
            self.flicker(lamp, on_ms, 4)
            self.assertEqual(lamp._int("sim_wiped"), 0)
            self.flicker(lamp, 100, 1)
            self.assertEqual(self.wiped(lamp), 1, "on for %d ms" % on_ms)

    def test_four_do_not(self):
        lamp = settled()
        self.flicker(lamp, 1000, 4)
        self.assertEqual(self.wiped(lamp), 0)
        self.assertEqual(groups(lamp), [3, 14])

    def test_and_they_are_forgotten_after_two_seconds(self):
        lamp = settled()
        for _ in range(6):
            self.flicker(lamp, 1000, 3)
            self.flicker(lamp, 3000, 1)
        self.flicker(lamp, 1000, 4)
        self.assertEqual(self.wiped(lamp), 0)

    def test_a_storm_does_not_count(self):
        """Power that comes and goes within half a second is not a person at a switch."""
        lamp = settled()
        for on_ms in (30, 50, 100, 200, 300, 400, 100, 60, 30, 450, 20, 50):
            self.flicker(lamp, on_ms, 2)
        self.assertEqual(self.wiped(lamp), 0)
        self.assertEqual(groups(lamp), [3, 14])
        # and what a storm adds between a few longer ones neither counts nor resets the count
        lamp = settled()
        for _ in range(3):
            self.flicker(lamp, 1000, 1)
            self.flicker(lamp, 100, 3)
        self.assertEqual(self.wiped(lamp), 0)

    def test_a_restart_of_our_own_is_not_a_power_cycle(self):
        lamp = settled()
        self.flicker(lamp, 1000, 4)
        lamp.lib.sim_skipNextBoot()
        lamp.reboot(1000)
        self.assertEqual(self.wiped(lamp), 0)
        self.flicker(lamp, 1000, 4)
        self.assertEqual(self.wiped(lamp), 0)


class CutWhileWriting(unittest.TestCase):
    """The power goes in the middle of a settings write. Whatever the moment, the
    lamp comes back with its groups, its place in the show and its start-up setting,
    and with either the old or the new brightness."""

    def intact(self, lamp, msg, levels):
        self.assertEqual(groups(lamp), [3, 14], msg)
        self.assertEqual(lamp.read(ONOFF, 0x4003), b"\xff", msg)
        self.assertEqual(lamp.lib.sim_fxIndex(), 6, msg)
        self.assertIn(lamp.state.level, levels, msg)

    def fill(self, lamp, module_ops):
        """Change the brightness until the next change needs a page swap."""
        level = 30
        while True:
            level = 30 if level > 200 else level + 1
            before = (lamp._int("sim_erases"), lamp.flash_now())
            lamp.level(level)
            lamp.run(1500)
            if lamp._int("sim_erases") != before[0]:
                return before[1], level
            last = level

    def test_page_swap(self):
        for what in ("level", "probation"):
            lamp = settled()
            if what == "level":
                flash, level = self.fill(lamp, 0)
                change = lambda l: (l.level(level), l.run(1500))
                levels = (level, level - 1, 200, 30)
            else:
                # quick boots write the power-cycle count, which lives beside the shows
                erases = 0
                while not erases:
                    lamp.power_off()
                    flash = lamp.flash
                    lamp.power_on()
                    lamp.run(2500)
                    erases = lamp._int("sim_erases")
                change = None
                levels = (120,)
            lamp = None
            # how many flash operations does it take?
            probe = Lamp(flash=flash)
            probe.power_on()
            if change:
                probe.run(2500)
                start = probe._int("sim_flashOps", kind=ctypes.c_long)
                change(probe)
            else:
                start = 0
                probe.run(2500)
            ops = probe._int("sim_flashOps", kind=ctypes.c_long) - start
            self.assertGreater(probe._int("sim_erases"), 0)
            for cut in range(ops + 1):
                lamp = Lamp(flash=flash)
                if change:
                    lamp.power_on()
                    lamp.run(2500)
                    lamp._int("sim_flashBudget", cut, ctypes.c_long)
                    change(lamp)
                else:
                    dead = lamp.power_on(budget=cut)
                    if not dead:
                        lamp.run(2500)
                lamp.power_off()
                lamp.power_on()
                lamp.run(3000)
                self.intact(lamp, "%s, power gone after %d of %d flash operations" % (what, cut, ops), levels)
                lamp.power_off()


if __name__ == "__main__":
    unittest.main(verbosity=1)
