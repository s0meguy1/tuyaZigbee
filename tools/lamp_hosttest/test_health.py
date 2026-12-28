#!/usr/bin/env python3
"""Wishes 12 and 13: what a lamp says about itself, and the reports of a group."""
import ctypes
import os
import unittest

from lamp import (GROUPS, LEVEL, ONOFF, PROGRAM, TUYA, Lamp, factory, program, u16)
from test_ota import NEW, QUERY, SMALL, Hub

# attributes on 0xEF00 (zcl_tuyaMfg.h)
(REASON, UPTIME, STARTS, FAULTS, LAST_FAULT, LAST_WIPE, JOINS, UNDELIVERED, BUSY, FREE, LEAST, SUM, CHECK,
 TRIM, OLD, ROUTES, UNCONFIRMED, NO_BUFFER) = range(4, 22)
# reasons (moes_bootmark.h)
POWER, SILENT, UPDATE, GESTURE, LEAVE, STUCK = 0, 0xE0, 0xE1, 0xE2, 0xE3, 0xE4
NEVER, BY_GESTURE, BY_LEAVE, FOREIGN = range(4)
UNCHECKED, RIGHT, DAMAGED = range(3)
BUILD = int(os.environ.get("APP_BUILD", 47))


def num(lamp, attr):
    v = lamp.read(TUYA, attr)
    return None if v is None else int.from_bytes(v, "little")


def fresh(ms=1500, **kw):
    lamp = Lamp(**kw)
    lamp.expect_faults = True
    lamp.power_on()
    lamp.run(ms)
    return lamp


def item(lamp, build):
    """Make its settings look like those another build left behind."""
    raw = u16(num(lamp, STARTS)) + u16(num(lamp, FAULTS)) + bytes([0, 0, build, 0xFF])
    assert lamp.lib.nv_flashWriteNew(1, 6, 0x7B, 8, raw) == 0


class Reasons(unittest.TestCase):
    def test_power(self):
        lamp = fresh()
        self.assertEqual(num(lamp, REASON), POWER)
        lamp.cycle(100)
        self.assertEqual(num(lamp, REASON), POWER)

    def test_a_restart_nobody_explains(self):
        """The watchdog, and the programmer on the bench."""
        lamp = fresh()
        for ms in (0, 100, 5000, 0, 0):
            lamp.reboot(ms)
            self.assertEqual(num(lamp, REASON), SILENT)

    def test_a_fault_gives_its_number(self):
        for code in (0x00, 0x05, 0x3F, 0x80, 0xDF, 0xFF):
            lamp = fresh(61000)
            self.assertEqual(lamp.lib.sim_fault(code), 1)
            lamp.reboot(2000)
            self.assertEqual(num(lamp, REASON), min(code + 1, 0xDF), hex(code))
            self.assertEqual(num(lamp, LAST_FAULT), min(code + 1, 0xDF))
            lamp.cycle(2000)
            self.assertEqual(num(lamp, REASON), POWER)
            self.assertEqual(num(lamp, LAST_FAULT), min(code + 1, 0xDF))
            lamp.reboot(100)
            self.assertEqual((num(lamp, REASON), num(lamp, LAST_FAULT)), (SILENT, SILENT))

    def test_update(self):
        lamp = fresh(4000)
        hub = Hub(lamp, SMALL)
        hub.update()
        self.assertEqual(lamp.dead, 1)
        lamp.reboot(2000)
        self.assertEqual(num(lamp, REASON), UPDATE)
        self.assertEqual(num(lamp, FAULTS), 0)
        lamp.run(8000)
        self.assertEqual(lamp._int("sim_announces"), 1, "the hub waits for it, also when it is the same build")

    def test_the_main_loop_stands_still(self):
        lamp = fresh(5000)
        self.assertEqual(lamp.stall(50000), 0)
        lamp.run(3000)
        self.assertEqual(lamp.stall(70000), 1)
        lamp.reboot(2000)
        self.assertEqual(num(lamp, REASON), STUCK)
        self.assertEqual(num(lamp, FAULTS), 1)


