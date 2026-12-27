#!/usr/bin/env python3
"""Updates over the air: the real update client against a hub that behaves like
zigbee2mqtt (zigbee-herdsman's OtaSession), over a radio that loses, doubles and
reorders messages, with power cuts and damaged images.

What a real transfer adds is the radio, the flash chip and the bootloader: this
does not replace the bench (OTA_TEST_PLAN.md)."""
import ctypes
import heapq
import os
import random
import struct
import unittest
import zlib

from lamp import OTA, Lamp, enum, val
from test_show import EFFECT, HUE, PULSE, SAT, SHOWLEVEL, SPEED

STAGING, DESCRIPTOR = 0x70000, 0xF7000
NOTIFY, QUERY, QUERY_RSP, BLOCK, PAGE, BLOCK_RSP, END, END_RSP = range(8)
SUCCESS, ABORT, INVALID, WAIT = 0x00, 0x95, 0x96, 0x97
NEW = 0x11633003
SEEDS = int(os.environ.get("OTA_SEEDS", 300))        # of test_anything_goes


def app(size, seed=1):
    """An app image the way the build makes it: magic, start flag, length, CRC."""
    data = bytearray(random.Random(seed).randbytes(size - 4))
    data[6:8] = b"\x5d\x02"
    data[8:12] = b"\x4bNLT"
    data[0x18:0x1c] = struct.pack("<I", size)
    return bytes(data) + struct.pack("<I", zlib.crc32(data) ^ 0xFFFFFFFF)


