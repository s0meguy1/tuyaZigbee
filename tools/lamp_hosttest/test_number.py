#!/usr/bin/env python3
"""The number on the lamp's own messages. Every neighbour, the hub too, ignores a lamp whose number is not higher than the
last one it had from it, so a restart must never go on below the number the lamp had before."""
import ctypes
import random
import unittest

from lamp import Lamp

MOST_AHEAD = 40000          # numbers are cheap (32 bits), but not free


class Number(unittest.TestCase):

    def n(self, lamp):
        at = ctypes.addressof(ctypes.c_uint8.in_dll(lamp.lib, "ss_ib")) + 4
        return ctypes.c_uint32.from_address(at).value

    def set(self, lamp, n):
        at = ctypes.addressof(ctypes.c_uint8.in_dll(lamp.lib, "ss_ib")) + 4
        ctypes.c_uint32.from_address(at).value = n

    def store(self, lamp, *numbers):
        for n in numbers:
            lamp.lib.nv_nwkFrameCountSaveToFlash(ctypes.c_uint32(n))

    def stored(self, lamp):
        n = ctypes.c_uint32(0)
        self.assertEqual(lamp.lib.nv_nwkFrameCountFromFlash(ctypes.byref(n)), 0)
        return n.value

    def first(self, lamp, frames=1):
        """The number on the very first message after a start."""
        lamp._int("sim_frames", frames)
        lamp.run(1)
        return lamp._int("sim_sentNumber", kind=ctypes.c_uint32) - frames + 1

    def settled(self):
        """A lamp whose last start was with this build."""
        lamp = Lamp()
        lamp.power_on()
        lamp.run(70000)
        lamp.cycle(5)
        return lamp

    def test_a_start_never_goes_back(self):
        """Whatever the lamp sends in a pass of the main loop, and whenever the power goes."""
        rnd = random.Random(52)
        for frames in (1, 2, 3, 7):
            lamp = self.settled()
            self.set(lamp, self.n(lamp) + frames - 1)       # so that it steps over the multiples of 1024
            for i in range(60):
                lamp._int("sim_frames", frames)
                lamp.run(rnd.randrange(1, 1500 // frames))
                before = self.n(lamp)
                lamp.cycle()
                sent = self.first(lamp, frames)
                self.assertGreater(sent, before, "%d in a pass, cut %d" % (frames, i))
                self.assertLess(sent, before + 1100)                # no jump: the build is the same

    def test_nor_after_an_older_build(self):
        """Up to build 50 only the library stored the number. When it had stepped over a multiple of 1024, what it stored
        last was up to 2047 behind, or came 2048 after the one before, which a start takes for damage. The same after two
        and three in a row."""
        for last, now in (((50001, 51025), 51025 + 1023), ((50001, 51025), 51025 + 2047), ((50001, 51025), 51025 + 4095),
                          ((50001, 52049), 52049 + 1023), ((50001, 53073), 53073 + 1023), ((50001, 54097), 54097 + 1023),
                          ((50001,), 50001 + 2047)):
            lamp = Lamp()
            lamp.power_on()
            self.store(lamp, *last)
            lamp.power_off()
            lamp.power_on()
            self.assertGreater(self.first(lamp), now, (last, now))
            self.assertLess(self.n(lamp), now + 8192)

    def test_a_number_the_power_cut_damaged(self):
        """Bits that were not written yet read as 1: far too high. Taken as it is, it would use up the numbers."""
        for bad in (0xFFFFC0C1, 0xFF00C351, 0x7FFFFFFF, 0x0100C351, 0xFFFFFFFE):
            lamp = Lamp()
            lamp.power_on()
            self.store(lamp, 49000, 49512, bad)
            for _ in range(3):
                before = self.n(lamp) if _ else 49512 + 512
                lamp.cycle(5)
                self.assertGreater(self.n(lamp), before)
                self.assertLess(self.n(lamp), before + MOST_AHEAD, "after 0x%08x" % bad)

    def test_the_last_number_is_found_however_full_the_flash_is(self):
        lamp = Lamp()
        lamp.power_on()
        n = self.n(lamp)
        for i in range(2300):
            n += 1 + i % 512
            self.store(lamp, n)
            self.assertEqual(self.stored(lamp), n, "after %d" % (i + 1))

    def test_the_power_goes_while_it_is_stored(self):
        """At every single flash operation, also where a sector is full and the other one takes over."""
        self.cut_everywhere(self.settled())
        lamp = Lamp()                                       # and with the jumps after an update
        lamp.power_on()
        self.cut_everywhere(lamp)

    def cut_everywhere(self, lamp):
        n = self.n(lamp)
        while len(self.sector(lamp)) < 1021:
            n += 500
            self.store(lamp, n)
        self.set(lamp, n)
        lamp.power_off()
        flash, died, before = lamp.flash, 0, 0
        for budget in range(0, 4000):
            lamp = Lamp(flash)
            lamp.expect_faults = True
            if not lamp.power_on(budget=budget):
                lamp._int("sim_frames", 2)
                if not lamp.run(900):
                    break
            last = max(n + 512, lamp._int("sim_sentNumber", kind=ctypes.c_uint32))     # n + 512: before this start
            died += 1
            lamp.power_off()
            lamp.power_on()
            self.assertGreater(self.n(lamp), last, "budget %d" % budget)
            self.assertLess(self.n(lamp), last + MOST_AHEAD)
        self.assertGreater(died, 20)

    def sector(self, lamp):
        """The numbers in the sector in use."""
        flash = lamp.flash_now()
        for at in (0xE0000, 0xE1000):
            if flash[at:at + 2] in (b"\x5a\x5a", b"\x7a\x7a"):
                return [v for v in (int.from_bytes(flash[i:i + 4], "little") for i in range(at + 4, at + 4096, 4)) if v != 0xFFFFFFFF]
        return []

    def test_it_does_not_wear_out_the_flash(self):
        lamp = Lamp()
        lamp.power_on()
        lamp.run(5)
        first = len(self.sector(lamp))
        lamp._int("sim_frames", 10)
        lamp.run(10000)                                     # 100,000 messages, more than two days
        self.assertLess(len(self.sector(lamp)) - first, 320)


if __name__ == "__main__":
    unittest.main()