class Counting(unittest.TestCase):
    def test_starts_and_faults(self):
        lamp = fresh()
        self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS)), (1, 0))
        for n in range(2, 6):
            lamp.cycle(3000)
            self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS)), (n, 0))
        lamp.run(60000)
        lamp.lib.sim_fault(7)
        lamp.reboot(3000)
        self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS), num(lamp, LAST_FAULT)), (6, 1, 8))
        lamp.cycle(3000)
        self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS), num(lamp, LAST_FAULT)), (7, 1, 8))

    def test_a_row_of_faults_does_not_wear_out_the_flash(self):
        lamp = fresh(70000)
        writes = 0
        for n in range(200):
            self.assertEqual(lamp.lib.sim_fault(7), 1)
            writes += lamp._int("sim_writes") if n else 0
            lamp.reboot(4000)
            self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS)), (n + 2, n + 1))
        writes -= 200 * 4                     # the number on its messages, which the library stores at every start
        self.assertLess(writes, 600)          # the settings page holds 3584 bytes
        lamp.run(61000)
        lamp.cycle(2000)
        self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS)), (202, 200))

    def test_the_power_goes_during_a_row_of_faults(self):
        """What was not written yet is lost, nothing else."""
        lamp = fresh(70000)
        for n in range(10):
            lamp.lib.sim_fault(7)
            lamp.reboot(4000)
        lamp.cycle(2000)
        self.assertIn(num(lamp, STARTS), range(2, 13))
        self.assertLessEqual(num(lamp, FAULTS), num(lamp, STARTS))
        self.assertEqual(num(lamp, REASON), POWER)

    def test_the_counters_stop_at_their_end(self):
        lamp = fresh()
        raw = u16(0xFFFE) + u16(0xFFFF) + bytes([9, 0, BUILD, 0xFF])
        lamp.lib.nv_flashWriteNew(1, 6, 0x7B, 8, raw)
        for _ in range(3):
            lamp.reboot(2000)
        self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS)), (0xFFFF, 0xFFFF))

    def test_uptime(self):
        lamp = fresh(0)
        self.assertEqual(num(lamp, UPTIME), 0)
        lamp.run(100000)
        self.assertAlmostEqual(num(lamp, UPTIME), 100, delta=1)
        lamp.run(400000)                      # the chip's clock wraps every 268 s
        lamp.stall(20000)
        lamp.run(1000)
        self.assertAlmostEqual(num(lamp, UPTIME), 521, delta=1)

    def test_joins_and_lost_messages(self):
        lamp = fresh()
        self.assertEqual((num(lamp, JOINS), num(lamp, UNDELIVERED)), (0, 0))
        lamp.commissioned()
        lamp.run(3000)
        lamp.commissioned()
        lamp.run(3000)
        self.assertEqual(num(lamp, JOINS), 2)
        lamp._int("sim_undelivered", 3)
        for _ in range(5):
            lamp.read(ONOFF, 0)
            lamp.run(50)
        self.assertEqual(num(lamp, UNDELIVERED), 3)

    def test_timers(self):
        lamp = fresh(70000)
        free, least = num(lamp, FREE), num(lamp, LEAST)
        self.assertGreater(least, 10)
        self.assertLess(free, 24)
        self.assertGreater(free, least)
        taken = 0
        while lamp.lib.sim_timerTake():
            taken += 1
        lamp.run(1000)
        self.assertEqual((taken, num(lamp, FREE), num(lamp, LEAST)), (free, 0, 0))

    def test_two_reads_fit_a_frame(self):
        lamp = fresh(12000)
        for first, last in ((REASON, UNDELIVERED), (BUSY, NO_BUFFER)):
            before = len(lamp.sent)
            lamp.receive(TUYA, bytes([0x10, 1, 0]) + b"".join(u16(a) for a in range(first, last + 1)))
            answer = [d for _, c, d in lamp.sent[before:] if c == TUYA]
            self.assertEqual(len(answer), 1)
            self.assertLess(len(answer[0]), 70)
            self.assertEqual(answer[0].count(b"\x86"), 0, "an attribute it does not know")

    def test_what_the_library_counts(self):
        """The places are those the library itself uses (its machine code), in packed structures."""
        lamp = fresh()
        where = {BUSY: (8, 4), UNCONFIRMED: (30, 2), ROUTES: (48, 2), OLD: (0x40, 2), NO_BUFFER: (0x4A, 2)}
        counters = (ctypes.c_uint8 * 91).in_dll(lamp.lib, "g_sysDiags")
        for n, (attr, (at, size)) in enumerate(where.items()):
            counters[at:at + size] = (1000 + n).to_bytes(size, "little")
        for n, attr in enumerate(where):
            self.assertEqual(num(lamp, attr), 1000 + n)

    def test_they_cannot_be_written(self):
        lamp = fresh()
        self.assertEqual(lamp.write(TUYA, STARTS, 0x21, u16(5)), 0x88)      # read only
        self.assertEqual(num(lamp, STARTS), 1)