class Hub:
    """One update session. Times in ms.

    pause: the hub's own delay between blocks; up: from the lamp's request to the
    hub's ear; air: until the hub's radio has a block out and confirmed."""

    def __init__(self, lamp, image, version=NEW, pause=1, up=18, air=24, loss=0.0, loss_up=None, double=0.0,
                 late=0.0, pages=True, base=50, seed=1, drop=None):
        self.lamp, self.version, self.pause, self.up, self.air = lamp, version, pause, up, air
        self.loss, self.loss_up = loss, loss if loss_up is None else loss_up
        self.double, self.late, self.pages, self.base = double, late, pages, base
        self.drop = drop or (lambda kind, n, offset: False)
        self.rnd = random.Random(seed)
        self.image = image
        self.manu = self.type = None
        self.events, self.tick = [], 0
        self.block = self.page = None        # the one request of each kind it keeps
        self.busy = False
        self.last = -1000
        self.aborted = self.deaf = False
        self.strict = True                   # the lamp may ask for this file only
        self.end = None                      # the lamp's end request: status
        self.log = {k: [] for k in (QUERY, BLOCK, PAGE, END)}
        self.sent_blocks = 0
        self.seen = lamp._int("sim_sentLen")
        self.wait_answers = []

    def file(self):
        head = struct.pack("<I5HIH32sI", 0x0BEEF11E, 0x100, 56, 0, self.manu, self.type, self.version, 2, b"",
                           len(self.image) + 62)
        return head + struct.pack("<HI", 0, len(self.image)) + self.image

    def at(self, ms, what, *args):
        self.tick += 1
        heapq.heappush(self.events, (ms, self.tick, what, args))

    # -- the radio, hub to lamp
    def send(self, when, cmd, payload, tsn=0, n=0, offset=0):
        frame = bytes([0x19, tsn, cmd]) + payload
        if self.drop(cmd, n, offset) or (cmd == BLOCK_RSP and self.rnd.random() < self.loss):
            return
        if self.rnd.random() < self.late:
            when += self.rnd.randint(1, 4) * self.air
        self.at(when, self.deliver, frame)
        if self.rnd.random() < self.double:
            self.at(when + self.rnd.randint(1, 3 * self.air), self.deliver, frame)

    def deliver(self, frame):
        self.lamp.receive(OTA, frame)

    # -- lamp to hub
    def listen(self):
        new = self.lamp.sent_from(self.seen)
        self.seen += len(new)
        for ms, cluster, data in new:
            if cluster != OTA or data[0] & 3 != 1:
                continue
            kind = data[2]
            self.log[kind].append((ms, data[3:]))
            if self.drop(kind, len(self.log[kind]) - 1, None) or \
                    (kind in (BLOCK, PAGE) and self.rnd.random() < self.loss_up):
                continue
            self.at(ms + self.up, self.heard, kind, data[1], data[3:])

    def heard(self, kind, tsn, p):
        now = self.lamp.now
        if self.deaf:
            return
        if kind == QUERY:
            _, self.manu, self.type, self.current = struct.unpack("<BHHI", p[:9])
            self.whole = self.file()
            if self.current < self.version:
                self.send(now + self.air, QUERY_RSP, struct.pack("<BHHII", SUCCESS, self.manu, self.type,
                                                                 self.version, len(self.whole)), tsn)
            else:
                self.send(now + self.air, QUERY_RSP, bytes([0x98]), tsn)
        elif kind == END:
            self.end = p[0]
            if p[0] == SUCCESS:
                self.send(now + self.air, END_RSP, struct.pack("<HHIII", self.manu, self.type, self.version, 0, 1), tsn)
        else:
            _, _, _, version, offset, most = struct.unpack("<BHHIIB", p[:14])
            if version != self.version and not self.strict:
                return
            assert version == self.version
            if kind == PAGE:
                size, _ = struct.unpack("<HH", p[14:18])
                assert offset + size <= len(self.whole), "a page beyond the end: this hub would never finish it"
                if self.pages and self.page is None:
                    self.page = (tsn, offset, most, size)
            elif self.block is None:
                self.block = (tsn, offset, most, 0)
            if not self.busy:
                self.next()

    def next(self):
        """The hub looks at what came while it was busy: a block request before a page request, the other is lost."""
        req = self.block or self.page
        self.block = self.page = None
        self.busy = req is not None
        if req:
            self.serve(req, 0)

    def serve(self, req, done):
        tsn, offset, most, size = req
        now = max(self.lamp.now, self.last + self.pause)
        self.last = now
        if self.wait_answers:
            self.send(now + self.air * 2 // 3, BLOCK_RSP, struct.pack("<BIIH", WAIT, *self.wait_answers.pop(0)), tsn)
            self.at(now + self.air, self.next)
            return
        if self.aborted:
            self.send(now + self.air * 2 // 3, BLOCK_RSP, bytes([ABORT]), tsn)
            self.busy, self.deaf = False, True
            return
        start = offset + done
        n = min(self.base, most, len(self.whole) - start)
        if size:
            n = min(n, size - done)
        self.send(now + self.air * 2 // 3, BLOCK_RSP, struct.pack("<BHHIIB", SUCCESS, self.manu, self.type, self.version,
                                                                  start, n) + self.whole[start:start + n], tsn,
                  self.sent_blocks, start)
        self.sent_blocks += 1
        done += n
        if done < size:
            self.at(now + self.air, self.serve, req, done)
        else:
            self.at(now + self.air, self.next)

    # -- time
    def run(self, ms, until=None):
        """Let ms go by, or less: until the lamp restarts, or until() is true."""
        stop = self.lamp.now + ms
        while self.lamp.now < stop and not self.lamp.dead and not (until and until()):
            due = self.events[0][0] if self.events else stop
            step = max(0, min(due - self.lamp.now, stop - self.lamp.now, 5, self.up))
            if step:
                self.lamp.run(step)
                self.listen()
            while self.events and self.events[0][0] <= self.lamp.now and not self.lamp.dead:
                _, _, what, args = heapq.heappop(self.events)
                what(*args)
                if not self.lamp.dead:
                    self.listen()
        return self.lamp.now

    def notify(self):
        self.lamp.receive(OTA, bytes([0x19, 1, NOTIFY, 0, 100]))
        self.listen()

    def update(self, limit=1200000):
        """The whole thing. Returns the seconds it took, or None."""
        start = self.lamp.now
        self.notify()
        self.run(limit)
        return (self.lamp.now - start) / 1000 if self.lamp.dead else None

    @property
    def requests(self):
        return len(self.log[BLOCK]) + len(self.log[PAGE])


def ready(**kw):
    lamp = Lamp(**kw)
    lamp.power_on()
    lamp.run(3000)
    lamp.forget()
    return lamp


SMALL = app(30000)


class Update(unittest.TestCase):
    def installed(self, hub, seconds):
        """The lamp restarted, and the bootloader finds what it needs."""
        lamp = hub.lamp
        self.assertIsNotNone(seconds, "never finished: %d of %d bytes asked for, end %s" % (
            max([0] + [struct.unpack("<I", p[9:13])[0] for k in (BLOCK, PAGE) for _, p in hub.log[k]]),
            len(hub.image), hub.end))
        self.assertEqual(lamp.dead, 1)
        self.assertEqual(hub.end, SUCCESS)
        lamp.power_off()
        self.assertEqual(lamp.flash[STAGING:STAGING + len(hub.image)], hub.image)
        self.assertEqual(lamp.flash[DESCRIPTOR:DESCRIPTOR + 12], struct.pack("<III", 0x70001, 0x70000, 1))

    def test_a_real_size_and_how_long_it_takes(self):
        lamp = ready()
        hub = Hub(lamp, app(221444))
        writes = lamp._int("sim_writes")
        seconds = hub.update()
        settings = lamp._int("sim_writes") - writes - len(hub.image)
        self.installed(hub, seconds)
        blocks = (len(hub.image) + 62 + 47) // 48
        print("\n%d bytes in %.0f s; %d blocks, %d requests, %d bytes of settings written" % (
            len(hub.image), seconds, hub.sent_blocks, hub.requests, settings))
        self.assertEqual(hub.sent_blocks, blocks)
        self.assertLessEqual(hub.requests, blocks // 32 + 1)
        self.assertLess(seconds, blocks * 0.024 + blocks / 32 * 0.04 + 10)
        self.assertLess(settings, 14000)

    def test_the_largest_image(self):
        hub = Hub(ready(), app(0x40000 - 62))
        self.installed(hub, hub.update())

    def test_every_length_of_the_last_page(self):
        for size in list(range(20000, 20100, 7)) + [48 * 32 * 14 - 62, 48 * 32 * 14 - 61, 48 * 32 * 14 - 63]:
            hub = Hub(ready(), app(size), air=6, up=5)
            self.installed(hub, hub.update())

    def test_a_radio_that_loses(self):
        """Blocks and requests alike. The times are for 30 kB, of which a radio without losses needs 15 s."""
        print()
        for loss, most in ((0.01, 22), (0.05, 40), (0.2, 130), (0.4, 600)):
            times = []
            for seed in range(4):
                hub = Hub(ready(), SMALL, loss=loss, seed=seed)
                times.append(hub.update())
                self.installed(hub, times[-1])
                self.assertLess(times[-1], most, "loss %g" % loss)
                self.assertLess(hub.sent_blocks, (len(SMALL) / 48) * (1.1 + 3 * loss), "loss %g" % loss)
            print("%2.0f %% lost: %.0f s" % (100 * loss, sum(times) / 4))

    def test_doubled_and_late_messages(self):
        for seed in range(8):
            hub = Hub(ready(), SMALL, loss=0.03, double=0.1, late=0.1, seed=seed)
            self.installed(hub, hub.update())

    def test_the_end_of_a_page_is_lost(self):
        blocks = (len(SMALL) + 62 + 47) // 48
        for lost in ((31,), (30, 31), (0,), (blocks - 1,), (blocks - 2, blocks - 1), tuple(range(32)), (5, 9, 20, 31)):
            hub = Hub(ready(), SMALL, drop=lambda kind, n, offset: kind == BLOCK_RSP and n in lost)
            seconds = hub.update()
            self.installed(hub, seconds)
            self.assertLess(seconds, 24, lost)

    def test_lost_requests_and_lost_end(self):
        for kind in (BLOCK, PAGE, END, END_RSP):
            hub = Hub(ready(), SMALL, drop=lambda k, n, offset: k == kind and n in (0, 3, 7), loss=0.02)
            self.installed(hub, hub.update())

    def test_a_hub_that_knows_no_pages(self):
        hub = Hub(ready(), SMALL, pages=False)
        seconds = hub.update()
        self.installed(hub, seconds)
        self.assertEqual(len(hub.log[PAGE]), 3)
        self.assertLess(seconds, 60)

    def test_smaller_blocks(self):
        for base in (40, 32, 16):
            hub = Hub(ready(), SMALL, base=base, loss=0.03)
            self.installed(hub, hub.update())

    def test_slow_hubs_are_not_asked_twice(self):
        for pause in (50, 250, 1000):
            hub = Hub(ready(), app(12000), pause=pause)
            self.installed(hub, hub.update())
            self.assertLessEqual(hub.sent_blocks, (12000 + 62 + 47) // 48 + (pause == 1000), "pause %d" % pause)

    def test_wait_for_data(self):
        """The hub has no data yet: first it names a time, then a pause between blocks."""
        hub = Hub(ready(), SMALL)
        hub.wait_answers = [(0, 3, 0), (100, 102, 0), (0, 0, 60)]
        self.installed(hub, hub.update())

    def test_abort_and_again(self):
        lamp = ready()
        hub = Hub(lamp, SMALL)
        hub.notify()
        hub.run(9000)
        hub.aborted = True
        hub.run(3000)
        self.assertIsNone(hub.end)
        asked = hub.requests
        hub.run(100000)
        self.assertEqual(hub.requests, asked)
        again = Hub(lamp, SMALL)
        self.installed(again, again.update())
        self.assertLess(again.sent_blocks, hub.sent_blocks + 450, "it went on where it was")

    def test_the_hub_goes_away_and_comes_back(self):
        lamp = ready()
        hub = Hub(lamp, SMALL)
        hub.notify()
        hub.run(9000)
        hub.deaf = True
        hub.events.clear()
        gone = lamp.now
        hub.run(120000, until=lambda: hub.log[END])
        self.assertEqual(hub.log[END][0][1][0], ABORT)
        self.assertTrue(45000 < lamp.now - gone < 60000, lamp.now - gone)
        self.assertLess(hub.requests, 40)
        hub.run(20000)
        again = Hub(lamp, SMALL)
        self.installed(again, again.update())
        self.assertLess(again.sent_blocks, len(SMALL) // 48, "it went on where it was")

    def test_power_cut_and_on(self):
        for ms in (1000, 4000, 9000, 14000):
            lamp = ready()
            hub = Hub(lamp, SMALL)
            hub.notify()
            hub.run(ms)
            self.assertFalse(lamp.dead)
            lamp.power_off()
            lamp.power_on()
            lamp.run(4000)
            again = Hub(lamp, SMALL)
            self.installed(again, again.update())

    def test_power_goes_in_the_middle_of_a_write(self):
        for cut in range(60, 400, 23):
            lamp = ready()
            hub = Hub(lamp, SMALL)
            lamp._int("sim_flashBudget", cut, ctypes.c_long)
            hub.notify()
            hub.run(60000)
            self.assertEqual(lamp.dead, 2)
            lamp.power_off()
            lamp.power_on()
            lamp.run(4000)
            again = Hub(lamp, SMALL)
            self.installed(again, again.update())

    def test_another_image_starts_from_the_front(self):
        lamp = ready()
        hub = Hub(lamp, SMALL)
        hub.notify()
        hub.run(9000)
        lamp.power_off()
        lamp.power_on()
        lamp.run(4000)
        again = Hub(lamp, app(30000, seed=9), version=NEW + 0x10000)
        self.installed(again, again.update())

    def test_the_power_goes_right_after_another_file_begins(self):
        """The longer file from before must not lend its offset to the shorter one."""
        lamp = ready()
        hub = Hub(lamp, app(60000))
        hub.notify()
        hub.run(25000)
        lamp.power_off()
        flash = lamp.flash
        for cut in range(2, 480, 34):
            lamp = Lamp(flash=flash)
            lamp.power_on()
            lamp.run(4000)
            lamp._int("sim_flashBudget", cut, ctypes.c_long)
            hub = Hub(lamp, SMALL, version=NEW + 0x10000)
            hub.notify()
            hub.run(9000)
            self.assertEqual(lamp.dead, 2)
            lamp.power_off()
            lamp.power_on()
            lamp.run(4000)
            again = Hub(lamp, SMALL, version=NEW + 0x10000)
            self.installed(again, again.update(60000))

    def test_it_finds_its_network_again_while_it_waits_for_a_block(self):
        """The query timer that starts then was once taken for the wait for the block: no more questions, no more updates."""
        lamp = ready()
        hub = Hub(lamp, SMALL)
        hub.notify()
        hub.run(9000)
        hub.deaf = True
        hub.events.clear()
        for _ in range(3000):
            lamp.commissioned()
            lamp.run(1)
        hub.deaf, hub.busy = False, False
        self.installed(hub, hub.update(60000))

    def test_no_memory_to_begin_with(self):
        """Whichever of the allocations fails when the offer comes."""
        for good in range(6):
            lamp = ready()
            hub = Hub(lamp, SMALL)
            hub.notify()
            hub.run(1000, until=lambda: hub.events and hub.events[0][2] == hub.deliver)
            lamp._int("sim_bufGood", good)
            lamp._int("sim_bufFail", 1)
            hub.run(200)
            lamp._int("sim_bufFail", 0)
            hub.deaf = True
            hub.events.clear()
            lamp.run(70000)
            again = Hub(lamp, SMALL)
            self.installed(again, again.update(60000))

    def test_anything_goes(self):
        """Wrong blocks, refusals, other offers, a network that comes and goes and memory that runs out, at random.
        Then it is quiet, and the next offer must be taken without a power cut."""
        other = app(7000, 6)
        small = app(9000, 5)
        for seed in range(SEEDS):
            with self.subTest(seed=seed):
                r = random.Random(seed)
                lamp = Lamp(seed=seed + 1)
                lamp.expect_faults = True
                lamp.power_on()
                lamp.run(2500)
                hub = Hub(lamp, small, loss=r.choice((0, .05, .3)), double=r.choice((0, .1)), late=r.choice((0, .1)),
                          pages=r.random() < .8, base=r.choice((50, 50, 50, 40, 20)), seed=seed)
                hub.strict = False
                hub.notify()
                hub.run(500 + r.randint(0, 1500))
                end = lamp.now + r.randint(2000, 9000)
                while lamp.now < end and not lamp.dead:
                    hub.run(r.choice((1, 3, 17, 90, 400)))
                    if not lamp.dead:
                        self.disturb(lamp, hub, r, other)
                if not lamp.dead:
                    lamp._int("sim_bufFail", 0)
                    lamp.run(200000)
                if not lamp.dead:
                    self.assertEqual(ctypes.c_uint8.in_dll(lamp.lib, "zcl_attr_imageUpgradeStatus").value, 0)
                    Hub(lamp, small).update(60000)
                if not lamp.dead:                # the first may only find out that what it has is damaged
                    Hub(lamp, small).update(60000)
                self.assertEqual(lamp.dead, 1)
                self.assertFalse(lamp._int("sim_exceptions"))
                lamp.power_off()
                self.assertEqual(lamp.flash[STAGING:STAGING + len(small)], small)
                self.assertEqual(lamp.flash[DESCRIPTOR:DESCRIPTOR + 12], struct.pack("<III", 0x70001, 0x70000, 1))

    def disturb(self, lamp, hub, r, other):
        manu, kind, k = hub.manu, hub.type, r.random()
        if k < .35:
            at = ctypes.c_uint32.in_dll(lamp.lib, "zcl_attr_fileOffset").value
            offset = r.choice((at, at + r.choice((1, 47, 48, 96, 1488, 1536)), r.randint(0, 9200), 0xFFFFFFFF, 0xFFFFFFD0)) & 0xFFFFFFFF
            n = r.choice((0, 1, 16, 47, 48, 49, 50, 63))
            data = hub.whole[offset:offset + n] if r.random() < .7 else b""
            lamp.receive(OTA, bytes([0x19, r.randrange(256), BLOCK_RSP]) + struct.pack(
                "<BHHIIB", SUCCESS, manu, r.choice((kind, kind, kind, 0x111)), r.choice((NEW, NEW, NEW, NEW + 1)), offset, n)
                + (data if len(data) == n else r.randbytes(n)))
        elif k < .45:
            status = r.choice((ABORT, 0x98, 0x01, 0x80, WAIT))
            lamp.receive(OTA, bytes([0x19, 0, BLOCK_RSP, status]) + (
                struct.pack("<IIH", 0, r.randint(0, 3), r.choice((0, 0, 30))) if status == WAIT else b""))
        elif k < .6:
            version, image = r.choice(((NEW, hub.image), (NEW, hub.image), (NEW + 0x10000, other)))
            lamp.receive(OTA, bytes([0x19, 0, QUERY_RSP]) + struct.pack("<BHHII", r.choice((0, 0, 0, 0x98)), manu, kind, version, len(image) + 62))
        elif k < .65:
            hub.notify()
        elif k < .70:
            lamp.receive(OTA, bytes([0x19, 0, END_RSP]) + struct.pack("<HHIII", manu, kind, NEW, 0, r.choice((0, 1))))
        elif k < .80:
            lamp.commissioned()
        elif k < .85:
            lamp._int("sim_bufFail", r.randint(1, 3))

    def test_a_damaged_image_is_refused_and_the_next_try_works(self):
        lamp = ready()
        bad = bytearray(SMALL)
        bad[17000] ^= 4
        hub = Hub(lamp, bytes(bad))
        hub.notify()
        hub.run(90000, until=lambda: hub.end is not None)
        self.assertEqual(hub.end, INVALID)
        hub.run(3000)
        self.assertFalse(lamp.dead)
        again = Hub(lamp, SMALL)
        self.installed(again, again.update())

    def test_a_staged_image_that_goes_bad_before_the_install(self):
        """b44 stayed as it was, believed it had this version complete, and refused it until a power cut."""
        for when in ("before the hub hears of it", "after"):
            lamp = ready()
            hub = Hub(lamp, SMALL)
            if when == "after":
                hub.drop = lambda kind, n, offset: kind == END_RSP
                hub.notify()
                hub.run(90000, until=lambda: hub.end is not None)
            else:
                hub.notify()
                hub.run(14000)
            spot = ctypes.addressof(ctypes.c_uint8.in_dll(lamp.lib, "sim_flash")) + STAGING + 3000
            ctypes.memset(spot, 0, 8)
            hub.run(60000)
            self.assertFalse(lamp.dead, when)
            if when != "after":
                self.assertEqual(hub.end, INVALID)
            lamp.expect_faults = False
            again = Hub(lamp, SMALL)
            self.installed(again, again.update())

    def test_the_version_it_runs_is_not_taken(self):
        lamp = ready()
        hub = Hub(lamp, SMALL, version=0)
        hub.notify()
        hub.run(100)
        _, _, _, current = struct.unpack("<BHHI", hub.log[QUERY][0][1][:9])
        hub = Hub(lamp, SMALL, version=current)
        hub.notify()
        hub.run(5000)
        self.assertEqual(hub.requests, 0)

    def test_nothing_leaks(self):
        lamp = ready()
        before = (lamp.state.timers, lamp._int("sim_bufs"))
        for seed in range(3):
            hub = Hub(lamp, SMALL, loss=0.1, seed=seed)
            hub.notify()
            hub.run(6000)
            hub.aborted = True
            hub.run(20000)
        self.assertLessEqual(lamp.state.timers, before[0] + 1)
        self.assertEqual(lamp._int("sim_bufs"), before[1])

    def test_the_lamp_goes_on_working(self):
        """A show runs through it, and a dimming in the middle is as smooth as ever."""
        lamp = ready()
        lamp.on()
        lamp.level(200)
        lamp.run(1000)
        hub = Hub(lamp, SMALL, loss=0.05)
        hub.notify()
        hub.run(4000)
        lamp.forget()
        hub.seen = 0
        lamp.level(20, ds=20)
        start = lamp.now
        hub.run(2500)
        light = [(t - start, sum(v)) for t, v in lamp.frames if t >= start]
        self.assertTrue(all(b[1] <= a[1] + 1e-9 for a, b in zip(light, light[1:])))
        self.assertGreater(len(light), 100)
        lamp.tuya(enum(EFFECT, PULSE), val(HUE, 0), val(SAT, 100), val(SHOWLEVEL, 254), val(SPEED, 80))
        hub.run(1000)
        lamp.forget()
        hub.seen = 0
        hub.run(2000)
        self.assertGreater(len(lamp.frames), 20)
        self.installed(hub, hub.update() if not hub.requests else self.finish(hub))

    def finish(self, hub):
        start = hub.lamp.now
        hub.run(600000)
        return (hub.lamp.now - start) / 1000 if hub.lamp.dead else None


if __name__ == "__main__":
    unittest.main(verbosity=1)