class Wipes(unittest.TestCase):
    def flicker(self, lamp, times=5):
        for _ in range(times):
            lamp.cycle(1000)

    def counter(self, lamp, value=None):
        if value is not None:
            ctypes.c_uint32.from_address(ctypes.addressof(ctypes.c_uint8.in_dll(lamp.lib, "ss_ib")) + 4).value = value
            lamp.lib.nv_nwkFrameCountSaveToFlash(value)
            return value
        v = ctypes.c_uint32(0)
        return v.value if lamp.lib.nv_nwkFrameCountFromFlash(ctypes.byref(v)) == 0 else None

    def in_use(self):
        lamp = fresh(5000)
        lamp.command(GROUPS, 0, u16(3) + b"\0")
        for n in range(1, 40):
            self.counter(lamp, 1024 * n)
        lamp.run(70000)
        self.assertEqual(num(lamp, LAST_WIPE), FOREIGN)      # its first start with this firmware
        return lamp

    def wiped(self, lamp, reason, wipe):
        self.assertEqual(lamp.dead, 1)
        lamp.joined = False
        lamp.reboot(2000)
        self.assertEqual((num(lamp, REASON), num(lamp, LAST_WIPE)), (reason, wipe))
        self.assertEqual((num(lamp, STARTS), num(lamp, FAULTS)), (1, 0))
        self.known(lamp)
        lamp.joined = True
        lamp.cycle(2000)
        self.assertEqual((num(lamp, REASON), num(lamp, LAST_WIPE)), (POWER, wipe))
        self.known(lamp)

    def known(self, lamp):
        """The neighbours still know the lamp: the number on its messages goes on from where it was."""
        self.assertGreaterEqual(self.counter(lamp), 1024 * 39)
        self.assertLess(self.counter(lamp), 1024 * 39 + 20000)

    def test_gesture(self):
        lamp = self.in_use()
        self.flicker(lamp)
        lamp.run(5000)
        self.wiped(lamp, GESTURE, BY_GESTURE)

    def test_told_to_leave(self):
        lamp = self.in_use()
        lamp.lib.sim_leave()
        lamp.run(5000)
        self.wiped(lamp, LEAVE, BY_LEAVE)

    def test_the_power_goes_right_after_the_wipe(self):
        """The lamp comes up clean all the same."""
        for ms in (0, 100, 1000):
            lamp = self.in_use()
            lamp.lib.sim_leave()
            lamp.run(ms)
            lamp.joined = False
            lamp.cycle(2000)
            self.assertEqual(num(lamp, LAST_WIPE), FOREIGN)
            answer = [d for c, d in lamp.command(GROUPS, 2, b"\0") if c == GROUPS]
            self.assertEqual(answer[0][4], 0)                # no groups left

    def test_faults_do_not_wipe(self):
        """Twenty crashes in a row, a second apart, are not somebody at the wall switch."""
        lamp = self.in_use()
        for _ in range(20):
            lamp.lib.sim_fault(7)
            lamp.reboot(1000)
        lamp.run(5000)
        self.assertEqual(lamp._int("sim_wiped"), 0)
        self.assertEqual(lamp.dead, 0)
        self.assertEqual(num(lamp, LAST_WIPE), FOREIGN)
        # and they do not help the gesture along either
        self.flicker(lamp, 4)
        lamp.lib.sim_fault(7)
        lamp.reboot(3000)
        self.assertEqual(lamp._int("sim_wiped"), 0)


class Announce(unittest.TestCase):
    def test_at_once_after_another_build(self):
        lamp = fresh(10000)
        item(lamp, BUILD - 1)
        lamp.reboot(2000)
        self.assertEqual(lamp._int("sim_announces"), 0)
        lamp.run(8000)
        self.assertEqual(lamp._int("sim_announces"), 1)
        lamp.lib.sim_bdbInit(1)
        lamp.run(10000)
        self.assertEqual(lamp._int("sim_announces"), 1)
        lamp.run(10000)
        self.assertEqual(lamp._int("sim_announces"), 2, "a broadcast can get lost: once more")
        lamp.lib.sim_bdbInit(1)
        lamp.run(300000)
        self.assertEqual(lamp._int("sim_announces"), 2)

    def test_within_two_minutes_after_a_power_cut(self):
        """The network library does not; and not the whole house at the same moment."""
        when = set()
        for seed in range(1, 13):
            lamp = fresh(10000, seed=seed)
            for how in (lamp.cycle, lamp.reboot):
                how()
                while not lamp._int("sim_announces"):
                    lamp.skim(1000)
                self.assertTrue(3000 <= lamp.now <= 132000, lamp.now)
                when.add(lamp.now // 1000)
                lamp.skim(18000)
                self.assertEqual(lamp._int("sim_announces"), 1)
                lamp.skim(200000)
                self.assertEqual(lamp._int("sim_announces"), 2)
        self.assertGreater(len(when), 15)

    def test_coming_from_b44_which_had_no_such_setting(self):
        lamp = fresh(10000)
        lamp.lib.nv_flashSingleItemRemove(6, 0x7B, 8)
        lamp.reboot(8000)
        self.assertEqual(lamp._int("sim_announces"), 1)
        self.assertEqual((num(lamp, REASON), num(lamp, STARTS), num(lamp, FAULTS)), (UPDATE, 1, 0))

    def test_not_without_a_network(self):
        lamp = fresh(10000)
        item(lamp, BUILD - 1)
        lamp.joined = False
        lamp.reboot(20000)
        self.assertEqual(lamp._int("sim_announces"), 0)


class Program(unittest.TestCase):
    def version(self, lamp):
        """The version it gives the hub when it asks for an update."""
        hub = Hub(lamp, SMALL, version=0)
        hub.notify()
        hub.run(200)
        return int.from_bytes(hub.log[QUERY][0][1][5:9], "little")

    def test_right(self):
        lamp = fresh(5000)
        self.assertEqual((num(lamp, CHECK), num(lamp, SUM)), (UNCHECKED, 0))
        lamp.run(7000)
        self.assertEqual(num(lamp, CHECK), RIGHT)
        self.assertEqual(num(lamp, SUM), int.from_bytes(program()[-4:], "little"))
        self.assertEqual(self.version(lamp) >> 16, 0x1100 + BUILD)

    def test_a_damaged_one_can_be_updated_with_the_same_build(self):
        good = self.version(fresh(12000))
        for spot in (0, 9, 0x18, 0x1A, 1000, 2995, 2999):
            flash = bytearray(factory())
            flash[PROGRAM + spot] ^= 0x10
            lamp = fresh(12000, flash=flash)
            self.assertEqual(num(lamp, CHECK), DAMAGED, spot)
            self.assertEqual(self.version(lamp), good - 1)
            hub = Hub(lamp, SMALL, version=good)
            self.assertIsNotNone(hub.update())

    def test_sizes(self):
        for size in (129, 256, 257, 300, 4096, 200004):
            flash = bytearray(factory())
            flash[PROGRAM:PROGRAM + size] = program(size, fill=0x11)
            lamp = fresh(15000, flash=flash)
            self.assertEqual(num(lamp, CHECK), RIGHT, size)

    def test_it_does_not_hold_up_the_light(self):
        """128 bytes at a time: a fade that runs during the check is as smooth as another."""
        flash = bytearray(factory())
        flash[PROGRAM:PROGRAM + 200004] = program(200004)
        lamp = fresh(8000, flash=flash)
        steps = []
        for _ in range(2):
            lamp.level(10)
            lamp.run(1500)
            lamp.forget()
            lamp.level(250, ds=30)
            lamp.run(3500)
            steps.append(len(lamp.frames))
            self.assertEqual(num(lamp, CHECK), RIGHT)       # it ran during the first of the two
        self.assertGreater(steps[1], 150)
        self.assertAlmostEqual(steps[0], steps[1], delta=2)


class Reports(unittest.TestCase):
    """All lamps of a group have the same news at the same moment. They must not all speak at once."""

    def house(self, seed):
        lamp = Lamp(seed=seed, bound=True)
        lamp.power_on()
        lamp.run(2500)
        lamp.command(GROUPS, 0, u16(3) + b"\0")
        for cluster, attr, kind, change in ((ONOFF, 0, 0x10, b""), (LEVEL, 0, 0x20, b"\x01")):
            lamp.receive(cluster, bytes([0x10, 9, 0x06, 0]) + u16(attr) + bytes([kind]) + u16(0) + u16(3600) + change)
        lamp.off()
        lamp.run(5000)
        return lamp

    def reports(self, lamp, start):
        return [(t - start, c, d) for t, c, d in lamp.sent if t >= start and d[2] == 0x0A]

    def test_a_group_spreads_its_reports(self):
        first = []
        for seed in range(1, 30):
            lamp = self.house(seed)
            start = lamp.now
            lamp.on(group=3)
            lamp.run(3500)
            got = [r for r in self.reports(lamp, start) if r[1] == ONOFF]
            self.assertEqual(len(got), 1, got)
            self.assertEqual(got[0][2][-1], 1)
            first.append(got[0][0])
        self.assertLess(max(first), 2100)
        self.assertGreater(max(first), 1500)
        self.assertLess(min(first), 500)
        self.assertGreater(len(set(t // 100 for t in first)), 12)

    def test_a_command_to_one_lamp_is_reported_at_once(self):
        lamp = self.house(1)
        start = lamp.now
        lamp.on()
        lamp.run(3000)
        self.assertLess([r for r in self.reports(lamp, start) if r[1] == ONOFF][0][0], 50)

    def test_a_busy_group_still_reports(self):
        """Somebody drags a slider for 20 s: the wait is not started over by each command."""
        for seed in range(1, 6):
            lamp = self.house(seed)
            start = lamp.now
            for n in range(200):
                lamp.level(50 + n % 100, group=3)
                lamp.run(100)
            when = [0] + [t for t, c, _ in self.reports(lamp, start) if c == LEVEL]
            self.assertLess(max(b - a for a, b in zip(when, when[1:])), 2300)
            self.assertGreater(when[-1], 17500)


class Touchlink(unittest.TestCase):
    def test_not_any_more_once_it_is_paired(self):
        """The library itself would go on until the next start."""
        lamp = fresh(joined=False)
        self.assertEqual(lamp._int("sim_touchlinkLeast"), 0xA0)
        lamp.joined = True
        lamp.commissioned()
        self.assertEqual(lamp._int("sim_touchlinkLeast"), 0xFF)

    def test_only_without_a_network(self):
        lamp = fresh(joined=False)
        self.assertEqual(lamp._int("sim_touchlink"), 1)
        lamp.joined = True
        lamp.cycle(2000)
        self.assertEqual(lamp._int("sim_touchlink"), 0)
        lamp.lib.sim_leave()
        lamp.run(5000)
        lamp.joined = False
        lamp.reboot(2000)
        self.assertEqual(lamp._int("sim_touchlink"), 1)


if __name__ == "__main__":
    unittest.main(verbosity=1)
